#include "speak/segmenter.hpp"

#include <algorithm>
#include <cmath>

namespace speak {

namespace {

constexpr int kFrameMs = 10;

std::vector<double> frame_rms(const Audio& a) {
    const std::size_t frame = static_cast<std::size_t>(a.sample_rate) * kFrameMs / 1000;
    std::vector<double> out;
    if (frame == 0) return out;
    out.reserve(a.samples.size() / frame + 1);
    for (std::size_t i = 0; i + frame <= a.samples.size(); i += frame) {
        double s = 0;
        for (std::size_t k = 0; k < frame; ++k) s += static_cast<double>(a.samples[i + k]) * a.samples[i + k];
        out.push_back(std::sqrt(s / static_cast<double>(frame)));
    }
    return out;
}

// Quietest frame within 10 ms either side of `ms`.
double level_at(const std::vector<double>& rms, int64_t ms) {
    if (rms.empty()) return 0;
    const auto centre = static_cast<std::int64_t>(ms / kFrameMs);
    double best = 1e9;
    for (std::int64_t f = centre - 1; f <= centre + 1; ++f) {
        if (f < 0 || f >= static_cast<std::int64_t>(rms.size())) continue;
        best = std::min(best, rms[static_cast<std::size_t>(f)]);
    }
    return best == 1e9 ? 0.0 : best;
}

double percentile(const std::vector<double>& rms, int64_t from_ms, int64_t to_ms, double q) {
    const auto a = static_cast<std::size_t>(std::max<int64_t>(0, from_ms / kFrameMs));
    const auto b = std::min(rms.size(), static_cast<std::size_t>(std::max<int64_t>(0, to_ms / kFrameMs)));
    if (b <= a) return 0;
    std::vector<double> v(rms.begin() + static_cast<std::ptrdiff_t>(a), rms.begin() + static_cast<std::ptrdiff_t>(b));
    std::sort(v.begin(), v.end());
    return v[static_cast<std::size_t>(q * static_cast<double>(v.size() - 1))];
}

// A cut that lands in speech usually means the recogniser missed or mistimed a word next to it.
// Looks for the nearest pause (at least 60 ms quiet) within [lo, hi] and returns a cut inside it,
// close to the speech that follows. Returns `ms` unchanged when it is already quiet or no pause exists.
int64_t snap_to_pause(const std::vector<double>& rms, int64_t ms, int64_t lo, int64_t hi, double limit) {
    const auto n = static_cast<std::int64_t>(rms.size());
    const auto frame_of = [](int64_t t) { return static_cast<std::int64_t>(t / kFrameMs); };
    const auto quiet = [&](std::int64_t f) { return f >= 0 && f < n && rms[static_cast<std::size_t>(f)] <= limit; };
    if (rms.empty() || level_at(rms, ms) <= limit) return ms;

    constexpr std::int64_t kMinRun = 6;
    const std::int64_t centre = frame_of(ms);
    const std::int64_t flo = std::max<std::int64_t>(0, frame_of(lo));
    const std::int64_t fhi = std::min<std::int64_t>(n - 1, frame_of(hi));

    for (std::int64_t d = 0; d <= std::max(centre - flo, fhi - centre); ++d) {
        for (const std::int64_t f : {centre - d, centre + d}) {
            if (f < flo || f > fhi || !quiet(f)) continue;
            std::int64_t a = f, b = f;
            while (a - 1 >= flo && quiet(a - 1)) --a;
            while (b + 1 <= fhi && quiet(b + 1)) ++b;
            if (b - a + 1 < kMinRun) continue;
            const std::int64_t len = b - a + 1;
            const std::int64_t at = b + 1 - std::min<std::int64_t>(15, len / 2);
            return at * kFrameMs;
        }
    }
    return ms;
}

} // namespace

std::vector<Cut> compute_cuts(std::span<const HeardWord> heard,
                              std::span<const Attempt> attempts,
                              const Audio& audio,
                              const CutOptions& opt)
{
    std::vector<Cut> cuts;
    cuts.reserve(attempts.size());
    const auto rms = frame_rms(audio);
    const int64_t total = audio.duration_ms();
    const double floor_level = percentile(rms, 0, total, 0.05);
    const double global_limit = std::max({percentile(rms, 0, total, 0.9) * opt.speech_ratio,
                                          floor_level * opt.floor_factor, 1e-5});
    constexpr int64_t kLookback = 800;

    for (const auto& a : attempts) {
        Cut c;
        const auto& first = heard[static_cast<std::size_t>(a.first_heard)];
        const auto& last = heard[static_cast<std::size_t>(a.last_heard)];

        int64_t lower = 0;
        if (a.first_heard > 0) lower = heard[static_cast<std::size_t>(a.first_heard) - 1].start_ms + 30;
        c.start_ms = std::max(lower, first.start_ms - opt.pre_roll_ms);
        c.start_ms = std::min(c.start_ms, first.start_ms);
        c.start_ms = snap_to_pause(rms, c.start_ms, std::max(lower, c.start_ms - kLookback),
                                   first.start_ms + 60, global_limit);

        const std::size_t next = static_cast<std::size_t>(a.last_heard) + 1;
        if (next < heard.size() && heard[next].start_ms - last.end_ms <= opt.long_gap_ms) {
            c.end_ms = std::max(last.end_ms, heard[next].start_ms - opt.pre_roll_ms);
            const int64_t end_lower = last.start_ms + 30;
            c.end_ms = snap_to_pause(rms, c.end_ms, std::max(end_lower, c.end_ms - kLookback),
                                     heard[next].start_ms + 60, global_limit);
        } else {
            c.end_ms = last.end_ms + opt.tail_ms;
        }
        c.end_ms = std::clamp<int64_t>(c.end_ms, c.start_ms, total);

        c.limit = std::max({percentile(rms, c.start_ms, c.end_ms, 0.9) * opt.speech_ratio,
                            floor_level * opt.floor_factor, 1e-5});
        c.start_level = level_at(rms, c.start_ms);
        c.end_level = level_at(rms, c.end_ms);
        c.flagged = c.start_level > c.limit || c.end_level > c.limit;
        cuts.push_back(c);
    }
    return cuts;
}

std::vector<float> extract_clip(const Audio& audio, const Cut& cut, const CutOptions& opt) {
    const auto to_sample = [&](int64_t ms) {
        return static_cast<std::int64_t>(ms * audio.sample_rate / 1000);
    };
    std::int64_t a = std::clamp<std::int64_t>(to_sample(cut.start_ms), 0, static_cast<std::int64_t>(audio.samples.size()));
    std::int64_t b = std::clamp<std::int64_t>(to_sample(cut.end_ms), a, static_cast<std::int64_t>(audio.samples.size()));

    // Nudge each edge to the nearest zero crossing within 1 ms.
    const std::int64_t reach = audio.sample_rate / 1000;
    auto snap = [&](std::int64_t i) {
        std::int64_t best = i;
        for (std::int64_t d = 0; d <= reach; ++d) {
            for (const std::int64_t j : {i - d, i + d}) {
                if (j <= 0 || j >= static_cast<std::int64_t>(audio.samples.size())) continue;
                if ((audio.samples[static_cast<std::size_t>(j - 1)] <= 0) != (audio.samples[static_cast<std::size_t>(j)] <= 0))
                    return j;
            }
        }
        return best;
    };
    a = snap(a);
    b = std::max(a, snap(b));

    std::vector<float> out(audio.samples.begin() + a, audio.samples.begin() + b);
    const std::size_t fade = std::min<std::size_t>(static_cast<std::size_t>(opt.fade_ms) * audio.sample_rate / 1000, out.size() / 2);
    for (std::size_t i = 0; i < fade; ++i) {
        const float g = static_cast<float>(i) / static_cast<float>(fade);
        out[i] *= g;
        out[out.size() - 1 - i] *= g;
    }
    return out;
}

} // namespace speak
