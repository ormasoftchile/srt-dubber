// MINIAUDIO_IMPLEMENTATION must be defined in exactly ONE translation unit.
#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"

#include "audio/recorder.hpp"

#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <print>
#include <stdexcept>
#include <thread>

// Per-recording diagnostic logging is silent by default because the TUI owns
// the terminal during recording — any stderr write lands directly on the
// alt-screen and produces stray-character artifacts. Set SRT_AUDIO_DEBUG=1
// (or any non-empty value) to re-enable these messages.
static void audio_log(const char* fmt, ...)
{
    static const bool enabled = [] {
        const char* v = std::getenv("SRT_AUDIO_DEBUG");
        return v && *v;
    }();
    if (!enabled) return;
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
}

// ---------------------------------------------------------------------------
// miniaudio data callback – called from the audio thread.
// ---------------------------------------------------------------------------
void AudioRecorder::data_callback(ma_device* device,
                                  void*       /*pOutput*/,
                                  const void* pInput,
                                  unsigned int frameCount)
{
    auto* self = reinterpret_cast<AudioRecorder*>(device->pUserData);
    if (!self || !self->m_recording.load(std::memory_order_relaxed))
        return;
    if (!pInput || frameCount == 0)
        return;

    // Discard early samples while the device (and Bluetooth profile) settles.
    if (!self->m_warmed_up.load(std::memory_order_relaxed)) {
        uint64_t discarded = self->m_warmup_samples_discarded.fetch_add(
            frameCount, std::memory_order_relaxed) + frameCount;
        if (discarded >= kWarmupSamples) {
            self->m_warmed_up.store(true, std::memory_order_release);
            // NOTE: m_start_epoch_ms is reset by set_capture_active(true), not
            // here. Warmup typically finishes during the 3-2-1 countdown; if
            // we started the elapsed clock at warmup-complete, the timer would
            // already read >0 by the time "Go!" fires. The clock must read 0
            // exactly when capture begins.
        }
        return;
    }

    // Only write to the WAV file once capture is active (i.e., after Go!).
    if (!self->m_capture_active.load(std::memory_order_acquire))
        return;

    // Track peak sample for diagnostics.
    const auto* samples = static_cast<const float*>(pInput);
    int32_t peak = self->m_peak_sample.load(std::memory_order_relaxed);
    for (unsigned int i = 0; i < frameCount; ++i) {
        int32_t abs_val = static_cast<int32_t>(std::abs(samples[i]) * 32767.0f);
        if (abs_val > peak) peak = abs_val;
    }
    self->m_peak_sample.store(peak, std::memory_order_relaxed);
    self->m_frames_written.fetch_add(frameCount, std::memory_order_relaxed);

    ma_encoder_write_pcm_frames(self->m_encoder, pInput, frameCount, nullptr);
    if (self->m_tap)
        self->m_tap(samples, frameCount);
}

// ---------------------------------------------------------------------------
// Constructor / Destructor
// ---------------------------------------------------------------------------
AudioRecorder::AudioRecorder(int device_index)
    : m_device_index(device_index)
    , m_device (new ma_device{})
    , m_encoder(new ma_encoder{})
{}

AudioRecorder::~AudioRecorder()
{
    if (m_recording.load())
        stop();

    delete m_device;
    delete m_encoder;
}

void AudioRecorder::set_sample_tap(SampleTap tap)
{
    if (!m_recording.load())
        m_tap = std::move(tap);
}

// ---------------------------------------------------------------------------
// start()
// ---------------------------------------------------------------------------
bool AudioRecorder::start(const std::filesystem::path& output_wav)
{
    if (m_recording.load())
        return false;

    m_last_error.clear();

    // Reset warm-up state for each new recording.
    m_warmed_up.store(false, std::memory_order_relaxed);
    m_warmup_samples_discarded.store(0, std::memory_order_relaxed);
    m_capture_active.store(false, std::memory_order_relaxed);
    m_peak_sample.store(0, std::memory_order_relaxed);
    m_frames_written.store(0, std::memory_order_relaxed);

    // --- encoder ---
    ma_encoder_config enc_cfg = ma_encoder_config_init(
        ma_encoding_format_wav,
        ma_format_f32,
        /*channels=*/1,
        /*sampleRate=*/48000
    );

    const ma_result encoder_result = ma_encoder_init_file(
        output_wav.string().c_str(), &enc_cfg, m_encoder);
    if (encoder_result != MA_SUCCESS) {
        m_last_error = std::string("Could not create the recording file: ")
            + ma_result_description(encoder_result);
        audio_log("[audio] Encoder initialization failed: %s\n",
                  ma_result_description(encoder_result));
        *m_encoder = ma_encoder{};
        return false;
    }

    // --- capture device ---
    ma_device_config dev_cfg = ma_device_config_init(ma_device_type_capture);
    dev_cfg.capture.format   = ma_format_f32;
    dev_cfg.capture.channels = 1;
    dev_cfg.sampleRate        = 48000;
    dev_cfg.dataCallback      = AudioRecorder::data_callback;
    dev_cfg.pUserData         = this;

    // If a specific device index was requested, enumerate to find its ID.
    ma_device_id selected_id{};
    if (m_device_index >= 0) {
        ma_context context;
        if (ma_context_init(nullptr, 0, nullptr, &context) == MA_SUCCESS) {
            ma_device_info* capture_devices = nullptr;
            ma_uint32       capture_count   = 0;
            if (ma_context_get_devices(&context, nullptr, nullptr,
                                       &capture_devices, &capture_count) == MA_SUCCESS
                && (ma_uint32)m_device_index < capture_count)
            {
                selected_id = capture_devices[m_device_index].id;
                dev_cfg.capture.pDeviceID = &selected_id;
            } else {
                audio_log(
                    "[audio] Warning: device index %d not found (%u devices). "
                    "Falling back to default.\n",
                    m_device_index, capture_count);
            }
            ma_context_uninit(&context);
        }
    }

    const ma_result device_result = ma_device_init(nullptr, &dev_cfg, m_device);
    if (device_result != MA_SUCCESS) {
        m_last_error = std::string("Could not open the microphone: ")
            + ma_result_description(device_result);
        audio_log("[audio] Capture device initialization failed: %s\n",
                  ma_result_description(device_result));
        ma_encoder_uninit(m_encoder);
        *m_device = ma_device{};
        *m_encoder = ma_encoder{};
        return false;
    }

    audio_log("[audio] Recording device: %s\n", m_device->capture.name);

    if (m_device->sampleRate != 48000) {
        audio_log(
            "[audio] Warning: device sample rate is %u Hz (requested 48000). "
            "Audio quality may be reduced.\n",
            m_device->sampleRate);
    }

    const ma_result start_result = ma_device_start(m_device);
    if (start_result != MA_SUCCESS) {
        m_last_error = std::string("Could not start the microphone: ")
            + ma_result_description(start_result);
        audio_log("[audio] Capture device start failed: %s\n",
                  ma_result_description(start_result));
        ma_device_uninit(m_device);
        ma_encoder_uninit(m_encoder);
        *m_device = ma_device{};
        *m_encoder = ma_encoder{};
        return false;
    }

    // m_start_epoch_ms is set by the data callback once warm-up completes.
    // Initialise to "now" as a safe fallback (elapsed_ms won't be called
    // before warm-up in normal usage, but guard against it).
    using namespace std::chrono;
    m_start_epoch_ms.store(
        duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count()
    );
    m_recording.store(true, std::memory_order_release);
    return true;
}

// ---------------------------------------------------------------------------
// stop()
// ---------------------------------------------------------------------------
bool AudioRecorder::stop()
{
    if (!m_recording.load(std::memory_order_relaxed))
        return false;

    // Give the audio hardware and OS driver a brief grace period (~300ms) to
    // flush buffered, in-flight speech into data_callback. Without this post-roll,
    // the final syllables spoken immediately before pressing 's' or 'n' are still
    // buffered in the OS / USB / Bluetooth driver and get abruptly truncated.
    if (m_capture_active.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }

    if (!m_recording.exchange(false))
        return false;

    m_capture_active.store(false, std::memory_order_relaxed);

    ma_device_stop(m_device);
    ma_device_uninit(m_device);
    ma_encoder_uninit(m_encoder);

    audio_log("[audio] Stopped. Frames written: %llu, peak sample: %d / 32767\n",
              (unsigned long long)m_frames_written.load(), (int)m_peak_sample.load());

    // Reset objects so they can be reused.
    *m_device  = ma_device{};
    *m_encoder = ma_encoder{};

    return true;
}

// ---------------------------------------------------------------------------
// set_capture_active()
// ---------------------------------------------------------------------------
void AudioRecorder::set_capture_active(bool active)
{
    if (active) {
        // Reset the elapsed-time clock so it reads 0 at the moment capture
        // actually begins (i.e. "Go!"), not at warmup-complete (which usually
        // happens earlier, during the countdown).
        using namespace std::chrono;
        m_start_epoch_ms.store(
            duration_cast<milliseconds>(
                system_clock::now().time_since_epoch()).count(),
            std::memory_order_relaxed);
    }
    m_capture_active.store(active, std::memory_order_release);
}

// ---------------------------------------------------------------------------
// Accessors
// ---------------------------------------------------------------------------
bool AudioRecorder::is_recording() const
{
    return m_recording.load(std::memory_order_acquire);
}

bool AudioRecorder::is_warming_up() const
{
    return is_recording() && !m_warmed_up.load(std::memory_order_relaxed);
}

bool AudioRecorder::has_captured_audio() const
{
    return m_frames_written.load(std::memory_order_relaxed) > 0;
}

int64_t AudioRecorder::elapsed_ms() const
{
    if (!is_recording())
        return 0;

    using namespace std::chrono;
    int64_t now = duration_cast<milliseconds>(
        system_clock::now().time_since_epoch()).count();
    return now - m_start_epoch_ms.load(std::memory_order_relaxed);
}

std::string AudioRecorder::last_error() const
{
    return m_last_error;
}

// ---------------------------------------------------------------------------
// list_devices()
// ---------------------------------------------------------------------------
void AudioRecorder::list_devices()
{
    ma_context context;
    if (ma_context_init(nullptr, 0, nullptr, &context) != MA_SUCCESS) {
        std::println(stderr, "[audio] Failed to initialise audio context.");
        return;
    }

    ma_device_info* capture_devices   = nullptr;
    ma_uint32       capture_count     = 0;
    ma_device_info* playback_devices  = nullptr;
    ma_uint32       playback_count    = 0;

    if (ma_context_get_devices(&context,
                               &playback_devices, &playback_count,
                               &capture_devices,  &capture_count) != MA_SUCCESS)
    {
        std::println(stderr, "[audio] Failed to enumerate devices.");
        ma_context_uninit(&context);
        return;
    }

    std::println(stderr, "[audio] Capture devices ({}):", capture_count);
    for (ma_uint32 i = 0; i < capture_count; ++i) {
        std::println(stderr, "  [{}] {}{}",
                i,
                capture_devices[i].name,
                capture_devices[i].isDefault ? "  (default)" : "");
    }

    ma_context_uninit(&context);
}
