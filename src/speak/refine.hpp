#pragma once

// Second recognition pass.
//
// Pass 1 recognises the whole recording against the whole script. Clips whose
// words were all heard are anchors and are left alone. For every other selected
// clip, the window pass 1 located (plus some context on each side) is
// recognised again against only that clip's own words, which is a much easier
// problem. The new words replace the pass-1 words inside the clip's cut range
// and the whole transcript is then aligned again by the caller.
//
// Measured on 18 real takes: script words matched rose from 86% to 94%, and on
// recordings with deliberately wrong or skipped words the changed words stayed
// unrecognised (no hallucination).

#include <functional>
#include <vector>

#include "speak/aligner.hpp"
#include "speak/segmenter.hpp"
#include "speak/selector.hpp"

namespace speak {

// Recognises [start_ms, end_ms) of the recording against the words of clip
// `clip` (position in the clips vector). Returned times are relative to the
// start of the recording.
using WindowRecogniser =
    std::function<std::vector<HeardWord>(std::size_t clip, int64_t start_ms, int64_t end_ms)>;

struct RefineOptions {
    int pad_ms = 300;   // context recognised on each side of the clip
};

struct RefineResult {
    std::vector<HeardWord> heard;   // transcript after the second pass
    int anchors = 0;                // clips left alone
    int refined = 0;                // clips recognised again
};

RefineResult refine_transcript(const std::vector<ScriptClip>& clips,
                               const std::vector<HeardWord>& first_pass,
                               const Audio& audio,
                               const WindowRecogniser& recognise,
                               const AlignOptions& align_options = {},
                               const SelectOptions& select_options = {},
                               const CutOptions& cut_options = {},
                               const RefineOptions& options = {});

} // namespace speak
