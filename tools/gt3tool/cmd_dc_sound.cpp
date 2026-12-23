// The disc's sound converted for the Dreamcast (formats/dc/dc_sound.h).

#include "tool.h"

#include "formats/ads.h"
#include "formats/dc/dc_sound.h"
#include "formats/sound/spu.h"
#include "vfs/vfs.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>

namespace gt3r::tool {

namespace {

using dc_sound::Sample;

void put32(Bytes& b, size_t at, u32 v) { std::memcpy(b.data() + at, &v, 4); }

bool save(const std::string& path, const Bytes& b) {
    std::filesystem::create_directories(std::filesystem::path(path).parent_path());
    std::FILE* f = std::fopen(path.c_str(), "wb");
    const bool ok = f && std::fwrite(b.data(), 1, b.size(), f) == b.size();
    if (f) std::fclose(f);
    if (!ok) std::fprintf(stderr, "cannot write %s\n", path.c_str());
    return ok;
}

// A sound longer than the AICA plays, shortened by a windowed sinc; its loop stays a whole number of samples.
void shorten(sound::SpuSample& s, Sample& out) {
    const size_t n = s.pcm.size(), l = s.looped ? s.loop_start : 0;
    const size_t body = size_t(std::floor(double(n - l) * 65500.0 / double(n)));
    const double ratio = double(body) / double(n - l);
    const size_t lead = size_t(std::lround(double(l) * ratio));
    auto at = [&](long i) -> double {
        if (i < 0) return 0;
        if (size_t(i) >= n) {
            if (!s.looped) return 0;
            i = long(l + (size_t(i) - n) % (n - l));
        }
        return s.pcm[size_t(i)];
    };
    std::vector<s16> pcm(lead + body);
    const int half = int(std::ceil(16 / ratio));
    for (size_t i = 0; i < pcm.size(); ++i) {
        const double x = (double(i) - double(lead)) / ratio + double(l);
        const long c = long(std::floor(x));
        double sum = 0, w = 0;
        for (long k = c - half + 1; k <= c + half; ++k) {
            const double t = (double(k) - x) * ratio * 0.95, u = (double(k) - x) / half;
            const double g = (t == 0 ? 1 : std::sin(M_PI * t) / (M_PI * t)) * (0.5 + 0.5 * std::cos(M_PI * std::clamp(u, -1.0, 1.0)));
            sum += g * at(k), w += g;
        }
        pcm[i] = s16(std::clamp(std::lround(sum / w), -32768l, 32767l));
    }
    s.pcm = std::move(pcm), s.loop_start = lead;
    out.rate = u32(std::lround(4096 * ratio));
}

// `file`: an ENGN or INST bank.
Bytes convert_bank(const Bytes& file) {
    const bool engine = has_magic(file, "ENGN");
    const u32 size = rd32(file, 0x10), data = rd32(file, 0x14), count = rd32(file, 0x18), table = rd32(file, 0x1C);
    const u32 stride = engine ? 16 : 24, field = engine ? 12 : 0, unit = engine ? 1 : 8;
    if (u64(data) + size > file.size() || u64(table) + u64(stride) * count > data) throw FormatError("bad sound bank");
    const ByteSpan adpcm(file.data() + data, size);

    std::map<u32, u32> index; // a sound's offset -> its Sample
    for (u32 i = 0; i < count; ++i) index[rd32(file, table + stride * i + field) * unit] = 0;
    Bytes payload;
    std::vector<Sample> samples;
    for (auto& [offset, k] : index) {
        sound::SpuSample s = sound::decode_spu_sample(adpcm, offset);
        Sample out;
        if (s.pcm.size() > dc_sound::kMaxFrames) shorten(s, out);
        out.offset = u32(payload.size());
        out.frames = u32(s.pcm.size());
        if (s.looped) out.loop = u32(s.loop_start);
        payload.resize((payload.size() + (s.pcm.size() + 1) / 2 + 31) & ~size_t(31));
        dc_sound::Adpcm enc;
        for (size_t i = 0; i < s.pcm.size(); ++i) payload[out.offset + i / 2] |= u8(enc.encode(s.pcm[i]) << (i % 2 * 4));
        k = u32(samples.size());
        samples.push_back(out);
    }
    samples.push_back(dc_sound::kMark);

    Bytes head(file.begin(), file.begin() + data);
    for (u32 i = 0; i < count; ++i) {
        const size_t at = table + stride * i + field;
        put32(head, at, index[rd32(file, at) * unit] * u32(sizeof(Sample)) / unit);
    }
    put32(head, 0x10, u32(samples.size() * sizeof(Sample)));
    const u8* p = reinterpret_cast<const u8*>(samples.data());
    head.insert(head.end(), p, p + samples.size() * sizeof(Sample));

    Bytes out(dc_sound::kBankHead);
    put32(out, 0, dc_sound::kBankMagic), put32(out, 4, u32(head.size())), put32(out, 8, u32(payload.size()));
    out.insert(out.end(), head.begin(), head.end());
    out.resize((out.size() + 31) & ~size_t(31));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

Bytes convert_song(Volume& vol, const Volume::Entry& e, const Bytes* whole) {
    auto read = [&](u64 off, void* to, size_t len) {
        if (!whole) return vol.read_range(e, off, to, len);
        if (off + len > whole->size()) throw FormatError("ADS truncated");
        std::memcpy(to, whole->data() + off, len);
    };
    Bytes first(AdsHeader::kHeaderBytes);
    read(0, first.data(), first.size());
    AdsStream in(AdsHeader::parse(first), read, false);
    const u32 ch = in.header().channels;
    if (ch < 1 || ch > 2) throw FormatError("neither mono nor stereo");

    Bytes out(dc_sound::kMusicHead);
    std::vector<dc_sound::Adpcm> enc(ch);
    std::vector<s16> pcm(size_t(dc_sound::kChunkFrames) * ch);
    u32 frames = 0, chunks = 0;
    for (;;) {
        size_t got = 0;
        while (got < dc_sound::kChunkFrames) {
            const size_t n = in.read(pcm.data() + got * ch, dc_sound::kChunkFrames - got);
            if (!n) break;
            got += n;
        }
        if (!got) break;
        std::fill(pcm.begin() + long(got * ch), pcm.end(), s16(0));
        for (u32 c = 0; c < ch; ++c) {
            const size_t at = out.size();
            out.resize(at + dc_sound::kChunkBytes);
            put32(out, at, u32(enc[c].value)), put32(out, at + 4, u32(enc[c].step));
            u8* to = out.data() + at + dc_sound::kChunkHead;
            for (u32 i = 0; i < dc_sound::kChunkFrames; ++i) to[i / 2] |= u8(enc[c].encode(pcm[i * ch + c]) << (i % 2 * 4));
        }
        frames += u32(got), ++chunks;
        if (got < dc_sound::kChunkFrames) break;
    }
    put32(out, 0, dc_sound::kMusicMagic), put32(out, 4, in.header().sample_rate), put32(out, 8, ch), put32(out, 12, frames);
    put32(out, 16, chunks);
    return out;
}

int cmd_dc_sound(Disc& disc, const Args& a) {
    Vfs vfs(&disc.volume());
    size_t banks = 0, songs = 0, failed = 0;
    u64 bank_kb = 0, song_kb = 0;
    for (const Volume::Entry& e : disc.volume().entries()) {
        const std::string path(e.path);
        const bool song = e.path.starts_with("bgm/") && e.path.ends_with(".ads");
        if (!song && !e.path.starts_with("sound/") && e.path != "music/music.ins") continue;
        try {
            Bytes out;
            if (song) {
                std::optional<Bytes> whole;
                if (e.compressed && !(whole = vfs.read(e.path))) continue;
                out = convert_song(disc.volume(), e, whole ? &*whole : nullptr);
                ++songs, song_kb += out.size() >> 10;
            } else {
                const std::optional<Bytes> file = vfs.read(e.path);
                if (!file || file->size() < 0x30 || (!has_magic(*file, "ENGN") && !has_magic(*file, "INST"))) continue;
                out = convert_bank(*file);
                ++banks, bank_kb += out.size() >> 10;
            }
            if (!save(a[0] + "/" + path, out)) return 1;
        } catch (const std::exception& ex) {
            std::fprintf(stderr, "%s: %s\n", e.path.c_str(), ex.what());
            ++failed;
        }
    }
    std::printf("%zu banks, %llu KB; %zu songs, %llu KB; %zu failed\n", banks, (unsigned long long)bank_kb, songs,
                (unsigned long long)song_kb, failed);
    return failed ? 1 : 0;
}

} // namespace

GT3TOOL_COMMAND(dc_sound, "dc-sound", "<outdir>", "sound banks and music for the Dreamcast (formats/dc/dc_sound.h)", 1, cmd_dc_sound);

} // namespace gt3r::tool
