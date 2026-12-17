#pragma once

// Offline alignment of a recognised transcript to an SRT script.
//
// The recording is one continuous read of the script. Alignment is a global
// edit-distance search with one extra move: jumping back (or ahead) to the start
// of any clip. That move is how retries, "sorry" restarts and skipped clips are
// explained. Pure and deterministic: no audio, no recogniser.

#include <cstdint>
#include <string>
#include <vector>

namespace speak {

inline constexpr const char* kUnknownWord = "[unk]";
inline constexpr const char* kSorryWord = "sorry";

struct ScriptClip {
    int index = 0;                    // SRT index
    std::vector<std::string> words;   // normalised match words
};

struct HeardWord {
    std::string text;                 // normalised; "[unk]" for unrecognised speech
    int64_t start_ms = 0;
    int64_t end_ms = 0;
};

struct AlignOptions {
    // Costs are in tenths of a word error.
    int sub_cost = 10;
    int ins_cost = 10;
    int del_cost = 10;
    int unk_cost = 5;       // [unk] standing in for a script word
    int unk_ins_cost = 8;   // [unk] with no script word to explain it
    int sorry_cost = 2;     // "sorry" that is not the next script word
    int jump_cost = 20;     // restart or skip to the start of a clip
    int tail_words = 2;     // an attempt reaches the end if it matches within the last N words
};

struct Attempt {
    int clip = 0;               // position in the clips vector
    int serial = 0;             // order in time
    int first_heard = 0;        // heard index of the first aligned word
    int last_heard = 0;         // heard index of the last aligned word
    int matched = 0;            // script words matched
    int length = 0;             // script words in the clip
    int unknown = 0;            // [unk] words aligned inside the attempt
    int extra = 0;              // heard words inside the attempt that match no script word
    bool reached_end = false;
    bool followed_by_sorry = false;
    bool contains_sorry = false;

    double completeness() const { return length > 0 ? static_cast<double>(matched) / length : 0.0; }
};

struct AlignmentResult {
    bool ok = false;
    int cost = 0;
    std::vector<Attempt> attempts;
    std::vector<int> sorry_heard;    // heard indices treated as the "sorry" command
};

AlignmentResult align(const std::vector<ScriptClip>& clips,
                      const std::vector<HeardWord>& heard,
                      const AlignOptions& options = {});

} // namespace speak
