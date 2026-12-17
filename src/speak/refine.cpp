#include "speak/refine.hpp"

#include <algorithm>

namespace speak {

RefineResult refine_transcript(const std::vector<ScriptClip>& clips,
                               const std::vector<HeardWord>& first_pass,
                               const Audio& audio,
                               const WindowRecogniser& recognise,
                               const AlignOptions& align_options,
                               const SelectOptions& select_options,
                               const CutOptions& cut_options,
                               const RefineOptions& options)
{
    RefineResult out;
    out.heard = first_pass;

    const auto alignment = align(clips, first_pass, align_options);
    if (!alignment.ok) return out;
    const auto selection = select_takes(clips.size(), alignment, select_options);
    const auto cuts = compute_cuts(first_pass, alignment.attempts, audio, cut_options);
    const int64_t total = audio.duration_ms();

    struct Replacement {
        int64_t from, to;
        std::vector<HeardWord> words;
    };
    std::vector<Replacement> replacements;

    for (std::size_t c = 0; c < clips.size(); ++c) {
        const auto& sel = selection.clips[c];
        if (sel.attempt < 0) continue;                        // not read: nothing to improve
        const auto& a = alignment.attempts[static_cast<std::size_t>(sel.attempt)];
        if (a.matched == a.length && a.unknown == 0 && a.extra == 0) {
            ++out.anchors;                                    // every word heard: an anchor
            continue;
        }
        const auto& cut = cuts[static_cast<std::size_t>(sel.attempt)];
        const int64_t w0 = std::max<int64_t>(0, cut.start_ms - options.pad_ms);
        const int64_t w1 = std::min<int64_t>(total, cut.end_ms + options.pad_ms);
        if (w1 <= w0) continue;

        Replacement r{cut.start_ms, cut.end_ms, {}};
        for (auto& w : recognise(c, w0, w1))
            if (w.start_ms >= r.from && w.start_ms < r.to) r.words.push_back(std::move(w));
        if (r.words.empty()) continue;                        // keep pass 1 rather than lose the clip
        replacements.push_back(std::move(r));
        ++out.refined;
    }

    // Replace pass-1 words inside each refined cut range with the pass-2 words.
    for (const auto& r : replacements) {
        std::erase_if(out.heard, [&](const HeardWord& w) { return w.start_ms >= r.from && w.start_ms < r.to; });
        out.heard.insert(out.heard.end(), r.words.begin(), r.words.end());
    }
    std::stable_sort(out.heard.begin(), out.heard.end(),
                     [](const HeardWord& a, const HeardWord& b) { return a.start_ms < b.start_ms; });
    return out;
}

} // namespace speak
