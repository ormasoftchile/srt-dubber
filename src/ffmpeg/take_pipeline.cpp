#include "ffmpeg/take_pipeline.hpp"

namespace ffmpeg {

std::string import_takes(
    std::vector<core::ProjectEntry>& entries,
    const std::filesystem::path& input_dir)
{
    for (auto& entry : entries) {
        const auto take = input_dir / (std::to_string(entry.index) + ".wav");
        if (!std::filesystem::exists(take)) {
            return "take not found for subtitle " + std::to_string(entry.index) +
                   ": " + take.string();
        }
        entry.raw_take_path = take.string();
        entry.processed_take_path.clear();
        entry.processed_duration_ms = -1;
        entry.status = core::TakeStatus::pending;
    }
    return {};
}

PrepareTakesResult prepare_takes(
    std::vector<core::ProjectEntry>& entries,
    const std::filesystem::path& output_dir,
    TakeProcessor& processor,
    std::function<void(const std::string&)> progress_cb,
    bool fit_to_slots)
{
    PrepareTakesResult result;
    std::filesystem::create_directories(output_dir);

    // Fail fast with actionable guidance when the external tools are missing,
    // before touching any take.
    if (const auto tool_error = processor.check_tools(); !tool_error.empty()) {
        result.error = tool_error;
        return result;
    }

    for (auto& entry : entries) {
        if (entry.raw_take_path.empty() || !std::filesystem::exists(entry.raw_take_path)) {
            const auto raw_candidate = output_dir.parent_path() / "takes" / (std::to_string(entry.index) + ".wav");
            if (std::filesystem::exists(raw_candidate)) {
                entry.raw_take_path = raw_candidate.string();
            }
        }

        if (entry.processed_take_path.empty() || !std::filesystem::exists(entry.processed_take_path)) {
            const auto proc_candidate = output_dir / (std::to_string(entry.index) + ".wav");
            if (std::filesystem::exists(proc_candidate)) {
                entry.processed_take_path = proc_candidate.string();
            }
        }

        if (!entry.processed_take_path.empty() &&
            std::filesystem::exists(entry.processed_take_path) &&
            (entry.raw_take_path.empty() || !std::filesystem::exists(entry.raw_take_path) ||
             std::filesystem::last_write_time(entry.processed_take_path) >=
                 std::filesystem::last_write_time(entry.raw_take_path))) {
            if (entry.processed_duration_ms <= 0) {
                const auto duration_ms = processor.get_duration_ms(entry.processed_take_path);
                if (duration_ms <= 0) {
                    result.error = "take " + std::to_string(entry.index) +
                        ": could not read processed take duration";
                    return result;
                }
                entry.processed_duration_ms = duration_ms;
                entry.status = fit_to_slots && entry.slot_duration_ms > 0 &&
                    duration_ms > entry.slot_duration_ms
                    ? core::TakeStatus::overflow
                    : core::TakeStatus::ok;
            }
            result.clips.push_back({
                entry.processed_take_path,
                entry.start_ms,
                entry.index,
                entry.processed_duration_ms,
                entry.slot_duration_ms,
            });
            continue;
        }

        if (entry.raw_take_path.empty()) {
            continue;
        }
        if (!std::filesystem::exists(entry.raw_take_path)) {
            result.error = "raw take not found for subtitle " + std::to_string(entry.index);
            return result;
        }

        if (progress_cb) {
            progress_cb("Processing take " + std::to_string(entry.index) + "...");
        }

        const auto output = output_dir / (std::to_string(entry.index) + ".wav");
        const auto processed = processor.process_take(
            entry.raw_take_path, output,
            fit_to_slots ? entry.slot_duration_ms : 0);
        if (!processed.success) {
            result.error = "take " + std::to_string(entry.index) + ": " + processed.error;
            return result;
        }

        entry.processed_take_path = output.string();
        entry.processed_duration_ms = processed.duration_ms;
        entry.status = processed.is_overflow
            ? core::TakeStatus::overflow
            : processed.was_stretched
                ? core::TakeStatus::stretched
                : core::TakeStatus::ok;
        result.clips.push_back({
            output,
            entry.start_ms,
            entry.index,
            processed.duration_ms,
            entry.slot_duration_ms,
        });
    }

    result.success = true;
    return result;
}

} // namespace ffmpeg