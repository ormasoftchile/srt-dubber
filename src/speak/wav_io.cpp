#include "speak/wav_io.hpp"

#include <array>
#include <cstring>
#include <fstream>

namespace speak {

namespace {

std::uint32_t rd32(const unsigned char* p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}
std::uint16_t rd16(const unsigned char* p) { return static_cast<std::uint16_t>(p[0] | (p[1] << 8)); }

} // namespace

std::string read_wav(const std::filesystem::path& path, Audio& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return "cannot open " + path.string();

    unsigned char head[12];
    in.read(reinterpret_cast<char*>(head), 12);
    if (!in || std::memcmp(head, "RIFF", 4) != 0 || std::memcmp(head + 8, "WAVE", 4) != 0)
        return "not a RIFF/WAVE file: " + path.string();

    std::uint16_t format = 0, channels = 0, bits = 0;
    std::uint32_t rate = 0;
    bool have_fmt = false;
    std::vector<unsigned char> data;
    bool have_data = false;

    for (;;) {
        unsigned char ch[8];
        in.read(reinterpret_cast<char*>(ch), 8);
        if (!in) break;
        std::uint32_t size = rd32(ch + 4);
        if (std::memcmp(ch, "fmt ", 4) == 0) {
            std::vector<unsigned char> f(size);
            in.read(reinterpret_cast<char*>(f.data()), size);
            if (size < 16) return "bad fmt chunk";
            format = rd16(f.data());
            channels = rd16(f.data() + 2);
            rate = rd32(f.data() + 4);
            bits = rd16(f.data() + 14);
            if (format == 0xFFFE && size >= 26) format = rd16(f.data() + 24);   // WAVE_FORMAT_EXTENSIBLE
            have_fmt = true;
        } else if (std::memcmp(ch, "data", 4) == 0) {
            // A recording cut short by a crash can carry a zero or oversized length: read to the end.
            const auto here = in.tellg();
            in.seekg(0, std::ios::end);
            const auto avail = static_cast<std::uint64_t>(in.tellg() - here);
            in.seekg(here);
            std::uint64_t n = size;
            if (n == 0 || n > avail) n = avail;
            data.resize(static_cast<std::size_t>(n));
            in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(n));
            have_data = true;
            break;
        } else {
            in.seekg(size + (size & 1), std::ios::cur);
        }
    }
    if (!have_fmt || !have_data) return "WAV file is missing a fmt or data chunk";
    if (channels == 0 || rate == 0) return "WAV file has no channels or sample rate";

    const bool is_float = format == 3 && bits == 32;
    const bool is_pcm = format == 1 && (bits == 16 || bits == 24 || bits == 32);
    if (!is_float && !is_pcm) return "unsupported WAV encoding";

    const std::size_t bytes = bits / 8;
    const std::size_t frame = bytes * channels;
    const std::size_t frames = data.size() / frame;
    out.sample_rate = static_cast<int>(rate);
    out.samples.assign(frames, 0.0f);
    for (std::size_t i = 0; i < frames; ++i) {
        double sum = 0;
        for (std::size_t c = 0; c < channels; ++c) {
            const unsigned char* p = data.data() + i * frame + c * bytes;
            double v;
            if (is_float) {
                float f;
                std::memcpy(&f, p, 4);
                v = f;
            } else if (bits == 16) {
                v = static_cast<std::int16_t>(rd16(p)) / 32768.0;
            } else if (bits == 24) {
                std::int32_t s = (p[0] << 8) | (p[1] << 16) | (static_cast<std::int32_t>(p[2]) << 24);
                v = (s >> 8) / 8388608.0;
            } else {
                v = static_cast<std::int32_t>(rd32(p)) / 2147483648.0;
            }
            sum += v;
        }
        out.samples[i] = static_cast<float>(sum / channels);
    }
    return {};
}

bool write_wav_f32(const std::filesystem::path& path, std::span<const float> samples, int sample_rate) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    const std::uint32_t data_size = static_cast<std::uint32_t>(samples.size() * sizeof(float));
    const std::uint32_t riff = 36 + data_size;
    const std::uint32_t fmt_size = 16, rate = static_cast<std::uint32_t>(sample_rate);
    const std::uint16_t format = 3, channels = 1, bits = 32, align = 4;
    const std::uint32_t byte_rate = rate * align;
    out.write("RIFF", 4);
    out.write(reinterpret_cast<const char*>(&riff), 4);
    out.write("WAVEfmt ", 8);
    out.write(reinterpret_cast<const char*>(&fmt_size), 4);
    out.write(reinterpret_cast<const char*>(&format), 2);
    out.write(reinterpret_cast<const char*>(&channels), 2);
    out.write(reinterpret_cast<const char*>(&rate), 4);
    out.write(reinterpret_cast<const char*>(&byte_rate), 4);
    out.write(reinterpret_cast<const char*>(&align), 2);
    out.write(reinterpret_cast<const char*>(&bits), 2);
    out.write("data", 4);
    out.write(reinterpret_cast<const char*>(&data_size), 4);
    out.write(reinterpret_cast<const char*>(samples.data()), data_size);
    return static_cast<bool>(out);
}

// --- SHA-256 (FIPS 180-4) -------------------------------------------------

namespace {

constexpr std::array<std::uint32_t, 64> K = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

void block(std::array<std::uint32_t, 8>& h, const unsigned char* p) {
    std::array<std::uint32_t, 64> w{};
    for (int i = 0; i < 16; ++i)
        w[i] = (static_cast<std::uint32_t>(p[4 * i]) << 24) | (p[4 * i + 1] << 16) | (p[4 * i + 2] << 8) | p[4 * i + 3];
    for (int i = 16; i < 64; ++i) {
        const auto s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const auto s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    auto a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
    for (int i = 0; i < 64; ++i) {
        const auto S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        const auto ch = (e & f) ^ (~e & g);
        const auto t1 = hh + S1 + ch + K[i] + w[i];
        const auto S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        const auto maj = (a & b) ^ (a & c) ^ (b & c);
        const auto t2 = S0 + maj;
        hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
}

} // namespace

std::string sha256_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {};
    std::array<std::uint32_t, 8> h = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                      0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::array<unsigned char, 64> buf{};
    std::uint64_t total = 0;
    std::size_t fill = 0;
    std::vector<char> chunk(1 << 16);
    while (in) {
        in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
        const auto got = static_cast<std::size_t>(in.gcount());
        total += got;
        for (std::size_t i = 0; i < got; ++i) {
            buf[fill++] = static_cast<unsigned char>(chunk[i]);
            if (fill == 64) { block(h, buf.data()); fill = 0; }
        }
    }
    buf[fill++] = 0x80;
    if (fill > 56) {
        std::fill(buf.begin() + fill, buf.end(), 0);
        block(h, buf.data());
        fill = 0;
    }
    std::fill(buf.begin() + fill, buf.begin() + 56, 0);
    const std::uint64_t bits = total * 8;
    for (int i = 0; i < 8; ++i) buf[56 + i] = static_cast<unsigned char>(bits >> (56 - 8 * i));
    block(h, buf.data());

    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    for (auto v : h)
        for (int s = 28; s >= 0; s -= 4) out += hex[(v >> s) & 0xF];
    return out;
}

} // namespace speak
