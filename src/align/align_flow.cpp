#include "align/align_flow.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>

#include "align/anchors.hpp"
#include "align/manifest.hpp"
#include "align/text_normalize.hpp"
#include "align/vosk_asr.hpp"
#include "ffmpeg/tooling.hpp"
#include "srt/writer.hpp"

#ifdef _MSC_VER
#define popen  _popen
#define pclose _pclose
#endif

namespace align {
namespace {

#ifdef _WIN32
constexpr const char* kDevNull = "NUL";
#else
constexpr const char* kDevNull = "/dev/null";
#endif

std::string q(const std::filesystem::path& p)
{
    return "\"" + p.string() + "\"";
}

// Run a shell command the way ffmpeg/processor.cpp does: discard stdout,
// capture stderr for diagnostics. Returns true on exit code 0.
bool run_capture(const std::string& cmd, int& exit_code, std::string& detail)
{
    const std::string err_path = ffmpeg::tooling::capture_file_path();
    exit_code = std::system((cmd + " >" + kDevNull + " 2>" + q(err_path)).c_str());

    std::ifstream in(err_path, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
    in.close();
    std::error_code ec;
    std::filesystem::remove(err_path, ec);

    detail = ffmpeg::tooling::tail_detail(text, 6);
    return exit_code == 0;
}

std::filesystem::path temp_audio_path()
{
    static unsigned counter = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    return std::filesystem::temp_directory_path() /
           ("srt-dubber-align-" + std::to_string(stamp) + "-" +
            std::to_string(counter++) + ".pcm");
}

// Decode the media's audio track to raw mono 16 kHz PCM16 via ffmpeg.
bool extract_audio(const std::filesystem::path& media,
                   const std::filesystem::path& pcm_out,
                   std::string& error)
{
    const std::string cmd = "ffmpeg -y -i " + q(media) +
                            " -vn -ac 1 -ar 16000 -acodec pcm_s16le -f s16le " +
                            q(pcm_out);
    int exit_code = 0;
    std::string detail;
    if (run_capture(cmd, exit_code, detail)) {
        return true;
    }
    error = ffmpeg::tooling::step_failure("audio extraction", "ffmpeg", exit_code, detail);
    return false;
}

bool read_pcm16(const std::filesystem::path& path, std::vector<std::int16_t>& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    const std::string bytes((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
    const size_t samples = bytes.size() / sizeof(std::int16_t);
    out.resize(samples);
    // ffmpeg writes little-endian PCM16; reconstruct sample by sample so the
    // code is correct on any host byte order.
    for (size_t i = 0; i < samples; ++i) {
        const auto lo = static_cast<unsigned char>(bytes[i * 2]);
        const auto hi = static_cast<unsigned char>(bytes[i * 2 + 1]);
        out[i] = static_cast<std::int16_t>((hi << 8) | lo);
    }
    return true;
}

} // namespace

AlignFlowResult run_align(const AlignFlowOptions& options,
                          const std::function<void(const std::string&)>& log)
{
    AlignFlowResult result;
    auto say = [&](const std::string& line) {
        if (log) {
            log(line);
        }
    };

    // 1. Cue script: the texts in spoken order. A cue manifest assembles them
    //    from several source files (markdown, deck sidecars, SRTs); a plain
    //    script SRT works too. Any times in the inputs are ignored - that is
    //    what we are here to compute - unless a source opts into anchors.
    std::vector<std::string> cue_texts;
    std::vector<std::string> cue_labels;
    std::vector<srt::SrtEntry> anchor_entries;
    std::string manifest_language;

    if (!options.manifest.empty()) {
        say("loading cue manifest: " + options.manifest.string());
        CueManifest manifest;
        if (const std::string err = parse_manifest(options.manifest, manifest); !err.empty()) {
            result.error = err;
            return result;
        }
        manifest_language = manifest.language;
        for (size_t i = 0; i < manifest.sources.size(); ++i) {
            SourceCues source_cues;
            const auto& source = manifest.sources[i];
            if (const std::string err = extract_cues(source, manifest.base_dir, source_cues);
                !err.empty()) {
                result.error = "sources[" + std::to_string(i) + "]: " + err;
                return result;
            }
            if (source_cues.texts.empty()) {
                result.warnings.push_back("sources[" + std::to_string(i) +
                                          "] produced no cues");
            }
            cue_texts.insert(cue_texts.end(),
                             source_cues.texts.begin(), source_cues.texts.end());
            anchor_entries.insert(anchor_entries.end(),
                                  source_cues.anchors.begin(), source_cues.anchors.end());
            const std::string name = source.path.empty()
                                         ? std::string("text")
                                         : source.path.filename().string();
            for (size_t j = 0; j < source_cues.texts.size(); ++j) {
                cue_labels.push_back(name + " cue " + std::to_string(j + 1));
            }
        }
        say("cue script: " + std::to_string(cue_texts.size()) + " cue(s) from " +
            std::to_string(manifest.sources.size()) + " source(s)");
        if (cue_texts.empty()) {
            result.error = "cue manifest produced no cues: " + options.manifest.string();
            return result;
        }
    } else {
        const auto script_entries = srt::SrtParser::parse(options.script_srt);
        if (script_entries.empty()) {
            result.error = "script contains no cues: " + options.script_srt.string();
            return result;
        }
        for (const auto& e : script_entries) {
            cue_texts.push_back(e.text);
        }
        for (size_t i = 0; i < cue_texts.size(); ++i) {
            cue_labels.push_back("cue " + std::to_string(i + 1));
        }
        if (!options.anchors_srt.empty()) {
            anchor_entries = srt::SrtParser::parse(options.anchors_srt);
            if (anchor_entries.empty()) {
                result.warnings.push_back("anchors file has no cues: " +
                                          options.anchors_srt.string());
            }
        }
    }

    // 2. Speech model for the requested language (located or downloaded).
    //    Resolved before anything expensive so bad input fails fast.
    const std::string language =
        !options.language.empty()
            ? options.language
            : (manifest_language.empty() ? "english" : manifest_language);
    std::string model_path;
    if (const std::string err =
            vosk::ensure_model(options.model_path, language, say, model_path);
        !err.empty()) {
        result.error = err;
        return result;
    }

    // 3. Audio extraction.
    const std::filesystem::path pcm_path = temp_audio_path();
    say("extracting audio (16 kHz mono)...");
    std::string error;
    if (!extract_audio(options.media, pcm_path, error)) {
        result.error = error;
        return result;
    }

    std::vector<std::int16_t> samples;
    const bool read_ok = read_pcm16(pcm_path, samples);
    std::error_code ec;
    std::filesystem::remove(pcm_path, ec);
    if (!read_ok || samples.empty()) {
        result.error = "could not read extracted audio (does the media have an audio track?)";
        return result;
    }
    say("audio: " + std::to_string(samples.size() / 16000) + " s");

    // 4. Recognition with word timestamps.
    say("transcribing with Vosk (word timestamps)...");
    const auto recognized = vosk::recognize(model_path, samples.data(), samples.size());
    if (!recognized.ok) {
        result.error = recognized.error;
        return result;
    }
    if (recognized.words.empty()) {
        result.error =
            "the recognizer found no speech in the audio.\n"
            "If the video is mostly music or silence, timing cannot be derived.";
        return result;
    }
    say("recognized " + std::to_string(recognized.words.size()) + " word(s)");

    if (!options.transcript.empty()) {
        std::ofstream out(options.transcript, std::ios::binary | std::ios::trunc);
        for (const auto& word : recognized.words) {
            out << std::format("[{:7.2f}-{:7.2f}] {}\n", word.start_s, word.end_s, word.text);
        }
        if (out) {
            say("transcript written: " + options.transcript.string());
        }
    }

    // 4. Forced alignment: known cues onto the recognized word timeline.
    // 4. Forced alignment: known cues onto the recognized word timeline.
    AlignOptions align_options = options.align;
    align_options.media_duration_s = static_cast<double>(samples.size()) / 16000.0;
    const auto aligned = align_cues(cue_texts, recognized.words, align_options);
    result.stats = aligned.stats;
    if (aligned.stats.matched_cues == 0) {
        result.error =
            "none of the cue texts matched the spoken audio.\n"
            "Check that the script SRT matches the language and content of the video.";
        return result;
    }

    // 5. Build output entries, preserving cue texts verbatim. Cues whose
    //    speech is not in the media at all (typically cut from the edit) go
    //    to a side file instead of the timed SRT - squeezing them onto the
    //    timeline would produce absurd times.
    std::vector<srt::SrtEntry> missing_entries;
    result.entries.reserve(cue_texts.size());
    for (size_t i = 0; i < cue_texts.size(); ++i) {
        if (aligned.cues[i].absent) {
            srt::SrtEntry entry;
            entry.index = static_cast<int>(missing_entries.size()) + 1;
            entry.start_ms = static_cast<int64_t>(missing_entries.size()) * 1000;
            entry.end_ms = entry.start_ms + 1000;
            entry.slot_duration_ms = 1000;
            entry.text = cue_texts[i];
            missing_entries.push_back(std::move(entry));
            continue;
        }

        srt::SrtEntry entry;
        entry.index = static_cast<int>(result.entries.size()) + 1;
        entry.start_ms = aligned.cues[i].start_ms;
        entry.end_ms = aligned.cues[i].end_ms;
        entry.slot_duration_ms = entry.end_ms - entry.start_ms;
        entry.text = cue_texts[i];
        result.entries.push_back(std::move(entry));
    }

    for (size_t i = 0; i < aligned.cues.size(); ++i) {
        if (!aligned.cues[i].matched && !aligned.cues[i].absent) {
            result.warnings.push_back(
                cue_labels[i] + ": no speech matched; timing interpolated between neighbours");
        }
    }

    // Report absent runs as one line each (they are the cut-material signal).
    for (size_t lo = 0; lo < aligned.cues.size();) {
        if (!aligned.cues[lo].absent) {
            ++lo;
            continue;
        }
        size_t hi = lo;
        while (hi + 1 < aligned.cues.size() && aligned.cues[hi + 1].absent) {
            ++hi;
        }
        result.warnings.push_back(
            "not found in the audio (cut from the edit?): " + cue_labels[lo] +
            (hi > lo ? " .. " + cue_labels[hi] : "") + " - " +
            std::to_string(hi - lo + 1) + " cue(s), kept in the missing-cues file");
        lo = hi + 1;
    }

    if (!missing_entries.empty()) {
        result.missing_srt = options.output_srt;
        result.missing_srt.replace_filename(
            options.output_srt.stem().string() + "-missing.srt");
        std::string missing_error;
        if (!srt::write(result.missing_srt, missing_entries, missing_error)) {
            result.warnings.push_back("could not write missing-cues file: " + missing_error);
            result.missing_srt.clear();
        }
    }

    // 6. Optional anchors: known timings (e.g. cues assembled from takes)
    //    override the measured times and pin the timeline against drift.
    if (!anchor_entries.empty()) {
        say("applying " + std::to_string(anchor_entries.size()) + " known timing anchor(s)...");
        apply_anchors(result.entries, anchor_entries, options.align, result.warnings);
    }

    // 7. Write the timed SRT.
    if (!srt::write(options.output_srt, result.entries, error)) {
        result.error = error;
        return result;
    }

    result.success = true;
    return result;
}

} // namespace align
