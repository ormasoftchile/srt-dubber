#pragma once

// Offline speech recognition through Vosk (https://alphacephei.com/vosk, Apache-2.0).
//
// The Vosk runtime is loaded at run time and is not shipped with srt-dubber:
// scripts/Get-Vosk.ps1 downloads it together with a model. Adapted from
// Virtual Overlay's OfflineSpeechRecognizer (word timestamps switched on,
// grammar always includes "[unk]").

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace speech {

struct VoskPaths {
    std::filesystem::path library_dir;   // folder containing libvosk.dll
    std::filesystem::path model_dir;
    std::string error;                   // non-empty when something is missing
    bool ok() const { return error.empty(); }
};

// Overrides win; otherwise SRT_DUBBER_VOSK_DIR / SRT_DUBBER_VOSK_MODEL, then
// %LOCALAPPDATA%\srt-dubber, then the Virtual Overlay folders.
VoskPaths locate_vosk(const std::filesystem::path& library_override = {},
                      const std::filesystem::path& model_override = {});

struct Recognised {
    std::string text;       // normalised word, or "[unk]"
    int64_t start_ms = 0;
    int64_t end_ms = 0;
};

struct TranscribeResult {
    bool ok = false;
    std::string error;
    std::vector<Recognised> words;
};

// `pcm16k` is 16 kHz mono signed 16-bit audio. When `grammar` is non-empty the
// recogniser is restricted to those words plus "[unk]".
TranscribeResult transcribe(std::span<const int16_t> pcm16k,
                            const VoskPaths& paths,
                            const std::vector<std::string>& grammar,
                            const std::function<void(double)>& progress = {});

// Loads the Vosk library and model once so many short passes can reuse them.
class VoskStream;

class VoskEngine {
public:
    ~VoskEngine();
    VoskEngine(const VoskEngine&) = delete;
    VoskEngine& operator=(const VoskEngine&) = delete;

    // Returns null and sets `error` when the library or model cannot be loaded.
    static std::unique_ptr<VoskEngine> open(const VoskPaths& paths, std::string& error);

    TranscribeResult transcribe(std::span<const int16_t> pcm16k,
                                const std::vector<std::string>& grammar,
                                const std::function<void(double)>& progress = {});

    // A recogniser fed audio as it arrives. The engine must outlive the stream.
    std::unique_ptr<VoskStream> open_stream(const std::vector<std::string>& grammar);

private:
    friend class VoskStream;
    VoskEngine();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Streaming recognition for the live teleprompter.
class VoskStream {
public:
    ~VoskStream();
    VoskStream(const VoskStream&) = delete;
    VoskStream& operator=(const VoskStream&) = delete;

    struct Update {
        std::string partial;                 // words of the utterance in progress (normalised)
        bool utterance_finished = false;     // the recogniser closed an utterance
        std::vector<Recognised> words;       // timed words of the finished utterance
    };

    // 16 kHz mono signed 16-bit samples.
    Update accept(std::span<const int16_t> pcm16k);
    Update finish();

private:
    friend class VoskEngine;
    VoskStream();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Distinct words of the script (apostrophes kept) plus the "sorry" command and "[unk]".
std::vector<std::string> build_grammar(const std::vector<std::string>& clip_texts);

} // namespace speech
