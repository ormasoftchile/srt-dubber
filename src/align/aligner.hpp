#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Offline forced alignment: map a known cue script (texts in spoken order)
// onto the timeline of a finished recording by matching it against the timed
// words of an ASR pass. Produces one start/end pair per cue; the cue texts
// themselves are never altered.
namespace align {

// A timed word from the speech recognizer.
struct AsrWord {
    std::string text;
    double start_s = 0.0;
    double end_s = 0.0;
};

// Resulting timing for one cue.
struct CueTiming {
    int64_t start_ms = 0;
    int64_t end_ms = 0;
    // false: the cue has no recognizable speech of its own and its timing was
    // interpolated between the neighbouring matched cues.
    bool matched = false;
    // true: the cue's speech is not present in the media at all (typically
    // material cut from the edit). Such cues are never interpolated.
    bool absent = false;
};

struct AlignStats {
    int cue_count = 0;
    int matched_cues = 0;
    int absent_cues = 0;
    int script_words = 0;
    int asr_words = 0;
    int matched_words = 0;
};

struct AlignResult {
    std::vector<CueTiming> cues;
    AlignStats stats;
};

struct AlignOptions {
    // Spoken padding appended to each cue's end (breath before the next cue).
    int tail_pad_ms = 120;
    // Never emit a cue shorter than this.
    int min_cue_ms = 250;
    // Keep at least this much space between consecutive cues.
    int min_gap_ms = 30;
    // Media duration in seconds (0 = unknown). With it, trailing runs of
    // unmatched cues can also be classified as absent.
    double media_duration_s = 0.0;
};

// Align cue texts (in spoken order) against timed ASR words. Cue count is
// preserved 1:1; timings are interpolated for cues without matched speech.
// The result is empty when either side has no words.
AlignResult align_cues(const std::vector<std::string>& cue_texts,
                       const std::vector<AsrWord>& asr_words,
                       const AlignOptions& options = {});

} // namespace align
