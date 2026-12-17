#include "speech/text.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>

namespace speech {

namespace {

constexpr const char* kOnes[] = {
    "zero", "one", "two", "three", "four", "five", "six", "seven", "eight",
    "nine", "ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen",
    "sixteen", "seventeen", "eighteen", "nineteen"};

constexpr const char* kTens[] = {
    "", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};

struct Scale {
    int64_t value;
    const char* name;
};
constexpr Scale kScales[] = {
    {1000000000LL, "billion"}, {1000000LL, "million"}, {1000LL, "thousand"}};

void append_three_digits(int64_t n, std::vector<std::string>& out) {
    if (n >= 100) {
        out.emplace_back(kOnes[n / 100]);
        out.emplace_back("hundred");
        n %= 100;
    }
    if (n >= 20) {
        out.emplace_back(kTens[n / 10]);
        n %= 10;
        if (n > 0) out.emplace_back(kOnes[n]);
    } else if (n > 0) {
        out.emplace_back(kOnes[n]);
    }
}

bool all_digits(const std::string& s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// Decode one UTF-8 code point; invalid bytes decode as themselves.
char32_t next_code_point(std::string_view s, std::size_t& i) {
    const auto b0 = static_cast<unsigned char>(s[i]);
    auto cont = [&](std::size_t k) -> int {
        return i + k < s.size() && (static_cast<unsigned char>(s[i + k]) & 0xC0) == 0x80
                   ? static_cast<unsigned char>(s[i + k]) & 0x3F
                   : -1;
    };
    if (b0 < 0x80) { ++i; return b0; }
    if ((b0 & 0xE0) == 0xC0 && cont(1) >= 0) {
        char32_t cp = static_cast<char32_t>(((b0 & 0x1F) << 6) | cont(1));
        i += 2;
        return cp;
    }
    if ((b0 & 0xF0) == 0xE0 && cont(1) >= 0 && cont(2) >= 0) {
        char32_t cp = static_cast<char32_t>(((b0 & 0x0F) << 12) | (cont(1) << 6) | cont(2));
        i += 3;
        return cp;
    }
    if ((b0 & 0xF8) == 0xF0 && cont(1) >= 0 && cont(2) >= 0 && cont(3) >= 0) {
        char32_t cp = static_cast<char32_t>(((b0 & 0x07) << 18) | (cont(1) << 12) | (cont(2) << 6) | cont(3));
        i += 4;
        return cp;
    }
    ++i;
    return b0;
}

void append_utf8(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

bool is_apostrophe(char32_t cp) { return cp == U'\'' || cp == 0x2019; }

bool is_word_cp(char32_t cp) {
    if (is_apostrophe(cp)) return true;
    if (cp < 0x80) return (cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
    if (cp >= 0xA0 && cp <= 0xBF) return false;           // Latin-1 punctuation and symbols
    if (cp == 0xD7 || cp == 0xF7) return false;           // multiplication / division signs
    if (cp >= 0x2000 && cp <= 0x206F) return false;       // general punctuation (dashes, ellipsis)
    if (cp >= 0x2190 && cp <= 0x2BFF) return false;       // arrows, maths, symbols
    if (cp >= 0x3000 && cp <= 0x303F) return false;       // CJK punctuation
    return true;
}

char32_t lower(char32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) return cp + 32;
    return cp;
}

} // namespace

std::vector<std::string> expand_number(const std::string& digits) {
    if (!all_digits(digits) || digits.size() > 15) return {digits};
    int64_t n = std::strtoll(digits.c_str(), nullptr, 10);
    std::vector<std::string> words;
    if (n == 0) return {"zero"};
    for (const auto& scale : kScales) {
        if (n >= scale.value) {
            append_three_digits(n / scale.value, words);
            words.emplace_back(scale.name);
            n %= scale.value;
        }
    }
    if (n > 0) append_three_digits(n, words);
    return words;
}

std::string normalize_word(std::string_view utf8) {
    std::string out;
    std::size_t i = 0;
    while (i < utf8.size()) {
        const char32_t cp = next_code_point(utf8, i);
        if (is_apostrophe(cp) || !is_word_cp(cp)) continue;
        append_utf8(out, lower(cp));
    }
    return out;
}

std::vector<std::string> match_words(std::string_view utf8, bool keep_apostrophes) {
    std::vector<std::string> words;
    std::string current;
    auto flush = [&] {
        if (keep_apostrophes)
            while (!current.empty() && current.back() == '\'') current.pop_back();
        if (current.empty()) return;
        if (all_digits(current)) {
            for (auto& w : expand_number(current)) words.push_back(std::move(w));
        } else {
            words.push_back(std::move(current));
        }
        current.clear();
    };

    std::size_t i = 0;
    while (i < utf8.size()) {
        const char32_t cp = next_code_point(utf8, i);
        if (!is_word_cp(cp)) {
            flush();
        } else if (!is_apostrophe(cp)) {
            append_utf8(current, lower(cp));
        } else if (keep_apostrophes && !current.empty()) {
            current += '\'';
        }
    }
    flush();
    return words;
}

int edit_distance(const std::string& a, const std::string& b) {
    if (a == b) return 0;
    if (a.empty()) return static_cast<int>(b.size());
    if (b.empty()) return static_cast<int>(a.size());

    std::vector<int> prev(b.size() + 1);
    for (std::size_t j = 0; j <= b.size(); ++j) prev[j] = static_cast<int>(j);
    for (std::size_t i = 0; i < a.size(); ++i) {
        int upper_left = prev[0];
        prev[0] = static_cast<int>(i) + 1;
        for (std::size_t j = 0; j < b.size(); ++j) {
            const int upper = prev[j + 1];
            const int cost = a[i] == b[j] ? 0 : 1;
            prev[j + 1] = std::min({upper + 1, prev[j] + 1, upper_left + cost});
            upper_left = upper;
        }
    }
    return prev[b.size()];
}

bool words_match(const std::string& a, const std::string& b) {
    if (a == b) return true;
    if (a.size() >= 5 && b.size() >= 5 &&
        std::abs(static_cast<int>(a.size()) - static_cast<int>(b.size())) <= 1) {
        return edit_distance(a, b) <= 1;
    }
    return false;
}

} // namespace speech
