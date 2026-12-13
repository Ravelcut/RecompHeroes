// PC Options & Save Files menu music (SNG_SYS4.ADX) + SoundMode preservation ("Otros" > Mejoras,
// menu_keep_bgm, off = the GameCube game). From PR #19 (Ravelcut).
// Matches the PC release behaviour where Save File Select and Options play SNG_SYS4.ADX instead of
// muting BGM, while keeping ADV_BG hidden behind Save Files / Options so Main Menu backdrop planes
// do not bleed through, preserving BGM across SoundMode stereo/mono ADX reinitialization, and
// still letting Audio Room pause it cleanly.
#include <cstdint>
#include <cstring>
#include <string>

#include "ppc_recomp_shared.h"
#include "runtime.h"

PPC_EXTERN_FUNC(sub_800CA52C_orig);  // SoundMode ADX stereo/mono reinit (fn_800CA52C)
PPC_EXTERN_FUNC(sub_800CC9F4);       // sound manager PlayBGM (SNG_SYS4.ADX etc.)
PPC_EXTERN_FUNC(sub_90003800_orig);  // Save File Select init (fn_1_3714)
PPC_EXTERN_FUNC(sub_9001183C_orig);  // advertiseD BGM switcher (fn_1_11750)

namespace {

// Stack frame for a direct guest call; also restores LR (sh::menu::GuestFrame does not).
struct CallFrame {
    PPCContext& ctx;
    uint32_t sp, lr;
    explicit CallFrame(PPCContext& c) : ctx(c), sp(c.r[1]), lr(c.lr) {
        ctx.r[1] = sp - 0x20u;
        sh::Write32(ctx.r[1], sp);
    }
    ~CallFrame() {
        ctx.r[1] = sp;
        ctx.lr = lr;
    }
};

// SNG_SYS4.ADX (the PC release's Options / Save Files theme), ADV_BG kept hidden.
void PlayMenuSubBgm(PPCContext& ctx, uint8_t* base) {
    if (g_rel_sec[1][6] == 0u)
        return;
    const uint32_t bg = g_rel_sec[1][7] != 0u ? sh::Read32(g_rel_sec[1][7] + 0x7D0u) : 0u;
    // Already playing (a screen loaded again, e.g. Options after a language change): starting it
    // again runs a second stream over the same voice and the music plays double speed.
    const uint32_t mgr = sh::Read32(ctx.r[13] + 0xFFFF88C4u);
    if (sh::IsGuestRam(mgr, 0x60u) && ppc_ld8(base, mgr + 0x29u) != 0u &&
        std::strncmp(reinterpret_cast<const char*>(base + mgr + 0x50u), "SNG_SYS4.ADX", 16) == 0) {
        if (bg != 0u)
            sh::Write32(bg + 0x50u, 5u);
        return;
    }
    const uint32_t r3_saved = ctx.r[3];
    {
        CallFrame f(ctx);
        ctx.r[3] = g_rel_sec[1][6] + 0x8250u;  // "SNG_SYS4.ADX"
        sub_800CC9F4(ctx, base);
    }
    if (bg != 0u)
        sh::Write32(bg + 0x50u, 5u);  // keep ADV_BG hidden behind Save Files / Options
    ctx.r[3] = r3_saved;
}

}  // namespace

// fn_800CA52C: SoundMode stereo/mono switch destroys and recreates all ADX channels. When
// menu_keep_bgm is active in menus (Save Files loading card settings on boot, or saving Options),
// preserve and restart the active BGM track instead of leaving the menu silent.
void wrap_fn_800CA52C(PPCContext& ctx, uint8_t* base) {
    std::string active_bgm;
    if (sh::g_settings.menu_keep_bgm && !sh::StageLoaded()) {
        const uint32_t mgr = sh::Read32(ctx.r[13] + 0xFFFF88C4u);
        if (mgr != 0u && ppc_ld8(base, mgr + 0x29u) != 0u) {
            const char* name = reinterpret_cast<const char*>(base + mgr + 0x50u);
            if (name[0] != '\0')
                active_bgm.assign(name, strnlen(name, 32));
        }
    }
    sub_800CA52C_orig(ctx, base);
    if (!active_bgm.empty()) {
        const uint32_t mgr = sh::Read32(ctx.r[13] + 0xFFFF88C4u);
        if (mgr != 0u)
            base[mgr + 0x50u] = 0;  // clear cached track name so sub_800CC9F4 restarts ADXT cleanly
        const uint32_t sp = ctx.r[1];
        const uint32_t lr = ctx.lr;
        const uint32_t r3_saved = ctx.r[3];
        const uint32_t str_ea = sp - 0x40u;
        std::memcpy(base + str_ea, active_bgm.c_str(), active_bgm.size() + 1u);
        ctx.r[1] = sp - 0x60u;
        sh::Write32(ctx.r[1], sp);
        ctx.r[3] = str_ea;
        sub_800CC9F4(ctx, base);
        ctx.r[1] = sp;
        ctx.lr = lr;
        ctx.r[3] = r3_saved;
    }
}

// fn_1_3714 (Save File Select ctor): start SNG_SYS4.ADX when entered from either Title Screen
// (r5=0) or Main Menu (r5=1), since r5=0 skips fn_1_11750 on the Title Screen path.
void wrap_fn_1_3714(PPCContext& ctx, uint8_t* base) {
    sub_90003800_orig(ctx, base);
    if (sh::g_settings.menu_keep_bgm)
        PlayMenuSubBgm(ctx, base);
}

// fn_1_11750: advertiseD BGM switcher. Optionally play SNG_SYS4.ADX (PC Options & Save Files
// theme) inside Main Menu -> Options (0x90004B2C), ADV_OPTION init (0x9000C998), Save Files
// (0x900038A4), and Audio Room return (0x9000C6A0), while keeping ADV_BG hidden (bg+0x50 = 5) so
// the Main Menu rainbow backdrop never leaks into Save Files. Save Files exit (0x90003AD8) lets
// Main Menu transition cleanly to SNG_SYS1.ADX.
void wrap_fn_1_11750(PPCContext& ctx, uint8_t* base) {
    if (sh::g_settings.menu_keep_bgm) {
        const uint32_t bg = g_rel_sec[1][7] != 0u ? sh::Read32(g_rel_sec[1][7] + 0x7D0u) : 0u;
        const bool enter_opt_or_save =
            ctx.r[3] == 5u && (ctx.lr == 0x900038A4u || ctx.lr == 0x90004B2Cu || ctx.lr == 0x9000C998u);
        const bool exit_audio_room = ctx.r[3] == 1u && ctx.lr == 0x9000C6A0u;
        if (enter_opt_or_save || exit_audio_room) {
            PlayMenuSubBgm(ctx, base);
            return;
        }
        if (ctx.r[3] == 5u && ctx.lr == 0x90003AD8u) {
            if (bg != 0u)
                sh::Write32(bg + 0x50u, 5u);
            return;
        }
    }
    sub_9001183C_orig(ctx, base);
}
