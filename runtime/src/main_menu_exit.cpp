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

extern "C" {
struct AuroraExitConfirmState {
    bool visible;
    bool selected_yes;
    int32_t lang;
};
void aurora_set_exit_confirm_state(const AuroraExitConfirmState* state);
int aurora_exit_confirm_take_action();
void aurora_set_adv_window_tex(int slot, uint32_t w, uint32_t h, const uint8_t* rgba);
}

namespace gxruntime::gxcore {
extern std::uint32_t g_hud_frame;
struct MainExit {
    std::uint32_t frame = 0;
    std::uint32_t tabs[6] = {};
    std::uint32_t opt_u = 0;
    std::uint32_t opt_s = 0;
    std::uint32_t frames[2] = {};
    int sel = 0;
    bool show_save = false;
    bool show_exit = false;
    bool settled = false;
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

PPC_EXTERN_FUNC(sub_80014154);       // auto-close helper called by ADV_WINDOW::Exec
PPC_EXTERN_FUNC(sub_800A92E0);       // pad repeat/edge direction query
PPC_EXTERN_FUNC(sub_800A9398);       // pad action query: 1=B, 2=A/START, 3=Y
PPC_EXTERN_FUNC(sub_800B52E8);       // sound manager PlaySE
PPC_EXTERN_FUNC(sub_90000BC4);       // ADV_WINDOW destroy
PPC_EXTERN_FUNC(sub_90004114);       // ADV_MAINMENU group commit (fn_1_4028)
PPC_EXTERN_FUNC(sub_90004144);       // ADV_MAINMENU cursor animation select (fn_1_4058)
PPC_EXTERN_FUNC(sub_900043C4);       // ADV_MAINMENU advance frame animation (fn_1_42D8)
PPC_EXTERN_FUNC(sub_800CA52C_orig);  // SoundMode ADX stereo/mono reinit (fn_800CA52C)
PPC_EXTERN_FUNC(sub_800CC9F4);       // sound manager PlayBGM (SNG_SYS4.ADX etc.)
PPC_EXTERN_FUNC(sub_900117F0);       // cursor glow helper (called by fn_1_47D8 after fn_1_4028)
PPC_EXTERN_FUNC(sub_90003800_orig);  // Save File Select init (fn_1_3714)
PPC_EXTERN_FUNC(sub_9001183C_orig);  // advertiseD BGM switcher (fn_1_11750)
PPC_EXTERN_FUNC(sub_90011AA8);       // cursor grid SetIndex
PPC_EXTERN_FUNC(sub_90011ACC);       // cursor grid SetById
PPC_EXTERN_FUNC(sub_90013830);       // ADV_WINDOW pad action query
PPC_EXTERN_FUNC(sub_90014C9C_orig);  // ADV_WINDOW::Exec (fn_1_14BB0)
PPC_EXTERN_FUNC(sub_90015198);       // ADV_WINDOW factory
PPC_EXTERN_FUNC(sub_900153AC);       // ADV_WINDOW_PARAM init

namespace {

namespace gxc = gxruntime::gxcore;

constexpr uint32_t kPad = 0x80303EC8u;
constexpr uint32_t kSoundMan = 0x8042C388u;
constexpr uint32_t kSeCursor = 0xE007u, kSeDecide = 0xE008u, kSeCancel = 0xE009u;
constexpr uint32_t kLeft = 1u, kRight = 2u, kDown = 4u, kUp = 8u;

constexpr uint32_t kCardW = 266u, kCardH = 116u;
constexpr int kBandY0 = 42, kBandY1 = 76;
constexpr int kFillX0 = 24, kFillX1 = 242;

std::vector<uint8_t> g_exit_unsel[5];
std::vector<uint8_t> g_exit_sel[5];
std::vector<uint8_t> g_save_unsel[5];
std::vector<uint8_t> g_save_sel[5];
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

bool IsInkPixel(const uint8_t* p, const uint8_t* bg) {
    return std::abs(int(p[0]) - int(bg[0])) > 14 || std::abs(int(p[1]) - int(bg[1])) > 14 ||
           std::abs(int(p[2]) - int(bg[2])) > 14;
}

bool TxdTextureRgb5a3(const std::vector<uint8_t>& t, const char* name, sh::disc::Tex& out) {
    auto le32 = [](const uint8_t* p) {
        return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
    };
    auto be16 = [](const uint8_t* p) { return uint16_t((uint16_t(p[0]) << 8) | p[1]); };
    auto be32 = [](const uint8_t* p) {
        return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
    };
    bool found = false;
    auto walk = [&](auto&& self, size_t p, size_t end, int depth) -> void {
        while (!found && p + 12 <= end) {
            const uint32_t type = le32(&t[p]), size = le32(&t[p + 4]);
            const size_t body = p + 12;
            if (body + size > end)
                return;
            if (type == 0x16u || type == 0x15u) {
                self(self, body, body + size, depth + 1);
            } else if (type == 1u && depth == 2 && size > 0x70u && t[body + 3] == 6u &&
                       _strnicmp(reinterpret_cast<const char*>(&t[body + 0x18]), name, 32) == 0) {
                const uint8_t* s = &t[body];
                const uint32_t w = be16(s + 0x5C), h = be16(s + 0x5E), fmt = s[0x62];
                if (fmt != 5u || w == 0 || h == 0)
                    return;
                const uint32_t dsz = be32(s + 0x68);
                const uint32_t W = (w + 3u) & ~3u, H = (h + 3u) & ~3u;
                if (0x6Cu + size_t(dsz) > size || dsz < W * H * 2u)
                    return;
                const uint8_t* d = s + 0x6C;
                out.w = w, out.h = h;
                out.rgba.assign(size_t(w) * h * 4u, 0);
                uint32_t idx = 0;
                for (uint32_t ty = 0; ty < H; ty += 4u)
                    for (uint32_t tx = 0; tx < W; tx += 4u)
                        for (uint32_t y = 0; y < 4u; ++y)
                            for (uint32_t x = 0; x < 4u; ++x, ++idx)
                                if (tx + x < w && ty + y < h) {
                                    const uint16_t v = be16(d + idx * 2u);
                                    uint8_t* dst = &out.rgba[(size_t(ty + y) * w + (tx + x)) * 4u];
                                    if (v & 0x8000u) {
                                        dst[0] = uint8_t(((v >> 10) & 31) * 255 / 31);
                                        dst[1] = uint8_t(((v >> 5) & 31) * 255 / 31);
                                        dst[2] = uint8_t((v & 31) * 255 / 31);
                                        dst[3] = 255u;
                                    } else {
                                        dst[0] = uint8_t(((v >> 8) & 15) * 17);
                                        dst[1] = uint8_t(((v >> 4) & 15) * 17);
                                        dst[2] = uint8_t((v & 15) * 17);
                                        dst[3] = uint8_t(((v >> 12) & 7) * 255 / 7);
                                    }
                                }
                found = true;
            }
            p = body + size;
        }
    };
    walk(walk, 0, t.size(), 0);
    return found;
}

GlyphSlice MakeSpaceSlice(const sh::disc::Tex& src) {
    GlyphSlice out;
    ExtractSlice(src, 20, 28, out);
    return out;
}

GlyphSlice SynthesizeF(const GlyphSlice& e_glyph, const sh::disc::Tex& base_card) {
    GlyphSlice out = e_glyph;
    const int gw = out.x1 - out.x0;
    const int gh = kBandY1 - kBandY0;
    if (gw <= 4 || gh <= 4)
        return out;
    int y_min = gh, y_max = -1;
    for (int y = 0; y < gh; ++y) {
        const uint8_t* bg = &base_card.rgba[(size_t(kBandY0 + y) * kCardW + 20u) * 4u];
        for (int x = 0; x < gw; ++x)
            if (IsInkPixel(&out.band_rgba[(size_t(y) * gw + size_t(x)) * 4u], bg)) {
                y_min = std::min(y_min, y);
                y_max = std::max(y_max, y);
            }
    }
    if (y_max <= y_min)
        return out;
    // Detect left vertical stem width across the open lower gap of 'E'.
    int stem_x = 0;
    const int gap_y0 = y_min + (y_max - y_min) * 58 / 100;
    const int gap_y1 = y_min + (y_max - y_min) * 76 / 100;
    for (int y = gap_y0; y <= gap_y1; ++y) {
        const uint8_t* bg = &base_card.rgba[(size_t(kBandY0 + y) * kCardW + 20u) * 4u];
        for (int x = 0; x < gw * 6 / 10; ++x) {
            if (!IsInkPixel(&out.band_rgba[(size_t(y) * gw + size_t(x)) * 4u], bg)) {
                if (x > 2) {
                    stem_x = std::max(stem_x, x);
                    break;
                }
            }
        }
    }
    if (stem_x < 4)
        stem_x = gw * 42 / 100;
    const int clear_y0 = y_min + (y_max - y_min) * 68 / 100;
    for (int y = clear_y0; y < gh; ++y) {
        const uint8_t* bg = &base_card.rgba[(size_t(kBandY0 + y) * kCardW + 20u) * 4u];
        for (int x = stem_x; x < gw; ++x)
            std::memcpy(&out.band_rgba[(size_t(y) * gw + size_t(x)) * 4u], bg, 4u);
    }
    return out;
}

// Synthesize a genuine geometric 'V' glyph matching 'A'/'E' cap-height, flat horizontal caps,
// and stroke gradient sampled from 'E'.
GlyphSlice SynthesizeV(const GlyphSlice& e_glyph, const sh::disc::Tex& base_card) {
    constexpr int gw = 16;
    const int gh = kBandY1 - kBandY0;
    const int ew = e_glyph.x1 - e_glyph.x0;
    GlyphSlice out;
    out.x0 = 0;
    out.x1 = gw;
    out.band_rgba.assign(size_t(gw) * gh * 4u, 0);

    int y_min = gh, y_max = -1;
    for (int y = 0; y < gh; ++y) {
        const uint8_t* bg = &base_card.rgba[(size_t(kBandY0 + y) * kCardW + 20u) * 4u];
        for (int x = 0; x < ew; ++x) {
            if (IsInkPixel(&e_glyph.band_rgba[(size_t(y) * ew + size_t(x)) * 4u], bg)) {
                y_min = std::min(y_min, y);
                y_max = std::max(y_max, y);
            }
        }
    }
    if (y_max <= y_min)
        y_min = 6, y_max = gh - 7;

    // Sample per-row fill (brightest pixel inside 'E').
    std::array<std::array<uint8_t, 4>, kBandY1 - kBandY0> row_fill{};
    for (int y = 0; y < gh; ++y) {
        const uint8_t* bg = &base_card.rgba[(size_t(kBandY0 + y) * kCardW + 20u) * 4u];
        std::memcpy(row_fill[y].data(), bg, 4u);
        int best_lum = -1;
        for (int x = 0; x < ew; ++x) {
            const uint8_t* p = &e_glyph.band_rgba[(size_t(y) * ew + size_t(x)) * 4u];
            if (!IsInkPixel(p, bg))
                continue;
            const int lum = int(p[0]) + int(p[1]) + int(p[2]);
            if (lum > best_lum) {
                best_lum = lum;
                std::memcpy(row_fill[y].data(), p, 4u);
            }
        }
    }

    const float y0 = float(y_min);
    const float y1 = float(y_max + 1);
    const float inv_h = 1.f / std::max(1.f, y1 - y0);
    constexpr float sw = 3.9f;
    for (int y = 0; y < gh; ++y) {
        const uint8_t* bg = &base_card.rgba[(size_t(kBandY0 + y) * kCardW + 20u) * 4u];
        for (int x = 0; x < gw; ++x) {
            int hits = 0;
            for (int sy = 0; sy < 4; ++sy) {
                const float py = float(y) + (float(sy) + 0.5f) * 0.25f;
                if (py < y0 || py > y1)
                    continue;
                const float t = (py - y0) * inv_h;
                const float xl = 0.8f + (5.2f - 0.8f) * t;
                const float xr = 15.2f + (10.8f - 15.2f) * t;
                for (int sx = 0; sx < 4; ++sx) {
                    const float px = float(x) + (float(sx) + 0.5f) * 0.25f;
                    if ((px >= xl && px <= xl + sw) || (px >= xr - sw && px <= xr))
                        ++hits;
                }
            }
            const float cov = float(hits) * (1.f / 16.f);
            uint8_t* dst = &out.band_rgba[(size_t(y) * gw + size_t(x)) * 4u];
            for (int c = 0; c < 3; ++c)
                dst[c] = uint8_t(float(row_fill[y][c]) * cov + float(bg[c]) * (1.f - cov) + 0.5f);
            dst[3] = 255u;
        }
    }
    return out;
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

int g_custom_sel = 0;  // 0 = game card (0..3), 4 = SAVE FILES, 5 = EXIT
int g_prev_col = 3;  // bottom-row column last visited (1: 2P PLAY, 3: OPTIONS)
int g_exit_frames = 0;
uint32_t g_last_state = 0xFFFFFFFFu;
uint32_t g_exit_win = 0u;  // active native ADV_WINDOW EA while exit prompt is open

void HideExitOverlay() {
    AuroraExitConfirmState st{};
    aurora_set_exit_confirm_state(&st);
}

void DestroyExitWindow(PPCContext& ctx, uint8_t* base, uint32_t obj) {
    const uint32_t existing = sh::Read32(obj + 0x3BCu);
    if (existing != 0u) {
        Frame f(ctx);
        ctx.r[3] = existing;
        sub_90000BC4(ctx, base);
        sh::Write32(obj + 0x3BCu, 0u);
    }
    g_exit_win = 0u;
}

void WriteUtf16BE(uint32_t ea, const char16_t* s) {
    uint32_t p = ea;
    while (*s) {
        sh::Write16(p, uint16_t(*s));
        p += 2u;
        ++s;
    }
    sh::Write16(p, 0u);
}

void SpawnExitWindow(PPCContext& ctx, uint8_t* base, uint32_t obj, int lang) {
    static const char16_t* const kPrompt[5] = {
        u"End the game.",
        u"Spiel beenden?",
        u"Terminer la partie.",
        u"Finalizar la partida.",
        u"Esci dal gioco.",
    };
    static const char16_t* const kYes[5] = {u"Yes", u"Ja", u"Oui", u"S\u00ED", u"S\u00EC"};
    static const char16_t* const kNo[5] = {u"No", u"Nein", u"Non", u"No", u"No"};

    DestroyExitWindow(ctx, base, obj);

    const uint32_t saved_sp = ctx.r[1];
    const uint32_t saved_lr = ctx.lr;
    const uint32_t sp = saved_sp - 0x180u;
    ctx.r[1] = sp;
    sh::Write32(sp, saved_sp);

    const uint32_t params = sp + 0x20u;
    const uint32_t msg_ea = sp + 0x80u;
    const uint32_t yes_ea = sp + 0xE0u;
    const uint32_t no_ea = sp + 0x100u;

    const int l = std::clamp(lang, 0, 4);
    WriteUtf16BE(msg_ea, kPrompt[l]);
    WriteUtf16BE(yes_ea, kYes[l]);
    WriteUtf16BE(no_ea, kNo[l]);

    ctx.r[3] = params;
    sub_900153AC(ctx, base);

    sh::Write32(params + 0x00u, msg_ea);
    sh::Write32(params + 0x04u, yes_ea);
    sh::Write32(params + 0x08u, no_ea);
    sh::Write32(params + 0x0Cu, 0u);
    sh::Write32(params + 0x10u, 2u);  // Yes/No choice mode

    // Copy the exact Super Hard Mode popup geometry from advertiseD data section.
    if (g_rel_sec[1][5] != 0u) {
        sh::Write32(params + 0x14u, sh::Read32(g_rel_sec[1][5] + 0x180u));
        sh::Write32(params + 0x18u, sh::Read32(g_rel_sec[1][5] + 0x184u));
        sh::Write32(params + 0x1Cu, sh::Read32(g_rel_sec[1][5] + 0x188u));
        sh::Write32(params + 0x20u, sh::Read32(g_rel_sec[1][5] + 0x18Cu));
        sh::Write32(params + 0x24u, sh::Read32(g_rel_sec[1][5] + 0x190u));
    }

    sh::Write32(params + 0x38u, 0u);  // manual close so wrap_fn_1_47D8 destroys cleanly
    sh::Write32(params + 0x3Cu, 0u);  // any controller
    sh::Write32(params + 0x40u, 1u);  // play SE

    ctx.r[3] = obj;
    ctx.r[4] = params;
    sub_90015198(ctx, base);
    const uint32_t win = ctx.r[3];

    ctx.r[1] = saved_sp;
    ctx.lr = saved_lr;

    if (win != 0u) {
        // Prevent the same frame's A press from immediately confirming the window.
        sh::Write32(win + 0x70u, 8u);
        // Default selection to "No" (option 2, grid index 1).
        sh::Write32(win + 0x100u, 2u);
        {
            Frame f(ctx);
            ctx.r[3] = win + 0x74u;
            ctx.r[4] = 1u;
            sub_90011AA8(ctx, base);
        }
        sh::Write32(obj + 0x3BCu, win);
        g_exit_win = win;
    }
}

void SyncLanguageTextures(int lang) {
    if (lang < 0 || lang >= 5 || !g_art_ok[lang] || g_uploaded_lang == lang)
        return;
    gxc::set_opt_texture(4, kCardW, kCardH, g_exit_unsel[lang].data());
    gxc::set_opt_texture(5, kCardW, kCardH, g_exit_sel[lang].data());
    gxc::set_opt_texture(6, kCardW, kCardH, g_opt_unsel[lang].data());
    gxc::set_opt_texture(7, kCardW, kCardH, g_save_unsel[lang].data());
    gxc::set_opt_texture(8, kCardW, kCardH, g_save_sel[lang].data());
    g_uploaded_lang = lang;
}

}  // namespace

namespace sh {
void MainMenuExitInit() {
    using namespace sh::disc;
    // Exact sh::g_settings.language order: 0 en (E), 1 de (G), 2 fr (F), 3 es (S), 4 it (I).
    static const char kLangDir[5] = {'E', 'G', 'F', 'S', 'I'};
    static const char* const kExitWords[5] = {"EXIT", "ENDE", "SORTIR", "SALIR", "ESCI"};
    static const char* const kSaveWords[5] = {"SAVE FILES", "DATEIEN", "FICHIERS", "ARCHIVOS", "FILE"};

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
        {'H', "main_042", "main_052", 77, 92},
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
    Tex base_u, base_s;
    if (!TxdTexture(en_txd, "main_007", base_u) || !TxdTexture(en_txd, "main_092", base_s))
        return;
    glyph_u[uint8_t(' ')] = MakeSpaceSlice(base_u);
    glyph_s[uint8_t(' ')] = MakeSpaceSlice(base_s);
    glyph_u[uint8_t('F')] = SynthesizeF(glyph_u[uint8_t('E')], base_u);
    glyph_s[uint8_t('F')] = SynthesizeF(glyph_s[uint8_t('E')], base_s);
    glyph_u[uint8_t('V')] = SynthesizeV(glyph_u[uint8_t('E')], base_u);
    glyph_s[uint8_t('V')] = SynthesizeV(glyph_s[uint8_t('E')], base_s);

    // Load native adv_window.one textures for the PC-style Exit confirmation dialog.
    {
        std::vector<uint8_t> win_txd;
        const auto win_one = ReadAll(g_game_dir / "files" / "advertise" / "adv_window.one");
        if (OneFile(win_one, "ADV_WINDOW.TXD", win_txd)) {
            static const char* const kWinNames[6] = {"win_in", "line", "corner", "sel_on", "sel_of", "sel_ok"};
            for (int i = 0; i < 6; ++i) {
                Tex wt;
                if (TxdTextureRgb5a3(win_txd, kWinNames[i], wt))
                    aurora_set_adv_window_tex(i, wt.w, wt.h, wt.rgba.data());
            }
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

        std::vector<const GlyphSlice*> wu, ws, su, ss;
        for (const char* p = kExitWords[l]; *p; ++p) {
            const uint8_t c = uint8_t(std::toupper(static_cast<unsigned char>(*p)));
            wu.push_back(&glyph_u[c]);
            ws.push_back(&glyph_s[c]);
        }
        for (const char* p = kSaveWords[l]; *p; ++p) {
            const uint8_t c = uint8_t(std::toupper(static_cast<unsigned char>(*p)));
            su.push_back(&glyph_u[c]);
            ss.push_back(&glyph_s[c]);
        }

        g_opt_unsel[l] = std::move(opt_u.rgba);
        g_exit_unsel[l] = BlankPill(Tex{kCardW, kCardH, g_opt_unsel[l]});
        g_exit_sel[l] = BlankPill(opt_s);
        BlitWord(g_exit_unsel[l], wu);
        BlitWord(g_exit_sel[l], ws);

        g_save_unsel[l] = BlankPill(Tex{kCardW, kCardH, g_opt_unsel[l]});
        g_save_sel[l] = BlankPill(opt_s);
        BlitWord(g_save_unsel[l], su);
        BlitWord(g_save_sel[l], ss);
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
    const int lang = std::clamp(sh::g_settings.language, 0, 4);
    const bool show_save = sh::g_settings.main_menu_save_files;
    const bool show_exit = sh::g_settings.main_menu_exit;
    if (state != g_last_state) {
        if (state != 5u) {
            g_custom_sel = 0;
            g_exit_win = 0u;
            HideExitOverlay();
        }
        g_last_state = state;
    }
    if ((g_custom_sel == 4 && !show_save) || (g_custom_sel == 5 && !show_exit))
        g_custom_sel = 0;
    const bool top_level = (state == 5u) || (state == 1u && (next_state == 5u || next_state == 10u)) ||
                           (state == 2u) || (state == 10u) || (state == 14u);
    if (!top_level || !g_art_ok[lang] || (!show_save && !show_exit)) {
        gxc::g_main_exit.frame = 0u;
        gxc::g_main_exit.show_save = false;
        gxc::g_main_exit.show_exit = false;
        gxc::g_main_exit.settled = false;
        g_exit_win = 0u;
        HideExitOverlay();
        return;
    }
    if (!FindMainMenuTextures(gxc::g_main_exit)) {
        gxc::g_main_exit.frame = 0u;
        return;
    }
    SyncLanguageTextures(lang);
    gxc::g_main_exit.show_save = show_save;
    gxc::g_main_exit.show_exit = show_exit;
    gxc::g_main_exit.settled = (state == 5u);
    gxc::g_main_exit.sel = g_custom_sel != 0 ? g_custom_sel : int(sh::Read32(obj + 0x90u));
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
    const bool show_save = sh::g_settings.main_menu_save_files;
    const bool show_exit = sh::g_settings.main_menu_exit;
    if ((!show_save && !show_exit) || !g_art_ok[lang] || gxc::g_main_exit.opt_u == 0u) {
        g_custom_sel = 0;
        g_exit_win = 0u;
        HideExitOverlay();
        sub_900048C4_orig(ctx, base);
        return;
    }

    if (g_exit_win != 0u) {
        AdvanceAnim(ctx, base, obj);
        const uint32_t res = sh::Read32(g_exit_win + 0x6Cu);
        if (res != 0u) {
            DestroyExitWindow(ctx, base, obj);
            if (res == 1u)
                g_exit_frames = 18;
        }
        ctx.r[30] = r30_saved;
        ctx.r[31] = r31_saved;
        return;
    }

    if (g_custom_sel == 0) {
        const int game_sel = int(sh::Read32(obj + 0x90u));
        if ((game_sel == 1 || game_sel == 3) && Dir(ctx, base, kDown)) {
            g_prev_col = game_sel;
            const int target = (game_sel == 1) ? (show_save ? 4 : 5) : (show_exit ? 5 : 4);
            g_custom_sel = target;
            gxc::g_main_exit.sel = target;
            Sound(ctx, base, kSeCursor);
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

    // Hovering row 2: SAVE FILES (sel == 4) or EXIT (sel == 5).
    if (Dir(ctx, base, kUp)) {
        const uint32_t target = (g_custom_sel == 4 && show_save && show_exit) ? 1u
                              : (g_custom_sel == 5 && show_save && show_exit) ? 3u
                              : uint32_t(g_prev_col == 1 ? 1 : 3);
        g_custom_sel = 0;
        gxc::g_main_exit.sel = int(target);
        Sound(ctx, base, kSeCursor);
        SelectCard(ctx, base, obj, target);
        AdvanceAnim(ctx, base, obj);
        ctx.r[30] = r30_saved;
        ctx.r[31] = r31_saved;
        return;
    }
    if (g_custom_sel == 4 && show_exit && Dir(ctx, base, kRight)) {
        g_custom_sel = 5;
        gxc::g_main_exit.sel = 5;
        Sound(ctx, base, kSeCursor);
        SelectCard(ctx, base, obj, 3u);
        AdvanceAnim(ctx, base, obj);
        ctx.r[30] = r30_saved;
        ctx.r[31] = r31_saved;
        return;
    }
    if (g_custom_sel == 5 && show_save && Dir(ctx, base, kLeft)) {
        g_custom_sel = 4;
        gxc::g_main_exit.sel = 4;
        Sound(ctx, base, kSeCursor);
        SelectCard(ctx, base, obj, 3u);
        AdvanceAnim(ctx, base, obj);
        ctx.r[30] = r30_saved;
        ctx.r[31] = r31_saved;
        return;
    }

    AdvanceAnim(ctx, base, obj);
    const uint32_t btn = Button(ctx, base);
    if (btn == 2u) {  // A or START
        if (g_custom_sel == 4) {
            Sound(ctx, base, kSeDecide);
            g_custom_sel = 0;
            gxc::g_main_exit.sel = 0;
            sh::Write32(obj + 0x48u, 1u);
            sh::Write32(obj + 0x40u, 3u);
            sh::Write32(obj + 0x2Cu, 2u);
        } else if (g_custom_sel == 5) {
            Sound(ctx, base, kSeDecide);
            if (sh::g_settings.main_menu_exit_confirm) {
                SpawnExitWindow(ctx, base, obj, lang);
            } else {
                g_exit_frames = 18;
            }
        }
    } else if (btn == 1u) {  // B: back to Title screen (matches loc_90004A34 in fn_1_47D8)
        Sound(ctx, base, kSeCancel);
        g_custom_sel = 0;
        gxc::g_main_exit.sel = 0;
        sh::Write32(obj + 0x48u, 0u);
        sh::Write32(obj + 0x2Cu, 2u);
    }
    ctx.r[30] = r30_saved;
    ctx.r[31] = r31_saved;
}

// fn_1_14BB0 (ADV_WINDOW::Exec): allow B button to cancel confirmation popups (e.g. Super Hard, Exit).
void wrap_fn_1_14BB0(PPCContext& ctx, uint8_t* base) {
    const uint32_t win = ctx.r[3];
    const uint32_t delay = sh::Read32(win + 0x70u);
    const uint32_t mode = sh::Read32(win + 0x38u);
    const uint32_t res = sh::Read32(win + 0x6Cu);
    if (delay == 0u && res == 0u && mode != 1u) {
        uint32_t btn = 0u;
        {
            Frame f(ctx);
            ctx.r[3] = sh::Read32(win + 0x64u);
            sub_90013830(ctx, base);
            btn = ctx.r[3];
        }
        if (btn == 1u) {
            const uint32_t cancel_opt =
                sh::Read32(win + 0x34u) != 0u ? 3u : sh::Read32(win + 0x30u) != 0u ? 2u : 1u;
            sh::Write32(win + 0x100u, cancel_opt);
            sh::Write32(win + 0x6Cu, cancel_opt);
            if (sh::Read32(win + 0x68u) != 0u)
                Sound(ctx, base, kSeCancel);
            if (sh::Read32(win + 0x60u) != 0u) {
                Frame f(ctx);
                sub_80014154(ctx, base);
            }
            return;
        }
    }
    ctx.r[3] = win;
    sub_90014C9C_orig(ctx, base);
}

namespace {
void PlayMenuSubBgm(PPCContext& ctx, uint8_t* base) {
    if (g_rel_sec[1][6] == 0u)
        return;
    const uint32_t bg = g_rel_sec[1][7] != 0u ? sh::Read32(g_rel_sec[1][7] + 0x7D0u) : 0u;
    const uint32_t r3_saved = ctx.r[3];
    {
        Frame f(ctx);
        ctx.r[3] = g_rel_sec[1][6] + 0x8250u;  // "SNG_SYS4.ADX"
        sub_800CC9F4(ctx, base);
    }
    if (bg != 0u)
        sh::Write32(bg + 0x50u, 5u);  // keep ADV_BG hidden behind Save Files / Options
    ctx.r[3] = r3_saved;
}
}  // namespace

// fn_800CA52C: SoundMode stereo/mono switch destroys and recreates all ADX channels. When menu_keep_bgm
// is active in menus (Save Files loading card settings on boot, or saving Options), preserve and restart
// the active BGM track instead of leaving the menu silent.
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

// fn_1_3714 (Save File Select ctor): start SNG_SYS4.ADX when entered from either Title Screen (r5=0)
// or Main Menu (r5=1), since r5=0 skips fn_1_11750 on the Title Screen path.
void wrap_fn_1_3714(PPCContext& ctx, uint8_t* base) {
    sub_90003800_orig(ctx, base);
    if (sh::g_settings.menu_keep_bgm)
        PlayMenuSubBgm(ctx, base);
}

// fn_1_11750: advertiseD BGM switcher. Optionally play SNG_SYS4.ADX (PC Options & Save Files theme) inside
// Main Menu -> Options (0x90004B2C), ADV_OPTION init (0x9000C998), Save Files (0x900038A4), and Audio Room
// return (0x9000C6A0), while keeping ADV_BG hidden (bg+0x50 = 5) so the Main Menu rainbow backdrop never
// leaks into Save Files. Save Files exit (0x90003AD8) lets Main Menu transition cleanly to SNG_SYS1.ADX.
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
