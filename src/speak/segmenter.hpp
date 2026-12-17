#pragma once

// Turns aligned attempts into audio cut points and extracted clips.
//
// Measured on real speech (M0 spike): recogniser word START times are accurate
// to about +/-40 ms, word END times are early by 145-250 ms on average. Cuts are
// therefore anchored on the start of the next heard word, never on a word end.

#include <cstdint>
#include <span>
#include <vector>

#include "speak/aligner.hpp"
#include "speak/wav_io.hpp"

namespace speak {

struct CutOptions {
    int pre_roll_ms = 20;         // cut this long before the next word starts
    int tail_ms = 800;            // trailing audio kept when nothing follows soon
    int long_gap_ms = 1200;       // a longer gap to the next word counts as "nothing follows"
    int fade_ms = 3;              // edge fade applied to extracted clips
    // A cut is "inside speech" when its level exceeds both of these:
    double speech_ratio = 0.01;   // fraction of the take's loud-frame level (about -40 dB)
    double floor_factor = 3.0;    // multiple of the recording's noise floor
};

struct Cut {
    int64_t start_ms = 0;
    int64_t end_ms = 0;
    bool flagged = false;         // a cut landed inside speech
    double start_level = 0;       // RMS at the cut
    double end_level = 0;
    double limit = 0;             // level above which a cut counts as inside speech
};

// One Cut per attempt, in the same order as `attempts`.
std::vector<Cut> compute_cuts(std::span<const HeardWord> heard,
                              std::span<const Attempt> attempts,
                              const Audio& audio,
                              const CutOptions& options = {});

// Copies [cut.start_ms, cut.end_ms) out of `audio`, snapped to zero crossings and faded.
std::vector<float> extract_clip(const Audio& audio, const Cut& cut, const CutOptions& options = {});

} // namespace speak
