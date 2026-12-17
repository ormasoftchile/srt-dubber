#pragma once

// Deterministic reading simulator used by the Speak tests.
//
// A Reader produces a timeline of spoken words (with ground truth about which
// attempt each word belongs to), a recogniser model turns that into the
// transcript the aligner sees, and render() turns it into audio.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

#include "speak/aligner.hpp"
#include "speak/segmenter.hpp"
#include "speak/selector.hpp"
#include "speak/wav_io.hpp"
#include "speech/text.hpp"

namespace sim {

struct Spoken {
    std::string text;       // what the recogniser should hear ("[unk]" for a mispronounced word)
    std::string display;    // the word as the speaker said it, for rendering
    int64_t start_ms = 0;
    int64_t end_ms = 0;
    int tag = -1;           // attempt tag, -1 for the "sorry" command
    int clip = -1;
};

struct AttemptTruth {
    int tag = 0;
    int clip = 0;
    bool complete = false;   // every script word spoken
    bool defect = false;     // mispronounced, skipped or repeated words
    bool rejected = false;   // a "sorry" command followed
    int64_t start_ms = 0;
    int64_t end_ms = 0;
};

struct ReadOptions {
    double speed = 1.0;                // 1.0 = 60 ms + 45 ms per letter
    int64_t pause_before_ms = 400;
    int64_t word_gap_ms = 40;
    int from = 0;                      // first script word spoken
    int to = -1;                       // one past the last script word spoken (-1 = all)
    std::vector<int> mispronounce;     // script word positions
    std::vector<int> skip;             // script word positions
    std::vector<int> repeat;           // script word positions spoken twice
};

struct Expected {
    speak::ClipState state = speak::ClipState::missing;
    int tag = -1;
};

class Reader {
public:
    explicit Reader(std::vector<std::vector<std::string>> script) : script_(std::move(script)) {}

    int read(int clip, const ReadOptions& o = {}) {
        AttemptTruth at;
        at.tag = static_cast<int>(attempts_.size());
        at.clip = clip;
        const auto& words = script_[clip];
        const int to = o.to < 0 ? static_cast<int>(words.size()) : o.to;
        t_ += o.pause_before_ms;
        at.start_ms = t_;
        int spoken = 0;
        bool first = true;
        for (int w = o.from; w < to; ++w) {
            if (has(o.skip, w)) { at.defect = true; continue; }
            if (!first) t_ += o.word_gap_ms;
            first = false;
            const bool bad = has(o.mispronounce, w);
            if (bad) at.defect = true;
            say(words[w], bad ? speak::kUnknownWord : words[w], at.tag, clip, o.speed);
            ++spoken;
            if (has(o.repeat, w)) {
                t_ += o.word_gap_ms;
                say(words[w], words[w], at.tag, clip, o.speed);
                at.defect = true;
            }
        }
        at.end_ms = t_;
        at.complete = o.from == 0 && to == static_cast<int>(words.size()) && !at.defect;
        attempts_.push_back(at);
        return at.tag;
    }

    void sorry(int64_t pause_before_ms = 200) {
        t_ += pause_before_ms;
        Spoken s;
        s.text = speak::kSorryWord;
        s.display = "sorry";
        s.start_ms = t_;
        t_ += 60 + 45 * 5;
        s.end_ms = t_;
        spoken_.push_back(s);
        if (!attempts_.empty()) attempts_.back().rejected = true;
    }

    void pause(int64_t ms) { t_ += ms; }
    int64_t now() const { return t_; }

    const std::vector<Spoken>& spoken() const { return spoken_; }
    const std::vector<AttemptTruth>& attempts() const { return attempts_; }
    const std::vector<std::vector<std::string>>& script() const { return script_; }

    // What an ideal pipeline should report for each clip.
    std::vector<Expected> expected() const {
        std::vector<Expected> out(script_.size());
        for (const auto& a : attempts_) {
            if (a.rejected) continue;
            auto& e = out[a.clip];
            if (a.complete) {
                e = {speak::ClipState::accepted, a.tag};
            } else if (e.state != speak::ClipState::accepted) {
                e = {speak::ClipState::needs_review, a.tag};
            }
        }
        return out;
    }

private:
    static bool has(const std::vector<int>& v, int x) { return std::find(v.begin(), v.end(), x) != v.end(); }

    void say(const std::string& display, const std::string& heard, int tag, int clip, double speed) {
        Spoken s;
        s.display = display;
        s.text = heard;
        s.start_ms = t_;
        t_ += static_cast<int64_t>((60 + 45 * static_cast<double>(display.size())) * speed);
        s.end_ms = t_;
        s.tag = tag;
        s.clip = clip;
        spoken_.push_back(s);
    }

    std::vector<std::vector<std::string>> script_;
    std::vector<Spoken> spoken_;
    std::vector<AttemptTruth> attempts_;
    int64_t t_ = 0;
};

struct Noise {
    std::uint32_t seed = 1;
    double unk_rate = 0.0;     // word heard as [unk]
    double wrong_rate = 0.0;   // word heard as another word from the script
    int onset_jitter_ms = 0;   // uniform +/- on word start
    bool early_ends = true;    // Vosk reports word ends early (measured in the M0 spike)
};

struct Transcript {
    std::vector<speak::HeardWord> heard;
    std::vector<int> tag;      // truth attempt tag of each heard word, -1 for "sorry"
};

class Lcg {
public:
    explicit Lcg(std::uint32_t seed) : s_(seed) {}
    std::uint32_t next() { s_ = s_ * 1664525u + 1013904223u; return s_ >> 8; }
    double unit() { return (next() & 0xFFFF) / 65536.0; }
private:
    std::uint32_t s_;
};

inline Transcript recognise(const Reader& r, const Noise& n = {}) {
    Transcript t;
    Lcg rng(n.seed);
    std::vector<std::string> vocab;
    for (const auto& c : r.script()) for (const auto& w : c) vocab.push_back(w);

    for (const auto& s : r.spoken()) {
        speak::HeardWord h;
        h.text = s.text;
        if (s.tag >= 0 && h.text != speak::kUnknownWord) {
            const double u = rng.unit();
            if (u < n.unk_rate) h.text = speak::kUnknownWord;
            else if (u < n.unk_rate + n.wrong_rate) {
                // The command word is acoustically distinct, so it is not part of the random noise.
                do { h.text = vocab[rng.next() % vocab.size()]; } while (h.text == speak::kSorryWord);
            }
        }
        const int64_t dur = s.end_ms - s.start_ms;
        int64_t start = s.start_ms;
        if (n.onset_jitter_ms > 0)
            start += static_cast<int64_t>(rng.unit() * 2 * n.onset_jitter_ms) - n.onset_jitter_ms;
        h.start_ms = std::max<int64_t>(0, start);
        h.end_ms = s.end_ms - (n.early_ends ? std::min<int64_t>(150, static_cast<int64_t>(dur * 0.35)) : 0);
        if (h.end_ms <= h.start_ms) h.end_ms = h.start_ms + 20;
        t.heard.push_back(h);
        t.tag.push_back(s.tag);
    }
    return t;
}

// Each spoken word becomes a tone burst (pitch from the word) over a faint noise floor.
inline speak::Audio render(const Reader& r, int rate = 48000) {
    speak::Audio a;
    a.sample_rate = rate;
    const int64_t end_ms = (r.spoken().empty() ? 0 : r.spoken().back().end_ms) + 600;
    a.samples.assign(static_cast<std::size_t>(end_ms * rate / 1000), 0.0f);
    Lcg rng(99);
    for (auto& s : a.samples) s = static_cast<float>((rng.unit() - 0.5) * 0.004);
    const double pi = 3.14159265358979323846;
    for (const auto& w : r.spoken()) {
        std::uint32_t h = 2166136261u;
        for (char c : w.display) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
        const double freq = 200.0 + (h % 24) * 50.0;
        const auto i0 = static_cast<std::size_t>(w.start_ms * rate / 1000);
        const auto i1 = std::min(a.samples.size(), static_cast<std::size_t>(w.end_ms * rate / 1000));
        const std::size_t ramp = static_cast<std::size_t>(rate) * 8 / 1000;
        for (std::size_t i = i0; i < i1; ++i) {
            double env = 1.0;
            if (i - i0 < ramp) env = static_cast<double>(i - i0) / ramp;
            if (i1 - i < ramp) env = std::min(env, static_cast<double>(i1 - i) / ramp);
            a.samples[i] += static_cast<float>(0.3 * env * std::sin(2 * pi * freq * static_cast<double>(i) / rate));
        }
    }
    return a;
}

inline std::vector<speak::ScriptClip> clips_of(const Reader& r) {
    std::vector<speak::ScriptClip> out;
    for (std::size_t c = 0; c < r.script().size(); ++c) {
        speak::ScriptClip sc;
        sc.index = static_cast<int>(c) + 1;
        sc.words = r.script()[c];
        out.push_back(std::move(sc));
    }
    return out;
}

// Eight short clips; clip 6 contains the word "sorry" as ordinary narration.
inline std::vector<std::vector<std::string>> standard_script() {
    const char* lines[] = {
        "Welcome to the new review experience today",
        "Following the pull requests you follow grouped by readiness",
        "Not ready yet the first blocking reason shows as a chip",
        "Authored shows your team's pull requests in the same list",
        "Required reviews are the pull requests waiting for you",
        "Sorry to interrupt but this part matters a lot",
        "Open a request and it opens beside the list",
        "That is the whole new review experience",
    };
    std::vector<std::vector<std::string>> script;
    for (const char* l : lines) script.push_back(speech::match_words(l));
    return script;
}

// Deterministic long script of `clips` clips with distinct, pronounceable words.
inline std::vector<std::vector<std::string>> long_script(int clips) {
    static const char* base[] = {"review", "change", "file", "layout", "chapter", "list", "diff", "search", "filter",
                                 "open", "close", "mark", "show", "hide", "queue", "reason", "status", "viewed"};
    std::vector<std::vector<std::string>> script;
    Lcg rng(7);
    for (int c = 0; c < clips; ++c) {
        std::vector<std::string> w;
        for (int k = 0; k < 8; ++k) w.push_back(std::string(base[rng.next() % 18]) + (rng.next() % 4 == 0 ? "s" : ""));
        script.push_back(std::move(w));
    }
    return script;
}

struct Score {
    int clips = 0;
    int with_truth_attempt = 0;
    int attempt_correct = 0;
    int false_accept = 0;
    int false_reject = 0;
    int repair = 0;
};

inline Score score(const Reader& r, const Transcript& t, const speak::AlignmentResult& al,
                   const speak::SelectionResult& sel) {
    Score s;
    const auto exp = r.expected();
    s.clips = static_cast<int>(exp.size());
    for (std::size_t c = 0; c < exp.size(); ++c) {
        const auto& p = sel.clips[c];
        int predicted_tag = -2;
        if (p.attempt >= 0) predicted_tag = t.tag[al.attempts[p.attempt].first_heard];
        if (exp[c].tag >= 0) {
            ++s.with_truth_attempt;
            if (predicted_tag == exp[c].tag) ++s.attempt_correct;
        }
        const bool predicted_accept = p.state == speak::ClipState::accepted;
        const bool right_accept = exp[c].state == speak::ClipState::accepted && predicted_tag == exp[c].tag;
        if (predicted_accept && !right_accept) ++s.false_accept;
        if (!predicted_accept && exp[c].state == speak::ClipState::accepted) ++s.false_reject;
        if (!predicted_accept) ++s.repair;
    }
    return s;
}

} // namespace sim
