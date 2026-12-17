#pragma once

// Follows a speaker through the script from streaming recognition results.
//
// Live position tracking is advisory: the offline stage re-reads the whole
// recording. The follower matches the last few recognised words against the
// script around the current position, moving forward as you read and backward
// when you restart a clip, and treats a spoken "sorry" as a command to go back
// to the start of the clip being read.
//
// The matching idea (anchor, forward window, short tail of recent words, hold
// on weak evidence) follows Virtual Overlay's ScriptAlignmentEngine, itself
// adapted from TalkPrompter (MIT, Copyright (c) 2026 Sven Bosau).

#include <string>
#include <vector>

#include "speak/aligner.hpp"

namespace speak {

struct LiveState {
    int anchor = 0;            // script words read so far; the next word to read has this index
    int clip = 0;              // clip containing the next word
    bool tracking = false;     // the last recognised words matched the script
    bool retry = false;        // true for the update in which a restart was detected
    bool sorry = false;        // the restart came from the word "sorry"
    int retried_clip = -1;     // clip that was restarted
};

class LiveFollower {
public:
    explicit LiveFollower(std::vector<ScriptClip> clips);

    const LiveState& state() const { return state_; }
    int word_count() const { return static_cast<int>(words_.size()); }
    int clip_count() const { return static_cast<int>(starts_.size()); }
    int clip_start(int clip) const { return starts_[static_cast<std::size_t>(clip)]; }
    int clip_end(int clip) const { return ends_[static_cast<std::size_t>(clip)]; }   // one past the last word
    int clip_of_word(int word) const { return clip_of_[static_cast<std::size_t>(word)]; }

    int take_of(int clip) const { return takes_[static_cast<std::size_t>(clip)]; }           // 1-based attempt number
    bool clip_completed(int clip) const { return completed_[static_cast<std::size_t>(clip)]; }

    // Words of the utterance in progress, normalised ("[unk]" allowed).
    const LiveState& update(const std::vector<std::string>& utterance_words);

    // The recogniser closed the utterance; the next update starts a new one. A "sorry" still
    // undecided at this point ended the utterance, so it was a command.
    const LiveState& utterance_finished();

    // Move to a clip start (used when resuming a session).
    void seek_to_clip(int clip);

    // True while a "sorry" that the script itself expects next is undecided: it is narration
    // if the next word continues the script, a command otherwise.
    bool sorry_pending() const { return pending_sorry_; }

private:
    void mark_progress();
    void apply_restart(int clip, bool by_sorry);

    int pending_sorry_script_pos_ = -1;
    bool pending_sorry_ = false;

    std::vector<std::string> words_;
    std::vector<int> clip_of_;
    std::vector<int> starts_;
    std::vector<int> ends_;
    std::vector<int> takes_;
    std::vector<bool> completed_;
    LiveState state_;
    int sorry_seen_ = 0;
};

} // namespace speak
