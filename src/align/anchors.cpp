#include "align/anchors.hpp"

#include <cstdlib>
#include <utility>

#include "align/text_normalize.hpp"

namespace align {
namespace {

// Anchor matching key: normalized words joined by single spaces.
std::string cue_key(const std::string& text)
{
    std::string key;
    for (const auto& w : match_words(text)) {
        if (!key.empty()) {
            key += ' ';
        }
        key += w;
    }
    return key;
}

} // namespace

void apply_anchors(std::vector<srt::SrtEntry>& entries,
                   const std::vector<srt::SrtEntry>& anchors,
                   const AlignOptions& options,
                   std::vector<std::string>& warnings)
{
    struct Anchor {
        int64_t start_ms = 0;
        int64_t end_ms = 0;
    };
    std::vector<Anchor> by_cue(entries.size());
    std::vector<bool> has_anchor(entries.size(), false);

    // First anchor for a given text wins; cues match by normalized text.
    std::vector<std::pair<std::string, Anchor>> table;
    table.reserve(anchors.size());
    for (const auto& a : anchors) {
        table.emplace_back(cue_key(a.text), Anchor{ a.start_ms, a.end_ms });
    }

    for (size_t i = 0; i < entries.size(); ++i) {
        const std::string key = cue_key(entries[i].text);
        if (key.empty()) {
            continue;
        }
        for (const auto& [text, anchor] : table) {
            if (text == key) {
                by_cue[i] = anchor;
                has_anchor[i] = true;

                const auto drift = std::llabs(entries[i].start_ms - anchor.start_ms);
                if (drift > 750) {
                    warnings.push_back(
                        "cue " + std::to_string(i + 1) +
                        ": measured start " + std::to_string(entries[i].start_ms) +
                        " ms differs from anchor " + std::to_string(anchor.start_ms) +
                        " ms - check the anchor matches this recording");
                }
                break;
            }
        }
    }

    for (size_t i = 0; i < entries.size(); ++i) {
        if (has_anchor[i]) {
            entries[i].start_ms = by_cue[i].start_ms;
            entries[i].end_ms = by_cue[i].end_ms;
        }
    }

    // Keep the stream monotonic: trim ends that collide with the next start.
    for (size_t i = 0; i + 1 < entries.size(); ++i) {
        const int64_t latest_end = entries[i + 1].start_ms - options.min_gap_ms;
        if (entries[i].end_ms > latest_end) {
            if (latest_end > entries[i].start_ms) {
                entries[i].end_ms = latest_end;
            } else {
                warnings.push_back(
                    "cue " + std::to_string(i + 1) +
                    ": anchor timings overlap the next cue; left as-is");
            }
        }
    }
}

} // namespace align
