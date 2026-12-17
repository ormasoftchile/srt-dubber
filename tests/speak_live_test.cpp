#include <cstdio>
#include <fstream>
#include <map>

#include <nlohmann/json.hpp>

#include "speak/live_follower.hpp"
#include "speak_scenarios.hpp"

static int failures = 0;

#define ASSERT_TRUE(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "FAIL: %s:%d  %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (false)

struct Replay {
    speak::LiveFollower follower;
    int retries = 0;
    int sorries = 0;
    std::vector<int> retried;           // clip of each retry, in order
    std::vector<int> anchor_after_sorry;

    explicit Replay(const sim::Scenario& s) : follower(sim::clips_of(s.reader)) {
        const auto tr = sim::recognise(s.reader, s.noise);
        std::vector<std::string> utterance;
        int64_t last_end = -1;
        auto count = [&](const speak::LiveState& st) {
            retries += st.retry;
            sorries += st.sorry;
            if (st.retry) retried.push_back(st.retried_clip);
            if (st.sorry) anchor_after_sorry.push_back(st.anchor);
        };
        for (const auto& w : tr.heard) {
            // A pause of 450 ms or more ends the utterance, as in the recogniser.
            if (last_end >= 0 && w.start_ms - last_end >= 450) {
                count(follower.utterance_finished());
                utterance.clear();
            }
            utterance.push_back(w.text);
            count(follower.update(utterance));
            last_end = w.end_ms;
        }
        count(follower.utterance_finished());
    }
};

static const sim::Scenario& scenario(const std::vector<sim::Scenario>& all, const char* id) {
    for (const auto& s : all) if (s.id == id) return s;
    std::fprintf(stderr, "no scenario %s\n", id);
    std::abort();
}

int main() {
    const auto all = sim::all_scenarios();

    {   // S01: reads straight through
        Replay r(scenario(all, "S01"));
        const auto& f = r.follower;
        ASSERT_TRUE(f.state().anchor == f.word_count());
        for (int c = 0; c < f.clip_count(); ++c) { ASSERT_TRUE(f.clip_completed(c)); ASSERT_TRUE(f.take_of(c) == 1); }
        ASSERT_TRUE(r.retries == 0);
    }
    {   // S03: no pauses between clips
        Replay r(scenario(all, "S03"));
        ASSERT_TRUE(r.follower.state().anchor == r.follower.word_count());
        ASSERT_TRUE(r.retries == 0);
    }
    {   // S10: "sorry" sends the teleprompter back to the start of the clip being read
        Replay r(scenario(all, "S10"));
        const auto& f = r.follower;
        ASSERT_TRUE(r.sorries == 2);
        ASSERT_TRUE(r.retried.size() == 2 && r.retried[0] == 3 && r.retried[1] == 5);
        ASSERT_TRUE(r.anchor_after_sorry.size() == 2);
        ASSERT_TRUE(r.anchor_after_sorry[0] == f.clip_start(3));
        ASSERT_TRUE(r.anchor_after_sorry[1] == f.clip_start(5));
        ASSERT_TRUE(f.take_of(3) == 2 && f.take_of(5) == 2);
        ASSERT_TRUE(f.state().anchor == f.word_count());
    }
    {   // S11: several failed attempts in a row
        Replay r(scenario(all, "S11"));
        ASSERT_TRUE(r.sorries == 5);
        ASSERT_TRUE(r.follower.take_of(3) == 4);
        ASSERT_TRUE(r.follower.state().anchor == r.follower.word_count());
    }
    {   // S12: "sorry" that belongs to the script is not a command
        Replay r(scenario(all, "S12"));
        ASSERT_TRUE(r.sorries == 1);
        ASSERT_TRUE(r.follower.take_of(5) == 1);
        ASSERT_TRUE(r.follower.state().anchor == r.follower.word_count());
    }
    {   // S09: repeating clips without saying "sorry" is noticed as a restart.
        // Clip 6 starts with the script word "Sorry", so repeating it may also be read as a command;
        // both readings restart the same clip.
        Replay r(scenario(all, "S09"));
        ASSERT_TRUE(r.follower.take_of(2) == 2);
        ASSERT_TRUE(r.follower.take_of(5) == 3);
        ASSERT_TRUE(r.follower.state().anchor == r.follower.word_count());
    }
    {   // S14: stopping early leaves the position where the reading stopped
        Replay r(scenario(all, "S14"));
        ASSERT_TRUE(r.follower.clip_completed(4));
        ASSERT_TRUE(!r.follower.clip_completed(6));
        ASSERT_TRUE(r.follower.state().clip == 5);
    }
    {   // S13: recognition errors may cost a word or two but not the position
        Replay r(scenario(all, "S13"));
        ASSERT_TRUE(r.follower.state().clip >= 6);
        ASSERT_TRUE(r.sorries == 0);
    }
    {   // S18: a long session keeps up
        Replay r(scenario(all, "S18"));
        ASSERT_TRUE(r.follower.state().anchor > r.follower.word_count() - 40);
    }

    // A real session: the speaker was stuck on clip 4 because the recogniser heard "in the" as "into".
    // Every attempt at that clip must reach its end, and "sorry" must send it back to the clip start.
    {
        const auto fixture = nlohmann::json::parse(std::ifstream(std::string(SPEAK_FIXTURES_DIR) + "/speak-real-session.json"));
        std::vector<speak::ScriptClip> clips;
        int index = 1;
        for (const auto& text : fixture["script"]) clips.push_back({index++, speech::match_words(text.get<std::string>())});
        speak::LiveFollower f(clips);

        std::vector<std::string> utterance;
        int64_t last_end = -1;
        int attempts_reaching_end = 0, sorries = 0, wrongly_stuck = 0;
        int max_anchor_in_utterance = 0;
        auto close_utterance = [&] {
            if (max_anchor_in_utterance >= f.clip_end(3) && !utterance.empty()) ++attempts_reaching_end;
            const auto& st = f.utterance_finished();
            if (st.sorry) {
                ++sorries;
                ASSERT_TRUE(st.anchor == f.clip_start(2) || st.anchor == f.clip_start(3));
            }
            utterance.clear();
            max_anchor_in_utterance = 0;
        };
        for (const auto& w : fixture["heard"]) {
            const auto text = w["word"].get<std::string>();
            const int64_t start = w["start_ms"].get<int64_t>();
            if (last_end >= 0 && start - last_end >= 450) close_utterance();
            utterance.push_back(text);
            const auto& st = f.update(utterance);
            max_anchor_in_utterance = std::max(max_anchor_in_utterance, st.anchor);
            if (st.sorry) {
                ++sorries;
                // back at the start of the clip that was being read (clip 3 or 4 in this session)
                ASSERT_TRUE(st.anchor == f.clip_start(2) || st.anchor == f.clip_start(3));
                close_utterance();
            }
            last_end = w["end_ms"].get<int64_t>();
        }
        close_utterance();
        (void)wrongly_stuck;
        ASSERT_TRUE(sorries >= 4);
        ASSERT_TRUE(attempts_reaching_end >= 4);              // all four attempts at clip 4 got through "same"
        ASSERT_TRUE(f.clip_completed(3));
    }

    if (failures == 0) {
        std::printf("All speak live follower tests passed.\n");
        return 0;
    }
    return 1;
}
