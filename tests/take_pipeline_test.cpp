#include "core/project.hpp"
#include "ffmpeg/assembler.hpp"
#include "ffmpeg/processor.hpp"
#include "ffmpeg/take_pipeline.hpp"

#include <cstdint>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

static int failures = 0;

#define ASSERT_TRUE(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "FAIL: %s:%d  %s\n", __FILE__, __LINE__, #condition); \
        ++failures; \
    } \
} while (false)

#define ASSERT_EQ(actual, expected) do { \
    if ((actual) != (expected)) { \
        std::fprintf(stderr, "FAIL: %s:%d  %s != %s\n", __FILE__, __LINE__, #actual, #expected); \
        ++failures; \
    } \
} while (false)

class FakeProcessor final : public ffmpeg::TakeProcessor {
public:
    ffmpeg::ProcessResult next_result;
    int calls = 0;
    int duration_calls = 0;
    int64_t last_slot_duration_ms = -1;

    int64_t get_duration_ms(const std::filesystem::path&) override {
        ++duration_calls;
        return -1;
    }

    ffmpeg::ProcessResult process_take(
        const std::filesystem::path&,
        const std::filesystem::path& output,
        int64_t slot_duration_ms) override
    {
        ++calls;
        last_slot_duration_ms = slot_duration_ms;
        if (next_result.success) {
            std::ofstream(output) << "processed";
        }
        return next_result;
    }
};

// Simulates a machine where the external tools are not installed.
class UnavailableProcessor final : public ffmpeg::TakeProcessor {
public:
    int calls = 0;

    std::string check_tools() override {
        return "ffmpeg is required to process takes but was not found on PATH.\n"
               "Fix (Windows): winget install Gyan.FFmpeg   (then restart your terminal)";
    }

    int64_t get_duration_ms(const std::filesystem::path&) override {
        return -1;
    }

    ffmpeg::ProcessResult process_take(
        const std::filesystem::path&,
        const std::filesystem::path& output,
        int64_t) override
    {
        ++calls;
        std::ofstream(output) << "processed";
        return {.success = true, .duration_ms = 1};
    }
};

static void write_samples_wav(const std::filesystem::path& path,
                              const std::vector<std::int16_t>& samples) {
    constexpr std::uint32_t sample_rate = 44100;
    const std::uint32_t data_size = static_cast<std::uint32_t>(samples.size() * sizeof(std::int16_t));
    const std::uint32_t riff_size = 36 + data_size;
    const std::uint16_t format = 1;
    const std::uint16_t channels = 1;
    const std::uint32_t byte_rate = sample_rate * sizeof(std::int16_t);
    const std::uint16_t block_align = sizeof(std::int16_t);
    const std::uint16_t bits_per_sample = 16;

    std::ofstream out(path, std::ios::binary);
    out.write("RIFF", 4);
    out.write(reinterpret_cast<const char*>(&riff_size), sizeof(riff_size));
    out.write("WAVEfmt ", 8);
    const std::uint32_t fmt_size = 16;
    out.write(reinterpret_cast<const char*>(&fmt_size), sizeof(fmt_size));
    out.write(reinterpret_cast<const char*>(&format), sizeof(format));
    out.write(reinterpret_cast<const char*>(&channels), sizeof(channels));
    out.write(reinterpret_cast<const char*>(&sample_rate), sizeof(sample_rate));
    out.write(reinterpret_cast<const char*>(&byte_rate), sizeof(byte_rate));
    out.write(reinterpret_cast<const char*>(&block_align), sizeof(block_align));
    out.write(reinterpret_cast<const char*>(&bits_per_sample), sizeof(bits_per_sample));
    out.write("data", 4);
    out.write(reinterpret_cast<const char*>(&data_size), sizeof(data_size));
    out.write(reinterpret_cast<const char*>(samples.data()), data_size);
}

static void write_test_wav(const std::filesystem::path& path) {
    constexpr std::uint32_t sample_rate = 44100;
    std::vector<std::int16_t> samples;
    auto append_silence = [&](double seconds) {
        samples.insert(samples.end(), static_cast<std::size_t>(sample_rate * seconds), 0);
    };
    auto append_signal = [&](double seconds) {
        const auto count = static_cast<std::size_t>(sample_rate * seconds);
        for (std::size_t i = 0; i < count; ++i)
            samples.push_back((i / 50) % 2 == 0 ? 8000 : -8000);
    };
    append_silence(0.5);
    append_signal(0.5);
    append_silence(0.8);
    append_signal(0.5);
    append_silence(0.5);
    write_samples_wav(path, samples);
}

static std::vector<std::int16_t> read_wav_samples(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    in.seekg(12);
    while (in) {
        char id[4]{};
        std::uint32_t size = 0;
        in.read(id, 4);
        in.read(reinterpret_cast<char*>(&size), sizeof(size));
        if (!in) break;
        if (std::string(id, 4) == "data") {
            std::vector<std::int16_t> samples(size / sizeof(std::int16_t));
            in.read(reinterpret_cast<char*>(samples.data()), size);
            return samples;
        }
        in.seekg(size + (size & 1), std::ios::cur);
    }
    return {};
}

static std::int16_t max_sample_in_last_quarter(const std::filesystem::path& path) {
    const auto samples = read_wav_samples(path);
    std::int16_t maximum = 0;
    for (std::size_t index = samples.size() * 3 / 4; index < samples.size(); ++index) {
        const auto magnitude = static_cast<std::int16_t>(std::abs(samples[index]));
        if (magnitude > maximum) maximum = magnitude;
    }
    return maximum;
}

static void test_processes_raw_take_and_updates_entry() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-take-pipeline-test";
    fs::remove_all(root);
    fs::create_directories(root / "takes");
    std::ofstream(root / "takes" / "1.wav") << "raw";

    std::vector<core::ProjectEntry> entries(1);
    entries[0].index = 1;
    entries[0].start_ms = 1200;
    entries[0].slot_duration_ms = 2500;
    entries[0].raw_take_path = (root / "takes" / "1.wav").string();

    FakeProcessor processor;
    processor.next_result = {
        .success = true,
        .duration_ms = 2400,
        .was_stretched = true,
    };

    const auto result = ffmpeg::prepare_takes(entries, root / "processed", processor);

    ASSERT_TRUE(result.success);
    ASSERT_EQ(processor.calls, 1);
    ASSERT_EQ(result.clips.size(), std::size_t{1});
    ASSERT_EQ(result.clips[0].start_ms, int64_t{1200});
    ASSERT_EQ(entries[0].processed_duration_ms, int64_t{2400});
    ASSERT_EQ(entries[0].status, core::TakeStatus::stretched);
    ASSERT_TRUE(fs::exists(entries[0].processed_take_path));
    fs::remove_all(root);
}

static void test_prepares_narration_without_fitting_provisional_slot() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-narration-prepare-test";
    fs::remove_all(root);
    fs::create_directories(root / "takes");
    std::ofstream(root / "takes" / "1.wav") << "raw";

    std::vector<core::ProjectEntry> entries(1);
    entries[0].index = 1;
    entries[0].slot_duration_ms = 2500;
    entries[0].raw_take_path = (root / "takes" / "1.wav").string();

    FakeProcessor processor;
    processor.next_result = {.success = true, .duration_ms = 4123};

    const auto result = ffmpeg::prepare_takes(
        entries, root / "processed", processor, {}, false);

    ASSERT_TRUE(result.success);
    ASSERT_EQ(processor.last_slot_duration_ms, int64_t{0});
    ASSERT_EQ(entries[0].processed_duration_ms, int64_t{4123});
    ASSERT_EQ(entries[0].status, core::TakeStatus::ok);
    fs::remove_all(root);
}

static void test_prepare_takes_fails_fast_when_tools_missing() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-tools-missing-test";
    fs::remove_all(root);
    fs::create_directories(root / "takes");
    std::ofstream(root / "takes" / "1.wav") << "raw";

    std::vector<core::ProjectEntry> entries(1);
    entries[0].index = 1;
    entries[0].start_ms = 0;
    entries[0].slot_duration_ms = 2500;
    entries[0].raw_take_path = (root / "takes" / "1.wav").string();

    UnavailableProcessor processor;
    const auto result = ffmpeg::prepare_takes(entries, root / "processed", processor);

    // The dependency check must fail the run before any take is processed,
    // and the message must show the cause and propose a fix.
    ASSERT_TRUE(!result.success);
    ASSERT_EQ(processor.calls, 0);
    ASSERT_TRUE(result.error.find("not found on PATH") != std::string::npos);
    ASSERT_TRUE(result.error.find("winget install Gyan.FFmpeg") != std::string::npos);
    fs::remove_all(root);
}

static void test_missing_tool_error_shows_cause_and_proposes_fix() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-missing-tool-test";
    fs::remove_all(root);
    fs::create_directories(root);
    write_test_wav(root / "input.wav");

    // Hide ffmpeg/ffprobe from child processes by clearing PATH, then restore.
    const std::string old_path = std::getenv("PATH") ? std::getenv("PATH") : "";
#ifdef _WIN32
    SetEnvironmentVariableA("PATH", "");
#else
    setenv("PATH", "", 1);
#endif

    ffmpeg::FfmpegProcessor processor;
    const auto tool_error = processor.check_tools();
    const auto result = processor.process_take(root / "input.wav", root / "output.wav", 0);

#ifdef _WIN32
    SetEnvironmentVariableA("PATH", old_path.c_str());
#else
    setenv("PATH", old_path.c_str(), 1);
#endif

    // The preflight check names the missing tool and proposes a fix.
    ASSERT_TRUE(!tool_error.empty());
    ASSERT_TRUE(tool_error.find("not found on PATH") != std::string::npos);
    ASSERT_TRUE(tool_error.find("winget install Gyan.FFmpeg") != std::string::npos);
    ASSERT_TRUE(tool_error.find("brew install ffmpeg") != std::string::npos);

    // A step failure does the same instead of a bare "silence trim failed".
    ASSERT_TRUE(!result.success);
    ASSERT_TRUE(result.error.find("silence trim failed") != std::string::npos);
    ASSERT_TRUE(result.error.find("not found on PATH") != std::string::npos);
    ASSERT_TRUE(result.error.find("winget install Gyan.FFmpeg") != std::string::npos);
    fs::remove_all(root);
}

static void test_reuses_existing_processed_take() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-take-pipeline-reuse-test";
    fs::remove_all(root);
    fs::create_directories(root / "processed");
    const auto processed = root / "processed" / "2.wav";
    std::ofstream(processed) << "processed";

    std::vector<core::ProjectEntry> entries(1);
    entries[0].index = 2;
    entries[0].processed_take_path = processed.string();
    entries[0].processed_duration_ms = 1800;

    FakeProcessor processor;
    const auto result = ffmpeg::prepare_takes(entries, root / "processed", processor);

    ASSERT_TRUE(result.success);
    ASSERT_EQ(processor.calls, 0);
    ASSERT_EQ(processor.duration_calls, 0);
    ASSERT_EQ(result.clips.size(), std::size_t{1});
    fs::remove_all(root);
}

static void test_reprocesses_cached_audio_after_a_retake() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-retake-cache-test";
    fs::remove_all(root);
    fs::create_directories(root / "takes");
    fs::create_directories(root / "processed");
    const auto raw = root / "takes" / "1.wav";
    const auto cached = root / "processed" / "1.wav";
    std::ofstream(raw) << "new recording";
    std::ofstream(cached) << "old processed audio";

    for (const bool explicit_paths : {false, true}) {
        fs::last_write_time(cached, fs::last_write_time(raw) - std::chrono::seconds(5));
        std::vector<core::ProjectEntry> entries(1);
        entries[0].index = 1;
        entries[0].processed_duration_ms = 26000;
        if (explicit_paths) {
            entries[0].raw_take_path = raw.string();
            entries[0].processed_take_path = cached.string();
        }
        FakeProcessor processor;
        processor.next_result = {.success = true, .duration_ms = 10000};

        const auto result = ffmpeg::prepare_takes(entries, root / "processed", processor);

        ASSERT_TRUE(result.success);
        ASSERT_EQ(processor.calls, 1);
        ASSERT_EQ(entries[0].processed_duration_ms, int64_t{10000});
        ASSERT_EQ(result.clips.size(), std::size_t{1});
        if (!result.clips.empty())
            ASSERT_EQ(result.clips[0].duration_ms, int64_t{10000});
    }
    fs::remove_all(root);
}

static void test_recovers_missing_duration_from_existing_processed_take() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-cached-duration-test";
    fs::remove_all(root);
    fs::create_directories(root / "processed");
    const auto processed = root / "processed" / "1.wav";
    write_test_wav(processed);
    const auto original_size = fs::file_size(processed);

    for (const int64_t slot_duration : {2000, 4000}) {
        std::vector<core::ProjectEntry> entries(1);
        entries[0].index = 1;
        entries[0].slot_duration_ms = slot_duration;

        ffmpeg::FfmpegProcessor processor;
        const auto result = ffmpeg::prepare_takes(entries, root / "processed", processor);

        ASSERT_TRUE(result.success);
        ASSERT_EQ(entries[0].processed_duration_ms, int64_t{2800});
        ASSERT_EQ(entries[0].status, slot_duration < 2800
            ? core::TakeStatus::overflow : core::TakeStatus::ok);
        ASSERT_EQ(result.clips.size(), std::size_t{1});
        if (!result.clips.empty())
            ASSERT_EQ(result.clips[0].duration_ms, int64_t{2800});
        ASSERT_EQ(fs::file_size(processed), original_size);
    }
    fs::remove_all(root);
}

static void test_rejects_unmeasurable_cached_take() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-invalid-duration-test";
    fs::remove_all(root);
    fs::create_directories(root / "processed");
    const auto processed = root / "processed" / "1.wav";
    std::ofstream(processed) << "not audio";

    std::vector<core::ProjectEntry> entries(1);
    entries[0].index = 1;
    entries[0].processed_take_path = processed.string();
    entries[0].processed_duration_ms = 0;

    ffmpeg::FfmpegProcessor processor;
    const auto result = ffmpeg::prepare_takes(entries, root / "processed", processor);

    ASSERT_TRUE(!result.success);
    ASSERT_TRUE(result.error.find("take 1") != std::string::npos);
    ASSERT_TRUE(result.clips.empty());
    fs::remove_all(root);
}

static void test_timeline_plan_extends_overflowing_slots() {
    const std::vector<ffmpeg::ProcessedClip> clips = {
        {"1.wav", 0,     1, 3374, 3600},
        {"2.wav", 13247, 2, 2337, 1543},
        {"3.wav", 14790, 3, 2713, 2504},
        {"4.wav", 17294, 4, 3745, 4400},
    };

    const auto plan = ffmpeg::build_timeline_plan(clips);

    ASSERT_EQ(plan.holds.size(), std::size_t{2});
    ASSERT_EQ(plan.holds[0].source_time_ms, int64_t{14790});
    ASSERT_EQ(plan.holds[0].duration_ms, int64_t{794});
    ASSERT_EQ(plan.holds[1].source_time_ms, int64_t{17294});
    ASSERT_EQ(plan.holds[1].duration_ms, int64_t{209});
    ASSERT_EQ(plan.clip_start_ms[1], int64_t{13247});
    ASSERT_EQ(plan.clip_start_ms[2], int64_t{15584});
    ASSERT_EQ(plan.clip_start_ms[3], int64_t{18297});
    ASSERT_EQ(plan.extension_ms, int64_t{1003});
}

static void test_imports_takes_by_srt_index() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-take-import-test";
    fs::remove_all(root);
    fs::create_directories(root);
    std::ofstream(root / "3.wav") << "first";
    std::ofstream(root / "7.wav") << "second";

    std::vector<core::ProjectEntry> entries(2);
    entries[0].index = 3;
    entries[1].index = 7;

    const auto error = ffmpeg::import_takes(entries, root);

    ASSERT_TRUE(error.empty());
    ASSERT_EQ(entries[0].raw_take_path, (root / "3.wav").string());
    ASSERT_EQ(entries[1].raw_take_path, (root / "7.wav").string());
    fs::remove_all(root);
}

static void test_mux_command_selects_voiceover_when_source_has_no_audio() {
    const auto command = ffmpeg::build_mux_command(
        "source.mp4", "voiceover.wav", "output.mp4", 12345, false);

    ASSERT_TRUE(command.find("-map 0:v:0") != std::string::npos);
    ASSERT_TRUE(command.find("-map 1:a:0") != std::string::npos);
    ASSERT_TRUE(command.find("-map_metadata 0") != std::string::npos);
    ASSERT_TRUE(command.find("-t 12.345") != std::string::npos);
}

static void test_mux_command_mixes_source_audio_with_narration() {
    const auto command = ffmpeg::build_mux_command(
        "source.mp4", "voiceover.wav", "output.mp4", 12345, true);

    ASSERT_TRUE(command.find("[0:a:0][1:a:0]") != std::string::npos);
    ASSERT_TRUE(command.find("amix=inputs=2:normalize=0") != std::string::npos);
    ASSERT_TRUE(command.find("alimiter=limit=0.95[mixed]") != std::string::npos);
    ASSERT_TRUE(command.find("-map \"[mixed]\"") != std::string::npos);
}

static void test_timeline_extension_holds_video_and_source_audio() {
    const std::vector<ffmpeg::TimelineHold> holds = {
        {14790, 794},
        {17294, 209},
    };

    const auto command = ffmpeg::build_timeline_extension_command(
        "source.mp4", "extended.mp4", holds, true, 30);

    ASSERT_TRUE(command.find("trim=start=0.000:end=14.790") != std::string::npos);
    ASSERT_TRUE(command.find("tpad=stop_mode=clone:stop=24[v0]") != std::string::npos);
    ASSERT_TRUE(command.find("apad=pad_dur=0.794") != std::string::npos);
    ASSERT_TRUE(command.find("tpad=stop_mode=clone:stop=6[v1]") != std::string::npos);
    ASSERT_TRUE(command.find("apad=pad_dur=0.209") != std::string::npos);
    ASSERT_TRUE(command.find("concat=n=3:v=1:a=0[vout]") != std::string::npos);
    ASSERT_TRUE(command.find("concat=n=3:v=0:a=1[aout]") != std::string::npos);
}

static void test_processing_preserves_signal_after_internal_pause() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-processor-pause-test";
    fs::remove_all(root);
    fs::create_directories(root);
    const auto input = root / "input.wav";
    const auto output = root / "output.wav";
    write_test_wav(input);

    ffmpeg::FfmpegProcessor processor;
    const auto result = processor.process_take(input, output, 5000);

    ASSERT_TRUE(result.success);
    ASSERT_TRUE(result.duration_ms > 1400);
    ASSERT_TRUE(result.duration_ms < 2300);
    ASSERT_TRUE(max_sample_in_last_quarter(output) > 1000);
    fs::remove_all(root);
}

static void test_processing_preserves_quiet_word_ending() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-quiet-ending-test";
    fs::remove_all(root);
    fs::create_directories(root);
    std::vector<std::int16_t> samples(22050, 0);
    for (int index = 0; index < 35280; ++index)
        samples.push_back(static_cast<std::int16_t>(4000 * std::sin(index * 0.0626893772)));
    for (int index = 0; index < 15435; ++index)
        samples.push_back(static_cast<std::int16_t>(100 * std::sin(index * 0.0940340658)));
    samples.insert(samples.end(), 22050, 0);
    write_samples_wav(root / "input.wav", samples);

    ffmpeg::FfmpegProcessor processor;
    const auto result = processor.process_take(root / "input.wav", root / "output.wav", 0);
    ASSERT_TRUE(result.success);
    ASSERT_TRUE(result.duration_ms >= 1150);
    ASSERT_TRUE(max_sample_in_last_quarter(root / "output.wav") > 20);
    fs::remove_all(root);
}

static void test_processing_keeps_margin_after_faint_final_sound() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-faint-tail-margin-test";
    fs::remove_all(root);
    fs::create_directories(root);
    std::vector<std::int16_t> samples(22050, 0);
    for (int index = 0; index < 35280; ++index)
        samples.push_back(static_cast<std::int16_t>(4000 * std::sin(index * 0.0626893772)));
    for (int index = 0; index < 882; ++index)
        samples.push_back(static_cast<std::int16_t>(30 * std::sin(index * 0.0940340658)));
    samples.insert(samples.end(), 22050, 0);
    write_samples_wav(root / "input.wav", samples);

    ffmpeg::FfmpegProcessor processor;
    const auto result = processor.process_take(root / "input.wav", root / "output.wav", 0);
    ASSERT_TRUE(result.success);
    const auto audio = read_wav_samples(root / "output.wav");
    ASSERT_TRUE(!audio.empty());
    std::size_t trailing_samples = 0;
    for (auto sample = audio.rbegin(); sample != audio.rend() && std::abs(*sample) <= 5; ++sample)
        ++trailing_samples;
    ASSERT_TRUE(trailing_samples >= 48000 * 75 / 1000);
    ASSERT_TRUE(trailing_samples < 48000 * 250 / 1000);
    fs::remove_all(root);
}

static void test_processing_preserves_short_trailing_word() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-short-tail-word-test";
    fs::remove_all(root);
    fs::create_directories(root);
    // 1.0s tone, 0.20s natural pause, 0.06s short final word (60ms), 0.5s trailing silence
    std::vector<std::int16_t> samples;
    for (int index = 0; index < 44100; ++index)
        samples.push_back(static_cast<std::int16_t>(4000 * std::sin(index * 0.0626893772)));
    for (int index = 0; index < 8820; ++index)
        samples.push_back(0);
    for (int index = 0; index < 2646; ++index)
        samples.push_back(static_cast<std::int16_t>(2000 * std::sin(index * 0.0940340658)));
    for (int index = 0; index < 22050; ++index)
        samples.push_back(0);
    write_samples_wav(root / "input.wav", samples);

    ffmpeg::FfmpegProcessor processor;
    const auto result = processor.process_take(root / "input.wav", root / "output.wav", 0);
    ASSERT_TRUE(result.success);
    // Input speech ends at 1.0s + 0.20s + 0.06s = 1.26s.
    // Plus ~0.20-0.25s preserved silence margins -> final duration should be >= 1.45s.
    ASSERT_TRUE(result.duration_ms >= 1400);
    // Ensure the final short word is present in the tail audio
    ASSERT_TRUE(max_sample_in_last_quarter(root / "output.wav") > 100);
    fs::remove_all(root);
}

static void test_processing_softens_edges_after_optional_tempo() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-edge-fade-test";
    fs::remove_all(root);
    fs::create_directories(root);
    std::vector<std::int16_t> samples;
    for (int index = 0; index < 44100; ++index)
        samples.push_back(static_cast<std::int16_t>(8000 * std::cos(index * 0.0626893772)));
    write_samples_wav(root / "input.wav", samples);

    for (const int64_t slot : {0, 700}) {
        ffmpeg::FfmpegProcessor processor;
        const auto output = root / (std::to_string(slot) + ".wav");
        const auto result = processor.process_take(root / "input.wav", output, slot);
        ASSERT_TRUE(result.success);
        ASSERT_TRUE(result.duration_ms > 900);
        const auto audio = read_wav_samples(output);
        ASSERT_TRUE(!audio.empty());
        if (!audio.empty()) {
            ASSERT_TRUE(std::abs(audio.front()) <= 4);
            ASSERT_TRUE(std::abs(audio.back()) <= 4);
        }
    }
    fs::remove_all(root);
}

static void test_assembler_error_shows_tool_output() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-assembler-error-detail-test";
    fs::remove_all(root);
    fs::create_directories(root);
    std::ofstream(root / "bad.wav") << "not audio";

    std::vector<ffmpeg::ProcessedClip> clips = {
        {.path = (root / "bad.wav").string(), .start_ms = 0, .duration_ms = 1000, .slot_duration_ms = 1000},
    };

    ffmpeg::FfmpegAssembler assembler;
    const auto result = assembler.assemble(clips, 0, "", root / "voiceover.wav", {}, {});

    // The error must show the tool's own words, not just the step name.
    ASSERT_TRUE(!result.success);
    ASSERT_TRUE(result.error.find("voiceover mix failed") != std::string::npos);
    ASSERT_TRUE(result.error.size() > std::string("ffmpeg voiceover mix failed").size());
    fs::remove_all(root);
}

static void test_assembler_handles_empty_video_cleanly() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-assembler-empty-video-test";
    fs::remove_all(root);
    fs::create_directories(root);
    const auto take_path = root / "take1.wav";
    write_test_wav(take_path);

    ffmpeg::FfmpegAssembler assembler;
    std::vector<ffmpeg::ProcessedClip> clips = {
        {.path = take_path.string(), .start_ms = 0, .duration_ms = 1000, .slot_duration_ms = 1000}
    };

    const auto voiceover_path = root / "voiceover.wav";
    auto res_empty = assembler.assemble(clips, 0, "", voiceover_path, root / "output.mp4", {});
    ASSERT_TRUE(res_empty.success);
    ASSERT_TRUE(fs::exists(voiceover_path));

    auto res_nonexistent = assembler.assemble(clips, 0, "nonexistent-video.mp4", voiceover_path, root / "output.mp4", {});
    ASSERT_TRUE(!res_nonexistent.success);
    ASSERT_TRUE(res_nonexistent.error.find("video file not found") != std::string::npos);

    fs::remove_all(root);
}

static void test_assembler_handles_long_filter_command() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / "srt-dubber-long-mix-test";
    fs::remove_all(root);
    const auto takes_dir = root / std::string(100, 'x');
    fs::create_directories(takes_dir);
    const auto take_path = takes_dir / "take.wav";
    write_test_wav(take_path);

    std::vector<ffmpeg::ProcessedClip> clips;
    for (int index = 0; index < 74; ++index) {
        clips.push_back({
            .path = take_path,
            .start_ms = index * 10,
            .index = index + 1,
            .duration_ms = 2800,
            .slot_duration_ms = 2800,
        });
    }

    ffmpeg::FfmpegAssembler assembler;
    const auto result = assembler.assemble(
        clips, 0, {}, root / "voiceover.wav", {}, {});
    if (!result.success)
        std::fprintf(stderr, "Long mix failed: %s\n", result.error.c_str());
    ASSERT_TRUE(result.success);
    ASSERT_TRUE(fs::exists(root / "voiceover.wav"));
    fs::remove_all(root);
}

static void test_assembler_checks_video_at_both_steps() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() / ("srt-dubber-hold-test-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(root);
    const auto quote = [](const fs::path& path) { return "\"" + path.string() + "\""; };
    const auto list = root / "segments.txt";
    {
        std::ofstream out(list);
        for (int i = 0; i < 3; ++i)
            out << "file 'segment" << i << ".mp4'\n";
    }
    const auto source = root / "source.mp4";
    bool ready = true;
    for (int i = 0; i < 3 && ready; ++i) {
        const auto segment = root / ("segment" + std::to_string(i) + ".mp4");
        ready = std::system((std::string("ffmpeg -v error -f lavfi -i testsrc2=s=160x90:r=30 "
            "-t 2 -c:v libx264 -preset ultrafast -chroma_sample_location ") +
            (i == 1 ? "center " : "left ") + quote(segment)).c_str()) == 0;
    }
    ready = ready && std::system(("ffmpeg -v error -f concat -safe 0 -i " + quote(list) +
        " -c copy " + quote(source)).c_str()) == 0;
    ASSERT_TRUE(ready);
    if (!ready) {
        fs::remove_all(root);
        return;
    }

    const auto take = root / "take.wav";
    const auto voice = root / "voice.wav";
    const auto output = root / "output.mp4";
    const auto extended = root / ".timeline-extended.mp4";
    write_test_wav(take);
    ffmpeg::FfmpegAssembler assembler;
    std::vector<ffmpeg::ProcessedClip> clips = {
        {.path = take, .start_ms = 0, .duration_ms = 1500, .slot_duration_ms = 1000},
        {.path = take, .start_ms = 2500, .duration_ms = 1500, .slot_duration_ms = 1000}
    };
    std::vector<ffmpeg::ProcessedClip> fractional_holds;
    for (int i = 0; i < 8; ++i)
        fractional_holds.push_back({.path = take, .start_ms = i * 600,
                                   .duration_ms = 915, .slot_duration_ms = 400});
    auto result = assembler.assemble(fractional_holds, 0, source, voice, output, {});
    if (!result.success) std::fprintf(stderr, "%s\n", result.error.c_str());
    ASSERT_TRUE(result.success);

    // Two hold points between the same pair of source frames leave tpad no frame to clone.
    auto empty_segment = clips;
    empty_segment[0].start_ms = 1;
    empty_segment[1].start_ms = 2;
    result = assembler.assemble(empty_segment, 0, source, voice, output, {});
    ASSERT_TRUE(!result.success);
    ASSERT_TRUE(result.error.find("Timeline extension video does not match the plan") != std::string::npos);
    ASSERT_TRUE(result.error.find("-15 frames") != std::string::npos);
    ASSERT_TRUE(!fs::exists(extended));

    result = assembler.assemble(clips, 0, source, voice, output, [&](int step, int total) {
        if (step != total - 1) return;
        const auto truncated = root / "short.mp4";
        const bool cut = std::system(("ffmpeg -v error -i " + quote(extended) +
            " -t 2 -c copy " + quote(truncated)).c_str()) == 0;
        ASSERT_TRUE(cut);
        if (cut) {
            fs::remove(extended);
            fs::rename(truncated, extended);
        }
    });
    ASSERT_TRUE(!result.success);
    ASSERT_TRUE(result.error.find("Final mux video does not match the plan") != std::string::npos);
    ASSERT_TRUE(!fs::exists(output));
    fs::remove_all(root);
}

int main() {
    test_processes_raw_take_and_updates_entry();
    test_prepares_narration_without_fitting_provisional_slot();
    test_prepare_takes_fails_fast_when_tools_missing();
    test_missing_tool_error_shows_cause_and_proposes_fix();
    test_reuses_existing_processed_take();
    test_reprocesses_cached_audio_after_a_retake();
    test_recovers_missing_duration_from_existing_processed_take();
    test_rejects_unmeasurable_cached_take();
    test_timeline_plan_extends_overflowing_slots();
    test_imports_takes_by_srt_index();
    test_mux_command_selects_voiceover_when_source_has_no_audio();
    test_mux_command_mixes_source_audio_with_narration();
    test_timeline_extension_holds_video_and_source_audio();
    test_processing_preserves_signal_after_internal_pause();
    test_processing_preserves_quiet_word_ending();
    test_processing_keeps_margin_after_faint_final_sound();
    test_processing_preserves_short_trailing_word();
    test_processing_softens_edges_after_optional_tempo();
    test_assembler_error_shows_tool_output();
    test_assembler_handles_empty_video_cleanly();
    test_assembler_handles_long_filter_command();
    test_assembler_checks_video_at_both_steps();

    if (failures == 0) {
        std::printf("All take pipeline tests passed.\n");
        return 0;
    }
    return 1;
}