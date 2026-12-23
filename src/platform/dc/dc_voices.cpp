#include "audio/voice_mixer.h"

#include "formats/dc/dc_sound.h"
#include "platform/dc/dc_sound.h"

#include <aicaflow/host.h>

#include <algorithm>
#include <bit>
#include <cmath>

namespace gt3r {

namespace {

float log2_fast(float x) { // (to 0.01, x > 0)
    const u32 b = std::bit_cast<u32>(x);
    const float m = std::bit_cast<float>((b & 0x7FFFFF) | 0x3F800000);
    return float(int(b >> 23) - 128) + (-0.34484843f * m + 2.02466578f) * m - 0.67487759f + 0.0f;
}

// The octave and fraction the AICA plays a 44.1 kHz sound at: `p` 0x1000 = its own rate.
u16 pitch_word(u32 p) {
    p = std::clamp<u32>(p, 0x20, 0x1FFF); // (ADPCM plays at most at twice 44.1 kHz)
    const int top = 31 - std::countl_zero(p);
    return u16((u32(top - 12) & 15) << 11 | (((p << 10) >> top) & 0x3FF));
}

constexpr int kWet = 12; // the reverb's send at GT3's usual depth, 0x0FFF: the room is as loud as the PS2's

// Milliseconds the PS2's envelope takes to die away once the key is up.
float release_ms(u16 adsr2) {
    const int rate = (adsr2 & 0x1F) << 2;
    const float per_sample = 8.0f * std::ldexp(1.0f, 11 - (rate >> 2)) / 32768.0f;
    return std::min((adsr2 & 0x20 ? 7.0f : 1.0f) / per_sample / 48.0f, 3000.0f);
}

} // namespace

VoiceMixer::Voice* VoiceMixer::find(VoiceId v) {
    const u32 i = v.value & 511;
    if (!v.valid() || i >= u32(kVoices)) return nullptr;
    Voice& x = voices_[i];
    return x.state != State::Off && x.gen == v.value >> 9 ? &x : nullptr;
}

void VoiceMixer::end(Voice& v) {
    if (v.instance && ended_count_ < ended_.size()) ended_[ended_count_++] = v.instance;
    v.instance = 0;
    v.state = State::Off;
    v.data.reset();
}

VoiceId VoiceMixer::key_on(const VoiceParams& p) {
    std::lock_guard lock(mutex_);
    if (!p.data) return {};
    Voice* take = nullptr;
    for (Voice& v : voices_)
        if (v.state == State::Off) {
            take = &v;
            break;
        }
    if (!take) { // the least important one that is no more so than this, the oldest of them
        for (Voice& v : voices_)
            if (v.priority >= p.priority &&
                (!take || v.priority > take->priority || (v.priority == take->priority && s32(v.age - take->age) < 0)))
                take = &v;
        if (!take) return {};
        end(*take);
    }
    Voice& v = *take;
    v.gen = v.gen >= 0x7FFFFE ? 1 : v.gen + 1;
    v.state = State::Wait;
    v.off = false, v.dirty = true, v.tries = 0;
    v.bus = u8(p.bus), v.priority = p.priority;
    v.pitch = p.pitch, v.l = p.vol_l, v.r = p.vol_r;
    v.reverb = p.reverb;
    v.adsr1 = p.adsr1, v.adsr2 = p.adsr2;
    v.start = p.start, v.data = p.data;
    v.age = ++clock_;
    return {u32(&v - voices_.data()) | v.gen << 9};
}

void VoiceMixer::key_off(VoiceId id) {
    std::lock_guard lock(mutex_);
    if (Voice* v = find(id)) v->off = true;
}

void VoiceMixer::stop(VoiceId id) {
    std::lock_guard lock(mutex_);
    if (Voice* v = find(id)) end(*v);
}

void VoiceMixer::stop_all() {
    std::lock_guard lock(mutex_);
    for (Voice& v : voices_)
        if (v.state != State::Off) end(v);
}

void VoiceMixer::set_pitch(VoiceId id, u16 pitch) {
    std::lock_guard lock(mutex_);
    if (Voice* v = find(id); v && v->pitch != pitch) v->pitch = pitch, v->dirty = true;
}

void VoiceMixer::set_volume(VoiceId id, s16 l, s16 r) {
    std::lock_guard lock(mutex_);
    if (Voice* v = find(id); v && (v->l != l || v->r != r)) v->l = l, v->r = r, v->dirty = true;
}

void VoiceMixer::set_priority(VoiceId id, u8 priority) {
    std::lock_guard lock(mutex_);
    if (Voice* v = find(id)) v->priority = priority;
}

bool VoiceMixer::playing(VoiceId id) const {
    std::lock_guard lock(mutex_);
    return find(id) != nullptr;
}

bool VoiceMixer::releasing(VoiceId id) const {
    std::lock_guard lock(mutex_);
    const Voice* v = find(id);
    return v && (v->off || v->state == State::Release);
}

int VoiceMixer::active_voices() const {
    std::lock_guard lock(mutex_);
    return int(std::count_if(voices_.begin(), voices_.end(), [](const Voice& v) { return v.state != State::Off; }));
}

void VoiceMixer::set_master_volume(float v) {
    std::lock_guard lock(mutex_);
    master_ = v;
    for (Voice& x : voices_) x.dirty = true;
}

void VoiceMixer::set_bus_gain(VoiceBus bus, float gain) {
    std::lock_guard lock(mutex_);
    gain_[size_t(bus)] = gain;
    for (Voice& x : voices_) x.dirty = true;
}

void VoiceMixer::set_reverb_depth(s16 l, s16) {
    const int wet = l < 0x100 ? 0 : std::clamp(int(std::lround(kWet + 2.0f * log2_fast(float(l) / 0x0FFF))), 1, 15);
    std::lock_guard lock(mutex_);
    if (wet == wet_) return;
    wet_ = wet;
    for (Voice& x : voices_) x.dirty = x.dirty || x.reverb;
}

void VoiceMixer::set_tick_hook(std::function<void()> hook, u32 samples_per_tick) {
    std::lock_guard lock(hook_mutex_);
    hook_ = std::move(hook);
    hook_ms_ = float(samples_per_tick) / (kRate / 1000.0f);
    hook_wait_ = 0;
}

// The registers a voice's pitch and volumes make, sent when they changed.
void VoiceMixer::send(Voice& v) {
    const dc_sound::Sample* s = nullptr;
    dc_sound::flow_of(*v.data, v.start, v.adsr1, v.adsr2, &s);
    if (!s) return;
    u16 now[4] = {pitch_word(u32(v.pitch) * s->rate >> 12), u16(v.reverb ? wet_ << 4 : 0), 0x0F00, 0xFF24};
    const float gain = master_ * gain_[v.bus] / 0x3FFF;
    const float l = float(std::abs(int(v.l))) * gain, r = float(std::abs(int(v.r))) * gain;
    if (const float loud = std::max(l, r); loud > 1e-4f) {
        // The louder side is the level (0.375 dB a step), the other one down from it (3 dB a step).
        const float top = log2_fast(loud), low = log2_fast(std::max(std::min(l, r), 1e-6f));
        const int level = std::clamp(int(-16.055f * top + 0.5f), 0, 254);
        const int aside = std::min(int(2.007f * (top - low) + 0.5f), 15);
        now[2] = u16(0x0F00 | (l > r ? 16 : 0) | aside);
        now[3] = u16(level << 8 | 0x24);
    }
    u32 mask = 0, n = 0;
    u16 values[4];
    constexpr int kField[4] = {AFX_FIELD_PITCH, AFX_FIELD_DSP_SEND, AFX_FIELD_DIRECT, AFX_FIELD_MIX};
    for (int i = 0; i < 4; ++i)
        if (now[i] != v.sent[i]) mask |= 1u << kField[i], values[n++] = now[i];
    if (mask) {
        const int e = afx_instance_patch(v.instance, 0, mask, values);
        if (e == -AFX_IPC_FULL || e == -AFX_BUSY) return; // (the next tick)
        std::copy(now, now + 4, v.sent);
    }
    v.dirty = false;
}

void VoiceMixer::stop_ended() {
    u32 kept = 0;
    for (u32 i = 0; i < ended_count_; ++i)
        if (afx_instance_stop(ended_[i]) == -AFX_BUSY) ended_[kept++] = ended_[i];
    ended_count_ = kept;
}

void VoiceMixer::tick(float ms) {
    {
        std::lock_guard lock(hook_mutex_);
        if (hook_) {
            hook_wait_ = std::min(hook_wait_ + ms, 6 * hook_ms_); // (after a stall: not all of it at once)
            for (; hook_wait_ >= hook_ms_ - 0.1f; hook_wait_ -= hook_ms_) hook_();
        }
    }
    std::lock_guard lock(mutex_);
    ++ticks_;
    stop_ended();
    for (int i = 0; i < kVoices; ++i) {
        Voice& v = voices_[size_t(i)];
        switch (v.state) {
        case State::Off: break;
        case State::Wait: {
            const dc_sound::Sample* s = nullptr;
            const u32 flow = v.off ? 0 : dc_sound::flow_of(*v.data, v.start, v.adsr1, v.adsr2, &s);
            if (v.off || !s) {
                end(v);
                break;
            }
            afx_instance_t instance = 0;
            if (!flow || afx_instance_activate(flow, &instance)) { // no channel or no room in the queue: soon there is
                if (++v.tries > 12) end(v);
                break;
            }
            v.instance = instance;
            v.state = State::On;
            v.ends = s->loop == dc_sound::kNoLoop;
            v.left = float(s->frames) * 4096.0f / float(s->rate);
            v.sent[0] = v.sent[1] = 0, v.sent[2] = 0x0F00, v.sent[3] = 0xFF24; // (as the flow starts it: silent)
            send(v);
            break;
        }
        case State::On:
            if (v.off) {
                const u8 mute[32] = {1};
                const int e = afx_instance_lanes_set(v.instance, AFX_LANE_MUTE, 0, 1, mute);
                if (e == -AFX_IPC_FULL || e == -AFX_BUSY) break;
                v.state = State::Release;
                v.left = release_ms(v.adsr2);
                break;
            }
            if (v.ends && (v.left -= ms * 44.1f * float(v.pitch) / 4096.0f) <= 0) {
                end(v);
                break;
            }
            // Every other tick a voice, or at once when none of it went out yet.
            if (v.dirty && (((u32(i) + ticks_) & 1) || v.sent[3] == 0xFF24)) send(v);
            break;
        case State::Release:
            if ((v.left -= ms) <= 0) end(v);
            break;
        }
    }
    stop_ended();
}

} // namespace gt3r
