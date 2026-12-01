#pragma once

// Shared helpers for talking to external tools (ffmpeg/ffprobe): keeping the
// tail of their output and turning failures into user-facing messages that
// show the cause and propose a fix.

#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace ffmpeg::tooling {

// Unique temp file used to capture tool output without losing it.
inline std::string capture_file_path()
{
    static std::atomic<unsigned> counter {0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    return (std::filesystem::temp_directory_path() /
            std::format("srt-dubber-ffmpeg-{}-{}.log", stamp,
                        counter.fetch_add(1, std::memory_order_relaxed))).string();
}

// Actionable guidance appended whenever ffmpeg or ffprobe is missing. Covers
// every platform the README supports so the user can fix the problem directly
// from the error message.
inline constexpr std::string_view kInstallHint =
    "Fix (Windows): winget install Gyan.FFmpeg   (then restart your terminal)\n"
    "Fix (macOS):   brew install ffmpeg\n"
    "Fix (Linux):   sudo apt install ffmpeg\n"
    "More options:  docs/windows-dev.md";

// True for lines that look like the actual cause of a tool failure (rather
// than progress or encoder statistics noise).
inline bool looks_like_error_line(const std::string& line)
{
    std::string lower;
    lower.reserve(line.size());
    for (const char c : line)
        lower += static_cast<char>((c >= 'A' && c <= 'Z') ? c - 'A' + 'a' : c);
    for (const char* needle : {
             "error", "invalid", "failed", "no such", "not found",
             "cannot", "could not", "does not", "unable", "unsupported",
             "unrecognized", "denied", "corrupt"}) {
        if (lower.find(needle) != std::string::npos)
            return true;
    }
    return false;
}

// Keep only the most relevant lines of tool output so error messages stay
// readable in the TUI and on the CLI: the lines that state the cause first,
// falling back to the tail of the output.
inline std::string tail_detail(const std::string& text, std::size_t max_lines)
{
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (start < text.size()) {
        const auto end  = text.find('\n', start);
        auto line = text.substr(start,
            end == std::string::npos ? std::string::npos : end - start);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.pop_back();
        if (!line.empty())
            lines.push_back(line);
        if (end == std::string::npos) break;
        start = end + 1;
    }

    std::vector<std::string> chosen;
    for (const auto& line : lines)
        if (looks_like_error_line(line))
            chosen.push_back(line);
    if (chosen.empty())
        chosen = lines;

    std::string out;
    for (std::size_t i = chosen.size() > max_lines ? chosen.size() - max_lines : 0;
         i < chosen.size(); ++i) {
        if (!out.empty()) out += '\n';
        out += chosen[i];
    }
    return out;
}

inline std::string indent_detail(const std::string& detail)
{
    std::string out = "  ";
    for (const char c : detail) {
        out += c;
        if (c == '\n') out += "  ";
    }
    return out;
}

// True when the command failed because the tool itself is not installed /
// not on PATH (as opposed to a genuine processing error).
inline bool missing_tool(const std::string& detail, int exit_code)
{
#ifdef _WIN32
    if (exit_code == 9009)  // cmd.exe exit code for "command not recognized"
        return true;
#else
    if (exit_code == 127)   // sh exit code for "command not found"
        return true;
#endif
    return detail.find("is not recognized as an internal or external command") != std::string::npos ||
           detail.find("command not found") != std::string::npos;
}

// Build a user-facing failure message: what failed, the tool's own words,
// and - when the tool is missing - how to install it.
inline std::string step_failure(const char* step, const char* tool,
                                int exit_code, const std::string& detail)
{
    if (missing_tool(detail, exit_code)) {
        return std::string(step) + " failed: " + tool +
               " was not found on PATH.\n" + std::string(kInstallHint);
    }
    std::string msg = std::string(step) + " failed";
    if (exit_code != 0)
        msg += " (exit code " + std::to_string(exit_code) + ")";
    if (!detail.empty())
        msg += ":\n" + indent_detail(detail);
    return msg;
}

} // namespace ffmpeg::tooling
