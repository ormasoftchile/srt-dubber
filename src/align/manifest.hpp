#pragma once

// Cue manifests: a small per-episode file that lists the cue sources for a
// video in final edit order, so the ordered cue script never has to be
// hand-assembled. Sources are extracted deterministically:
//
//   sources:
//     - path: whiteboard-1.md
//       section: Spoken track        # markdown section filter (optional)
//     - path: prompter-1.md          # every paragraph is one cue
//     - path: demo-1.deck.yaml       # DeckPilot sidecar cues, in order
//     - path: clip-subs.srt
//       anchors: true                # also import its times as anchors
//     - text: "A handwritten bridging cue."
//
// Paths are resolved relative to the manifest file.

#include <filesystem>
#include <string>
#include <vector>

#include "srt/parser.hpp"

namespace align {

struct CueSource {
    std::filesystem::path path;  // source file; empty when inline_text is set
    std::string section;         // optional markdown section filter
    std::string inline_text;     // handwritten cue
    bool anchors = false;        // import this source's times as anchors
};

struct CueManifest {
    std::filesystem::path base_dir;
    std::string language = "english";  // speech recognition language
    std::vector<CueSource> sources;
};

// Parse a cue manifest (YAML subset). Returns "" on success, error text
// otherwise.
std::string parse_manifest(const std::filesystem::path& file, CueManifest& out);

struct SourceCues {
    std::vector<std::string> texts;
    std::vector<srt::SrtEntry> anchors;  // only filled for anchors sources
};

// Extract the cues of one manifest source. Returns "" on success.
std::string extract_cues(const CueSource& source,
                         const std::filesystem::path& base_dir,
                         SourceCues& out);

// Markdown paragraphs as cues: headings are skipped, and with a section
// filter only paragraphs inside that "## <section>" block are used.
std::string cues_from_markdown(const std::string& text,
                               const std::string& section,
                               std::vector<std::string>& out);

// DeckPilot sidecar cues: items[].cues[] flattened in order.
std::string cues_from_deck_sidecar(const std::string& text,
                                   std::vector<std::string>& out);

} // namespace align
