// Main Menu "Exit" button (advertiseD ADV_MAINMENU).
//
// Sonic Heroes' Main Menu lays out 4 folder-tab cards (266x116) in a 2x2 grid:
//   [0: 1P PLAY]   [2: EXTRA]
//   [1: 2P PLAY]   [3: OPTIONS]
// fn_1_47D8 runs the per-frame top-level cursor (obj+0x90, grid obj+0x2C4, group 4), while
// fn_1_4D50 is ADV_MAINMENU::OnExec (obj+0x28 state). Here we wrap fn_1_47D8 so pressing Down on
// either lower card (1 or 3) moves to a 5th state (Exit, sel=4) while keeping the game's
// underlying cursor on 3 (or 1) so the game stays idle; Up returns to the previous lower card,
// A/START plays the decide sound and performs a clean shutdown (MemoryCardFlush + ClearCachesOnExit
// + ExitNow), B cancels back to the title screen as usual, and Y (help) is ignored on Exit.
//
// Art is synthesized at startup from the user's own adv_mainmenu.one (nothing of the disc is
// shipped): letters from EXTRA / OPTIONS / CHALLENGE / SUPER HARD are copied onto a blanked pill
// texture for EXIT (EN), ENDE (DE), SORTIR (FR), SALIR (ES), and ESCI (IT).
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#include "platform.h"
#include "ppc_recomp_shared.h"
#include "runtime.h"

namespace gxruntime::gxcore {
extern std::uint32_t g_hud_frame;
struct MainExit {
    std::uint32_t frame = 0;
    std::uint32_t tabs[6] = {};
    std::uint32_t opt_u = 0;
    std::uint32_t opt_s = 0;
    std::uint32_t frames[2] = {};
    int sel = 0;
};
extern MainExit g_main_exit;
void set_opt_texture(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba);
}  // namespace gxruntime::gxcore

// Disc helpers defined in options_hex.cpp.
namespace sh::disc {
std::vector<uint8_t> ReadAll(const std::filesystem::path& p);
bool OneFile(const std::vector<uint8_t>& one, const char* name, std::vector<uint8_t>& out);
struct Tex {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba;
};
bool TxdTexture(const std::vector<uint8_t>& t, const char* name, Tex& out);
}  // namespace sh::disc

PPC_EXTERN_FUNC(sub_800A92E0);  // pad repeat/edge direction query
PPC_EXTERN_FUNC(sub_800A9398);  // pad action query: 1=B, 2=A/START, 3=Y
PPC_EXTERN_FUNC(sub_800B52E8);  // sound manager PlaySE
PPC_EXTERN_FUNC(sub_90004114);  // ADV_MAINMENU group commit (fn_1_4028)
PPC_EXTERN_FUNC(sub_90004144);  // ADV_MAINMENU cursor animation select (fn_1_4058)
PPC_EXTERN_FUNC(sub_900043C4);  // ADV_MAINMENU advance frame animation (fn_1_42D8)
PPC_EXTERN_FUNC(sub_900117F0);  // cursor glow helper (called by fn_1_47D8 after fn_1_4028)
PPC_EXTERN_FUNC(sub_90011ACC);  // cursor grid SetById

namespace {

namespace gxc = gxruntime::gxcore;

constexpr uint32_t kPad = 0x80303EC8u;
constexpr uint32_t kSoundMan = 0x8042C388u;
constexpr uint32_t kSeCursor = 0xE007u, kSeDecide = 0xE008u, kSeCancel = 0xE009u;
constexpr uint32_t kDown = 4u, kUp = 8u;

constexpr uint32_t kCardW = 266u, kCardH = 116u;
constexpr int kBandY0 = 42, kBandY1 = 76;
constexpr int kFillX0 = 24, kFillX1 = 242;

std::vector<uint8_t> g_exit_unsel[5];
std::vector<uint8_t> g_exit_sel[5];
std::vector<uint8_t> g_opt_unsel[5];
bool g_art_ok[5] = {};
int g_uploaded_lang = -1;

struct GlyphSlice {
    int x0 = 0, x1 = 0;
    std::vector<uint8_t> band_rgba;  // (x1 - x0) * (kBandY1 - kBandY0) * 4
};

bool ExtractSlice(const sh::disc::Tex& src, int x0, int x1, GlyphSlice& out) {
    if (src.w != kCardW || src.h != kCardH || x0 < 0 || x1 <= x0 || uint32_t(x1) > kCardW)
        return false;
    const int gw = x1 - x0, gh = kBandY1 - kBandY0;
    out.x0 = x0, out.x1 = x1;
    out.band_rgba.assign(size_t(gw) * gh * 4u, 0);
    for (int y = 0; y < gh; ++y) {
        const size_t sy = size_t(kBandY0 + y) * kCardW + size_t(x0);
        std::memcpy(&out.band_rgba[size_t(y) * gw * 4u], &src.rgba[sy * 4u], size_t(gw) * 4u);
    }
    return true;
}

std::vector<uint8_t> BlankPill(const sh::disc::Tex& base_card) {
    std::vector<uint8_t> out = base_card.rgba;
    // Column x = 20 lies cleanly inside the uniform horizontal pill gradient.
    for (int y = kBandY0; y < kBandY1; ++y) {
        const uint8_t* bg = &base_card.rgba[(size_t(y) * kCardW + 20u) * 4u];
        for (int x = kFillX0; x < kFillX1; ++x)
            std::memcpy(&out[(size_t(y) * kCardW + size_t(x)) * 4u], bg, 4u);
    }
    return out;
}

void BlitWord(std::vector<uint8_t>& pill, const std::vector<const GlyphSlice*>& word) {
    int total_w = 0;
    for (size_t i = 0; i < word.size(); ++i) {
        if (i > 0)
            total_w += 1;
        total_w += word[i]->x1 - word[i]->x0;
    }
    int x = (int(kCardW) - total_w) / 2;
    const int gh = kBandY1 - kBandY0;
    for (size_t i = 0; i < word.size(); ++i) {
        const GlyphSlice* g = word[i];
        const int gw = g->x1 - g->x0;
        for (int y = 0; y < gh; ++y)
            std::memcpy(&pill[(size_t(kBandY0 + y) * kCardW + size_t(x)) * 4u],
                        &g->band_rgba[size_t(y) * gw * 4u], size_t(gw) * 4u);
        x += gw + 1;
    }
}

void DumpRgba(const char* name, const std::vector<uint8_t>& rgba) {
    if (FILE* f = std::fopen(name, "wb")) {
        std::fwrite(rgba.data(), 1, rgba.size(), f);
        std::fclose(f);
    }
}

// Guest helpers preserving the caller's LR and stack frame.
struct Frame {
    PPCContext& ctx;
    uint32_t sp, lr;
    explicit Frame(PPCContext& c) : ctx(c), sp(c.r[1]), lr(c.lr) {
        ctx.r[1] = sp - 0x20u;
        sh::Write32(ctx.r[1], sp);
    }
    ~Frame() {
        ctx.r[1] = sp;
        ctx.lr = lr;
    }
};

bool Dir(PPCContext& ctx, uint8_t* base, uint32_t mask) {
    Frame f(ctx);
    ctx.r[3] = kPad, ctx.r[4] = mask, ctx.r[5] = 0u;
    sub_800A92E0(ctx, base);
    return ctx.r[3] != 0u;
}

uint32_t Button(PPCContext& ctx, uint8_t* base) {
    Frame f(ctx);
    ctx.r[3] = kPad, ctx.r[4] = 0xFFFFFFFFu;
    sub_800A9398(ctx, base);
    return ctx.r[3];
}

void Sound(PPCContext& ctx, uint8_t* base, uint32_t se) {
    const uint32_t s = sh::Read32(kSoundMan);
    if (s == 0u)
        return;
    Frame f(ctx);
    ctx.r[3] = s, ctx.r[4] = se, ctx.r[5] = 0u, ctx.r[6] = 0u;
    sub_800B52E8(ctx, base);
}

void SelectCard(PPCContext& ctx, uint8_t* base, uint32_t obj, uint32_t cell) {
    {
        Frame f(ctx);
        ctx.r[3] = obj + 0x2C4u, ctx.r[4] = cell;
        sub_90011ACC(ctx, base);
    }
    {
        Frame f(ctx);
        ctx.r[3] = obj, ctx.r[4] = 4u, ctx.r[5] = cell;
        sub_90004144(ctx, base);
    }
    {
        Frame f(ctx);
        ctx.r[3] = obj, ctx.r[4] = 4u;
        sub_90004114(ctx, base);
    }
    {
        Frame f(ctx);
        sub_900117F0(ctx, base);
    }
}

void AdvanceAnim(PPCContext& ctx, uint8_t* base, uint32_t obj) {
    Frame f(ctx);
    ctx.r[3] = obj, ctx.r[4] = 4u;
    sub_900043C4(ctx, base);
}

bool IsRam(uint32_t ea) { return ea >= 0x80000000u && ea < 0x81800000u - 0x40u; }

bool FindMainMenuTextures(gxc::MainExit& out) {
    out.opt_u = out.opt_s = 0u;
    std::memset(out.tabs, 0, sizeof out.tabs);
    std::memset(out.frames, 0, sizeof out.frames);
    if (g_rel_sec[1][6] == 0u)
        return false;
    const uint32_t dict = sh::Read32(g_rel_sec[1][6] + 0xE7Cu + 0xCu);
    if (!IsRam(dict))
        return false;
    const uint32_t list = dict + 8u;
    uint32_t node = sh::Read32(list);
    for (int n = 0; node != list && IsRam(node) && n < 1024; ++n, node = sh::Read32(node)) {
        const uint32_t tex = node - 8u;
        char name[33];
        for (int i = 0; i < 32; ++i)
            name[i] = char(sh::g_base[tex + 0x10u + uint32_t(i)]);
        name[32] = 0;
        const uint32_t raster = sh::Read32(tex);
        if (!IsRam(raster))
            continue;
        const uint32_t addr = sh::Read32(raster + 0x4Cu);
        if (std::strcmp(name, "main_016") == 0)
            out.tabs[0] = addr;
        else if (std::strcmp(name, "main_019") == 0)
            out.tabs[1] = addr;
        else if (std::strcmp(name, "main_013") == 0)
            out.tabs[2] = addr;
        else if (std::strcmp(name, "main_064") == 0)
            out.tabs[3] = addr;
        else if (std::strcmp(name, "main_010") == 0)
            out.tabs[4] = addr;
        else if (std::strcmp(name, "main_068") == 0)
            out.tabs[5] = addr;
        else if (std::strcmp(name, "main_007") == 0)
            out.opt_u = addr;
        else if (std::strcmp(name, "main_092") == 0)
            out.opt_s = addr;
        else if (std::strcmp(name, "main_022") == 0)
            out.frames[0] = addr;
        else if (std::strcmp(name, "main_027") == 0)
            out.frames[1] = addr;
    }
    return out.opt_u != 0u && out.opt_s != 0u && out.frames[0] != 0u && out.frames[1] != 0u;
}

bool g_on_exit = false;
int g_prev_col = 3;  // bottom-row column last visited (1: 2P PLAY, 3: OPTIONS)
int g_exit_frames = 0;
uint32_t g_last_state = 0xFFFFFFFFu;

void SyncLanguageTextures(int lang) {
    if (lang < 0 || lang >= 5 || !g_art_ok[lang] || g_uploaded_lang == lang)
        return;
    gxc::set_opt_texture(4, kCardW, kCardH, g_exit_unsel[lang].data());
    gxc::set_opt_texture(5, kCardW, kCardH, g_exit_sel[lang].data());
    gxc::set_opt_texture(6, kCardW, kCardH, g_opt_unsel[lang].data());
    g_uploaded_lang = lang;
}

}  // namespace

namespace sh {
void MainMenuExitInit() {
    using namespace sh::disc;
    // Exact sh::g_settings.language order: 0 en (E), 1 de (G), 2 fr (F), 3 es (S), 4 it (I).
    static const char kLangDir[5] = {'E', 'G', 'F', 'S', 'I'};
    static const char* const kWords[5] = {"EXIT", "ENDE", "SORTIR", "SALIR", "ESCI"};

    // Extract uppercase glyphs from E/adv_mainmenu.one (both unselected and selected textures).
    std::vector<uint8_t> en_txd;
    const auto en_one = ReadAll(g_game_dir / "files" / "advertise" / "E" / "adv_mainmenu.one");
    if (!OneFile(en_one, "ADV_MAINMENU.TXD", en_txd)) {
        Log("main_menu: E/adv_mainmenu.one not available");
        return;
    }
    struct SourceSpec {
        char ch;
        const char* unsel_tex;
        const char* sel_tex;
        int x0, x1;
    };
    static const SourceSpec kSpecs[] = {
        {'E', "main_010", "main_068", 92, 107},
        {'X', "main_010", "main_068", 108, 124},
        {'T', "main_010", "main_068", 125, 140},
        {'R', "main_010", "main_068", 141, 156},
        {'A', "main_010", "main_068", 157, 173},
        {'O', "main_007", "main_092", 82, 97},
        {'I', "main_007", "main_092", 130, 135},
        {'N', "main_007", "main_092", 153, 168},
        {'S', "main_007", "main_092", 169, 184},
        {'C', "main_042", "main_052", 62, 76},
        {'L', "main_042", "main_052", 111, 125},
        {'D', "main_039", "main_056", 196, 211},
    };

    std::array<GlyphSlice, 128> glyph_u, glyph_s;
    for (const SourceSpec& sp : kSpecs) {
        Tex tu, ts;
        if (!TxdTexture(en_txd, sp.unsel_tex, tu) || !TxdTexture(en_txd, sp.sel_tex, ts) ||
            !ExtractSlice(tu, sp.x0, sp.x1, glyph_u[uint8_t(sp.ch)]) ||
            !ExtractSlice(ts, sp.x0, sp.x1, glyph_s[uint8_t(sp.ch)])) {
            Log("main_menu: failed to extract glyph '%c'", sp.ch);
            return;
        }
    }

    const bool dump = std::getenv("SH_MAINMENU_DUMP") != nullptr;
    for (int l = 0; l < 5; ++l) {
        char path_part[8];
        std::snprintf(path_part, sizeof path_part, "%c", kLangDir[l]);
        std::vector<uint8_t> txd;
        const auto one = ReadAll(g_game_dir / "files" / "advertise" / path_part / "adv_mainmenu.one");
        Tex opt_u, opt_s;
        if (!OneFile(one, "ADV_MAINMENU.TXD", txd) || !TxdTexture(txd, "main_007", opt_u) ||
            !TxdTexture(txd, "main_092", opt_s) || opt_u.w != kCardW || opt_u.h != kCardH ||
            opt_s.w != kCardW || opt_s.h != kCardH)
            continue;

        std::vector<const GlyphSlice*> wu, ws;
        for (const char* p = kWords[l]; *p; ++p) {
            const uint8_t c = uint8_t(std::toupper(static_cast<unsigned char>(*p)));
            wu.push_back(&glyph_u[c]);
            ws.push_back(&glyph_s[c]);
        }

        g_opt_unsel[l] = std::move(opt_u.rgba);
        g_exit_unsel[l] = BlankPill(Tex{kCardW, kCardH, g_opt_unsel[l]});
        g_exit_sel[l] = BlankPill(opt_s);
        BlitWord(g_exit_unsel[l], wu);
        BlitWord(g_exit_sel[l], ws);
        g_art_ok[l] = true;

        if (dump) {
            char fn[48];
            std::snprintf(fn, sizeof fn, "mainmenu_exit_%c_u.rgba", kLangDir[l]);
            DumpRgba(fn, g_exit_unsel[l]);
            std::snprintf(fn, sizeof fn, "mainmenu_exit_%c_s.rgba", kLangDir[l]);
            DumpRgba(fn, g_exit_sel[l]);
        }
    }
    Log("main_menu: Exit button art %d%d%d%d%d", g_art_ok[0], g_art_ok[1], g_art_ok[2], g_art_ok[3], g_art_ok[4]);
}
}  // namespace sh

// fn_1_4D50 (ADV_MAINMENU::OnExec): publish texture addresses and frame state during top-level states.
void hook_fn_1_4D50(PPCContext& ctx, uint8_t*) {
    if (g_exit_frames > 0) {
        if (--g_exit_frames == 0) {
            sh::Log("main_menu: Exit selected, shutting down");
            sh::MemoryCardFlush();
            sh::ClearCachesOnExit();
            sh::plat::ExitNow(0);
        }
    }
    const uint32_t obj = ctx.r[3];
    const uint32_t state = sh::Read32(obj + 0x28u);
    const uint32_t next_state = sh::Read32(obj + 0x60u);
    if (state != g_last_state) {
        if (state != 5u)
            g_on_exit = false;
        g_last_state = state;
    }
    const int lang = std::clamp(sh::g_settings.language, 0, 4);
    const bool top_level = (state == 5u) || (state == 1u && (next_state == 5u || next_state == 10u)) ||
                           (state == 2u) || (state == 10u) || (state == 14u);
    if (!top_level || !g_art_ok[lang]) {
        gxc::g_main_exit.frame = 0u;
        return;
    }
    if (!FindMainMenuTextures(gxc::g_main_exit)) {
        gxc::g_main_exit.frame = 0u;
        return;
    }
    SyncLanguageTextures(lang);
    gxc::g_main_exit.sel = g_on_exit ? 4 : int(sh::Read32(obj + 0x90u));
    gxc::g_main_exit.frame = gxc::g_hud_frame != 0u ? gxc::g_hud_frame : 1u;
}

// fn_1_47D8: ADV_MAINMENU top-level Main Menu cursor handler (state 5).
PPC_EXTERN_FUNC(sub_900048C4_orig);
void wrap_fn_1_47D8(PPCContext& ctx, uint8_t* base) {
    if (g_exit_frames > 0)
        return;

    const uint32_t obj = ctx.r[3];
    const uint32_t r30_saved = ctx.r[30];
    const uint32_t r31_saved = ctx.r[31];
    const int lang = std::clamp(sh::g_settings.language, 0, 4);
    if (!g_art_ok[lang] || gxc::g_main_exit.opt_u == 0u) {
        g_on_exit = false;
        sub_900048C4_orig(ctx, base);
        return;
    }

    if (!g_on_exit) {
        const int game_sel = int(sh::Read32(obj + 0x90u));
        if ((game_sel == 1 || game_sel == 3) && Dir(ctx, base, kDown)) {
            g_prev_col = game_sel;
            g_on_exit = true;
            gxc::g_main_exit.sel = 4;
            Sound(ctx, base, kSeCursor);
            if (game_sel != 3)
                SelectCard(ctx, base, obj, 3u);
            AdvanceAnim(ctx, base, obj);
            ctx.r[30] = r30_saved;
            ctx.r[31] = r31_saved;
            return;
        }
        ctx.r[3] = obj;
        sub_900048C4_orig(ctx, base);
        gxc::g_main_exit.sel = int(sh::Read32(obj + 0x90u));
        return;
    }

    // Currently hovering Exit: Up returns to the previous lower card (2P PLAY or OPTIONS).
    if (Dir(ctx, base, kUp)) {
        const uint32_t target = (g_prev_col == 1) ? 1u : 3u;
        g_on_exit = false;
        gxc::g_main_exit.sel = int(target);
        Sound(ctx, base, kSeCursor);
        if (target != 3u)
            SelectCard(ctx, base, obj, target);
        AdvanceAnim(ctx, base, obj);
        ctx.r[30] = r30_saved;
        ctx.r[31] = r31_saved;
        return;
    }

    AdvanceAnim(ctx, base, obj);
    const uint32_t btn = Button(ctx, base);
    if (btn == 2u) {  // A or START: confirm Exit
        Sound(ctx, base, kSeDecide);
        g_exit_frames = 18;
    } else if (btn == 1u) {  // B: back to Title screen (matches loc_90004A34 in fn_1_47D8)
        Sound(ctx, base, kSeCancel);
        g_on_exit = false;
        gxc::g_main_exit.sel = 0;
        sh::Write32(obj + 0x48u, 0u);
        sh::Write32(obj + 0x2Cu, 2u);
    }
    ctx.r[30] = r30_saved;
    ctx.r[31] = r31_saved;
}
