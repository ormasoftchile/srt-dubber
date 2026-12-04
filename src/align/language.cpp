#include "align/language.hpp"

#include <algorithm>
#include <utility>

namespace align::language {
namespace {

struct Entry {
    const char* canonical;
    const char* model;   // model downloaded from https://alphacephei.com/vosk/models
    const char* token;   // recognized in locally installed model directory names
    const char* aliases; // comma-separated alternative names/codes
};

// The small models run on CPU in real time and are enough to time cues
// against known text. Larger models can still be supplied with --model.
const Entry kEntries[] = {
    { "english",    "vosk-model-small-en-us-0.15", "en-us", "en,en-us,en-gb,us,american,british" },
    { "spanish",    "vosk-model-small-es-0.42",    "es",    "es,es-es,es-419,castellano,espanol,español" },
    { "german",     "vosk-model-small-de-0.15",    "de",    "de,de-de,deutsch,german" },
    { "french",     "vosk-model-small-fr-0.22",    "fr",    "fr,fr-fr,french,francais,français" },
    { "italian",    "vosk-model-small-it-0.22",    "it",    "it,it-it,italian,italiano" },
    { "portuguese", "vosk-model-small-pt-0.3",     "pt",    "pt,pt-br,pt-pt,portuguese,portugues,português" },
    { "russian",    "vosk-model-small-ru-0.22",    "ru",    "ru,ru-ru,russian" },
    { "turkish",    "vosk-model-small-tr-0.3",     "tr",    "tr,tr-tr,turkish" },
    { "ukrainian",  "vosk-model-small-uk-v3",      "uk",    "uk,uk-ua,ukrainian" },
    { "dutch",      "vosk-model-small-nl-0.22",    "nl",    "nl,nl-nl,dutch,nederlands" },
    { "chinese",    "vosk-model-small-cn-0.22",    "cn",    "zh,zh-cn,cn,chinese,mandarin,中文" },
    { "japanese",   "vosk-model-small-ja-0.22",    "ja",    "ja,ja-jp,jp,japanese,日本語" },
    { "hindi",      "vosk-model-small-hi-0.22",    "hi",    "hi,hi-in,hindi" },
    { "persian",    "vosk-model-small-fa-0.5",     "fa",    "fa,fa-ir,persian,farsi" },
};

// Lowercase, collapse whitespace, trim. Hyphens are kept so codes like
// "en-us" compare cleanly against model names and aliases.
std::string lower_trim(const std::string& s)
{
    std::string out;
    out.reserve(s.size());
    bool pending_space = false;
    for (const unsigned char c : s) {
        if (c == ' ' || c == '\t') {
            pending_space = !out.empty();
            continue;
        }
        if (pending_space) {
            out.push_back(' ');
            pending_space = false;
        }
        out.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : static_cast<char>(c));
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

const Entry* find_entry(const std::string& name)
{
    const std::string key = lower_trim(name);
    if (key.empty()) {
        return &kEntries[0];  // default: English
    }
    for (const auto& entry : kEntries) {
        if (key == entry.canonical || key == entry.model || key == entry.token) {
            return &entry;
        }
        // Alias list, comma separated.
        std::string aliases = entry.aliases;
        size_t start = 0;
        while (start <= aliases.size()) {
            const size_t end = aliases.find(',', start);
            const std::string alias = aliases.substr(
                start, end == std::string::npos ? std::string::npos : end - start);
            if (lower_trim(alias) == key) {
                return &entry;
            }
            if (end == std::string::npos) {
                break;
            }
            start = end + 1;
        }
    }
    return nullptr;
}

} // namespace

std::string canonicalize(const std::string& name)
{
    const Entry* entry = find_entry(name);
    return entry != nullptr ? std::string(entry->canonical) : std::string{};
}

std::string model_name(const std::string& name)
{
    const Entry* entry = find_entry(name);
    return entry != nullptr ? std::string(entry->model) : std::string{};
}

std::string model_token(const std::string& name)
{
    const Entry* entry = find_entry(name);
    return entry != nullptr ? std::string(entry->token) : std::string{};
}

std::vector<std::string> supported()
{
    std::vector<std::string> out;
    for (const auto& entry : kEntries) {
        out.emplace_back(entry.canonical);
    }
    return out;
}

} // namespace align::language
