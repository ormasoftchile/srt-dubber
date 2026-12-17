#include "tui/teleprompter.hpp"

#include <algorithm>
#include <format>
#include <sstream>

#include "ftxui/screen/string.hpp"
#include "speech/text.hpp"

using namespace ftxui;

namespace tui {

namespace {

const Color kDimPast     = Color::RGB(74, 80, 90);
const Color kDimUpcoming = Color::RGB(112, 119, 130);
const Color kActiveText  = Color::RGB(232, 237, 243);
const Color kSpoken      = Color::RGB(140, 190, 228);
const Color kBand        = Color::RGB(22, 36, 56);
const Color kDoneGreen   = Color::RGB(70, 140, 100);

std::vector<std::string> split_tokens(const std::string& text) {
    std::vector<std::string> out;
    std::istringstream in(text);
    std::string token;
    while (in >> token) out.push_back(token);
    return out;
}

Element word_element(const DisplayWord& w, int anchor, bool active_line) {
    if (!active_line) return text(w.text);
    if (w.count == 0) return text(w.text) | color(kSpoken);
    if (w.first + w.count <= anchor) return text(w.text) | color(kSpoken);
    if (w.first <= anchor) return text(w.text) | bold | underlined | color(kTeleNext);
    return text(w.text) | color(kActiveText);
}

} // namespace

const Color kTeleListening = Color::RGB(56, 229, 139);
const Color kTeleWorking   = Color::RGB(77, 163, 255);
const Color kTelePaused    = Color::RGB(245, 166, 35);
const Color kTeleNext      = Color::RGB(77, 235, 255);

std::vector<DisplayLine> layout_lines(const std::vector<std::string>& texts,
                                      const std::vector<int>& clip_start,
                                      int width)
{
    std::vector<DisplayLine> lines;
    for (std::size_t c = 0; c < texts.size(); ++c) {
        int word_cursor = clip_start[c];
        DisplayLine line;
        int used = 0;
        const std::size_t before = lines.size();
        auto flush = [&] {
            if (line.words.empty()) return;
            line.blank = false;
            line.clip = static_cast<int>(c);
            line.first_word = line.words.front().first;
            line.end_word = line.words.back().first + line.words.back().count;
            lines.push_back(std::move(line));
            line = DisplayLine{};
            used = 0;
        };
        for (const auto& token : split_tokens(texts[c])) {
            DisplayWord w;
            w.text = token;
            w.first = word_cursor;
            w.count = static_cast<int>(speech::match_words(token).size());
            word_cursor += w.count;
            const int token_width = string_width(token);
            if (used > 0 && used + 1 + token_width > width) flush();
            used += (used > 0 ? 1 : 0) + token_width;
            line.words.push_back(std::move(w));
        }
        flush();
        if (lines.size() == before) {
            // A clip with no words still takes a line so the list stays complete.
            DisplayLine empty;
            empty.blank = false;
            empty.clip = static_cast<int>(c);
            empty.first_word = empty.end_word = clip_start[c];
            lines.push_back(std::move(empty));
        }
        lines[before].clip_first = true;
        lines.push_back(DisplayLine{});
    }
    return lines;
}

Element render_teleprompter(TeleprompterModel& m, const speak::LiveSnapshot& snap, int rows, int width) {
    if (width != m.layout_width) {
        m.lines = layout_lines(m.texts, m.clip_start, width);
        m.layout_width = width;
    }
    const auto& lines = m.lines;
    const int anchor = std::min(snap.state.anchor, std::max(0, m.total_words - 1));

    int active = 0;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        const auto& l = lines[i];
        if (!l.blank && l.first_word <= anchor && anchor < std::max(l.end_word, l.first_word + 1)) {
            active = static_cast<int>(i);
            break;
        }
    }

    // The reading line stays at a fixed height, like Virtual Overlay's reading baseline.
    const int reading_row = std::max(1, rows * 38 / 100);
    Elements out;
    for (int r = 0; r < rows; ++r) {
        const int li = active - reading_row + r;
        if (li < 0 || li >= static_cast<int>(lines.size()) || lines[static_cast<std::size_t>(li)].blank) {
            out.push_back(text(" "));
            continue;
        }
        const auto& line = lines[static_cast<std::size_t>(li)];
        const bool is_active = li == active;
        const bool past = li < active;

        Elements words;
        for (std::size_t k = 0; k < line.words.size(); ++k) {
            auto e = word_element(line.words[k], anchor, is_active);
            if (!is_active) e = e | color(past ? kDimPast : kDimUpcoming);
            words.push_back(std::move(e));
            if (k + 1 < line.words.size()) words.push_back(text(" "));
        }

        // Gutter: subtitle number, provisional status (current / complete) and take number.
        constexpr int kGutter = 11;
        std::string gutter(kGutter, ' ');
        Element gutter_el = text(gutter);
        if (line.clip_first) {
            const auto c = static_cast<std::size_t>(line.clip);
            const bool done = c < snap.completed.size() && snap.completed[c];
            const int take = c < snap.takes.size() ? snap.takes[c] : 1;
            const bool current = line.clip == snap.state.clip;
            const std::string mark = current ? "\xe2\x97\x8f" : done ? "\xe2\x9c\x93" : " ";
            gutter = std::format("{:>3} {}{}", m.srt_index[c], mark, take > 1 ? std::format(" \xe2\x86\xba{}", take) : "");
            gutter += std::string(static_cast<std::size_t>(std::max(1, kGutter - string_width(gutter))), ' ');
            gutter_el = text(gutter);
            if (take > 1) gutter_el = gutter_el | color(kTelePaused);
            else if (done && !current) gutter_el = gutter_el | color(kDoneGreen);
            else gutter_el = gutter_el | color(current ? kTeleNext : kDimUpcoming);
        }

        Element tick = text(" ");
        if (is_active) {
            const Color c = snap.recognising ? (snap.state.tracking ? kTeleListening : kTeleWorking) : kTelePaused;
            tick = text("\xe2\x96\x8c") | color(c);
        }
        Element row = hbox({tick, text(" "), gutter_el, hbox(std::move(words)) | flex});
        if (is_active) row = row | bgcolor(kBand);
        out.push_back(std::move(row));
    }
    return vbox(std::move(out));
}

} // namespace tui
