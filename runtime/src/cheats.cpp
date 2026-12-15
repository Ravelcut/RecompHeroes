// Otros > Trucos: keyboard cheats, each one only while its toggle is on (settings cheat_f4 / _f12 /
// _f5 / _f10, all off by default). F4 free camera, F12 full Team Blast, F5 instant win, F10 hide the 2D.
#include <SDL3/SDL_keyboard.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "ppc_recomp_shared.h"
#include "runtime.h"

extern "C" void aurora_set_fps_overlay(bool enabled);

namespace sh {
bool g_cheat_hide_ui = false;  // F10: the game's 2D and the FPS counter hidden

namespace {
// Calls a guest function with up to 3 arguments from inside a hook, keeping the caller's registers.
uint32_t Call(PPCContext& ctx, uint32_t fn, uint32_t a0, uint32_t a1 = 0, uint32_t a2 = 0) {
    PPCContext saved = ctx;
    ctx.r[3] = a0;
    ctx.r[4] = a1;
    ctx.r[5] = a2;
    ctx.lr = 0;
    CallGuest(ctx, fn);
    const uint32_t ret = uint32_t(ctx.r[3]);
    ctx = saved;
    return ret;
}

// Edge-triggered; SDL keeps the keyboard state of our focused window only.
bool KeyPressed(int sc) {
    static bool down[SDL_SCANCODE_COUNT];
    int n = 0;
    const bool* keys = SDL_GetKeyboardState(&n);
    const bool now = keys != nullptr && sc < n && keys[sc];
    const bool hit = now && !down[sc];
    down[sc] = now;
    return hit;
}

int EnvInt(const char* name, int def) {
    const char* v = std::getenv(name);
    return v != nullptr ? std::atoi(v) : def;
}

float ReadF(uint32_t ea) {
    const uint32_t b = Read32(ea);
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}

constexpr uint32_t kManager = 0x8029C310u;
constexpr uint32_t kSetGoalAction = 0x80019898u;  // (Action, teamNo): stage clear (mode 5/7 only)
}  // namespace

namespace {
struct FreecamPad {
    uint16_t buttons = 0;
    float sx = 0, sy = 0, cx = 0, cy = 0, tl = 0, tr = 0;
};
struct Freecam {
    bool on = false, ready = false;  // ready: pose taken from the game's camera
    float pos[3] = {}, yaw = 0, pitch = 0;
    float rightSign = 1, upSign = 1;  // the game's camera frame axes against ours
    uint32_t frame = 0;
    FreecamPad pad;
    uint16_t lastButtons = 0;
} s_fc;
constexpr uint32_t kDefaultCamera = 0x8042C32Cu;      // MObject::pDefaultCamera
constexpr uint32_t kCameraTask = 0x8042C1F8u;         // camera task, +0x28 = the stage's RwCamera
constexpr uint32_t kFrameUpdateObjects = 0x8019E880u;  // RwFrameUpdateObjects
constexpr uint16_t kPadA = 0x100u, kPadZ = 0x10u, kPadR = 0x20u, kPadL = 0x40u, kPadX = 0x400u, kPadY = 0x800u;

float Axis(int v) {  // s8 stick -> -1..1 with a dead zone
    const float f = std::clamp(float(v) / 100.0f, -1.0f, 1.0f);
    return std::fabs(f) < 0.15f ? 0.0f : (f - std::copysign(0.15f, f)) / 0.85f;
}
void WriteF(uint32_t ea, float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    Write32(ea, u);
}
// View direction from yaw / pitch; side = upWorld x at (horizontal), up = at x side.
// Team leader: team +0x3A is the leader's role (0..2), +0x114 the members by role (the game's
// SearchTheNearestLeaderPlayer reads the same fields). 0 = no valid leader.
uint32_t TeamLeader(uint32_t team) {
    if (!IsGuestRam(team))
        return 0u;
    const int role = int(int8_t(ppc_ld8(g_base, team + 0x3Au)));
    if (role < 0 || role > 2)
        return 0u;
    const uint32_t lead = Read32(team + 0x114u + uint32_t(role) * 4u);
    return IsGuestRam(lead) && Read32(lead + 0x9B8u) == team ? lead : 0u;
}
// Free camera Y: the character player 1 controls (0x802AD070[0] is the team's Speed member whatever
// the formation; its +0x9B8 is the team).
uint32_t FreecamLeader() {
    const uint32_t base = Read32(0x802AD070u);
    return IsGuestRam(base) ? TeamLeader(Read32(base + 0x9B8u)) : 0u;
}

void FreecamAxes(float at[3], float side[3], float up[3]) {
    const float cp = std::cos(s_fc.pitch);
    at[0] = cp * std::sin(s_fc.yaw);
    at[1] = std::sin(s_fc.pitch);
    at[2] = cp * std::cos(s_fc.yaw);
    const float l = std::max(1e-6f, std::sqrt(at[0] * at[0] + at[2] * at[2]));
    side[0] = at[2] / l;
    side[1] = 0.0f;
    side[2] = -at[0] / l;
    up[0] = at[1] * side[2];
    up[1] = at[2] * side[0] - at[0] * side[2];
    up[2] = -at[1] * side[0];
}
void FreecamToggle(bool on) {
    s_fc.on = on;
    s_fc.ready = false;
    Log("cheat: freecam %s", on ? "on (pad 1 = camara, F4 sale; START pausa)" : "off");
}
// Once per displayed frame: inputs -> pose (time based, any frame rate).
void FreecamFrame() {
    using clock = std::chrono::steady_clock;
    static clock::time_point last = clock::now();
    const clock::time_point now = clock::now();
    const float dt = std::min(0.1f, std::chrono::duration<float>(now - last).count());
    last = now;
#ifdef SH_DEBUG_TOOLS  // test aids (debugHeroes)
    static int envWait = EnvInt("SH_DBG_FREECAM", 0);  // N: on N frames after the player exists
#endif
    static uint32_t lastPl = 0;
    const uint32_t pl = Read32(0x802AD070u);
    if (pl != lastPl) {  // new stage: the pose starts again from the game's view
        lastPl = pl;
        s_fc.ready = false;
        if (pl == 0u && s_fc.on)  // out of the stage (menus, results): give pad 1 back
            FreecamToggle(false);
    }
#ifdef SH_DEBUG_TOOLS  // test aids (debugHeroes)
    if (envWait > 0 && pl != 0u && --envWait == 0)
        FreecamToggle(true);
    // SH_DBG_START=stage,team,x,y,z[,angle[,mode]]: the stage start table (main.dol data, 4 teams x 0x1C per stage:
    // pos, angle, mode) gets that start for that stage/team (tests: begin at a spot of the stage).
    static const char* s_start = std::getenv("SH_DBG_START");
    if (s_start != nullptr && pl == 0u) {
        int st = -1, tm = 0, ang = -1, mode = -1;
        float v[3] = {};
        if (std::sscanf(s_start, "%d,%d,%f,%f,%f,%d,%d", &st, &tm, &v[0], &v[1], &v[2], &ang, &mode) >= 5 && tm >= 0 && tm < 4)
            for (uint32_t a = 0x8024F000u; a < 0x80251000u; a += 4u) {
                const uint32_t r = Read32(a + 0x10u);
                if (Read32(a) != (uint32_t)st || (r != 0x8000u && r != 0xFFFF8000u && r != 0u))
                    continue;
                const uint32_t e = a + 4u + 0x1Cu * (uint32_t)tm;
                for (int i = 0; i < 3; ++i)
                    WriteF(e + 4u * i, v[i]);
                if (ang >= 0)
                    Write32(e + 12u, (uint32_t)ang);
                if (mode >= 0)  // 2 = jump in from above (most stages), 0 = stand there
                    Write32(e + 20u, (uint32_t)mode);
                static bool logged = false;
                if (!logged) {
                    logged = true;
                    Log("cheat: start: etapa %d equipo %d en %.0f %.0f %.0f (tabla %08X)", st, tm, v[0], v[1], v[2], a);
                }
                break;
            }
    }
    if (s_start != nullptr && IsGuestRam(pl)) {
        static int t = 0;  // where the leader really is after the start
        if (++t == 1 || t == 60 || t == 180 || t == 360)
            Log("cheat: start: lider en %.0f %.0f %.0f (frame %d)", ReadF(pl + 0x708u), ReadF(pl + 0x70Cu),
                ReadF(pl + 0x710u), t);
    }
    // SH_DBG_SCORE=<frames>[,types]: that many game frames into the stage, fill the team's score popup
    // list (team object *0x80303DC8: 8 slots, +0x24C type -> score 0x8024EF18 [0 200 400 800 1000 2000],
    // +0x254 frames shown (cleared at 127), +0x25C member) with 1000 800 800 800 (HUD tests, #30).
    static const char* s_score = std::getenv("SH_DBG_SCORE");
    if (s_score != nullptr && IsGuestRam(pl)) {
        static int f = 0;
        if (++f == std::atoi(s_score)) {
            const uint32_t team = Read32(0x80303DC8u);
            const char* types = std::strchr(s_score, ',') ? std::strchr(s_score, ',') + 1 : "4333";
            if (IsGuestRam(team)) {
                for (uint32_t i = 0; i < 8u; ++i) {
                    const uint8_t ty = types[i] >= '1' && types[i] <= '5' ? uint8_t(types[i] - '0') : 0u;
                    ppc_st8(g_base, team + 0x24Cu + i, ty);
                    ppc_st8(g_base, team + 0x254u + i, 0u);
                    ppc_st8(g_base, team + 0x25Cu + i, uint8_t(i % 3u));
                    if (ty == 0u)
                        break;
                }
                Log("cheat: score: carteles %s en %08X", types, team);
            }
        }
    }
    // SH_DBG_POSLOG=1: leader position every game frame with the wall clock -> poslog.txt (speed tests: the same
    // run at 60 and at >60 fps must move the same per game frame and keep 60 game frames per second).
    static FILE* s_pos = EnvInt("SH_DBG_POSLOG", 0) != 0 ? std::fopen("poslog.txt", "w") : nullptr;
    if (s_pos != nullptr && IsGuestRam(pl)) {
        static const clock::time_point t0 = now;
        static uint32_t n = 0;
        std::fprintf(s_pos, "%u %.2f %.2f %.2f %.2f %08X\n", n++, std::chrono::duration<double, std::milli>(now - t0).count(),
                     ReadF(pl + 0x708u), ReadF(pl + 0x70Cu), ReadF(pl + 0x710u), Read32(0x8042CC7Cu));
        if ((n & 63u) == 0u)
            std::fflush(s_pos);
    }
#endif
    if (g_settings.cheat_f4 && KeyPressed(SDL_SCANCODE_F4))
        FreecamToggle(!s_fc.on);
    if (!s_fc.on || !s_fc.ready)
        return;
    const FreecamPad p = s_fc.pad;
    const uint16_t pressed = p.buttons & ~s_fc.lastButtons;
    s_fc.lastButtons = p.buttons;
    const float look = 2.2f * dt;  // rad/s at full C stick
    s_fc.yaw -= p.cx * look;
    s_fc.pitch = std::clamp(s_fc.pitch + p.cy * look, -1.55f, 1.55f);
    float speed = 450.0f * dt;  // units/s
    if (p.buttons & kPadZ)
        speed *= 4.0f;
    if (p.buttons & kPadA)
        speed *= 10.0f;  // turbo (South), stacks with Z
    if (p.buttons & kPadX)
        speed *= 0.25f;
    float at[3], side[3], up[3];
    FreecamAxes(at, side, up);
    const float rise = std::max(p.tr, (p.buttons & kPadR) ? 1.0f : 0.0f) -
                       std::max(p.tl, (p.buttons & kPadL) ? 1.0f : 0.0f);
    for (int i = 0; i < 3; ++i)  // side points to the screen's left (right-handed world)
        s_fc.pos[i] += speed * (at[i] * p.sy - side[i] * p.sx);
    s_fc.pos[1] += speed * rise;
    if (pressed & kPadY) {
        const uint32_t pl = FreecamLeader();
        if (IsGuestRam(pl)) {
            for (int i = 0; i < 3; ++i) {
                WriteF(pl + 0x708u + 4u * i, s_fc.pos[i]);
                WriteF(pl + 0x7C0u + 4u * i, 0.0f);  // speed vector: arrives standing still
            }
            Log("cheat: freecam: lider a %.0f %.0f %.0f", s_fc.pos[0], s_fc.pos[1], s_fc.pos[2]);
        }
    }
}
}  // namespace

bool CheatFreecamPad(uint16_t buttons, int sx, int sy, int cx, int cy, int tl, int tr) {
    if (!s_fc.on)
        return false;
    auto trig = [](int v) { return v < 30 ? 0.0f : std::min(1.0f, float(v - 30) / 170.0f); };
    s_fc.pad = FreecamPad{buttons, Axis(sx), Axis(sy), Axis(cx), Axis(cy), trig(tl), trig(tr)};
    return true;
}

void CheatFreecamApply(PPCContext& ctx, uint32_t camera) {
    if (!s_fc.on || camera == 0u)
        return;
    const uint32_t task = Read32(kCameraTask);  // the stage's camera, else the default one
    if (camera != (task != 0u ? Read32(task + 0x28u) : Read32(kDefaultCamera)))
        return;
    const uint32_t frame = Read32(camera + 4u);
    if (!IsGuestRam(frame))
        return;
    if (!s_fc.ready || frame != s_fc.frame) {  // start from the game's view (its frame's LTM)
        const uint32_t m = frame + 0x50u;
        const float r[3] = {ReadF(m), ReadF(m + 4u), ReadF(m + 8u)};
        const float u[3] = {ReadF(m + 0x10u), ReadF(m + 0x14u), ReadF(m + 0x18u)};
        const float a[3] = {ReadF(m + 0x20u), ReadF(m + 0x24u), ReadF(m + 0x28u)};
        for (int i = 0; i < 3; ++i)
            s_fc.pos[i] = ReadF(m + 0x30u + 4u * i);
        if (s_fc.pos[0] == 0.0f && s_fc.pos[1] == 0.0f && s_fc.pos[2] == 0.0f)
            return;  // not placed yet (stage start): the game's view this frame, the pose later
        s_fc.pitch = std::asin(std::clamp(a[1], -1.0f, 1.0f));
        s_fc.yaw = std::atan2(a[0], a[2]);
        float at[3], side[3], up[3];
        FreecamAxes(at, side, up);
        s_fc.rightSign = r[0] * side[0] + r[2] * side[2] >= 0.0f ? 1.0f : -1.0f;
        s_fc.upSign = u[0] * up[0] + u[1] * up[1] + u[2] * up[2] >= 0.0f ? 1.0f : -1.0f;
        s_fc.frame = frame;
        s_fc.ready = true;
        s_fc.lastButtons = 0xFFFFu;  // a START still held does not leave at once
#ifdef SH_DEBUG_TOOLS  // test aids (debugHeroes)
        // SH_DBG_FREECAM_POSE=x,y,z,yaw,pitch (degrees; pitch < 0 looks down): a fixed view instead of the
        // game's (with SH_DBG_FREECAM; the same frame in A/B captures).
        static const char* s_pose = std::getenv("SH_DBG_FREECAM_POSE");
        float pose[5];
        if (s_pose != nullptr &&
            std::sscanf(s_pose, "%f,%f,%f,%f,%f", &pose[0], &pose[1], &pose[2], &pose[3], &pose[4]) == 5) {
            for (int i = 0; i < 3; ++i)
                s_fc.pos[i] = pose[i];
            s_fc.yaw = pose[3] * 0.0174532925f;
            s_fc.pitch = std::clamp(pose[4] * 0.0174532925f, -1.55f, 1.55f);
        }
#endif
        Log("cheat: freecam: camara %08X frame %08X raiz %08X pos %.0f %.0f %.0f giro %.0f inclinacion %.0f ejes %+.0f %+.0f",
            camera, frame, Read32(frame + 0xA0u), s_fc.pos[0], s_fc.pos[1], s_fc.pos[2], s_fc.yaw * 57.29578f,
            s_fc.pitch * 57.29578f, s_fc.rightSign, s_fc.upSign);
    }
    float at[3], side[3], up[3];
    FreecamAxes(at, side, up);
    const uint32_t m = frame + 0x10u;  // modelling matrix (the camera frame is a root)
    for (int i = 0; i < 3; ++i) {
        WriteF(m + 4u * i, s_fc.rightSign * side[i]);
        WriteF(m + 0x10u + 4u * i, s_fc.upSign * up[i]);
        WriteF(m + 0x20u + 4u * i, at[i]);
        WriteF(m + 0x30u + 4u * i, s_fc.pos[i]);
    }
    Write32(m + 0xCu, (Read32(m + 0xCu) & ~0x20000u) | 3u);  // orthonormal, not identity
    Call(ctx, kFrameUpdateObjects, frame);
}

// Once per game frame (hle.cpp).
void CheatsFrame(PPCContext& ctx) {
    // F12: player 1's Team Blast gauge full (the HUD then sets it ready)
    if (g_settings.cheat_f12 && KeyPressed(SDL_SCANCODE_F12)) {
        const uint32_t p1 = Read32(0x802AD070u), team = IsGuestRam(p1) ? Read32(p1 + 0x9B8u) : 0u;
        const uint32_t n = IsGuestRam(team) ? uint32_t(ppc_ld8(g_base, team + 0x38u)) : 0u;
        if (n < 4u && Read32(0x80303D84u + n * 4u) == 0u && Read32(0x80303D94u + n * 4u) != 0x42C80000u)
            Write32(0x80303D94u + n * 4u, 0x42C80000u);  // 100.0f
    }
    // F10: hide / show the game's 2D (HUD, stage title card, pause box) and the FPS counter.
    const bool hidden = g_cheat_hide_ui;
    if (!g_settings.cheat_f10)
        g_cheat_hide_ui = false;
    else if (KeyPressed(SDL_SCANCODE_F10))
        g_cheat_hide_ui = !g_cheat_hide_ui;
    if (g_cheat_hide_ui != hidden)
        aurora_set_fps_overlay(g_settings.show_fps && !g_cheat_hide_ui);
    // F5: stage clear, as reaching the goal.
    if (g_settings.cheat_f5 && KeyPressed(SDL_SCANCODE_F5))
        Call(ctx, kSetGoalAction, kManager, 0);
    // F4: free camera.
    if (!g_settings.cheat_f4 && s_fc.on)
        FreecamToggle(false);
    FreecamFrame();
}
}  // namespace sh
