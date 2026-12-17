#include "align/aligner.hpp"
#include "align/anchors.hpp"
#include "align/text_normalize.hpp"
#include "srt/parser.hpp"
#include "srt/writer.hpp"

#include <cstdio>
#include <filesystem>
#include <print>
#include <string>
#include <vector>

// Minimal test framework (same style as recording_flow_test.cpp)
static int g_failures = 0;
static int g_tests = 0;

#define ASSERT_EQ(a, b) do { \
    if ((a) != (b)) { \
        std::println(stderr, "FAIL: {}:{}: {} == {} ({} != {})", __FILE__, __LINE__, #a, #b, (long long)(a), (long long)(b)); \
        ++g_failures; \
    } \
} while (false)

#define ASSERT_TRUE(cond) do { \
    if (!(cond)) { \
        std::println(stderr, "FAIL: {}:{}: {} is false", __FILE__, __LINE__, #cond); \
        ++g_failures; \
    } \
} while (false)

static void run_test(const char* name, void (*fn)()) {
    ++g_tests;
    std::println("Running: {}", name);
    fn();
}

using namespace align;

// Test cases

static void test_expand_number() {
    ASSERT_EQ((expand_number("42").size()), 2);
    ASSERT_EQ((expand_number("42")[0] == "forty"), true);
    ASSERT_EQ((expand_number("42")[1] == "two"), true);

    const auto year = expand_number("2026");
    ASSERT_EQ(year.size(), 4);
    ASSERT_EQ((year[0] == "two"), true);
    ASSERT_EQ((year[3] == "six"), true);

    ASSERT_EQ(expand_number("0").size(), 1);
    ASSERT_EQ((expand_number("0")[0] == "zero"), true);

    // Non-digit input passes through unchanged.
    ASSERT_EQ(expand_number("hello").size(), 1);
    ASSERT_EQ((expand_number("hello")[0] == "hello"), true);
}

static void test_match_words() {
    const auto words = match_words("Hello, world! Don't stop.");
    ASSERT_EQ(words.size(), 4);
    ASSERT_EQ((words[0] == "hello"), true);
    ASSERT_EQ((words[1] == "world"), true);
    ASSERT_EQ((words[2] == "dont"), true);
    ASSERT_EQ((words[3] == "stop"), true);

    // Digit runs expand so written and spoken numbers line up.
    const auto nums = match_words("take 42 steps");
    ASSERT_EQ(nums.size(), 4);
    ASSERT_EQ((nums[1] == "forty"), true);
    ASSERT_EQ((nums[2] == "two"), true);

    // Line breaks and punctuation are separators, not obstacles.
    ASSERT_EQ(match_words("one\ntwo\n\nthree").size(), 3);
    ASSERT_EQ(match_words("").empty(), true);
}

static void test_words_match() {
    ASSERT_TRUE(words_match("process", "process"));
    ASSERT_TRUE(words_match("proces", "process"));   // one edit, long words
    ASSERT_TRUE(words_match("recognition", "recogniton"));
    ASSERT_TRUE(!words_match("hello", "world"));
    ASSERT_TRUE(!words_match("cat", "car"));         // short words: exact only
    ASSERT_TRUE(!words_match("one", "ones"));        // too different in length
}

static void test_substitution_cost() {
    ASSERT_EQ(substitution_cost("same", "same"), 0);
    ASSERT_EQ(substitution_cost("proces", "process"), 1);
    ASSERT_EQ(substitution_cost("hello", "world"), 2);
}

static void test_align_basic() {
    const std::vector<std::string> cues = {
        "hello world",
        "goodbye now",
    };
    const std::vector<AsrWord> asr = {
        { "hello", 0.0, 0.5 },
        { "world", 0.5, 1.0 },
        { "goodbye", 2.0, 2.6 },
        { "now", 2.6, 3.0 },
    };

    const auto result = align_cues(cues, asr);
    ASSERT_EQ(result.cues.size(), 2);
    ASSERT_EQ(result.stats.matched_cues, 2);
    ASSERT_EQ(result.stats.matched_words, 4);

    ASSERT_EQ(result.cues[0].start_ms, 0);
    ASSERT_EQ(result.cues[0].end_ms, 1120);    // last word end + default tail pad
    ASSERT_TRUE(result.cues[0].matched);

    ASSERT_EQ(result.cues[1].start_ms, 2000);
    ASSERT_EQ(result.cues[1].end_ms, 3120);
    ASSERT_TRUE(result.cues[1].matched);
}

static void test_align_tolerates_adlibs() {
    const std::vector<std::string> cues = {
        "hello world",
        "goodbye now",
    };
    // Spoken with interjections ("so", "um") that are not in the script.
    const std::vector<AsrWord> asr = {
        { "so", 0.0, 0.2 },
        { "hello", 0.2, 0.7 },
        { "world", 0.7, 1.2 },
        { "um", 1.3, 1.5 },
        { "goodbye", 2.0, 2.6 },
        { "now", 2.6, 3.0 },
    };

    const auto result = align_cues(cues, asr);
    ASSERT_EQ(result.stats.matched_cues, 2);
    ASSERT_EQ(result.cues[0].start_ms, 200);   // anchored to "hello", not "so"
    ASSERT_EQ(result.cues[1].start_ms, 2000);
}

static void test_align_tolerates_skipped_words() {
    const std::vector<std::string> cues = { "alpha beta gamma" };
    // "beta" was never spoken.
    const std::vector<AsrWord> asr = {
        { "alpha", 1.0, 1.5 },
        { "gamma", 1.6, 2.2 },
    };

    const auto result = align_cues(cues, asr);
    ASSERT_EQ(result.stats.matched_cues, 1);
    ASSERT_EQ(result.cues[0].start_ms, 1000);
    ASSERT_EQ(result.cues[0].end_ms, 2320);
}

static void test_align_interpolates_unmatched_cue() {
    const std::vector<std::string> cues = {
        "first cue here",
        "never spoken at all",
        "third cue here",
    };
    const std::vector<AsrWord> asr = {
        { "first", 0.0, 0.4 },
        { "cue", 0.4, 0.7 },
        { "here", 0.7, 1.0 },
        { "third", 4.0, 4.4 },
        { "cue", 4.4, 4.7 },
        { "here", 4.7, 5.0 },
    };

    const auto result = align_cues(cues, asr);
    ASSERT_EQ(result.cues.size(), 3);
    ASSERT_EQ(result.stats.matched_cues, 2);
    ASSERT_TRUE(result.cues[0].matched);
    ASSERT_TRUE(!result.cues[1].matched);      // interpolated, flagged
    ASSERT_TRUE(!result.cues[1].absent);       // window can hold its speech
    ASSERT_TRUE(result.cues[2].matched);

    // The interpolated cue lives in the silence between its neighbours.
    ASSERT_TRUE(result.cues[1].start_ms >= result.cues[0].end_ms);
    ASSERT_TRUE(result.cues[1].end_ms <= result.cues[2].start_ms);
    ASSERT_TRUE(result.cues[1].end_ms > result.cues[1].start_ms);
}

static void test_align_tail_pad_clamped_by_next_cue() {
    const std::vector<std::string> cues = { "hello world", "goodbye now" };
    const std::vector<AsrWord> asr = {
        { "hello", 0.5, 0.75 },
        { "world", 0.75, 1.0 },
        { "goodbye", 1.1, 1.4 },
        { "now", 1.4, 1.7 },
    };

    const auto result = align_cues(cues, asr);
    // Tail pad (120 ms) would end cue 1 at 1120 ms, but cue 2 starts at
    // 1100 ms: the pad is trimmed to keep the 30 ms gap.
    ASSERT_EQ(result.cues[0].start_ms, 500);
    ASSERT_EQ(result.cues[0].end_ms, 1070);
    ASSERT_EQ(result.cues[1].start_ms, 1100);
    ASSERT_TRUE(result.cues[1].end_ms > result.cues[0].end_ms);
}

static void test_align_minimum_cue_duration() {
    const std::vector<std::string> cues = { "hi there" };
    const std::vector<AsrWord> asr = {
        { "hi", 2.0, 2.02 },
        { "there", 2.02, 2.05 },
    };

    const auto result = align_cues(cues, asr);
    ASSERT_EQ(result.cues[0].start_ms, 2000);
    ASSERT_EQ(result.cues[0].end_ms, 2250);    // clamped up to the 250 ms floor
}

static void test_align_number_expansion() {
    const std::vector<std::string> cues = { "take 42 steps" };
    const std::vector<AsrWord> asr = {
        { "take", 0.0, 0.3 },
        { "forty", 0.3, 0.6 },
        { "two", 0.6, 0.8 },
        { "steps", 0.8, 1.2 },
    };

    const auto result = align_cues(cues, asr);
    ASSERT_EQ(result.stats.matched_words, 4);
    ASSERT_EQ(result.cues[0].start_ms, 0);
    ASSERT_EQ(result.cues[0].end_ms, 1320);
}

static void test_align_absent_run_in_small_gap() {
    const std::vector<std::string> cues = {
        "first cue here",
        "a whole bunch of narration that was cut from the edit entirely and is "
        "simply not spoken anywhere in the final audio track at all",
        "third cue here",
    };
    // Only 0.6 s of audio between the matched cues: ~20 words of cut
    // narration cannot fit, so the middle cue is absent - not squeezed in.
    const std::vector<AsrWord> asr = {
        { "first", 0.0, 0.4 },
        { "cue", 0.4, 0.7 },
        { "here", 0.7, 1.0 },
        { "third", 1.6, 2.0 },
        { "cue", 2.0, 2.3 },
        { "here", 2.3, 2.6 },
    };

    const auto result = align_cues(cues, asr);
    ASSERT_EQ(result.stats.absent_cues, 1);
    ASSERT_TRUE(result.cues[1].absent);
    ASSERT_TRUE(!result.cues[1].matched);
    ASSERT_EQ(result.cues[1].start_ms, result.cues[1].end_ms);  // not placed
    ASSERT_EQ(result.cues[0].start_ms, 0);                      // neighbours keep real times
    ASSERT_EQ(result.cues[2].start_ms, 1600);
}

static void test_align_trailing_run_absent_with_duration() {
    const std::vector<std::string> cues = {
        "spoken words here",
        "this trailing cue was cut from the edit and is missing",
    };
    const std::vector<AsrWord> asr = {
        { "spoken", 0.0, 0.3 },
        { "words", 0.3, 0.6 },
        { "here", 0.6, 1.0 },
    };

    // With the media duration known, the trailing run cannot fit (9 words
    // need ~2.7 s; only 1.0 s remains) and is classified absent.
    AlignOptions options;
    options.media_duration_s = 2.0;
    auto result = align_cues(cues, asr, options);
    ASSERT_EQ(result.stats.absent_cues, 1);
    ASSERT_TRUE(result.cues[1].absent);

    // Without a media duration the run is interpolated, as before.
    result = align_cues(cues, asr);
    ASSERT_EQ(result.stats.absent_cues, 0);
    ASSERT_TRUE(!result.cues[1].matched);
    ASSERT_TRUE(!result.cues[1].absent);
}

static void test_align_no_speech() {
    const std::vector<std::string> cues = { "hello world" };
    const auto result = align_cues(cues, {});
    ASSERT_EQ(result.stats.matched_cues, 0);
    ASSERT_EQ(result.stats.cue_count, 1);
}

static void test_align_custom_options() {
    const std::vector<std::string> cues = { "hello world", "goodbye now" };
    const std::vector<AsrWord> asr = {
        { "hello", 0.0, 0.5 },
        { "world", 0.5, 1.0 },
        { "goodbye", 2.0, 2.6 },
        { "now", 2.6, 3.0 },
    };

    AlignOptions options;
    options.tail_pad_ms = 300;
    options.min_gap_ms = 100;
    const auto result = align_cues(cues, asr, options);
    ASSERT_EQ(result.cues[0].end_ms, 1300);
    ASSERT_EQ(result.cues[1].start_ms, 2000);
}

static void test_srt_timestamp_format() {
    ASSERT_EQ((srt::timestamp_from_ms(0) == "00:00:00,000"), true);
    ASSERT_EQ((srt::timestamp_from_ms(1421) == "00:00:01,421"), true);
    ASSERT_EQ((srt::timestamp_from_ms(3661421) == "01:01:01,421"), true);
    ASSERT_EQ((srt::timestamp_from_ms(-5) == "00:00:00,000"), true);
}

static void test_srt_write_roundtrip() {
    std::vector<srt::SrtEntry> entries = {
        { 1, 0, 1500, 1500, "First cue." },
        { 2, 1500, 3200, 1700, "Second cue,\nover two lines." },
    };

    const auto path = std::filesystem::temp_directory_path() / "srt-dubber-align-test.srt";
    std::string error;
    ASSERT_TRUE(srt::write(path, entries, error));

    const auto parsed = srt::SrtParser::parse(path);
    ASSERT_EQ(parsed.size(), 2);
    ASSERT_EQ(parsed[0].start_ms, 0);
    ASSERT_EQ(parsed[0].end_ms, 1500);
    ASSERT_EQ((parsed[0].text == "First cue."), true);
    ASSERT_EQ(parsed[1].start_ms, 1500);
    ASSERT_EQ(parsed[1].end_ms, 3200);
    ASSERT_EQ((parsed[1].text == "Second cue,\nover two lines."), true);

    std::error_code ec;
    std::filesystem::remove(path, ec);
}

static void test_apply_anchors() {
    std::vector<srt::SrtEntry> entries = {
        { 1, 0, 1000, 1000, "hello world" },
        { 2, 1500, 2500, 1000, "second cue" },
    };
    // Same cue text, different punctuation/case: still recognized.
    const std::vector<srt::SrtEntry> anchors = {
        { 1, 200, 900, 700, "Hello, world!" },
    };

    AlignOptions options;
    std::vector<std::string> warnings;
    apply_anchors(entries, anchors, options, warnings);

    ASSERT_EQ(entries[0].start_ms, 200);
    ASSERT_EQ(entries[0].end_ms, 900);
    ASSERT_EQ(entries[1].start_ms, 1500);      // untouched
    ASSERT_EQ(warnings.size(), 0);             // drift within tolerance
}

static void test_apply_anchors_overlap_trimmed() {
    std::vector<srt::SrtEntry> entries = {
        { 1, 0, 1000, 1000, "hello world" },
        { 2, 1500, 2500, 1000, "second cue" },
    };
    // The anchor's end runs into the next cue.
    const std::vector<srt::SrtEntry> anchors = {
        { 1, 0, 2000, 2000, "hello world" },
    };

    AlignOptions options;
    std::vector<std::string> warnings;
    apply_anchors(entries, anchors, options, warnings);

    ASSERT_EQ(entries[0].end_ms, 1470);        // trimmed to next start - gap
    ASSERT_EQ(warnings.size(), 0);
}

static void test_apply_anchors_reports_drift() {
    std::vector<srt::SrtEntry> entries = {
        { 1, 0, 1000, 1000, "hello world" },
    };
    const std::vector<srt::SrtEntry> anchors = {
        { 1, 10000, 11000, 1000, "hello world" },
    };

    AlignOptions options;
    std::vector<std::string> warnings;
    apply_anchors(entries, anchors, options, warnings);

    ASSERT_EQ(entries[0].start_ms, 10000);     // anchor wins
    ASSERT_EQ(warnings.size(), 1);             // but the drift is reported
}

int main() {
    run_test("test_expand_number", test_expand_number);
    run_test("test_match_words", test_match_words);
    run_test("test_words_match", test_words_match);
    run_test("test_substitution_cost", test_substitution_cost);
    run_test("test_align_basic", test_align_basic);
    run_test("test_align_tolerates_adlibs", test_align_tolerates_adlibs);
    run_test("test_align_tolerates_skipped_words", test_align_tolerates_skipped_words);
    run_test("test_align_interpolates_unmatched_cue", test_align_interpolates_unmatched_cue);
    run_test("test_align_absent_run_in_small_gap", test_align_absent_run_in_small_gap);
    run_test("test_align_trailing_run_absent_with_duration", test_align_trailing_run_absent_with_duration);
    run_test("test_align_tail_pad_clamped_by_next_cue", test_align_tail_pad_clamped_by_next_cue);
    run_test("test_align_minimum_cue_duration", test_align_minimum_cue_duration);
    run_test("test_align_number_expansion", test_align_number_expansion);
    run_test("test_align_no_speech", test_align_no_speech);
    run_test("test_align_custom_options", test_align_custom_options);
    run_test("test_srt_timestamp_format", test_srt_timestamp_format);
    run_test("test_srt_write_roundtrip", test_srt_write_roundtrip);
    run_test("test_apply_anchors", test_apply_anchors);
    run_test("test_apply_anchors_overlap_trimmed", test_apply_anchors_overlap_trimmed);
    run_test("test_apply_anchors_reports_drift", test_apply_anchors_reports_drift);

    std::println("{} test(s), {} failure(s)", g_tests, g_failures);
    return g_failures == 0 ? 0 : 1;
}
