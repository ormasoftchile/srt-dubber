#include "speak/extract.hpp"

#include <algorithm>
#include <format>
#include <fstream>
#include <map>

#include <nlohmann/json.hpp>

#include "speak/wav_io.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace speak {

namespace {

json words_json(const std::vector<HeardWord>& words) {
    json a = json::array();
    for (const auto& w : words) a.push_back({{"word", w.text}, {"start_ms", w.start_ms}, {"end_ms", w.end_ms}});
    return a;
}

void write_json(const fs::path& path, const json& j) {
    std::ofstream out(path, std::ios::binary);
    out << j.dump(2) << '\n';
}

} // namespace

ExtractOutput extract_takes(const ExtractInput& in) {
    ExtractOutput out;
    std::error_code ec;

    fs::create_directories(in.session_dir / "candidates", ec);
    if (ec) { out.error = "cannot create " + in.session_dir.string() + ": " + ec.message(); return out; }

    // The recording is copied once and then only ever read.
    const fs::path stored = in.session_dir / "recording.wav";
    out.recording_sha256 = sha256_file(in.recording);
    if (out.recording_sha256.empty()) { out.error = "cannot read " + in.recording.string(); return out; }
    if (fs::exists(stored)) {
        if (sha256_file(stored) != out.recording_sha256) {
            out.error = "session folder already holds a different recording: " + stored.string();
            return out;
        }
    } else {
        fs::copy_file(in.recording, stored, ec);
        if (ec) { out.error = "cannot copy the recording: " + ec.message(); return out; }
        fs::permissions(stored, fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write,
                        fs::perm_options::remove, ec);
    }

    Audio audio;
    if (const auto err = read_wav(stored, audio); !err.empty()) { out.error = err; return out; }

    out.alignment = align(in.clips, in.heard, in.align);
    if (!out.alignment.ok) { out.error = "the transcript could not be aligned to the script"; return out; }
    out.selection = select_takes(in.clips.size(), out.alignment, in.select);
    out.cuts = compute_cuts(in.heard, out.alignment.attempts, audio, in.cut);

    // Per-clip attempt numbering for file names.
    std::vector<int> ordinal(out.alignment.attempts.size(), 0);
    std::map<int, int> per_clip;
    for (std::size_t k = 0; k < out.alignment.attempts.size(); ++k)
        ordinal[k] = ++per_clip[out.alignment.attempts[k].clip];

    std::vector<fs::path> files(out.alignment.attempts.size());
    for (std::size_t k = 0; k < out.alignment.attempts.size(); ++k) {
        const int srt = in.clips[static_cast<std::size_t>(out.alignment.attempts[k].clip)].index;
        files[k] = in.session_dir / "candidates" / std::format("c{:03}-{}.wav", srt, ordinal[k]);
        const auto samples = extract_clip(audio, out.cuts[k], in.cut);
        if (!write_wav_f32(files[k], samples, audio.sample_rate)) {
            out.error = "cannot write " + files[k].string();
            return out;
        }
    }

    for (std::size_t c = 0; c < in.clips.size(); ++c) {
        const auto& sel = out.selection.clips[c];
        ExtractedClip ec_;
        ec_.srt_index = in.clips[c].index;
        ec_.state = sel.state;
        ec_.note = sel.note;
        ec_.attempt = sel.attempt;
        ec_.protected_take = in.protected_srt_indices.contains(ec_.srt_index);
        if (sel.attempt >= 0) {
            const auto k = static_cast<std::size_t>(sel.attempt);
            ec_.file = files[k];
            ec_.start_ms = out.cuts[k].start_ms;
            ec_.end_ms = out.cuts[k].end_ms;
            ec_.flagged = out.cuts[k].flagged;
            // A cut that lands inside speech is never accepted silently.
            if (ec_.state == ClipState::accepted && ec_.flagged) {
                ec_.state = ClipState::needs_review;
                ec_.note = "the start or end may cut a word (no pause there)";
            }
        }
        out.clips.push_back(std::move(ec_));
    }

    // --- persistence ------------------------------------------------------
    json words = {{"heard", words_json(in.heard)}};
    if (!in.audit.empty()) words["audit"] = words_json(in.audit);
    if (!in.first_pass.empty()) words["first_pass"] = words_json(in.first_pass);
    write_json(in.session_dir / "words.json", words);

    json attempts = json::array();
    for (std::size_t k = 0; k < out.alignment.attempts.size(); ++k) {
        const auto& a = out.alignment.attempts[k];
        attempts.push_back({{"serial", a.serial},
                            {"clip_index", in.clips[static_cast<std::size_t>(a.clip)].index},
                            {"first_heard", a.first_heard},
                            {"last_heard", a.last_heard},
                            {"matched", a.matched},
                            {"length", a.length},
                            {"unknown", a.unknown},
                            {"extra", a.extra},
                            {"reached_end", a.reached_end},
                            {"followed_by_sorry", a.followed_by_sorry},
                            {"contains_sorry", a.contains_sorry}});
    }
    json sorry = json::array();
    for (const int j : out.alignment.sorry_heard)
        sorry.push_back({{"heard", j}, {"time_ms", in.heard[static_cast<std::size_t>(j)].start_ms}});
    write_json(in.session_dir / "alignment.json",
               {{"version", 1}, {"cost", out.alignment.cost}, {"attempts", attempts}, {"sorry", sorry}});

    json clips = json::array();
    int accepted = 0, review = 0, missing = 0;
    for (const auto& c : out.clips) {
        (c.state == ClipState::accepted ? accepted : c.state == ClipState::needs_review ? review : missing)++;
        json j = {{"index", c.srt_index},
                  {"state", std::string(to_string(c.state))},
                  {"note", c.note},
                  {"attempt", c.attempt},
                  {"flagged", c.flagged},
                  {"protected", c.protected_take}};
        if (c.attempt >= 0) {
            j["file"] = fs::relative(c.file, in.session_dir).generic_string();
            j["start_ms"] = c.start_ms;
            j["end_ms"] = c.end_ms;
        }
        clips.push_back(std::move(j));
    }
    json verdicts = json::array();
    for (std::size_t k = 0; k < out.alignment.attempts.size(); ++k) {
        verdicts.push_back({{"serial", out.alignment.attempts[k].serial},
                            {"verdict", out.selection.attempts[k].reason},
                            {"file", fs::relative(files[k], in.session_dir).generic_string()},
                            {"start_ms", out.cuts[k].start_ms},
                            {"end_ms", out.cuts[k].end_ms},
                            {"flagged", out.cuts[k].flagged}});
    }
    write_json(in.session_dir / "session.json",
               {{"version", 1},
                {"recording", {{"file", "recording.wav"},
                               {"sha256", out.recording_sha256},
                               {"duration_ms", audio.duration_ms()},
                               {"sample_rate", audio.sample_rate}}},
                {"summary", {{"accepted", accepted}, {"needs_review", review}, {"missing", missing}}},
                {"clips", clips},
                {"attempts", verdicts}});

    out.ok = true;
    return out;
}

} // namespace speak
