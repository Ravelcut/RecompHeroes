// SPDX-License-Identifier: GPL-3.0-or-later
// Threaded GX: the game thread only appends FIFO bytes to chunks; the thread
// that owns the window (and WebGPU/SDL) parses them through the retail
// frontend + gxcore and presents. The game may run at most one frame ahead.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <pthread.h>
#endif

#include "aurora_backend_private.h"

#include <algorithm>
#include <atomic>
#include <iterator>
#include <chrono>
#include <cstdlib>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

extern "C" void aurora_backend_present_impl(void);

namespace {
// SH_THREAD_PRIO (1 por defecto = por encima de lo normal, 0 = no, 2 = la mas alta): ver render_worker.cpp.
void boost_thread() {
#if defined(_WIN32)
    static const int prio = [] {
        const char* v = std::getenv("SH_THREAD_PRIO");
        const int m = v != nullptr ? std::atoi(v) : 1;
        return m <= 0 ? 0 : m >= 2 ? THREAD_PRIORITY_HIGHEST : THREAD_PRIORITY_ABOVE_NORMAL;
    }();
    if (prio != 0)
        SetThreadPriority(GetCurrentThread(), prio);
#endif
}

// Sleeps until t with sub-millisecond precision: a high-resolution waitable timer on Windows (the system
// waits round to ~1 ms there), sleep_until elsewhere (already precise).
void precise_sleep_until(std::chrono::steady_clock::time_point t) {
#if defined(_WIN32)
    static thread_local HANDLE s_timer =
        CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    const auto left = t - std::chrono::steady_clock::now();
    if (left <= std::chrono::steady_clock::duration::zero())
        return;
    if (s_timer != nullptr) {
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>(std::chrono::duration_cast<std::chrono::nanoseconds>(left).count() / 100);
        if (due.QuadPart < 0 && SetWaitableTimerEx(s_timer, &due, 0, nullptr, nullptr, nullptr, 0)) {
            WaitForSingleObject(s_timer, INFINITE);
            return;
        }
    }
#endif
    std::this_thread::sleep_until(t);
}
}  // namespace

namespace gx_aurora {
namespace {

enum class GxEventType : std::uint8_t { Present, DisplayList, Sync, Fence };

struct GxEvent {
    std::size_t fifo_offset;
    GxEventType type;
    std::size_t data_offset;
    std::size_t data_size;
    std::uint64_t sync_id;
    void (*fence_cb)(std::uint32_t) = nullptr;
    std::int64_t issued_ns = 0;  // Fence: steady_clock time the game issued it (perf.log latency)
    bool early = false;          // Fence completed ahead of its chunk (early_fences)
};

struct GxChunk {
    std::vector<std::uint8_t> fifo;
    std::vector<std::uint8_t> data;
    std::vector<GxEvent> events;
};

// Publish mid-frame once this much FIFO is buffered so parsing overlaps the
// game producing the rest of the frame. Small: RenderWare waits on draw-sync
// tokens (GXSetDrawSync + GXReadDrawSync spin) ~3 times per frame, and each
// wait lasts as long as the render thread needs to parse the unpublished
// backlog. 48 KB: 1.27 ms per wait (3.8 ms/frame of game-thread spinning in
// Seaside Hill); 8 KB: 0.11 ms (0.32 ms/frame), less total CPU too.
constexpr std::size_t kPublishBytes = 8 * 1024;
// SH_GX_PUBLISH_KB overrides the mid-frame publish size (tuning).
const std::size_t g_publish_bytes = [] {
    const char* v = std::getenv("SH_GX_PUBLISH_KB");
    const long kb = v ? std::strtol(v, nullptr, 10) : 0;
    return kb > 0 && kb <= 256 ? static_cast<std::size_t>(kb) * 1024u : kPublishBytes;
}();

std::mutex g_mutex;
std::condition_variable g_ready_cv;   // render thread waits for chunks
std::condition_variable g_space_cv;   // game thread waits for frames/syncs
// Present thread (frame interpolation): woken by each recorded game frame and by its own tick.
std::mutex g_pres_mutex;
std::condition_variable g_pres_cv;
bool g_pres_kick = false;
bool g_pres_stop = false;
std::atomic<bool> g_pres_exited{false};
std::deque<std::unique_ptr<GxChunk>> g_ready;
std::atomic<int> g_backlog{0};  // chunks published and not parsed yet, + 1 while one is parsed
std::vector<std::unique_ptr<GxChunk>> g_free;
std::unique_ptr<GxChunk> g_cur;  // game-thread owned
int g_frames_in_flight = 0;
std::atomic<int> g_game_waiting{0};  // the game thread is inside a present/sync wait
std::atomic<int> g_fences_pending{0};  // fences queued, callback not run yet (the game waits on them)
std::uint64_t g_sync_issued = 0;
std::uint64_t g_sync_done = 0;
bool g_game_done = false;
std::atomic<bool> g_active{false};
std::thread::id g_render_thread;
unsigned long g_render_os_tid = 0;
unsigned long g_present_os_tid = 0;  // SH_PROF ...:present
unsigned long g_game_os_tid = 0;
void (*g_present_callback)() = nullptr;
std::int64_t (*g_retrace_source)() = nullptr;
std::atomic<bool> g_pace_presents{false};  // pace_present on (settings: vsync off)  // steady_clock ns of the game frame's VI retrace
// perf.log: render-thread time split: GX parse+draw (feed), present (aurora end frame + swap).
double g_perf_ms[2] = {};
// perf.log: fences (GXSetDrawSync / GXDrawDone) completed, total and worst issue->done latency.
std::atomic<std::uint32_t> g_fence_count{0};
std::atomic<std::uint64_t> g_fence_total_us{0};
std::atomic<std::uint64_t> g_fence_max_us{0};
// Hang watchdog (runtime): render loop heartbeat and what it is doing (0 waiting, 1 interpolation,
// 2 GX chunk, 3 window events).
std::atomic<std::uint64_t> g_render_beat{0};
std::atomic<int> g_render_phase{0};

std::unique_ptr<GxChunk> take_free_locked() {
    if (!g_free.empty()) {
        auto c = std::move(g_free.back());
        g_free.pop_back();
        return c;
    }
    auto c = std::make_unique<GxChunk>();
    c->fifo.reserve(g_publish_bytes + 4096);
    return c;
}

void publish() {
    std::lock_guard lk(g_mutex);
    g_ready.push_back(std::move(g_cur));
    g_backlog.fetch_add(1, std::memory_order_relaxed);
    g_cur = take_free_locked();
    g_ready_cv.notify_one();
}

// The frontend records at most DOL_GX_RECOMP_MAX_TRACE_EVENTS events per
// flush (excess is dropped silently), so feed it in small pieces.
constexpr std::size_t kFeedPiece = 1024;

void feed_piece(const std::uint8_t* p, std::size_t n);

// 60 FPS without vsync (mailbox, the default): a game frame is presented at a steady point after its
// VI retrace (the console shows a frame at a retrace), not as soon as it is drawn. Mailbox shows a
// frame at the first refresh after it is done; the moment it is done varies by a few milliseconds
// with the game's and the renderer's work, and on a 120-240 Hz display that moved frames across
// refreshes (held 2, 3 or 4 refreshes: a choppy 60, #70). With vsync on, the swap chain's wait
// already ties presents to the display: off. The point is when frames have been ready lately (95th
// percentile of the last 64) plus 1 ms, at most 9 ms (Linux 14) after the retrace; a frame ready later is
// presented at once. Not while interpolating (it has its own clock). The wait ignores the game
// waiting on this thread (it does GXDrawDone right after each frame and then idles until the next
// retrace), but when the game misses a retrace (loading, heavy scenes) pacing pauses for a second:
// holding a busy game slowed it down (a load spike once held every frame ~14 ms for 20 s).
double pace_wait(std::int64_t retrace_ns, std::int64_t now_ns, double* lat_out);

void pace_present(std::int64_t retrace_ns, std::int64_t handed_ns) {
    if (!g_pace_presents.load(std::memory_order_relaxed) || retrace_ns == 0 || interp::active() || g_should_quit)
        return;
    using namespace std::chrono;
    const std::int64_t now_ns = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
    double lat = -1.0;
    const double ready = pace_wait(retrace_ns, now_ns, &lat);
    // SH_PACE_LOG=<from_s> (default 16): pace.log, 20 s of frames (paced or not) with absolute
    // times, to rebuild the refresh rhythm offline for any display rate.
    static const char* s_log = std::getenv("SH_PACE_LOG");
    if (s_log != nullptr) {
        static const std::int64_t s_t0 = now_ns;
        static const double s_from = *s_log != '\0' && std::atof(s_log) > 1.0 ? std::atof(s_log) : 16.0;
        const double t = static_cast<double>(now_ns - s_t0) * 1e-9;
        if (t >= s_from && t < s_from + 20.0) {
            static FILE* f = std::fopen("pace.log", "w");
            const std::int64_t p = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
            if (f != nullptr)
                std::fprintf(f, "r %lld p %lld ready %.3f lat %.3f handed %.3f\n", static_cast<long long>(retrace_ns),
                             static_cast<long long>(p), ready, lat,
                             static_cast<double>(handed_ns - retrace_ns) * 1e-6);
        }
    }
}

void complete_fence(GxEvent& ev);
// Fences queued behind the present being paced: the game waits on them (RenderWare sets a draw-sync
// token right after GXCopyDisp and spins on it) while this thread sleeps until the pacing point, so
// the game stood still 1.3-4.3 ms a frame. A fence only promises that the commands before it have
// read guest memory; when everything before it in the queued chunks just sets registers (NOP, CP,
// direct XF, BP, vertex-cache invalidate: nothing read from guest memory), it is completed now.
// Caller holds g_mutex.
bool fifo_registers_only(const std::vector<std::uint8_t>& f, std::size_t from, std::size_t to) {
    std::size_t i = from;
    while (i < to) {
        const std::uint8_t op = f[i];
        std::size_t len;
        if (op == 0x00u || op == 0x48u)
            len = 1;
        else if (op == 0x08u)
            len = 6;
        else if (op == 0x61u) {
            // BP 0x52: EFB copy. To a texture it writes guest memory; to the XFB (bit 14, the
            // display copy of GXCopyDisp right after the present) it does not.
            if (i + 4 < to && f[i + 1] == 0x52u && (f[i + 3] & 0x40u) == 0u)
                return false;
            len = 5;
        }
        else if (op == 0x10u) {
            if (i + 5 > to)
                return false;
            const std::uint32_t hdr = (std::uint32_t(f[i + 1]) << 24) | (std::uint32_t(f[i + 2]) << 16) |
                                      (std::uint32_t(f[i + 3]) << 8) | std::uint32_t(f[i + 4]);
            len = 5 + ((hdr >> 16) + 1u) * 4u;
        } else
            return false;
        if (i + len > to)
            return false;
        i += len;
    }
    return true;
}
void early_fences_locked() {
    for (auto& cp : g_ready) {
        GxChunk& c = *cp;
        std::size_t pos = 0;
        for (GxEvent& ev : c.events) {
            if (ev.type != GxEventType::Fence || !fifo_registers_only(c.fifo, pos, ev.fifo_offset))
                return;
            pos = ev.fifo_offset;
            if (!ev.early) {
                complete_fence(ev);
                ev.early = true;
            }
        }
        if (!fifo_registers_only(c.fifo, pos, c.fifo.size()))
            return;
    }
}

// Returns when the frame was ready (ms after its retrace); *lat_out = pacing point (-1 unpaced).
double pace_wait(std::int64_t retrace_ns, std::int64_t now_ns, double* lat_out) {
    using namespace std::chrono;
    const double ready = static_cast<double>(now_ns - retrace_ns) * 1e-6;
    static std::int64_t s_last_retrace = 0;
    static int s_pause = 0;  // frames left without pacing
    const std::int64_t gap = retrace_ns - s_last_retrace;
    s_last_retrace = retrace_ns;
    // A missed (or early) retrace: no pacing for a second. (Pausing only 2 frames on a lone miss
    // measured smoother on a loaded PC but felt worse in play: reverted.)
    if (gap > 17500000 || gap < 15800000)
        s_pause = 60;
    if (ready < 0.0 || ready > 33.0)  // no usable retrace (a stall)
        return ready;
    static float s_ready[64] = {};
    static unsigned s_n = 0;
    s_ready[s_n++ & 63u] = static_cast<float>(ready);
    if (s_pause > 0) {
        --s_pause;
        return ready;
    }
    if (s_n < 64u)
        return ready;
    float sorted[64];
    std::copy(std::begin(s_ready), std::end(s_ready), sorted);
    std::nth_element(sorted, sorted + 60, sorted + 64);  // 4th latest of 64
    // Latest pacing point. Linux: 14 ms. Heavy menus (story select: game ~4.5 ms + render ~7 ms after
    // the retrace) are ready 9-14 ms after it, past the 9 ms limit, so they were presented as soon as
    // drawn: 28 of 60 presents a second off the 3-refresh rhythm of a 180 Hz screen (1.6 with 14 ms,
    // 2026-11-30). Windows keeps 9 (verified there). SH_PACE_MAX=<ms> for tests.
    static const double s_max = [] {
        const char* e = std::getenv("SH_PACE_MAX");
#ifdef _WIN32
        return e && *e ? std::atof(e) : 9.0;
#else
        return e && *e ? std::atof(e) : 14.0;
#endif
    }();
    const double s_lat = std::min(static_cast<double>(sorted[60]) + 1.0, s_max);
    if (ready >= s_lat)
        return ready;
    *lat_out = s_lat;
    const auto target = steady_clock::time_point(
        duration_cast<steady_clock::duration>(nanoseconds(retrace_ns + static_cast<std::int64_t>(s_lat * 1e6))));
    static const bool s_early = [] {
        // Off by default: measured no gain (the fence after the present completes early, but the
        // next one has draws before it and still waits; the game's wait falls in its idle time).
        const char* e = std::getenv("SH_EARLY_FENCES");
        return e != nullptr && *e == '1';
    }();
    for (;;) {
        const auto now = steady_clock::now();
        if (now >= target || g_should_quit)
            break;
        const auto left = target - now;
        if (s_early) {
            std::unique_lock lk(g_mutex);
            early_fences_locked();
            if (left > microseconds(1500))  // woken by the next chunk the game publishes
                g_ready_cv.wait_for(lk, left - microseconds(1200));
            else {
                lk.unlock();
                std::this_thread::yield();
            }
        } else if (left > microseconds(1500))
            std::this_thread::sleep_for(left - microseconds(1200));
        else
            std::this_thread::yield();
    }
    return ready;
}

void feed(const std::uint8_t* p, std::size_t n) {
    // SH_INTERP_PUMP_PIECE (0 por defecto = no): con interpolación, un present intermedio también entre trozos del parseo si
    // le toca; 2 = solo en los frames de juego impares (verificación). Apagado desde 2026-12-09: con el FIFO del
    // juego primero solo pintaba el primer present del frame nuevo, dentro del parseo del siguiente: +1,1-1,5 ms
    // de parseo (Seaside Hill a 165, exe release: 4,0-4,4 ms con él, 2,6-3,3 ms sin él) y las vallas del juego
    // esperaban a ese present.
    static const int s_pump = [] {
        const char* v = std::getenv("SH_INTERP_PUMP_PIECE");
        return v != nullptr ? std::atoi(v) : 0;
    }();
    while (n != 0) {
        const std::size_t k = n < kFeedPiece ? n : kFeedPiece;
        feed_piece(p, k);
        p += k;
        n -= k;
        if (s_pump != 0 && n != 0 && !interp::threaded() && (s_pump == 1 || interp::odd_frame()))
            interp::pump();
    }
}

void feed_piece(const std::uint8_t* p, std::size_t n) {
    if (n == 0 || g_shadow_frontend_failed)
        return;
    const std::span<const std::uint8_t> bytes(p, n);
    if (!g_shadow_frontend.write_fifo(bytes) || !g_shadow_frontend.flush(&g_core_sink)) {
        g_shadow_frontend_failed = true;
        std::fprintf(stderr,
                     "[gx-core] frontend rejected FIFO: %s (opcode=0x%02X offset=%llu); consumer=%s\n",
                     g_shadow_frontend.last_error() != nullptr ? g_shadow_frontend.last_error() : "none",
                     static_cast<unsigned>(g_shadow_frontend.last_error_opcode()),
                     static_cast<unsigned long long>(g_shadow_frontend.last_error_offset()),
                     g_core_sink.failure_reason() != nullptr ? g_core_sink.failure_reason() : "none");
    }
}

using PerfClock = std::chrono::steady_clock;
double ms_since(PerfClock::time_point t) { return std::chrono::duration<double, std::milli>(PerfClock::now() - t).count(); }

void complete_fence(GxEvent& ev) {
    g_fences_pending.fetch_sub(1, std::memory_order_relaxed);
    if (ev.fence_cb)
        ev.fence_cb(static_cast<std::uint32_t>(ev.sync_id));
    const auto now = PerfClock::now().time_since_epoch();
    const std::uint64_t us =
        static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count() -
                                   ev.issued_ns) / 1000u;
    g_fence_count.fetch_add(1, std::memory_order_relaxed);
    g_fence_total_us.fetch_add(us, std::memory_order_relaxed);
    std::uint64_t prev = g_fence_max_us.load(std::memory_order_relaxed);
    while (us > prev && !g_fence_max_us.compare_exchange_weak(prev, us, std::memory_order_relaxed)) {
    }
}

void process(GxChunk& c) {
    std::size_t pos = 0;
    for (const GxEvent& ev : c.events) {
        {
            const auto t = PerfClock::now();
            feed(c.fifo.data() + pos, ev.fifo_offset - pos);
            g_perf_ms[0] += ms_since(t);
        }
        pos = ev.fifo_offset;
        switch (ev.type) {
        case GxEventType::Present: {
            pace_present(ev.issued_ns, static_cast<std::int64_t>(ev.sync_id));
            interp::note_retrace(ev.issued_ns);
            const auto t = PerfClock::now();
            aurora_backend_present_impl();
            g_perf_ms[1] += ms_since(t);
            if (g_present_callback)
                g_present_callback();
        }
            {
                std::lock_guard lk(g_mutex);
                --g_frames_in_flight;
            }
            g_space_cv.notify_all();
            break;
        case GxEventType::DisplayList:
            shadow_frontend_call_display_list(c.data.data() + ev.data_offset,
                                              static_cast<u32>(ev.data_size));
            break;
        case GxEventType::Fence:
            if (!ev.early)
                complete_fence(const_cast<GxEvent&>(ev));
            break;
        case GxEventType::Sync:
            {
                std::lock_guard lk(g_mutex);
                g_sync_done = ev.sync_id;
            }
            g_space_cv.notify_all();
            break;
        }
    }
    const auto t = PerfClock::now();
    feed(c.fifo.data() + pos, c.fifo.size() - pos);
    g_perf_ms[0] += ms_since(t);
}

}  // namespace

bool gx_thread_active() { return g_active.load(std::memory_order_relaxed); }

// Frame interpolation draws its in-between frames only while this is false: the game's own
// frames come first (an in-between frame while the game waits slowed the game below 60): present
// and sync waits, and queued fences (GXDrawDone: the game's threads sleep until the callback).
int gx_game_blocked_kind() {
    return (g_game_waiting.load(std::memory_order_relaxed) > 0 ? 1 : 0) |
           (g_fences_pending.load(std::memory_order_relaxed) > 0 ? 2 : 0) |
           (g_backlog.load(std::memory_order_relaxed) > 0 ? 4 : 0);
}

// The game's FIFO first (2026-12-09, Seaside Hill at 165: an in-between frame drawn after each chunk while
// more chunks waited left 7-9 ms of parsing for the frame's fences; the game waited 9-14 ms on them,
// missed its retrace and ran 33 ms frames, 40-55 frames/s). In-between frames only fill idle time.
bool gx_backlog() { return g_backlog.load(std::memory_order_relaxed) > 0; }

bool gx_game_blocked() {
    return g_game_waiting.load(std::memory_order_relaxed) > 0 || g_fences_pending.load(std::memory_order_relaxed) > 0;
}

void gx_thread_write(u64 value, u8 size) {
    std::vector<std::uint8_t>& f = g_cur->fifo;
    std::uint8_t be[8];
    for (unsigned i = 0; i < size; ++i)
        be[i] = static_cast<std::uint8_t>(value >> ((size - 1u - i) * 8u));
    f.insert(f.end(), be, be + size);  // capacity reserved: no zero-fill, no realloc
    if (f.size() >= g_publish_bytes)
        publish();
}

void gx_thread_display_list(const void* data, u32 size) {
    GxChunk& c = *g_cur;
    const std::size_t off = c.data.size();
    c.data.insert(c.data.end(), static_cast<const std::uint8_t*>(data),
                  static_cast<const std::uint8_t*>(data) + size);
    c.events.push_back({c.fifo.size(), GxEventType::DisplayList, off, size, 0});
}

void gx_thread_present() {
    GxEvent ev{g_cur->fifo.size(), GxEventType::Present, 0, 0, 0};
    ev.issued_ns = g_retrace_source != nullptr ? g_retrace_source() : 0;  // Present: its retrace
    // pace.log: when the game handed this frame over (ready - handed = render-thread lag)
    ev.sync_id = static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
    g_cur->events.push_back(ev);
    {
        std::lock_guard lk(g_mutex);
        ++g_frames_in_flight;
    }
    publish();
    // Allow one frame in flight: the game builds frame N+1 while N renders.
    std::unique_lock lk(g_mutex);
    g_game_waiting.fetch_add(1, std::memory_order_relaxed);
    g_space_cv.wait(lk, [] { return g_frames_in_flight <= 1 || g_should_quit; });
    g_game_waiting.fetch_sub(1, std::memory_order_relaxed);
}

void gx_thread_sync() {
    std::uint64_t id;
    {
        std::lock_guard lk(g_mutex);
        id = ++g_sync_issued;
    }
    g_cur->events.push_back({g_cur->fifo.size(), GxEventType::Sync, 0, 0, id});
    publish();
    std::unique_lock lk(g_mutex);
    g_game_waiting.fetch_add(1, std::memory_order_relaxed);
    g_space_cv.wait(lk, [id] { return g_sync_done >= id || g_should_quit; });
    g_game_waiting.fetch_sub(1, std::memory_order_relaxed);
}

void gx_thread_fence(void (*cb)(std::uint32_t), std::uint32_t arg) {
    const std::int64_t ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(PerfClock::now().time_since_epoch()).count();
    g_fences_pending.fetch_add(1, std::memory_order_relaxed);
    g_cur->events.push_back({g_cur->fifo.size(), GxEventType::Fence, 0, 0, arg, cb, ns});
    publish();
}

std::mutex& gfx_mutex() {
    static std::mutex m;
    return m;
}

void present_wake() {
    {
        std::lock_guard lk(g_pres_mutex);
        g_pres_kick = true;
    }
    g_pres_cv.notify_one();
}

namespace {
// Draws the game frames the render thread recorded (first present) and the frames in between, on the
// interpolation clock. Normal priority: parsing (render thread) and the game (both above normal) get the
// CPU first on machines with few cores; the in-between frames take what is left.
void present_main() {
#if defined(_WIN32)
    SetThreadDescription(GetCurrentThread(), L"SH present");
    g_present_os_tid = GetCurrentThreadId();
#endif
    static const int s_precise_us = [] {  // as on the render thread (SH_INTERP_PRECISE)
        const char* v = std::getenv("SH_INTERP_PRECISE");
        return v != nullptr ? std::atoi(v) : 600;
    }();
    unsigned long long last = 0;
    bool idle_due = false;  // the last pass found its tick due and drew nothing (game first, no slot)
    for (;;) {
        const auto now0 = std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point wake;
        {
            std::lock_guard g(gfx_mutex());
            wake = interp::deadline(now0 + std::chrono::milliseconds(50));
        }
        // Due but nothing drawn last time (the game blocked on the render thread, no free frame slot):
        // look again in a moment instead of spinning.
        if (idle_due && wake <= now0)
            wake = now0 + std::chrono::microseconds(250);
        {
            std::unique_lock lk(g_pres_mutex);
            const auto kicked = [] { return g_pres_kick || g_pres_stop; };
            if (s_precise_us > 0 && wake - now0 < std::chrono::milliseconds(50)) {
                g_pres_cv.wait_until(lk, wake - std::chrono::microseconds(s_precise_us), kicked);
                if (!kicked() && std::chrono::steady_clock::now() < wake) {
                    lk.unlock();
                    precise_sleep_until(wake);
                    lk.lock();
                }
            } else {
                g_pres_cv.wait_until(lk, wake, kicked);
            }
            if (g_pres_stop)
                break;
            g_pres_kick = false;
        }
        const auto t = std::chrono::steady_clock::now();
        std::lock_guard g(gfx_mutex());
        interp::pump();
        const unsigned long long n = interp::presents();
        idle_due = n == last && wake <= t;
        last = n;
    }
    g_pres_exited.store(true, std::memory_order_release);
}
}  // namespace

}  // namespace gx_aurora

extern "C" {

void dol_aurora_gx_fence(void (*callback)(unsigned), unsigned arg) {
    if (gx_aurora::gx_thread_active() && std::this_thread::get_id() != gx_aurora::g_render_thread)
        gx_aurora::gx_thread_fence(reinterpret_cast<void (*)(std::uint32_t)>(callback), arg);
    else
        callback(arg);
}

void dol_aurora_set_present_callback(void (*callback)(void)) { gx_aurora::g_present_callback = callback; }
void dol_aurora_set_present_pacing(int on) { gx_aurora::g_pace_presents.store(on != 0, std::memory_order_relaxed); }
void dol_aurora_set_retrace_source(long long (*source)(void)) {
    gx_aurora::g_retrace_source = reinterpret_cast<std::int64_t (*)()>(source);
}

// OS thread id of the render thread (Windows; 0 elsewhere): the hang watchdog walks its stack.
unsigned long dol_aurora_render_tid() { return gx_aurora::g_render_os_tid; }
unsigned long dol_aurora_game_tid() { return gx_aurora::g_game_os_tid; }
unsigned long dol_aurora_present_tid() { return gx_aurora::g_present_os_tid; }

void dol_aurora_render_status(unsigned long long* beat, int* phase) {
    *beat = gx_aurora::g_render_beat.load(std::memory_order_relaxed);
    *phase = gx_aurora::g_render_phase.load(std::memory_order_relaxed);
}

void dol_aurora_fence_perf_take(unsigned* count, double* total_ms, double* max_ms) {
    *count = gx_aurora::g_fence_count.exchange(0, std::memory_order_relaxed);
    *total_ms = static_cast<double>(gx_aurora::g_fence_total_us.exchange(0, std::memory_order_relaxed)) / 1000.0;
    *max_ms = static_cast<double>(gx_aurora::g_fence_max_us.exchange(0, std::memory_order_relaxed)) / 1000.0;
}

void dol_aurora_perf_take(double ms[2]) {
    for (int i = 0; i < 2; ++i) {
        ms[i] = gx_aurora::g_perf_ms[i];
        gx_aurora::g_perf_ms[i] = 0.0;
    }
}

bool dol_aurora_gx_threaded(void) { return gx_aurora::gx_thread_active(); }

void dol_aurora_gx_sync(void) {
    if (gx_aurora::gx_thread_active() && std::this_thread::get_id() != gx_aurora::g_render_thread)
        gx_aurora::gx_thread_sync();
}

int dol_aurora_run_threaded(int (*game_main)(void*), void* user, unsigned stack_size) {
    using namespace gx_aurora;
    g_render_thread = std::this_thread::get_id();
#ifdef _WIN32
    g_render_os_tid = GetCurrentThreadId();
#endif
    boost_thread();
    {
        std::lock_guard lk(g_mutex);
        g_cur = take_free_locked();
    }
    g_active = true;
    int result = 0;
    struct Args {
        int (*fn)(void*);
        void* user;
        int* result;
    } args{game_main, user, &result};
    static constexpr auto kGameThread = [](Args* a) {
#ifdef _WIN32
        g_game_os_tid = GetCurrentThreadId();
#endif
        boost_thread();
        *a->result = a->fn(a->user);
        {
            std::lock_guard lk(g_mutex);
            g_game_done = true;
        }
        g_ready_cv.notify_one();
    };
#ifdef _WIN32
    HANDLE game = CreateThread(
        nullptr, stack_size,
        [](LPVOID p) -> DWORD {
            kGameThread(static_cast<Args*>(p));
            return 0;
        },
        &args, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (game == nullptr) {
        g_active = false;
        return game_main(user);
    }
#else
    pthread_t game;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    if (stack_size != 0)
        pthread_attr_setstacksize(&attr, stack_size);
    const int err = pthread_create(
        &game, &attr,
        [](void* p) -> void* {
            kGameThread(static_cast<Args*>(p));
            return nullptr;
        },
        &args);
    pthread_attr_destroy(&attr);
    if (err != 0) {
        g_active = false;
        return game_main(user);
    }
#endif
    auto last_present = std::chrono::steady_clock::now();
    auto last_poll = last_present;
    // No game frames for a while (loading): keep the window responsive. A load can stream GX
    // chunks without presenting (textures, pipelines), so this is checked after chunks too: before,
    // a long cold-cache stage load left the window unpolled and Windows closed it as hung.
    const auto keep_responsive = [&] {
        const auto now = std::chrono::steady_clock::now();
        if (now - last_present > std::chrono::milliseconds(200) && now - last_poll > std::chrono::milliseconds(200)) {
            g_render_phase.store(3, std::memory_order_relaxed);
            poll_events();
            last_poll = std::chrono::steady_clock::now();
        }
    };
    // SH_PRESENT_THREAD (1 por defecto, 0 = no): los presents de la interpolacion en su propio hilo; este
    // solo parsea (el juego espera a este hilo), asi que mas FPS no lo retrasan.
    static const bool s_present_thread = [] {
        const char* e = std::getenv("SH_PRESENT_THREAD");
        return e == nullptr || *e != '0';
    }();
    std::thread present;
    if (s_present_thread) {
        interp::set_threaded(true);
        g_pres_exited.store(false, std::memory_order_relaxed);
        present = std::thread(present_main);
    }
    const bool pt = s_present_thread;
    for (;;) {
        std::unique_ptr<GxChunk> c;
        g_render_beat.fetch_add(1, std::memory_order_relaxed);
        g_render_phase.store(0, std::memory_order_relaxed);
        {
            std::unique_lock lk(g_mutex);
            const auto now0 = std::chrono::steady_clock::now();
            const auto wake = pt ? now0 + std::chrono::milliseconds(50) : interp::deadline(now0 + std::chrono::milliseconds(50));
            // SH_INTERP_SPIN (µs, 0 por defecto = no): con interpolación, la espera hasta el tick acaba ese tiempo
            // antes y el resto se cede el hilo en bucle (la espera del sistema va a pasos de ~1 ms en Windows).
            // Menos desviación del intervalo en Ocean Palace, pero más CPU y una prueba mala en stage07D (D3D12 a
            // 180: 171 presents/s y el juego a 48); ver PLAN_ALTOS_FPS.md, punto 12.
            static const int s_spin_us = [] {
                const char* v = std::getenv("SH_INTERP_SPIN");
                return v != nullptr ? std::atoi(v) : 0;
            }();
            const auto spin = std::chrono::microseconds(s_spin_us);
            // SH_INTERP_PRECISE (1 por defecto, 0 = no): con interpolación, la espera del sistema va a pasos de
            // ~1 ms en Windows y el tick salía hasta ~1 ms tarde (desviación del intervalo ~0,7 ms a 240). Se espera
            // a la variable de condición hasta 1,5 ms antes del tick y el resto con un temporizador de alta
            // resolución, sin girar (no quita CPU a los demás hilos). Datos de FIFO que lleguen en ese último
            // tramo esperan al tick (como mucho 1,5 ms).
            static const int s_precise_us = [] {  // lead in µs (0 = off)
                const char* v = std::getenv("SH_INTERP_PRECISE");
                return v != nullptr ? std::atoi(v) : 600;
            }();
            if (!pt && s_spin_us <= 0 && s_precise_us > 0 && interp::active() && wake - now0 < std::chrono::milliseconds(50)) {
                const auto kLead = std::chrono::microseconds(s_precise_us);
                g_ready_cv.wait_until(lk, wake - kLead, [] { return !g_ready.empty() || g_game_done; });
                if (g_ready.empty() && !g_game_done && std::chrono::steady_clock::now() < wake) {
                    lk.unlock();
                    precise_sleep_until(wake);
                    lk.lock();
                }
            } else if (!pt && s_spin_us > 0 && interp::active() && wake - now0 < std::chrono::milliseconds(50)) {
                g_ready_cv.wait_until(lk, wake - spin, [] { return !g_ready.empty() || g_game_done; });
                while (g_ready.empty() && !g_game_done && std::chrono::steady_clock::now() < wake) {
                    lk.unlock();
                    std::this_thread::yield();
                    lk.lock();
                }
            } else {
                g_ready_cv.wait_until(lk, wake, [] { return !g_ready.empty() || g_game_done; });
            }
            if (!g_ready.empty()) {
                c = std::move(g_ready.front());
                g_ready.pop_front();
            } else if (g_game_done) {
                break;
            }
        }
        g_render_phase.store(1, std::memory_order_relaxed);
        if (!c && !pt)
            interp::pump();  // frame interpolation: an in-between frame now, if due (game work first)
        if (!c) {
            poll_events_owed();
            keep_responsive();
            if (g_should_quit)
                g_space_cv.notify_all();
            continue;
        }
        bool had_present = false;
        for (const GxEvent& ev : c->events)
            had_present |= ev.type == GxEventType::Present;
        g_render_phase.store(2, std::memory_order_relaxed);
        process(*c);
        g_backlog.fetch_sub(1, std::memory_order_relaxed);  // parsed (counted at publish)
        g_render_phase.store(1, std::memory_order_relaxed);
        if (!pt)
            interp::pump();
        poll_events_owed();
        if (had_present)
            last_present = last_poll = std::chrono::steady_clock::now();  // the present polled
        else
            keep_responsive();
        c->fifo.clear();
        c->data.clear();
        c->events.clear();
        {
            std::lock_guard lk(g_mutex);
            g_free.push_back(std::move(c));
        }
        if (g_should_quit)
            g_space_cv.notify_all();
    }
    if (present.joinable()) {
        {
            std::lock_guard lk(g_pres_mutex);
            g_pres_stop = true;
        }
        g_pres_cv.notify_one();
        while (!g_pres_exited.load(std::memory_order_acquire)) {  // it may wait on a window message
            pump_window_events();
            std::this_thread::sleep_for(std::chrono::microseconds(200));
        }
        present.join();
        interp::set_threaded(false);
    }
#ifdef _WIN32
    WaitForSingleObject(game, INFINITE);
    CloseHandle(game);
#else
    pthread_join(game, nullptr);
#endif
    g_active = false;
    return result;
}

}  // extern "C"
