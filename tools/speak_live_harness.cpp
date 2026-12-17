// Feeds a WAV through the live Speak engine exactly as the microphone tap would,
// then runs the processing pipeline and fills a project. For manual verification:
//   speak-live-harness <input.srt> <recording.wav> [speed]
// `speed` is how much faster than real time to feed the audio (default 8).
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string_view>
#include <thread>

#include "audio/recorder.hpp"
#include "core/project.hpp"
#include "ftxui/component/component.hpp"
#include "ftxui/component/event.hpp"
#include "ftxui/component/screen_interactive.hpp"
#include "ftxui/dom/elements.hpp"
#include "ftxui/screen/screen.hpp"
#include "tui/screens/speak_screen.hpp"
#include "speak/apply.hpp"
#include "speak/live_engine.hpp"
#include "speak/pipeline.hpp"
#include "speak/wav_io.hpp"
#include "speech/text.hpp"
#include "srt/parser.hpp"

namespace fs = std::filesystem;

int main(int argc, char* argv[]) {
    if (argc == 3 && std::string_view(argv[1]) == "--screen") {
        // Runs the real Speak screen component (microphone, recogniser, processing, project) without a terminal.
        const fs::path dir = fs::temp_directory_path() / "srt-dubber-screen-smoke";
        fs::remove_all(dir);
        fs::create_directories(dir);
        fs::copy_file(argv[2], dir / "t.srt");
        auto project = core::Project::load_or_create(dir / "t.srt");
        AudioRecorder recorder;
        auto screen = ftxui::ScreenInteractive::FixedSize(100, 28);
        tui::ScreenAction nav = tui::ScreenAction::None;
        auto component = tui::make_speak_component(project, recorder, screen,
                                                   [&](tui::ScreenAction a, int) { nav = a; });
        auto show = [&](const char* title) {
            auto s = ftxui::Screen::Create(ftxui::Dimension::Fixed(100), ftxui::Dimension::Fixed(28));
            ftxui::Render(s, component->Render());
            std::printf("=== %s ===\n", title);
            for (int y = 0; y < s.dimy(); ++y) {
                std::string row;
                for (int x = 0; x < s.dimx(); ++x) row += s.PixelAt(x, y).character;
                while (!row.empty() && row.back() == ' ') row.pop_back();
                if (!row.empty()) std::printf("%s\n", row.c_str());
            }
        };
        std::this_thread::sleep_for(std::chrono::seconds(4));
        show("recording");
        component->OnEvent(ftxui::Event::Character("q"));
        show("after pressing q once");
        component->OnEvent(ftxui::Event::Return);
        for (int i = 0; i < 300; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            auto s = ftxui::Screen::Create(ftxui::Dimension::Fixed(100), ftxui::Dimension::Fixed(28));
            ftxui::Render(s, component->Render());
            std::string all;
            for (int y = 0; y < s.dimy(); ++y) for (int x = 0; x < s.dimx(); ++x) all += s.PixelAt(x, y).character;
            if (all.find("Done.") != std::string::npos || all.find("Could not finish") != std::string::npos) break;
        }
        show("after finishing");
        component->OnEvent(ftxui::Event::Return);
        std::printf("leaving the screen requested: %s\n", nav == tui::ScreenAction::GoSession ? "yes" : "no");
        component.reset();
        fs::remove_all(dir);
        return 0;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--mic") {
        // Records 3 s from the default microphone and checks the live tap receives the same audio.
        speak::LiveEngine engine({{1, {"hello"}}}, {"hello", "[unk]"});
        AudioRecorder recorder;
        recorder.set_sample_tap([&](const float* s, std::size_t n) { engine.feed(s, n); });
        const fs::path out = fs::temp_directory_path() / "srt-dubber-mic-check.wav";
        if (!recorder.start(out)) { std::fprintf(stderr, "cannot start the microphone: %s\n", recorder.last_error().c_str()); return 1; }
        while (recorder.is_warming_up()) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        recorder.set_capture_active(true);
        std::this_thread::sleep_for(std::chrono::seconds(3));
        const auto fed = engine.snapshot().recorded_ms;
        recorder.stop();
        speak::Audio a;
        const auto err = speak::read_wav(out, a);
        std::printf("tap received %lld ms; recording file holds %lld ms (%s)\n", static_cast<long long>(fed),
                    static_cast<long long>(a.duration_ms()), err.empty() ? "readable" : err.c_str());
        fs::remove(out);
        const bool ok = err.empty() && fed > 2500 && std::abs(fed - a.duration_ms()) < 600;
        std::printf(ok ? "mic tap OK\n" : "mic tap FAILED\n");
        return ok ? 0 : 1;
    }
    if (argc < 3) { std::fprintf(stderr, "Usage: speak-live-harness <input.srt> <recording.wav> [speed]\n       speak-live-harness --mic\n"); return 1; }
    const fs::path srt_path = argv[1], wav = argv[2];
    const double speed = argc > 3 ? std::atof(argv[3]) : 8.0;

    speak::Audio audio;
    if (const auto err = speak::read_wav(wav, audio); !err.empty()) { std::fprintf(stderr, "%s\n", err.c_str()); return 1; }
    if (audio.sample_rate != 48000) { std::fprintf(stderr, "the harness needs a 48 kHz recording\n"); return 1; }

    const auto entries = srt::SrtParser::parse(srt_path);
    std::vector<speak::ScriptClip> clips;
    std::vector<std::string> texts;
    for (const auto& e : entries) { clips.push_back({e.index, speech::match_words(e.text)}); texts.push_back(e.text); }

    speak::LiveEngine engine(clips, speech::build_grammar(texts));
    std::string error;
    if (!engine.start(speech::locate_vosk(), error)) { std::fprintf(stderr, "recogniser: %s\n", error.c_str()); return 1; }

    // Feed 10 ms chunks, as the audio callback does.
    const std::size_t chunk = 480;
    const auto t0 = std::chrono::steady_clock::now();
    int last_clip = -1;
    for (std::size_t i = 0; i < audio.samples.size(); i += chunk) {
        engine.feed(audio.samples.data() + i, std::min(chunk, audio.samples.size() - i));
        const auto due = t0 + std::chrono::duration<double>(static_cast<double>(i) / 48000.0 / speed);
        std::this_thread::sleep_until(due);
        const auto s = engine.snapshot();
        if (s.state.clip != last_clip) {
            last_clip = s.state.clip;
            std::printf("  %5.1fs  clip %d/%zu  anchor %d  (%s)\n", static_cast<double>(i) / 48000.0, last_clip + 1,
                        clips.size(), s.state.anchor, s.state.tracking ? "following" : "listening");
        }
    }
    std::this_thread::sleep_for(std::chrono::seconds(2));
    const auto live = engine.snapshot();
    engine.stop();
    int completed = 0, retried = 0;
    for (std::size_t c = 0; c < clips.size(); ++c) { completed += live.completed[c]; retried += live.takes[c] > 1; }
    std::printf("live: position %d of %d words, %d/%zu clips complete, %d restarted\n", live.state.anchor,
                [&] { int n = 0; for (const auto& c : clips) n += static_cast<int>(c.words.size()); return n; }(), completed,
                clips.size(), retried);

    // Processing and filling the project.
    const fs::path dir = fs::temp_directory_path() / "srt-dubber-live-harness";
    fs::remove_all(dir);
    fs::create_directories(dir);
    fs::copy_file(srt_path, dir / "t.srt");
    auto project = core::Project::load_or_create(dir / "t.srt");

    speak::PipelineRequest req;
    req.srt_path = dir / "t.srt";
    req.entries = entries;
    req.recording = wav;
    const auto result = speak::run_pipeline(req, [](const std::string& l) { std::printf("  %s\n", l.c_str()); });
    if (!result.ok) { std::fprintf(stderr, "pipeline: %s\n", result.error.c_str()); return 1; }
    const auto report = speak::apply_to_project(project, result.output);
    std::printf("project: %d written, %d accepted, %d need review, %d missing\n", report.written, report.accepted,
                report.needs_review, report.missing);
    int on_disk = 0;
    for (const auto& e : project.entries()) on_disk += fs::exists(e.raw_take_path);
    std::printf("takes on disk: %d of %zu\n", on_disk, project.entries().size());
    return 0;
}
