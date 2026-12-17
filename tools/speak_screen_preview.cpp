// Prints the Speak caption view for chosen reading positions without a microphone:
//   speak-screen-preview <input.srt> <word-index> [word-index ...]   (plain text)
//   speak-screen-preview --colour <input.srt> <word-index>           (with colours, for a terminal)
#include <cstdio>
#include <string>
#include <string_view>

#include "ftxui/dom/elements.hpp"
#include "ftxui/screen/screen.hpp"
#include "speech/text.hpp"
#include "srt/parser.hpp"
#include "tui/teleprompter.hpp"

int main(int argc, char* argv[]) {
    bool colour = argc > 1 && std::string_view(argv[1]) == "--colour";
    const int first = colour ? 2 : 1;
    if (argc < first + 2) { std::fprintf(stderr, "Usage: speak-screen-preview [--colour] <input.srt> <word-index>...\n"); return 1; }

    const auto entries = srt::SrtParser::parse(argv[first]);
    tui::TeleprompterModel model;
    speak::LiveSnapshot snap;
    snap.recognising = true;
    for (const auto& e : entries) {
        model.texts.push_back(e.text);
        model.clip_start.push_back(model.total_words);
        model.srt_index.push_back(e.index);
        model.total_words += static_cast<int>(speech::match_words(e.text).size());
    }
    snap.clip_count = static_cast<int>(entries.size());
    snap.takes.assign(entries.size(), 1);
    snap.completed.assign(entries.size(), false);
    if (entries.size() > 4) snap.takes[3] = 2;      // pretend clip 4 was redone once

    for (int i = first + 1; i < argc; ++i) {
        snap.state.anchor = std::atoi(argv[i]);
        snap.state.tracking = true;
        int clip = 0;
        for (std::size_t c = 0; c < model.clip_start.size(); ++c)
            if (snap.state.anchor >= model.clip_start[c]) clip = static_cast<int>(c);
        snap.state.clip = clip;
        for (int c = 0; c < clip; ++c) snap.completed[static_cast<std::size_t>(c)] = true;

        auto element = tui::render_teleprompter(model, snap, 14, 84);
        auto screen = ftxui::Screen::Create(ftxui::Dimension::Fixed(100), ftxui::Dimension::Fixed(14));
        ftxui::Render(screen, element);
        std::printf("--- reading position: word %d (clip %d) ---\n", snap.state.anchor, clip + 1);
        if (colour) {
            std::printf("%s\n", screen.ToString().c_str());
        } else {
            for (int y = 0; y < screen.dimy(); ++y) {
                std::string row;
                for (int x = 0; x < screen.dimx(); ++x) row += screen.PixelAt(x, y).character;
                while (!row.empty() && row.back() == ' ') row.pop_back();
                std::printf("%s\n", row.c_str());
            }
        }
    }
    return 0;
}
