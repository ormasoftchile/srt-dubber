#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

namespace speak {

struct Audio {
    std::vector<float> samples;   // mono
    int sample_rate = 0;
    int64_t duration_ms() const {
        return sample_rate > 0 ? static_cast<int64_t>(samples.size()) * 1000 / sample_rate : 0;
    }
};

// Reads PCM16/24/32 or float32 WAV of any channel count, down-mixed to mono.
// Returns an empty error string on success.
std::string read_wav(const std::filesystem::path& path, Audio& out);

// Writes 32-bit float mono WAV (the format the recorder produces).
bool write_wav_f32(const std::filesystem::path& path, std::span<const float> samples, int sample_rate);

std::string sha256_file(const std::filesystem::path& path);

} // namespace speak
