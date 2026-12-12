// EXIT card in the game's main menu (option "Botón SALIR en el menú principal", Otros, default on).
//
// The main menu (advertiseD ADV_MAINMENU, mode 5) has four cards on a 2x2 grid: 1P PLAY (cell 0)
// over 2P PLAY (1), EXTRA (2) over OPTIONS (3); fn_1_47D8 runs its cursor (cell at +0x90). It is
// wrapped here: Down on a lower card moves to an EXIT card half a row below, centred; Up goes back.
// While EXIT has the cursor the game's stays on the lower card it came from, shown plain (its lit
// texture gets the plain raster, as the game greys a locked card), A opens the PC quit dialog
// ("¿Quieres salir del juego?", aurora pc_menu_quit.inc) and B keeps the game's Back (title screen).
// Each card is a texture pair (plain, lit): advertiseD bss +0x90 the textures, +0xE0 their own
// rasters, data +0x1074 their names. gxcore draws EXIT from a lower card's sprite (kMainCard) with
// our art: the OPTIONS card with its word replaced by letters cut from the game's own card words
// (HD menu words on: the same letters from their 4x layers, over the 4x card).
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include <xxhash.h>

#include "ppc_recomp_shared.h"
#include "runtime.h"

extern "C" void aurora_quitdlg_request_open();  // aurora pc_menu_quit.inc

namespace gxruntime::gxcore {
extern std::uint32_t g_hud_frame;
struct MainExit {  // gxcore.hpp
  std::uint32_t frame = 0;
  std::uint32_t tex[4][2] = {};
  int cursor = 0;
  bool selected = false;
  bool art = false;
};
extern MainExit g_main_exit;
void set_opt_texture_exact(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba);
void set_opt_texture_mipped(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba);
}  // namespace gxruntime::gxcore

namespace sh::disc {
std::vector<uint8_t> ReadAll(const std::filesystem::path& p);
bool OneFile(const std::vector<uint8_t>& one, const char* name, std::vector<uint8_t>& out);
struct Tex {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba;
};
bool TxdTexels(const std::vector<uint8_t>& t, const char* name, Tex& out, std::vector<uint8_t>& texels);
}  // namespace sh::disc

namespace {
namespace gxc = gxruntime::gxcore;
using sh::disc::Tex;

constexpr uint32_t kPad = 0x80303EC8u;       // the game's pad reader
constexpr uint32_t kSoundMan = 0x8042C388u;  // sound manager pointer
constexpr uint32_t kSeCursor = 0xE007u, kSeDecide = 0xE008u, kSeBack = 0xE009u;
constexpr uint32_t kUp = 8, kDown = 4;
constexpr uint32_t kCardW = 266, kCardH = 116;
constexpr int kBandY0 = 44, kBandY1 = 69;  // rows of the card's word (its bar)
constexpr uint32_t kScale = 4;             // HD menu words

bool Verbose() {  // SH_MAINMENU_LOG: test log
    static const bool on = std::getenv("SH_MAINMENU_LOG") != nullptr;
    return on;
}

struct Frame {  // guest calls with our own small stack frame
    PPCContext& ctx;
    uint32_t sp;
    explicit Frame(PPCContext& c) : ctx(c), sp(c.r[1]) {
        ctx.r[1] = sp - 0x20u;
        sh::Write32(ctx.r[1], sp);
    }
    ~Frame() { ctx.r[1] = sp; }
};

bool Dir(PPCContext& ctx, uint8_t* base, uint32_t mask) {
    ctx.r[3] = kPad, ctx.r[4] = mask, ctx.r[5] = 0;
    sub_800A92E0(ctx, base);
    return ctx.r[3] != 0;
}
void Sound(PPCContext& ctx, uint8_t* base, uint32_t se) {
    const uint32_t s = sh::Read32(kSoundMan);
    if (s == 0)
        return;
    ctx.r[3] = s, ctx.r[4] = se, ctx.r[5] = 0, ctx.r[6] = 0;
    sub_800B52E8(ctx, base);
}
bool IsRam(uint32_t ea) { return ea >= 0x80000000u && ea < sh::kGuestRamEnd - 0x40u; }

// ---- The cards' textures ----

struct Cards {
    uint32_t tex[4][2] = {};     // RwTexture by cell: plain, lit
    uint32_t raster[4][2] = {};  // their own rasters
    uint32_t texel[4][2] = {};   // the rasters' texel addresses
};
Cards g_cards;
bool g_cards_ok = false;

bool FindCards(Cards& out) {
    static const char* const kNames[4][2] = {
        {"main_016", "main_019"}, {"main_013", "main_064"}, {"main_010", "main_068"}, {"main_007", "main_092"}};
    const uint32_t data = g_rel_sec[1][6], bss = g_rel_sec[1][7];
    if (data == 0 || bss == 0)
        return false;
    int found = 0;
    for (uint32_t i = 0; i < 20; ++i) {
        const uint32_t name = sh::Read32(data + 0x1074u + i * 4u);
        if (!IsRam(name))
            continue;
        char s[12];
        for (int k = 0; k < 11; ++k)
            s[k] = char(sh::g_base[name + k]);
        s[11] = 0;
        for (int c = 0; c < 4; ++c)
            for (int k = 0; k < 2; ++k)
                if (std::strcmp(s, kNames[c][k]) == 0) {
                    out.tex[c][k] = sh::Read32(bss + 0x90u + i * 4u);
                    out.raster[c][k] = sh::Read32(bss + 0xE0u + i * 4u);
                    out.texel[c][k] = IsRam(out.raster[c][k]) ? sh::Read32(out.raster[c][k] + 0x4Cu) : 0u;
                    found += IsRam(out.tex[c][k]) && out.texel[c][k] != 0u;
                }
    }
    return found == 8;
}

// ---- EXIT cursor ----

bool g_sel = false;  // EXIT has the cursor
uint32_t g_cell = 3;  // the lower card the game's cursor stays on meanwhile

void SetRaster(PPCContext& ctx, uint8_t* base, uint32_t tex, uint32_t raster) {
    ctx.r[3] = tex, ctx.r[4] = raster;
    sub_801A45A0(ctx, base);  // RwTextureSetRaster
}
// The lower card under EXIT shows its plain texels while EXIT has the cursor.
void Select(PPCContext& ctx, uint8_t* base, uint32_t obj, uint32_t cell) {
    g_sel = true;
    g_cell = cell;
    if (sh::Read32(obj + 0x38Cu + cell * 4u) != 0)  // not a locked (greyed) card
        SetRaster(ctx, base, g_cards.tex[cell][1], g_cards.raster[cell][0]);
}
void Unselect(PPCContext& ctx, uint8_t* base) {
    if (!g_sel)
        return;
    g_sel = false;
    if (g_cards_ok && sh::Read32(g_cards.tex[g_cell][1]) == g_cards.raster[g_cell][0])
        SetRaster(ctx, base, g_cards.tex[g_cell][1], g_cards.raster[g_cell][1]);
}

// ---- EXIT art ----

struct Letter {
    const char* tex;   // plain card (its lit pair: kLit)
    const char* word;  // that card's word (letters, no spaces)
    int index;
};
struct Spec {
    const char* dir;  // advertise\<dir>\adv_mainmenu.one
    std::vector<Letter> letters;
};
// By g_game_language (0 en, 1 de, 2 fr, 3 es, 4 it): only letters that exist on that disc's cards.
const Spec kSpecs[5] = {
    {"E", {{"main_010", "EXTRA", 0}, {"main_010", "EXTRA", 1}, {"main_007", "OPTIONS", 3}, {"main_010", "EXTRA", 2}}},
    {"G", {{"main_010", "EXTRA", 0}, {"main_007", "OPTIONEN", 5}, {"main_045", "HANDLUNG", 3}, {"main_010", "EXTRA", 0}}},
    {"F",
     {{"main_007", "OPTIONS", 6}, {"main_007", "OPTIONS", 0}, {"main_010", "EXTRA", 3}, {"main_010", "EXTRA", 2},
      {"main_007", "OPTIONS", 3}, {"main_010", "EXTRA", 3}}},
    {"S",
     {{"main_007", "OPCIONES", 7}, {"main_010", "EXTRA", 4}, {"main_036", "TUTORIAL", 7}, {"main_007", "OPCIONES", 3},
      {"main_010", "EXTRA", 3}}},
    {"I",
     {{"main_010", "EXTRA", 0}, {"main_045", "STORIA", 0}, {"main_039", "SUPERDIFFICILE", 10},
      {"main_007", "OPZIONI", 3}}},
};
const char* Lit(const std::string& plain) {
    static const char* const k[][2] = {{"main_007", "main_092"}, {"main_010", "main_068"}, {"main_036", "main_060"},
                                       {"main_045", "main_048"}, {"main_039", "main_056"}};
    for (const auto& p : k)
        if (plain == p[0])
            return p[1];
    return nullptr;
}

struct Card {
    Tex tex;
    uint64_t hash = 0;
    std::vector<std::pair<int, int>> runs;  // the word's letters: first and last ink column
};
bool Bright(const uint8_t* p) {  // the words' grey / white letters (the bar is saturated blue)
    const int mx = std::max({p[0], p[1], p[2]}), mn = std::min({p[0], p[1], p[2]});
    return p[3] > 128 && mn > 100 && mx - mn < 60;
}
bool LoadCard(const std::vector<uint8_t>& txd, const char* name, Card& c) {
    std::vector<uint8_t> texels;
    if (!sh::disc::TxdTexels(txd, name, c.tex, texels) || c.tex.w != kCardW || c.tex.h != kCardH)
        return false;
    c.hash = XXH3_64bits(texels.data(), texels.size());
    for (int x = 12; x < int(kCardW) - 12;) {
        bool ink = false;
        for (int y = kBandY0; y <= kBandY1 && !ink; ++y)
            ink = Bright(&c.tex.rgba[(size_t(y) * kCardW + x) * 4]);
        if (!ink) {
            ++x;
            continue;
        }
        const int s = x;
        for (; x < int(kCardW) - 12; ++x) {
            bool more = false;
            for (int y = kBandY0; y <= kBandY1 && !more; ++y)
                more = Bright(&c.tex.rgba[(size_t(y) * kCardW + x) * 4]);
            if (!more)
                break;
        }
        c.runs.push_back({s, x - 1});
    }
    return true;
}

// Straight-alpha "over" of a w x h block of `top` (row stride tw) onto `dst` (row stride dw).
void OverBlock(std::vector<uint8_t>& dst, uint32_t dw, int dx, int dy, const std::vector<uint8_t>& top, uint32_t tw,
               int sx, int sy, int w, int h) {
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const uint8_t* t = &top[(size_t(sy + y) * tw + size_t(sx + x)) * 4];
            uint8_t* d = &dst[(size_t(dy + y) * dw + size_t(dx + x)) * 4];
            const float a = t[3] / 255.f;
            if (a <= 0.f)
                continue;
            const float b = d[3] / 255.f * (1.f - a), oa = a + b;
            for (int c = 0; c < 3; ++c)
                d[c] = uint8_t(std::min(255.f, (t[c] * a + d[c] * b) / oa + 0.5f));
            d[3] = uint8_t(std::min(255.f, oa * 255.f + 0.5f));
        }
}

struct Built {
    std::vector<uint8_t> rgba[2];  // plain, lit
    uint32_t w = 0, h = 0;
    bool hd = false;
};

// One version (plain or lit) of the EXIT card for `spec`; hd: also its 4x version (false if the HD
// words lack one of its parts).
bool Compose(const std::vector<uint8_t>& txd, const Spec& spec, bool lit, bool hd, std::vector<uint8_t>& low,
             std::vector<uint8_t>& high) {
    Card basec;
    if (!LoadCard(txd, lit ? "main_092" : "main_007", basec) || basec.runs.size() < 2)
        return false;
    struct Use {
        const Card* card;
        int s, e;
    };
    std::vector<Card> cards;  // the source cards, loaded once each
    std::vector<std::string> names;
    cards.reserve(spec.letters.size());
    std::vector<std::pair<size_t, int>> refs;  // card index, letter index
    for (const Letter& l : spec.letters) {
        const std::string name = lit ? Lit(l.tex) : l.tex;
        size_t i = std::find(names.begin(), names.end(), name) - names.begin();
        if (i == names.size()) {
            Card c;
            if (!LoadCard(txd, name.c_str(), c) || c.runs.size() != std::strlen(l.word)) {
                sh::Log("menu principal: letras de %s no reconocidas", name.c_str());
                return false;
            }
            names.push_back(name);
            cards.push_back(std::move(c));
        }
        refs.push_back({i, l.index});
    }
    std::vector<Use> word;
    int total = 0;
    for (const auto& [ci, li] : refs) {
        const auto [s, e] = cards[ci].runs[size_t(li)];
        word.push_back({&cards[ci], s, e});
        total += e - s + 1;
    }
    constexpr int kGap = 2;  // blank columns between two letters (as on the disc's cards)
    total += kGap * int(word.size() - 1);
    // The OPTIONS card with its word erased: each row from a block of 12 columns left of the word
    // (the bar's dithering kept).
    const int bx0 = basec.runs.front().first - 2, bx1 = basec.runs.back().second + 2;
    const int ref0 = bx0 - 12;
    low = basec.tex.rgba;
    for (int y = kBandY0; y <= kBandY1; ++y)
        for (int x = bx0; x <= bx1; ++x)
            std::memcpy(&low[(size_t(y) * kCardW + x) * 4], &basec.tex.rgba[(size_t(y) * kCardW + ref0 + (x - ref0) % 12) * 4],
                        4);
    // The letters, each with a column of its bar on both sides, centred on the erased word.
    const float centre = 0.5f * float(basec.runs.front().first + basec.runs.back().second + 1);
    std::vector<int> at;
    int x = int(centre - 0.5f * float(total) + 0.5f);
    for (const Use& u : word) {
        at.push_back(x);
        for (int y = kBandY0; y <= kBandY1; ++y)
            std::memcpy(&low[(size_t(y) * kCardW + x - 1) * 4], &u.card->tex.rgba[(size_t(y) * kCardW + u.s - 1) * 4],
                        size_t(u.e - u.s + 3) * 4);
        x += u.e - u.s + 1 + kGap;
    }
    high.clear();
    if (!hd)
        return true;
    // HD: the 4x card with its word's box cleaned, and the same letters from their 4x layers.
    if (!sh::MenuWordsParts(basec.hash, kCardW, kCardH, basec.tex.rgba.data(), &high, nullptr))
        return true;
    for (size_t i = 0; i < word.size(); ++i) {
        std::vector<uint8_t> layer;
        const Card& c = *word[i].card;
        if (!sh::MenuWordsParts(c.hash, kCardW, kCardH, c.tex.rgba.data(), nullptr, &layer)) {
            high.clear();
            return true;
        }
        const int k = int(kScale);
        OverBlock(high, kCardW * kScale, (at[i] - 1) * k, kBandY0 * k, layer, kCardW * kScale, (word[i].s - 1) * k,
                  kBandY0 * k, (word[i].e - word[i].s + 3) * k, (kBandY1 - kBandY0 + 1) * k);
    }
    return true;
}

bool BuildArt(int lang, bool hd, Built& out) {
    for (int pass = 0; pass < 2; ++pass) {
        const Spec& spec = kSpecs[pass == 0 ? std::clamp(lang, 0, 4) : 0];  // then English
        std::vector<uint8_t> txd;
        if (!sh::disc::OneFile(sh::disc::ReadAll(sh::g_game_dir / "files" / "advertise" / spec.dir / "adv_mainmenu.one"),
                               "ADV_MAINMENU.TXD", txd))
            continue;
        std::vector<uint8_t> low[2], high[2];
        if (!Compose(txd, spec, false, hd, low[0], high[0]) || !Compose(txd, spec, true, hd, low[1], high[1]))
            continue;
        out.hd = !high[0].empty() && !high[1].empty();
        for (int i = 0; i < 2; ++i)
            out.rgba[i] = std::move(out.hd ? high[i] : low[i]);
        out.w = out.hd ? kCardW * kScale : kCardW;
        out.h = out.hd ? kCardH * kScale : kCardH;
        sh::Log("menu principal: tarjeta SALIR (%s, %s)", spec.dir, out.hd ? "HD" : "original");
        return true;
    }
    sh::Log("menu principal: sin tarjeta SALIR (faltan texturas del disco)");
    return false;
}

// Built off the game thread (disc archives, HD layers); uploaded by the game thread.
std::atomic<int> g_art_state{0};  // 0 idle, 1 building, 2 built
Built g_built;
bool g_built_ok = false;
int g_art_key = -1;      // language * 2 + HD of the art in the slots (or being built)
bool g_art_up = false;   // slots 8 / 9 hold it

void ArtFrame() {
    const int lang = sh::g_game_language >= 0 ? sh::g_game_language : sh::g_settings.language;
    const bool hd = sh::MenuWordsReady();
    const int key = std::clamp(lang, 0, 4) * 2 + (hd ? 1 : 0);
    if (g_art_state.load(std::memory_order_acquire) == 2) {
        if (g_built_ok) {
            if (g_built.hd) {
                for (unsigned i = 0; i < 2; ++i)
                    gxc::set_opt_texture_mipped(8 + i, g_built.w, g_built.h, g_built.rgba[i].data());
            } else {
                for (unsigned i = 0; i < 2; ++i)
                    gxc::set_opt_texture_exact(8 + i, g_built.w, g_built.h, g_built.rgba[i].data());
            }
            g_art_up = true;
        }
        g_built = Built{};
        g_art_state.store(0, std::memory_order_release);
    }
    if (key != g_art_key && g_art_state.load(std::memory_order_acquire) == 0) {
        g_art_key = key;
        g_art_state.store(1, std::memory_order_release);
        std::thread([lang, hd] {
            g_built_ok = BuildArt(lang, hd, g_built);
            g_art_state.store(2, std::memory_order_release);
        }).detach();
    }
}

void Publish(uint32_t obj) {
    gxc::MainExit& m = gxc::g_main_exit;
    for (int c = 0; c < 4; ++c)
        for (int k = 0; k < 2; ++k)
            m.tex[c][k] = g_cards.texel[c][k];
    m.cursor = g_sel ? int(g_cell) : int(sh::Read32(obj + 0x90u));
    m.selected = g_sel;
    m.art = g_art_up;
    m.frame = gxc::g_hud_frame != 0 ? gxc::g_hud_frame : 1;
}
}  // namespace

// fn_1_4D50: ADV_MAINMENU per-frame OnExec (every mode): the cards' textures for gxcore, the art.
PPC_EXTERN_FUNC(sub_90004E3C_orig);
void wrap_fn_1_4D50(PPCContext& ctx, uint8_t* base) {
    const uint32_t lr = ctx.lr;
    const uint32_t obj = ctx.r[3];
    static uint32_t s_obj = 0;
    if (obj != s_obj) {  // a new menu: nothing of the last one's cursor (its textures are gone)
        s_obj = obj;
        g_sel = false;
    }
    if (!sh::g_settings.main_menu_exit) {
        if (g_sel) {
            Frame f(ctx);
            Unselect(ctx, base);
        }
        g_cards_ok = false;
    } else {
        g_cards_ok = FindCards(g_cards);
        if (g_sel && (!g_cards_ok || sh::Read32(obj + 0x28u) != 5u)) {
            Frame f(ctx);
            Unselect(ctx, base);
        }
        if (g_cards_ok) {
            static bool s_logged = false;
            if (!s_logged && Verbose()) {
                s_logged = true;
                for (int c = 0; c < 4; ++c)
                    sh::Log("menu principal: celda %d texturas %08X/%08X texeles %08X/%08X", c, g_cards.tex[c][0],
                            g_cards.tex[c][1], g_cards.texel[c][0], g_cards.texel[c][1]);
            }
            ArtFrame();
            Publish(obj);
        }
    }
    ctx.r[3] = obj;
    ctx.lr = lr;
    sub_90004E3C_orig(ctx, base);
    ctx.lr = lr;
}

// fn_1_47D8: main menu cursor (mode 5), with the EXIT card under the lower row.
PPC_EXTERN_FUNC(sub_900048C4_orig);
void wrap_fn_1_47D8(PPCContext& ctx, uint8_t* base) {
    const uint32_t lr = ctx.lr;
    const uint32_t obj = ctx.r[3];
    if (sh::g_settings.main_menu_exit && g_cards_ok && gxc::g_main_exit.art) {
        Frame frame(ctx);
        const uint32_t cell = sh::Read32(obj + 0x90u);
        bool handled = false;
        if (!g_sel) {
            if ((cell == 1 || cell == 3) && Dir(ctx, base, kDown)) {
                Sound(ctx, base, kSeCursor);
                Select(ctx, base, obj, cell);
                if (Verbose())
                    sh::Log("menu principal: SALIR seleccionado (desde la celda %u)", cell);
                handled = true;
            }
        } else {
            handled = true;
            if (Dir(ctx, base, kUp)) {
                Sound(ctx, base, kSeCursor);
                Unselect(ctx, base);
                if (Verbose())
                    sh::Log("menu principal: vuelta a la celda %u", g_cell);
            } else {
                ctx.r[3] = obj, ctx.r[4] = 4;
                sub_900043C4(ctx, base);  // fn_1_42D8: the cursor's highlight animation keeps looping
                ctx.r[3] = kPad, ctx.r[4] = 0xFFFFFFFFu;
                sub_800A9398(ctx, base);
                const uint32_t button = ctx.r[3];  // 1 back, 2 decide, 3 help
                if (button == 1) {
                    // The game's Back on this menu: to the title screen.
                    Sound(ctx, base, kSeBack);
                    Unselect(ctx, base);
                    sh::Write32(obj + 0x48u, 0);
                    sh::Write32(obj + 0x2Cu, 2);
                } else if (button == 2) {
                    Sound(ctx, base, kSeDecide);
                    aurora_quitdlg_request_open();
                    if (Verbose())
                        sh::Log("menu principal: SALIR pulsado, se pregunta");
                }
            }
        }
        if (handled) {
            gxc::g_main_exit.selected = g_sel;
            gxc::g_main_exit.cursor = g_sel ? int(g_cell) : int(cell);
            ctx.lr = lr;
            return;
        }
    }
    ctx.r[3] = obj;
    sub_900048C4_orig(ctx, base);
    ctx.lr = lr;
}
