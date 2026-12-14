// Native movie player: the game's movie object (movieD REL 17) driven by movie::Source (FFmpeg) instead
// of CRI Sofdec. config/recomp.ini [wrap]: fn_17_4EC (create, 0x904005E8), fn_17_21C (per tick, 0x90400318).
// The game keeps its own flow: 007B4 init, 008E0 teardown, subtitles and music from M+0x94.
// Design and RE: docs/re/movie_native.md.
// SH_MOVIE_NATIVE=0: Sofdec. SH_MOVIE_LOG=1: log.
#include "runtime.h"
#include "movie_source.h"
#include "gxruntime/aurora_backend.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <thread>
#include <mutex>
#include <deque>
#include <condition_variable>
#include <chrono>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

PPC_EXTERN_FUNC(sub_904005E8_orig);
PPC_EXTERN_FUNC(sub_90400318_orig);
PPC_EXTERN_FUNC(sub_801A19D4);  // RwRasterCreate(w, h, depth, flags)
PPC_EXTERN_FUNC(sub_801A4874);  // RwTextureCreate(raster)
PPC_EXTERN_FUNC(sub_801A1AC8);  // RwRasterLock(raster, level, mode)
PPC_EXTERN_FUNC(sub_801A16A0);  // RwRasterUnlock(raster)

namespace sh {
namespace {

bool Logging() {
    static const bool on = std::getenv("SH_MOVIE_LOG") != nullptr;
    return on;
}
bool NativeOn() {
    static const bool on = [] {
        const char* e = std::getenv("SH_MOVIE_NATIVE");
        return (e == nullptr || std::strcmp(e, "0") != 0) && movie::Available();
    }();
    return on;
}

// Movie object (M) fields, as 005E8 / 00318 use them.
constexpr uint32_t kTexture = 0x00, kRaster = 0x04, kH = 0x1C, kWorkSize = 0x5C, kWork = 0x58;
constexpr uint32_t kStat = 0x70, kFrame = 0x74, kFrameIndex = 0x94, kWork2 = 0xC0, kName = 0xC4;
constexpr uint32_t kAllocator = 0x8042C9A4u;  // *: game heap object; +0x134 alloc(size, obj)

// Raster limit while the game's own RW texture shows the frame (phase 1): bigger videos are scaled.
constexpr int kMaxW = 1024, kMaxH = 512;

// Native H handle (in game memory, so the game's vtable calls reach us): H+0 vtable, H+8 state.
constexpr uint32_t kBlock = 0x80, kVtable = 0x40;
enum : uint32_t { kStop = 0, kStart = 1, kPlay = 2, kEnd = 3, kError = 4 };
constexpr uint32_t kFuncBase = 0x81FFF000u;  // addresses of the native vtable functions

// A converted frame ready to show (GX RGBA8 tiles of the used area: rows of w/4 blocks, w2/4 apart).
struct Frame {
    std::vector<uint8_t> tiles;
    double time = 0.0;
    int64_t index = 0;
};

// Decoding, conversion and audio run on the player's own thread; the game's tick only takes the frame
// whose time has come and copies it into the raster.
struct Player {
    movie::Source src;
    uint32_t m = 0, h = 0;
    int w = 0, hgt = 0, w2 = 0, h2 = 0;  // frame shown, raster
    int64_t shown = -1;                    // index of the frame on screen
    // Shared with the thread (mu)
    std::mutex mu;
    std::condition_variable cv;
    std::deque<Frame> ready, pool;
    bool quit = false;
    std::atomic<bool> video_done{false}, flushed{false}, paused{false};
    std::atomic<uint64_t> pushed{0};  // audio frames given to SDL
    std::atomic<int64_t> decoded{0};
    double last_time = 0.0;  // thread: last frame's time
    std::thread worker;
    // Audio
    SDL_AudioStream* stream = nullptr;
    int rate = 0, channels = 0;
    std::vector<int16_t> pcm;  // thread
    int volume = 0;            // 0.1 dB
    uint64_t audio_end_ns = 0;
    double audio_end_clock = 0.0;
    std::atomic<double> end_time{0.0};
    std::atomic<double> clock_val{0.0};
    std::atomic<uint64_t> clock_at{0};
    std::atomic<bool> clock_moving{false};  // the reading changed since the previous one
    std::atomic<bool> audio_drained{false};
    // Clock without audio
    uint64_t t0 = 0, paused_at = 0, paused_total = 0;
    int late_ticks = 0, cost_n = 0;
    double cost_sum = 0.0, cost_max = 0.0;
    ~Player() {
        {
            std::lock_guard<std::mutex> l(mu);
            quit = true;
        }
        cv.notify_all();
        if (worker.joinable())
            worker.join();
        if (stream != nullptr)
            SDL_DestroyAudioStream(stream);
    }
};
std::unordered_map<uint32_t, std::unique_ptr<Player>> g_players;  // by M
std::unordered_map<uint32_t, uint32_t> g_by_h;                     // H -> M

Player* ByH(uint32_t h) {
    auto it = g_by_h.find(h);
    if (it == g_by_h.end())
        return nullptr;
    auto p = g_players.find(it->second);
    return p == g_players.end() ? nullptr : p->second.get();
}

int Pow2(int v) {
    int p = 1;
    while (p < v)
        p <<= 1;
    return p;
}

float Gain(const Player& p) {
    static const bool mute = std::getenv("SH_MUTE") != nullptr;
    if (mute || p.volume <= -960)
        return 0.0f;
    return float(g_settings.volume) / 100.0f * std::pow(10.0f, float(p.volume) / 200.0f);
}

uint64_t NowNs() { return SDL_GetTicksNS(); }

// Own logical device on the default output (the game's stream owns its device; SDL mixes both).
SDL_AudioDeviceID AudioDevice() {
    static SDL_AudioDeviceID dev = 0;
    static bool tried = false;
    if (!tried && dol_aurora_audio_device() != 0) {
        tried = true;
        dev = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
        if (dev == 0)
            Log("video: sin dispositivo de audio: %s", SDL_GetError());
    }
    return dev;
}

// Audio clock as SDL reports it (thread: every loop, <= 4 ms apart).
double AudioClock(Player& p) {
    const int queued = SDL_GetAudioStreamQueued(p.stream);
    const uint64_t q = queued > 0 ? uint64_t(queued) / (2u * uint64_t(p.channels)) : 0;
    const uint64_t pushed = p.pushed.load();
    double c = pushed > q ? double(pushed - q) / p.rate : 0.0;
    // Audio over (shorter than the video by a few frames): the clock goes on in real time.
    if (p.flushed && queued <= 0) {
        if (p.audio_end_ns == 0) {
            p.audio_end_ns = NowNs();
            p.audio_end_clock = c;
        }
        c = p.audio_end_clock + double(NowNs() - p.audio_end_ns) * 1e-9;
    }
    return c;
}

// Seconds of the movie the player has heard (or, without audio, seen). Game thread: no SDL call, the
// thread's last reading moved on by the time since (while it plays).
double Clock(Player& p) {
    if (p.stream != nullptr) {
        const uint64_t at = p.clock_at.load(std::memory_order_acquire);
        const double c = p.clock_val.load(std::memory_order_relaxed);
        if (at == 0 || p.paused || !p.clock_moving)
            return c;
        return c + std::min(double(NowNs() - at) * 1e-9, 0.05);
    }
    const uint64_t now = p.paused ? p.paused_at : NowNs();
    return double(now - p.t0 - p.paused_total) * 1e-9;
}

// YUV 4:2:0 (BT.601, limited range) to GX RGBA8 tiles: 4x4 blocks of 64 bytes, A R x16 then G B x16.
// Only the used area: block rows of w/4 blocks (bytes w*16 per block row).
void ToTiles(const movie::VideoFrame& f, const Player& p, uint8_t* out) {
    const int w = p.w, h = p.hgt;
    const size_t row_bytes = size_t(w / 4) * 64;
    const int32_t sx_step = int32_t((int64_t(f.width) << 16) / w), sy_step = int32_t((int64_t(f.height) << 16) / h);
    for (int y = 0; y < h; y++) {
        const int sy = int((int64_t(y) * sy_step) >> 16);
        const uint8_t* yr = f.y + size_t(sy) * f.y_stride;
        const uint8_t* ur = f.cb + size_t(sy / 2) * f.c_stride;
        const uint8_t* vr = f.cr + size_t(sy / 2) * f.c_stride;
        uint8_t* row = out + size_t(y / 4) * row_bytes + (y & 3) * 8;
        for (int x = 0; x < w; x++) {
            const int sx = int((int64_t(x) * sx_step) >> 16);
            const int c = 298 * (int(yr[sx]) - 16);
            const int d = int(ur[sx / 2]) - 128, e = int(vr[sx / 2]) - 128;
            const int r = std::clamp((c + 409 * e + 128) >> 8, 0, 255);
            const int g = std::clamp((c - 100 * d - 208 * e + 128) >> 8, 0, 255);
            const int b = std::clamp((c + 516 * d + 128) >> 8, 0, 255);
            uint8_t* t = row + size_t(x / 4) * 64 + (x & 3) * 2;
            t[0] = 0xFF;
            t[1] = uint8_t(r);
            t[32] = uint8_t(g);
            t[33] = uint8_t(b);
        }
    }
}

// The player's thread: audio ~250 ms ahead in SDL, up to 3 frames converted ahead.
void Worker(Player* pp) {
    Player& p = *pp;
    const size_t bytes = size_t(p.w / 4) * 64 * size_t((p.hgt + 3) / 4);
    for (;;) {
        bool work = false;
        if (p.stream != nullptr && !p.paused && !p.flushed) {
            const int queued = SDL_GetAudioStreamQueued(p.stream);
            const int want = p.rate / 4 * 2 * p.channels;
            if (queued < want) {
                const size_t frames = size_t(want - std::max(queued, 0)) / (2u * p.channels);
                p.src.FillAudio(frames);
                p.pcm.resize(frames * p.channels);
                const size_t got = p.src.TakeAudio(p.pcm.data(), frames);
                if (got > 0) {
                    SDL_PutAudioStreamData(p.stream, p.pcm.data(), int(got * 2 * p.channels));
                    p.pushed += got;
                    work = true;
                } else if (p.src.InputEnded() && p.src.AudioQueued() == 0) {
                    SDL_FlushAudioStream(p.stream);  // the resampler's last samples
                    p.flushed = true;
                }
            }
        }
        if (p.stream != nullptr) {
            const double c = AudioClock(p);
            p.clock_moving = c != p.clock_val.load();
            p.clock_val = c;
            p.clock_at.store(NowNs(), std::memory_order_release);
            p.audio_drained = p.flushed && SDL_GetAudioStreamQueued(p.stream) <= 0;
        }
        Frame fr;
        bool room = false;
        {
            std::lock_guard<std::mutex> l(p.mu);
            if (p.quit)
                return;
            if (!p.video_done && p.ready.size() < 3) {
                room = true;
                if (!p.pool.empty()) {
                    fr = std::move(p.pool.front());
                    p.pool.pop_front();
                }
            }
        }
        if (room) {
            movie::VideoFrame f;
            if (p.src.NextVideo(f)) {
                fr.tiles.resize(bytes);
                ToTiles(f, p, fr.tiles.data());
                fr.time = f.time;
                fr.index = p.decoded++;
                p.last_time = f.time;
                std::lock_guard<std::mutex> l(p.mu);
                p.ready.push_back(std::move(fr));
            } else {
                p.end_time = p.last_time;
                p.video_done = true;
            }
            work = true;
        }
        if (!work) {
            std::unique_lock<std::mutex> l(p.mu);
            p.cv.wait_for(l, std::chrono::milliseconds(4));
        }
    }
}

uint32_t Alloc(PPCContext& ctx, uint8_t* base, uint32_t size) {
    const uint32_t obj = Read32(kAllocator);
    ctx.r[3] = size;
    ctx.r[4] = obj;
    CallGuest(ctx, Read32(obj + 0x134));
    return ctx.r[3];
}

// ---- Native vtable (r3 = H) ----
void VtDestroy(PPCContext& ctx, uint8_t*) {
    const uint32_t h = ctx.r[3];
    auto it = g_by_h.find(h);
    if (it != g_by_h.end()) {
        if (Logging())
            Log("video: fin %s", g_players.count(it->second) ? "nativo" : "?");
        g_players.erase(it->second);
        g_by_h.erase(it);
    }
}
void VtStart(PPCContext& ctx, uint8_t*) { Write32(ctx.r[3] + 8, kPlay); }
void VtStop(PPCContext& ctx, uint8_t*) {
    Write32(ctx.r[3] + 8, kStop);
    if (Player* p = ByH(ctx.r[3]); p != nullptr && p->stream != nullptr)
        SDL_ClearAudioStream(p->stream);
}
void VtStat(PPCContext& ctx, uint8_t*) { ctx.r[3] = Read32(ctx.r[3] + 8); }
void VtTime(PPCContext& ctx, uint8_t*) {  // (H, int* count, int* scale)
    Player* p = ByH(ctx.r[3]);
    const double t = p != nullptr ? Clock(*p) : 0.0;
    if (ctx.r[4] != 0)
        Write32(ctx.r[4], uint32_t(int64_t(t * 29970.0)));
    if (ctx.r[5] != 0)
        Write32(ctx.r[5], 29970u);
}
void VtPause(PPCContext& ctx, uint8_t*) {  // (H, on)
    Player* p = ByH(ctx.r[3]);
    const bool on = ctx.r[4] != 0;
    if (p == nullptr || p->paused.load() == on)
        return;
    p->paused = on;
    if (p->stream != nullptr) {
        if (on)
            SDL_UnbindAudioStream(p->stream);
        else
            SDL_BindAudioStream(AudioDevice(), p->stream);
    } else if (on) {
        p->paused_at = NowNs();
    } else {
        p->paused_total += NowNs() - p->paused_at;
    }
}
void VtVolume(PPCContext& ctx, uint8_t*) {  // (H, int vol): 0.1 dB
    if (Player* p = ByH(ctx.r[3])) {
        p->volume = int32_t(ctx.r[4]);
        if (p->stream != nullptr)
            SDL_SetAudioStreamGain(p->stream, Gain(*p));
    }
}
void VtNop(PPCContext& ctx, uint8_t*) { ctx.r[3] = 0; }

void RegisterVtable() {
    static bool done = false;
    if (done)
        return;
    done = true;
    PPCFunc* funcs[] = {VtDestroy, VtStart, VtStop, VtStat, VtTime, VtPause, VtVolume, VtNop};
    for (uint32_t i = 0; i < 8; i++)
        RegisterNativeFunc(kFuncBase + i * 4, funcs[i]);
}

std::string GuestString(uint32_t ea, size_t max) {
    std::string s;
    for (size_t i = 0; i < max; i++) {
        const uint8_t* c = GuestPtr(ea + uint32_t(i));
        if (c == nullptr || *c == 0)
            break;
        s += char(*c);
    }
    return s;
}

// Copies a frame to the game's raster (used area only), and its description to M+74 (the 0x4C bytes
// 00318 copies; F+20 = frame index: subtitles and music).
void Present(PPCContext& ctx, uint8_t* base, Player& p, uint32_t m, const Frame& fr) {
    uint32_t raster = Read32(m + kRaster);
    const size_t full = size_t(p.w2) * p.h2 * 4;
    if (raster == 0) {
        ctx.r[3] = uint32_t(p.w2);
        ctx.r[4] = uint32_t(p.h2);
        ctx.r[5] = 0x20;
        ctx.r[6] = 4;
        sub_801A19D4(ctx, base);
        raster = ctx.r[3];
        Write32(m + kRaster, raster);
        if (raster == 0)
            return;
        sub_801A4874(ctx, base);
        Write32(m + kTexture, ctx.r[3]);
        ctx.r[3] = raster;
        ctx.r[4] = 0;
        ctx.r[5] = 9;
        sub_801A1AC8(ctx, base);
        if (uint8_t* px = GuestPtr(ctx.r[3], uint32_t(full)))
            std::memset(px, 0, full);
        ctx.r[3] = raster;
        sub_801A16A0(ctx, base);
    }
    ctx.r[3] = raster;
    ctx.r[4] = 0;
    ctx.r[5] = 9;
    sub_801A1AC8(ctx, base);
    const size_t row = size_t(p.w / 4) * 64, stride = size_t(p.w2 / 4) * 64;
    if (uint8_t* px = GuestPtr(ctx.r[3], uint32_t(full)))
        for (int by = 0; by < (p.hgt + 3) / 4; by++)
            std::memcpy(px + by * stride, fr.tiles.data() + by * row, row);
    ctx.r[3] = raster;
    sub_801A16A0(ctx, base);
    p.shown = fr.index;
    for (uint32_t o = 0; o < 0x4C; o += 4)
        Write32(m + kFrame + o, 0);
    Write32(m + kFrame + 0x00, 1);
    Write32(m + kFrame + 0x08, uint32_t(p.w));
    Write32(m + kFrame + 0x0C, uint32_t(p.hgt));
    Write32(m + kFrame + 0x1C, 29970u);
    Write32(m + kFrameIndex, uint32_t(p.shown));
}

void DumpFrame(uint32_t m) {  // Sofdec run: the description the game gets, to mirror it
    static int n = 0;
    if (!Logging() || n++ % 60 != 0)
        return;
    std::string s;
    char buf[16];
    for (uint32_t o = 0; o < 0x4C; o += 4) {
        std::snprintf(buf, sizeof buf, " %X", Read32(m + kFrame + o));
        s += buf;
    }
    Log("video: sofdec F%s", s.c_str());
}

}  // namespace
}  // namespace sh

using namespace sh;

// 005E8 (M, profile, opt): Sofdec handle creation and start. Native: our H in game memory instead.
void wrap_fn_17_4EC(PPCContext& ctx, uint8_t* base) {
    const uint32_t m = ctx.r[3];
    if (!NativeOn()) {
        sub_904005E8_orig(ctx, base);
        return;
    }
    const std::string name = GuestString(m + kName, 0x40);
    const std::filesystem::path path = DvdHostPath(name);
    auto p = std::make_unique<Player>();
    if (path.empty() || !p->src.Open(path)) {
        Log("video: %s no se abre (%d), Sofdec", name.c_str(), path.empty() ? -1 : p->src.Error());
        sub_904005E8_orig(ctx, base);
        return;
    }
    RegisterVtable();
    const uint32_t r29 = ctx.r[29], r30 = ctx.r[30], r31 = ctx.r[31];
    const uint32_t block = Alloc(ctx, base, kBlock);
    ctx.r[29] = r29, ctx.r[30] = r30, ctx.r[31] = r31;
    if (block == 0) {
        Log("video: sin memoria para %s, Sofdec", name.c_str());
        ctx.r[3] = m;
        sub_904005E8_orig(ctx, base);
        return;
    }
    for (uint32_t o = 0; o < kBlock; o += 4)
        Write32(block + o, 0);
    for (uint32_t i = 0; i < 8; i++)
        Write32(block + kVtable + 0x14 + i * 4, kFuncBase + i * 4);
    Write32(block, block + kVtable);
    Write32(block + 8, kPlay);
    Write32(m + kWorkSize, kBlock);
    Write32(m + kWork, block);
    Write32(m + kWork2, block);
    Write32(m + kH, block);
    Write32(m + 0x14, 0);

    p->m = m;
    p->h = block;
    p->w = std::min(p->src.Width(), kMaxW);
    p->hgt = std::min(p->src.Height(), kMaxH);
    p->w2 = Pow2(p->w);
    p->h2 = Pow2(p->hgt);
    p->t0 = NowNs();
    if (p->src.AudioRate() > 0) {
        p->rate = p->src.AudioRate();
        p->channels = p->src.AudioChannels();
        const SDL_AudioSpec spec{SDL_AUDIO_S16, p->channels, p->rate};
        p->stream = SDL_CreateAudioStream(&spec, nullptr);
        const SDL_AudioDeviceID dev = AudioDevice();
        if (p->stream != nullptr && !SDL_BindAudioStream(dev, p->stream)) {
            Log("video: audio sin salida (dispositivo %u): %s", dev, SDL_GetError());
            SDL_DestroyAudioStream(p->stream);
            p->stream = nullptr;
        }
        if (p->stream != nullptr)
            SDL_SetAudioStreamGain(p->stream, Gain(*p));
    }
    p->worker = std::thread(Worker, p.get());
    Log("video: %s nativo %dx%d %.3f fps, audio %d Hz %d canales%s", name.c_str(), p->src.Width(),
        p->src.Height(), p->src.FrameRate(), p->rate, p->channels, p->stream ? "" : " (sin salida)");
    g_by_h[block] = m;
    g_players[m] = std::move(p);
    ctx.r[3] = 1;
}

// 00318 (M) per tick: 1 = continue, 0 = ended.
void wrap_fn_17_21C(PPCContext& ctx, uint8_t* base) {
    const uint32_t m = ctx.r[3];
    auto it = g_players.find(m);
    if (it == g_players.end() || Read32(m + kH) != it->second->h) {
        sub_90400318_orig(ctx, base);
        DumpFrame(m);
        return;
    }
    Player& p = *it->second;
    const uint32_t h = p.h;
    uint32_t stat = Read32(h + 8);
    if (Logging() && (stat != kPlay || p.paused) && (++p.late_ticks % 60) == 1)
        Log("video: estado %u, pausa %d", stat, int(p.paused.load()));
    const uint64_t tick0 = NowNs();
    if (stat == kPlay && !p.paused) {
        const double clock = Clock(p);
        // The frame whose time has come (the first one at once); late ones are dropped, the newest due shown.
        Frame show;
        bool have = false;
        size_t left = 0;
        {
            std::lock_guard<std::mutex> l(p.mu);
            while (!p.ready.empty() && (p.shown < 0 || p.ready.front().time <= clock)) {
                if (have)
                    p.pool.push_back(std::move(show));
                show = std::move(p.ready.front());
                p.ready.pop_front();
                have = true;
                if (p.shown < 0)
                    break;
            }
            left = p.ready.size();
        }
        if (have) {
            p.cv.notify_one();
            Present(ctx, base, p, m, show);
            std::lock_guard<std::mutex> l(p.mu);
            p.pool.push_back(std::move(show));
        }
        const bool audio_left =
            p.stream != nullptr && (!p.audio_drained && clock < p.end_time + 1.0 || !p.flushed);
        if (p.video_done && left == 0 && !audio_left) {
            Write32(h + 8, kEnd);
            if (Logging())
                Log("video: fin, %lld fotogramas mostrados de %lld", (long long)p.shown + 1,
                    (long long)p.decoded.load());
        }
        stat = Read32(h + 8);
    }
    if (Logging()) {  // cost of the tick (decode + conversion + copy)
        const double ms = double(NowNs() - tick0) * 1e-6;
        p.cost_sum += ms;
        p.cost_max = std::max(p.cost_max, ms);
        if (++p.cost_n == 300) {
            Log("video: tick %.3f ms de media, %.3f ms el peor (300 ticks)", p.cost_sum / 300, p.cost_max);
            p.cost_n = 0;
            p.cost_sum = p.cost_max = 0.0;
        }
    }
    if (stat == kEnd || stat == kError) {
        ctx.r[3] = 0;
        return;
    }
    Write32(m + kStat, stat);
    ctx.r[3] = 1;
}
