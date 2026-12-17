#pragma once
#include "ffmpeg/types.hpp"
#include <filesystem>
#include <functional>
#include <string>
#include <vector>
#include <cstdint>

namespace ffmpeg {

struct AssembleResult {
    bool        success {false};
    std::string error;
    // ffmpeg warnings (dropped frames, filter reconfiguration, ...) reported even on success.
    std::vector<std::string> warnings;
};

TimelinePlan build_timeline_plan(const std::vector<ProcessedClip>& clips);

std::string build_timeline_extension_command(
    const std::filesystem::path& input,
    const std::filesystem::path& output,
    const std::vector<TimelineHold>& holds,
    bool source_has_audio,
    double source_fps
);

std::string build_mux_command(
    const std::filesystem::path& video_input,
    const std::filesystem::path& voiceover_input,
    const std::filesystem::path& video_output,
    int64_t video_duration_ms,
    bool source_has_audio
);

class FfmpegAssembler {
public:
    // Build voiceover.wav aligned to SRT timing then mux into video_out.
    AssembleResult assemble(
        const std::vector<ProcessedClip>& clips,
        int64_t video_duration_ms,
        const std::filesystem::path& video_input,
        const std::filesystem::path& voiceover_out,
        const std::filesystem::path& video_out,
        std::function<void(int, int)> progress_cb  // (current, total)
    );

private:
    int64_t get_video_duration_ms(const std::filesystem::path& mp4);
    bool has_audio_stream(const std::filesystem::path& media);
};

} // namespace ffmpeg
