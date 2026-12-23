// AudioEngine on the Dreamcast (audio/audio_engine.cpp is the PC's): the voices on the AICA's channels, the music streamed
// from its converted files (dc_sound.h). The sequences are the same (audio/audio_sequences.cpp).

#include "audio/audio_engine.h"

#include "base/log.h"
#include "platform/dc/dc_sound.h"

#include <algorithm>

namespace gt3r {

AudioEngine::AudioEngine(const std::string&) {
    voices_.set_bus_gain(VoiceBus::Music, music_volume_);
    voices_.set_bus_gain(VoiceBus::Effects, sfx_volume_);
    voices_.set_tick_hook([this] { sequencer_.update(voices_); }, sequencer_.samples_per_update());
    if (dc_sound::start(voices_)) device_ = 1;
}

AudioEngine::~AudioEngine() { voices_.set_tick_hook({}, 0); }

void AudioEngine::retry() {}
void AudioEngine::set_output_device(const std::string&) {}
void AudioEngine::device_event(const SDL_Event&) {}
std::vector<std::string> AudioEngine::playback_devices() { return {}; }

bool AudioEngine::has_stream(Vfs&, const std::string& path) { return dc_sound::music_exists(path); }

bool AudioEngine::play_music(Vfs&, const std::string& path, bool loop, float volume, bool resume) {
    if (!ok()) return false;
    sequencer_.stop(voices_);
    replaced_sequence_ = -1;
    stream_level_ = volume;
    dc_sound::music_gain(stream_output_gain(volume, music_volume_));
    if (!dc_sound::music_play(path, loop, !resume)) return false;
    LOG_INFO("Playing %s", path.c_str());
    return true;
}

bool AudioEngine::play_music_file(const std::string&, bool, float, bool, float) { return false; }
bool AudioEngine::play_sequence_file(Vfs&, const std::string&, int, float) { return false; }

void AudioEngine::stop_stream() {
    replaced_sequence_ = -1;
    dc_sound::music_stop();
}

void AudioEngine::stop_music() {
    stop_stream();
    sequencer_.stop(voices_);
}

void AudioEngine::pause_music() { dc_sound::music_pause(true); }
void AudioEngine::resume_music() { dc_sound::music_pause(false); }

bool AudioEngine::music_playing() const { return sequencer_.active() || dc_sound::music_playing(); }

double AudioEngine::music_position() const {
    if (sequencer_.active()) return double(sequencer_.updates()) / sequencer_.update_rate();
    return dc_sound::music_position();
}

double AudioEngine::music_audible_position() const { return music_position(); }

double AudioEngine::music_length() const {
    if (int cur = sequencer_.current(); cur >= 0 && size_t(cur) < seq_loop_seconds_.size()) return seq_loop_seconds_[size_t(cur)];
    return dc_sound::music_playing() ? dc_sound::music_length() : 0.0;
}

void AudioEngine::set_stream_level(float level) {
    stream_level_ = level;
    dc_sound::music_gain(stream_output_gain(level, music_volume_));
}

void AudioEngine::set_stream_trim(float) {}

void AudioEngine::set_music_volume(float v) {
    music_volume_ = std::clamp(v, 0.0f, 1.0f);
    dc_sound::music_gain(stream_output_gain(stream_level_, music_volume_));
    voices_.set_bus_gain(VoiceBus::Music, music_volume_);
}

void AudioEngine::set_sfx_volume(float v) {
    sfx_volume_ = std::clamp(v, 0.0f, 1.0f);
    voices_.set_bus_gain(VoiceBus::Effects, sfx_volume_);
}

void AudioEngine::begin_capture() {}
void AudioEngine::end_capture() {}
void AudioEngine::capture(s16* out, size_t frames, bool) { std::fill(out, out + 2 * frames, s16(0)); }

} // namespace gt3r
