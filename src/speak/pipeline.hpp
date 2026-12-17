#pragma once

// Recording -> transcript -> second pass -> alignment -> cut clips.
// Used by `--extract-takes` and by the Speak screen so both behave the same.

#include <filesystem>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "speak/extract.hpp"
#include "srt/parser.hpp"

namespace speak {

struct PipelineRequest {
    std::filesystem::path srt_path;               // the session folder is created beside it
    std::vector<srt::SrtEntry> entries;
    std::filesystem::path recording;              // WAV
    std::filesystem::path vosk_dir;               // optional overrides
    std::filesystem::path model_dir;
    bool audit = false;                           // also store an open-vocabulary transcript
    bool refine = true;                           // second recognition pass
    bool retranscribe = false;                    // ignore a saved transcript
    std::set<int> protected_srt_indices;
};

struct PipelineResult {
    bool ok = false;
    std::string error;
    std::filesystem::path session_dir;
    ExtractOutput output;
};

using LogFn = std::function<void(const std::string&)>;
using ProgressFn = std::function<void(double)>;

PipelineResult run_pipeline(const PipelineRequest& request, const LogFn& log = {}, const ProgressFn& progress = {});

} // namespace speak
