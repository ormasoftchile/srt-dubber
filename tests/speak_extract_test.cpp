#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>

#include <nlohmann/json.hpp>

#include "core/app_session.hpp"
#include "core/project.hpp"
#include "core/resync.hpp"
#include "core/review_flow.hpp"
#include "speak/apply.hpp"
#include "speak/extract.hpp"
#include "speak/refine.hpp"
#include "speak_fixtures.hpp"
#include "srt/parser.hpp"

namespace fs = std::filesystem;

static int failures = 0;

#define ASSERT_TRUE(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "FAIL: %s:%d  %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (false)

static std::string slurp(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

static speak::ExtractInput input_for(const sim::Scenario& s, const fs::path& wav, const fs::path& session) {
    const auto tr = sim::recognise(s.reader, s.noise);
    speak::ExtractInput in;
    in.session_dir = session;
    in.recording = wav;
    in.clips = sim::clips_of(s.reader);
    in.heard = tr.heard;
    for (int c : s.protected_clips) in.protected_srt_indices.insert(c + 1);
    return in;
}

// D1.1: 18 of 18 scenarios have truth files (17 have audio; S18 is transcript-only).
static void test_fixtures_exist(const fs::path& dir) {
    sim::write_fixtures(dir);
    int truth = 0, audio = 0, heard = 0;
    for (const auto& s : sim::all_scenarios()) {
        truth += fs::exists(dir / (s.id + ".truth.json"));
        heard += fs::exists(dir / (s.id + ".heard.json"));
        audio += fs::exists(dir / (s.id + ".wav"));
    }
    ASSERT_TRUE(truth == 18);
    ASSERT_TRUE(heard == 18);
    ASSERT_TRUE(audio == 17);
}

// D1.6: extraction never alters the recording and re-running it reproduces the same alignment.
static void test_reprocessing_is_stable(const fs::path& dir) {
    const auto scenarios = sim::all_scenarios();
    const auto& s = scenarios[16];                         // S17
    ASSERT_TRUE(s.id == "S17");
    const fs::path wav = dir / "S17.wav";
    const std::string before = speak::sha256_file(wav);
    const fs::path session = dir / "session-s17";

    const auto first = speak::extract_takes(input_for(s, wav, session));
    ASSERT_TRUE(first.ok);
    const std::string alignment_1 = slurp(session / "alignment.json");
    const std::string session_1 = slurp(session / "session.json");
    const std::string stored_hash = speak::sha256_file(session / "recording.wav");

    const auto second = speak::extract_takes(input_for(s, wav, session));
    ASSERT_TRUE(second.ok);
    ASSERT_TRUE(slurp(session / "alignment.json") == alignment_1);
    ASSERT_TRUE(slurp(session / "session.json") == session_1);

    ASSERT_TRUE(speak::sha256_file(wav) == before);                       // the input is untouched
    ASSERT_TRUE(stored_hash == before);                                   // the stored copy is the original
    ASSERT_TRUE(speak::sha256_file(session / "recording.wav") == before);
    ASSERT_TRUE(first.recording_sha256 == before);

    // The stored original is read-only, and a different recording is refused.
    std::error_code ec;
    const auto perms = fs::status(session / "recording.wav", ec).permissions();
    ASSERT_TRUE((perms & fs::perms::owner_write) == fs::perms::none);
    const auto other = speak::extract_takes(input_for(scenarios[0], dir / "S01.wav", session));
    ASSERT_TRUE(!other.ok);
}

// A session with retries: the chosen take is the last good attempt and every attempt has a stored verdict.
static void test_session_contents(const fs::path& dir) {
    const auto scenarios = sim::all_scenarios();
    const auto& s = scenarios[9];                          // S10 explicit sorry then retry
    ASSERT_TRUE(s.id == "S10");
    const fs::path session = dir / "session-s10";
    const auto out = speak::extract_takes(input_for(s, dir / "S10.wav", session));
    ASSERT_TRUE(out.ok);
    ASSERT_TRUE(out.clips.size() == 8);
    for (const auto& c : out.clips) {
        ASSERT_TRUE(c.state == speak::ClipState::accepted);
        ASSERT_TRUE(fs::exists(c.file));
    }

    const auto j = nlohmann::json::parse(slurp(session / "session.json"));
    ASSERT_TRUE(j["summary"]["accepted"] == 8);
    const std::set<std::string> verdicts = {"selected", "superseded", "sorry", "contains_sorry", "incomplete", "low_match"};
    int rejected = 0;
    for (const auto& a : j["attempts"]) {
        ASSERT_TRUE(verdicts.contains(a["verdict"].get<std::string>()));
        ASSERT_TRUE(fs::exists(session / a["file"].get<std::string>()));
        if (a["verdict"] != "selected") ++rejected;
    }
    ASSERT_TRUE(rejected == 2);                            // the two abandoned attempts

    const auto words = nlohmann::json::parse(slurp(session / "words.json"));
    ASSERT_TRUE(words["heard"].size() > 40);
    const auto al = nlohmann::json::parse(slurp(session / "alignment.json"));
    ASSERT_TRUE(al["sorry"].size() == 2);
}

// Filling the project: manual takes are never overwritten, Speak takes are marked, state survives save/reload/resync.
static void test_apply_to_project(const fs::path& dir) {
    const fs::path work = dir / "project";
    fs::create_directories(work);
    fs::copy_file(dir / "S01.srt", work / "t.srt");
    fs::copy_file(dir / "S01.wav", work / "t.wav");

    auto project = core::Project::load_or_create(work / "t.srt");
    ASSERT_TRUE(project.entries().size() == 8);

    // Clips 2 and 5 already have a take that was recorded by hand.
    const fs::path manual2 = project.takes_dir() / "2.wav";
    const fs::path manual5 = project.takes_dir() / "5.wav";
    std::ofstream(manual2) << "my own take two";
    std::ofstream(manual5) << "my own take five";
    for (auto& e : project.entries())
        if (e.index == 2) e.raw_take_path = manual2.string();
        else if (e.index == 5) e.raw_take_path = manual5.string();
    ASSERT_TRUE((speak::manual_take_indices(project) == std::set<int>{2, 5}));
    const std::string before2 = speak::sha256_file(manual2), before5 = speak::sha256_file(manual5);

    const auto scenarios = sim::all_scenarios();
    speak::ExtractInput in = input_for(scenarios[0], work / "t.wav", work / "t-speak" / "s");
    in.protected_srt_indices = speak::manual_take_indices(project);
    const auto out = speak::extract_takes(in);
    ASSERT_TRUE(out.ok);

    const auto report = speak::apply_to_project(project, out);
    ASSERT_TRUE(report.written == 6);
    ASSERT_TRUE((report.protected_skipped == std::vector<int>{2, 5}));
    ASSERT_TRUE(speak::sha256_file(manual2) == before2);               // byte-identical
    ASSERT_TRUE(speak::sha256_file(manual5) == before5);
    for (const auto& e : project.entries()) {
        ASSERT_TRUE(fs::exists(e.raw_take_path));
        if (e.index == 2 || e.index == 5) ASSERT_TRUE(e.source.empty());
        else { ASSERT_TRUE(e.source == "speak"); ASSERT_TRUE(e.review.empty()); }
    }

    // Replacing them is a separate, explicit step and keeps the old takes and the project file.
    {
        speak::ApplyOptions replace;
        replace.replace_manual = true;
        const auto second = speak::apply_to_project(project, out, replace);
        ASSERT_TRUE((second.replaced == std::vector<int>{2, 5}));
        ASSERT_TRUE(second.protected_skipped.empty());
        ASSERT_TRUE(speak::sha256_file(project.takes_dir() / "2.wav") != before2);       // now the new take
        const fs::path previous = project.takes_dir() / "previous";
        int kept2 = 0, kept5 = 0, project_copies = 0;
        for (const auto& f : fs::directory_iterator(previous)) {
            const auto name = f.path().filename().string();
            if (name.starts_with("2-") && speak::sha256_file(f.path()) == before2) ++kept2;
            if (name.starts_with("5-") && speak::sha256_file(f.path()) == before5) ++kept5;
            if (name.ends_with(".json")) ++project_copies;
        }
        ASSERT_TRUE(kept2 == 1 && kept5 == 1 && project_copies == 1);
        for (const auto& e : project.entries()) ASSERT_TRUE(e.source == "speak");
    }

    // Reloading from disk keeps the Speak marks, and resync carries them to matching entries.
    auto reloaded = core::Project::load_or_create(work / "t.srt");
    ASSERT_TRUE(reloaded.entries()[0].source == "speak");
    reloaded.entries()[2].review = "unrecognised sounds inside the take";
    reloaded.entries()[1].source.clear();                              // pretend clip 2 was redone by hand
    const auto resynced = core::resync(reloaded, srt::SrtParser::parse(work / "t.srt"));
    ASSERT_TRUE(resynced.matched_exact == 8);
    ASSERT_TRUE(reloaded.entries()[0].source == "speak");
    ASSERT_TRUE(reloaded.entries()[2].review == "unrecognised sounds inside the take");

    // A project file written before these fields existed still loads.
    {
        {
            std::ofstream old(work / "old-project.json");
            old << "[{\"index\": 1, \"start_ms\": 0, \"end_ms\": 1000, \"slot_duration_ms\": 1000, \"text\": \"a\", "
                   "\"raw_take_path\": \"\", \"processed_take_path\": \"\", \"raw_duration_ms\": -1, "
                   "\"processed_duration_ms\": -1, \"status\": \"pending\"}]";
        }
        { std::ofstream(work / "old.srt") << "1\n00:00:00,000 --> 00:00:01,000\na\n"; }
        const auto legacy = core::Project::load_or_create(work / "old.srt");
        ASSERT_TRUE(legacy.entries().size() == 1);
        if (!legacy.entries().empty())
            ASSERT_TRUE(legacy.entries()[0].source.empty() && legacy.entries()[0].review.empty());
    }

    // The review list shows the three statuses.
    auto rows = core::review_render_state({0, 8}, reloaded.entries());
    ASSERT_TRUE(rows.rows[0].status_label == "accepted");
    ASSERT_TRUE(rows.rows[2].status_label == "review" && rows.rows[2].needs_review);
    ASSERT_TRUE(rows.rows[1].status_label == "pending");                // manual take, not processed yet
    reloaded.entries()[6].raw_take_path.clear();
    ASSERT_TRUE(core::review_render_state({0, 8}, reloaded.entries()).rows[6].status_label == "missing");
}

// The new screen is reachable from the session screen and returns to it.
static void test_navigation() {
    core::NavState nav;
    nav = core::nav_step(nav, core::NavCmd::GoSpeak).next;
    ASSERT_TRUE(nav.screen == core::AppScreen::Speak);
    nav = core::nav_step(nav, core::NavCmd::SpeakDone).next;
    ASSERT_TRUE(nav.screen == core::AppScreen::Session && nav.running);
}

// Clips with an existing manual take are reported as protected so no later step overwrites them.
static void test_protected_clips_reported(const fs::path& dir) {
    const auto scenarios = sim::all_scenarios();
    const auto& s = scenarios[15];                         // S16
    ASSERT_TRUE(s.id == "S16");
    const auto out = speak::extract_takes(input_for(s, dir / "S16.wav", dir / "session-s16"));
    ASSERT_TRUE(out.ok);
    int protected_count = 0;
    for (const auto& c : out.clips) protected_count += c.protected_take;
    ASSERT_TRUE(protected_count == 2);
    ASSERT_TRUE(out.clips[1].protected_take && out.clips[4].protected_take);
}

// An SRT saved with a UTF-8 byte order mark still yields its first entry.
static void test_srt_with_bom(const fs::path& dir) {
    const fs::path path = dir / "bom.srt";
    {
        std::ofstream out(path, std::ios::binary);
        out << "\xEF\xBB\xBF" << "1\n00:00:00,000 --> 00:00:02,000\nFirst\n\n2\n00:00:02,000 --> 00:00:04,000\nSecond\n";
    }
    const auto entries = srt::SrtParser::parse(path);
    ASSERT_TRUE(entries.size() == 2);
    ASSERT_TRUE(entries[0].index == 1 && entries[0].text == "First");
}

// Second pass: only clips that were not fully heard are recognised again, and the result is better.
static void test_second_pass() {
    const auto scenarios = sim::all_scenarios();
    const auto& s = scenarios[12];                         // S13 speech recognition errors
    ASSERT_TRUE(s.id == "S13");
    const auto noisy = sim::recognise(s.reader, s.noise);
    const auto clean = sim::recognise(s.reader, sim::Noise{});
    const auto audio = sim::render(s.reader);
    const auto clips = sim::clips_of(s.reader);

    auto accepted = [&](const std::vector<speak::HeardWord>& heard) {
        const auto al = speak::align(clips, heard);
        const auto sel = speak::select_takes(clips.size(), al);
        int n = 0;
        for (const auto& c : sel.clips) n += c.state == speak::ClipState::accepted;
        return n;
    };

    int calls = 0;
    auto window = [&](std::size_t, int64_t from, int64_t to) {
        ++calls;
        std::vector<speak::HeardWord> out;
        for (const auto& w : clean.heard)
            if (w.start_ms >= from && w.start_ms < to) out.push_back(w);
        return out;
    };
    const auto refined = speak::refine_transcript(clips, noisy.heard, audio, window);
    ASSERT_TRUE(refined.refined > 0);
    ASSERT_TRUE(refined.anchors > 0);
    ASSERT_TRUE(refined.anchors + refined.refined <= 8);
    ASSERT_TRUE(calls == refined.refined);                 // fully heard clips are never recognised again
    ASSERT_TRUE(accepted(refined.heard) == 8);
    ASSERT_TRUE(accepted(noisy.heard) < 8);

    // A pass that returns nothing keeps the first-pass words.
    auto silent = [](std::size_t, int64_t, int64_t) { return std::vector<speak::HeardWord>{}; };
    const auto kept = speak::refine_transcript(clips, noisy.heard, audio, silent);
    ASSERT_TRUE(kept.refined == 0);
    ASSERT_TRUE(kept.heard.size() == noisy.heard.size());
}

int main() {
    const fs::path dir = fs::temp_directory_path() / "srt-dubber-speak-extract-test";
    fs::remove_all(dir);
    test_fixtures_exist(dir);
    test_srt_with_bom(dir);
    test_second_pass();
    test_reprocessing_is_stable(dir);
    test_session_contents(dir);
    test_protected_clips_reported(dir);
    test_apply_to_project(dir);
    test_navigation();
    fs::remove_all(dir);

    if (failures == 0) {
        std::printf("All speak extraction tests passed.\n");
        return 0;
    }
    return 1;
}
