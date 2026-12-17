#include "srt/writer.hpp"

#include <format>
#include <fstream>

namespace srt {

std::string timestamp_from_ms(int64_t ms)
{
    if (ms < 0) {
        ms = 0;
    }
    const int64_t hours = ms / 3600000;
    ms %= 3600000;
    const int64_t minutes = ms / 60000;
    ms %= 60000;
    const int64_t seconds = ms / 1000;
    const int64_t millis = ms % 1000;
    return std::format("{:02}:{:02}:{:02},{:03}", hours, minutes, seconds, millis);
}

std::string format(const std::vector<SrtEntry>& entries)
{
    std::string out;
    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& e = entries[i];
        const int index = e.index > 0 ? e.index : static_cast<int>(i) + 1;
        out += std::format("{}\n{} --> {}\n{}\n",
                           index,
                           timestamp_from_ms(e.start_ms),
                           timestamp_from_ms(e.end_ms),
                           e.text);
        if (i + 1 < entries.size()) {
            out += "\n";
        }
    }
    return out;
}

bool write(const std::filesystem::path& path,
           const std::vector<SrtEntry>& entries,
           std::string& error)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot open for writing: " + path.string();
        return false;
    }
    out << format(entries);
    if (!out) {
        error = "write failed: " + path.string();
        return false;
    }
    return true;
}

} // namespace srt
