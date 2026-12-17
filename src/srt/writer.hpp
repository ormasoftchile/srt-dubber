#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "srt/parser.hpp"

namespace srt {

// "1:02:03,456" formatting for SRT timestamps (clamped at zero).
std::string timestamp_from_ms(int64_t ms);

// Render entries as SubRip text (index, arrow line, cue text).
std::string format(const std::vector<SrtEntry>& entries);

// Write entries to an SRT file. Returns false and fills 'error' on failure.
bool write(const std::filesystem::path& path,
           const std::vector<SrtEntry>& entries,
           std::string& error);

} // namespace srt
