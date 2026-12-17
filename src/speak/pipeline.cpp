#include "speak/pipeline.hpp"

#include <algorithm>
#include <cstdlib>
#include <format>
#include <fstream>
#include <span>

#include <nlohmann/json.hpp>

#include "speak/refine.hpp"
#include "speak/wav_io.hpp"
#include "speech/text.hpp"
#include "speech/vosk.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace speak {

namespace {

std::vector<int16_t> to_16k_pcm(const fs::path& recording, const fs::path& scratch, std::string& error) {
    const fs::path raw = scratch / "recognition-16k.raw";
    const std::string cmd = std::format(
        "ffmpeg -y -v error -i \"{}\" -ac 1 -ar 16000 -f s16le \"{}\"", recording.string(), raw.string());
    if (std::system(cmd.c_str()) != 0) {
        error = "ffmpeg could not decode the recording (is ffmpeg on PATH?)";
        return {};
    }
    std::ifstream in(raw, std::ios::binary | std::ios::ate);
    const auto bytes = static_cast<std::size_t>(in.tellg());
    in.seekg(0);
    std::vector<int16_t> pcm(bytes / 2);
    in.read(reinterpret_cast<char*>(pcm.data()), static_cast<std::streamsize>(pcm.size() * 2));
    in.close();
    std::error_code ec;
    fs::remove(raw, ec);
    return pcm;
}

std::vector<HeardWord> to_heard(const std::vector<speech::Recognised>& words) {
    std::vector<HeardWord> out;
    out.reserve(words.size());
    for (const auto& w : words) out.push_back({w.text, w.start_ms, w.end_ms});
    return out;
}

std::vector<HeardWord> load_heard(const json& j) {
    std::vector<HeardWord> out;
    for (const auto& w : j)
        out.push_back({w.value("word", ""), w.value("start_ms", int64_t{0}), w.value("end_ms", int64_t{0})});
    return out;
}

PipelineResult fail(PipelineResult r, std::string message) {
    r.ok = false;
    r.error = std::move(message);
    return r;
}

} // namespace

PipelineResult run_pipeline(const PipelineRequest& req, const LogFn& log, const ProgressFn& progress) {
    PipelineResult result;
    auto say = [&](const std::string& s) { if (log) log(s); };

    if (req.entries.empty()) return fail(result, "the SRT file has no entries");
    if (!fs::exists(req.recording)) return fail(result, "recording not found: " + req.recording.string());
    if (req.recording.extension() != ".wav")
        return fail(result, "the recording must be a WAV file (ffmpeg -i in -c:a pcm_f32le out.wav)");

    std::vector<ScriptClip> clips;
    std::vector<std::string> texts;
    for (const auto& e : req.entries) {
        clips.push_back({e.index, speech::match_words(e.text)});
        texts.push_back(e.text);
    }

    const std::string sha = sha256_file(req.recording);
    if (sha.empty()) return fail(result, "cannot read " + req.recording.string());

    ExtractInput in;
    in.session_dir = req.srt_path.parent_path() / (req.srt_path.stem().string() + "-speak") / sha.substr(0, 12);
    in.recording = req.recording;
    in.clips = clips;
    in.protected_srt_indices = req.protected_srt_indices;
    result.session_dir = in.session_dir;
    std::error_code ec;
    fs::create_directories(in.session_dir, ec);

    const auto grammar = speech::build_grammar(texts);
    const fs::path cache_file = in.session_dir / "recognition.json";
    const fs::path words_file = in.session_dir / "words.json";

    bool cached = false;
    if (!req.retranscribe && fs::exists(cache_file) && fs::exists(words_file)) {
        const auto cache = json::parse(std::ifstream(cache_file), nullptr, false);
        const auto words = json::parse(std::ifstream(words_file), nullptr, false);
        if (!cache.is_discarded() && !words.is_discarded() && cache.value("grammar", json::array()) == json(grammar) &&
            words.contains("heard") && (!req.audit || words.contains("audit"))) {
            in.heard = load_heard(words["heard"]);
            if (words.contains("audit")) in.audit = load_heard(words["audit"]);
            cached = true;
            say("Using the saved transcript");
        }
    }

    if (!cached) {
        const auto paths = speech::locate_vosk(req.vosk_dir, req.model_dir);
        if (!paths.ok()) return fail(result, paths.error);
        say("Recognising speech with " + paths.model_dir.filename().string());

        std::string error;
        const auto pcm = to_16k_pcm(req.recording, in.session_dir, error);
        if (pcm.empty()) return fail(result, error.empty() ? "the recording is empty" : error);

        auto engine = speech::VoskEngine::open(paths, error);
        if (!engine) return fail(result, error);

        auto first = engine->transcribe(pcm, grammar, progress);
        if (!first.ok) return fail(result, first.error);
        in.heard = to_heard(first.words);

        if (req.refine) {
            Audio audio;
            if (const auto err = read_wav(req.recording, audio); !err.empty()) return fail(result, err);
            auto window = [&](std::size_t clip, int64_t from_ms, int64_t to_ms) {
                const auto a = static_cast<std::size_t>(std::max<int64_t>(0, from_ms * 16));
                const auto b = std::min(pcm.size(), static_cast<std::size_t>(std::max<int64_t>(0, to_ms * 16)));
                std::vector<HeardWord> words;
                if (b <= a) return words;
                const auto r = engine->transcribe(std::span<const int16_t>(pcm).subspan(a, b - a),
                                                  speech::build_grammar({texts[clip]}));
                for (const auto& w : r.words) words.push_back({w.text, w.start_ms + from_ms, w.end_ms + from_ms});
                return words;
            };
            const auto refined = refine_transcript(clips, in.heard, audio, window);
            say(std::format("Second pass: {} clip(s) fully heard, {} recognised again on their own window",
                            refined.anchors, refined.refined));
            in.first_pass = in.heard;
            in.heard = refined.heard;
        }

        if (req.audit) {
            say("Running the open-vocabulary audit pass");
            auto audit_pass = engine->transcribe(pcm, {}, progress);
            if (!audit_pass.ok) return fail(result, audit_pass.error);
            in.audit = to_heard(audit_pass.words);
        }
        std::ofstream(cache_file) << json{{"model", paths.model_dir.filename().string()}, {"grammar", grammar}}.dump(2) << '\n';
    }

    result.output = extract_takes(in);
    if (!result.output.ok) return fail(result, result.output.error);
    result.ok = true;
    return result;
}

} // namespace speak
