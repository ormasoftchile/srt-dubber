#include "align/aligner.hpp"
#include "align/text_normalize.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace align {
namespace {

constexpr int kGapCost = 2;      // one unmatched word (script side or ASR side)
constexpr int kMaxCost = 60000;  // DP cell ceiling (fits uint16_t)

struct ScriptWord {
    std::string text;
    int cue = 0;
};

struct AsrMatchWord {
    std::string text;
    double start_s = 0.0;
    double end_s = 0.0;
};

// Script side: every cue contributes its words in order; each word remembers
// which cue it belongs to so word matches can be folded into cue timings.
std::vector<ScriptWord> build_script_words(const std::vector<std::string>& cue_texts)
{
    std::vector<ScriptWord> out;
    for (size_t c = 0; c < cue_texts.size(); ++c) {
        for (auto& w : match_words(cue_texts[c])) {
            out.push_back({ std::move(w), static_cast<int>(c) });
        }
    }
    return out;
}

// ASR side: normalize words while keeping their times. A recognized token that
// expands to several match words (e.g. "42" -> "forty two") shares the token's
// time span evenly between its match words.
std::vector<AsrMatchWord> build_asr_words(const std::vector<AsrWord>& asr_words)
{
    std::vector<AsrMatchWord> out;
    for (const auto& w : asr_words) {
        auto subs = match_words(w.text);
        if (subs.empty()) {
            continue;
        }
        const double span = std::max(0.0, w.end_s - w.start_s);
        for (size_t i = 0; i < subs.size(); ++i) {
            AsrMatchWord m;
            m.text = std::move(subs[i]);
            m.start_s = w.start_s + span * (static_cast<double>(i) / subs.size());
            m.end_s = w.start_s + span * (static_cast<double>(i + 1) / subs.size());
            out.push_back(std::move(m));
        }
    }
    return out;
}

// Needleman-Wunsch style word alignment (global, monotonic): every script word
// is either paired with an ASR word or skipped, and vice versa. Costs mirror
// edit distance with a fuzzy substitution discount. Returns for each script
// word the index of its ASR word, or -1 when unmatched. Ties prefer pairing.
std::vector<int> align_words(const std::vector<ScriptWord>& script,
                             const std::vector<AsrMatchWord>& asr)
{
    const size_t n = script.size();
    const size_t m = asr.size();
    std::vector<int> mapping(n, -1);
    if (n == 0 || m == 0) {
        return mapping;
    }

    const size_t cols = m + 1;
    std::vector<uint16_t> cost((n + 1) * cols, 0);
    std::vector<uint8_t> back((n + 1) * cols, 0);  // 0=diag, 1=up, 2=left

    for (size_t i = 1; i <= n; ++i)
        cost[i * cols] = static_cast<uint16_t>(std::min<int>(kMaxCost, kGapCost * static_cast<int>(i)));
    for (size_t j = 1; j <= m; ++j)
        cost[j] = static_cast<uint16_t>(std::min<int>(kMaxCost, kGapCost * static_cast<int>(j)));

    for (size_t i = 1; i <= n; ++i) {
        for (size_t j = 1; j <= m; ++j) {
            const int diag = cost[(i - 1) * cols + (j - 1)] +
                             substitution_cost(script[i - 1].text, asr[j - 1].text);
            const int up = cost[(i - 1) * cols + j] + kGapCost;
            const int left = cost[i * cols + (j - 1)] + kGapCost;

            int best = diag;
            uint8_t step = 0;
            if (up < best) {
                best = up;
                step = 1;
            }
            if (left < best) {
                best = left;
                step = 2;
            }
            cost[i * cols + j] = static_cast<uint16_t>(std::min(best, kMaxCost));
            back[i * cols + j] = step;
        }
    }

    size_t i = n;
    size_t j = m;
    while (i > 0 && j > 0) {
        switch (back[i * cols + j]) {
            case 0:
                mapping[i - 1] = static_cast<int>(j - 1);
                --i;
                --j;
                break;
            case 1:
                --i;
                break;
            default:
                --j;
                break;
        }
    }

    return mapping;
}

} // namespace

AlignResult align_cues(const std::vector<std::string>& cue_texts,
                       const std::vector<AsrWord>& asr_words,
                       const AlignOptions& options)
{
    AlignResult result;
    result.cues.resize(cue_texts.size());
    result.stats.cue_count = static_cast<int>(cue_texts.size());
    if (cue_texts.empty() || asr_words.empty()) {
        return result;
    }

    const auto script = build_script_words(cue_texts);
    const auto asr = build_asr_words(asr_words);
    result.stats.script_words = static_cast<int>(script.size());
    result.stats.asr_words = static_cast<int>(asr.size());
    if (script.empty() || asr.empty()) {
        return result;
    }

    const auto mapping = align_words(script, asr);

    // Fold word matches into per-cue first/last matched ASR word.
    std::vector<int> first_asr(cue_texts.size(), -1);
    std::vector<int> last_asr(cue_texts.size(), -1);
    for (size_t i = 0; i < script.size(); ++i) {
        const int j = mapping[i];
        if (j < 0) {
            continue;
        }
        ++result.stats.matched_words;
        const int cue = script[i].cue;
        if (first_asr[cue] < 0) {
            first_asr[cue] = j;
        }
        last_asr[cue] = j;
    }

    // Raw word-derived timings (seconds) before padding and clamping.
    std::vector<double> start_s(cue_texts.size(), -1.0);
    std::vector<double> speech_end_s(cue_texts.size(), -1.0);
    for (size_t c = 0; c < cue_texts.size(); ++c) {
        if (first_asr[c] < 0) {
            continue;
        }
        start_s[c] = asr[first_asr[c]].start_s;
        speech_end_s[c] = asr[last_asr[c]].end_s;
        ++result.stats.matched_cues;
    }

    // Script words per cue, for speech-time estimates.
    std::vector<int> words_per_cue(cue_texts.size(), 0);
    for (const auto& word : script) {
        ++words_per_cue[word.cue];
    }

    // Runs of unmatched cues are classified before interpolating: when the
    // window between the neighbouring matched cues could not plausibly hold
    // the run's speech, that material is simply not in the media (typically
    // cut from the edit). Squeezing it into the window would produce absurd
    // cue times, so those cues are marked absent and left unplaced.
    constexpr double kSecondsPerWord = 0.30;   // measured speaking rate
    constexpr double kMinFillRatio = 0.5;      // window must hold >= 50%
    std::vector<bool> absent(cue_texts.size(), false);
    for (size_t lo = 0; lo < cue_texts.size();) {
        if (start_s[lo] >= 0.0) {
            ++lo;
            continue;
        }
        size_t hi = lo;
        while (hi + 1 < cue_texts.size() && start_s[hi + 1] < 0.0) {
            ++hi;
        }

        // Window between the neighbouring matched cues (media edges bound
        // the run when it starts or ends the timeline).
        double gap_start = 0.0;
        for (int p = static_cast<int>(lo) - 1; p >= 0; --p) {
            if (start_s[p] >= 0.0) {
                gap_start = speech_end_s[p];
                break;
            }
        }
        double gap_end = options.media_duration_s;
        bool window_known = options.media_duration_s > 0.0;
        for (size_t q = hi + 1; q < cue_texts.size(); ++q) {
            if (start_s[q] >= 0.0) {
                gap_end = start_s[q];
                window_known = true;
                break;
            }
        }

        int run_words = 0;
        for (size_t c = lo; c <= hi; ++c) {
            run_words += words_per_cue[c];
        }
        const double required_s = run_words * kSecondsPerWord;
        const double window_s = std::max(0.0, gap_end - gap_start);

        if (window_known && window_s < required_s * kMinFillRatio) {
            for (size_t c = lo; c <= hi; ++c) {
                absent[c] = true;
                ++result.stats.absent_cues;
            }
        }
        lo = hi + 1;
    }

    // Interpolate unmatched (but present) cues between their matched
    // neighbours so the cue stream keeps flowing where speech exists.
    for (size_t c = 0; c < cue_texts.size(); ++c) {
        if (start_s[c] >= 0.0 || absent[c]) {
            continue;
        }

        // Nearest matched neighbours.
        int prev = -1;
        for (int p = static_cast<int>(c) - 1; p >= 0; --p) {
            if (start_s[p] >= 0.0) {
                prev = p;
                break;
            }
        }
        int next = -1;
        for (size_t q = c + 1; q < cue_texts.size(); ++q) {
            if (start_s[q] >= 0.0) {
                next = static_cast<int>(q);
                break;
            }
        }

        // Count unmatched cues in this stretch (including this one) so the
        // free time can be shared out evenly.
        const int lo = prev + 1;
        const int hi = next < 0 ? static_cast<int>(cue_texts.size()) : next;
        const int run = std::max(1, hi - lo);
        const int slot = static_cast<int>(c) - lo;

        constexpr double kDefaultCueS = 1.5;
        if (prev >= 0 && next >= 0) {
            const double gap_start = speech_end_s[prev];
            const double gap_end = start_s[next];
            const double span = std::max(0.0, gap_end - gap_start) / run;
            start_s[c] = gap_start + span * slot;
            speech_end_s[c] = start_s[c] + span;
        } else if (prev >= 0) {
            start_s[c] = speech_end_s[prev] + 0.3 + kDefaultCueS * slot;
            speech_end_s[c] = start_s[c] + kDefaultCueS;
        } else if (next >= 0) {
            speech_end_s[c] = start_s[next] - 0.3 - kDefaultCueS * (run - 1 - slot);
            start_s[c] = speech_end_s[c] - kDefaultCueS;
        } else {
            start_s[c] = kDefaultCueS * slot;
            speech_end_s[c] = start_s[c] + kDefaultCueS;
        }
    }

    // Final pass: pad tails, keep cues monotonic and non-overlapping. Absent
    // cues are collapsed at the current boundary without consuming timeline.
    const double tail_pad = options.tail_pad_ms / 1000.0;
    const double min_cue = options.min_cue_ms / 1000.0;
    const double min_gap = options.min_gap_ms / 1000.0;

    double prev_end = -min_gap;
    for (size_t c = 0; c < cue_texts.size(); ++c) {
        if (absent[c]) {
            const int64_t at = std::llround(std::max(0.0, prev_end) * 1000.0);
            result.cues[c].start_ms = at;
            result.cues[c].end_ms = at;
            result.cues[c].matched = false;
            result.cues[c].absent = true;
            continue;
        }

        double start = std::max(start_s[c], prev_end + min_gap);
        double end = std::max(speech_end_s[c] + tail_pad, start + min_cue);

        // Shrink the tail back when the next placed cue's speech starts soon.
        for (size_t q = c + 1; q < cue_texts.size(); ++q) {
            if (start_s[q] < 0.0) {
                continue;
            }
            const double cap = start_s[q] - min_gap;
            if (cap >= start + min_cue) {
                end = std::min(end, cap);
            }
            break;
        }

        result.cues[c].start_ms = std::llround(start * 1000.0);
        result.cues[c].end_ms = std::llround(end * 1000.0);
        result.cues[c].matched = first_asr[c] >= 0;
        result.cues[c].absent = false;
        prev_end = end;
    }

    return result;
}

} // namespace align
