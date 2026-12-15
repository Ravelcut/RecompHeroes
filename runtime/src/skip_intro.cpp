// Boot straight to the main menu (option "Saltar logos y pantalla de inicio", category Otros, default
// off; tests: SH_SKIP_INTRO=1). Diagnostics: SH_TITLE_LOG=1 logs the advertiseD ADV_TITLE task state.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "native_menu.h"
#include "ppc_recomp_shared.h"
#include "runtime.h"

extern "C" void aurora_quitdlg_set_query(int (*query)());       // pc_menu_quit.inc
extern "C" void aurora_quitdlg_set_east_query(int (*query)());  // pc_menu_quit.inc

namespace sh {
namespace {
constexpr uint32_t kMem1 = 0x80000000u;
constexpr uint32_t kModeSwitchPtr = 0x8042C180u;  // MODESWITCH*: +0x38 mode (0/1/4 menus, 2 Action, 5 movie)

struct Task {
    const char* name;
    uint32_t str = 0;  // address of the class name string in advertiseD's data
    uint32_t obj = 0;  // the live task (0 none)
};
Task g_tasks[] = {{"ADV_TITLE"}, {"ADV_FILESELECT"}, {"ADV_MAINMENU"}};
// g_tasks: guest thread (SkipIntroFrame) and render thread (TitleQuitPhase, on a Back press).
std::mutex g_tasksMutex;

uint32_t FindString(const char* s) {
    const size_t n = std::strlen(s) + 1;
    const uint8_t* m = g_base + kMem1;
    for (uint32_t off = 0; off + n < kMem1Size; off += 4)
        if (m[off] == uint8_t(s[0]) && std::memcmp(m + off, s, n) == 0)
            return kMem1 + off;
    return 0;
}

// A task object starts with its class name pointer and has its vtable (in the module's data, just
// after the names) at +0x18. One pass over MEM1 for all the missing tasks (~3 ms), the module's own
// data skipped.
void FindObjects() {
    for (uint32_t ea = kMem1; ea + 0x800 < kMem1 + kMem1Size; ea += 4) {
        const uint32_t v = Read32(ea);
        for (Task& t : g_tasks) {
            if (t.obj != 0 || t.str == 0 || v != t.str || (ea > t.str - 0x20000 && ea < t.str + 0x20000))
                continue;
            const uint32_t vt = Read32(ea + 0x18);
            if (vt > t.str && vt - t.str < 0x2000)
                t.obj = ea;
        }
    }
}

// Keeps g_tasks up to date: a cheap check per frame, a scan every `period` frames while one is missing.
void Track(unsigned frame, unsigned period) {
    bool missing = false;
    for (Task& t : g_tasks) {
        if (t.str != 0 && std::memcmp(g_base + t.str, t.name, std::strlen(t.name) + 1) != 0)
            t.str = 0;  // advertiseD unlinked / moved
        if (t.obj != 0 && (t.str == 0 || Read32(t.obj) != t.str))
            t.obj = 0;
        missing |= t.obj == 0 && t.str != 0;
    }
    if ((!missing && g_tasks[0].str != 0) || frame % period != 0)
        return;
    if (g_tasks[0].str == 0) {  // the names sit together in advertiseD's data
        const uint32_t first = FindString(g_tasks[0].name);
        if (first == 0)
            return;
        for (Task& t : g_tasks) {
            for (uint32_t ea = first; ea < first + 0x1000; ea += 4)
                if (std::memcmp(g_base + ea, t.name, std::strlen(t.name) + 1) == 0) {
                    t.str = ea;
                    break;
                }
        }
    }
    FindObjects();
}

uint16_t g_buttons = 0;  // pressed on pad 1 this frame (SkipIntroButtons)
bool g_done = false;     // reached the main menu (or gave up): never again this run

// The option (skip_intro, "Saltar logos") only skips the boot logos and stops at PRESS START; the
// test variable SH_SKIP_INTRO also presses START and opens the first save (to the main menu).
bool g_full = false;
bool Wanted() {
    static const char* e = std::getenv("SH_SKIP_INTRO");
    if (e != nullptr && *e) {
        g_full = *e != '0';
        return g_full;
    }
    return g_settings.skip_intro;
}

// Title task (ADV_TITLE): +0x28 mode / +0x2C next mode (5 logos, 6 PRESS START, 3/2 leaving),
// +0x80 = 1 once START is accepted.
// The game starts the title theme as the logos' timeline ends: skipped logos need it started here.
void StartTitleTheme(PPCContext& ctx, uint8_t* base) {
    const uint32_t sng = g_rel_sec[1][6] + 0x250u;  // ADV_TITLE's "SNG_TITLE2.ADX"
    if (!menu::IsRam(sng) || std::memcmp(base + sng, "SNG_TITLE2.ADX", 15) != 0)
        return;
    PPCContext sub = ctx;
    menu::GuestFrame f(sub);
    sub.r[3] = sng;
    sub_800CCC6C(sub, base);  // PlayBGM(adx)
}

void DriveTitle(const Task& t, PPCContext& ctx, uint8_t* base) {
    const uint32_t mode = Read32(t.obj + 0x28), next = Read32(t.obj + 0x2C);
    if (mode == 5 && next == 5) {
        Write32(t.obj + 0x2C, 6);  // logos over: what the game does when their timeline ends
        StartTitleTheme(ctx, base);
        Log("skip_intro: logos skipped");
        if (!g_full)
            g_done = true;  // "Saltar logos": the player takes it from PRESS START
    } else if (mode == 6 && next == 6) {  // PRESS START (+0x80 = 1 once pressed)
        static unsigned n = 0;
        g_buttons = (n++ & 7u) < 4u ? 0x1000u : 0u;  // START, pressed and released
    }
}
// A presses (4 frames down) on a screen that has been still for 20 frames, again every 30 frames
// while it stays (screens ignore input while they fade in).
void PressA(uint32_t screen) {
    static uint32_t s_screen = ~0u;
    static unsigned s_still = 0;
    if (screen != s_screen) {
        s_screen = screen;
        s_still = 0;
    }
    ++s_still;
    if (s_still >= 20 && (s_still - 20) % 30 < 4)
        g_buttons = 0x100u;
}

// File select (ADV_FILESELECT): +0x28 / +0x2C screen (7 file list, 16 Start/Delete/Cancel box on a
// file with data, 9 loading, 13 "load complete, press A", 2 leaving), +0xA0 the file under the
// cursor (where the game put it), +0x84 the card manager: its word at +0xD8 + 4 * file is the
// file's status (read like the game's fn_801248E8). Only a file that holds a save
// is opened, with the box's first line (Start, the default); anything else is left to the player.
void DriveFileSelect(const Task& t) {
    const uint32_t mode = Read32(t.obj + 0x28), next = Read32(t.obj + 0x2C);
    if (mode != next)
        return;
    switch (mode) {
        case 7: {
            const uint32_t mgr = Read32(t.obj + 0x84);
            const uint32_t file = Read32(t.obj + 0xA0);
            if (mgr < kMem1 || mgr >= kMem1 + kMem1Size || file >= 99u) {
                return;
            }
            const uint32_t status = Read32(mgr + 0xD8u + file * 4u);
            // 2: not looked at yet (the list resolves it on the first input; A on it then opens the
            // right box, 16 or 17), 1: a save, 0: empty.
            if (status != 1u && status != 2u) {
                static bool logged = false;
                if (!logged) {
                    logged = true;
                    Log("skip_intro: file %u has no save (status %u): left to the player", file + 1, status);
                }
                g_done = true;
                return;
            }
            PressA(7);
            break;
        }
        case 16:  // Start / Delete / Cancel on a save: Start (the default line)
        case 13:  // load complete, press A
            PressA(mode);
            break;
        case 17:  // Start / Cancel on an empty file (a new game): left to the player
            Log("skip_intro: file %u is empty: left to the player", Read32(t.obj + 0xA0) + 1);
            g_done = true;
            break;
        default:
            break;
    }
}
}  // namespace

uint16_t SkipIntroButtons() { return g_buttons; }

// Back-to-quit dialog (aurora pc_menu_quit.inc asks on a Back press, render thread): 1 the title
// (boot logos, PRESS START), 2 an attract demo (a stage with the MODESWITCH demo flag 0x18), 0
// anywhere else. The title task must be in mode 5 / 6 with START not taken (+0x80) and no file
// select / main menu task alive (a freed title task keeps its last mode 2 / 3 or +0x80 = 1).
int TitleQuitPhase() {
    const uint32_t ms = Read32(kModeSwitchPtr);
    if (ms < kMem1 || ms + 0x40u >= kMem1 + kMem1Size)
        return 0;
    if (StageLoaded())
        return g_base[ms + 0x18u] != 0 ? 2 : 0;
    if (MovieLoaded())
        return 0;
    std::lock_guard lk{g_tasksMutex};
    Track(0, 1);  // a missing task: one MEM1 pass (~3 ms), only on the press
    const uint32_t t = g_tasks[0].obj;
    if (t == 0 || g_tasks[1].obj != 0 || g_tasks[2].obj != 0)
        return 0;
    const uint32_t mode = Read32(t + 0x28), next = Read32(t + 0x2C);
    return (mode == 5 || mode == 6) && next == mode && Read32(t + 0x80) == 0 ? 1 : 0;
}

void SkipIntroFrame(PPCContext& ctx, uint8_t* base) {
    static const bool log = std::getenv("SH_TITLE_LOG") != nullptr;
    static const bool registered = (aurora_quitdlg_set_query(&TitleQuitPhase),
                                    aurora_quitdlg_set_east_query([]() -> int {
                                        // port 0 may be the keyboard alone (coop.cpp): then player 2's pad
                                        return MenuEastIsBackForPort(0) || MenuEastIsBackForPort(1) ? 1 : 0;
                                    }),
                                    true);
    (void)registered;
    g_buttons = 0;
    static const bool wanted = Wanted();  // decided at boot: turning the option on later does nothing
    const bool drive = !g_done && wanted;
    // "Saltar logos": going back from the main menu to the title skips the logos again, not only at boot.
    const bool relogos = !drive && wanted && !g_full;
    if (!log && !drive && !relogos)
        return;
    static unsigned frame = 0;
    ++frame;
    std::lock_guard lk{g_tasksMutex};
    if (StageLoaded() || MovieLoaded()) {  // past the title (a video: debug player, story)
        g_done = true;
        return;
    }
    Track(frame, drive || relogos ? 8u : 30u);
    if (relogos && g_tasks[0].obj != 0 && Read32(g_tasks[0].obj + 0x28) == 5 && Read32(g_tasks[0].obj + 0x2C) == 5) {
        Write32(g_tasks[0].obj + 0x2C, 6);
        StartTitleTheme(ctx, base);
        Log("skip_intro: logos skipped (back to the title)");
    }
    if (drive) {
        if (g_tasks[2].obj != 0) {
            g_done = true;  // main menu
            Log("skip_intro: main menu at %.2f s", double(TimebaseNow()) / double(kTimebaseHz));
        } else if (g_tasks[1].obj != 0) {
            DriveFileSelect(g_tasks[1]);
        } else if (g_tasks[0].obj != 0) {
            DriveTitle(g_tasks[0], ctx, base);
        }
        if (frame > 60 * 60)
            g_done = true;  // safety: never drive past the first minute
    }
    if (!log)
        return;
    const uint32_t ms = Read32(kModeSwitchPtr);
    const uint32_t mode = ms ? Read32(ms + 0x38u) : ~0u;
    static uint32_t last[32] = {};
    uint32_t cur[32] = {mode};
    const uint32_t offs[] = {0x28, 0x2C, 0x80, 0x84, 0x88, 0xA0, 0xA8};  // 0x84 changes every frame on the title
    int n = 1;
    for (const Task& t : g_tasks) {
        cur[n++] = t.obj;
        for (uint32_t o : offs)
            cur[n++] = t.obj ? Read32(t.obj + o) : 0;
    }
    if (std::memcmp(cur, last, sizeof cur) != 0) {
        char buf[512];
        int p = std::snprintf(buf, sizeof buf, "title: f%u %.2fs ms_mode %u", frame, double(TimebaseNow()) / 40500000.0, cur[0]);
        for (int i = 0; i < 3; ++i) {
            const uint32_t* c = cur + 1 + i * 8;
            if (c[0] == 0)
                continue;
            p += std::snprintf(buf + p, sizeof buf - p, " | %s %08X m%d s%d 80=%X 84=%X 88=%X A0=%d A8=%d",
                               g_tasks[i].name + 4, c[0], int(c[1]), int(c[2]), c[3], c[4], c[5], int(c[6]), int(c[7]));
        }
        if (const uint32_t fs = g_tasks[1].obj) {
            const uint32_t mgr = Read32(fs + 0x84);
            if (mgr >= kMem1 && mgr < kMem1 + kMem1Size)
                p += std::snprintf(buf + p, sizeof buf - p, " | files %u %u %u %u (%08X)", Read32(mgr + 0xD8),
                                   Read32(mgr + 0xDC), Read32(mgr + 0xE0), Read32(mgr + 0xE4), mgr);
        }
        Log("%s", buf);
        std::memcpy(last, cur, sizeof cur);
    }
}
}  // namespace sh

