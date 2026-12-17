#pragma once
#include <filesystem>
#include <string>
#include <cstdint>

namespace ffmpeg {

struct ProcessResult {
    bool        success      {false};
    int64_t     duration_ms  {0};
    bool        was_stretched{false};
    bool        is_overflow  {false};
    std::string error;
};

class TakeProcessor {
public:
    virtual ~TakeProcessor() = default;

    // Returns a human-readable error (including a proposed fix) when the
    // external tools this processor depends on are unavailable. Empty when
    // everything needed is ready. Called before any take is processed so a
    // missing dependency fails fast with actionable guidance.
    virtual std::string check_tools() { return {}; }

    virtual ProcessResult process_take(
        const std::filesystem::path& input_wav,
        const std::filesystem::path& output_wav,
        int64_t slot_duration_ms
    ) = 0;

    virtual int64_t get_duration_ms(const std::filesystem::path& wav) = 0;
};

class FfmpegProcessor final : public TakeProcessor {
public:
    // Reports whether ffmpeg and ffprobe are runnable; on failure the message
    // explains what is missing and how to fix it.
    std::string check_tools() override;

    // Trim silence, loudnorm, optionally speed up to fit slot_duration_ms.
    // output_wav is written only on success.
    ProcessResult process_take(
        const std::filesystem::path& input_wav,
        const std::filesystem::path& output_wav,
        int64_t slot_duration_ms
    ) override;

    int64_t get_duration_ms(const std::filesystem::path& wav) override;

private:
    // Each step returns false on failure and fills 'error' with a message
    // that includes the underlying tool output and a proposed fix when the
    // tool itself is missing.
    // Step 1 - remove leading/trailing silence.
    bool trim_silence(const std::filesystem::path& in,
                      const std::filesystem::path& out,
                      std::string& error);

    // Step 2 - loudnorm to -16 LUFS / -1.5 TP.
    bool normalize(const std::filesystem::path& in,
                   const std::filesystem::path& out,
                   std::string& error);

    // Step 4 - atempo stretch (rate already clamped by caller).
    bool apply_atempo(const std::filesystem::path& in,
                      const std::filesystem::path& out,
                      double rate,
                      std::string& error);

    bool soften_edges(const std::filesystem::path& in,
                      const std::filesystem::path& out,
                      std::string& error);
};

} // namespace ffmpeg
