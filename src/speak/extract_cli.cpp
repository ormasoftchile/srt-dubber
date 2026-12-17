#include "speak/extract_cli.hpp"

#include <filesystem>
#include <optional>
#include <print>
#include <string>
#include <string_view>

#include "core/project.hpp"
#include "speak/apply.hpp"
#include "speak/pipeline.hpp"
#include "srt/parser.hpp"

namespace fs = std::filesystem;

namespace speak {

namespace {

std::string preview(const std::string& text) {
    std::string t;
    for (unsigned char c : text) t += c < 0x20 ? ' ' : static_cast<char>(c);
    return t.size() > 46 ? t.substr(0, 45) + "~" : t;
}

} // namespace

int run_extract_takes(int argc, char* argv[]) {
    constexpr auto usage =
        "Usage: srt-dubber --extract-takes <input.srt> <recording.wav> "
        "[--apply] [--replace-manual] [--vosk-dir DIR] [--model DIR] [--audit] [--no-refine] [--retranscribe]";
    if (argc < 4) { std::println(stderr, "{}", usage); return 1; }

    PipelineRequest req;
    req.srt_path = argv[2];
    req.recording = argv[3];
    bool apply = false, replace_manual = false;
    for (int i = 4; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--vosk-dir" && i + 1 < argc) req.vosk_dir = argv[++i];
        else if (a == "--model" && i + 1 < argc) req.model_dir = argv[++i];
        else if (a == "--audit") req.audit = true;
        else if (a == "--no-refine") req.refine = false;
        else if (a == "--retranscribe") req.retranscribe = true;
        else if (a == "--apply") apply = true;
        else if (a == "--replace-manual") { apply = true; replace_manual = true; }
        else { std::println(stderr, "Error: unknown option {}\n{}", a, usage); return 1; }
    }
    if (!fs::exists(req.srt_path)) { std::println(stderr, "Error: SRT file not found: {}", req.srt_path.string()); return 1; }
    if (!fs::exists(req.recording)) { std::println(stderr, "Error: recording not found: {}", req.recording.string()); return 1; }
    req.entries = srt::SrtParser::parse(req.srt_path);

    std::optional<core::Project> project;
    if (apply) {
        project = core::Project::load_or_create(req.srt_path);
        req.protected_srt_indices = manual_take_indices(*project);
    }

    const auto result = run_pipeline(
        req,
        [](const std::string& line) { std::println("{}", line); },
        [](double f) { std::print(stderr, "\r  {:3.0f}%", f * 100); });
    std::println(stderr, "");
    if (!result.ok) { std::println(stderr, "Error: {}", result.error); return 1; }

    std::println("\n{:>4}  {:<13} {:<46} note", "clip", "state", "text");
    for (std::size_t c = 0; c < result.output.clips.size(); ++c) {
        const auto& e = result.output.clips[c];
        std::println("{:>4}  {:<13} {:<46} {}", e.srt_index, to_string(e.state), preview(req.entries[c].text), e.note);
    }
    int accepted = 0, review = 0, missing = 0;
    for (const auto& e : result.output.clips)
        (e.state == ClipState::accepted ? accepted : e.state == ClipState::needs_review ? review : missing)++;
    std::println("\n{} accepted, {} need review, {} missing.", accepted, review, missing);
    std::println("Session: {}", result.session_dir.string());

    if (apply) {
        ApplyOptions options;
        options.replace_manual = replace_manual;
        const auto report = apply_to_project(*project, result.output, options);
        std::println("Wrote {} take(s) into the project.", report.written);
        for (const int idx : report.replaced)
            std::println("Replaced your earlier take for clip {} (the old one is in takes\\previous).", idx);
        if (!report.protected_skipped.empty())
            std::println("Kept your earlier takes for {} clip(s) recorded by hand; add --replace-manual to replace them.",
                         report.protected_skipped.size());
    }
    return 0;
}

} // namespace speak
