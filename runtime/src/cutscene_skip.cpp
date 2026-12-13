// Cutscene / video / credits skip ("Otros", all off = the original game). Based on PR #17 (Ravelcut).
// - hold_b_skip_cutscene: holding B (Xbox / GameCube) or Circle (PS) ~0.8 s ends an in-engine event.
// - skip_ending_credits: START skips the ending videos and the staff roll.
// - cutscene_skip_prompt: the button on screen (aurora cutscene_prompt.cpp).
#include <algorithm>
#include <cstdint>

#include "ppc_recomp_shared.h"
#include "runtime.h"

extern "C" bool aurora_pcmenu_is_open();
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

namespace sh {
namespace {

constexpr uint32_t kMem1 = 0x80000000u;
constexpr uint32_t kModeSwitchPtr = 0x8042C180u;  // MODESWITCH*: +0x38 mode (5 = movie)
constexpr uint32_t kPadPort = 0x802408F8u;        // controller port of player 1
constexpr uint32_t kPadState = 0x8029BBD0u;       // pad state per port (0x4C bytes), +0x50 pressed
constexpr uint32_t kEventMgr = 0x8042C6E4u;       // EventManager*
constexpr uint32_t kMovie = 0x803EC340u;          // +4 movie id
constexpr uint32_t kStart = 0x1000u, kAB = 0x0300u;
constexpr int kHoldFrames = 50;  // ~0.8 s

bool IsRamAddr(uint32_t ea, uint32_t span = 0x40u) { return ea >= kMem1 && ea < kMem1 + kMem1Size - span; }

uint32_t Port() {
    const uint32_t p = Read32(kPadPort);
    return p < 4u ? p : 0u;
}

uint32_t Pressed() { return aurora_pcmenu_is_open() ? 0u : Read32(kPadState + Port() * 0x4Cu + 0x50u); }

// Jumps the event to its last scene (the game's own end of the cutscene).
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

void Publish(bool visible, bool hold, int frames, bool credits) {
    AuroraCutsceneSkipState st{};
    st.visible = visible && g_settings.cutscene_skip_prompt;
    st.hold_mode = hold;
    st.progress = hold ? std::clamp(float(frames) / float(kHoldFrames), 0.f, 1.f) : 0.f;
    st.style = ActiveButtonStyle(Port());
    st.is_credits = credits;
    st.lang = std::clamp(g_settings.language, 0, 4);
    aurora_set_cutscene_skip_state(&st);
}

// Ending videos and staff roll (movie REL, section 17/7 + 0x20: the ending controller).
void MovieFrame(PPCContext& ctx, uint8_t* base) {
    static bool was_movie = false, credits_pending = false;
    static unsigned cooldown = 0;
    if (!was_movie) {
        was_movie = true;
        credits_pending = false;
        cooldown = 15u;
    }
    if (cooldown > 0u)
        --cooldown;
    const uint32_t pressed = cooldown == 0u ? Pressed() : 0u;
    const uint32_t ctl = g_rel_sec[17][7] + 0x20u;
    bool on = false, credits = false;
    if (IsRamAddr(ctl)) {
        const uint32_t mwply = Read32(ctl), state = Read32(ctl + 4u), in_credits = Read32(ctl + 0x14u);
        const uint32_t movie = Read32(kMovie + 4u);
        const uint32_t ms = Read32(kModeSwitchPtr);
        const uint32_t ms_mode = IsRamAddr(ms) ? Read32(ms + 0x38u) : 0u;
        const bool ending_fmv = state == 0u && in_credits == 0u && mwply != 0u && ms_mode == 5u && movie < 29u &&
                                Read32(0x8028CC38u + movie * 0x18u + 0x14u) != 0u;
        const bool normal_fmv = state == 0u && in_credits == 0u && mwply != 0u && !ending_fmv;
        if (normal_fmv) {
            on = true;  // the game's own START skip: only the prompt
        } else if (g_settings.skip_ending_credits && ending_fmv) {
            on = true;
            if ((pressed & kStart) != 0u) {
                Write32(ctl + 0x24u, 0u);
                cooldown = 20u;
                Log("cutscene_skip: ending video %u skipped", movie);
            }
        } else if (g_settings.skip_ending_credits && state == 0u && in_credits != 0u) {
            on = credits = true;
            if ((pressed & (kStart | kAB)) != 0u) {
                Write32(kMovie + 4u, 0x18u);
                Write32(ctl + 0x24u, 0u);
                credits_pending = true;
                cooldown = 15u;
                Log("cutscene_skip: staff roll skipped");
            }
        } else if (g_settings.skip_ending_credits && state == 3u) {
            on = credits = true;
            if (credits_pending || (pressed & (kStart | kAB)) != 0u) {
                credits_pending = false;
                const uint32_t staff = g_rel_sec[17][7] + 0x68u;
                if (IsRamAddr(staff, 4u))
                    Write32(staff, 0u);
                PPCContext sub = ctx;
                sub_800CB95C(sub, base);  // StopBGM
                const uint32_t bgm = Read32(ctx.r[13] + 0xFFFF88C4u);  // BGM manager: no fade-in left
                if (IsRamAddr(bgm))
                    Write32(bgm + 0x3Cu, 0u);
                Log("cutscene_skip: credits 3 -> 4 (teardown and save)");
            }
        }
    }
    Publish(on, false, 0, credits);
}

}  // namespace

void CutsceneSkipFrame(PPCContext& ctx, uint8_t* base) {
    static bool in_event = false;
    static int hold = 0;
    static unsigned cooldown = 0;
    const bool any = g_settings.hold_b_skip_cutscene || g_settings.cutscene_skip_prompt || g_settings.skip_ending_credits;
    static bool shown = false;
    if (!any) {
        if (shown)
            Publish(false, false, 0, false), shown = false;
        return;
    }
    shown = true;
    if (MovieLoaded() && g_rel_sec[17][7] != 0u) {
        in_event = false, hold = 0;
        MovieFrame(ctx, base);
        return;
    }
    if (!StageLoaded()) {
        in_event = false, hold = 0;
        Publish(false, false, 0, false);
        return;
    }
    const uint32_t ev = Read32(kEventMgr);
    const bool now = IsRamAddr(ev, 0xFC0u) && Read32(ev + 0x34u) != 0u && int32_t(Read32(ev + 0x28u)) >= 0;
    if (!now) {
        in_event = false, hold = 0;
        Publish(false, false, 0, false);
        return;
    }
    if (!in_event)
        in_event = true, hold = 0, cooldown = 15u;
    if (cooldown > 0u)
        --cooldown;
    if (!g_settings.hold_b_skip_cutscene) {
        hold = 0;
        if (cooldown == 0u && (Pressed() & kStart) != 0u) {
            cooldown = 30u;
            SkipActiveEvent(ev);
            Log("cutscene_skip: event %d skipped (START)", int32_t(Read32(ev + 0x28u)));
        }
        Publish(true, false, 0, false);
        return;
    }
    const uint32_t port = Port();
    const uint16_t b = ActiveButtonStyle(port) >= 2 ? 0x0400u : 0x0200u;  // Xbox/PS east sits on GC X
    const uint16_t pad = HostPadButtons(port);
    bool down = (pad & b) != 0u;
    if (!down && port == uint32_t(KeyboardPort()))
        down = (pad & 0x0200u) != 0u;
    const bool held = !aurora_pcmenu_is_open() && cooldown == 0u && down;
    hold = held ? hold + 1 : std::max(0, hold - 3);
    if (hold >= kHoldFrames) {
        hold = 0;
        cooldown = 30u;
        SkipActiveEvent(ev);
        Log("cutscene_skip: event %d skipped (hold B)", int32_t(Read32(ev + 0x28u)));
    }
    Publish(true, true, hold, false);
}

}  // namespace sh
