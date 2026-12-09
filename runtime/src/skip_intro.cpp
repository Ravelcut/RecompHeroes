// Boot straight to the main menu (option "Saltar logos y pantalla de inicio", category Otros, default
// off; tests: SH_SKIP_INTRO=1). Diagnostics: SH_TITLE_LOG=1 logs the advertiseD ADV_TITLE task state.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "ppc_recomp_shared.h"
#include "runtime.h"

extern uint32_t g_rel_sec[64][32];
extern "C" int aurora_pcmenu_is_open(void);
extern "C" {
struct AuroraCutsceneSkipState {
    bool visible;
    bool hold_mode;
    float progress;
    int32_t style;
    bool is_credits;
    int32_t lang;
};
void aurora_set_cutscene_skip_state(const AuroraCutsceneSkipState* state);
}
PPC_EXTERN_FUNC(sub_800CB95C);  // StopBGM
PPC_EXTERN_FUNC(sub_800CCC6C);  // PlayBGM(const char* adx)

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

// Keeps g_tasks up to date: a cheap check per frame, a scan every `period` frames while missing.
// When need_all is false and ADV_TITLE or ADV_MAINMENU is already tracked, skip MEM1 scans.
void Track(unsigned frame, unsigned period, bool need_all) {
    bool missing = false;
    for (Task& t : g_tasks) {
        if (t.str != 0 && std::memcmp(g_base + t.str, t.name, std::strlen(t.name) + 1) != 0)
            t.str = 0;  // advertiseD unlinked / moved
        if (t.obj != 0 && (t.str == 0 || Read32(t.obj) != t.str))
            t.obj = 0;
        missing |= t.obj == 0 && t.str != 0;
    }
    if (!need_all && (g_tasks[0].obj != 0 || g_tasks[2].obj != 0))
        return;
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

bool IsRamAddr(uint32_t ea, uint32_t span = 0x40u) {
    return ea >= kMem1 && ea < kMem1 + kMem1Size - span;
}

void SkipActiveEvent(uint32_t ev) {
    const uint32_t scene_len = Read32(ev + 0x40u);
    if (scene_len == 0u)
        return;
    uint32_t end_scene = std::min<uint32_t>(Read32(ev + 0x2Cu), 15u);
    while (end_scene < 16u && Read32(ev + 0xE70u + end_scene * 0x14u) != 0u)
        ++end_scene;
    if (end_scene < 16u) {
        Write32(ev + 0x2Cu, end_scene);
        Write32(ev + 0x30u, scene_len);
    }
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
void StartTitleTheme(PPCContext& ctx, uint8_t* base) {
    const uint32_t sng_ea = g_rel_sec[1][6] + 0x250u;
    if (!IsRamAddr(sng_ea, 16u))
        return;
    if (std::memcmp(g_base + sng_ea, "SNG_TITLE2.ADX", 15) != 0)
        return;
    PPCContext sub = ctx;
    sub.r[3] = sng_ea;
    sub_800CCC6C(sub, base);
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
uint32_t ReadPad1Pressed() {
    if (aurora_pcmenu_is_open())
        return 0u;
    uint32_t port = Read32(0x802408F8u);
    if (port >= 4u)
        port = 0u;
    return Read32(0x8029BBD0u + port * 0x4Cu + 0x50u);
}
}  // namespace

uint16_t SkipIntroButtons() { return g_buttons; }

void SkipIntroFrame(PPCContext& ctx, uint8_t* base) {
    static const bool log = std::getenv("SH_TITLE_LOG") != nullptr;
    g_buttons = 0;
    const bool wanted = Wanted();
    const bool drive = !g_done && wanted;
    static unsigned frame = 0;
    ++frame;

    static bool s_was_movie = false;
    static bool s_skip_credits_pending = false;
    static unsigned s_cooldown = 0;
    static int s_hold_frames = 0;
    static int s_inject_start_frames = 0;
    static bool s_in_event = false;
    static unsigned s_event_cooldown = 0;
    constexpr int kHoldFrames = 50;  // ~0.83s at 60 FPS

    if (s_inject_start_frames > 0) {
        --s_inject_start_frames;
        g_buttons |= 0x1000u;
    }

    if (!MovieLoaded()) {
        s_was_movie = false;
        s_skip_credits_pending = false;
        s_cooldown = 0;
    }

    auto publish_prompt = [](bool visible, bool hold_mode, int hold_frames, uint32_t port, bool is_credits) {
        AuroraCutsceneSkipState st{};
        st.visible = visible && g_settings.cutscene_skip_prompt;
        st.hold_mode = hold_mode;
        st.progress = hold_mode ? std::clamp(float(hold_frames) / float(kHoldFrames), 0.f, 1.f) : 0.f;
        st.style = ActiveButtonStyle(port);
        st.is_credits = is_credits;
        st.lang = std::clamp(g_settings.language, 0, 4);
        aurora_set_cutscene_skip_state(&st);
    };

    uint32_t port = Read32(0x802408F8u);
    if (port >= 4u)
        port = 0u;

    if (StageLoaded() || MovieLoaded()) {
        g_done = true;
        if (MovieLoaded() && g_rel_sec[17][7] != 0u) {
            s_hold_frames = 0;
            s_in_event = false;
            if (!s_was_movie) {
                s_was_movie = true;
                s_skip_credits_pending = false;
                s_cooldown = 15u;
            }
            if (s_cooldown > 0u)
                --s_cooldown;
            const uint32_t pressed = (s_cooldown == 0u) ? ReadPad1Pressed() : 0u;

            const uint32_t end_ctrl = g_rel_sec[17][7] + 0x20u;
            bool prompt_on = false;
            bool prompt_credits = false;
            if (end_ctrl >= kMem1 && end_ctrl < kMem1 + kMem1Size - 0x40u) {
                const uint32_t mwply = Read32(end_ctrl + 0x0u);
                const uint32_t state = Read32(end_ctrl + 0x4u);
                const uint32_t in_credits = Read32(end_ctrl + 0x14u);
                const uint32_t movie_id = Read32(0x803EC340u + 0x4u);
                const uint32_t ms = Read32(kModeSwitchPtr);
                const uint32_t ms_mode =
                    (ms >= kMem1 && ms < kMem1 + kMem1Size - 0x40u) ? Read32(ms + 0x38u) : 0u;
                const bool is_ending_credits = (state == 0u && in_credits != 0u) || state == 3u;
                const bool is_ending_fmv = state == 0u && in_credits == 0u && mwply != 0u && ms_mode == 5u &&
                                           movie_id < 29u && Read32(0x8028CC38u + movie_id * 0x18u + 0x14u) != 0u;
                const bool is_normal_fmv = state == 0u && in_credits == 0u && mwply != 0u && !is_ending_fmv;

                if (is_normal_fmv) {
                    prompt_on = true;
                } else if (g_settings.skip_ending_credits && is_ending_fmv) {
                    prompt_on = true;
                    if ((pressed & 0x1000u) != 0u) {
                        Write32(end_ctrl + 0x24u, 0u);
                        s_cooldown = 20u;
                        Log("skip_credits: skipping ending FMV (movie %u)", movie_id);
                    }
                } else if (g_settings.skip_ending_credits && state == 0u && in_credits != 0u) {
                    prompt_on = true;
                    prompt_credits = true;
                    if ((pressed & 0x1300u) != 0u) {
                        Write32(0x803EC340u + 0x4u, 0x18u);
                        Write32(end_ctrl + 0x24u, 0u);
                        s_skip_credits_pending = true;
                        s_cooldown = 15u;
                        Log("skip_credits: skipping ending staff roll (montage -> state 3)");
                    }
                } else if (g_settings.skip_ending_credits && state == 3u) {
                    prompt_on = true;
                    prompt_credits = true;
                    if (s_skip_credits_pending || (pressed & 0x1300u) != 0u) {
                        s_skip_credits_pending = false;
                        const uint32_t staff_flag = g_rel_sec[17][7] + 0x68u;
                        if (staff_flag >= kMem1 && staff_flag < kMem1 + kMem1Size - 4u)
                            Write32(staff_flag, 0u);
                        PPCContext sub = ctx;
                        sub_800CB95C(sub, base);
                        const uint32_t bgm_ptr_ea = ctx.r[13] + 0xFFFF88C4u;
                        if (bgm_ptr_ea >= kMem1 && bgm_ptr_ea < kMem1 + kMem1Size - 4u) {
                            const uint32_t bgm_mgr = Read32(bgm_ptr_ea);
                            if (bgm_mgr >= kMem1 && bgm_mgr < kMem1 + kMem1Size - 0x40u)
                                Write32(bgm_mgr + 0x3Cu, 0u);
                        }
                        Log("skip_credits: advancing credits state 3 -> 4 (clean teardown + save)");
                    }
                }
            }
            publish_prompt(prompt_on, false, 0, port, prompt_credits);
            return;
        }

        // In-engine cutscene check (StageLoaded && !MovieLoaded): EventManager* at 0x8042C6E4.
        const uint32_t ev = Read32(0x8042C6E4u);
        const bool in_event = IsRamAddr(ev, 0xFC0u) && Read32(ev + 0x34u) != 0u &&
                              int32_t(Read32(ev + 0x28u)) >= 0;
        const int32_t event_id = in_event ? int32_t(Read32(ev + 0x28u)) : -1;
        if (in_event) {
            if (!s_in_event) {
                s_in_event = true;
                s_hold_frames = 0;
                s_event_cooldown = 15u;
            }
            if (s_event_cooldown > 0u)
                --s_event_cooldown;
            const int style = ActiveButtonStyle(port);
            if (g_settings.hold_b_skip_cutscene) {
                const uint16_t b_mask = (style >= 2) ? 0x0400u : 0x0200u;
                const uint16_t host_btns = HostPadButtons(port);
                bool btn_down = (host_btns & b_mask) != 0u;
                if (!btn_down && port == uint32_t(KeyboardPort()))
                    btn_down = (host_btns & 0x0200u) != 0u;
                const bool held = !aurora_pcmenu_is_open() && s_event_cooldown == 0u && btn_down;
                s_hold_frames = held ? (s_hold_frames + 1) : std::max(0, s_hold_frames - 3);
                if (s_hold_frames >= kHoldFrames) {
                    s_hold_frames = 0;
                    s_event_cooldown = 30u;
                    SkipActiveEvent(ev);
                    Log("skip_cutscene: skipping in-engine event %d via Hold B", event_id);
                }
                publish_prompt(true, true, s_hold_frames, port, false);
            } else {
                s_hold_frames = 0;
                if (!aurora_pcmenu_is_open() && s_event_cooldown == 0u && (ReadPad1Pressed() & 0x1000u) != 0u) {
                    s_event_cooldown = 30u;
                    SkipActiveEvent(ev);
                    Log("skip_cutscene: skipping in-engine event %d via START", event_id);
                }
                publish_prompt(true, false, 0, port, false);
            }
        } else {
            s_in_event = false;
            s_hold_frames = 0;
            publish_prompt(false, false, 0, port, false);
        }
        return;
    }

    s_in_event = false;
    s_hold_frames = 0;
    publish_prompt(false, false, 0, port, false);

    Track(frame, (drive || log) ? 8u : 30u, drive || log);
    if (g_tasks[2].obj == 0 && g_tasks[1].obj == 0 && g_tasks[0].obj != 0) {
        const uint32_t pressed = ReadPad1Pressed();
        if ((pressed & 0x1300u) != 0) {
            const uint32_t mode = Read32(g_tasks[0].obj + 0x28);
            const uint32_t next = Read32(g_tasks[0].obj + 0x2C);
            if (mode == 5 && next == 5) {
                Write32(g_tasks[0].obj + 0x2C, 6);
                StartTitleTheme(ctx, base);
                Log("skip_intro: logos skipped by button press");
            }
        }
        if (wanted && !g_full) {
            const uint32_t mode = Read32(g_tasks[0].obj + 0x28);
            const uint32_t next = Read32(g_tasks[0].obj + 0x2C);
            if (mode == 5 && next == 5)
                g_done = false;
        }
    }

    if (!g_done && wanted) {
        if (g_tasks[2].obj != 0) {
            g_done = true;
            Log("skip_intro: main menu at %.2f s", double(TimebaseNow()) / double(kTimebaseHz));
        } else if (g_tasks[1].obj != 0) {
            DriveFileSelect(g_tasks[1]);
        } else if (g_tasks[0].obj != 0) {
            DriveTitle(g_tasks[0], ctx, base);
        }
        if (g_full && frame > 60 * 60)
            g_done = true;
    }
    if (!log)
        return;
    const uint32_t ms = Read32(kModeSwitchPtr);
    const uint32_t mode = ms ? Read32(ms + 0x38u) : ~0u;
    static uint32_t last[32] = {};
    uint32_t cur[32] = {mode};
    const uint32_t offs[] = {0x28, 0x2C, 0x80, 0x84, 0x88, 0xA0, 0xA8};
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