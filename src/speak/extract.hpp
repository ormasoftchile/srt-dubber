#pragma once

// Runs alignment, take selection and audio cutting for one continuous recording
// and persists everything under a session folder. Speak mode and
// `--extract-takes` both end up here, so they behave identically.
//
//   <session>/recording.wav     the original, written once, never edited
//   <session>/words.json        recognised words with timestamps
//   <session>/alignment.json    attempts and "sorry" commands
//   <session>/session.json      per-clip result, per-attempt verdict, summary
//   <session>/candidates/       one WAV per attempt: c<SRT index>-<n>.wav

#include <filesystem>
#include <set>
#include <string>
#include <vector>

#include "speak/aligner.hpp"
#include "speak/segmenter.hpp"
#include "speak/selector.hpp"

namespace speak {

struct ExtractInput {
    std::filesystem::path session_dir;
    std::filesystem::path recording;           // WAV; copied into the session folder
    std::vector<ScriptClip> clips;             // ScriptClip::index is the SRT index
    std::vector<HeardWord> heard;              // transcript used for alignment
    std::vector<HeardWord> audit;              // optional second transcript, stored as-is
    std::vector<HeardWord> first_pass;         // transcript before the second pass, stored as-is
    std::set<int> protected_srt_indices;       // clips that already have a manually recorded take
    AlignOptions align;
    SelectOptions select;
    CutOptions cut;
};

struct ExtractedClip {
    int srt_index = 0;
    ClipState state = ClipState::missing;
    std::string note;
    int attempt = -1;                          // index into ExtractOutput::alignment.attempts
    std::filesystem::path file;                // candidate WAV of the selected attempt
    int64_t start_ms = 0;
    int64_t end_ms = 0;
    bool flagged = false;
    bool protected_take = false;               // never to be written over an existing manual take
};

struct ExtractOutput {
    bool ok = false;
    std::string error;
    AlignmentResult alignment;
    SelectionResult selection;
    std::vector<Cut> cuts;
    std::vector<ExtractedClip> clips;          // one per script clip
    std::string recording_sha256;
};

ExtractOutput extract_takes(const ExtractInput& input);

} // namespace speak
