#pragma once

// Portable script/transcript text normalisation for speech alignment.
//
// Ported from Virtual Overlay's TextNormalizer / NumberExpander / Levenshtein
// (src/presenter/ScriptAlignmentEngine.*, commit 98b560c), which are adapted
// from TalkPrompter (https://github.com/Sven-Bo/talkprompter),
// MIT License, Copyright (c) 2026 Sven Bosau (Bosau Digital LLC).
// The Win32 string APIs were replaced by a UTF-8 implementation; lower-casing
// covers ASCII and Latin-1 only.

#include <string>
#include <string_view>
#include <vector>

namespace speech {

// Lower-cased words of `utf8` with punctuation removed, apostrophes dropped
// and all-digit tokens spelled out ("12" -> "twelve"). With keep_apostrophes
// the words keep an ASCII apostrophe ("team's"), which is the form a Vosk
// grammar needs.
std::vector<std::string> match_words(std::string_view utf8, bool keep_apostrophes = false);

// Same normalisation applied to a single token ("Team's" -> "teams").
std::string normalize_word(std::string_view utf8);

// Spell out a run of decimal digits; returns {digits} when it cannot.
std::vector<std::string> expand_number(const std::string& digits);

int edit_distance(const std::string& a, const std::string& b);

// Exact match, or one edit between words of five or more characters.
bool words_match(const std::string& a, const std::string& b);

} // namespace speech
