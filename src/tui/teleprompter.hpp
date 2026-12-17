#pragma once

// Caption-style script display for the Speak screen, modelled on Virtual Overlay's
// presenter window: the whole script is dimmed, the line being read sits on a fixed
// reading line with a faint band, words already spoken are soft blue and the next word
// to read is bright cyan. The view scrolls so the reading line never moves.

#include <string>
#include <vector>

#include "ftxui/dom/elements.hpp"
#include "speak/live_engine.hpp"

namespace tui {

struct DisplayWord {
    std::string text;
    int first = 0;     // first flat match-word index covered by this token
    int count = 0;     // match words in the token (0 for a lone dash or symbol)
};

struct DisplayLine {
    bool blank = true;
    int clip = -1;
    bool clip_first = false;
    int first_word = 0;    // flat match-word range on the line [first_word, end_word)
    int end_word = 0;
    std::vector<DisplayWord> words;
};

struct TeleprompterModel {
    std::vector<std::string> texts;      // subtitle text per clip
    std::vector<int> clip_start;         // flat index of each clip's first match word
    std::vector<int> srt_index;          // subtitle number shown in the gutter
    int total_words = 0;

    // layout cache
    int layout_width = -1;
    std::vector<DisplayLine> lines;
};

// Lines wrapped to `width` columns, one block per clip with a blank line between clips.
std::vector<DisplayLine> layout_lines(const std::vector<std::string>& texts,
                                      const std::vector<int>& clip_start,
                                      int width);

// `rows` lines tall. `width` is the text width (the gutter is added to it).
ftxui::Element render_teleprompter(TeleprompterModel& model,
                                   const speak::LiveSnapshot& snapshot,
                                   int rows,
                                   int width);

// Colours shared with the rest of the Speak screen.
extern const ftxui::Color kTeleListening;
extern const ftxui::Color kTeleWorking;
extern const ftxui::Color kTelePaused;
extern const ftxui::Color kTeleNext;

} // namespace tui
