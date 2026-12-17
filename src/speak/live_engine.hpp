#pragma once

// Live side of Speak: takes microphone samples, recognises them as they arrive
// and keeps track of where the speaker is in the script.
//
// feed() is called from the audio thread and never blocks (lock-free ring).
// Recognition and following run on a worker thread, so a slow recogniser can
// never interrupt recording. The recording itself is written by AudioRecorder.

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "speak/live_follower.hpp"
#include "speak/ring_buffer.hpp"
#include "speech/vosk.hpp"

namespace speak {

struct LiveSnapshot {
    bool recognising = false;        // the recogniser is running
    std::string error;               // why recognition is unavailable, if it is
    LiveState state;
    int clip_count = 0;
    std::vector<int> takes;          // attempt number per clip
    std::vector<bool> completed;     // provisionally complete per clip
    int64_t recorded_ms = 0;         // audio received so far
    float level = 0;                 // peak of the most recent audio, 0..1
    int retry_serial = 0;            // increases with every detected restart
    int retry_clip = -1;
    bool retry_by_sorry = false;
    std::string heard;               // latest recognised words (for display)
};

class LiveEngine {
public:
    LiveEngine(std::vector<ScriptClip> clips, std::vector<std::string> grammar);
    ~LiveEngine();
    LiveEngine(const LiveEngine&) = delete;
    LiveEngine& operator=(const LiveEngine&) = delete;

    // Loads the recogniser and starts the worker. Returns false (and keeps counting
    // audio) when recognition cannot run; `error` says why.
    bool start(const speech::VoskPaths& paths, std::string& error);

    // Audio thread: 48 kHz mono float. Never blocks.
    void feed(const float* samples, std::size_t count);

    LiveSnapshot snapshot() const;

    // Stops the worker. Safe to call more than once.
    void stop();

private:
    void run();

    std::vector<ScriptClip> clips_;
    std::vector<std::string> grammar_;
    FloatRing ring_;
    std::atomic<uint64_t> samples_{0};
    std::atomic<float> level_{0};
    std::atomic<bool> stop_{false};
    std::thread worker_;

    std::unique_ptr<speech::VoskEngine> engine_;
    std::unique_ptr<speech::VoskStream> stream_;

    mutable std::mutex mutex_;
    LiveFollower follower_;
    LiveSnapshot shared_;
};

// 48 kHz -> 16 kHz signed 16-bit, with a low-pass so speech does not alias.
class Resampler48to16 {
public:
    Resampler48to16();
    void process(const float* in, std::size_t count, std::vector<int16_t>& out);

private:
    std::vector<float> taps_;
    std::vector<float> history_;
};

} // namespace speak
