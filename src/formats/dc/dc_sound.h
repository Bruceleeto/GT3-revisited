#pragma once

// Sound as the Dreamcast plays it, made from the disc's by gt3tool dc-sound (make assets: pc/dc/snd/).
//
// A bank (pc/dc/snd/sound/..., pc/dc/snd/music/music.ins):
//   0x00 "GDSB", u32 head size, u32 payload size, u32 0, padding to 32 bytes
//   0x20 the head: the disc's ENGN or INST file with, in place of its PS-ADPCM data, one Sample for each sound; the layers'
//        and regions' offsets point at them. The last Sample is a mark (kMark), so a voice's data is known for one.
//   then, from the next multiple of 32, the payload: the sounds in the AICA's ADPCM, each at a multiple of 32
// A song (pc/dc/snd/bgm/<file>.ads):
//   0x000 "GDMU", u32 rate, u32 channels, u32 frames (of a channel), u32 chunks; padded to 2048
//   0x800 the chunks: for each channel 8192 bytes: s32 value, s32 step (the decoder's state there), padding to 32 bytes,
//         then kChunkFrames of ADPCM. Each channel is one continuous encode through all the chunks.

#include "base/bytes.h"

#include <algorithm>

namespace gt3r::dc_sound {

constexpr u32 kBankMagic = 0x42534447, kMusicMagic = 0x554D4447; // "GDSB", "GDMU"
constexpr u32 kBankHead = 32, kMusicHead = 2048;
constexpr u32 kChunkBytes = 8192, kChunkHead = 32;
constexpr u32 kChunkFrames = (kChunkBytes - kChunkHead) * 2;
constexpr u32 kNoLoop = 0xFFFFFFFF;
constexpr u32 kMaxFrames = 65535; // (the AICA's loop end has 16 bits)

struct Sample {
    u32 offset = 0; // in the payload
    u32 frames = 0;
    u32 loop = kNoLoop; // the frame it loops back to
    u32 rate = 4096;    // its rate to the disc's sound, 4096 = the same (longer ones than kMaxFrames are resampled)
};
constexpr Sample kMark{0x4B52414D, 0x4B52414D, 0, 0};
static_assert(sizeof(Sample) == 16);

// The AICA's ADPCM (Yamaha's), low nibble first.
struct Adpcm {
    s32 value = 0, step = 127;

    s32 decode(u32 n) {
        static constexpr s32 kStep[8] = {230, 230, 230, 230, 307, 409, 512, 614};
        const s32 d = std::min(step * s32((n & 7) * 2 + 1) / 8, 32767);
        value = std::clamp(n & 8 ? value - d : value + d, -32768, 32767);
        step = std::clamp((step * kStep[n & 7]) >> 8, 127, 24576);
        return value;
    }
    u32 encode(s32 sample) {
        const s32 d = sample - value;
        const u32 n = u32(std::min((d < 0 ? -d : d) * 4 / step, 7)) | (d < 0 ? 8u : 0u);
        decode(n);
        return n;
    }
};

} // namespace gt3r::dc_sound
