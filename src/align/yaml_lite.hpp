#pragma once

#include <string>
#include <utility>
#include <vector>

// A deliberately small YAML reader covering just what cue manifests and
// DeckPilot sidecars need: block mappings, block sequences, plain and quoted
// scalars, comments, and indentation nesting. Flow collections, anchors,
// multi-line scalars, and multi-document files are rejected with a line
// number so a stray construct fails loudly instead of silently misparsing.
namespace align::yaml_lite {

struct Node {
    enum class Kind { Scalar, Sequence, Map };

    Kind kind = Kind::Scalar;
    std::string scalar;                                      // Kind::Scalar
    std::vector<Node> seq;                                   // Kind::Sequence
    std::vector<std::pair<std::string, Node>> map;           // Kind::Map

    // Map lookup; nullptr when absent or not a map.
    const Node* find(const std::string& key) const;

    // Scalar value of a map key; empty when absent.
    std::string scalar_at(const std::string& key) const;

    // Sequence elements as scalars; empty when absent or not a sequence.
    std::vector<std::string> scalar_seq(const std::string& key) const;
};

// Parse YAML-subset text. Returns an empty string on success, otherwise an
// error naming the offending line.
std::string parse(const std::string& text, Node& out);

} // namespace align::yaml_lite
