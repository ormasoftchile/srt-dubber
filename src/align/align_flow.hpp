#pragma once

// End-to-end "align" flow: a media file with known cue texts (in spoken
// order) -> a timed SRT. Extracts audio with ffmpeg, transcribes it with
// Vosk (word timestamps), aligns the known cues onto the recognized words,
// and writes the timed subtitles. Cue texts are preserved verbatim.
//
// The cue script comes either from a cue manifest (several sources, in edit
// order; see align/manifest.hpp) or from a single script SRT.

#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "align/aligner.hpp"
#include "srt/parser.hpp"

namespace align {

struct AlignFlowOptions {
    std::filesystem::path manifest;     // cue manifest (preferred)
    std::filesystem::path script_srt;   // or a single cue script SRT
    std::filesystem::path media;        // video or audio to analyze
    std::filesystem::path output_srt;   // timed SRT to write
    std::filesystem::path anchors_srt;  // optional known timings (script mode)
    std::filesystem::path transcript;   // optional ASR word dump for debugging
    std::string model_path;             // optional Vosk model directory
    std::string language;               // recognition language ("" = manifest's or English)
    AlignOptions align;                 // tail padding / minimum durations
};

struct AlignFlowResult {
    bool success = false;
    std::string error;
    std::vector<srt::SrtEntry> entries; // the timed cues (also written to disk)
    std::filesystem::path missing_srt;  // side file with cues absent from the media
    AlignStats stats;
    std::vector<std::string> warnings;
};

AlignFlowResult run_align(const AlignFlowOptions& options,
                          const std::function<void(const std::string&)>& log = {});

} // namespace align
