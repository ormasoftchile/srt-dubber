#include "ffmpeg/assembler.hpp"
#include "ffmpeg/tooling.hpp"

#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <format>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

#ifdef _MSC_VER
#define popen  _popen
#define pclose _pclose
#endif

namespace ffmpeg {

#ifdef _WIN32
constexpr std::string_view kDevNull = "2>NUL";
#else
constexpr std::string_view kDevNull = "2>/dev/null";
#endif

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static bool run_capture(const std::string& cmd, std::string& output)
{
    const std::string err_path = tooling::capture_file_path();

#ifdef _WIN32
    SECURITY_ATTRIBUTES attributes{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE read_pipe, write_pipe;
    if (!CreatePipe(&read_pipe, &write_pipe, &attributes, 0))
        return false;
    HANDLE null_stream = CreateFileW(
        L"NUL", GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, &attributes,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (!SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0) ||
        null_stream == INVALID_HANDLE_VALUE) {
        CloseHandle(read_pipe);
        CloseHandle(write_pipe);
        if (null_stream != INVALID_HANDLE_VALUE) CloseHandle(null_stream);
        return false;
    }

    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = null_stream;
    startup.hStdOutput = write_pipe;
    startup.hStdError = write_pipe;
    PROCESS_INFORMATION process{};
    std::string command = cmd;
    const bool started = CreateProcessA(
        nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
        nullptr, nullptr, &startup, &process) != FALSE;
    CloseHandle(null_stream);
    CloseHandle(write_pipe);
    if (!started) {
        CloseHandle(read_pipe);
        return false;
    }

    char buffer[4096];
    DWORD length;
    while (ReadFile(read_pipe, buffer, sizeof(buffer), &length, nullptr) && length > 0)
        output.append(buffer, length);
    CloseHandle(read_pipe);

    const DWORD wait_result = WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exit_code = 1;
    const bool success = wait_result == WAIT_OBJECT_0 &&
        GetExitCodeProcess(process.hProcess, &exit_code) && exit_code == 0;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return success;
#else
    FILE* pipe = ::popen((cmd + " 2>&1").c_str(), "r");
    if (!pipe) return false;
    char buffer[4096];
    while (fgets(buffer, sizeof(buffer), pipe))
        output += buffer;
    return ::pclose(pipe) == 0;
#endif

    std::ifstream in(err_path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    in.close();
    std::error_code ec;
    std::filesystem::remove(err_path, ec);
    detail = tooling::tail_detail(text, 6);
    return exit_code == 0;
}

static bool run_asm(std::string_view step, const std::string& cmd, std::string& detail,
                    std::vector<std::string>& warnings)
{
    std::string output;
    const bool success = run_capture(cmd, output);
    std::istringstream lines(output);
    std::string line;
    std::string dropped;
    while (std::getline(lines, line)) {
        if (line.ends_with('\r')) line.pop_back();
        if (line.starts_with("drop_frames=")) {
            dropped = line.substr(12);
        } else if (line.find("[warning]") != std::string::npos ||
                   line.find("[error]") != std::string::npos ||
                   line.find("Reconfiguring filter graph") != std::string::npos) {
            detail += "\n" + line;
        }
    }
    if (!dropped.empty() && dropped != "0")
        detail += "\nffmpeg dropped " + dropped + " video frames";
    std::istringstream found(detail);
    while (std::getline(found, line))
        if (!line.empty()) warnings.push_back(std::format("{}: {}", step, line));
    if (!success && detail.empty())
        detail = output.empty() ? "\nCould not run ffmpeg" : "\n" + output;
    return success;
}

constexpr std::string_view kFfmpeg = "ffmpeg -y -nostdin -hide_banner -loglevel repeat+level+info -nostats -progress pipe:1";

static std::string qa(const std::filesystem::path& p)
{
    return "\"" + p.string() + "\"";
}

struct VideoFrames {
    int64_t count = 0;
    double first = 0;
    double last = 0;
    double fps = 0;
    double start = 0;
};

static bool parse_double(std::string_view text, double& value)
{
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() && std::isfinite(value);
}

static std::optional<VideoFrames> probe_video(const std::filesystem::path& path, std::string& error)
{
    std::string output;
    if (!run_capture(std::format("ffprobe -loglevel level+error -select_streams v:0 "
                                 "-show_entries frame=best_effort_timestamp_time:stream=r_frame_rate:format=start_time "
                                 "-of compact {}", qa(path)), output)) {
        error = "ffprobe failed" + (output.empty() ? std::string{} : ": " + output);
        return std::nullopt;
    }

    VideoFrames video;
    std::istringstream lines(output);
    std::string line;
    while (std::getline(lines, line)) {
        if (line.ends_with('\r')) line.pop_back();
        const auto eq = line.find('=');
        const auto value = eq == std::string::npos ? std::string_view{} : std::string_view(line).substr(eq + 1);
        if (line.starts_with("frame|best_effort_timestamp_time=")) {
            double pts;
            if (!parse_double(value.substr(0, value.find('|')), pts)) {
                error = "ffprobe did not return a video frame timestamp";
                return std::nullopt;
            }
            if (video.count++ == 0) video.first = pts;
            video.last = pts;
        } else if (line.starts_with("stream|r_frame_rate=")) {
            const auto slash = value.find('/');
            double numerator, denominator;
            if (slash != std::string_view::npos && parse_double(value.substr(0, slash), numerator) &&
                parse_double(value.substr(slash + 1), denominator) && denominator > 0)
                video.fps = numerator / denominator;
        } else if (line.starts_with("format|start_time=") && value != "N/A") {
            if (!parse_double(value, video.start)) {
                error = "ffprobe returned an invalid container start time";
                return std::nullopt;
            }
        } else if (line.find("[error]") != std::string::npos) {
            error = line;
            return std::nullopt;
        }
    }
    if (video.count == 0) {
        error = "ffprobe found no video frames";
        return std::nullopt;
    }
    return video;
}

static bool verify_video(std::string_view step, const std::filesystem::path& path,
                         int64_t expected_frames, double expected_last,
                         const std::string& warnings, std::string& error)
{
    std::string probe_error;
    const auto actual = probe_video(path, probe_error);
    if (!actual) {
        error = std::format("{} video verification failed: {}{}", step, probe_error, warnings);
        return false;
    }
    if (std::abs(actual->count - expected_frames) > 2 || std::abs(actual->last - expected_last) > 0.1) {
        error = std::format("{} video does not match the plan: got {} frames ending at {:.3f} s, "
                            "expected {} frames ending at {:.3f} s (difference: {:+d} frames, {:+.3f} s){}",
                            step, actual->count, actual->last, expected_frames, expected_last,
                            actual->count - expected_frames, actual->last - expected_last, warnings);
        return false;
    }
    return true;
}

static std::string seconds(int64_t milliseconds)
{
    return std::format("{}.{:03d}", milliseconds / 1000, milliseconds % 1000);
}

static int64_t hold_frames(int64_t milliseconds, double fps)
{
    return std::llround(milliseconds * fps / 1000.0);
}

TimelinePlan build_timeline_plan(const std::vector<ProcessedClip>& clips)
{
    TimelinePlan plan;
    plan.clip_start_ms.reserve(clips.size());

    int64_t accumulated_extension_ms = 0;
    for (const auto& clip : clips) {
        plan.clip_start_ms.push_back(clip.start_ms + accumulated_extension_ms);
        if (clip.slot_duration_ms <= 0 || clip.duration_ms <= clip.slot_duration_ms)
            continue;

        const int64_t extension_ms = clip.duration_ms - clip.slot_duration_ms;
        plan.holds.push_back({
            .source_time_ms = clip.start_ms + clip.slot_duration_ms,
            .duration_ms = extension_ms,
        });
        accumulated_extension_ms += extension_ms;
    }

    plan.extension_ms = accumulated_extension_ms;
    return plan;
}

std::string build_timeline_extension_command(
    const std::filesystem::path& input,
    const std::filesystem::path& output,
    const std::vector<TimelineHold>& holds,
    bool source_has_audio,
    double source_fps)
{
    if (holds.empty()) return {};

    std::vector<std::string> filters;
    int64_t segment_start_ms = 0;
    int64_t accumulated_ms = 0;
    int64_t accumulated_frames = 0;
    for (std::size_t i = 0; i < holds.size(); ++i) {
        const auto& hold = holds[i];
        const std::string start = seconds(segment_start_ms);
        const std::string end = seconds(hold.source_time_ms);
        const std::string duration = seconds(hold.duration_ms);
        // Round cumulative holds so fractional frames don't drift from the audio plan.
        accumulated_ms += hold.duration_ms;
        const auto frames = hold_frames(accumulated_ms, source_fps);

        filters.push_back(
            "[0:v]trim=start=" + start + ":end=" + end +
            ",setpts=PTS-STARTPTS,tpad=stop_mode=clone:stop=" +
            std::to_string(frames - accumulated_frames) + "[v" + std::to_string(i) + "]");
        accumulated_frames = frames;
        if (source_has_audio) {
            filters.push_back(
                "[0:a:0]atrim=start=" + start + ":end=" + end +
                ",asetpts=PTS-STARTPTS,apad=pad_dur=" + duration +
                "[a" + std::to_string(i) + "]");
        }
        segment_start_ms = hold.source_time_ms;
    }

    const std::size_t last = holds.size();
    const std::string last_start = seconds(segment_start_ms);
    filters.push_back(
        "[0:v]trim=start=" + last_start +
        ",setpts=PTS-STARTPTS[v" + std::to_string(last) + "]");
    if (source_has_audio) {
        filters.push_back(
            "[0:a:0]atrim=start=" + last_start +
            ",asetpts=PTS-STARTPTS[a" + std::to_string(last) + "]");
    }

    std::string video_inputs;
    std::string audio_inputs;
    for (std::size_t i = 0; i <= last; ++i) {
        video_inputs += "[v" + std::to_string(i) + "]";
        audio_inputs += "[a" + std::to_string(i) + "]";
    }
    filters.push_back(video_inputs + "concat=n=" + std::to_string(last + 1) +
                      ":v=1:a=0[vout]");
    if (source_has_audio) {
        filters.push_back(audio_inputs + "concat=n=" + std::to_string(last + 1) +
                          ":v=0:a=1[aout]");
    }

    std::string cmd = std::format("{} -reinit_filter 0 -i {} -filter_complex \"", kFfmpeg, qa(input));
    for (std::size_t i = 0; i < filters.size(); ++i) {
        if (i > 0) cmd += ";";
        cmd += filters[i];
    }
    cmd += "\" -map \"[vout]\"";
    if (source_has_audio)
        cmd += " -map \"[aout]\"";
    cmd += " -map_metadata 0 -c:v libx264 -preset medium -crf 18 -pix_fmt yuv420p";
    if (source_has_audio)
        cmd += " -c:a aac -b:a 256k -ar 48000";
    else
        cmd += " -an";
    cmd += std::format(" {}", qa(output));
    return cmd;
}

std::string build_mux_command(
    const std::filesystem::path& video_input,
    const std::filesystem::path& voiceover_input,
    const std::filesystem::path& video_output,
    int64_t video_duration_ms,
    bool source_has_audio)
{
    std::string cmd;
    if (source_has_audio) {
        cmd = std::format(
            "{} -i {} -i {} -filter_complex \"[0:a:0][1:a:0]amix=inputs=2:normalize=0,alimiter=limit=0.95[mixed]\" -map 0:v:0 -map \"[mixed]\"",
            kFfmpeg, qa(video_input), qa(voiceover_input));
    } else {
        cmd = std::format(
            "{} -i {} -i {} -map 0:v:0 -map 1:a:0",
            kFfmpeg, qa(video_input), qa(voiceover_input));
    }
    cmd += " -map_metadata 0 -c:v copy -c:a aac -b:a 256k -ar 48000";
    if (video_duration_ms > 0) {
        cmd += std::format(" -t {}.{:03d}", video_duration_ms / 1000, video_duration_ms % 1000);
    }
    cmd += std::format(" {}", qa(video_output));
    return cmd;
}

bool FfmpegAssembler::has_audio_stream(const std::filesystem::path& media)
{
    std::string cmd = std::format(
        "ffprobe -v error -select_streams a:0 -show_entries stream=index -of csv=p=0 {} {}",
        qa(media), kDevNull);

    std::array<char, 32> buf{};
    FILE* pipe = ::popen(cmd.c_str(), "r");
    if (!pipe) return false;
    const bool found = fgets(buf.data(), static_cast<int>(buf.size()), pipe) != nullptr;
    ::pclose(pipe);
    return found;
}

// ---------------------------------------------------------------------------
// Duration of a video file via ffprobe
// ---------------------------------------------------------------------------
int64_t FfmpegAssembler::get_video_duration_ms(const std::filesystem::path& mp4)
{
    std::string cmd = std::format(
        "ffprobe -v error -show_entries format=duration -of csv=p=0 {} {}",
        qa(mp4), kDevNull);

    std::array<char, 64> buf{};
    std::string result;

    FILE* pipe = ::popen(cmd.c_str(), "r");
    if (!pipe) return -1;
    while (fgets(buf.data(), static_cast<int>(buf.size()), pipe))
        result += buf.data();
    ::pclose(pipe);

    try {
        double secs = std::stod(result);
        return static_cast<int64_t>(secs * 1000.0);
    } catch (...) {
        return -1;
    }
}

// ---------------------------------------------------------------------------
// assemble()
// ---------------------------------------------------------------------------
AssembleResult FfmpegAssembler::assemble(
    const std::vector<ProcessedClip>& clips,
    int64_t                           video_duration_ms,
    const std::filesystem::path&      video_input,
    const std::filesystem::path&      voiceover_out,
    const std::filesystem::path&      video_out,
    std::function<void(int, int)>     progress_cb)
{
    AssembleResult res;

    if (clips.empty()) {
        res.error = "no clips to assemble";
        return res;
    }

    if (!video_input.empty() && !std::filesystem::exists(video_input)) {
        res.error = "video file not found: " + video_input.string();
        return res;
    }

    const TimelinePlan timeline = build_timeline_plan(clips);
    const bool has_video = !video_input.empty();
    const int total_steps = !has_video ? 1 : (timeline.holds.empty() ? 2 : 3);
    int64_t expected_frames = 0;
    double expected_last = 0;
    double source_fps = 0;
    if (has_video) {
        const auto source = probe_video(video_input, res.error);
        if (!source) {
            res.error = "Source video verification failed: " + res.error;
            return res;
        }
        if (!timeline.holds.empty() && source->fps <= 0) {
            res.error = "Cannot plan timeline holds: source video frame rate is unavailable";
            return res;
        }
        source_fps = source->fps;
        expected_frames = source->count + hold_frames(timeline.extension_ms, source_fps);
        expected_last = source->last - (timeline.holds.empty() ? source->start : source->first)
            + timeline.extension_ms / 1000.0;
    }

    // ------------------------------------------------------------------
    // Step 1 — build voiceover.wav
    // ------------------------------------------------------------------
    if (progress_cb) progress_cb(0, total_steps);

    // Resolve actual video duration (use provided hint if ffprobe fails).
    int64_t vid_dur = has_video ? get_video_duration_ms(video_input) : -1;
    if (vid_dur <= 0) vid_dur = video_duration_ms;

    std::string inputs;
    for (const auto& clip : clips) {
        std::format_to(std::back_inserter(inputs), " -i {}", qa(clip.path));
    }

    std::string filter_complex;
    for (std::size_t i = 0; i < clips.size(); ++i) {
        int64_t delay = timeline.clip_start_ms[i];
        std::format_to(std::back_inserter(filter_complex), "[{}]adelay={}|{}[d{}];", i, delay, delay, i);
    }
    for (std::size_t i = 0; i < clips.size(); ++i) {
        std::format_to(std::back_inserter(filter_complex), "[d{}]", i);
    }
    std::format_to(std::back_inserter(filter_complex), "amix=inputs={}:normalize=0", clips.size());

    std::string cmd = std::format(
        "{}{} -filter_complex \"{}\" {}",
        kFfmpeg, inputs, filter_complex, qa(voiceover_out));

    std::string detail;
    if (!run_asm("Voiceover mix", cmd, detail, res.warnings)) {
        res.error = "ffmpeg voiceover mix failed" + detail;
        return res;
    }

    if (progress_cb) progress_cb(1, total_steps);

    if (!has_video) {
        res.success = true;
        return res;
    }

    std::filesystem::path mux_input = video_input;
    std::filesystem::path extended_input;
    const bool input_has_audio = has_audio_stream(video_input);
    std::string extension_warnings;
    if (!timeline.holds.empty()) {
        extended_input = voiceover_out.parent_path() / ".timeline-extended.mp4";
        const std::string extend_cmd = build_timeline_extension_command(
            video_input, extended_input, timeline.holds, input_has_audio, source_fps);
        if (!run_asm("Timeline extension", extend_cmd, extension_warnings, res.warnings)) {
            res.error = "ffmpeg timeline extension failed" + extension_warnings;
            if (std::filesystem::exists(extended_input)) std::filesystem::remove(extended_input);
            return res;
        }
        if (!verify_video("Timeline extension", extended_input, expected_frames, expected_last,
                          extension_warnings, res.error)) {
            std::filesystem::remove(extended_input);
            return res;
        }
        mux_input = extended_input;
        if (progress_cb) progress_cb(2, total_steps);
    }

    // ------------------------------------------------------------------
    // Step 2 — mux video + voiceover
    // ------------------------------------------------------------------
    const std::string mux_cmd = build_mux_command(
        mux_input, voiceover_out, video_out, vid_dur + timeline.extension_ms,
        input_has_audio);

    std::string mux_warnings;
    const bool muxed = run_asm("Final mux", mux_cmd, mux_warnings, res.warnings);
    if (!extended_input.empty()) std::filesystem::remove(extended_input);
    if (!muxed) {
        res.error = "ffmpeg mux failed" + mux_warnings;
        return res;
    }
    if (!verify_video("Final mux", video_out, expected_frames, expected_last,
                      extension_warnings + mux_warnings, res.error)) {
        std::filesystem::remove(video_out);
        return res;
    }

    if (progress_cb) progress_cb(total_steps, total_steps);

    res.success = true;
    return res;
}

} // namespace ffmpeg
