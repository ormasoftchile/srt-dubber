#pragma once

// Chooses one take per clip from the aligned attempts.
//
// Policy: the latest attempt that is complete and was not rejected by "sorry"
// wins; earlier attempts are kept as candidates. Every attempt that is not
// selected carries a reason.

#include <string>
#include <vector>

#include "speak/aligner.hpp"

namespace speak {

enum class ClipState { accepted, needs_review, missing };

struct SelectOptions {
    double accept_min = 0.85;       // completeness needed for "accepted"
    double review_min = 0.50;       // below this an attempt is not eligible at all
    int max_unknown = 0;            // [unk] sounds tolerated inside an accepted take
    int max_extra = 0;              // extra words tolerated inside an accepted take
};

struct Selection {
    int clip = 0;                   // position in the clips vector
    ClipState state = ClipState::missing;
    int attempt = -1;               // index into AlignmentResult::attempts, -1 when missing
    std::string note;               // why the clip needs review or is missing
};

struct AttemptVerdict {
    bool selected = false;
    std::string reason;             // "selected", "superseded", "sorry", "contains_sorry", "incomplete", "low_match"
};

struct SelectionResult {
    std::vector<Selection> clips;           // one per script clip
    std::vector<AttemptVerdict> attempts;   // one per attempt
};

SelectionResult select_takes(std::size_t clip_count,
                             const AlignmentResult& alignment,
                             const SelectOptions& options = {});

std::string_view to_string(ClipState state);

} // namespace speak
