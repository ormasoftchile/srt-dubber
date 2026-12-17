#include "align/manifest.hpp"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <string_view>

#include "align/yaml_lite.hpp"

namespace align {
namespace {

std::string read_file(const std::filesystem::path& path, std::string& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return "cannot open: " + path.string();
    }
    out.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return {};
}

std::string lower(std::string s)
{
    std::ranges::transform(s, s.begin(), [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
    });
    return s;
}

bool is_heading(const std::string& line)
{
    return !line.empty() && line[0] == '#';
}

std::string extension_lower(const std::filesystem::path& path)
{
    std::string ext = path.extension().string();
    std::ranges::transform(ext, ext.begin(), [](unsigned char c) {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c);
    });
    return ext;
}

} // namespace

std::string parse_manifest(const std::filesystem::path& file, CueManifest& out)
{
    std::string text;
    if (const std::string err = read_file(file, text); !err.empty()) {
        return err;
    }

    yaml_lite::Node root;
    if (const std::string err = yaml_lite::parse(text, root); !err.empty()) {
        return file.string() + ": " + err;
    }

    // Top-level keys: 'language' (optional, default English) and 'sources'.
    for (const auto& [key, value] : root.map) {
        if (key != "language" && key != "sources") {
            return file.string() + ": unknown top-level key '" + key +
                   "' (expected language or sources)";
        }
        if (key == "language") {
            if (value.kind != yaml_lite::Node::Kind::Scalar || value.scalar.empty()) {
                return file.string() + ": 'language' must be a plain value";
            }
            out.language = value.scalar;
        }
    }

    const yaml_lite::Node* sources = root.find("sources");
    if (sources == nullptr || sources->kind != yaml_lite::Node::Kind::Sequence) {
        return file.string() + ": expected a top-level 'sources:' sequence";
    }
    if (sources->seq.empty()) {
        return file.string() + ": 'sources' is empty";
    }

    out.base_dir = file.parent_path();
    out.sources.clear();

    for (size_t i = 0; i < sources->seq.size(); ++i) {
        const yaml_lite::Node& item = sources->seq[i];
        const std::string where = file.string() + ": sources[" + std::to_string(i) + "]";

        if (item.kind != yaml_lite::Node::Kind::Map) {
            return where + ": expected a mapping with 'path:' or 'text:'";
        }

        CueSource source;
        for (const auto& [key, value] : item.map) {
            if (value.kind != yaml_lite::Node::Kind::Scalar) {
                return where + ": '" + key + "' must be a plain value";
            }
            if (key == "path") {
                source.path = value.scalar;
            } else if (key == "text") {
                source.inline_text = value.scalar;
            } else if (key == "section") {
                source.section = value.scalar;
            } else if (key == "anchors") {
                source.anchors = lower(value.scalar) == "true";
            } else {
                return where + ": unknown key '" + key +
                       "' (expected path, text, section, or anchors)";
            }
        }

        const bool has_path = !source.path.empty();
        const bool has_text = !source.inline_text.empty();
        if (has_path == has_text) {
            return where + ": set exactly one of 'path:' or 'text:'";
        }
        if (!source.section.empty() && extension_lower(source.path) != ".md") {
            return where + ": 'section' only applies to markdown sources";
        }
        if (source.anchors && extension_lower(source.path) != ".srt") {
            return where + ": 'anchors' only applies to .srt sources";
        }

        out.sources.push_back(std::move(source));
    }

    return {};
}

std::string cues_from_markdown(const std::string& text,
                               const std::string& section,
                               std::vector<std::string>& out)
{
    // Split on paragraph boundaries (blank lines). Headings start new
    // sections; with a section filter only that "## <section>" block counts.
    const bool filtered = !section.empty();
    const std::string wanted = lower(section);
    bool in_wanted = !filtered;  // unfiltered files contribute from the top
    bool found_section = false;

    std::string paragraph;
    std::string current_heading;

    auto flush = [&]() {
        if (!paragraph.empty()) {
            if (in_wanted) {
                out.push_back(paragraph);
            }
            paragraph.clear();
        }
    };

    size_t start = 0;
    while (start <= text.size()) {
        const size_t end = text.find('\n', start);
        std::string line = text.substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        start = end == std::string::npos ? text.size() + 1 : end + 1;

        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }

        if (line.empty()) {
            flush();
            continue;
        }

        if (is_heading(line)) {
            flush();
            // Track the innermost section name ("## Spoken track" -> "spoken track").
            size_t hashes = 0;
            while (hashes < line.size() && line[hashes] == '#') {
                ++hashes;
            }
            current_heading = lower(line.substr(hashes));
            while (!current_heading.empty() && current_heading.front() == ' ') {
                current_heading.erase(current_heading.begin());
            }
            if (filtered && hashes == 2 && current_heading == wanted) {
                in_wanted = true;
                found_section = true;
            } else if (filtered && hashes <= 2) {
                // Any other top-level section ends the wanted one.
                in_wanted = false;
            }
            continue;
        }

        if (!paragraph.empty()) {
            paragraph += "\n";
        }
        paragraph += line;
    }
    flush();

    if (filtered && !found_section) {
        return "markdown section '## " + section + "' not found";
    }
    return {};
}

std::string cues_from_deck_sidecar(const std::string& text,
                                   std::vector<std::string>& out)
{
    yaml_lite::Node root;
    if (const std::string err = yaml_lite::parse(text, root); !err.empty()) {
        return err;
    }

    const yaml_lite::Node* items = root.find("items");
    if (items == nullptr || items->kind != yaml_lite::Node::Kind::Sequence) {
        return "sidecar has no 'items:' sequence";
    }

    size_t cue_count = 0;
    for (const auto& item : items->seq) {
        if (item.kind != yaml_lite::Node::Kind::Map) {
            continue;
        }
        for (const auto& cue : item.scalar_seq("cues")) {
            out.push_back(cue);
            ++cue_count;
        }
    }

    if (cue_count == 0) {
        return "sidecar items contain no cues";
    }
    return {};
}

std::string extract_cues(const CueSource& source,
                         const std::filesystem::path& base_dir,
                         SourceCues& out)
{
    if (!source.inline_text.empty()) {
        out.texts.push_back(source.inline_text);
        return {};
    }

    const std::filesystem::path path = source.path.is_absolute()
                                           ? source.path
                                           : base_dir / source.path;

    std::string text;
    if (const std::string err = read_file(path, text); !err.empty()) {
        return err;
    }

    const std::string ext = extension_lower(path);
    if (ext == ".md" || ext == ".markdown") {
        return cues_from_markdown(text, source.section, out.texts);
    }

    if (ext == ".yaml" || ext == ".yml") {
        return cues_from_deck_sidecar(text, out.texts);
    }

    if (ext == ".srt") {
        const auto entries = srt::SrtParser::parse(path);
        if (entries.empty()) {
            return "SRT contains no cues: " + path.string();
        }
        for (const auto& entry : entries) {
            out.texts.push_back(entry.text);
            if (source.anchors) {
                out.anchors.push_back(entry);
            }
        }
        return {};
    }

    return "unsupported source type '" + ext + "' (expected .md, .yaml, or .srt): " +
           path.string();
}

} // namespace align
