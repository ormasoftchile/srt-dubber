#pragma once

// Single-producer single-consumer float ring buffer. The audio thread pushes,
// one worker thread pops; neither side locks or allocates, so a slow
// recogniser can never stall recording.

#include <atomic>
#include <cstddef>
#include <vector>

namespace speak {

class FloatRing {
public:
    explicit FloatRing(std::size_t capacity) : buf_(capacity + 1) {}

    // Returns the number of samples stored; anything that does not fit is dropped.
    std::size_t push(const float* data, std::size_t n) {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        const std::size_t free = (tail + buf_.size() - head - 1) % buf_.size();
        n = n < free ? n : free;
        for (std::size_t i = 0; i < n; ++i) buf_[(head + i) % buf_.size()] = data[i];
        head_.store((head + n) % buf_.size(), std::memory_order_release);
        return n;
    }

    // Copies up to `max` samples into `out`; returns how many.
    std::size_t pop(float* out, std::size_t max) {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        const std::size_t head = head_.load(std::memory_order_acquire);
        const std::size_t avail = (head + buf_.size() - tail) % buf_.size();
        const std::size_t n = avail < max ? avail : max;
        for (std::size_t i = 0; i < n; ++i) out[i] = buf_[(tail + i) % buf_.size()];
        tail_.store((tail + n) % buf_.size(), std::memory_order_release);
        return n;
    }

    std::size_t size() const {
        const std::size_t tail = tail_.load(std::memory_order_acquire);
        const std::size_t head = head_.load(std::memory_order_acquire);
        return (head + buf_.size() - tail) % buf_.size();
    }

private:
    std::vector<float> buf_;
    std::atomic<std::size_t> head_{0};
    std::atomic<std::size_t> tail_{0};
};

} // namespace speak
