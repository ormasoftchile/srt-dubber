#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include "align/aligner.hpp"

// Thin cross-platform binding to the Vosk speech recognition runtime
// (libvosk), loaded dynamically at run time so the tool keeps working (with an
// actionable message) when the library is not installed. Word timestamps are
// enabled: the recognizer reports absolute stream times, which is exactly what
// forced alignment needs.
namespace align::vosk {

// Load the runtime library (searching PATH, the executable directory and
// per-user install dirs). Returns an actionable error message, or "" on
// success. Safe to call repeatedly.
std::string load();
bool available();

// Human-readable guidance for installing what is missing.
std::string runtime_hint();
std::string model_hint();

// Locate a Vosk model directory for a language. Search order: the configured
// path, then VOSK_MODEL_PATH, then per-user model dirs (shared with the
// virtual-overlay prompter), then ./models and <exe dir>/models. Matching
// models by name are preferred, then any installed model of that language.
// Returns "" when nothing is found.
std::string locate_model(const std::string& configured_path,
                         const std::string& language_canonical);

// Locate the model for 'language' and download it when missing (into the
// per-user models directory). 'log' receives progress lines. Returns "" on
// success and fills 'out_path' with the model directory.
std::string ensure_model(const std::string& configured_path,
                         const std::string& language,
                         const std::function<void(const std::string&)>& log,
                         std::string& out_path);

struct RecognizeResult {
    bool ok = false;
    std::string error;
    std::vector<AsrWord> words;  // stream-global start/end times, in seconds
    std::string text;            // full recognized text
};

// Transcribe PCM audio (mono, signed 16-bit) with word timestamps enabled.
RecognizeResult recognize(const std::string& model_path,
                          const std::int16_t* samples,
                          std::size_t sample_count,
                          int sample_rate = 16000);

} // namespace align::vosk
