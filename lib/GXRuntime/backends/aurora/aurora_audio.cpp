// SPDX-License-Identifier: GPL-3.0-or-later
#include "aurora_backend_private.h"
#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_timer.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <atomic>
#include <chrono>
#include <cstdlib>

// SH_AUDIO_LOG=1: audio.log, one line per second: pushes, queue min/max, device starvation
// (bytes the device asked for that were not queued = audible gap / crackle).
namespace {
std::atomic<unsigned long long> g_starveBytes{0}, g_starveEvents{0}, g_pulls{0};
FILE* g_audioLog = nullptr;
void SDLCALL audio_get_cb(void*, SDL_AudioStream*, int additional, int) {
    g_pulls.fetch_add(1, std::memory_order_relaxed);
    if (additional > 0 && gx_aurora::g_audio_playing) {
        g_starveBytes.fetch_add(static_cast<unsigned>(additional), std::memory_order_relaxed);
        g_starveEvents.fetch_add(1, std::memory_order_relaxed);
    }
}
struct AudioStats {
    std::chrono::steady_clock::time_point t0{}, last{}, prev_push{};
    unsigned long long pushes = 0, bytes = 0;
    double max_gap_ms = 0;
    int qmin = 1 << 30, qmax = 0;
} g_as;
void audio_log_tick(int queued, int bytes) {
    static const bool on = std::getenv("SH_AUDIO_LOG") != nullptr;
    if (!on || gx_aurora::g_audio_stream == nullptr)
        return;
    const auto now = std::chrono::steady_clock::now();
    if (g_audioLog == nullptr) {
        g_audioLog = std::fopen("audio.log", "w");
        if (g_audioLog == nullptr)
            return;
        SDL_SetAudioStreamGetCallback(gx_aurora::g_audio_stream, audio_get_cb, nullptr);
        g_as.t0 = g_as.last = now;
    }
    if (g_as.prev_push != std::chrono::steady_clock::time_point{})
        g_as.max_gap_ms = std::max(g_as.max_gap_ms, std::chrono::duration<double, std::milli>(now - g_as.prev_push).count());
    g_as.prev_push = now;
    g_as.pushes++;
    g_as.bytes += static_cast<unsigned>(bytes);
    if (queued < g_as.qmin)
        g_as.qmin = queued;
    if (queued > g_as.qmax)
        g_as.qmax = queued;
    if (now - g_as.last >= std::chrono::seconds(1)) {
        const double t = std::chrono::duration<double>(now - g_as.t0).count();
        const double bps = gx_aurora::g_audio_sample_rate * 4.0 / 1000.0;
        std::fprintf(g_audioLog, "t=%.1f push=%llu gap_ms=%.0f in_ms=%.0f q_ms=%.0f..%.0f pulls=%llu starve=%llu starve_ms=%.1f\n",
                     t, g_as.pushes, g_as.max_gap_ms, g_as.bytes / bps, g_as.qmin / bps, g_as.qmax / bps, g_pulls.exchange(0),
                     g_starveEvents.exchange(0), g_starveBytes.exchange(0) / bps);
        std::fflush(g_audioLog);
        const auto t0 = g_as.t0;
        g_as = AudioStats{};
        g_as.t0 = t0;
        g_as.prev_push = now;
        g_as.last = now;
    }
}
} // namespace

extern "C" {

void aurora_backend_audio_set_sample_rate(u32 sample_rate) {
    if (sample_rate != 48000)
        sample_rate = 32000;
    if (gx_aurora::g_audio_sample_rate == sample_rate)
        return;
    gx_aurora::g_audio_sample_rate = sample_rate;
    if (gx_aurora::g_audio_stream == nullptr)
        return;

    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = static_cast<int>(gx_aurora::g_audio_sample_rate);
    if (!SDL_SetAudioStreamFormat(gx_aurora::g_audio_stream, &spec, nullptr))
        std::fprintf(stderr, "[audio] failed to set input rate %u: %s\n",
                     gx_aurora::g_audio_sample_rate, SDL_GetError());
    else if (gx_aurora::g_audio_queue_log)
        std::fprintf(stderr, "[audio-queue] input-rate=%u\n",
                     gx_aurora::g_audio_sample_rate);
}

unsigned dol_aurora_audio_device(void) {
    return gx_aurora::g_audio_stream != nullptr ? SDL_GetAudioStreamDevice(gx_aurora::g_audio_stream) : 0;
}

void aurora_backend_audio_push(const s16* samples, u32 frames) {
    if (gx_aurora::g_audio_stream == nullptr || samples == nullptr || frames == 0)
        return;
    const int bytes_per_second =
        static_cast<int>(gx_aurora::g_audio_sample_rate) * 2 * static_cast<int>(sizeof(s16));
    const int prebuffer_bytes = bytes_per_second * gx_aurora::g_audio_prebuffer_ms / 1000;
    const int max_queued_bytes = bytes_per_second * gx_aurora::g_audio_max_queue_ms / 1000;
    const int bytes = static_cast<int>(frames * 2u * sizeof(s16));
    gx_aurora::g_audio_push_count++;
    {  // SH_AUDIO_DUMP=<file>: raw s16 stereo PCM as pushed to SDL (crackle diagnostics)
        static FILE* s_dump = std::getenv("SH_AUDIO_DUMP") ? std::fopen(std::getenv("SH_AUDIO_DUMP"), "wb") : nullptr;
        if (s_dump) { std::fwrite(samples, 1, bytes, s_dump); std::fflush(s_dump); }
    }

    int queued = SDL_GetAudioStreamQueued(gx_aurora::g_audio_stream);
    // The DSP makes samples on the real-time clock (DspUpdate); the device runs on its own clock.
    // Dynamic rate control keeps the queue near the middle of [prebuffer, max]: up to 0.5 % faster
    // or slower playback (inaudible), so clock drift never empties or overfills it.
    {
        const int target = (prebuffer_bytes + max_queued_bytes) / 2;
        const int span = std::max(max_queued_bytes - target, 1);
        const float err = std::clamp(static_cast<float>(queued - target) / static_cast<float>(span), -1.f, 1.f);
        const float ratio = 1.f + 0.005f * err;
        static float s_ratio = 1.f;
        if (std::fabs(ratio - s_ratio) > 0.0005f && SDL_SetAudioStreamFrequencyRatio(gx_aurora::g_audio_stream, ratio))
            s_ratio = ratio;
    }
    // Last resort, the queue past its limit anyway (SDL's silent disk/dummy drivers, a stalled
    // device): the block is dropped. The game never waits on audio (waiting here paced the whole
    // game to the device: videos at 10-20 fps).
    if (queued > max_queued_bytes) {
        gx_aurora::g_audio_throttle_count++;
        if (gx_aurora::g_audio_queue_log &&
            (gx_aurora::g_audio_throttle_count <= 8 || (gx_aurora::g_audio_throttle_count % 100) == 0))
            std::fprintf(stderr, "[audio-queue] drop push=%llu drops=%llu queued=%d max=%d\n",
                         gx_aurora::g_audio_push_count, gx_aurora::g_audio_throttle_count, queued,
                         max_queued_bytes);
        return;
    }

    const bool low_queue =
        queued >= 0 && queued < bytes_per_second / 100;
    if (gx_aurora::g_audio_queue_log &&
        (gx_aurora::g_audio_push_count <= 16 || (gx_aurora::g_audio_push_count % 4000) == 0 ||
         (low_queue && gx_aurora::g_audio_push_count - gx_aurora::g_audio_low_log_push >= 4000))) {
        if (low_queue)
            gx_aurora::g_audio_low_log_push = gx_aurora::g_audio_push_count;
        std::fprintf(stderr,
                     "[audio-queue] push=%llu queued_before=%d queued_after=%d "
                     "playing=%u throttles=%llu\n",
                     gx_aurora::g_audio_push_count, queued, queued + bytes,
                     gx_aurora::g_audio_playing ? 1u : 0u, gx_aurora::g_audio_throttle_count);
    }
    audio_log_tick(queued, bytes);
#ifndef _WIN32
    // The device ran (nearly) dry: a slow frame or loading starved it. Playing on from an empty
    // queue keeps it near zero for good (every device pull then comes up short: constant crackle).
    // Pause and refill to the prebuffer level instead (one short gap, then headroom again).
    if (gx_aurora::g_audio_playing && queued >= 0 && queued < bytes_per_second / 250 /* 4 ms */) {
        if (SDL_PauseAudioStreamDevice(gx_aurora::g_audio_stream))
            gx_aurora::g_audio_playing = false;
    }
#endif
    if (!SDL_PutAudioStreamData(gx_aurora::g_audio_stream, samples, bytes))
        std::fprintf(stderr, "[audio] failed to queue samples: %s\n", SDL_GetError());
    else if (!gx_aurora::g_audio_playing && queued + bytes >= prebuffer_bytes) {
        if (SDL_ResumeAudioStreamDevice(gx_aurora::g_audio_stream))
            gx_aurora::g_audio_playing = true;
        else
            std::fprintf(stderr, "[audio] failed to start playback: %s\n", SDL_GetError());
    }
}

} // extern "C"
