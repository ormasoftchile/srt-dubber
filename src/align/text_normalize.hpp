#pragma once

#include <string>
#include <string_view>
#include <vector>

// Text normalization shared by the alignment pipeline: turn free text into a
// stream of comparable match words (lowercased, punctuation stripped, digit
// runs expanded to English words) and compare words fuzzily.
//
// Ported from the speech-following prompter in P:\Projects\virtual-overlay
// (src/presenter/ScriptAlignmentEngine.cpp), which credits TalkPrompter
// (https://github.com/Sven-Bo/talkprompter, MIT).
namespace align {

// "42" -> {"forty", "two"}; non-digit input is returned unchanged.
std::vector<std::string> expand_number(std::string_view digits);

// Normalize raw text into match words: split on non-word characters, strip
// apostrophes, lowercase ASCII, and expand digit runs into English words so
// written numbers line up with how they are spoken.
std::vector<std::string> match_words(std::string_view text);

// Normalized comparison of two match words: exact, or within one edit for
// words of five or more characters with a similar length.
bool words_match(const std::string& a, const std::string& b);

// Alignment substitution cost between two match words:
// 0 identical, 1 close (see words_match), 2 different.
int substitution_cost(const std::string& a, const std::string& b);

} // namespace align
