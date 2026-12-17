#include "speak/live_follower.hpp"

#include <algorithm>
#include <cmath>

#include "speech/text.hpp"

namespace speak {

namespace {

constexpr int kTail = 6;           // recent words compared with the script
constexpr int kBackWindow = 70;    // how far back a restart may jump
constexpr int kForwardWindow = 14; // how far ahead a skip may jump
constexpr int kSlack = 4;          // script words that may be skipped inside a window
constexpr double kForwardMin = 0.5;
constexpr double kBackwardMin = 0.75;

// A recogniser hears "in the" as "into" and "PRs" as "PR"; those must still count as the script word.
bool close_word(const std::string& heard, const std::string& script) {
    if (speech::words_match(heard, script)) return true;
    if (heard.size() + 1 == script.size() && script.compare(0, heard.size(), heard) == 0 && script.back() == 's') return true;  // pr / prs
    if (script.size() + 1 == heard.size() && heard.compare(0, script.size(), script) == 0 && heard.back() == 's') return true;  // prs / pr
    // Two short words run together: "in the" -> "into", "it is" -> "its".
    if (script.size() >= 2 && heard.size() > script.size() && heard.size() <= script.size() + 3 &&
        heard.compare(0, script.size(), script) == 0)
        return true;
    return false;
}

// Number of tail words that appear, in order, in the window of script words (skips allowed on both sides).
int common_words(const std::vector<std::string>& tail, const std::vector<std::string>& script, int from, int to) {
    const int n = static_cast<int>(tail.size());
    const int m = to - from;
    std::vector<std::vector<int>> dp(static_cast<std::size_t>(n) + 1, std::vector<int>(static_cast<std::size_t>(m) + 1, 0));
    for (int i = 1; i <= n; ++i)
        for (int j = 1; j <= m; ++j) {
            const bool same = close_word(tail[static_cast<std::size_t>(i - 1)], script[static_cast<std::size_t>(from + j - 1)]);
            dp[static_cast<std::size_t>(i)][static_cast<std::size_t>(j)] = same
                ? dp[static_cast<std::size_t>(i - 1)][static_cast<std::size_t>(j - 1)] + 1
                : std::max(dp[static_cast<std::size_t>(i - 1)][static_cast<std::size_t>(j)],
                           dp[static_cast<std::size_t>(i)][static_cast<std::size_t>(j - 1)]);
        }
    return dp[static_cast<std::size_t>(n)][static_cast<std::size_t>(m)];
}

} // namespace

LiveFollower::LiveFollower(std::vector<ScriptClip> clips) {
    for (std::size_t c = 0; c < clips.size(); ++c) {
        starts_.push_back(static_cast<int>(words_.size()));
        for (auto& w : clips[c].words) {
            words_.push_back(std::move(w));
            clip_of_.push_back(static_cast<int>(c));
        }
        ends_.push_back(static_cast<int>(words_.size()));
    }
    takes_.assign(clips.size(), 1);
    completed_.assign(clips.size(), false);
}

void LiveFollower::seek_to_clip(int clip) {
    if (starts_.empty()) return;
    clip = std::clamp(clip, 0, clip_count() - 1);
    state_.anchor = starts_[static_cast<std::size_t>(clip)];
    state_.clip = clip;
    state_.tracking = false;
}

void LiveFollower::apply_restart(int clip, bool by_sorry) {
    state_.anchor = starts_[static_cast<std::size_t>(clip)];
    completed_[static_cast<std::size_t>(clip)] = false;
    ++takes_[static_cast<std::size_t>(clip)];
    state_.retry = true;
    state_.sorry = by_sorry;
    state_.retried_clip = clip;
    state_.tracking = true;
    pending_sorry_ = false;
    mark_progress();
}

const LiveState& LiveFollower::utterance_finished() {
    state_.retry = false;
    state_.sorry = false;
    state_.retried_clip = -1;
    if (pending_sorry_ && word_count() > 0) {
        // The utterance ended on the "sorry": it was a command for the clip read just before it.
        const int affected = clip_of_[static_cast<std::size_t>(std::max(pending_sorry_script_pos_ - 1, 0))];
        apply_restart(affected, true);
    }
    sorry_seen_ = 0;
    pending_sorry_ = false;
    return state_;
}

void LiveFollower::mark_progress() {
    const int n = word_count();
    state_.anchor = std::clamp(state_.anchor, 0, n);
    state_.clip = n == 0 ? 0 : clip_of_[static_cast<std::size_t>(std::min(state_.anchor, n - 1))];
    for (int c = 0; c < clip_count(); ++c)
        if (state_.anchor >= ends_[static_cast<std::size_t>(c)]) completed_[static_cast<std::size_t>(c)] = true;
}

const LiveState& LiveFollower::update(const std::vector<std::string>& heard) {
    state_.retry = false;
    state_.sorry = false;
    state_.retried_clip = -1;
    const int n = word_count();
    if (n == 0) return state_;

    // A "sorry" the script expects next is narration only if the following word continues the script.
    if (pending_sorry_) {
        std::size_t si = heard.size();
        for (std::size_t i = heard.size(); i-- > 0;)
            if (heard[i] == kSorryWord) { si = i; break; }
        if (si + 1 < heard.size()) {
            const int next_script = pending_sorry_script_pos_ + 1;
            const bool continues = next_script < n &&
                                   close_word(heard[si + 1], words_[static_cast<std::size_t>(next_script)]);
            if (continues) {
                pending_sorry_ = false;                      // it was narration
            } else {
                const int affected = clip_of_[static_cast<std::size_t>(std::max(pending_sorry_script_pos_ - 1, 0))];
                apply_restart(affected, true);               // a command; the words after it are the retry
                std::vector<std::string> after(heard.begin() + static_cast<std::ptrdiff_t>(si) + 1, heard.end());
                const bool restarted = state_.retry;
                update(after);
                state_.retry = state_.retry || restarted;
                state_.sorry = true;
                state_.retried_clip = affected;
                return state_;
            }
        } else {
            return state_;                                   // still waiting to see what follows
        }
    }

    // "sorry" restarts the clip being read, unless the script itself says "sorry" shortly ahead.
    int sorry_count = 0;
    for (const auto& w : heard) sorry_count += w == kSorryWord;
    if (sorry_count > sorry_seen_) {
        sorry_seen_ = sorry_count;
        int expected_at = -1;
        for (int k = state_.anchor; k < std::min(n, state_.anchor + 4); ++k)
            if (words_[static_cast<std::size_t>(k)] == kSorryWord) { expected_at = k; break; }
        if (!heard.empty() && heard.back() == kSorryWord) {
            if (expected_at >= 0) {
                pending_sorry_ = true;                       // narration or command: decided by what comes next
                pending_sorry_script_pos_ = expected_at;
                return state_;
            }
            apply_restart(clip_of_[static_cast<std::size_t>(std::max(state_.anchor - 1, 0))], true);
            return state_;
        }
    }

    // Recent words, without commands or unrecognised sounds.
    std::vector<std::string> tail;
    for (const auto& w : heard) {
        if (w == kUnknownWord) continue;
        if (w == kSorryWord) {
            bool expected = false;
            for (int k = state_.anchor; k < std::min(n, state_.anchor + 4); ++k)
                expected = expected || words_[static_cast<std::size_t>(k)] == kSorryWord;
            if (!expected) continue;
        }
        tail.push_back(w);
    }
    if (tail.size() > static_cast<std::size_t>(kTail)) tail.erase(tail.begin(), tail.end() - kTail);
    if (tail.empty()) return state_;

    // One new word: the next script word, or one a word or two ahead when the recogniser swallowed the ones between.
    if (tail.size() == 1) {
        for (int k = 0; k < 3 && state_.anchor + k < n; ++k) {
            if (close_word(tail[0], words_[static_cast<std::size_t>(state_.anchor + k)])) {
                state_.anchor += k + 1;
                state_.tracking = true;
                mark_progress();
                break;
            }
        }
        return state_;
    }

    const int len = static_cast<int>(tail.size());
    const int lo = std::max(1, state_.anchor - kBackWindow);
    const int hi = std::min(n, state_.anchor + kForwardWindow + len);
    int best_end = -1;
    double best_score = -1;
    for (int p = lo; p <= hi; ++p) {
        // The position must come right after a word that was actually heard (one of the last two).
        const auto& last = words_[static_cast<std::size_t>(p - 1)];
        const bool ends_on_heard = close_word(tail[static_cast<std::size_t>(len - 1)], last) ||
                                   (len >= 2 && close_word(tail[static_cast<std::size_t>(len - 2)], last));
        if (!ends_on_heard) continue;

        const int from = std::max(0, p - (len + kSlack));
        const int common = common_words(tail, words_, from, p);
        const double score = static_cast<double>(common) / len;
        const bool backward = p < state_.anchor;
        if (common < (backward ? 3 : 2) || score < (backward ? kBackwardMin : kForwardMin)) continue;

        const double bonus = close_word(tail[static_cast<std::size_t>(len - 1)], last) ? 0.05 : 0.0;
        const double adjusted = score + bonus - 0.004 * std::abs(p - state_.anchor) - (backward ? 0.02 : 0.0);
        if (adjusted > best_score || (adjusted == best_score && p > best_end)) {
            best_score = adjusted;
            best_end = p;
        }
    }

    if (best_end < 0) {
        state_.tracking = false;
        return state_;
    }

    const int previous = state_.anchor;
    state_.anchor = best_end;
    state_.tracking = true;

    // Going back to near the start of a clip is a restart of that clip.
    if (best_end < previous - 1) {
        const int c = clip_of_[static_cast<std::size_t>(std::max(best_end - 1, 0))];
        if (best_end - starts_[static_cast<std::size_t>(c)] <= len + 1) {
            completed_[static_cast<std::size_t>(c)] = false;
            ++takes_[static_cast<std::size_t>(c)];
            state_.retry = true;
            state_.retried_clip = c;
        }
    }
    mark_progress();
    return state_;
}

} // namespace speak
