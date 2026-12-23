#pragma once

// The Dreamcast's sound: AICAflow (third_party/aicaflow) started, the converted banks (formats/dc/dc_sound.h) in sound RAM,
// the music streamed, and the thread that keeps the voices (dc_voices.h) going.

#include "base/bytes.h"

#include <memory>
#include <string>

namespace gt3r {
class VoiceMixer;
}

namespace gt3r::dc_sound {

// Starts the sound chip and the threads, `mixer`'s voices played from then on. False: no sound.
bool start(VoiceMixer& mixer);

// A bank of the disc (as "sound/gt3sys.ins") into sound RAM. `head`: its file for the parser, whose adpcm the result takes
// the place of; the sound RAM is given back with the last copy of it. nullptr: no such bank, or no room (logged).
std::shared_ptr<const Bytes> load_bank(const std::string& path, Bytes& head);
// The flow that plays the sound at `start` (VoiceParams) of a bank from load_bank with these envelopes (0: none), and the
// sound itself. For the sound thread.
struct Sample;
u32 flow_of(const Bytes& data, u32 start, u16 adsr1, u16 adsr2, const Sample** sample);

// The streamed music, one song at a time: converted songs, as "bgm/race_e02.ads".
bool music_exists(const std::string& path);
bool music_play(const std::string& path, bool loop, bool paused);
void music_stop();
void music_pause(bool on);
void music_gain(float gain);
bool music_playing();       // false once it ended
double music_position();    // seconds, as heard
double music_length();

} // namespace gt3r::dc_sound
