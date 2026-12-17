#include "ffmpeg/processor.hpp"
#include "ffmpeg/tooling.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#ifdef _MSC_VER
#define popen  _popen
#define pclose _pclose
#endif

namespace ffmpeg {

#ifdef _WIN32
constexpr std::string_view kDevNull = "2>NUL";
constexpr std::string_view kDevNullPath = "NUL";
#else
constexpr std::string_view kDevNull = "2>/dev/null";
constexpr std::string_view kDevNullPath = "/dev/null";
#endif

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// Quote a path so spaces don't break shell commands (Unix-style).
static std::string q(const std::filesystem::path& p)
{
    return "\"" + p.string() + "\"";
}

// Run a shell command, capturing stderr (instead of discarding it). Returns
// true on exit code 0; 'detail' receives the tail of the tool output and
// 'exit_code' the raw exit code.
static bool run_capture(const std::string& cmd, int& exit_code, std::string& detail)
{
    const std::string err_path = tooling::capture_file_path();
    exit_code = std::system((cmd + " >" + std::string(kDevNullPath) +
                             " 2>" + q(err_path)).c_str());

    std::ifstream in(err_path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    in.close();
    std::error_code ec;
    std::filesystem::remove(err_path, ec);

    detail = tooling::tail_detail(text, 6);
    return exit_code == 0;
}

// ---------------------------------------------------------------------------
// Dependency preflight
// ---------------------------------------------------------------------------

std::string FfmpegProcessor::check_tools()
{
    for (const char* tool : {"ffmpeg", "ffprobe"}) {
        int exit_code = 0;
        std::string detail;
        run_capture(std::string(tool) + " -version", exit_code, detail);
        if (exit_code != 0 || tooling::missing_tool(detail, exit_code)) {
            return std::string(tool) +
                   " is required to process takes but was not found on PATH.\n" +
                   std::string(tooling::kInstallHint);
        }
    }
    return {};
}

// ---------------------------------------------------------------------------
// Step 1 - trim silence only at the leading and trailing edges.
// ---------------------------------------------------------------------------
bool FfmpegProcessor::trim_silence(const std::filesystem::path& in,
                                   const std::filesystem::path& out,
                                   std::string& error)
{
    std::string cmd = std::format(
        "ffmpeg -y -i {} -af \"silenceremove="
        "start_periods=1:start_duration=0.03:start_threshold=-55dB:start_silence=0.20,"
        "areverse,"
        "silenceremove=start_periods=1:start_duration=0.02:"
        "start_threshold=-55dB:start_silence=0.25,"
        "areverse\" {}",
        q(in), q(out));
    int exit_code = 0;
    std::string detail;
    if (run_capture(cmd, exit_code, detail))
        return true;
    error = tooling::step_failure("silence trim", "ffmpeg", exit_code, detail);
    return false;
}

// ---------------------------------------------------------------------------
// Step 2 - loudnorm
// ---------------------------------------------------------------------------
bool FfmpegProcessor::normalize(const std::filesystem::path& in,
                                const std::filesystem::path& out,
                                std::string& error)
{
    std::string cmd = std::format(
        "ffmpeg -y -i {} -af loudnorm=I=-16:TP=-1.5:LRA=11 "
        "-ar 48000 -c:a pcm_f32le {}",
        q(in), q(out));
    int exit_code = 0;
    std::string detail;
    if (run_capture(cmd, exit_code, detail))
        return true;
    error = tooling::step_failure("loudnorm", "ffmpeg", exit_code, detail);
    return false;
}

// ---------------------------------------------------------------------------
// Step 3 - duration query via ffprobe
// ---------------------------------------------------------------------------
int64_t FfmpegProcessor::get_duration_ms(const std::filesystem::path& wav)
{
    std::string cmd = std::format(
        "ffprobe -v error -show_entries format=duration -of csv=p=0 {} {}",
        q(wav), kDevNull);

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
// Step 4 - atempo
// ---------------------------------------------------------------------------
bool FfmpegProcessor::apply_atempo(const std::filesystem::path& in,
                                   const std::filesystem::path& out,
                                   double rate,
                                   std::string& error)
{
    std::string cmd = std::format(
        "ffmpeg -y -i {} -af atempo={:.6f} {}",
        q(in), rate, q(out));
    int exit_code = 0;
    std::string detail;
    if (run_capture(cmd, exit_code, detail))
        return true;
    error = tooling::step_failure("atempo", "ffmpeg", exit_code, detail);
    return false;
}

// ---------------------------------------------------------------------------
// Public entry-point
// ---------------------------------------------------------------------------
bool FfmpegProcessor::soften_edges(const std::filesystem::path& in,
                  const std::filesystem::path& out,
                  std::string& error)
{
    const std::string cmd =
    "ffmpeg -y -i " + q(in) +
        " -af \"aresample=48000,afade=t=in:d=0.005,areverse,afade=t=in:d=0.005,areverse\""
    " -ar 48000 -c:a pcm_s16le " + q(out);
    int exit_code = 0;
    std::string detail;
    if (run_capture(cmd, exit_code, detail))
        return true;
    error = tooling::step_failure("edge fade", "ffmpeg", exit_code, detail);
    return false;
}

ProcessResult FfmpegProcessor::process_take(
    const std::filesystem::path& input_wav,
    const std::filesystem::path& output_wav,
    int64_t slot_duration_ms)
{
    ProcessResult res;

    // Build temp paths next to output_wav to avoid cross-device issues.
    auto base  = output_wav.parent_path();
    auto stem  = output_wav.stem().string();
    auto tmp1  = base / (stem + "_trim.wav");
    auto tmp2  = base / (stem + "_norm.wav");
    auto tmp3  = base / (stem + "_tempo.wav");

    // Step 1 - silence trim
    if (!trim_silence(input_wav, tmp1, res.error)) {
        return res;
    }

    // Step 2 - loudnorm
    if (!normalize(tmp1, tmp2, res.error)) {
        std::filesystem::remove(tmp1);
        return res;
    }
    std::filesystem::remove(tmp1);

    // Step 3 - measure duration
    int64_t dur_ms = get_duration_ms(tmp2);
    if (dur_ms <= 0) {
        std::filesystem::remove(tmp2);
        res.error = "could not read duration";
        return res;
    }

    // Step 4 - atempo if needed
    constexpr double MAX_TEMPO = 1.08;
    auto final_input = tmp2;

    if (slot_duration_ms > 0 && dur_ms > slot_duration_ms) {
        double rate = static_cast<double>(dur_ms) /
                      static_cast<double>(slot_duration_ms);

        if (rate > MAX_TEMPO) {
            // Overflow: mark it but still produce a stretched-to-max file.
            rate             = MAX_TEMPO;
            res.is_overflow  = true;
        }

        if (!apply_atempo(tmp2, tmp3, rate, res.error)) {
            std::filesystem::remove(tmp2);
            return res;
        }
        std::filesystem::remove(tmp2);

        final_input = tmp3;
        res.was_stretched = true;
    }

    const bool softened = soften_edges(final_input, output_wav, res.error);
    std::filesystem::remove(final_input);
    if (!softened) {
        return res;
    }
    dur_ms = get_duration_ms(output_wav);
    if (dur_ms <= 0) {
        res.error = "could not read final duration";
        return res;
    }

    res.success     = true;
    res.duration_ms = dur_ms;
    return res;
}

} // namespace ffmpeg
