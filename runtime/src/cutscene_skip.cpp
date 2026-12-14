// Cutscene / video / credits skip ("Otros" > Comodidad, all off = the original game). From PR #17 (Ravelcut).
// - hold_b_skip_cutscene: holding Back (GameCube B or X: B / Circle / Square / X, keyboard Back) ~0.8 s
//   ends an in-stage event (all 42 story events, intros and boss endings; the CGI videos are movies).
//   While held, the PC menu's Back icon in a filling ring at the bottom right (aurora pc_menu.cpp).
// - skip_ending_credits: START skips the ending videos and the staff roll.
#include <algorithm>
#include <cstdint>

#include "ppc_recomp_shared.h"
#include "runtime.h"

extern "C" bool aurora_pcmenu_is_open();
extern "C" void aurora_skiphold_set(float progress, bool held);
extern "C" double aurora_burst_elapsed();  // tests: the SH_BURST clock  // aurora pc_menu.cpp: Back icon + ring
namespace sh {

bool g_cutscene_skip_test_hold = false;
namespace {

constexpr uint32_t kModeSwitchPtr = 0x8042C180u;  // MODESWITCH*: +0x38 mode (5 = movie)
constexpr uint32_t kPadPort = 0x802408F8u;        // controller port of player 1
constexpr uint32_t kPadState = 0x8029BBD0u;       // pad state per port (0x4C bytes): +0x48 held, +0x50 pressed
constexpr uint32_t kEventMgr = 0x8042C6E4u;       // EventManager*
constexpr uint32_t kMovie = 0x803EC340u;          // +4 movie id
constexpr uint32_t kStart = 0x1000u, kAOrB = 0x0300u;  // pad button bits
constexpr int kHoldFrames = 50;  // ~0.8 s

uint32_t Port() {
    const uint32_t p = Read32(kPadPort);
    return p < 4u ? p : 0u;
}

// Player 1's pressed buttons; none while the PC menu is open.
uint32_t PressedButtons() {
    return aurora_pcmenu_is_open() ? 0u : Read32(kPadState + Port() * 0x4Cu + 0x50u);
}

// Ends the event the game's own way: EventManager +0x2C = next scene to load, +0x30 frame, +0x40 scene
// length; scene table +0xE70 (stride 0x14, ARAM copy, filled in order at load). With +0x2C past the
// last scene and the frame at the end, the next Exec finds no scene and runs the normal end (release,
// SetModeSwitch(0x32, -1), players restored).
void SkipActiveEvent(uint32_t ev) {
    const uint32_t scene_len = Read32(ev + 0x40u);
    if (scene_len == 0u)
        return;
    uint32_t end = std::min<uint32_t>(Read32(ev + 0x2Cu), 15u);
    while (end < 16u && Read32(ev + 0xE70u + end * 0x14u) != 0u)
        ++end;
    if (end < 16u) {
        Write32(ev + 0x2Cu, end);
        Write32(ev + 0x30u, scene_len);
    }
}

// Ending videos and staff roll (movie REL, section 17/7 + 0x20: the ending controller).
void EndingFrame(PPCContext& ctx, uint8_t* base) {
    static bool was_movie = false, credits_pending = false;
    static unsigned cooldown = 0;
    if (!was_movie) {
        was_movie = true;
        credits_pending = false;
        cooldown = 15u;
    }
    if (cooldown > 0u)
        --cooldown;
    const uint32_t pressed = cooldown == 0u ? PressedButtons() : 0u;
    const uint32_t ending = g_rel_sec[17][7] + 0x20u;
    if (IsGuestRam(ending, 0x40u)) {
        const uint32_t mwply = Read32(ending), state = Read32(ending + 4u), in_credits = Read32(ending + 0x14u);
        const uint32_t movie = Read32(kMovie + 4u);
        const uint32_t modeswitch = Read32(kModeSwitchPtr);
        const uint32_t mode = IsGuestRam(modeswitch, 0x40u) ? Read32(modeswitch + 0x38u) : 0u;
        const bool ending_fmv = state == 0u && in_credits == 0u && mwply != 0u && mode == 5u && movie < 29u &&
                                Read32(0x8028CC38u + movie * 0x18u + 0x14u) != 0u;
        if (ending_fmv) {
            if ((pressed & kStart) != 0u) {
                Write32(ending + 0x24u, 0u);
                cooldown = 20u;
                Log("cutscene_skip: ending video %u skipped", movie);
            }
        } else if (state == 0u && in_credits != 0u) {
            if ((pressed & (kStart | kAOrB)) != 0u) {
                Write32(kMovie + 4u, 0x18u);
                Write32(ending + 0x24u, 0u);
                credits_pending = true;
                cooldown = 15u;
                Log("cutscene_skip: staff roll skipped");
            }
        } else if (state == 3u) {
            if (credits_pending || (pressed & (kStart | kAOrB)) != 0u) {
                credits_pending = false;
                const uint32_t staff = g_rel_sec[17][7] + 0x68u;
                if (IsGuestRam(staff, 4u))
                    Write32(staff, 0u);
                PPCContext sub = ctx;
                sub_800CB95C(sub, base);  // StopBGM
                const uint32_t bgm = Read32(ctx.r[13] + 0xFFFF88C4u);  // BGM manager: no fade-in left
                if (IsGuestRam(bgm, 0x40u))
                    Write32(bgm + 0x3Cu, 0u);
                Log("cutscene_skip: credits 3 -> 4 (teardown and save)");
            }
        }
    }
}

}  // namespace

void CutsceneSkipFrame(PPCContext& ctx, uint8_t* base) {
    static bool in_event = false;
    static int hold = 0;
    static unsigned cooldown = 0;
    if (g_settings.skip_ending_credits && MovieLoaded() && g_rel_sec[17][7] != 0u) {
        in_event = false, hold = 0;
        EndingFrame(ctx, base);
        return;
    }
    if (!g_settings.hold_b_skip_cutscene || !StageLoaded()) {
        in_event = false, hold = 0;
        aurora_skiphold_set(0.f, false);
        return;
    }
    const uint32_t ev = Read32(kEventMgr);
    const bool now = IsGuestRam(ev, 0xFC0u) && Read32(ev + 0x34u) != 0u && int32_t(Read32(ev + 0x28u)) >= 0;
    if (!now) {
        in_event = false, hold = 0;
        aurora_skiphold_set(0.f, false);
        return;
    }
    if (!in_event) {
        in_event = true, hold = 0, cooldown = 15u;
        uint32_t mask = 0;
        for (uint32_t i = 0; i < 16u; ++i)
            mask |= Read32(ev + 0xE70u + i * 0x14u) != 0u ? 1u << i : 0u;
        Log("cutscene_skip: event %d (scene %u, frame %u/%u, scenes %04X) at %.2f s", int32_t(Read32(ev + 0x28u)),
            Read32(ev + 0x2Cu), Read32(ev + 0x30u), Read32(ev + 0x40u), mask, aurora_burst_elapsed());
    }
    if (cooldown > 0u)
        --cooldown;
    // Back under either layout: GameCube B (keyboard Back too) or GameCube X (B / Circle on Xbox / PS
    // pads, east face). Nothing is playable during an event, so both count, whatever menu_east_back or
    // the detected pad type say. The pad as the game sees it (+0x48 held) as well as the host's.
    const uint32_t port = Port();
    const uint32_t held_buttons = HostPadButtons(port) | Read32(kPadState + port * 0x4Cu + 0x48u);
    const bool down = (held_buttons & 0x0600u) != 0u || g_cutscene_skip_test_hold;
    const bool held = !aurora_pcmenu_is_open() && cooldown == 0u && down;
    hold = held ? hold + 1 : std::max(0, hold - 3);
    aurora_skiphold_set(std::min(1.f, float(hold) / kHoldFrames), held);
    if (hold >= kHoldFrames) {
        hold = 0;
        cooldown = 30u;
        SkipActiveEvent(ev);
        Log("cutscene_skip: event %d skipped (hold Back) -> scene %u frame %u", int32_t(Read32(ev + 0x28u)),
            Read32(ev + 0x2Cu), Read32(ev + 0x30u));
    }
}

}  // namespace sh
