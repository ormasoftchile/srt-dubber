#include "align/text_normalize.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>

namespace align {

// =============================================================================
// NumberExpander
// =============================================================================

namespace {

const char* const kOnes[] = {
    "zero", "one", "two", "three", "four", "five", "six", "seven", "eight",
    "nine", "ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen",
    "sixteen", "seventeen", "eighteen", "nineteen"
};

const char* const kTens[] = {
    "", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"
};

struct ScaleEntry {
    long long value;
    const char* name;
};

const ScaleEntry kScales[] = {
    { 1000000000LL, "billion" },
    { 1000000LL,    "million" },
    { 1000LL,       "thousand" }
};

void append_three_digits(long long n, std::vector<std::string>& output)
{
    if (n >= 100) {
        output.emplace_back(kOnes[n / 100]);
        output.emplace_back("hundred");
        n %= 100;
    }

    if (n >= 20) {
        output.emplace_back(kTens[n / 10]);
        n %= 10;
        if (n > 0) {
            output.emplace_back(kOnes[n]);
        }
    } else if (n > 0) {
        output.emplace_back(kOnes[n]);
    }
}

void append_number(long long n, std::vector<std::string>& output)
{
    if (n == 0) {
        output.emplace_back("zero");
        return;
    }

    if (n < 0) {
        n = -n;
    }

    for (const auto& scale : kScales) {
        if (n >= scale.value) {
            append_three_digits(n / scale.value, output);
            output.emplace_back(scale.name);
            n %= scale.value;
        }
    }

    if (n > 0) {
        append_three_digits(n, output);
    }
}

// UTF-8 aware word boundaries: ASCII alphanumerics and every byte of a
// multi-byte sequence (>= 0x80) count as word characters; ASCII apostrophes
// are word characters so "don't" stays one token (stripped later).
bool is_word_byte(unsigned char c)
{
    return std::isalnum(c) != 0 || c >= 0x80 || c == '\'';
}

// Drop apostrophes (ASCII and the UTF-8 encoding of U+2019) and lowercase
// ASCII. Non-ASCII bytes pass through untouched.
std::string normalize_word(std::string_view raw)
{
    std::string buf;
    buf.reserve(raw.size());

    for (size_t i = 0; i < raw.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(raw[i]);
        if (c == '\'') {
            continue;
        }
        // UTF-8 for U+2019 (right single quotation mark): E2 80 99.
        if (c == 0xE2 && i + 2 < raw.size() &&
            static_cast<unsigned char>(raw[i + 1]) == 0x80 &&
            static_cast<unsigned char>(raw[i + 2]) == 0x99) {
            i += 2;
            continue;
        }
        if (c >= 'A' && c <= 'Z') {
            buf.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            buf.push_back(static_cast<char>(c));
        }
    }

    return buf;
}

// Levenshtein distance between two short words (iterative two-row variant).
size_t edit_distance(const std::string& a, const std::string& b)
{
    std::vector<size_t> prev(b.size() + 1);
    std::vector<size_t> cur(b.size() + 1);

    for (size_t j = 0; j <= b.size(); ++j)
        prev[j] = j;

    for (size_t i = 1; i <= a.size(); ++i) {
        cur[0] = i;
        for (size_t j = 1; j <= b.size(); ++j) {
            const size_t cost = (a[i - 1] == b[j - 1]) ? 0 : 1;
            cur[j] = std::min({ prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost });
        }
        std::swap(prev, cur);
    }

    return prev[b.size()];
}

} // namespace

// =============================================================================
// Public API
// =============================================================================

bool number_is_all_digits(std::string_view s)
{
    if (s.empty()) {
        return false;
    }
    for (const char c : s) {
        if (c < '0' || c > '9') {
            return false;
        }
    }
    return true;
}

std::vector<std::string> expand_number(std::string_view digits)
{
    if (!number_is_all_digits(digits) || digits.size() > 15) {
        return { std::string(digits) };
    }

    long long n = 0;
    try {
        size_t idx = 0;
        n = std::stoll(std::string(digits), &idx, 10);
        if (idx != digits.size()) {
            return { std::string(digits) };
        }
    } catch (...) {
        return { std::string(digits) };
    }

    std::vector<std::string> words;
    append_number(n, words);
    if (words.empty()) {
        words.emplace_back("zero");
    }
    return words;
}

std::vector<std::string> match_words(std::string_view text)
{
    std::vector<std::string> words;
    const int n = static_cast<int>(text.size());
    int i = 0;

    while (i < n) {
        while (i < n && !is_word_byte(static_cast<unsigned char>(text[i]))) {
            i++;
        }

        const int start = i;
        while (i < n && is_word_byte(static_cast<unsigned char>(text[i]))) {
            i++;
        }

        if (i > start) {
            std::string w = normalize_word(text.substr(start, i - start));
            if (w.empty()) {
                continue;
            }

            if (number_is_all_digits(w)) {
                for (auto& sub : expand_number(w)) {
                    words.push_back(std::move(sub));
                }
            } else {
                words.push_back(std::move(w));
            }
        }
    }

    return words;
}

bool words_match(const std::string& a, const std::string& b)
{
    if (a == b) {
        return true;
    }
    // One edit away for longer words with a similar length: tolerant of the
    // small recognition slips that happen constantly in ASR output.
    if (a.size() >= 5 && b.size() >= 5) {
        const auto la = static_cast<long long>(a.size());
        const auto lb = static_cast<long long>(b.size());
        if ((la > lb ? la - lb : lb - la) <= 1) {
            return edit_distance(a, b) <= 1;
        }
    }
    return false;
}

int substitution_cost(const std::string& a, const std::string& b)
{
    if (a == b) {
        return 0;
    }
    if (words_match(a, b)) {
        return 1;
    }
    return 2;
}

} // namespace align
