#include "platform/dc/dc_sound.h"

#include "audio/voice_mixer.h"
#include "base/log.h"
#include "formats/dc/dc_sound.h"
#include "platform/dc_mimic.h"

extern "C" {
#include <aicaflow/codec.h> // (without their own extern "C")
#include <aicaflow/dsp.h>
}
#include <aicaflow/bank.h>
#include <aicaflow/host.h>
#include <aicaflow/stream.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#ifdef _arch_dreamcast
#include <kos/thread.h>
#endif

namespace gt3r::dc_sound {

namespace {

alignas(32) const unsigned char kFirmware[] = {
#embed "../../../third_party/aicaflow/firmware/aicaflow.drv"
};

bool g_on = false;

// AICAflow is busy for a moment only (another thread's call, an upload's transfer).
template <class F> int retry(F call, int busy = -AFX_BUSY) {
    int e = call();
    for (int i = 0; i < 500 && (e == -AFX_BUSY || e == busy); ++i) usleep(1000), e = call();
    return e;
}

template <class F> void start_thread(F* body, size_t stack, int priority) {
#ifdef _arch_dreamcast
    kthread_attr_t a{};
    a.create_detached = true, a.stack_size = stack, a.prio = prio_t(priority), a.label = "sound";
    thd_create_ex(&a, [](void* f) -> void* { reinterpret_cast<F*>(f)(); return nullptr; }, reinterpret_cast<void*>(body));
#else
    std::thread(body).detach();
#endif
}

struct File {
    int fd;
    explicit File(const std::string& path) : fd(open((platform::dc_root() + "snd/" + path).c_str(), O_RDONLY)) {}
    ~File() { if (fd >= 0) close(fd); }
    File(const File&) = delete;
    bool read(void* to, size_t n) {
        for (size_t done = 0; done < n;) {
            const ssize_t got = ::read(fd, static_cast<u8*>(to) + done, n - done);
            if (got <= 0) return false;
            done += size_t(got);
        }
        return true;
    }
};

// ---- banks

struct Bank {
    Bytes table; // the Samples: what the voices' data points at (first: flow_of goes from it to the Bank)
    std::string path;
    afx_bank_t afx{};
    struct Flow {
        u32 key;
        u16 sample;
        afx_asset_t asset;
    };
    std::vector<Flow> flows;

    ~Bank() { // (AICAflow frees each once nothing plays it)
        for (const Flow& f : flows) retry([&] { return afx_asset_release(f.asset); });
        if (afx.asset) retry([&] { return afx_asset_release(afx.asset); });
    }
};

std::mutex g_load; // one bank at a time
std::unordered_map<std::string, std::weak_ptr<Bank>> g_banks;
u32 g_next_id = 1;

// The AICA's envelope rates and the milliseconds they take over their 96 dB (its even rates: 0..31).
constexpr float kAttackMs[32] = {1e9f, 8100, 6000, 4000, 3000, 2000, 1500, 1000, 760, 500, 380, 250, 190, 130, 95, 63,
                                 47,   31,   24,   15,   12,   7.9f, 6,    3.8f, 3,   2,   1.6f, 1.1f, 0.85f, 0.53f, 0.4f, 0};
constexpr float kDecayMs[32] = {1e9f, 118200, 88600, 59100, 44300, 29600, 22200, 14800, 11100, 7400, 5500, 3700, 2800, 1800, 1400, 920,
                                690,  460,    340,   230,   170,   110,   85,    57,    43,    28,   22,   14,   11,   7.1f, 5.4f, 3.6f};
u16 rate_for(const float (&table)[32], float ms) {
    if (ms >= table[1] * 2) return 0;
    int best = 31;
    while (best > 1 && table[best] * 1.2f < ms) --best;
    return u16(best);
}

// PS2 envelope words as the AICA's: a level step each sample there, decibels here.
float ps2_step(int rate, bool down) {
    return float(down ? 8 - (rate & 3) : 7 - (rate & 3)) * std::ldexp(1.0f, 11 - (rate >> 2)) / 32768.0f;
}
// (`line`: how slowly 96 dB go by for a straight fall that takes 1: the AICA only falls in decibels)
float fall_ms(int rate, bool exponential, float line) { return (exponential ? 11.05f : line) / ps2_step(rate, true) / 48.0f; }

void envelope(u16 adsr1, u16 adsr2, u16& ad, u16& dr) {
    const int attack = (adsr1 >> 8) & 0x7F, sustain = (adsr2 >> 6) & 0x7F;
    const u16 ar = attack == 0x7F ? 0 : rate_for(kAttackMs, (adsr1 & 0x8000 ? 1.75f : 1.0f) / ps2_step(attack, false) / 48.0f);
    const u16 d1 = rate_for(kDecayMs, fall_ms(((adsr1 >> 4) & 15) << 2, true, 0));
    const u16 d2 = !(adsr2 & 0x4000) || sustain == 0x7F ? 0 : rate_for(kDecayMs, fall_ms(sustain, adsr2 & 0x8000, 5.5f));
    const u16 rr = std::max<u16>(rate_for(kDecayMs, fall_ms((adsr2 & 0x1F) << 2, adsr2 & 0x20, 3)), 1);
    const float level = float((adsr1 & 15) + 1) / 16.0f; // where the decay ends, 3 dB a step
    const u16 dl = u16(std::lround(-20.0f * std::log10(level) / 3.0f));
    ad = u16(d2 << 11 | d1 << 6 | ar);
    dr = u16(0xF << 10 | dl << 5 | rr);
}

// A flow of one held note on the sound: silent until its first patch, its lane muted to let the key up.
afx_asset_t make_flow(const Bank& bank, const Sample& s, u16 adsr1, u16 adsr2) {
    constexpr u32 kImage = 96, kStream = 40;
    alignas(32) u8 file[kImage + 64] = {};
    u16 f[AFX_FIELD_COUNT] = {};
    const bool loop = s.loop != kNoLoop;
    f[AFX_FIELD_CONTROL] = u16((loop ? 0x200 : 0) | 2 << 7 | s.offset >> 16);
    f[AFX_FIELD_SAMPLE_LOW] = u16(s.offset);
    f[AFX_FIELD_LOOP_START] = u16(loop ? s.loop : 0);
    f[AFX_FIELD_LOOP_END] = u16(s.frames);
    envelope(adsr1, adsr2, f[AFX_FIELD_ENV_AD], f[AFX_FIELD_ENV_DR]);
    f[AFX_FIELD_DIRECT] = 0x0F00;
    f[AFX_FIELD_MIX] = 0xFF24;
    for (int i = AFX_FIELD_FILTER_LEVEL0; i <= AFX_FIELD_FILTER_LEVEL4; ++i) f[i] = 0x1FFF;
    for (u32 i = 0; i < AFX_FIELD_COUNT; ++i) afx_write16(file + kImage + 2 * i, f[i]);
    // (the lane map: channel 0 on lane 0)
    const u16 note[2] = {0, 0xFF24};
    afx_event_t e{};
    e.opcode = AFX_OP_NOTE_PL, e.mask = AFX_NOTE_PL_MASK;
    uint32_t n = 0;
    if (afx_encode_event(file + kImage + kStream, 20, &e, note, &n)) return 0;
    file[kImage + kStream + n++] = AFX_OP_PARK;
    const u32 image = kStream + n, total = kImage + image;

    afx_file_header_t h{};
    h.magic = AFX_FILE_MAGIC, h.abi = AFX_FILE_VERSION, h.total_size = total;
    h.flags = AFX_FLAG_CONTROLLED | AFX_FLAG_LANES;
    h.image_offset = kImage, h.image_size = image, h.stream_offset = kStream, h.stream_size = n;
    h.control_id = afx_control_id(file + kImage, image);
    h.setup_count = 1, h.bank_id_low = bank.afx.id.low, h.relocations_offset = sizeof(h), h.relocation_count = 1;
    h.required_channels = 1, h.tick_rate_num = 1000, h.tick_rate_den = 1;
    std::memcpy(file, &h, sizeof(h));
    afx_write32(file + sizeof(h) + 4, s.offset), afx_write32(file + sizeof(h) + 8, (s.frames + 1) / 2);
    afx_file_header_t checked;
    afx_validation_profile_t work;
    if (const int err = afx_file_validate_profile(file, total, &checked, &work)) {
        LOG_WARN("Sound: a flow refused (%d)", err);
        return 0;
    }
    h.work_profile = AFX_WORK_PROFILE(work.peak_commands, work.peak_register_writes);
    std::memcpy(file, &h, sizeof(h));
    afx_asset_t out = 0;
    if (const int err = afx_bank_flow_upload(&bank.afx, file, total, &out)) {
        if (err != -AFX_BUSY) LOG_WARN("Sound: a flow not loaded (%d)", err);
        return 0;
    }
    return out;
}

// ---- music (its thread's, but for the request)

constexpr u32 kRing = kChunkFrames * 4; // 1.5 s at 44.1 kHz

struct Request {
    u32 serial = 0;
    std::string path; // empty: silence
    bool loop = false;
};
std::mutex g_music;
Request g_request;
std::atomic<bool> g_paused{false}, g_playing{false};
std::atomic<float> g_gain{1}, g_position{0}, g_length{0};

struct Song {
    std::unique_ptr<File> file;
    u32 rate = 0, channels = 0, frames = 0, chunks = 0;
    u32 first = 0, next = 0; // the chunk the stream started at, the next one to read
    bool running = false, loop = false, tail = false;
};

void music_thread() {
    afx_stream_t* stream = nullptr;
    u32 stream_rate = 0, stream_channels = 0, serial = 0;
    int sent_gain = -1;
    Song song;
    alignas(32) static u8 chunk[2 * kChunkBytes];

    auto halt = [&] {
        if (stream) retry([&] { return afx_stream_stop(stream); });
        song.running = false, song.tail = false;
    };
    auto from = [&](u32 at) { // (stopped: play on from a chunk)
        song.first = song.next = at;
        return lseek(song.file->fd, off_t(kMusicHead + u64(at) * kChunkBytes * song.channels), SEEK_SET) >= 0;
    };
    auto open_song = [&](const Request& r) {
        song = {};
        song.file = std::make_unique<File>(r.path);
        u32 h[8];
        if (song.file->fd < 0 || !song.file->read(h, sizeof(h)) || h[0] != kMusicMagic || h[2] < 1 || h[2] > 2 || !h[4]) return false;
        song.rate = h[1], song.channels = h[2], song.frames = h[3], song.chunks = h[4], song.loop = r.loop;
        g_length = float(song.frames) / float(song.rate);
        if (!stream || stream_rate != song.rate || stream_channels != song.channels) {
            if (stream) retry([&] { return afx_stream_close(stream); }), stream = nullptr;
            const afx_stream_config_t c{song.channels, song.rate, AFX_STREAM_ADPCM, kRing};
            if (const int e = retry([&] { return afx_stream_open(&c, &stream); })) {
                LOG_WARN("Sound: no music stream (%d)", e);
                stream = nullptr;
                return false;
            }
            stream_rate = song.rate, stream_channels = song.channels, sent_gain = -1;
        }
        return from(0);
    };
    // The next chunk into the ring; false when the file fails.
    auto feed = [&] {
        const void* data[2];
        for (u32 c = 0; c < song.channels; ++c) data[c] = chunk + c * kChunkBytes + kChunkHead;
        if (song.next < song.chunks) {
            if (!song.file->read(chunk, kChunkBytes * song.channels)) return false;
            if (song.next == song.first && song.first) { // not from the song's start: this one again for a decoder at rest
                for (u32 c = 0; c < song.channels; ++c) {
                    u8* p = chunk + c * kChunkBytes;
                    Adpcm was, now;
                    std::memcpy(&was.value, p, 4), std::memcpy(&was.step, p + 4, 4);
                    for (u32 i = kChunkHead; i < kChunkBytes; ++i) {
                        const u32 a = now.encode(was.decode(p[i] & 15)), b = now.encode(was.decode(p[i] >> 4));
                        p[i] = u8(a | b << 4);
                    }
                }
            }
            ++song.next;
        } else { // what follows the song in the ring: silence, till it is stopped
            std::memset(chunk, 0x80, sizeof(chunk));
            song.tail = true;
        }
        afx_stream_write(stream, data, kChunkFrames);
        return true;
    };

    for (;; usleep(song.file ? 15000 : 40000)) {
        Request r;
        {
            std::lock_guard lock(g_music);
            if (g_request.serial != serial) r = g_request;
        }
        if (r.serial) {
            serial = r.serial;
            halt();
            g_position = 0;
            if (r.path.empty()) song = {};
            else if (!open_song(r)) {
                LOG_WARN("Sound: cannot play %s", r.path.c_str());
                song = {};
            }
            if (!song.file) {
                std::lock_guard lock(g_music);
                if (g_request.serial == serial) g_playing = false;
            }
        }
        if (!song.file) continue;

        if (g_paused) { // the AICA cannot hold a channel: stopped, and on from the chunk that played
            if (song.running) {
                const u32 at = song.first + u32(afx_stream_played(stream) / kChunkFrames);
                halt();
                from(at < song.chunks ? at : 0);
            }
            continue;
        }
        if (const int gain = std::clamp(int(g_gain * 255.0f + 0.5f), 0, 255); gain != sent_gain)
            if (!afx_stream_gain(stream, u8(gain))) sent_gain = gain;
        const u64 frames = song.running ? afx_stream_played(stream) + u64(song.first) * kChunkFrames : u64(song.first) * kChunkFrames;
        g_position = float(double(frames) / song.rate);
        bool ok = true;
        if (frames >= song.frames) {
            halt();
            if (song.loop) ok = from(0);
            else {
                song = {};
                std::lock_guard lock(g_music);
                if (g_request.serial == serial) g_playing = false;
                continue;
            }
        }
        if (!song.tail && afx_stream_space(stream) >= kChunkFrames) ok = ok && feed();
        else afx_stream_poll(stream);
        if (ok && !song.running && (song.tail || song.next - song.first >= 2))
            song.running = !retry([&] { return afx_stream_start(stream); });
        if (!ok) {
            LOG_WARN("Sound: the music's file cannot be read");
            halt();
            song = {};
            g_playing = false;
        }
    }
}

// ---- the voices

VoiceMixer* g_mixer = nullptr;

void voice_thread() {
    using clock = std::chrono::steady_clock;
    // On the sequencer's own 60 a second, so that every note starts when it should.
    constexpr std::chrono::microseconds kStep(16667);
    clock::time_point next = clock::now();
    for (;;) {
        next += kStep;
        const clock::time_point now = clock::now();
        if (next > now) usleep(u32(std::chrono::duration_cast<std::chrono::milliseconds>(next - now).count() + 1) * 1000);
        else if (now - next > 6 * kStep) next = now; // (after a stall: not all of it at once)
        g_mixer->tick(1000.0f / 60.0f);
    }
}

// The PS2's reverb (GT3 always plays its Studio C): AICAflow's room, on the AICA's DSP.
bool start_reverb() {
    afx_dsp_program_t room;
    int e = afx_dsp_program_room(&room, 26000, 8192, false, 512, false);
    // Much louder than AICAflow makes it: twice the input, twice into each of the four combs, twice out.
    if (!e) e = afx_dsp_program_coefficient(&room, 5, -8192);
    if (!e) e = afx_dsp_program_coefficient(&room, 6, 16384);
    for (int comb = 0; !e && comb < 4; ++comb) e = afx_dsp_program_coefficient(&room, u8(24 + comb * 12 + 6), 32760);
    for (int side = 0; !e && side < 2; ++side) {
        afx_dsp_step_t out{};
        out.ysel = 1, out.zero = 1, out.shift = 1, out.ewt = 1, out.ewa = u8(side);
        e = afx_dsp_program_step(&room, u8(76 + 5 * side), &out);
    }
    if (!e) e = retry([&] { return afx_dsp_scene_program(&room, sizeof(room)); });
    if (!e) e = retry([&] { return afx_dsp_scene_returns(true); });
    if (e) LOG_WARN("Sound: no reverb (%d)", e);
    return !e;
}

} // namespace

u32 flow_of(const Bytes& data, u32 start, u16 adsr1, u16 adsr2, const Sample** sample) {
    const Sample* s = reinterpret_cast<const Sample*>(data.data());
    const size_t n = data.size() / sizeof(Sample), i = start / sizeof(Sample);
    if (n < 2 || i >= n - 1 || std::memcmp(&s[n - 1], &kMark, sizeof(Sample))) return 0; // (no bank of load_bank's)
    *sample = &s[i];
    Bank& bank = const_cast<Bank&>(reinterpret_cast<const Bank&>(data)); // (its first member)
    const u32 key = u32(adsr1) << 16 | adsr2;
    for (const Bank::Flow& f : bank.flows)
        if (f.sample == i && f.key == key) return f.asset;
    const afx_asset_t made = make_flow(bank, s[i], adsr1, adsr2);
    if (made) bank.flows.push_back({key, u16(i), made});
    return made;
}

std::shared_ptr<const Bytes> load_bank(const std::string& path, Bytes& head) {
    if (!g_on) return nullptr;
    std::lock_guard lock(g_load);
    File f(path);
    u32 h[8];
    if (f.fd < 0 || !f.read(h, sizeof(h)) || h[0] != kBankMagic) return nullptr;
    head.resize(h[1]);
    if (!f.read(head.data(), head.size())) return nullptr;
    if (std::shared_ptr<Bank> have = g_banks[path].lock()) return {have, &have->table};

    auto bank = std::make_shared<Bank>();
    bank->path = path;
    const u32 at = rd32(head, 0x14), size = rd32(head, 0x10), payload = h[2];
    bank->table.assign(head.begin() + at, head.begin() + at + size);
    // (a bank just let go is freed once its voices stopped: a little patience)
    const int e = retry([&] { return afx_sample_bank_stream_begin(payload, &bank->afx.asset); }, -AFX_NO_AICA_RAM);
    if (e) {
        afx_mem_stats_t m{};
        afx_mem_stats(&m);
        LOG_WARN("Sound: %s does not fit in sound RAM: %u KB, %u KB free", path.c_str(), unsigned(payload >> 10), unsigned(m.free_bytes >> 10));
        bank->afx.asset = 0;
        return nullptr;
    }
    bank->afx.id.low = g_next_id++, bank->afx.bytes = payload;
    alignas(32) static u8 piece[16384];
    bool ok = lseek(f.fd, off_t((kBankHead + h[1] + 31) & ~31u), SEEK_SET) >= 0;
    for (u32 done = 0; ok && done < payload;) {
        const u32 n = std::min<u32>(payload - done, sizeof(piece));
        ok = f.read(piece, n) && !retry([&] { return afx_sample_bank_stream_dma_begin(bank->afx.asset, done, piece, n); });
        for (bool sent = false; ok && !sent;) {
            ok = !retry([&] { return afx_sample_bank_stream_dma_poll(bank->afx.asset, &sent); });
            if (!sent) usleep(1000);
        }
        done += n;
    }
    ok = ok && !retry([&] { return afx_sample_bank_stream_finish(bank->afx.asset); });
    if (!ok) {
        LOG_WARN("Sound: %s not loaded", path.c_str());
        return nullptr;
    }
    g_banks[path] = bank;
    return {bank, &bank->table};
}

bool music_exists(const std::string& path) { return File(path).fd >= 0; }

bool music_play(const std::string& path, bool loop, bool paused) {
    if (!g_on || !music_exists(path)) return false;
    std::lock_guard lock(g_music);
    ++g_request.serial;
    g_request.path = path, g_request.loop = loop;
    g_paused = paused, g_playing = true;
    g_position = 0;
    return true;
}

void music_stop() {
    std::lock_guard lock(g_music);
    g_paused = false;
    if (g_request.path.empty()) return;
    ++g_request.serial;
    g_request.path.clear();
    g_playing = false;
}

void music_pause(bool on) { g_paused = on; }
void music_gain(float gain) { g_gain = gain; }
bool music_playing() { return g_playing; }
double music_position() { return g_position; }
double music_length() { return g_length; }

bool start(VoiceMixer& mixer) {
    if (g_on) return true;
    if (const int e = afx_init(kFirmware, sizeof(kFirmware))) {
        LOG_ERROR("Sound: AICAflow does not start (%d)", e);
        return false;
    }
    afx_asset_reserve(224); // (21 KB: a race's banks and flows)
    if (start_reverb()) mixer.set_reverb_depth(0x0FFF, 0x0FFF);
    g_mixer = &mixer;
    g_on = true;
#ifdef _arch_dreamcast
    constexpr int kPriority = PRIO_DEFAULT;
#else
    constexpr int kPriority = 10;
#endif
    start_thread(voice_thread, 16 << 10, kPriority - 2);
    start_thread(music_thread, 16 << 10, kPriority - 1);
    afx_mem_stats_t m{};
    afx_mem_stats(&m);
    LOG_INFO("Sound: AICAflow, %u KB of sound RAM", unsigned(m.free_bytes >> 10));
    return true;
}

} // namespace gt3r::dc_sound
