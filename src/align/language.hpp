#pragma once

#include <string>
#include <vector>

// Maps a language name or code onto the Vosk speech model that srt-dubber
// expects to find locally and downloads when missing.
namespace align::language {

// Canonical lowercase name ("english"), or "" when unsupported. Accepts
// names ("spanish") and codes ("es"); empty input means English.
std::string canonicalize(const std::string& name);

// Vosk model directory name for a language, or "" when unsupported.
std::string model_name(const std::string& name);

// Name token used to recognize locally installed models of a language
// (e.g. "en-us" matches vosk-model-small-en-us-0.15 and vosk-model-en-us-0.22).
std::string model_token(const std::string& name);

// Supported canonical names, for error messages.
std::vector<std::string> supported();

} // namespace align::language
