#include "align/yaml_lite.hpp"

#include <cctype>
#include <string_view>

namespace align::yaml_lite {
namespace {

struct Line {
    int indent = 0;
    std::string content;  // trimmed, comments stripped
    int number = 0;       // 1-based source line, for errors
};

bool is_blank(std::string_view s)
{
    return s.find_first_not_of(" \t\r\n") == std::string_view::npos;
}

std::string trim(std::string_view s)
{
    size_t begin = 0;
    size_t end = s.size();
    while (begin < end && (s[begin] == ' ' || s[begin] == '\t' || s[begin] == '\r')) {
        ++begin;
    }
    while (end > begin && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '\r')) {
        --end;
    }
    return std::string(s.substr(begin, end - begin));
}

// Cut a trailing comment: '#' outside quotes that starts a token (at the
// beginning of the value or after whitespace).
std::string strip_comment(const std::string& s)
{
    char quote = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (quote != 0) {
            if (c == quote) {
                quote = 0;
            }
            continue;
        }
        if (c == '\'' || c == '"') {
            quote = c;
            continue;
        }
        if (c == '#' && (i == 0 || s[i - 1] == ' ' || s[i - 1] == '\t')) {
            return trim(std::string_view(s).substr(0, i));
        }
    }
    return s;
}

// Strip matching surrounding quotes (single or double).
std::string unquote(const std::string& s)
{
    if (s.size() >= 2) {
        const char first = s.front();
        const char last = s.back();
        if ((first == '"' && last == '"') || (first == '\'' && last == '\'')) {
            return s.substr(1, s.size() - 2);
        }
    }
    return s;
}

bool is_seq_item(const std::string& s)
{
    return s == "-" || (s.size() >= 2 && s[0] == '-' && (s[1] == ' ' || s[1] == '\t'));
}

// Find the "key: value" separator: a colon outside quotes followed by a
// space or the end of the line. Keys are plain scalars in this subset.
size_t find_separator(const std::string& s)
{
    char quote = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (quote != 0) {
            if (c == quote) {
                quote = 0;
            }
            continue;
        }
        if (c == '\'' || c == '"') {
            quote = c;
            continue;
        }
        if (c == ':' && (i + 1 == s.size() || s[i + 1] == ' ' || s[i + 1] == '\t')) {
            return i;
        }
    }
    return std::string::npos;
}

std::string unsupported(const Line& line, const char* what)
{
    return "line " + std::to_string(line.number) + ": unsupported YAML construct (" + what + ")";
}

// Reject constructs outside the supported subset, loudly.
std::string check_scalar(const Line& line, const std::string& value)
{
    if (value.empty()) {
        return {};
    }
    const char c = value.front();
    if (c == '[' || c == '{') {
        return unsupported(line, "flow collections");
    }
    if (c == '&' || c == '*') {
        return unsupported(line, "anchors and aliases");
    }
    if (value == "|" || value == ">" || value.rfind("|-", 0) == 0 || value.rfind(">-", 0) == 0 ||
        value.rfind("|+", 0) == 0 || value.rfind(">+", 0) == 0) {
        return unsupported(line, "multi-line scalars");
    }
    return {};
}

Node scalar_node(const std::string& value)
{
    Node node;
    node.kind = Node::Kind::Scalar;
    node.scalar = unquote(value);
    return node;
}

// Forward declarations for mutual recursion.
std::string parse_block(const std::vector<Line>& lines, size_t& pos, int indent, Node& out);
std::string parse_seq(const std::vector<Line>& lines, size_t& pos, int indent, Node& out);

std::string parse_map(const std::vector<Line>& lines, size_t& pos, int indent, Node& out)
{
    out.kind = Node::Kind::Map;

    while (pos < lines.size() && lines[pos].indent == indent) {
        const Line& line = lines[pos];
        if (is_seq_item(line.content)) {
            return unsupported(line, "sequence item inside a mapping");
        }

        const size_t sep = find_separator(line.content);
        if (sep == std::string::npos) {
            return "line " + std::to_string(line.number) + ": expected 'key: value'";
        }

        const std::string key = trim(std::string_view(line.content).substr(0, sep));
        const std::string value = trim(std::string_view(line.content).substr(sep + 1));
        if (key.empty()) {
            return "line " + std::to_string(line.number) + ": empty mapping key";
        }
        if (const std::string err = check_scalar(line, value); !err.empty()) {
            return err;
        }

        Node child;
        if (!value.empty()) {
            child = scalar_node(value);
            ++pos;
        } else {
            ++pos;
            if (pos < lines.size() && lines[pos].indent > indent) {
                if (const std::string err = parse_block(lines, pos, lines[pos].indent, child);
                    !err.empty()) {
                    return err;
                }
            } else if (pos < lines.size() && lines[pos].indent == indent &&
                       is_seq_item(lines[pos].content)) {
                // YAML allows a sequence at the same indent as its key.
                if (const std::string err = parse_seq(lines, pos, indent, child); !err.empty()) {
                    return err;
                }
            }
            // else: empty value stays a scalar "".
        }
        out.map.emplace_back(key, std::move(child));
    }

    return {};
}

std::string parse_seq(const std::vector<Line>& lines, size_t& pos, int indent, Node& out)
{
    out.kind = Node::Kind::Sequence;

    while (pos < lines.size() && lines[pos].indent == indent && is_seq_item(lines[pos].content)) {
        const Line& line = lines[pos];
        const std::string rest = trim(std::string_view(line.content).substr(1));
        const int content_col = indent + static_cast<int>(line.content.size() - rest.size());

        if (rest.empty()) {
            // Item value lives in an indented block below the dash.
            ++pos;
            Node child;
            if (pos < lines.size() && lines[pos].indent > indent) {
                if (const std::string err = parse_block(lines, pos, lines[pos].indent, child);
                    !err.empty()) {
                    return err;
                }
            }
            out.seq.push_back(std::move(child));
            continue;
        }

        if (const std::string err = check_scalar(line, rest); !err.empty()) {
            return err;
        }

        if (find_separator(rest) != std::string::npos) {
            // "- key: value" starts a mapping whose keys continue at the
            // content column of this item. Re-parse the remainder as a map.
            std::vector<Line> scratch = lines;
            scratch[pos] = Line{ content_col, rest, line.number };
            size_t scratch_pos = pos;
            Node child;
            if (const std::string err = parse_map(scratch, scratch_pos, content_col, child);
                !err.empty()) {
                return err;
            }
            pos = scratch_pos;
            out.seq.push_back(std::move(child));
        } else {
            out.seq.push_back(scalar_node(rest));
            ++pos;
        }
    }

    return {};
}

std::string parse_block(const std::vector<Line>& lines, size_t& pos, int indent, Node& out)
{
    if (pos >= lines.size()) {
        out = scalar_node("");
        return {};
    }
    if (is_seq_item(lines[pos].content)) {
        return parse_seq(lines, pos, indent, out);
    }
    return parse_map(lines, pos, indent, out);
}

} // namespace

const Node* Node::find(const std::string& key) const
{
    if (kind != Kind::Map) {
        return nullptr;
    }
    for (const auto& [name, node] : map) {
        if (name == key) {
            return &node;
        }
    }
    return nullptr;
}

std::string Node::scalar_at(const std::string& key) const
{
    const Node* node = find(key);
    return node != nullptr && node->kind == Kind::Scalar ? node->scalar : std::string{};
}

std::vector<std::string> Node::scalar_seq(const std::string& key) const
{
    std::vector<std::string> out;
    const Node* node = find(key);
    if (node == nullptr || node->kind != Kind::Sequence) {
        return out;
    }
    for (const auto& item : node->seq) {
        if (item.kind == Kind::Scalar) {
            out.push_back(item.scalar);
        }
    }
    return out;
}

std::string parse(const std::string& text, Node& out)
{
    // 1. Split into logical lines: indent, comment-free content, line number.
    std::vector<Line> lines;
    size_t start = 0;
    int number = 0;
    while (start <= text.size()) {
        const size_t end = text.find('\n', start);
        const std::string raw = text.substr(
            start, end == std::string::npos ? std::string::npos : end - start);
        ++number;

        int indent = 0;
        while (indent < static_cast<int>(raw.size()) && raw[indent] == ' ') {
            ++indent;
        }
        if (indent < static_cast<int>(raw.size()) && raw[indent] == '\t') {
            return "line " + std::to_string(number) + ": tab indentation is not supported";
        }

        const std::string content = strip_comment(trim(std::string_view(raw).substr(indent)));
        if (!content.empty()) {
            lines.push_back(Line{ indent, content, number });
        }

        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }

    if (lines.empty()) {
        out = scalar_node("");
        return {};
    }
    if (lines.front().indent != 0) {
        return "line " + std::to_string(lines.front().number) + ": unexpected indentation";
    }

    size_t pos = 0;
    if (const std::string err = parse_block(lines, pos, 0, out); !err.empty()) {
        return err;
    }
    if (pos < lines.size()) {
        return "line " + std::to_string(lines[pos].number) + ": unexpected content";
    }
    return {};
}

} // namespace align::yaml_lite
