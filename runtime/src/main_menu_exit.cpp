// EXIT card in the main menu ("Otros" option main_menu_exit). Uses native_menu.h:
// - hle.cpp Expand2 -> MainMenuAfterExpand: MAIN.ANM gets a card cloned from OPTIONS (main_200 /
//   main_201, built from letters of the disc's own card words) and the segment exit..exitented.
// - wrap fn_1_47D8 (cursor, mode 5): Down from a lower card selects EXIT, Up returns, A plays the
//   decide segment then opens the PC quit dialog, B is the game's Back.
// - button_icons.cpp texture hook: 4x art when HD menu words are on.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <xxhash.h>

#include "disc_assets.h"
#include "native_menu.h"
#include "ppc_recomp_shared.h"
#include "runtime.h"

extern "C" void aurora_quitdlg_request_open();  // aurora pc_menu_quit.inc

namespace gxruntime::gxcore {
std::vector<std::uint8_t> decode_texture(std::uint32_t fmt, std::uint32_t w, std::uint32_t h, const std::uint8_t* data,
                                         std::size_t size);
}

namespace {
using sh::disc::Tex;

using namespace sh::menu;

constexpr uint32_t kCardW = 266, kCardH = 116;
constexpr int kBandY0 = 44, kBandY1 = 69;  // rows of the card's word
constexpr uint32_t kScale = 4;             // HD menu words
constexpr uint32_t kOrigLabels = 61;
constexpr uint32_t kExit = 61, kExited = 62, kExiteded = 63, kExitent = 64, kExitented = 65;
constexpr uint32_t kSlot = 4;  // the cursor's slot
// Half a row under the lower row, between OPTIONS and 2P.
constexpr CardSpec kExitCard{1,  33, {6, 8},
                             {"opt", "opted", "opteded", "optent", "optented"},
                             {"exit", "exited", "exiteded", "exitent", "exitented"},
                             -149.0f, -75.05f, "main_200", "main_201"};
// g_guest_scratch layout
constexpr uint32_t kScKeys = 0x000;    // 66 x {char*, f32}
constexpr uint32_t kScLabels = 0x220;  // 5 x 16 B
constexpr uint32_t kScName = 0x280;    // 16 B

bool Verbose() {
    static const bool on = std::getenv("SH_MAINMENU_LOG") != nullptr;
    return on;
}

// ---- art ----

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

struct Art {
    int key = -1;                  // language * 2 + HD asked
    std::vector<uint8_t> low[2];   // plain, lit: 266 x 116
    std::vector<uint8_t> high[2];  // their 4x versions (empty: none)
};
std::mutex g_art_mu;
std::shared_ptr<const Art> g_art;

bool BuildArt(int lang, bool hd, Art& out) {
    for (int pass = 0; pass < 2; ++pass) {
        const Spec& spec = kSpecs[pass == 0 ? std::clamp(lang, 0, 4) : 0];  // then English
        std::vector<uint8_t> txd;
        if (!sh::disc::OneFile(sh::disc::ReadAll(sh::g_game_dir / "files" / "advertise" / spec.dir / "adv_mainmenu.one"),
                               "ADV_MAINMENU.TXD", txd))
            continue;
        std::vector<uint8_t> low[2], high[2];
        if (!Compose(txd, spec, false, hd, low[0], high[0]) || !Compose(txd, spec, true, hd, low[1], high[1]))
            continue;
        const bool has_hd = !high[0].empty() && !high[1].empty();
        for (int i = 0; i < 2; ++i) {
            out.low[i] = std::move(low[i]);
            if (has_hd)
                out.high[i] = std::move(high[i]);
        }
        sh::Log("menu principal: tarjeta SALIR (%s, %s)", spec.dir, has_hd ? "HD" : "original");
        return true;
    }
    sh::Log("menu principal: sin tarjeta SALIR (faltan texturas del disco)");
    return false;
}

std::shared_ptr<const Art> GetArt() {
    const int lang = std::clamp(sh::g_game_language >= 0 ? sh::g_game_language : sh::g_settings.language, 0, 4);
    const bool hd = sh::MenuWordsReady();
    const int key = lang * 2 + (hd ? 1 : 0);
    {
        std::lock_guard<std::mutex> lock(g_art_mu);
        if (g_art && g_art->key == key)
            return g_art;
    }
    auto art = std::make_shared<Art>();
    art->key = key;
    if (!BuildArt(lang, hd, *art))
        return nullptr;
    std::lock_guard<std::mutex> lock(g_art_mu);
    g_art = art;
    return art;
}

// ---- menu state ----

uint32_t Data() { return g_rel_sec[1][6]; }  // advertiseD .data
uint32_t OrigKeys() { return Data() + 0xC0Cu; }
uint32_t Table() {  // MAIN's label table (0: not loaded)
    const uint32_t data = Data();
    return data != 0 && sh::Read32(data + 0xDF4u) == 3u ? data + 0xDF4u : 0u;
}
bool Patched(uint32_t table) {
    return sh::Read32(table + 4u) == kOrigLabels + 5u && sh::Read32(table + 8u) == sh::g_guest_scratch + kScKeys;
}
bool Ready(uint32_t obj) {  // this menu's movie has the EXIT card
    const uint32_t table = sh::Read32(obj + 0x38u);
    return sh::g_settings.main_menu_exit && sh::g_guest_scratch != 0 && IsRam(table) && Patched(table);
}

bool g_sel = false;           // EXIT has the cursor
uint32_t g_cell = 3;          // lower card the cursor came from (+0x90 keeps it)
bool g_quit_pending = false;  // decide segment playing; ask when it ends

void SelectExit(PPCContext& ctx, uint8_t* base, uint32_t obj) {
    SetSlotKeys(ctx, base, obj, kSlot, kExit, kExited, kExiteded);
}
void Deselect(PPCContext& ctx, uint8_t* base, uint32_t obj) {
    g_sel = false;
    SetSlotCell(ctx, base, obj, kSlot, g_cell);
}
}  // namespace

namespace sh {
// hle.cpp, after each Expand2. Returns the stream's (new) size.
uint32_t MainMenuAfterExpand(PPCContext& ctx, uint8_t* base, uint32_t dst, uint32_t size) {
    if (!g_settings.main_menu_exit || g_guest_scratch == 0 || size < 0x100u || size > 0x200000u)
        return size;
    const uint8_t* p = GuestPtr(dst, size);
    if (p == nullptr || p[0] != 0xB1 || p[1] != 0x01 || p[2] != 0 || p[3] != 0)
        return size;
    static constexpr char kTag[] = "optented";  // only MAIN.ANM has it
    if (std::search(p, p + size, kTag, kTag + sizeof kTag) == p + size)
        return size;
    const uint32_t table = Table();
    if (table == 0)
        return size;
    if (Patched(table))  // menu reloaded with advertiseD still resident
        RestoreLabels(table, OrigKeys(), kOrigLabels);
    const uint32_t cap = Read32(table + 0x24u);
    const uint32_t opt = Read32(OrigKeys() + 17u * 8u);
    if (Read32(table + 4u) != kOrigLabels || Read32(table + 8u) != OrigKeys() || cap < size || !IsRam(opt) ||
        std::strcmp(reinterpret_cast<const char*>(GuestPtr(opt, 4)), "opt") != 0)
        return size;

    const auto t0 = std::chrono::steady_clock::now();
    const std::shared_ptr<const Art> art = GetArt();
    if (!art)
        return size;
    GuestFrame frame(ctx);
    const uint32_t name = g_guest_scratch + kScName;
    const uint32_t dict = CurrentTexDict(ctx, base);
    const uint32_t model = IsRam(dict) ? FindTexture(ctx, base, dict, "main_007", name) : 0u;
    if (!IsRam(model)) {
        Log("menu principal: sin diccionario del menú al cargar MAIN.ANM");
        return size;
    }
    if (!IsRam(FindTexture(ctx, base, dict, kExitCard.plain_tex, name)) &&
        (!AddTexture(ctx, base, dict, model, kExitCard.plain_tex, art->low[0], kCardW, kCardH, name) ||
         !AddTexture(ctx, base, dict, model, kExitCard.lit_tex, art->low[1], kCardW, kCardH, name)))
        return size;
    std::string err;
    const size_t n = AddCard(GuestPtr(dst, cap), size, cap, kExitCard, &err);
    if (n == 0) {
        Log("menu principal: MAIN.ANM sin tarjeta SALIR (%s)", err.c_str());
        return size;
    }
    ExtendLabels(table, g_guest_scratch + kScKeys, g_guest_scratch + kScLabels, kExitCard.new_labels.data(), 5);
    g_sel = false;
    g_quit_pending = false;
    Log("menu principal: tarjeta SALIR nativa en MAIN.ANM (%u → %zu B, %.1f ms)", size, n,
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    return uint32_t(n);
}

bool MainExitReplace(uint32_t w, uint32_t h, const uint8_t* rgba, std::vector<uint8_t>& out, uint32_t& out_w,
                     uint32_t& out_h) {
    if (w != kCardW || h != kCardH || !MenuWordsActive())
        return false;
    std::shared_ptr<const Art> art;
    {
        std::lock_guard<std::mutex> lock(g_art_mu);
        art = g_art;
    }
    if (!art || art->high[0].empty())
        return false;
    for (int k = 0; k < 2; ++k)
        if (art->low[k].size() == size_t(w) * h * 4 && std::memcmp(rgba, art->low[k].data(), art->low[k].size()) == 0) {
            out = art->high[k];
            out_w = kCardW * kScale;
            out_h = kCardH * kScale;
            return true;
        }
    return false;
}
}  // namespace sh

// fn_1_4D50: ADV_MAINMENU OnExec, every mode.
PPC_EXTERN_FUNC(sub_90004E3C_orig);
void wrap_fn_1_4D50(PPCContext& ctx, uint8_t* base) {
    const uint32_t lr = ctx.lr;
    const uint32_t obj = ctx.r[3];
    static uint32_t s_obj = 0;
    if (obj != s_obj) {
        s_obj = obj;
        g_sel = false;
        g_quit_pending = false;
    }
    const uint32_t mode = sh::Read32(obj + 0x28u);
    if (mode != 5u && mode != 1u)
        g_sel = false;
    sub_90004E3C_orig(ctx, base);
    ctx.lr = lr;
}

// Returns true if the frame's input was ours.
static bool ExitCursor(PPCContext& ctx, uint8_t* base, uint32_t obj) {
    if (g_quit_pending) {  // decide segment over; SetMode(5) put the slot back on +0x90's card
        g_quit_pending = false;
        if (g_sel)
            SelectExit(ctx, base, obj);
        aurora_quitdlg_request_open();
        if (Verbose())
            sh::Log("menu principal: SALIR pulsado, se pregunta");
    }
    if (!g_sel) {
        const uint32_t cell = sh::Read32(obj + 0x90u);
        if ((cell != 1 && cell != 3) || !PadDir(ctx, base, kDown))
            return false;
        PlaySe(ctx, base, kSeCursor);
        g_sel = true;
        g_cell = cell;
        SelectExit(ctx, base, obj);
        return true;
    }
    if (PadDir(ctx, base, kUp)) {
        PlaySe(ctx, base, kSeCursor);
        Deselect(ctx, base, obj);
        return true;
    }
    TickSlot(ctx, base, obj, kSlot);
    switch (PadButton(ctx, base)) {
    case kBack:  // the game's Back here: title screen
        PlaySe(ctx, base, kSeBack);
        Deselect(ctx, base, obj);
        sh::Write32(obj + 0x48u, 0);
        sh::Write32(obj + 0x2Cu, 2);
        break;
    case kDecide:
        PlaySe(ctx, base, kSeDecide);
        PlayDecide(obj, kExitent, kExitented, 5);
        g_quit_pending = true;
        break;
    default:
        break;
    }
    return true;
}

// fn_1_47D8: main menu cursor (mode 5).
PPC_EXTERN_FUNC(sub_900048C4_orig);
void wrap_fn_1_47D8(PPCContext& ctx, uint8_t* base) {
    const uint32_t lr = ctx.lr;
    const uint32_t obj = ctx.r[3];
    if (!Ready(obj)) {
        g_sel = false;
    } else {
        GuestFrame frame(ctx);
        if (ExitCursor(ctx, base, obj)) {
            ctx.lr = lr;
            return;
        }
    }
    ctx.r[3] = obj;
    sub_900048C4_orig(ctx, base);
    ctx.lr = lr;
}
