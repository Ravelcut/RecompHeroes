// Native replacements (hle_*) and hooks (hook_*, run before the original body).
#include "runtime.h"
#include "platform.h"

extern "C" {
#include "gxruntime/aurora_backend.h"
#include "gxruntime/platform.h"
}

#include <algorithm>
#include <atomic>
#include <mutex>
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

// RenderWare camera frustum (fn_8019C9DC builds it, then calls fn_80199E98 for the bounding
// box of its 8 corners). In widescreen the renderer widens the horizontal field of view by
// 1 / g_perspective_x_scale, so objects culled against the 4:3 frustum vanish at the sides:
// widen the left/right planes (camera+0x94, 6 x {normal, dist, closest-corner bytes}) and
// the corners (camera+0x124) by the same factor before the box is computed.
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
void hook_GXCopyDisp(PPCContext& ctx, uint8_t* base) {
    FrameTrace("copydisp", 0);
    sh::PerfGameFrame();
    sh::NoteFrameDrawn();
    sh::SyncGameLanguage();
    sh::ApplyHudMode();  // every frame: the goal / results screen switches the HUD to plain 4:3
    sh::PadLedFrame();
    sh::CoopFrame();
    sh::SkipIntroFrame();
    if (const char* note = dol_aurora_interp_note())  // pace guard decisions (#96)
        Log("%s", note);
    g_present_count++;
    if (dol_platform_available()) {
        dol_platform_present();
        if (!dol_aurora_gx_threaded())  // threaded: runs on the render thread at present
        {
            PerfPresent();
            SettingsUpdateFrame();
        }
    }
}

// The GP finishes instantly: raise PE "finish" (delivered once GXDrawDone re-enables interrupts).
// Threaded GX: like the real GP, PE "finish"/token fire once the render thread has consumed
// every command written so far (the game then reuses that memory). The game thread is not
// blocked meanwhile: other guest threads (audio, streaming) keep running, as on hardware.
// SH_FRAME_TRACE=<from_s>: frametrace.log, 10 s of frame events (ms after the frame's VI retrace):
// where the game spends the time between the retrace and its GXCopyDisp (present).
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

// 2P at 60 FPS (two_player_60, Otros; off = the console game). Split screen: the game manager
// (fn_8001AB48) runs one world tick per viewport each frame (+0x264 = 2: 2 ChkController/PADRead)
// and asks for each frame to stay 2 retraces (fn_801AD5E0(2)): 60 ticks/s shown at 30 FPS. On:
// one retrace per frame and the tick loop stops after its first tick: 60 ticks/s at 60 FPS, the
// same game speed. fn_800215A8 is called right after the loop's remaining count (+0x268) drops.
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
    if ((int32_t)sh::Read32(mgr + 0x268u) <= 0)
        return;
    // Once per frame (first tick done, one left). Below 60 FPS the game must not slow down: real time
    // is accumulated and the second tick runs whenever two ticks' worth has passed (the original's
    // two ticks per frame), so a slow PC shows fewer frames at the same game speed.
    using clock = std::chrono::steady_clock;
    constexpr double kTick = 1.0 / 59.94;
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
    } else {
        s_acc -= kTick;
        sh::Write32(mgr + 0x268u, 0u);
    }
    s_acc = std::max(s_acc, -kTick);
    // Tests: SH_2P_SLOW_MS=<ms> makes every split-screen frame that much slower (a weak PC);
    // SH_TICK_LOG=1 logs world ticks and frames per second (ticks must stay ~60 at any frame rate).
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

// RenderWare draw-sync check (fn_801B2894(token) -> 1 once GXReadDrawSync has passed the token): its
// callers spin on it before reusing memory the GPU may still read. Not passed yet: wait for the
// render thread (IdleForGpu) before the caller asks again.
// Two callers only look once and go on: the skin / morph instancer (fn_802267A4, return 0x802268B4)
// builds a fresh vertex buffer when the GPU still reads the old one, and the retrace handler
// (0x801ABB00) frees a frame-buffer slot on a later retrace. Sleeping there cost up to 0.25 ms per
// animated model per viewport: in 2P with both teams in view the game frame went past 16.7 ms (#146).
PPC_EXTERN_FUNC(sub_801B2894_orig);
void wrap_fn_801B2894(PPCContext& ctx, uint8_t* base) {
    const uint32_t ret = uint32_t(ctx.lr);
    sub_801B2894_orig(ctx, base);
    if (ctx.r[3] == 0 && ret != 0x802268B4u && ret != 0x801ABB00u && dol_aurora_gx_threaded())
        sh::IdleForGpu();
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

// Team select characters (advertiseD adv_player): Disp (fn_1_5CBC) only draws the extra clumps
// (eyelids and eyelashes at +0xEC, wings at +0xC4/+0xD8) once the frame counter at +0x194 (0 at
// creation, +1 per Exec) passes 2, because the first updates still pose them wrong (Rouge's wings
// open, away from her back), so a newly picked team shows Rouge without them for 2 frames. That is
// the original game: kept by default. Nitpick option (nitpick_team_select): a new character's first
// Exec (fn_1_5E8C) runs three times, so its first drawn frame is already the settled one.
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

// Team Blast capsules: in item_table across all stage RELs, index 7 is o_sfa (SFP RING).
// - Floating item balloons (TObjItembaloon / TObjScrollItembaloon) initialise C_COLLI via
//   Init__7C_COLLIFP8CCL_INFOiUc with a unique sphere CCL_INFO (kind=0, form=0, push=0xFF,
//   damage=0xE0, attr=0x00008000, center=(0,0,0), a=12.0f) and list id=4, count=1, without setting
//   homing-target flag 0x40 on colli+0x8. Team Blast balloons have item index 7 at this+0xB8
//   (colli+0x88).
// - Grounded item boxes (TObjItembox) initialise C_COLLI via fn_8003BF04 (id=5, count=1) with a
//   unique CCL_INFO (kind=21, form=0, push=0xFF, damage=0xE0, attr=0x00000000, center=(0,9,0),
//   a=8.0f). Their SETDATA_PARAM[1] (this+0xEC / colli+0xBC) suppresses flag 0x40 when non-zero
//   (HOMING : OFF), while ItemboxPlayer still clears 0x40 when enclosed in a cage/wall collider.
// Nitpick nitpick_team_blast_homing enables Speed Homing Attack for both.
namespace {
constexpr uint8_t kTeamBlastItemId = 7u;

struct TeamBlastItembox {
    uint32_t colli;
    uint32_t param_ea;
    uint8_t orig_b1;
};

std::mutex g_tb_mutex;
std::vector<uint32_t> g_tb_balloon_collis;
std::vector<TeamBlastItembox> g_tb_itemboxes;

bool IsValidGuestPtr(uint32_t ea, uint32_t size) {
    return ea >= 0x80000000u && ea < 0x81800000u && sh::GuestPtr(ea, size) != nullptr;
}

bool IsBalloonInfoHeader(uint8_t* base, uint32_t info) {
    return ppc_ld8(base, info + 0u) == 0u && ppc_ld8(base, info + 1u) == 0u && ppc_ld8(base, info + 2u) == 0xFFu &&
           ppc_ld8(base, info + 3u) == 0xE0u && ppc_ld32(base, info + 4u) == 0x00008000u;
}

bool IsTeamBlastBalloonInit(uint8_t* base, uint32_t colli, uint32_t ccl_info, uint32_t count, uint32_t id) {
    if (id != 4u || count != 1u || !IsValidGuestPtr(colli, 0x89u) || !IsValidGuestPtr(ccl_info, 0x30u))
        return false;
    if (!IsBalloonInfoHeader(base, ccl_info))
        return false;
    if (ppc_ld32(base, ccl_info + 0x8u) != 0u || ppc_ld32(base, ccl_info + 0xCu) != 0u ||
        ppc_ld32(base, ccl_info + 0x10u) != 0u || ppc_ld32(base, ccl_info + 0x14u) != 0x41400000u)
        return false;
    return ppc_ld8(base, colli + 0x88u) == kTeamBlastItemId;
}

bool IsLiveTeamBlastBalloon(uint8_t* base, uint32_t colli) {
    if (!IsValidGuestPtr(colli, 0x89u))
        return false;
    if (ppc_ld16(base, colli + 0x0u) != 4u || ppc_ld16(base, colli + 0xAu) != 1u)
        return false;
    const uint32_t info = ppc_ld32(base, colli + 0x10u);
    if (!IsValidGuestPtr(info, 0x30u) || !IsBalloonInfoHeader(base, info))
        return false;
    return ppc_ld8(base, colli + 0x88u) == kTeamBlastItemId;
}

bool IsItemboxInfo(uint8_t* base, uint32_t info) {
    return ppc_ld8(base, info + 0u) == 21u && ppc_ld8(base, info + 1u) == 0u && ppc_ld8(base, info + 2u) == 0xFFu &&
           ppc_ld8(base, info + 3u) == 0xE0u && ppc_ld32(base, info + 4u) == 0u &&
           ppc_ld32(base, info + 8u) == 0u && ppc_ld32(base, info + 0xCu) == 0x41100000u &&
           ppc_ld32(base, info + 0x10u) == 0u && ppc_ld32(base, info + 0x14u) == 0x41000000u;
}

bool IsLiveTeamBlastItembox(uint8_t* base, uint32_t colli, uint32_t param_ea) {
    if (colli < 0x80000030u || !IsValidGuestPtr(colli - 0x30u, 0xF0u))
        return false;
    if (ppc_ld16(base, colli + 0x0u) != 5u || ppc_ld16(base, colli + 0xAu) != 1u)
        return false;
    const uint32_t info = ppc_ld32(base, colli + 0x10u);
    if (!IsValidGuestPtr(info, 0x30u) || !IsItemboxInfo(base, info))
        return false;
    if (ppc_ld8(base, colli + 0x88u) != kTeamBlastItemId)
        return false;
    const uint32_t setdata = ppc_ld32(base, colli - 0x8u);
    return IsValidGuestPtr(setdata, 0x30u) && ppc_ld32(base, setdata + 0x2Cu) == param_ea;
}
}  // namespace

PPC_EXTERN_FUNC(sub_8003C200_orig);
void wrap_Init__7C_COLLIFP8CCL_INFOiUc(PPCContext& ctx, uint8_t* base) {
    const uint32_t colli = ctx.r[3];
    const uint32_t ccl_info = ctx.r[4];
    const uint32_t count = ctx.r[5];
    const uint32_t id = ctx.r[6];
    const bool is_tb = IsTeamBlastBalloonInit(base, colli, ccl_info, count, id);
    sub_8003C200_orig(ctx, base);
    if (is_tb && ctx.r[3] != 0xFFFFFFFFu) {
        {
            std::lock_guard<std::mutex> lock(g_tb_mutex);
            if (std::find(g_tb_balloon_collis.begin(), g_tb_balloon_collis.end(), colli) == g_tb_balloon_collis.end())
                g_tb_balloon_collis.push_back(colli);
        }
        if (sh::g_settings.nitpick_team_blast_homing)
            ppc_st16(base, colli + 0x8u, uint16_t(ppc_ld16(base, colli + 0x8u) | 0x40u));
    }
}

PPC_EXTERN_FUNC(sub_8003BF04_orig);
void wrap_fn_8003BF04(PPCContext& ctx, uint8_t* base) {
    const uint32_t colli = ctx.r[3];
    const uint32_t ccl_info = ctx.r[4];
    const uint32_t count = ctx.r[5];
    const uint32_t id = ctx.r[6];
    uint32_t param_ea = 0u;
    bool is_tb_box = false;
    if (id == 5u && count == 1u && colli >= 0x80000030u && IsValidGuestPtr(colli - 0x30u, 0xF0u) &&
        IsValidGuestPtr(ccl_info, 0x30u) && IsItemboxInfo(base, ccl_info) &&
        ppc_ld8(base, colli + 0x88u) == kTeamBlastItemId) {
        const uint32_t setdata = ppc_ld32(base, colli - 0x8u);
        if (IsValidGuestPtr(setdata, 0x30u)) {
            param_ea = ppc_ld32(base, setdata + 0x2Cu);
            if (IsValidGuestPtr(param_ea, 2u) && ppc_ld8(base, param_ea + 0u) == kTeamBlastItemId)
                is_tb_box = true;
        }
    }
    sub_8003BF04_orig(ctx, base);
    if (is_tb_box && ctx.r[3] != 0xFFFFFFFFu) {
        uint8_t orig_b1 = 0u;
        {
            std::lock_guard<std::mutex> lock(g_tb_mutex);
            auto it = std::find_if(g_tb_itemboxes.begin(), g_tb_itemboxes.end(),
                                   [param_ea](const TeamBlastItembox& e) { return e.param_ea == param_ea; });
            if (it != g_tb_itemboxes.end()) {
                it->colli = colli;
                orig_b1 = it->orig_b1;
            } else {
                orig_b1 = ppc_ld8(base, param_ea + 1u);
                if (orig_b1 != 0u)
                    g_tb_itemboxes.push_back({colli, param_ea, orig_b1});
            }
        }
        if (orig_b1 != 0u) {
            if (sh::g_settings.nitpick_team_blast_homing) {
                ppc_st8(base, param_ea + 1u, 0u);
                ppc_st32(base, colli + 0xBCu, 0u);
            } else {
                ppc_st8(base, param_ea + 1u, orig_b1);
                ppc_st32(base, colli + 0xBCu, uint32_t(int32_t(int8_t(orig_b1))));
            }
        }
    }
}

void sh::ApplyTeamBlastHoming() {
    if (!sh::StageLoaded()) {
        std::lock_guard<std::mutex> lock(g_tb_mutex);
        g_tb_balloon_collis.clear();
        g_tb_itemboxes.clear();
        return;
    }
    const bool on = sh::g_settings.nitpick_team_blast_homing;
    std::lock_guard<std::mutex> lock(g_tb_mutex);
    for (size_t i = 0; i < g_tb_balloon_collis.size();) {
        const uint32_t colli = g_tb_balloon_collis[i];
        if (!IsLiveTeamBlastBalloon(g_base, colli)) {
            g_tb_balloon_collis[i] = g_tb_balloon_collis.back();
            g_tb_balloon_collis.pop_back();
            continue;
        }
        const uint16_t fl = ppc_ld16(g_base, colli + 0x8u);
        ppc_st16(g_base, colli + 0x8u, uint16_t(on ? (fl | 0x40u) : (fl & ~0x40u)));
        ++i;
    }
    for (size_t i = 0; i < g_tb_itemboxes.size();) {
        TeamBlastItembox& entry = g_tb_itemboxes[i];
        if (!IsValidGuestPtr(entry.param_ea, 2u) || ppc_ld8(g_base, entry.param_ea + 0u) != kTeamBlastItemId) {
            g_tb_itemboxes[i] = g_tb_itemboxes.back();
            g_tb_itemboxes.pop_back();
            continue;
        }
        ppc_st8(g_base, entry.param_ea + 1u, on ? 0u : entry.orig_b1);
        if (entry.colli != 0u && IsLiveTeamBlastItembox(g_base, entry.colli, entry.param_ea)) {
            ppc_st32(g_base, entry.colli + 0xBCu, on ? 0u : uint32_t(int32_t(int8_t(entry.orig_b1))));
            if (!on) {
                const uint16_t fl = ppc_ld16(g_base, entry.colli + 0x8u);
                ppc_st16(g_base, entry.colli + 0x8u, uint16_t(fl & ~0x40u));
            }
        } else {
            entry.colli = 0u;
        }
        ++i;
    }
}

namespace sh {
void RelLinked(uint32_t header, uint32_t bss);
void RelUnlinked(uint32_t header);
}

// OSLink(module, bss): record where each section of the module lives before the guest relocates it.
void hook_OSLink(PPCContext& ctx, uint8_t*) { sh::RelLinked(ctx.r[3], ctx.r[4]); }
void hook_OSUnlink(PPCContext& ctx, uint8_t*) {
    sh::RelUnlinked(ctx.r[3]);
    if (!sh::StageLoaded()) {
        std::lock_guard<std::mutex> lock(g_tb_mutex);
        g_tb_balloon_collis.clear();
        g_tb_itemboxes.clear();
    }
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

// Loading without a picture: menu loads advance one step per game frame, and the game's
// per-frame tick (fn_8001D718: perf, VIWaitForRetrace, pads) waits a VI retrace even when the
// frame drew nothing, so on PC, with instant disc reads, title -> menus, file select and team
// select froze 4-6 frames (~66-85 ms). A tick that follows an undrawn frame makes the next
// retrace fire at once; drawn frames keep the real 60 Hz. (Also speeding CRI's file server,
// adxm_fs_proc, measured worse.) SH_REAL_LOAD_PACING=1 keeps the console pacing.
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
    if (vi_frame < 0x80000000u || vi_frame >= 0x81800000u)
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

// CRI's file server (adxm_fs_proc: `while (act) { VIWaitForRetrace(); SVM_ExecSvrFs(); }`) streams the
// boot's SH_VOICE_E.afs table one 2 KB sector per vsync (19 sectors, ~320 ms on the static logo screen)
// while main polls GetDvdreadingStatus. The DVD read and its interrupt complete at once here, yet extra
// SVM_ExecSvrFs / SVM_ExecSvrMwIdle passes in the same vsync (tried at VIWaitForRetrace / OSSuspendThread
// entry with interrupts on, and inside OSSleepThread) issue no further read: the ADXSTM/ADXF chain only
// moves on at the next vsync. Left at console pacing (2026-11-29, see PENDIENTES 35c).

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
void hle_Expand2__FPvPv(PPCContext& ctx, uint8_t* base) { ctx.r[3] = Prs(ctx, base, ctx.r[3], ctx.r[4], nullptr); }
#endif
