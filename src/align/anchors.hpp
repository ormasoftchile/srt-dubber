#pragma once

// Known-timing anchors: cues whose text also appears in a reference SRT (for
// example cue slots whose times were computed from recorded takes) get those
// times instead of the measured ones, pinning the timeline against drift.

#include <string>
#include <vector>

#include "align/aligner.hpp"
#include "srt/parser.hpp"

namespace align {

// Overlay anchor timings on 'entries' (matching by normalized cue text) and
// keep the stream monotonic afterwards. Drift and overlap issues are appended
// to 'warnings'.
void apply_anchors(std::vector<srt::SrtEntry>& entries,
                   const std::vector<srt::SrtEntry>& anchors,
                   const AlignOptions& options,
                   std::vector<std::string>& warnings);

} // namespace align
