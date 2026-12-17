#include "speak/apply.hpp"

#include <chrono>
#include <ctime>
#include <filesystem>
#include <set>
#include <string>

namespace fs = std::filesystem;

namespace speak {

namespace {

bool has_manual_take(const core::ProjectEntry& e) {
    std::error_code ec;
    return !e.raw_take_path.empty() && fs::exists(e.raw_take_path, ec) && e.source != "speak";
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

} // namespace

std::set<int> manual_take_indices(const core::Project& project) {
    std::set<int> out;
    for (const auto& e : project.entries())
        if (has_manual_take(e)) out.insert(e.index);
    return out;
}

ApplyReport apply_to_project(core::Project& project, const ExtractOutput& output, const ApplyOptions& options) {
    ApplyReport report;
    std::error_code ec;
    fs::create_directories(project.takes_dir(), ec);
    const std::string when = stamp();
    bool project_backed_up = false;

    for (const auto& clip : output.clips) {
        switch (clip.state) {
        case ClipState::accepted: ++report.accepted; break;
        case ClipState::needs_review: ++report.needs_review; break;
        case ClipState::missing: ++report.missing; break;
        }
        if (clip.state == ClipState::missing || clip.attempt < 0) continue;

        core::ProjectEntry* entry = nullptr;
        for (auto& e : project.entries())
            if (e.index == clip.srt_index) { entry = &e; break; }
        if (!entry) continue;

        const bool manual = has_manual_take(*entry);
        if (manual && !options.replace_manual) {
            report.protected_skipped.push_back(entry->index);
            continue;
        }

        if (manual) {
            // Keep what is being replaced: the project file once, and each old take.
            const fs::path previous = project.takes_dir() / "previous";
            fs::create_directories(previous, ec);
            if (!project_backed_up) {
                const fs::path file = project.takes_dir().parent_path() / (project.display_name() + "-project.json");
                fs::copy_file(file, previous / (project.display_name() + "-project-" + when + ".json"),
                              fs::copy_options::overwrite_existing, ec);
                project_backed_up = true;
            }
            fs::copy_file(entry->raw_take_path, previous / (std::to_string(entry->index) + "-" + when + ".wav"),
                          fs::copy_options::overwrite_existing, ec);
            report.replaced.push_back(entry->index);
        }

        const fs::path target = project.takes_dir() / (std::to_string(entry->index) + ".wav");
        fs::copy_file(clip.file, target, fs::copy_options::overwrite_existing, ec);
        if (ec) continue;

        entry->raw_take_path = target.string();
        entry->processed_take_path.clear();
        entry->raw_duration_ms = clip.end_ms - clip.start_ms;
        entry->processed_duration_ms = -1;
        entry->status = core::TakeStatus::pending;
        entry->source = "speak";
        entry->review = clip.state == ClipState::needs_review ? (clip.note.empty() ? "needs review" : clip.note) : "";
        ++report.written;
    }
    project.save();
    return report;
}

} // namespace speak
