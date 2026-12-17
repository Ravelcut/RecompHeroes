// Native replacements (hle_*) and hooks (hook_*, run before the original body).
#include "runtime.h"
#include "anim_retarget.h"
#include "platform.h"

extern "C" {
#include "gxruntime/aurora_backend.h"
#include "gxruntime/platform.h"
}

#include <algorithm>
#include <atomic>
#include <thread>
#include <cstdlib>
#include <vector>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <string>


using namespace sh;

namespace {

// printf-style formatting over the guest calling convention (ints r4.., doubles f1..).
std::string FormatGuest(PPCContext& ctx, uint32_t fmt_ea, int first_gpr) {
    const std::string fmt = ReadCString(fmt_ea, 4096);
    std::string out;
    int gpr = first_gpr, fpr = 1;
    auto next_int = [&]() -> uint32_t { return gpr <= 10 ? ctx.r[gpr++] : 0; };
    for (size_t i = 0; i < fmt.size(); i++) {
        if (fmt[i] != '%') {
            out += fmt[i];
            continue;
        }
        size_t j = i + 1;
        std::string spec = "%";
        while (j < fmt.size() && std::strchr("-+ #0123456789.", fmt[j]))
            spec += fmt[j++];
        int longs = 0;
        while (j < fmt.size() && (fmt[j] == 'l' || fmt[j] == 'h')) {
            longs += fmt[j] == 'l';
            j++;
        }
        if (j >= fmt.size())
            break;
        const char conv = fmt[j];
        char buf[512];
        switch (conv) {
        case 'd':
        case 'i':
            if (longs >= 2) {
                const uint32_t hi = next_int(), lo = next_int();
                std::snprintf(buf, sizeof(buf), (spec + "lld").c_str(), (long long)((uint64_t)hi << 32 | lo));
            } else {
                std::snprintf(buf, sizeof(buf), (spec + "d").c_str(), (int32_t)next_int());
            }
            out += buf;
            break;
        case 'u':
        case 'x':
        case 'X':
        case 'o':
            std::snprintf(buf, sizeof(buf), (spec + conv).c_str(), next_int());
            out += buf;
            break;
        case 'p':
            std::snprintf(buf, sizeof(buf), "%08X", next_int());
            out += buf;
            break;
        case 'c':
            out += (char)next_int();
            break;
        case 's':
            std::snprintf(buf, sizeof(buf), (spec + "s").c_str(), ReadCString(next_int(), 400).c_str());
            out += buf;
            break;
        case 'f':
        case 'F':
        case 'e':
        case 'E':
        case 'g':
        case 'G':
            std::snprintf(buf, sizeof(buf), (spec + conv).c_str(), fpr <= 8 ? ctx.f[fpr++] : 0.0);
            out += buf;
            break;
        case '%':
            out += '%';
            break;
        default:
            out += spec + conv;
            break;
        }
        i = j;
    }
    return out;
}

void LogGuestText(std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
        text.pop_back();
    if (!text.empty())
        Log("[game] %s", text.c_str());
}

}  // namespace

void hle_OSReport(PPCContext& ctx, uint8_t*) { LogGuestText(FormatGuest(ctx, ctx.r[3], 4)); }

void hle_DBPrintf(PPCContext& ctx, uint8_t*) { LogGuestText(FormatGuest(ctx, ctx.r[3], 4)); }

void hle_OSPanic(PPCContext& ctx, uint8_t*) {
    const std::string file = ReadCString(ctx.r[3]);
    const std::string msg = FormatGuest(ctx, ctx.r[5], 6);
    Fatal("game panic %s:%u: %s", file.c_str(), ctx.r[4], msg.c_str());
}

void hle_PPCHalt(PPCContext& ctx, uint8_t*) { Fatal("PPCHalt (lr=%s)", SymbolName(ctx.lr)); }

void hle_OSResetSystem(PPCContext& ctx, uint8_t*) {
    Log("OSResetSystem(reset=%u, code=%08X, force_menu=%u): exiting", ctx.r[3], ctx.r[4], ctx.r[5]);
    MemoryCardFlush();
    ClearCachesOnExit();
    plat::ExitNow(0);
}

void hle_ICFlashInvalidate(PPCContext&, uint8_t*) {}

namespace gxruntime::gxcore {
extern float g_perspective_x_scale;
}

// Widescreen: widen the camera frustum side planes and corners by 1 / g_perspective_x_scale
// (fn_80199E98 hook) so objects at the sides are not culled.
// Notas: docs/notas_codigo.md#hle-widescreen-frustum
void hook_fn_80199E98(PPCContext& ctx, uint8_t* base) {
    if (ctx.lr != 0x8019CA28u)
        return;
    const float xs = gxruntime::gxcore::g_perspective_x_scale;
    if (!(xs < 0.999f) || xs < 0.1f)
        return;
    const double k = 1.0 / xs;
    const uint32_t cam = ctx.r[3] - 0x10Cu;
    auto ldf = [&](uint32_t a) {
        const uint32_t v = ppc_ld32(base, a);
        float f;
        std::memcpy(&f, &v, 4);
        return (double)f;
    };
    auto stf = [&](uint32_t a, double d) {
        const float f = (float)d;
        uint32_t v;
        std::memcpy(&v, &f, 4);
        ppc_st32(base, a, v);
    };
    double n[6][4];
    for (int i = 0; i < 6; ++i)
        for (int c = 0; c < 4; ++c)
            n[i][c] = ldf(cam + 0x94u + i * 0x14u + c * 4u);
    auto dot3 = [](const double* a, const double* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
    // Near/far: the antiparallel pair. The other four pair up so that each pair's normal sum
    // lies along the view axis; the horizontal pair is the wider (less antiparallel) one.
    int nearp = -1;
    for (int i = 0; i < 6 && nearp < 0; ++i)
        for (int j = i + 1; j < 6; ++j)
            if (dot3(n[i], n[j]) < -0.999) {
                nearp = i;
                break;
            }
    if (nearp < 0)
        return;
    int side[4], ns = 0;
    for (int i = 0; i < 6; ++i)
        if (i != nearp && dot3(n[i], n[nearp]) > -0.999 && ns < 4)
            side[ns++] = i;
    if (ns != 4)
        return;
    static const int pairing[3][4] = {{0, 1, 2, 3}, {0, 2, 1, 3}, {0, 3, 1, 2}};
    double best = -1;
    int bp = 0;
    for (int p = 0; p < 3; ++p) {
        double score = 0;
        for (int h = 0; h < 2; ++h) {
            const double* a = n[side[pairing[p][h * 2]]];
            const double* b = n[side[pairing[p][h * 2 + 1]]];
            const double s[3] = {a[0] + b[0], a[1] + b[1], a[2] + b[2]};
            const double len = std::sqrt(dot3(s, s));
            if (len > 1e-9)
                score += std::fabs(dot3(s, n[nearp])) / len;
        }
        if (score > best) {
            best = score;
            bp = p;
        }
    }
    int a0 = side[pairing[bp][0]], b0 = side[pairing[bp][1]];
    int a1 = side[pairing[bp][2]], b1 = side[pairing[bp][3]];
    if (dot3(n[a1], n[b1]) > dot3(n[a0], n[b0])) {
        std::swap(a0, a1);
        std::swap(b0, b1);
    }
    const int pr = a0, pl = b0;  // horizontal pair (which one is right does not matter)
    // Right axis and the camera position along it, from the two planes (both pass through it).
    double rx[3] = {n[pr][0] - n[pl][0], n[pr][1] - n[pl][1], n[pr][2] - n[pl][2]};
    const double rlen = std::sqrt(dot3(rx, rx));
    if (rlen < 1e-9)
        return;
    const double cr = (n[pr][3] - n[pl][3]) / rlen;
    for (double& v : rx)
        v /= rlen;
    // Closest-corner bytes follow the normal signs: learn the rule from the existing planes.
    int8_t pos_byte[3] = {-1, -1, -1};
    for (int i = 0; i < 6; ++i)
        for (int c = 0; c < 3; ++c)
            if (pos_byte[c] < 0 && std::fabs(n[i][c]) > 0.05) {
                const uint8_t bv = base[cam + 0x94u + i * 0x14u + 0x10u + c];
                pos_byte[c] = (int8_t)(n[i][c] > 0 ? bv : (bv ? 0 : 1));
            }
    static int s_logged = 0;
    if (s_logged < 3 && std::getenv("SH_CULL_LOG") && std::fabs(dot3(n[pr], n[pl]) - dot3(n[a1], n[b1])) > 0.01) {
        ++s_logged;
        Log("cull: k=%.3f near=%d horiz=%d/%d dot=%.3f vert dot=%.3f", k, nearp, pr, pl, dot3(n[pr], n[pl]),
            dot3(n[a1], n[b1]));
    }
    const double al = (1.0 + k) / 2.0, be = (k - 1.0) / 2.0;
    const int planes[2][2] = {{pr, pl}, {pl, pr}};
    for (const auto& pp : planes) {
        const double* p = n[pp[0]];
        const double* q = n[pp[1]];
        double m[4];
        for (int c = 0; c < 4; ++c)
            m[c] = al * p[c] + be * q[c];
        const double len = std::sqrt(dot3(m, m));
        if (len < 1e-9)
            return;
        const uint32_t pa = cam + 0x94u + pp[0] * 0x14u;
        for (int c = 0; c < 4; ++c)
            stf(pa + c * 4u, m[c] / len);
        for (int c = 0; c < 3; ++c)
            if (pos_byte[c] >= 0)
                base[pa + 0x10u + c] = (uint8_t)(m[c] > 0 ? pos_byte[c] : (pos_byte[c] ? 0 : 1));
    }
    for (int i = 0; i < 8; ++i) {
        const uint32_t ca = cam + 0x124u + i * 12u;
        double p[3] = {ldf(ca), ldf(ca + 4), ldf(ca + 8)};
        const double x = dot3(p, rx) - cr;
        for (int c = 0; c < 3; ++c)
            stf(ca + c * 4u, p[c] + (k - 1.0) * x * rx[c]);
    }
}

// GXCopyDisp: everything drawn for this frame is in the EFB; show it before the copy/clear.
uint32_t g_present_count = 0;
void FrameTrace(const char* what, unsigned arg);
extern "C" void dol_aurora_interp_camera(const float* ltm, int ok);  // aurora_interp.cpp (v2 F0)
// The stage camera's matrix (RwFrame +0x10: right, up, at, pos; camera to world) of this frame's last
// 3D pass (camera beginUpdate away from the origin, after better_camera / freecam; the 2D pass puts the
// frame back at the origin), handed to the interpolation at GXCopyDisp: its exact camera motion (v2 F0).
static float g_cam3d[12];
static bool g_cam3d_ok = false;
static void NoteCamera3D(uint32_t camera) {
    const uint32_t task = sh::Read32(0x8042C1F8u);
    if (!sh::IsGuestRam(task) || camera == 0u || camera != sh::Read32(task + 0x28u))
        return;
    const uint32_t fr = sh::Read32(camera + 4u);
    if (!sh::IsGuestRam(fr, 0x100u))
        return;
    float m[12];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) {
            const uint32_t w = sh::Read32(fr + 0x50u + 16u * r + 4u * c);
            std::memcpy(&m[r * 3 + c], &w, 4);
        }
    if (m[9] == 0.0f && m[10] == 0.0f && m[11] == 0.0f)  // at the origin: a 2D pass
        return;
    std::memcpy(g_cam3d, m, sizeof m);
    g_cam3d_ok = true;
}
static void PublishCamera() {
    dol_aurora_interp_camera(g_cam3d, g_cam3d_ok ? 1 : 0);
    g_cam3d_ok = false;
}
void hook_GXCopyDisp(PPCContext& ctx, uint8_t* base) {
    FrameTrace("copydisp", 0);
    PublishCamera();  // interp: this frame's camera to the interpolation
    sh::PerfGameFrame();
    sh::NoteFrameDrawn();
    sh::SyncGameLanguage(ctx, base);
    sh::MenuWordsFrame();  // HD menu words: HD fonts / language switches, preload
    sh::ApplyHudMode();  // every frame: the goal / results screen switches the HUD to plain 4:3
    sh::PadLedFrame();
    sh::CoopFrame();
    sh::SkipIntroFrame(ctx, base);
    sh::CutsceneSkipFrame(ctx, base);
    if (const char* note = dol_aurora_interp_note())  // pace guard decisions (#96)
        Log("%s", note);
    {  // Debug: SH_MEMDUMP_DIR=<dir> SH_MEMDUMP="s1,s2,..." writes MEM1 (24 MB) at those seconds.
        static const char* dir = std::getenv("SH_MEMDUMP_DIR");
        static const char* when = std::getenv("SH_MEMDUMP");
        static const auto t0 = std::chrono::steady_clock::now();
        static size_t next = 0;
        if (dir != nullptr && when != nullptr) {
            std::vector<double> ts;
            for (const char* c = when; *c;) { ts.push_back(std::atof(c)); while (*c && *c != ',') ++c; if (*c) ++c; }
            const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            if (next < ts.size() && t >= ts[next]) {
                char path[512];
                std::snprintf(path, sizeof path, "%s/mem_%02zu.bin", dir, next);
                if (FILE* f = std::fopen(path, "wb")) { std::fwrite(base + 0x80000000ull, 1, 24u << 20, f); std::fclose(f); }
                Log("memdump %zu at %.1fs", next, t);
                ++next;
            }
        }
    }
#ifdef SH_DEBUG_TOOLS  // test aid (debugHeroes)
    // Test aid: SH_FULL_BLAST=1 refills the Team Blast gauge (float at 0x80303D94; collecting a
    // ring adds 1.0) once it has stayed empty for 5 s, so runs can capture the gauge-full HUD and
    // its Z prompt without touching the gauge while a Team Blast drains it.
    static const bool full = std::getenv("SH_FULL_BLAST") != nullptr;
    if (full) {
        static unsigned s_empty = 0;
        s_empty = ppc_ld32(base, 0x80303D94u) == 0u ? s_empty + 1 : 0;
        if (s_empty >= 300)
            ppc_st32(base, 0x80303D94u, 0x42C80000u), s_empty = 0;  // 100.0
    }
#endif
    g_present_count++;
    sh::TeamBlastGateFrame();
    sh::CheatsFrame(ctx);
    sh::MovesetFrame();
    sh::AdvancedActionsFrame();
    sh::Pal60ModeFrame();
    if (dol_platform_available()) {
        dol_platform_present();
        if (!dol_aurora_gx_threaded())  // threaded: runs on the render thread at present
        {
            PerfPresent();
            SettingsUpdateFrame();
        }
    }
}

// PE finish / token fire once the render thread consumed the commands. SH_FRAME_TRACE: frametrace.log.
// Notas: docs/notas_codigo.md#hle-pe-finish-and-frame-trace
void FrameTrace(const char* what, unsigned arg) {
    static const char* e = std::getenv("SH_FRAME_TRACE");
    if (e == nullptr)
        return;
    static const auto t0 = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double>(now - t0).count();
    const double from = std::atof(e);
    if (t < from || t > from + 10.0)
        return;
    static FILE* f = std::fopen("frametrace.log", "w");
    if (f == nullptr)
        return;
    const long long ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
    std::fprintf(f, "%.3f %s %u r%lld\n", double(ns - LastRetraceSteadyNs()) * 1e-6, what, arg,
                 LastRetraceSteadyNs() / 1000000);
}

// PAL EUR 60 Hz mode (Otros pal60_speed): MODESWITCH +0x11 is read once per frame by
// fn_8001AB48; 2 selects the PAL tick table (1P 1,1,1,1,2 -> 6 ticks per 5 frames = 120 % at
// 60 Hz; menus keep their normal pace), 1 is the original NTSC-U branch.
// Notas: docs/notas_codigo.md#pal60-speed-pal-eur-at-60-hz
namespace sh {
void Pal60ModeFrame() {
    static bool s_on = false;  // +0x11 written by us: put the NTSC-U 1 back once when switched off
    const bool on = g_settings.pal60_speed;
    if (!on && !s_on)
        return;
    const uint32_t ms = Read32(0x8042C180u);  // MODESWITCH*
    if (!IsGuestRam(ms, 0x2Cu))
        return;
    ppc_st8(g_base, ms + 0x11u, on ? 2u : 1u);
    s_on = on;
}
}  // namespace sh

// 2P at 60 FPS (Otros two_player_60): one retrace per frame, one world tick per frame.
// Notas: docs/notas_codigo.md#hle-2p-at-60-fps
void hook_fn_801AD5E0(PPCContext& ctx, uint8_t*) {
    if (sh::g_settings.two_player_60 && ctx.r[3] == 2u)
        ctx.r[3] = 1u;
}
void hook_fn_800215A8(PPCContext& ctx, uint8_t*) {
    constexpr uint32_t kTickLoopRet = 0x8001AE9Cu;  // fn_8001AB48, after the count's decrement
    if (!sh::g_settings.two_player_60 || ctx.lr != kTickLoopRet)
        return;
    const uint32_t mgr = ctx.r[25];  // game manager (0x8029C310)
    if (mgr < 0x80000000u || mgr >= 0x817FFF00u || sh::Read32(mgr + 0x264u) < 2u)
        return;
    const uint32_t left = sh::Read32(mgr + 0x268u);
    if ((int32_t)left <= 0)
        return;
    // Split screen only (MODESWITCH +0x1E, the game's own 2-retrace switch): with pal60_speed the 1P
    // tick table also has 2-tick frames, which must stay as they are.
    const uint32_t ms = sh::Read32(0x8042C180u);
    if (!sh::IsGuestRam(ms, 0x2Cu) || ppc_ld8(g_base, ms + 0x1Eu) == 0)
        return;
    // Once per frame (first tick done, one left). Below 60 FPS the game must not slow down: real time
    // is accumulated and the second tick runs whenever two ticks' worth has passed (the original's
    // two ticks per frame), so a slow PC shows fewer frames at the same game speed.
    using clock = std::chrono::steady_clock;
    // PAL60 speed runs the world at 72 ticks/s (120 %): keep the split screen at 60 FPS at that
    // rate instead of cancelling the option back to 60 ticks/s.
    const double kTick = 1.0 / (sh::g_settings.pal60_speed ? 59.94 * 1.2 : 59.94);
    static clock::time_point s_last{};
    static double s_acc = 0.0;
    const clock::time_point now = clock::now();
    double dt = s_last == clock::time_point{} ? kTick : std::chrono::duration<double>(now - s_last).count();
    s_last = now;
    if (dt > 0.1)
        dt = kTick;  // pause, loading, a hitch: no catch-up burst
    s_acc = std::min(s_acc + dt, 3.0 * kTick);
    const bool two = s_acc >= 1.5 * kTick;
    if (two) {
        s_acc -= 2.0 * kTick;  // keep the game's second tick this frame
        if ((int32_t)left > 1)
            sh::Write32(mgr + 0x268u, 1u);  // PAL tick table 3-tick frames: two ticks, as counted
    } else {
        s_acc -= kTick;
        sh::Write32(mgr + 0x268u, 0u);
    }
    s_acc = std::max(s_acc, -kTick);
    // Tests: SH_TICK_LOG=1 logs world ticks and frames per second (ticks must stay ~60 at any frame rate).
    static const bool s_log = std::getenv("SH_TICK_LOG") != nullptr;
    if (s_log) {
        static clock::time_point s_t0 = now;
        static unsigned s_world = 0, s_frames = 0;
        s_world += two ? 2u : 1u, ++s_frames;
        if (now - s_t0 >= std::chrono::seconds(1)) {
            sh::Log("2P a 60: %u ticks de mundo/s, %u frames/s", s_world, s_frames);
            s_t0 = now, s_world = s_frames = 0;
        }
    }
}

void hook_GXDrawDone(PPCContext&, uint8_t*) {
    FrameTrace("drawdone", 0);
    dol_aurora_gx_fence([](unsigned) { GpuFenceDone(false, 0); }, 0);
}

void hook_GXSetDrawSync(PPCContext& ctx, uint8_t*) {
    FrameTrace("setsync", ctx.r[3] & 0xFFFFu);
    dol_aurora_gx_fence([](unsigned token) { GpuFenceDone(true, (uint16_t)token); }, ctx.r[3] & 0xFFFFu);
}

// RealMode(fn): runs a BAT/memory-config routine with translation off. Native memory needs none.
void hle_RealMode(PPCContext&, uint8_t*) {}

// MSL memcpy(dst, src, n) / memset(dst, c, n) (config/recomp.ini [wrap]): native when both ranges
// are in MEM1, the recompiled routine otherwise. MSL's memcpy copies backwards when dst > src, so it
// behaves like memmove. Both return dst (r3 is left untouched). SH_GUEST_MEMCPY=1: always the guest
// routines.
static bool GuestMemRoutines() {
    static const bool on = std::getenv("SH_GUEST_MEMCPY") != nullptr;
    return on;
}
PPC_EXTERN_FUNC(sub_800031E8_orig);
void wrap_memcpy(PPCContext& ctx, uint8_t* base) {
    const uint32_t n = ctx.r[5];
    if (n != 0 && !GuestMemRoutines()) {
        uint8_t* d = sh::GuestPtr(ctx.r[3], n);
        const uint8_t* s = sh::GuestPtr(ctx.r[4], n);
        if (d != nullptr && s != nullptr) {
            std::memmove(d, s, n);
            return;
        }
    }
    sub_800031E8_orig(ctx, base);
}
PPC_EXTERN_FUNC(sub_80003100_orig);
void wrap_memset(PPCContext& ctx, uint8_t* base) {
    const uint32_t n = ctx.r[5];
    if (n != 0 && !GuestMemRoutines()) {
        if (uint8_t* d = sh::GuestPtr(ctx.r[3], n)) {
            std::memset(d, static_cast<int>(ctx.r[4] & 0xFFu), n);
            return;
        }
    }
    sub_80003100_orig(ctx, base);
}

// Draw-sync check (fn_801B2894): wait for the render thread before the caller spins again, except
// for the two callers that only look once (#146).
// Notas: docs/notas_codigo.md#hle-draw-sync-wait
PPC_EXTERN_FUNC(sub_801B2894_orig);
void wrap_fn_801B2894(PPCContext& ctx, uint8_t* base) {
    const uint32_t ret = uint32_t(ctx.lr);
    sub_801B2894_orig(ctx, base);
    if (ctx.r[3] == 0 && ret != 0x802268B4u && ret != 0x801ABB00u && dol_aurora_gx_threaded())
        sh::IdleForGpu();
}

// MODESWITCH::SetModeSwitch (config/recomp.ini [wrap]): the language given to the game.
PPC_EXTERN_FUNC(sub_8001F4E8_orig);
void wrap_SetModeSwitch__10MODESWITCHF15MODESWITCH_ENUMi(PPCContext& ctx, uint8_t* base) {
    if (ctx.r[4] == 0x13u)  // language: fn_8011273C loads its texture dictionary
        sh::g_lang_txd = int(int8_t(ctx.r[5]));
    sub_8001F4E8_orig(ctx, base);
    sh::Pal60ModeFrame();  // the ctor / a mode switch must not reset +0x11 while pal60_speed is on
}

// Which object each draw is, for the frame interpolation's pairing (XF tags, sh::GxTagObject): the
// atomic being drawn and, when its frame was just translated to a vector that lives in the object (not
// on the stack), that vector: one ring of a ring group (ringDisp draws every ring with one shared
// model), one segment of a Klagen laser (DispLaserBeam). Copies of one mesh drawn by different objects,
// or blinking (a ring skips 1 frame in 4, crate debris 2 in 4), then pair with themselves.
// RwFrameTranslate = fn_8019EB94 (r3 frame, r4 vector, r5 combine); the default atomic render callback
// fn_8014F1B0 (r3 atomic) ends every atomic render chain. Notas: docs/notas_codigo.md#hle-object-tags
// The vector names the copy only while the frame still sits where that translate put it (g_tr_pos,
// RwFrame modelling pos +0x40): moved since by other means (another object, a later frame, another
// stage reusing the frame), the last translate is stale and the draw has no instance.
static uint32_t g_tr_frame = 0, g_tr_vec = 0, g_tr_pos[3] = {};
PPC_EXTERN_FUNC(sub_8019EB94_orig);
void wrap_fn_8019EB94(PPCContext& ctx, uint8_t* base) {
    const uint32_t v = uint32_t(ctx.r[4]);
    // A local vector (on this thread's stack, just above r1) is the same for every copy: no instance.
    const bool on_stack = v - uint32_t(ctx.r[1]) < 0x10000u;
    g_tr_frame = uint32_t(ctx.r[3]);
    g_tr_vec = on_stack ? 0u : v;
    sub_8019EB94_orig(ctx, base);
    for (uint32_t c = 0; c < 3; ++c)
        g_tr_pos[c] = sh::Read32(g_tr_frame + 0x40u + 4u * c);
}
PPC_EXTERN_FUNC(sub_8014F1B0_orig);
void wrap_fn_8014F1B0(PPCContext& ctx, uint8_t* base) {
    const uint32_t atomic = uint32_t(ctx.r[3]);
    uint32_t inst = 0;
    if (g_tr_vec != 0u) {
        // The translated frame is the atomic's (RwObject parent, +4) or one of its parents (RwFrame +4).
        uint32_t f = sh::Read32(atomic + 4u);
        for (int k = 0; k < 4 && f != 0u && sh::IsGuestRam(f); ++k, f = sh::Read32(f + 4u))
            if (f == g_tr_frame) {
                if (sh::Read32(f + 0x40u) == g_tr_pos[0] && sh::Read32(f + 0x44u) == g_tr_pos[1] &&
                    sh::Read32(f + 0x48u) == g_tr_pos[2])
                    inst = g_tr_vec;
                break;
            }
    }
    sh::GxTagObject(atomic, inst);
    sub_8014F1B0_orig(ctx, base);
    sh::GxTagObject(0u, 0u);
}

// Stage HUD load (game_disp<team><language>.one, config/recomp.ini [wrap]): its language.
PPC_EXTERN_FUNC(sub_800C731C_orig);
void wrap_fn_800C731C(PPCContext& ctx, uint8_t* base) {
    sub_800C731C_orig(ctx, base);
    sh::StageHudLoaded();  // the language the HUD is now in
}

// Playable character display (speed / flying / power type, config/recomp.ini [wrap]): everything
// drawn inside is tagged as the playable characters, so "model shine" off only touches them.
PPC_EXTERN_FUNC(sub_8006B908_orig);
PPC_EXTERN_FUNC(sub_80076560_orig);
PPC_EXTERN_FUNC(sub_800813F4_orig);
namespace {
int g_player_draw_depth = 0;
template <void (*Orig)(PPCContext&, uint8_t*)>
void PlayerDisp(PPCContext& ctx, uint8_t* base) {
    if (g_player_draw_depth++ == 0)
        sh::GxTagPlayer(true);
    Orig(ctx, base);
    if (--g_player_draw_depth == 0)
        sh::GxTagPlayer(false);
}
}  // namespace
void wrap_fn_8006B908(PPCContext& ctx, uint8_t* base) { PlayerDisp<sub_8006B908_orig>(ctx, base); }
void wrap_fn_80076560(PPCContext& ctx, uint8_t* base) { PlayerDisp<sub_80076560_orig>(ctx, base); }
void wrap_fn_800813F4(PPCContext& ctx, uint8_t* base) { PlayerDisp<sub_800813F4_orig>(ctx, base); }
// The same characters in the advertise menus (team select, story): adv_player Disp (fn_1_5CBC),
// so the "model shine" setting also reaches them there (user request).
PPC_EXTERN_FUNC(sub_90005DA8_orig);
void wrap_fn_1_5CBC(PPCContext& ctx, uint8_t* base) { PlayerDisp<sub_90005DA8_orig>(ctx, base); }

// Team select: Otros nitpick_team_select runs a new character's first Exec three times (no missing
// wings / eyelids on its first frames). Off = the original.
// Notas: docs/notas_codigo.md#hle-team-select-first-frames
PPC_EXTERN_FUNC(sub_90005F78_orig);
void wrap_fn_1_5E8C(PPCContext& ctx, uint8_t* base) {
    const uint32_t self = ctx.r[3];
    const int runs = sh::g_settings.nitpick_team_select && Read32(self + 0x194u) == 0u ? 3 : 1;
    for (int i = 0; i < runs; ++i) {
        ctx.r[3] = self;
        sub_90005F78_orig(ctx, base);
    }
}

// Story select (advertiseD ADV_STORY OnExec, once per frame, r3 = the task): the controller light
// takes the colour of the team page under the cursor (pad_led.cpp).
PPC_EXTERN_FUNC(sub_900081F8_orig);
void wrap_fn_1_810C(PPCContext& ctx, uint8_t* base) {
    sh::PadLedNoteStory(ctx.r[3]);
    sub_900081F8_orig(ctx, base);
}

namespace sh {
void RelLinked(uint32_t header, uint32_t bss);
void RelUnlinked(uint32_t header);
}

// OSLink(module, bss): record where each section of the module lives before the guest relocates it.
void hook_OSLink(PPCContext& ctx, uint8_t*) { sh::RelLinked(ctx.r[3], ctx.r[4]); }
void hook_OSUnlink(PPCContext& ctx, uint8_t*) {
    sh::RelUnlinked(ctx.r[3]);
    sh::TeamBlastHomingUnlinked();
}


#include <set>
// Diagnostics (SH_TRACE_PC): who goes to sleep, and alarms being armed.
namespace {
std::atomic<uint64_t> g_last_draw_tb{0};
bool g_drawn_since_tick = true;
}
void sh::NoteFrameDrawn() {
    g_last_draw_tb.store(sh::TimebaseNow(), std::memory_order_relaxed);
    g_drawn_since_tick = true;
}

// Undrawn frames make the next retrace fire at once: no 4-6 frame freezes in menu loads.
// SH_REAL_LOAD_PACING=1 keeps the console pacing.
// Notas: docs/notas_codigo.md#hle-load-pacing
void FrameTrace(const char* what, unsigned arg);
static void FastUndrawnFrame(PPCContext& ctx) {
    static const bool off = std::getenv("SH_REAL_LOAD_PACING") != nullptr;
    constexpr uint32_t kRetraceQueue = 0x8042CC84u;  // VI retrace queue (VIWaitForRetrace)
    constexpr uint32_t kFrameTickRet = 0x8001D738u;  // fn_8001D718 -> VIWaitForRetrace return address
    // Not in movie mode (movieD): a 30 fps video leaves every other game frame undrawn, and the
    // ending's staff roll scrolls per game frame (y -= speed): early retraces ran the credits
    // several times too fast while Sofdec kept the video at real time.
    if (off || ctx.r[3] != kRetraceQueue)
        return;
    const uint32_t vi_frame = Read32(ctx.r[1]);  // VIWaitForRetrace's frame -> its caller's return address
    if (!IsGuestRam(vi_frame))
        return;
    const uint32_t caller = Read32(vi_frame + 4u);
    bool fast = false;
    if (caller == kFrameTickRet) {
        FrameTrace("tickwait", 0);
        fast = !g_drawn_since_tick;
        g_drawn_since_tick = false;
        // SH_TICK_LOG=1: game ticks per second and how many followed an undrawn frame.
        static const bool s_log = std::getenv("SH_TICK_LOG") != nullptr;
        static uint64_t s_t0 = 0;
        static unsigned s_ticks = 0, s_undrawn = 0;
        if (s_log) {
            const uint64_t now = sh::TimebaseNow();
            ++s_ticks, s_undrawn += fast ? 1u : 0u;
            if (now - s_t0 >= kTimebaseHz) {
                Log("ticks: %u/s, %u after an undrawn frame%s", s_ticks, s_undrawn, sh::MovieLoaded() ? " (movie)" : "");
                s_t0 = now, s_ticks = s_undrawn = 0;
            }
        }
        if (sh::MovieLoaded())
            fast = false;
    }
    static unsigned s_run = 0;  // consecutive early retraces, bounded
    if (fast && s_run < 600u) {
        ++s_run;
        sh::RequestEarlyRetrace();
    } else if (!fast) {
        s_run = 0;
    }
}

// CRI's file server stays at console pacing (one sector per vsync).
// Notas: docs/notas_codigo.md#hle-cri-file-server-pacing

void hook_OSSleepThread(PPCContext& ctx, uint8_t*) {
    FastUndrawnFrame(ctx);
    static bool trace = std::getenv("SH_TRACE_PC") != nullptr;
    static std::set<uint64_t> seen;
    if (trace && seen.insert((uint64_t)ctx.lr << 32 | ctx.r[3]).second) {
        const uint32_t sp1 = Read32(ctx.r[1]);
        const uint32_t sp2 = sp1 ? Read32(sp1) : 0;
        Log("OSSleepThread(queue %08X) from %08X %s <- %08X <- %08X", ctx.r[3], ctx.lr, SymbolName(ctx.lr),
            sp1 ? Read32(sp1 + 4) : 0, sp2 ? Read32(sp2 + 4) : 0);
    }
}
void hook_OSSetAlarm(PPCContext& ctx, uint8_t*) {
    static bool trace = std::getenv("SH_TRACE_PC") != nullptr;
    static std::set<uint32_t> seen;
    if (trace && seen.insert(ctx.lr).second)
        Log("OSSetAlarm(ticks %08X%08X) from %s", ctx.r[5], ctx.r[6], SymbolName(ctx.lr));
}


// ---- PRS decompression (Expand2__FPvPv, 0x800D52AC) ------------------------------------------
// Native SEGA PRS decoder, same output as the game's routine. Interrupts are checked every 16 KB
// of output (the guest loop checks them per token), so audio/DVD callbacks are not held back.
static uint32_t Prs(PPCContext& ctx, uint8_t* base, uint32_t src_ea, uint32_t dst_ea, uint8_t* out_override) {
    const uint8_t* s = PPC_HOST(base, src_ea);
    uint8_t* const d0 = out_override ? out_override : PPC_HOST(base, dst_ea);
    uint8_t* d = d0;
    uint32_t bits = *s++, nbits = 9;
    auto bit = [&]() -> uint32_t {
        if (--nbits == 0) {
            bits = *s++;
            nbits = 8;
        }
        const uint32_t b = bits & 1u;
        bits >>= 1;
        return b;
    };
    uint8_t* next_check = d + 16384;
    for (;;) {
        if (bit()) {
            *d++ = *s++;
            continue;
        }
        int32_t off;
        uint32_t len;
        if (bit()) {
            const uint32_t lo = s[0], v = lo | (uint32_t)s[1] << 8;
            s += 2;
            if (v == 0)
                break;
            off = (int32_t)((v >> 3) | 0xFFFFE000u);
            len = lo & 7u;
            len = len == 0 ? (uint32_t)*s++ + 1u : len + 2u;
        } else {
            len = bit() << 1;
            len |= bit();
            len += 2u;
            off = (int32_t)((uint32_t)*s++ | 0xFFFFFF00u);
        }
        const uint8_t* from = d + off;
        if ((uint32_t)-off >= len) {
            std::memcpy(d, from, len);
        } else {
            for (uint32_t i = 0; i < len; ++i)  // overlapping run: forward byte copy repeats the pattern
                d[i] = from[i];
        }
        d += len;
        if (d >= next_check && out_override == nullptr) {
            next_check = d + 16384;
            if (g_ppc_irq_pending)
                ppc_interrupt_check(ctx, base, 0x800D52C0u);
        }
    }
    return (uint32_t)(d - d0);
}

#ifdef SH_PRS_VERIFY
// Verification build (define SH_PRS_VERIFY and move Expand2__FPvPv from [hle] to [hook] in recomp.ini):
// decode natively into a host buffer, run the game's routine, compare. 2026-11-29: Seaside Hill load,
// 701 calls, 0 different; native 26.8 ms vs game 48.7 ms.
void hook_Expand2__FPvPv(PPCContext& ctx, uint8_t* base) {
    static thread_local bool inside = false;
    if (inside)
        return;
    static std::vector<uint8_t> buf(8u << 20);
    const uint32_t src = ctx.r[3], dst = ctx.r[4];
    const auto t0 = std::chrono::steady_clock::now();
    const uint32_t n = Prs(ctx, base, src, dst, buf.data());
    const auto t1 = std::chrono::steady_clock::now();
    PPCContext c = ctx;
    inside = true;
    LookupFunc(0x800D52ACu)(c, base);
    inside = false;
    const auto t2 = std::chrono::steady_clock::now();
    const bool same = c.r[3] == n && std::memcmp(PPC_HOST(base, dst), buf.data(), n) == 0;
    static uint32_t calls = 0, bad = 0;
    static double native_ms = 0, guest_ms = 0;
    ++calls;
    bad += same ? 0 : 1;
    native_ms += std::chrono::duration<double, std::milli>(t1 - t0).count();
    guest_ms += std::chrono::duration<double, std::milli>(t2 - t1).count();
    char line[160];
    std::snprintf(line, sizeof line, "prs: %u llamadas, %u distintas, tam %u%s | nativo %.1f ms, juego %.1f ms", calls,
                  bad, n, same ? "" : " DISTINTA", native_ms, guest_ms);
    PerfText(line);
}
#else
void hle_Expand2__FPvPv(PPCContext& ctx, uint8_t* base) {
    const uint32_t dst = ctx.r[4], lr = ctx.lr;
    const uint32_t n = Prs(ctx, base, ctx.r[3], dst, nullptr);
    ctx.r[3] = sh::MainMenuAfterExpand(ctx, base, dst, n);  // MAIN.ANM: the EXIT card
    ctx.lr = lr;
}
#endif

// Camera beginUpdate (fn_8019CAA4, config/recomp.ini [wrap]; r3 = camera): the F4 free camera
// (cheats.cpp) rewrites the main camera's frame here, after the game placed it and before this
// function syncs the dirty frames, so the view and its frustum follow it.
PPC_EXTERN_FUNC(sub_8019CAA4_orig);
void wrap_fn_8019CAA4(PPCContext& ctx, uint8_t* base) {
    sh::CheatFreecamApply(ctx, uint32_t(ctx.r[3]));
    const uint32_t camera = uint32_t(ctx.r[3]);
    sub_8019CAA4_orig(ctx, base);
    NoteCamera3D(camera);  // interp: this frame's camera, placed
}

namespace {
// Amy can slide along an oblique landing with both contact records empty.
// Keep only the actual polygon selected by the original launch ray, never a guest pointer to it.
struct AmyLanding {
    uint32_t player, attr, normal[3], tick;
    double x, y, z, nx, nz, gap;
};
thread_local AmyLanding landings[8]{};

double WallFloat(uint32_t p) { return ppc_f32_to_f64(Read32(p)); }

AmyLanding* LandingFor(uint32_t pl) {
    if (!MovesetEnabled() || !IsGuestRam(pl, 0xA50) || ppc_ld8(g_base, pl + 0x761) != 6)
        return nullptr;
    const unsigned slot = ppc_ld8(g_base, pl + 0x760);
    return slot < 8 ? &landings[slot] : nullptr;
}

void RememberLanding(uint32_t pl, uint32_t poly, uint32_t out) {
    auto* a = LandingFor(pl);
    if (!a)
        return;
    *a = {};
    if (!IsGuestRam(poly, 0x1C) || !IsGuestRam(out, 12))
        return;
    const uint32_t attr = Read32(poly + 0x18);
    if ((attr & 0x8C002u) != 0x80000u || !(std::abs(WallFloat(poly + 0x10)) < 0.008726))
        return;
    const double nx = WallFloat(poly + 12), nz = WallFloat(poly + 20);
    const double x = WallFloat(out), y = WallFloat(out + 4), z = WallFloat(out + 8);
    const double dx = WallFloat(pl + 0x708) - x, dz = WallFloat(pl + 0x710) - z;
    const double gap = dx*nx + dz*nz;
    // Leave straight jumps and grazing rays entirely to the game.
    if (!(gap > 10 && std::abs(dx*nz - dz*nx) > 0.5*gap && std::abs(nx*nx + nz*nz - 1) < 0.01))
        return;
    *a = {pl, attr, {Read32(poly + 12), Read32(poly + 16), Read32(poly + 20)}, 0, x, y, z, nx, nz, gap};
}

bool RecoverLanding(uint32_t pl) {
    auto* a = LandingFor(pl);
    if (!a || a->player != pl || Read16(pl + 0x6F0) != 0x45)
        return false;
    const unsigned tick = Read16(pl + 0xA4A);
    const double dx = WallFloat(pl + 0x708) - a->x, dz = WallFloat(pl + 0x710) - a->z;
    const double gap = dx*a->nx + dz*a->nz;
    const bool stopped = a->tick + 1 == tick && std::abs(a->gap - gap) < 0.05;
    a->tick = tick;
    a->gap = gap;
    // Stay inside the observed contact envelope, within one unit of the ray hit
    // along the wall. Never override even a rejected contact (corners/obstacles).
    if (!stopped || tick > 30 || !(gap > 0 && gap <= 10 && std::abs(dx*a->nz - dz*a->nx) <= 1 &&
        std::abs(WallFloat(pl + 0x70C) - a->y) <= 1) || Read32(pl + 0x7F8) || Read32(pl + 0x800))
        return false;
    for (unsigned i = 0; i < 3; ++i)
        if (Read32(pl + 0x7CC + i*4) || Read32(pl + 0x7E4 + i*4))
            return false;
    for (unsigned i = 0; i < 3; ++i)
        Write32(pl + 0x7CC + i*4, a->normal[i]);
    Write32(pl + 0x7F8, a->attr);
    a->player = 0;
    return true;
}
}  // namespace

PPC_EXTERN_FUNC(sub_80056440_orig);
void wrap_DetectLineCollisionWithPolygons__6OCTREEFPC5RwV3dPC5RwV3dP5RwV3dPFP8POLYDATA_i(PPCContext& ctx, uint8_t* base) {
    if (uint32_t(ctx.lr) != 0x8007D5CCu) {
        sub_80056440_orig(ctx, base);
        return;
    }
    // fn_8007D394 holds the player in r29 across the octree call.
    const uint32_t pl = uint32_t(ctx.r[29]), out = uint32_t(ctx.r[6]);
    sub_80056440_orig(ctx, base);
    const uint32_t poly = uint32_t(ctx.r[3]);
    RememberLanding(pl, poly, out);
}

PPC_EXTERN_FUNC(sub_80044FA4_orig);
void wrap_fn_80044FA4(PPCContext& ctx, uint8_t* base) {
    if (uint32_t(ctx.lr) != 0x80083C3Cu) {
        sub_80044FA4_orig(ctx, base);
        return;
    }
    const uint32_t pl = uint32_t(ctx.r[3]);
    const bool recovered = RecoverLanding(pl);
    sub_80044FA4_orig(ctx, base);  // the game still checks height, flags, angle and material
    if (recovered && !uint32_t(ctx.r[3])) {
        for (unsigned i = 0; i < 3; ++i)
            Write32(pl + 0x7CC + i*4, 0);
        Write32(pl + 0x7F8, 0);
    }
}

// Amy wall pose (Others > Modifiers, anim_retarget.cpp) after the original animation archive load.
PPC_EXTERN_FUNC(sub_8003F3D8_orig);
void wrap_fn_8003F3D8(PPCContext& ctx, uint8_t* base) {
    const uint32_t player = uint32_t(ctx.r[3]);
    sub_8003F3D8_orig(ctx, base);
    sh::anim::AmyLoaded(ctx, player);
}

// Let an in-progress action finish with its current clip. New requests use the
// same game-thread snapshot as the movement patches, without flushing the cache.
PPC_EXTERN_FUNC(sub_8007D750_orig);
void wrap_fn_8007D750(PPCContext& ctx, uint8_t* base) {
    const uint32_t player = uint32_t(ctx.r[3]);
    sub_8007D750_orig(ctx, base);
    sh::anim::WallRequested(player);
}

PPC_EXTERN_FUNC(sub_8007DFA8_orig);
void wrap_fn_8007DFA8(PPCContext& ctx, uint8_t* base) {
    const uint32_t player = uint32_t(ctx.r[3]);
    sub_8007DFA8_orig(ctx, base);
    if (!sh::MovesetEnabled())
        return;
    const unsigned id = ppc_ld8(base, player + 0x761u);
    if ((id == 6 || id == 9) && Read16(player + 0x8AEu) == 0x5A)
        Write16(player + 0x8AEu, 0x45);  // native fw_jump, with its own existing cache entry
}

// Animation table release (r3 = player): give Amy's wall clip back first.
PPC_EXTERN_FUNC(sub_8003F308_orig);
void wrap_fn_8003F308(PPCContext& ctx, uint8_t* base) {
    sh::anim::AmyRelease(ctx, uint32_t(ctx.r[3]));
    sub_8003F308_orig(ctx, base);
}
