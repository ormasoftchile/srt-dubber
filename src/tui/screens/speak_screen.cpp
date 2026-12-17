#include "tui/screens/speak_screen.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <format>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "ftxui/component/component.hpp"
#include "ftxui/component/event.hpp"
#include "ftxui/dom/elements.hpp"
#include "ftxui/screen/terminal.hpp"

#include "speak/apply.hpp"
#include "speak/live_engine.hpp"
#include "speak/pipeline.hpp"
#include "speech/text.hpp"
#include "speech/vosk.hpp"
#include "tui/app_header.hpp"
#include "tui/teleprompter.hpp"

using namespace ftxui;
namespace fs = std::filesystem;

namespace tui {

namespace {

std::string clock_text(int64_t ms) {
    const auto s = ms / 1000;
    return std::format("{:02}:{:02}", s / 60, s % 60);
}

std::string stamp() {
    const auto t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y%m%d-%H%M%S", &tm);
    return buf;
}

enum class Phase { Starting, Recording, Processing, Decide, Done, Failed };

struct SpeakState {
    core::Project& project;
    AudioRecorder& recorder;
    ScreenInteractive& screen;
    NavigateFunc navigate;

    std::atomic<Phase> phase{Phase::Starting};
    TeleprompterModel prompter;
    std::vector<speak::ScriptClip> clips;
    std::vector<std::string> texts;

    std::unique_ptr<speak::LiveEngine> engine;
    fs::path pending_dir;
    fs::path recording;

    std::mutex mutex;
    std::string error;
    std::string live_error;
    std::vector<std::string> log;
    std::atomic<double> progress{0};
    speak::ApplyReport report;
    fs::path session_dir;
    std::vector<speak::ExtractedClip> result;
    speak::ExtractOutput output;
    bool confirm_leave = false;      // `q` pressed once while recording

    // display state (UI thread only)
    int seen_retry_serial = 0;
    std::chrono::steady_clock::time_point retry_at{};
    std::string retry_text;
    float display_level = 0;

    std::jthread starter, processor, refresher;

    SpeakState(core::Project& p, AudioRecorder& r, ScreenInteractive& s, NavigateFunc n)
        : project(p), recorder(r), screen(s), navigate(std::move(n)) {
        for (const auto& e : project.entries()) {
            texts.push_back(e.text);
            prompter.texts.push_back(e.text);
            prompter.clip_start.push_back(prompter.total_words);
            prompter.srt_index.push_back(e.index);
            speak::ScriptClip c{e.index, speech::match_words(e.text)};
            prompter.total_words += static_cast<int>(c.words.size());
            clips.push_back(std::move(c));
        }
        engine = std::make_unique<speak::LiveEngine>(clips, speech::build_grammar(texts));
        pending_dir = project.takes_dir().parent_path() / (project.display_name() + "-speak") / "pending";

        starter = std::jthread([this](std::stop_token st) { start(st); });
        refresher = std::jthread([this](std::stop_token st) {
            while (!st.stop_requested()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
                screen.Post(Event::Custom);
                const auto ph = phase.load();
                if (ph == Phase::Done || ph == Phase::Failed) break;
            }
        });
    }

    ~SpeakState() {
        refresher.request_stop();
        starter.request_stop();
        if (starter.joinable()) starter.join();
        if (processor.joinable()) processor.join();
        if (recorder.is_recording()) recorder.stop();
        recorder.set_sample_tap({});
        engine->stop();
    }

    void say(const std::string& line) {
        std::lock_guard lock(mutex);
        log.push_back(line);
    }

    void fail(const std::string& message) {
        {
            std::lock_guard lock(mutex);
            error = message;
        }
        phase = Phase::Failed;
    }

    void start(std::stop_token st) {
        std::error_code ec;
        fs::create_directories(pending_dir, ec);
        recording = pending_dir / ("take-" + stamp() + ".wav");

        auto* live = engine.get();
        recorder.set_sample_tap([live](const float* samples, std::size_t n) { live->feed(samples, n); });
        if (!recorder.start(recording)) {
            fail(recorder.last_error().empty() ? "Could not start the microphone." : recorder.last_error());
            return;
        }
        for (int i = 0; i < 400 && recorder.is_warming_up() && !st.stop_requested(); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        recorder.set_capture_active(true);
        phase = Phase::Recording;

        // The recogniser loads while you start reading; its backlog is processed once it is ready.
        std::string error_text;
        if (!engine->start(speech::locate_vosk(), error_text)) {
            std::lock_guard lock(mutex);
            live_error = error_text;
        }
    }

    void finish() {
        if (phase.load() != Phase::Recording) return;
        phase = Phase::Processing;
        processor = std::jthread([this] { process(); });
    }

    void process() {
        say("Saving the recording");
        recorder.stop();
        recorder.set_sample_tap({});
        engine->stop();

        std::error_code ec;
        if (!fs::exists(recording, ec) || fs::file_size(recording, ec) < 4096 || !recorder.has_captured_audio()) {
            fail("Nothing was recorded.");
            return;
        }

        speak::PipelineRequest req;
        req.srt_path = project.takes_dir().parent_path() / (project.display_name() + ".srt");
        for (const auto& e : project.entries())
            req.entries.push_back({e.index, e.start_ms, e.end_ms, e.slot_duration_ms, e.text});
        req.recording = recording;
        req.protected_srt_indices = speak::manual_take_indices(project);

        const auto outcome = speak::run_pipeline(
            req,
            [this](const std::string& line) { say(line); },
            [this](double f) { progress = f; });
        if (!outcome.ok) {
            fail(outcome.error + "\nYour recording is kept at " + recording.string() +
                 "\nRetry with: srt-dubber --extract-takes <srt> \"" + recording.string() + "\" --apply");
            return;
        }

        say("Filling in the takes");
        output = outcome.output;
        report = speak::apply_to_project(project, output);
        session_dir = outcome.session_dir;
        result = output.clips;

        // The session folder now holds the original; drop the duplicate.
        const auto stored = outcome.session_dir / "recording.wav";
        if (fs::exists(stored, ec) && fs::file_size(stored, ec) == fs::file_size(recording, ec)) fs::remove(recording, ec);

        // Takes you recorded earlier are never replaced without asking.
        phase = report.protected_skipped.empty() ? Phase::Done : Phase::Decide;
    }

    // Replace the takes recorded earlier by hand; the old ones are kept in takes\previous.
    void replace_earlier_takes() {
        speak::ApplyOptions options;
        options.replace_manual = true;
        const auto before = report;
        report = speak::apply_to_project(project, output, options);
        report.accepted = before.accepted;
        report.needs_review = before.needs_review;
        report.missing = before.missing;
        phase = Phase::Done;
    }

    void leave() { navigate(ScreenAction::GoSession, 0); }
};

// ── Rendering ────────────────────────────────────────────────────────────────

Element level_meter(float level) {
    static const char* glyphs[] = {"\xe2\x96\x81", "\xe2\x96\x82", "\xe2\x96\x83", "\xe2\x96\x84",
                                   "\xe2\x96\x85", "\xe2\x96\x86", "\xe2\x96\x87", "\xe2\x96\x88"};
    const int n = std::clamp(static_cast<int>(level * 8.0f), 0, 7);
    return text(glyphs[n]) | color(level > 0.9f ? Color::Red : kTeleListening);
}

Element status_bar(SpeakState& s, const speak::LiveSnapshot& snap) {
    const auto phase = s.phase.load();
    const int total = static_cast<int>(s.clips.size());
    const float progress = s.prompter.total_words > 0
        ? static_cast<float>(snap.state.anchor) / static_cast<float>(s.prompter.total_words) : 0.f;
    const int clip = std::min(snap.state.clip, std::max(0, total - 1));

    Element rec = phase == Phase::Starting
        ? (text("\xe2\x97\x8f starting\xe2\x80\xa6") | color(kTelePaused) | bold)
        : (text("\xe2\x97\x8f REC") | color(Color::Red) | bold);
    Element recogniser;
    {
        std::lock_guard lock(s.mutex);
        if (!s.live_error.empty()) recogniser = text("live following unavailable") | color(kTelePaused);
        else if (!snap.recognising) recogniser = text("loading the recogniser\xe2\x80\xa6") | color(kTeleWorking);
        else recogniser = text(snap.state.tracking ? "following you" : "listening")
                          | color(snap.state.tracking ? kTeleListening : kTeleWorking);
    }
    return hbox({
        text("  "), rec, text("  " + clock_text(snap.recorded_ms) + "  "),
        dim(text(std::format("\xc2\xb7  clip {}/{}  \xc2\xb7  take {}  \xc2\xb7  ", clip + 1, total,
                             total > 0 ? snap.takes[static_cast<std::size_t>(clip)] : 1))),
        gauge(progress) | size(WIDTH, EQUAL, 22) | color(kTeleNext),
        text(std::format(" {:3.0f}%", progress * 100)),
        filler(), recogniser, text("  "), level_meter(s.display_level), text("  "),
    });
}

Element processing_view(SpeakState& s) {
    Elements lines;
    {
        std::lock_guard lock(s.mutex);
        for (const auto& l : s.log)
            lines.push_back(hbox({text("  "), text("\xe2\x9c\x93 ") | color(kTeleListening), text(l)}));
    }
    lines.push_back(text(""));
    lines.push_back(hbox({text("  "), text("working\xe2\x80\xa6 ") | color(kTeleWorking),
                          gauge(static_cast<float>(s.progress.load())) | size(WIDTH, EQUAL, 30)}));
    return vbox(std::move(lines));
}

Element decide_view(SpeakState& s) {
    std::string clips;
    for (const int i : s.report.protected_skipped) clips += (clips.empty() ? "" : ", ") + std::to_string(i);
    Elements v;
    v.push_back(hbox({text("  "), text("\xe2\x9c\x93 Your narration is processed.") | bold | color(kTeleListening)}));
    v.push_back(text(""));
    v.push_back(hbox({text("  "), paragraph(std::format("{} clip(s) already have a take you recorded earlier: {}.",
                                                       s.report.protected_skipped.size(), clips))}));
    v.push_back(hbox({text("  "), text("The new narration has a take for each of them.")}));
    v.push_back(text(""));
    v.push_back(hbox({text("  "), text(" Enter ") | bold | inverted | color(kTeleListening),
                      text("  Replace them with the new takes"), dim(text("   (your old takes are kept in takes\\previous)"))}));
    v.push_back(text(""));
    v.push_back(hbox({text("  "), text("   n   ") | bold | inverted, text("  Keep my earlier takes")}));
    v.push_back(text(""));
    v.push_back(hbox({text("  "), dim(text(std::format("{} accepted, {} need review, {} missing in the new narration.",
                                                       s.report.accepted, s.report.needs_review, s.report.missing)))}));
    return vbox(std::move(v));
}

Element done_view(SpeakState& s) {
    Elements v;
    v.push_back(hbox({text("  "), text("\xe2\x9c\x93 Done. ") | bold | color(kTeleListening),
                      text(std::format("{} take(s) filled in.", s.report.written))}));
    v.push_back(text(""));
    v.push_back(hbox({text("  "), text(std::format("{} accepted", s.report.accepted)) | color(kTeleListening), text("   "),
                      text(std::format("{} need review", s.report.needs_review)) | color(Color::Yellow), text("   "),
                      text(std::format("{} missing", s.report.missing)) | color(Color::Red)}));
    v.push_back(text(""));
    int shown = 0;
    for (std::size_t c = 0; c < s.result.size() && shown < 14; ++c) {
        const auto& r = s.result[c];
        if (r.state == speak::ClipState::accepted) continue;
        ++shown;
        std::string preview = s.texts[c];
        for (auto& ch : preview) if (ch == '\n') ch = ' ';
        if (preview.size() > 44) preview = preview.substr(0, 43) + "\xe2\x80\xa6";
        const bool review = r.state == speak::ClipState::needs_review;
        v.push_back(hbox({text("  "), text(std::format("{:>3}  ", r.srt_index)),
                          (review ? text("review  ") | color(Color::Yellow) : text("missing ") | color(Color::Red)),
                          text(preview) | flex, dim(text("  " + r.note)), text("  ")}));
    }
    if (!s.report.replaced.empty()) {
        v.push_back(text(""));
        v.push_back(hbox({text("  "), text(std::format("Replaced your earlier take for {} clip(s); the old ones are in takes\\previous.",
                                                      s.report.replaced.size())) | color(kTelePaused)}));
    } else if (!s.report.protected_skipped.empty()) {
        v.push_back(text(""));
        std::string idx;
        for (const int i : s.report.protected_skipped) idx += (idx.empty() ? "" : ", ") + std::to_string(i);
        v.push_back(hbox({text("  "), text("Kept your earlier takes for clip(s) " + idx + ".") | color(kTelePaused)}));
    }
    v.push_back(text(""));
    v.push_back(hbox({text("  "), dim(text("Fix a clip with r (record) from the review list. The original recording is kept in " +
                                            (s.session_dir.empty() ? std::string("the session folder") : s.session_dir.string()) + "."))}));
    return vbox(std::move(v));
}

} // namespace

Component make_speak_component(core::Project& project, AudioRecorder& recorder, ScreenInteractive& screen,
                               NavigateFunc navigate)
{
    if (project.entries().empty()) {
        auto renderer = Renderer([]() -> Element {
            return borderRounded(vbox({app_header("Speak"), separator(), text(""),
                                       hbox({text("  "), text("There are no subtitles to narrate.")}), text(""),
                                       hbox({text("  "), dim(text("q  back")), filler()}), text("")}));
        });
        return CatchEvent(renderer, [navigate](Event e) {
            if (e.is_character() && e.character() == "q") { navigate(ScreenAction::GoSession, 0); return true; }
            return false;
        });
    }

    auto state = std::make_shared<SpeakState>(project, recorder, screen, std::move(navigate));

    auto renderer = Renderer([state]() -> Element {
        auto& s = *state;
        const auto phase = s.phase.load();
        const auto snap = s.engine->snapshot();
        s.display_level = std::max(snap.level, s.display_level * 0.85f);

        // Visual acknowledgement when a restart is detected.
        if (snap.retry_serial != s.seen_retry_serial) {
            s.seen_retry_serial = snap.retry_serial;
            s.retry_at = std::chrono::steady_clock::now();
            const int clip = snap.retry_clip;
            s.retry_text = snap.retry_by_sorry
                ? std::format("Heard \xe2\x80\x9csorry\xe2\x80\x9d \xe2\x80\x94 back to the start of clip {}", clip + 1)
                : std::format("Starting clip {} again \xe2\x80\x94 the earlier attempt is set aside", clip + 1);
        }
        const bool flash = s.seen_retry_serial > 0 &&
                           std::chrono::steady_clock::now() - s.retry_at < std::chrono::seconds(3);

        const int dims_y = Terminal::Size().dimy;
        const int dims_x = Terminal::Size().dimx;
        const int rows = std::max(6, dims_y - 11);

        Element body;
        Element footer;
        if (phase == Phase::Failed) {
            Elements v;
            std::string message;
            { std::lock_guard lock(s.mutex); message = s.error; }
            v.push_back(hbox({text("  "), text("\xe2\x9c\x97 Could not finish") | bold | color(Color::Red)}));
            v.push_back(text(""));
            std::istringstream in(message);
            for (std::string line; std::getline(in, line);) v.push_back(hbox({text("  "), paragraph(line)}));
            body = vbox(std::move(v));
            footer = dim(text("enter / q  back"));
        } else if (phase == Phase::Processing) {
            body = processing_view(s);
            footer = dim(text("processing the recording\xe2\x80\xa6"));
        } else if (phase == Phase::Decide) {
            body = decide_view(s);
            footer = dim(text("Enter  replace    n  keep my earlier takes"));
        } else if (phase == Phase::Done) {
            body = done_view(s);
            footer = dim(text("Enter  continue"));
        } else {
            body = render_teleprompter(s.prompter, snap, rows, std::max(24, dims_x - 16));
            footer = dim(text("say \xe2\x80\x9csorry\xe2\x80\x9d to redo the clip you are reading"));
        }

        // What to press, always visible while recording; louder once the last clip has been read.
        const bool at_end = s.prompter.total_words > 0 &&
                            (snap.state.anchor >= s.prompter.total_words - 1 ||
                             std::all_of(snap.completed.begin(), snap.completed.end(), [](bool c) { return c; }));
        Element hint;
        if (s.confirm_leave) {
            hint = hbox({text("  "), text(" Leave without processing? ") | bold | inverted | color(kTelePaused),
                         text("  q = leave (recording kept)    Enter = finish and process  ")});
        } else if (at_end) {
            hint = hbox({text("  "), text(" You reached the end of the script ") | bold | inverted | color(kTeleListening),
                         text("  Press ") , text("Enter") | bold | color(kTeleListening),
                         text(" to finish and process your narration  ")});
        } else {
            hint = hbox({text("  "), text("Enter") | bold | color(kTeleNext), dim(text("  finish and process      ")),
                         text("q") | bold, dim(text("  leave without processing"))});
        }

        Elements top;
        top.push_back(app_header("Speak"));
        top.push_back(separator());
        if (phase == Phase::Starting || phase == Phase::Recording) {
            top.push_back(status_bar(s, snap));
            if (flash) top.push_back(hbox({text("  "), text("\xe2\x86\xba " + s.retry_text) | color(kTelePaused) | bold}));
            else top.push_back(hint);
            {
                std::lock_guard lock(s.mutex);
                if (!s.live_error.empty())
                    top.push_back(hbox({text("  "), text("Live following is off: " + s.live_error) | color(kTelePaused), filler()}));
            }
            top.push_back(separator());
        } else {
            top.push_back(text(""));
        }
        top.push_back(body | flex);
        top.push_back(text(""));
        top.push_back(hbox({text("  "), footer, filler()}));
        return borderRounded(vbox(std::move(top)));
    });

    return CatchEvent(renderer, [state](Event event) -> bool {
        auto& s = *state;
        const auto phase = s.phase.load();
        const bool enter = event == Event::Return;
        const std::string ch = event.is_character() ? event.character() : "";

        if (phase == Phase::Recording || phase == Phase::Starting) {
            if (phase == Phase::Recording && (enter || ch == "f")) { s.confirm_leave = false; s.finish(); return true; }
            if (ch == "q" || event == Event::Escape) {
                if (s.confirm_leave || phase == Phase::Starting) s.leave();
                else s.confirm_leave = true;                 // ask first: leaving skips the processing
                return true;
            }
            s.confirm_leave = false;
            return true;
        }
        if (phase == Phase::Decide) {
            if (enter || ch == "y") { s.replace_earlier_takes(); return true; }
            if (ch == "n" || ch == "q" || event == Event::Escape) { s.phase = Phase::Done; return true; }
            return true;
        }
        if (phase == Phase::Done || phase == Phase::Failed) {
            if (enter || ch == "q" || event == Event::Escape) { s.leave(); return true; }
        }
        return true;
    });
}

} // namespace tui
