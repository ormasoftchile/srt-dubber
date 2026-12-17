#include <algorithm>
#include <cmath>
#include <cstdio>

#include "speak/aligner.hpp"
#include "speak/segmenter.hpp"
#include "speak/selector.hpp"
#include "speak_scenarios.hpp"

static int failures = 0;

#define ASSERT_TRUE(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "FAIL: %s:%d  %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (false)

struct Truth {
    int64_t start = 0, end = 0;       // first word start, last word end
    int64_t prev_end = 0;             // end of the spoken word before the attempt (0 if none)
    int64_t next_start = INT64_MAX;   // start of the spoken word after the attempt
};

// Ground truth for the attempt whose words carry `tag`.
static Truth truth_of(const sim::Reader& r, int tag) {
    Truth t;
    const auto& sp = r.spoken();
    std::size_t first = sp.size(), last = 0;
    for (std::size_t i = 0; i < sp.size(); ++i)
        if (sp[i].tag == tag) { first = std::min(first, i); last = i; }
    t.start = sp[first].start_ms;
    t.end = sp[last].end_ms;
    if (first > 0) t.prev_end = sp[first - 1].end_ms;
    if (last + 1 < sp.size()) t.next_start = sp[last + 1].start_ms;
    return t;
}

static double max_step(const std::vector<float>& x, std::size_t from, std::size_t to) {
    double m = 0;
    for (std::size_t i = from + 1; i < std::min(to, x.size()); ++i) m = std::max(m, std::fabs(static_cast<double>(x[i]) - x[i - 1]));
    return m;
}

static void test_cuts_over_scenarios() {
    int checked = 0, flagged = 0, flagged_with_silence = 0;
    int64_t worst = 0;
    for (const auto& s : sim::all_scenarios()) {
        if (!s.render_audio) continue;
        const auto tr = sim::recognise(s.reader, s.noise);
        const auto audio = sim::render(s.reader);
        const auto al = speak::align(sim::clips_of(s.reader), tr.heard);
        const auto sel = speak::select_takes(s.reader.script().size(), al);
        const auto cuts = speak::compute_cuts(tr.heard, al.attempts, audio);
        ASSERT_TRUE(cuts.size() == al.attempts.size());

        int64_t selected_ms = 0;
        for (std::size_t k = 0; k < al.attempts.size(); ++k) {
            const int tag = tr.tag[static_cast<std::size_t>(al.attempts[k].first_heard)];
            if (tag < 0) continue;
            const Truth t = truth_of(s.reader, tag);
            const auto& c = cuts[k];
            ++checked;

            // Each cut lands within 30 ms of the true gap between neighbouring words (D1.3).
            // The gap can be zero (S03), in which case the cut must be within 30 ms of the join.
            auto outside = [](int64_t x, int64_t lo, int64_t hi) { return x < lo ? lo - x : x > hi ? x - hi : 0; };
            const int64_t start_err = outside(c.start_ms, t.prev_end, t.start);
            const int64_t end_err = outside(c.end_ms, t.end, t.next_start);
            const bool clip_ok = start_err <= 30;
            const bool leak_ok = end_err <= 30;
            if (!clip_ok || !leak_ok)
                std::fprintf(stderr, "%s attempt %zu: cut [%lld,%lld] truth [%lld,%lld] prev_end %lld next_start %lld\n",
                             s.id.c_str(), k, static_cast<long long>(c.start_ms), static_cast<long long>(c.end_ms),
                             static_cast<long long>(t.start), static_cast<long long>(t.end),
                             static_cast<long long>(t.prev_end), static_cast<long long>(t.next_start));
            worst = std::max({worst, start_err, end_err});
            ASSERT_TRUE(clip_ok);
            ASSERT_TRUE(leak_ok);

            // No click: the edge samples are no steeper than the speech inside (D1.4).
            const auto clip = speak::extract_clip(audio, c);
            if (clip.size() > 400) {
                const double edge = std::max(max_step(clip, 0, 40), max_step(clip, clip.size() - 40, clip.size()));
                const double inside = max_step(clip, 100, clip.size() - 100);
                ASSERT_TRUE(edge <= inside);
            }
            if (c.flagged) {
                ++flagged;
                if (s.id != "S03") ++flagged_with_silence;   // S03 has no silence at all: a flag there is correct
            }
            if (sel.attempts[k].selected) selected_ms += static_cast<int64_t>(clip.size()) * 1000 / audio.sample_rate;
        }
        // No duplicated audio: selected clips never add up to more than the recording (D1.5).
        ASSERT_TRUE(selected_ms <= audio.duration_ms());
    }
    ASSERT_TRUE(checked > 100);
    ASSERT_TRUE(flagged_with_silence == 0);   // cuts that fall in silence are never flagged
    std::printf("checked %d attempts across the audio scenarios, %d flagged, worst cut error %lld ms\n", checked,
                flagged, static_cast<long long>(worst));
}

// A recogniser that places a word start inside the word must not cut the word in half.
static void test_cut_inside_speech_moves_to_the_pause() {
    sim::Reader r(sim::standard_script());
    sim::read_all(r);
    auto tr = sim::recognise(r);
    const auto audio = sim::render(r);
    const auto al = speak::align(sim::clips_of(r), tr.heard);

    // Clip 4's first word is heard 150 ms late, so the raw cut would land inside that word.
    const auto& target = al.attempts[3];
    const Truth t = truth_of(r, tr.tag[static_cast<std::size_t>(target.first_heard)]);
    tr.heard[static_cast<std::size_t>(target.first_heard)].start_ms += 150 + 20;
    const auto cuts = speak::compute_cuts(tr.heard, al.attempts, audio);
    ASSERT_TRUE(!cuts[3].flagged);
    ASSERT_TRUE(!cuts[2].flagged);
    ASSERT_TRUE(cuts[3].start_ms >= t.prev_end - 30 && cuts[3].start_ms <= t.start + 30);
    ASSERT_TRUE(cuts[2].end_ms == cuts[3].start_ms);
}

// With no pause at all the cut cannot be saved and must still be flagged.
static void test_no_pause_is_still_flagged() {
    sim::Reader r(sim::standard_script());
    sim::read_all(r);
    auto tr = sim::recognise(r);
    const auto audio = sim::render(r);
    const auto al = speak::align(sim::clips_of(r), tr.heard);
    const auto before = speak::compute_cuts(tr.heard, al.attempts, audio);
    speak::Audio loud = audio;
    const auto sr = static_cast<std::size_t>(audio.sample_rate);
    const auto from = static_cast<std::size_t>(std::max<int64_t>(0, before[3].start_ms - 1000)) * sr / 1000;
    const auto to = std::min(loud.samples.size(), static_cast<std::size_t>(before[3].start_ms + 200) * sr / 1000);
    for (std::size_t i = from; i < to; ++i) loud.samples[i] = (i / 20) % 2 ? 0.1f : -0.1f;
    const auto cuts = speak::compute_cuts(tr.heard, al.attempts, loud);
    ASSERT_TRUE(cuts[3].flagged);
}

int main() {
    test_cuts_over_scenarios();
    test_cut_inside_speech_moves_to_the_pause();
    test_no_pause_is_still_flagged();
    if (failures == 0) {
        std::printf("All speak segmenter tests passed.\n");
        return 0;
    }
    return 1;
}
