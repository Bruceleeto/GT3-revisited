// AudioEngine's sequenced music: the banks, the index and starting a piece (the PC's engine and the Dreamcast's).

#include "audio/audio_engine.h"

#include "audio/music_file.h"
#include "audio/sound_banks.h"
#include "base/config.h"
#include "base/log.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cstdlib>

namespace gt3r {

bool AudioEngine::load_sequences(Vfs& vfs) {
    // Read again after forget_disc_music(), never under a playing sequence: its notes read the
    // banks (play_sequence stops it first).
    if (seq_stale_ && !sequencer_.active()) seq_load_tried_ = seq_stale_ = false;
    if (seq_load_tried_) return seqs_ != nullptr;
    seq_load_tried_ = true;
    if (!ok()) return false; // (no output: not MBs of banks for nothing)
    seqs_.reset();
    music_index_.clear();
    seq_loop_seconds_.clear();
    try {
        auto inf = vfs.read("music/music.inf");
        auto seq = vfs.read("music/music.seq");
        auto ins = sound::load_inst_bank(vfs, "music/music.ins");
        if (!inf || !seq || !ins) {
            LOG_ERROR("Sequenced music not found (music/music.inf, .seq, .ins)");
            return false;
        }
        music_index_ = sound::parse_music_index(*inf);
        seqs_ = std::make_shared<const sound::SeqBank>(sound::SeqBank::parse(*seq));
        sequencer_.set_sequences(seqs_);
        for (size_t i = 0; i < seqs_->sequences.size(); ++i) {
            sound::SeqSummary sum = sound::summarize_sequence(*seqs_, i);
            u64 loop = sum.loop_start_tick >= 0 ? sum.length_ticks - u64(sum.loop_start_tick) : sum.length_ticks;
            seq_loop_seconds_.push_back(sound::seq_ticks_to_seconds(loop, seqs_->sequences[i].tempo));
        }
        sequencer_.set_instruments(std::move(ins));
    } catch (const std::exception& ex) {
        LOG_ERROR("Cannot load sequenced music: %s", ex.what());
        seqs_.reset();
        music_index_.clear();
        seq_loop_seconds_.clear();
        return false;
    }
    return true;
}

const std::vector<sound::MusicEntry>& AudioEngine::music_index(Vfs& vfs) {
    load_sequences(vfs);
    return music_index_;
}

void AudioEngine::forget_disc_music() {
    bgm_.forget();
    seq_stale_ = true;
}

std::string AudioEngine::sequence_file(Vfs& vfs, int index) {
    if (!load_sequences(vfs) || index < 0) return {};
    std::vector<std::string> names;
    for (const sound::MusicEntry& e : music_index_)
        if (int(e.sequence) == index) {
            if (!e.title.empty()) names.push_back(to_lower(e.title));
            names.push_back(to_lower(e.name));
        }
    if (names.empty()) return {};
    for (const std::string& f : vfs.list_dir("music/")) {
        if (f.back() == '/' || music_file_type(f) == MusicFileType::None) continue;
        const std::string stem = to_lower(f.substr(0, f.rfind('.')));
        if (std::find(names.begin(), names.end(), stem) != names.end()) return "music/" + f;
    }
    return {};
}

bool AudioEngine::play_sequence(Vfs& vfs, int index, float volume) {
    if (seq_stale_) sequencer_.stop(voices_); // the new piece comes from the files read again
    if (!load_sequences(vfs)) return false;
    if (std::string file = sequence_file(vfs, index); !file.empty() && play_sequence_file(vfs, file, index, volume))
        return true;
    stop_stream();
    // The request's level is the sequencer's music volume (music §6).
    sequencer_.set_master_volume(bgm::sequence_volume(volume));
    if (!sequencer_.play(voices_, index)) return false;
    LOG_INFO("Playing sequence %d", index);
    return true;
}

bool AudioEngine::play_sequence(Vfs& vfs, const std::string& name, float volume) {
    // "bgm:<id>[:once]": a BGM-layer cue (streamed presentation music), played
    // "if different".
    if (name.rfind("bgm:", 0) == 0) {
        int id = std::atoi(name.c_str() + 4);
        bool loop = name.find(":once") == std::string::npos;
        return bgm_.play_if_different(*this, vfs, id, 0, loop, volume);
    }
    if (seq_stale_) sequencer_.stop(voices_); // its name is looked up in the files read again
    if (!load_sequences(vfs)) return false;
    for (const sound::MusicEntry& e : music_index_)
        if (e.name == name) return play_sequence(vfs, int(e.sequence), volume);
    LOG_ERROR("No sequenced music named %s", name.c_str());
    return false;
}

void AudioEngine::drop_sequences() {
    if (!seqs_) return;
    sequencer_.stop(voices_);
    voices_.stop_all();
    sequencer_.set_instruments(nullptr);
    sequencer_.set_sequences(nullptr);
    seqs_.reset();
    seq_loop_seconds_.clear();
    seq_load_tried_ = false;
}

} // namespace gt3r
