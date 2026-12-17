#include <chrono>
#include <cstdio>
#include <map>
#include <set>
#include <string>

#include "speak/aligner.hpp"
#include "speak/selector.hpp"
#include "speak_scenarios.hpp"
#include "speech/text.hpp"

static int failures = 0;

#define ASSERT_TRUE(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "FAIL: %s:%d  %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (false)

#define ASSERT_EQ(actual, expected) do { \
    const auto a_ = (actual); const auto e_ = (expected); \
    if (a_ != e_) { \
        std::fprintf(stderr, "FAIL: %s:%d  %s (%lld) != %s (%lld)\n", __FILE__, __LINE__, #actual, \
                     static_cast<long long>(a_), #expected, static_cast<long long>(e_)); \
        ++failures; \
    } \
} while (false)

struct Run {
    sim::Transcript transcript;
    speak::AlignmentResult alignment;
    speak::SelectionResult selection;
    sim::Score score;
    double seconds = 0;
};

static Run run(const sim::Scenario& s) {
    Run r;
    r.transcript = sim::recognise(s.reader, s.noise);
    const auto start = std::chrono::steady_clock::now();
    r.alignment = speak::align(sim::clips_of(s.reader), r.transcript.heard);
    r.selection = speak::select_takes(s.reader.script().size(), r.alignment);
    r.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    r.score = sim::score(s.reader, r.transcript, r.alignment, r.selection);
    return r;
}

static void test_text_normalisation() {
    using speech::match_words;
    ASSERT_TRUE((match_words("Pull Requests \xE2\x80\x94 the new review") ==
                 std::vector<std::string>{"pull", "requests", "the", "new", "review"}));
    ASSERT_TRUE((match_words("your team's PRs, in the same list.") ==
                 std::vector<std::string>{"your", "teams", "prs", "in", "the", "same", "list"}));
    ASSERT_TRUE((match_words("Layout A: every file\xE2\x80\xA6") ==
                 std::vector<std::string>{"layout", "a", "every", "file"}));
    ASSERT_TRUE((match_words("chapter 12") == std::vector<std::string>{"chapter", "twelve"}));
    ASSERT_TRUE((match_words("1204") == std::vector<std::string>{"one", "thousand", "two", "hundred", "four"}));
    ASSERT_TRUE(speech::words_match("reviewed", "reviews") == false);
    ASSERT_TRUE(speech::words_match("chapters", "chapter"));
    ASSERT_TRUE(!speech::words_match("the", "he"));
}

static void check_common(const sim::Scenario& s, const Run& r) {
    // Every attempt that is not selected carries a stored reason (D1.8).
    static const std::set<std::string> allowed = {"selected", "superseded", "sorry", "contains_sorry",
                                                  "incomplete", "low_match"};
    for (const auto& v : r.selection.attempts) {
        ASSERT_TRUE(allowed.contains(v.reason));
        ASSERT_TRUE(v.selected == (v.reason == "selected"));
    }
    ASSERT_EQ(r.selection.clips.size(), s.reader.script().size());
    // Whatever was selected must be the attempt the speaker actually made for that clip.
    ASSERT_EQ(r.score.attempt_correct, r.score.with_truth_attempt);
}

static void test_scenarios(std::map<std::string, sim::Score>& scores) {
    const auto all = sim::all_scenarios();
    ASSERT_EQ(all.size(), std::size_t{18});

    for (const auto& s : all) {
        const Run r = run(s);
        scores[s.id] = r.score;
        ASSERT_TRUE(r.alignment.ok);
        check_common(s, r);
        const auto& sc = r.score;

        if (s.id == "S01" || s.id == "S02" || s.id == "S03" || s.id == "S04" || s.id == "S09" || s.id == "S16") {
            ASSERT_EQ(sc.false_accept, 0);
            ASSERT_EQ(sc.false_reject, 0);
            ASSERT_EQ(sc.repair, 0);
        }
        if (s.id == "S05") {                         // two clips with mispronounced words are flagged
            ASSERT_EQ(sc.false_accept, 0);
            ASSERT_EQ(sc.repair, 2);
        }
        if (s.id == "S06") {                         // known limit: one skipped word in a 9-word clip is not detected
            ASSERT_EQ(sc.false_accept, 1);
            ASSERT_EQ(sc.repair, 1);
        }
        if (s.id == "S07") {
            ASSERT_EQ(sc.false_accept, 0);
            ASSERT_EQ(sc.false_reject, 0);
            ASSERT_EQ(sc.repair, 2);
            ASSERT_TRUE(r.selection.clips[1].state == speak::ClipState::missing);
            ASSERT_TRUE(r.selection.clips[4].state == speak::ClipState::missing);
        }
        if (s.id == "S08") {
            ASSERT_EQ(sc.false_accept, 0);
            ASSERT_EQ(sc.repair, 2);
        }
        if (s.id == "S09") {
            ASSERT_TRUE(r.alignment.attempts.size() > s.reader.script().size());
        }
        if (s.id == "S10") {
            ASSERT_EQ(sc.repair, 0);
            ASSERT_EQ(r.alignment.sorry_heard.size(), std::size_t{2});
        }
        if (s.id == "S11") {
            ASSERT_EQ(sc.repair, 0);
            ASSERT_EQ(sc.false_accept, 0);
            ASSERT_EQ(r.alignment.sorry_heard.size(), std::size_t{5});
        }
        if (s.id == "S12") {
            ASSERT_EQ(sc.repair, 0);
            ASSERT_EQ(r.alignment.sorry_heard.size(), std::size_t{1});   // narration "sorry" is not a command
        }
        if (s.id == "S13") {
            ASSERT_EQ(sc.false_accept, 0);
        }
        if (s.id == "S14") {
            ASSERT_EQ(sc.false_accept, 0);
            ASSERT_EQ(sc.repair, 3);
            ASSERT_TRUE(r.selection.clips[5].state == speak::ClipState::needs_review);
            ASSERT_TRUE(r.selection.clips[6].state == speak::ClipState::missing);
        }
        if (s.id == "S15") {                         // recording starts at clip 6
            ASSERT_EQ(sc.false_accept, 0);
            ASSERT_EQ(sc.repair, 5);
            for (int c = 5; c < 8; ++c) ASSERT_TRUE(r.selection.clips[c].state == speak::ClipState::accepted);
        }
        if (s.id == "S17") {                         // same input, same output
            const Run again = run(s);
            ASSERT_EQ(again.alignment.cost, r.alignment.cost);
            ASSERT_EQ(again.alignment.attempts.size(), r.alignment.attempts.size());
            for (std::size_t k = 0; k < r.alignment.attempts.size(); ++k) {
                ASSERT_EQ(again.alignment.attempts[k].first_heard, r.alignment.attempts[k].first_heard);
                ASSERT_EQ(again.alignment.attempts[k].last_heard, r.alignment.attempts[k].last_heard);
                ASSERT_EQ(again.alignment.attempts[k].matched, r.alignment.attempts[k].matched);
            }
            ASSERT_EQ(sc.repair, 0);
        }
        if (s.id == "S18") {
            ASSERT_EQ(sc.false_accept, 0);
            std::printf("S18: %zu heard words aligned in %.2f s\n", r.transcript.heard.size(), r.seconds);
        }
    }
}

static void print_metrics(const std::map<std::string, sim::Score>& scores) {
    const auto all = sim::all_scenarios();
    std::printf("\n%-4s %-44s %6s %9s %5s %5s %6s\n", "id", "scenario", "clips", "attempt%", "FA", "FR", "repair");
    for (const auto& s : all) {
        const auto& sc = scores.at(s.id);
        const double acc = sc.with_truth_attempt ? 100.0 * sc.attempt_correct / sc.with_truth_attempt : 100.0;
        std::printf("%-4s %-44s %6d %8.1f%% %5d %5d %6d\n", s.id.c_str(), s.name.c_str(), sc.clips, acc,
                    sc.false_accept, sc.false_reject, sc.repair);
    }
}

int main() {
    std::map<std::string, sim::Score> scores;
    test_text_normalisation();
    test_scenarios(scores);
    print_metrics(scores);

    if (failures == 0) {
        std::printf("\nAll speak scenario tests passed.\n");
        return 0;
    }
    return 1;
}
