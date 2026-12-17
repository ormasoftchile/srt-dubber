#pragma once

// Writes the reproducible fixtures for the 18 Speak scenarios:
//   S01.wav          rendered audio (48 kHz mono float; S18 is transcript-only)
//   S01.truth.json   script, spoken words with times, attempts, expected result per clip
//   S01.heard.json   transcript as the recogniser model reports it
// plus S01.srt so the files can be fed to `srt-dubber --extract-takes`.

#include <filesystem>
#include <format>
#include <fstream>

#include <nlohmann/json.hpp>

#include "speak_scenarios.hpp"

namespace sim {

inline std::string srt_time(int64_t ms) {
    return std::format("{:02}:{:02}:{:02},{:03}", ms / 3600000, ms / 60000 % 60, ms / 1000 % 60, ms % 1000);
}

inline void write_fixtures(const std::filesystem::path& dir) {
    std::filesystem::create_directories(dir);
    for (const auto& s : all_scenarios()) {
        const auto tr = recognise(s.reader, s.noise);
        nlohmann::json truth;
        truth["id"] = s.id;
        truth["name"] = s.name;
        truth["script"] = s.reader.script();
        truth["protected_clips"] = s.protected_clips;
        for (const auto& w : s.reader.spoken())
            truth["spoken"].push_back({{"word", w.display}, {"heard_as", w.text}, {"start_ms", w.start_ms},
                                       {"end_ms", w.end_ms}, {"attempt", w.tag}, {"clip", w.clip}});
        for (const auto& a : s.reader.attempts())
            truth["attempts"].push_back({{"tag", a.tag}, {"clip", a.clip}, {"complete", a.complete},
                                         {"defect", a.defect}, {"rejected_by_sorry", a.rejected},
                                         {"start_ms", a.start_ms}, {"end_ms", a.end_ms}});
        const auto exp = s.reader.expected();
        for (std::size_t c = 0; c < exp.size(); ++c)
            truth["expected"].push_back({{"clip", c + 1}, {"state", std::string(speak::to_string(exp[c].state))},
                                         {"attempt", exp[c].tag}});
        std::ofstream(dir / (s.id + ".truth.json")) << truth.dump(1) << '\n';

        nlohmann::json heard = nlohmann::json::array();
        for (const auto& h : tr.heard) heard.push_back({{"word", h.text}, {"start_ms", h.start_ms}, {"end_ms", h.end_ms}});
        std::ofstream(dir / (s.id + ".heard.json")) << heard.dump(1) << '\n';

        std::ofstream srt(dir / (s.id + ".srt"));
        int64_t t = 0;
        for (std::size_t c = 0; c < s.reader.script().size(); ++c) {
            std::string text;
            for (const auto& w : s.reader.script()[c]) text += (text.empty() ? "" : " ") + w;
            srt << c + 1 << '\n' << srt_time(t) << " --> " << srt_time(t + 3000) << '\n' << text << "\n\n";
            t += 3000;
        }

        if (s.render_audio) speak::write_wav_f32(dir / (s.id + ".wav"), render(s.reader).samples, 48000);
    }
}

} // namespace sim
