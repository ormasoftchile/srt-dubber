// player.cpp — AudioPlayer implementation via miniaudio.
// MINIAUDIO_IMPLEMENTATION is already defined in recorder.cpp; do NOT repeat it here.
#include "miniaudio.h"

#include "audio/player.hpp"

#include <cstring>

// ---------------------------------------------------------------------------
// Internal context – carries both the decoder and back-pointer to AudioPlayer.
// Allocated on the heap in play(); freed in stop().
// ---------------------------------------------------------------------------
struct PlayerContext {
    AudioPlayer* player  {nullptr};
    ma_decoder   decoder {};
    ma_device    device  {};
    // Silence pre-roll: discard output for this many frames while BT hardware
    // stabilises. ~200ms at 48000 Hz.
    static constexpr unsigned int kWarmupFrames = 48000 * 200 / 1000; // 9600
    std::atomic<unsigned int> warmup_remaining {kWarmupFrames};
    // Silence post-roll: output silence for this many frames after decoder EOF
    // so hardware playback buffers (e.g. Bluetooth / OS mixer) finish draining
    // before playback is stopped. ~250ms at 48000 Hz.
    static constexpr unsigned int kPostrollFrames = 48000 * 250 / 1000; // 12000
    std::atomic<unsigned int> postroll_remaining {kPostrollFrames};
    std::atomic<bool>         eof_reached {false};
};

// ---------------------------------------------------------------------------
// miniaudio data callback (playback thread)
// ---------------------------------------------------------------------------
void AudioPlayer::data_callback(ma_device*   device,
                                void*        pOutput,
                                const void*  /*pInput*/,
                                unsigned int frameCount)
{
    auto* ctx = reinterpret_cast<PlayerContext*>(device->pUserData);
    if (!ctx || !ctx->player->m_playing.load(std::memory_order_relaxed))
        return;

    unsigned int bpf = ma_get_bytes_per_frame(
        device->playback.format, device->playback.channels);

    // During warmup, output silence and let the BT device stabilise.
    unsigned int warm = ctx->warmup_remaining.load(std::memory_order_relaxed);
    if (warm > 0) {
        unsigned int silence_frames = (frameCount < warm) ? frameCount : warm;
        std::memset(pOutput, 0, silence_frames * bpf);
        ctx->warmup_remaining.fetch_sub(silence_frames, std::memory_order_relaxed);
        // If warmup consumed all frames, nothing left to fill this callback.
        if (silence_frames == frameCount) return;
        // Partial warmup: fill remainder from decoder.
        frameCount -= silence_frames;
        pOutput = static_cast<uint8_t*>(pOutput) + silence_frames * bpf;
    }

    if (ctx->eof_reached.load(std::memory_order_relaxed)) {
        // EOF reached on earlier callback: drain output buffer with silence.
        std::memset(pOutput, 0, frameCount * bpf);
        unsigned int post = ctx->postroll_remaining.load(std::memory_order_relaxed);
        unsigned int silence_frames = (frameCount < post) ? frameCount : post;
        ctx->postroll_remaining.fetch_sub(silence_frames, std::memory_order_relaxed);
        if (ctx->postroll_remaining.load(std::memory_order_relaxed) == 0) {
            ctx->player->m_playing.store(false, std::memory_order_release);
        }
        return;
    }

    ma_uint64 frames_read = 0;
    ma_result result = ma_decoder_read_pcm_frames(
        &ctx->decoder, pOutput, frameCount, &frames_read);

    if (frames_read < frameCount) {
        // Pad remaining output with silence.
        std::memset(
            static_cast<uint8_t*>(pOutput) + frames_read * bpf,
            0,
            (frameCount - static_cast<unsigned int>(frames_read)) * bpf
        );
    }

    if (result != MA_SUCCESS || frames_read < frameCount) {
        // End of file reached — start draining hardware playback buffer.
        ctx->eof_reached.store(true, std::memory_order_release);
    }
}

// ---------------------------------------------------------------------------
// Constructor / Destructor
// ---------------------------------------------------------------------------
AudioPlayer::AudioPlayer()  = default;
AudioPlayer::~AudioPlayer() { stop(); }

// ---------------------------------------------------------------------------
// play()
// ---------------------------------------------------------------------------
bool AudioPlayer::play(const std::filesystem::path& wav_path)
{
    stop(); // stop any active playback first

    auto* ctx    = new PlayerContext{};
    ctx->player  = this;

    // Open decoder (auto-detects sample rate / channels from WAV header,
    // but we request f32 / mono / 48000 for the recording format).
    ma_decoder_config dec_cfg = ma_decoder_config_init(
        ma_format_f32, 1, 48000);
    if (ma_decoder_init_file(wav_path.string().c_str(), &dec_cfg, &ctx->decoder)
            != MA_SUCCESS) {
        delete ctx;
        return false;
    }

    // Open playback device backed by the decoder.
    ma_device_config dev_cfg  = ma_device_config_init(ma_device_type_playback);
    dev_cfg.playback.format   = ma_format_f32;
    dev_cfg.playback.channels = 1;
    dev_cfg.sampleRate        = 48000;
    dev_cfg.dataCallback      = AudioPlayer::data_callback;
    dev_cfg.pUserData         = ctx;

    if (ma_device_init(nullptr, &dev_cfg, &ctx->device) != MA_SUCCESS) {
        ma_decoder_uninit(&ctx->decoder);
        delete ctx;
        return false;
    }

    if (ma_device_start(&ctx->device) != MA_SUCCESS) {
        ma_device_uninit(&ctx->device);
        ma_decoder_uninit(&ctx->decoder);
        delete ctx;
        return false;
    }

    // Store context as opaque handle (m_device field reused as void* carrier).
    m_device = reinterpret_cast<ma_device*>(ctx);
    m_playing.store(true, std::memory_order_release);
    return true;
}

// ---------------------------------------------------------------------------
// stop()
// ---------------------------------------------------------------------------
bool AudioPlayer::stop()
{
    if (!m_device)
        return false;

    m_playing.store(false, std::memory_order_release);

    auto* ctx = reinterpret_cast<PlayerContext*>(m_device);
    ma_device_stop(&ctx->device);
    ma_device_uninit(&ctx->device);
    ma_decoder_uninit(&ctx->decoder);
    delete ctx;
    m_device = nullptr;
    return true;
}

// ---------------------------------------------------------------------------
bool AudioPlayer::is_playing() const
{
    return m_playing.load(std::memory_order_acquire);
}
