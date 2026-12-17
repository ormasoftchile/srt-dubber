#pragma once

// The 18 validation scenarios from the Speak brief (section 12), in brief order.

#include <set>
#include <string>
#include <vector>

#include "speak_sim.hpp"

namespace sim {

struct Scenario {
    std::string id;
    std::string name;
    Reader reader;
    Noise noise;
    std::set<int> protected_clips;   // clips with an existing manually recorded take (positions)
    bool render_audio = true;
};

inline Scenario make(const char* id, const char* name, Reader r) {
    return Scenario{id, name, std::move(r), {}, {}, true};
}

inline void read_all(Reader& r, ReadOptions o = {}) {
    for (std::size_t c = 0; c < r.script().size(); ++c) r.read(static_cast<int>(c), o);
}

inline std::vector<Scenario> all_scenarios() {
    std::vector<Scenario> out;
    const auto script = standard_script();

    { Reader r(script); read_all(r); out.push_back(make("S01", "perfect continuous reading", r)); }

    {
        Reader r(script);
        const double speeds[] = {0.5, 0.8, 1.0, 1.3, 1.8, 2.5, 0.7, 1.1};
        for (int c = 0; c < 8; ++c) { ReadOptions o; o.speed = speeds[c]; r.read(c, o); }
        out.push_back(make("S02", "different reading speeds", r));
    }

    {
        Reader r(script);
        ReadOptions o; o.pause_before_ms = 0; o.word_gap_ms = 30;
        read_all(r, o);
        out.push_back(make("S03", "adjacent clips without pauses", r));
    }

    {
        Reader r(script);
        for (int c = 0; c < 8; ++c) { ReadOptions o; o.pause_before_ms = 3000 + 1000 * c; r.read(c, o); }
        out.push_back(make("S04", "long pauses between clips", r));
    }

    {
        Reader r(script);
        for (int c = 0; c < 8; ++c) {
            ReadOptions o;
            if (c == 2) o.mispronounce = {3, 5, 7};
            if (c == 5) o.mispronounce = {4};
            r.read(c, o);
        }
        out.push_back(make("S05", "mispronounced words", r));
    }

    {
        Reader r(script);
        for (int c = 0; c < 8; ++c) {
            ReadOptions o;
            if (c == 1) o.skip = {3, 4};
            if (c == 4) o.skip = {1};
            r.read(c, o);
        }
        out.push_back(make("S06", "skipped words", r));
    }

    {
        Reader r(script);
        for (int c = 0; c < 8; ++c) if (c != 1 && c != 4) r.read(c);
        out.push_back(make("S07", "skipped clips", r));
    }

    {
        Reader r(script);
        for (int c = 0; c < 8; ++c) {
            ReadOptions o;
            if (c == 3) o.repeat = {2};
            if (c == 6) o.repeat = {3};
            r.read(c, o);
        }
        out.push_back(make("S08", "repeated words", r));
    }

    {
        Reader r(script);
        for (int c = 0; c < 8; ++c) {
            r.read(c);
            if (c == 2) r.read(c);
            if (c == 5) { r.read(c); r.read(c); }
        }
        out.push_back(make("S09", "repeated clips", r));
    }

    {
        Reader r(script);
        for (int c = 0; c < 8; ++c) {
            if (c == 3 || c == 5) {
                ReadOptions part; part.to = 5;
                r.read(c, part);
                r.sorry();
            }
            r.read(c);
        }
        out.push_back(make("S10", "explicit sorry then retry", r));
    }

    {
        Reader r(script);
        for (int c = 0; c < 8; ++c) {
            if (c == 3) {
                for (int to : {3, 6, 2}) { ReadOptions part; part.to = to; r.read(c, part); r.sorry(); }
            }
            if (c == 4) {
                ReadOptions part; part.to = 4; r.read(c, part); r.sorry();
                ReadOptions bad; bad.mispronounce = {2, 4, 6}; r.read(c, bad); r.sorry();
            }
            r.read(c);
        }
        out.push_back(make("S11", "several consecutive failed attempts", r));
    }

    {
        Reader r(script);
        for (int c = 0; c < 8; ++c) {
            if (c == 1) { ReadOptions part; part.to = 4; r.read(c, part); r.sorry(); }
            r.read(c);   // clip 5 holds the word "sorry" as narration
        }
        out.push_back(make("S12", "sorry inside the script", r));
    }

    {
        Reader r(script);
        read_all(r);
        Scenario s = make("S13", "speech recognition errors", r);
        s.noise.unk_rate = 0.08;
        s.noise.wrong_rate = 0.04;
        s.noise.onset_jitter_ms = 15;
        out.push_back(std::move(s));
    }

    {
        Reader r(script);
        for (int c = 0; c < 5; ++c) r.read(c);
        ReadOptions part; part.to = 3; r.read(5, part);
        out.push_back(make("S14", "stopped before the end", r));
    }

    {
        Reader r(script);
        for (int c = 5; c < 8; ++c) r.read(c);
        out.push_back(make("S15", "resumed incomplete work (second session)", r));
    }

    {
        Reader r(script);
        read_all(r);
        Scenario s = make("S16", "existing manually repaired clips", r);
        s.protected_clips = {1, 4};
        out.push_back(std::move(s));
    }

    {
        Reader r(script);
        for (int c = 0; c < 8; ++c) {
            if (c == 3) { ReadOptions part; part.to = 5; r.read(c, part); r.sorry(); }
            r.read(c);
        }
        out.push_back(make("S17", "reprocessing the same recording", r));
    }

    {
        const int clips = 600;
        Reader r(long_script(clips));
        for (int c = 0; c < clips; ++c) {
            if (c % 40 == 17) continue;                     // skipped clip
            if (c % 25 == 3) { ReadOptions part; part.to = 4; r.read(c, part); r.sorry(); }
            r.read(c);
        }
        Scenario s = make("S18", "long recording session (600 clips)", r);
        s.render_audio = false;
        out.push_back(std::move(s));
    }
    return out;
}

} // namespace sim
