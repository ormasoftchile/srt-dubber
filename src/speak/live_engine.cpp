#include "speak/live_engine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

#include "speech/text.hpp"

namespace speak {

Resampler48to16::Resampler48to16() {
    constexpr int kTaps = 63;
    constexpr double kCut = 7200.0 / 48000.0;   // just under the 8 kHz Nyquist of the output
    const double pi = 3.14159265358979323846;
    taps_.resize(kTaps);
    double sum = 0;
    for (int i = 0; i < kTaps; ++i) {
        const double x = i - (kTaps - 1) / 2.0;
        const double sinc = x == 0 ? 2 * kCut : std::sin(2 * pi * kCut * x) / (pi * x);
        const double hamming = 0.54 - 0.46 * std::cos(2 * pi * i / (kTaps - 1));
        taps_[static_cast<std::size_t>(i)] = static_cast<float>(sinc * hamming);
        sum += sinc * hamming;
    }
    for (auto& t : taps_) t = static_cast<float>(t / sum);
    history_.assign(taps_.size() - 1, 0.0f);
}

void Resampler48to16::process(const float* in, std::size_t count, std::vector<int16_t>& out) {
    std::vector<float> buf;
    buf.reserve(history_.size() + count);
    buf.insert(buf.end(), history_.begin(), history_.end());
    buf.insert(buf.end(), in, in + count);

    const std::size_t taps = taps_.size();
    std::size_t i = 0;
    for (; i + taps <= buf.size(); i += 3) {
        float acc = 0;
        for (std::size_t k = 0; k < taps; ++k) acc += buf[i + k] * taps_[k];
        out.push_back(static_cast<int16_t>(std::clamp(acc, -1.0f, 1.0f) * 32767.0f));
    }
    // Keep the samples the next output still needs.
    history_.assign(buf.begin() + static_cast<std::ptrdiff_t>(i), buf.end());
}

LiveEngine::LiveEngine(std::vector<ScriptClip> clips, std::vector<std::string> grammar)
    : clips_(clips), grammar_(std::move(grammar)), ring_(48000 * 30), follower_(std::move(clips)) {
    shared_.clip_count = follower_.clip_count();
    shared_.takes.assign(static_cast<std::size_t>(shared_.clip_count), 1);
    shared_.completed.assign(static_cast<std::size_t>(shared_.clip_count), false);
}

LiveEngine::~LiveEngine() { stop(); }

bool LiveEngine::start(const speech::VoskPaths& paths, std::string& error) {
    engine_ = speech::VoskEngine::open(paths, error);
    if (engine_) stream_ = engine_->open_stream(grammar_);
    if (!engine_ || !stream_) {
        if (error.empty()) error = "could not start the recogniser";
        std::lock_guard lock(mutex_);
        shared_.error = error;
        return false;
    }
    {
        std::lock_guard lock(mutex_);
        shared_.recognising = true;
    }
    worker_ = std::thread([this] { run(); });
    return true;
}

void LiveEngine::feed(const float* samples, std::size_t count) {
    float peak = 0;
    for (std::size_t i = 0; i < count; ++i) peak = std::max(peak, std::fabs(samples[i]));
    level_.store(peak, std::memory_order_relaxed);
    samples_.fetch_add(count, std::memory_order_relaxed);
    ring_.push(samples, count);
}

void LiveEngine::run() {
    Resampler48to16 resampler;
    std::vector<float> chunk(4800);
    std::vector<int16_t> pcm;

    auto publish = [&](const std::vector<std::string>& words) {
        std::lock_guard lock(mutex_);
        const auto before = shared_.retry_serial;
        shared_.state = follower_.state();
        if (shared_.state.retry) {
            ++shared_.retry_serial;
            shared_.retry_clip = shared_.state.retried_clip;
            shared_.retry_by_sorry = shared_.state.sorry;
        }
        (void)before;
        for (int c = 0; c < shared_.clip_count; ++c) {
            shared_.takes[static_cast<std::size_t>(c)] = follower_.take_of(c);
            shared_.completed[static_cast<std::size_t>(c)] = follower_.clip_completed(c);
        }
        std::string heard;
        for (const auto& w : words) heard += (heard.empty() ? "" : " ") + w;
        shared_.heard = heard;
    };

    while (!stop_.load(std::memory_order_relaxed)) {
        const std::size_t got = ring_.pop(chunk.data(), chunk.size());
        if (got == 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        pcm.clear();
        resampler.process(chunk.data(), got, pcm);
        if (pcm.empty()) continue;

        const auto up = stream_->accept(pcm);
        std::vector<std::string> words;
        if (up.utterance_finished) {
            for (const auto& w : up.words) words.push_back(w.text);
        } else {
            words = speech::match_words(up.partial);
        }
        if (!words.empty()) {
            std::lock_guard lock(mutex_);
            follower_.update(words);
            if (up.utterance_finished) follower_.utterance_finished();
        } else if (up.utterance_finished) {
            std::lock_guard lock(mutex_);
            follower_.utterance_finished();
        }
        publish(words);
    }
}

LiveSnapshot LiveEngine::snapshot() const {
    std::lock_guard lock(mutex_);
    LiveSnapshot s = shared_;
    s.recorded_ms = static_cast<int64_t>(samples_.load(std::memory_order_relaxed)) * 1000 / 48000;
    s.level = level_.load(std::memory_order_relaxed);
    return s;
}

void LiveEngine::stop() {
    stop_.store(true, std::memory_order_relaxed);
    if (worker_.joinable()) worker_.join();
    stream_.reset();
    engine_.reset();
}

} // namespace speak
