#include "speak/selector.hpp"

#include <algorithm>

namespace speak {

std::string_view to_string(ClipState state) {
    switch (state) {
    case ClipState::accepted: return "accepted";
    case ClipState::needs_review: return "needs_review";
    case ClipState::missing: return "missing";
    }
    return "missing";
}

SelectionResult select_takes(std::size_t clip_count,
                             const AlignmentResult& alignment,
                             const SelectOptions& opt)
{
    SelectionResult out;
    out.clips.resize(clip_count);
    for (std::size_t c = 0; c < clip_count; ++c) out.clips[c].clip = static_cast<int>(c);
    out.attempts.resize(alignment.attempts.size());

    // Reason an attempt cannot be used as the clip's take, or empty when it can.
    auto ineligible = [&](const Attempt& a) -> std::string {
        if (a.contains_sorry) return "contains_sorry";
        if (a.followed_by_sorry) return "sorry";
        if (!a.reached_end) return "incomplete";
        if (a.completeness() < opt.review_min) return "low_match";
        return {};
    };

    std::vector<int> chosen(clip_count, -1);
    for (std::size_t k = 0; k < alignment.attempts.size(); ++k) {
        const auto& a = alignment.attempts[k];
        out.attempts[k].reason = ineligible(a);
        if (out.attempts[k].reason.empty()) chosen[a.clip] = static_cast<int>(k);   // latest eligible wins
    }

    for (std::size_t c = 0; c < clip_count; ++c) {
        auto& sel = out.clips[c];
        int pick = chosen[c];
        std::string fallback_note;

        if (pick < 0) {
            // No usable attempt: offer the most complete one that was not explicitly rejected.
            double best = -1.0;
            for (std::size_t k = 0; k < alignment.attempts.size(); ++k) {
                const auto& a = alignment.attempts[k];
                if (a.clip != static_cast<int>(c) || a.followed_by_sorry || a.contains_sorry) continue;
                if (a.completeness() > best) {
                    best = a.completeness();
                    pick = static_cast<int>(k);
                }
            }
            if (pick < 0) {
                sel.state = ClipState::missing;
                const bool any = std::any_of(alignment.attempts.begin(), alignment.attempts.end(),
                                             [&](const Attempt& a) { return a.clip == static_cast<int>(c); });
                sel.note = any ? "every attempt was rejected" : "not read";
                continue;
            }
            fallback_note = "only an incomplete attempt exists";
        }

        const auto& a = alignment.attempts[pick];
        sel.attempt = pick;
        out.attempts[pick].selected = true;
        out.attempts[pick].reason = "selected";

        if (!fallback_note.empty()) {
            sel.state = ClipState::needs_review;
            sel.note = fallback_note;
        } else if (a.completeness() < opt.accept_min) {
            sel.state = ClipState::needs_review;
            sel.note = "some words were not recognised (maybe a missed or mispronounced word)";
        } else if (a.unknown > opt.max_unknown) {
            sel.state = ClipState::needs_review;
            sel.note = "a word was not recognised (names or jargon often are)";
        } else if (a.extra > opt.max_extra) {
            sel.state = ClipState::needs_review;
            sel.note = "extra words inside the take";
        } else {
            sel.state = ClipState::accepted;
        }
    }

    for (std::size_t k = 0; k < alignment.attempts.size(); ++k) {
        auto& v = out.attempts[k];
        if (v.selected) continue;
        if (v.reason.empty()) v.reason = "superseded";
    }
    return out;
}

} // namespace speak
