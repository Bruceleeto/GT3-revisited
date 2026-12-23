#pragma once

// VoiceMixer (audio/voice_mixer.h) on the Dreamcast: each voice is an AICA channel, played by AICAflow
// (third_party/aicaflow). The callers' changes go into a table; the sound thread (dc_sound.cpp) runs the sequencer's
// tick and sends the changes on, 60 times a second. The PS2's envelopes are the AICA's nearest ones; a phase-inverted
// side (the surround cue) plays as it is; the reverb is one room on the AICA's DSP (dc_sound.cpp).

#include <array>
#include <functional>
#include <mutex>

namespace gt3r {

class VoiceMixer {
public:
    static constexpr int kVoices = 46, kMaxVoices = 46, kSpareVoices = 0, kAllVoices = kVoices;
    static constexpr u32 kRate = 48000; // (what set_tick_hook counts in)
    static constexpr float kOutputTrim = 0.5f;
    enum class Interpolation : u8 { Gaussian, Cubic, Sinc };

    VoiceId key_on(const VoiceParams& p);
    void key_off(VoiceId v);
    void stop(VoiceId v);
    void stop_all();
    void set_pitch(VoiceId v, u16 pitch);
    void set_volume(VoiceId v, s16 l, s16 r);
    void set_priority(VoiceId v, u8 priority);
    bool playing(VoiceId v) const;
    bool releasing(VoiceId v) const;
    int active_voices() const;
    int keyed_voices() const { return active_voices(); }

    void set_master_volume(float v);
    float master_volume() const { return master_; }
    void set_bus_gain(VoiceBus bus, float gain);
    float bus_gain(VoiceBus bus) const { return gain_[size_t(bus)]; }
    void set_reverb(int, s16 l, s16 r) { set_reverb_depth(l, r); }
    void set_reverb_depth(s16 l, s16 r);
    void set_tick_hook(std::function<void()> hook, u32 samples_per_tick);

    // The PC's choices, which the AICA has no use for.
    void set_surround_cue(bool) {}
    bool surround_cue() const { return false; }
    void set_interpolation(Interpolation) {}
    Interpolation interpolation() const { return Interpolation::Gaussian; }
    void set_voice_limit(int) {}
    int voice_limit() const { return kVoices; }
    void mix(s16* out, size_t frames) { std::fill(out, out + 2 * frames, s16(0)); }

    // The sound thread's, `ms` after the last one.
    void tick(float ms);

private:
    enum class State : u8 { Off, Wait, On, Release }; // Wait: keyed, not on a channel yet
    struct Voice {
        u32 gen = 0;
        State state = State::Off;
        bool off = false;   // key_off asked for
        bool dirty = false; // pitch, volume or reverb changed
        bool reverb = false;
        u8 bus = 0, priority = 0, tries = 0;
        u16 pitch = 0, adsr1 = 0, adsr2 = 0;
        s16 l = 0, r = 0;
        u16 sent[4] = {}; // the pitch, reverb, pan and level registers as last sent
        u32 instance = 0; // AICAflow's
        u32 start = 0;
        float left = 0; // milliseconds of its release, or samples of a sound that ends
        bool ends = false;
        u32 age = 0;
        std::shared_ptr<const Bytes> data;
    };
    Voice* find(VoiceId v);
    const Voice* find(VoiceId v) const { return const_cast<VoiceMixer*>(this)->find(v); }
    void end(Voice& v); // off, its channel to be stopped
    void send(Voice& v);
    void stop_ended();

    mutable std::mutex mutex_;
    std::array<Voice, kVoices> voices_;
    std::array<u32, 64> ended_{}; // instances to stop
    u32 ended_count_ = 0;
    u32 clock_ = 0, ticks_ = 0;
    float master_ = kOutputTrim;
    int wet_ = 0; // the reverb's level, 3 dB a step
    std::array<float, 2> gain_{1, 1};

    std::mutex hook_mutex_;
    std::function<void()> hook_;
    float hook_ms_ = 0, hook_wait_ = 0;
};

} // namespace gt3r
