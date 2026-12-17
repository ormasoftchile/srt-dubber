#pragma once
#include <filesystem>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

// Forward-declare ma types to avoid pulling the heavy header into every TU.
struct ma_device;
struct ma_encoder;

class AudioRecorder {
public:
    // Receives every captured chunk (48 kHz mono float) once capture is active.
    // Runs on the audio thread: it must not block or allocate.
    using SampleTap = std::function<void(const float*, std::size_t)>;

    explicit AudioRecorder(int device_index = -1);
    ~AudioRecorder();

    // Set before start(). An empty function removes the tap.
    void set_sample_tap(SampleTap tap);

    // Begin capturing audio and writing to output_wav (32-bit float, mono, 48000 Hz).
    bool start(const std::filesystem::path& output_wav);

    // Stop capturing and flush the WAV file. Safe to call from any thread.
    bool stop();

    // Enable/disable writing captured samples to the WAV file. Call with
    // true after the countdown completes ("Go!") so no pre-speech silence
    // is written. Automatically reset to false on stop().
    void set_capture_active(bool active);

    bool    is_recording()  const;
    // True during the initial discard window after start(). Only meaningful
    // while is_recording() is true.
    bool    is_warming_up() const;
    bool    has_captured_audio() const;
    int64_t elapsed_ms()    const;
    std::string last_error() const;

    // Print available capture devices to stderr and return.
    static void list_devices();

private:
    // Samples to discard after device start to let the device settle before
    // writing audio. 500 ms at 48000 Hz is enough to mask the typical pop /
    // brief silence at the start of capture on built-in mics. 48000 Hz is used
    // to match the native professional-audio workflow and avoid 44.1 kHz
    // conversion. Bluetooth
    // headsets may need longer; the recording flow already overlaps device
    // init with the 3-2-1 countdown, and the countdown holds on "1" until
    // is_warming_up() returns false, so a longer per-device delay is absorbed
    // by the countdown rather than appearing as post-Go! latency.
    static constexpr unsigned int kWarmupSamples = 48000 / 2;

    int         m_device_index {-1};
    SampleTap   m_tap;

    // miniaudio objects stored on the heap to keep the header include-free.
    ma_device*  m_device  {nullptr};
    ma_encoder* m_encoder {nullptr};

    std::atomic<bool>     m_recording              {false};
    std::atomic<bool>     m_capture_active          {false};
    std::atomic<int64_t>  m_start_epoch_ms          {0};
    std::atomic<bool>     m_warmed_up               {false};
    std::atomic<uint64_t> m_warmup_samples_discarded {0};
    std::atomic<int32_t>  m_peak_sample              {0};
    std::atomic<uint64_t> m_frames_written           {0};
    std::string           m_last_error;

    // Called by miniaudio on each captured chunk.
    static void data_callback(ma_device*, void*, const void*, unsigned int);
};
