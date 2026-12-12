// EXIT card in the game's main menu (option "Botón SALIR en el menú principal", Otros).
//
// Native: the menu's own movie (MAIN.ANM) gets a fifth card and its own cursor segment, and the
// game draws and animates it like the other four.
// - hle.cpp Expand2 → MainMenuAfterExpand: when the decompressed stream is MAIN.ANM (chunk 0x1B1
//   with the "opt" labels), two textures are added to the current dictionary (ADV_MAINMENU.TXD,
//   current at that point): main_200 / main_201, the OPTIONS card with its word replaced by EXIT
//   letters cut from the game's own card words (plain / lit). Then maestro_exit.cpp adds the card
//   (o35 plain, o36 lit) and the segment exit 841 / exited 850 / exiteded 890 / exitent 891 /
//   exitented 905, cloned from OPTIONS' opt..optented, moved half a row under the lower row.
// - The model's label table (advertiseD data+0xDF4: {3, 61 labels, data+0xC0C}) is repointed to a
//   66-entry copy in g_guest_scratch with the five new labels (61..65), resolved by the game's
//   loader right after (FindStringLabel → frame).
// - fn_1_47D8 (mode 5, cursor; cell at +0x90) is wrapped: Down on a lower card puts the cursor
//   slot (4) on keys {61, 62, 63} (exit loop) while +0x90 keeps the card it came from (tables of 4
//   are indexed with it); Up goes back; A plays exitent → exitented (mode 1, as the game's own
//   decide) and then opens the PC quit dialog; B is the game's Back (title screen).
// - HD menu words on: gxcore's texture hook (button_icons.cpp) gets the 4x art for these texels.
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

#include "ppc_recomp_shared.h"
#include "runtime.h"

extern "C" void aurora_quitdlg_request_open();  // aurora pc_menu_quit.inc

namespace gxruntime::gxcore {
std::vector<std::uint8_t> decode_texture(std::uint32_t fmt, std::uint32_t w, std::uint32_t h, const std::uint8_t* data,
                                         std::size_t size);
}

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
using sh::disc::Tex;

constexpr uint32_t kPad = 0x80303EC8u;       // the game's pad reader
constexpr uint32_t kSoundMan = 0x8042C388u;  // sound manager pointer
constexpr uint32_t kSeCursor = 0xE007u, kSeDecide = 0xE008u, kSeBack = 0xE009u;
constexpr uint32_t kUp = 8, kDown = 4;
constexpr uint32_t kCardW = 266, kCardH = 116;
constexpr int kBandY0 = 44, kBandY1 = 69;  // rows of the card's word (its bar)
constexpr uint32_t kScale = 4;             // HD menu words
// The card's place: half a row under the lower row, between its two cards (from OPTIONS at
// (432.8, -312.9) and 2P at (134.8, -312.9) in the movie's units).
constexpr float kDx = -149.0f, kDy = -75.05f;
constexpr uint32_t kOrigLabels = 61, kLabels = 66;
constexpr uint32_t kExit = 61, kExited = 62, kExiteded = 63, kExitent = 64, kExitented = 65;
const char* const kNewLabels[5] = {"exit", "exited", "exiteded", "exitent", "exitented"};
// g_guest_scratch layout
constexpr uint32_t kScKeys = 0x000;   // 66 x {char*, f32}
constexpr uint32_t kScLabels = 0x220; // 5 x 16 B label strings
constexpr uint32_t kScNames = 0x280;  // 3 x 16 B texture names

bool Verbose() {  // SH_MAINMENU_LOG: test log
    static const bool on = std::getenv("SH_MAINMENU_LOG") != nullptr;
    return on;
}

struct Frame {  // guest calls with our own small stack frame
    PPCContext& ctx;
    uint32_t sp;
    explicit Frame(PPCContext& c) : ctx(c), sp(c.r[1]) {
        ctx.r[1] = sp - 0x40u;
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

// GX RGBA8: 4x4 tiles of 64 bytes, the 16 AR pairs then the 16 GB pairs.
std::vector<uint8_t> EncodeRgba8(const uint8_t* rgba, uint32_t w, uint32_t h) {
    const uint32_t W = (w + 3) & ~3u, H = (h + 3) & ~3u;
    std::vector<uint8_t> out(size_t(W) * H * 4, 0);
    size_t o = 0;
    for (uint32_t ty = 0; ty < H; ty += 4)
        for (uint32_t tx = 0; tx < W; tx += 4, o += 64)
            for (uint32_t i = 0; i < 16; ++i) {
                const uint32_t x = tx + i % 4, y = ty + i / 4;
                if (x >= w || y >= h)
                    continue;
                const uint8_t* p = &rgba[(size_t(y) * w + x) * 4];
                out[o + i * 2] = p[3];
                out[o + i * 2 + 1] = p[0];
                out[o + 32 + i * 2] = p[1];
                out[o + 32 + i * 2 + 1] = p[2];
            }
    return out;
}

void PutString(uint32_t ea, const char* s) {
    const size_t n = std::strlen(s) + 1;
    std::memcpy(sh::GuestPtr(ea, uint32_t(n)), s, n);
}

uint32_t FindTex(PPCContext& ctx, uint8_t* base, uint32_t dict, const char* name) {
    const uint32_t ea = sh::g_guest_scratch + kScNames;
    PutString(ea, name);
    ctx.r[3] = dict, ctx.r[4] = ea;
    sub_801A4BBC(ctx, base);  // RwTexDictionaryFindNamedTexture
    return ctx.r[3];
}

// A 32-bit texture raster (as the game makes its own at run time: RwRasterCreate(w, h, 32,
// rwRASTERTYPETEXTURE), raw write lock), named and added to `dict`. False: nothing added.
bool AddTexture(PPCContext& ctx, uint8_t* base, uint32_t dict, uint32_t model, const char* name,
                const std::vector<uint8_t>& rgba) {
    ctx.r[3] = kCardW, ctx.r[4] = kCardH, ctx.r[5] = 32, ctx.r[6] = 4;
    sub_801A19D4(ctx, base);  // RwRasterCreate
    const uint32_t raster = ctx.r[3];
    if (!IsRam(raster))
        return false;
    ctx.r[3] = raster, ctx.r[4] = 0, ctx.r[5] = 9;
    sub_801A1AC8(ctx, base);  // RwRasterLock(write | raw)
    const uint32_t pixels = ctx.r[3];
    const uint32_t stride = sh::Read32(raster + 0x18u), height = sh::Read32(raster + 0x10u);
    const std::vector<uint8_t> tex = EncodeRgba8(rgba.data(), kCardW, kCardH);
    const bool fits = IsRam(pixels) && size_t(stride) * height >= tex.size();
    if (Verbose()) {
        const uint8_t* r = sh::GuestPtr(raster, 0x60);
        char hex[0x60 * 2 + 1];
        for (int i = 0; i < 0x60; ++i)
            std::snprintf(hex + i * 2, 3, "%02X", r[i]);
        sh::Log("menu principal: %s ráster %08X píxeles %08X paso %u alto %u (%zu B) %s", name, raster, pixels, stride,
                height, tex.size(), hex);
    }
    if (fits)
        std::memcpy(sh::GuestPtr(pixels, uint32_t(tex.size())), tex.data(), tex.size());
    ctx.r[3] = raster;
    sub_801A16A0(ctx, base);  // RwRasterUnlock
    if (!fits) {
        sh::Log("menu principal: ráster de %s inesperado (paso %u, alto %u)", name, stride, height);
        return false;
    }
    ctx.r[3] = raster;
    sub_801A4874(ctx, base);  // RwTextureCreate
    const uint32_t texture = ctx.r[3];
    if (!IsRam(texture))
        return false;
    sh::Write32(texture + 0x50u, sh::Read32(model + 0x50u));  // the card's filtering / addressing
    const uint32_t ea = sh::g_guest_scratch + kScNames;
    PutString(ea, name);
    ctx.r[3] = texture, ctx.r[4] = ea;
    sub_801A49E4(ctx, base);  // RwTextureSetName
    ctx.r[3] = dict, ctx.r[4] = texture;
    sub_801A4B3C(ctx, base);  // RwTexDictionaryAddTexture
    return true;
}

uint32_t Registry() {  // MAIN's model record in advertiseD (0: not that menu)
    const uint32_t data = g_rel_sec[1][6];
    if (data == 0)
        return 0;
    const uint32_t reg = data + 0xDF4u;
    return sh::Read32(reg) == 3u ? reg : 0u;
}

bool Ready(uint32_t obj) {  // this menu's movie has the EXIT card
    const uint32_t reg = sh::Read32(obj + 0x38u);
    return sh::g_settings.main_menu_exit && sh::g_guest_scratch != 0 && IsRam(reg) &&
           sh::Read32(reg + 4u) == kLabels && sh::Read32(reg + 8u) == sh::g_guest_scratch + kScKeys;
}

// ---- cursor ----

bool g_sel = false;           // EXIT has the cursor
uint32_t g_cell = 3;          // the lower card +0x90 keeps meanwhile
bool g_quit_pending = false;  // decide animation playing: ask when it ends

void SlotExit(PPCContext& ctx, uint8_t* base, uint32_t obj) {
    sh::Write32(obj + 0x350u + 4u * 0xCu, kExit);
    sh::Write32(obj + 0x354u + 4u * 0xCu, kExited);
    sh::Write32(obj + 0x358u + 4u * 0xCu, kExiteded);
    ctx.r[3] = obj, ctx.r[4] = 4;
    sub_90004114(ctx, base);  // fn_1_4028: head to the segment's start
}
void SlotCell(PPCContext& ctx, uint8_t* base, uint32_t obj, uint32_t cell) {
    ctx.r[3] = obj, ctx.r[4] = 4, ctx.r[5] = cell;
    sub_90004144(ctx, base);  // fn_1_4058: the card's segment
    ctx.r[3] = obj, ctx.r[4] = 4;
    sub_90004114(ctx, base);
}
}  // namespace

namespace sh {
// hle.cpp, after each Expand2: MAIN.ANM gets the EXIT card. Returns the (new) size.
uint32_t MainMenuAfterExpand(PPCContext& ctx, uint8_t* base, uint32_t dst, uint32_t size) {
    if (!g_settings.main_menu_exit || g_guest_scratch == 0 || size < 0x100u || size > 0x200000u)
        return size;
    const uint8_t* p = GuestPtr(dst, size);
    if (p == nullptr || p[0] != 0xB1 || p[1] != 0x01 || p[2] != 0 || p[3] != 0)
        return size;
    const uint32_t reg = Registry();
    const uint32_t data = g_rel_sec[1][6];
    const uint32_t cap = reg != 0 ? Read32(reg + 0x24u) : 0u;
    static constexpr char kTag[] = "optented";  // OPTIONS' last label: only MAIN.ANM has it
    if (reg == 0 || Read32(reg + 4u) != kOrigLabels || Read32(reg + 8u) != data + 0xC0Cu || cap < size ||
        std::search(p, p + size, kTag, kTag + sizeof kTag) == p + size)
        return size;
    {  // label 17 must be "opt": it is this menu's table
        const uint32_t s = Read32(data + 0xC0Cu + 17u * 8u);
        if (!IsRam(s) || std::strcmp(reinterpret_cast<const char*>(GuestPtr(s, 4)), "opt") != 0)
            return size;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const std::shared_ptr<const Art> art = GetArt();
    if (!art)
        return size;
    Frame frame(ctx);
    ctx.r[3] = 0;
    sub_801A4C98(ctx, base);  // RwTexDictionaryGetCurrent
    const uint32_t dict = ctx.r[3];
    const uint32_t model = IsRam(dict) ? FindTex(ctx, base, dict, "main_007") : 0u;
    if (!IsRam(model)) {
        Log("menu principal: sin diccionario del menú al cargar MAIN.ANM");
        return size;
    }
    if (!IsRam(FindTex(ctx, base, dict, "main_200")) &&
        (!AddTexture(ctx, base, dict, model, "main_200", art->low[0]) ||
         !AddTexture(ctx, base, dict, model, "main_201", art->low[1])))
        return size;
    std::string err;
    const size_t n = MaestroAddExitCard(GuestPtr(dst, cap), size, cap, {kDx, kDy, "main_200", "main_201"}, &err);
    if (n == 0) {
        Log("menu principal: MAIN.ANM sin tarjeta SALIR (%s)", err.c_str());
        return size;
    }
    // The label table: the game's 61, then ours.
    const uint32_t keys = g_guest_scratch + kScKeys;
    std::memcpy(GuestPtr(keys, kOrigLabels * 8u), GuestPtr(data + 0xC0Cu, kOrigLabels * 8u), kOrigLabels * 8u);
    for (uint32_t i = 0; i < 5; ++i) {
        const uint32_t s = g_guest_scratch + kScLabels + i * 16u;
        PutString(s, kNewLabels[i]);
        Write32(keys + (kOrigLabels + i) * 8u, s);
        Write32(keys + (kOrigLabels + i) * 8u + 4u, 0);
    }
    Write32(reg + 8u, keys);
    Write32(reg + 4u, kLabels);
    g_sel = false;
    g_quit_pending = false;
    Log("menu principal: tarjeta SALIR nativa en MAIN.ANM (%u → %zu B, %.1f ms)", size, n,
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    return uint32_t(n);
}

// button_icons.cpp texture hook: the 4x EXIT art for its texels (HD menu words on).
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

// fn_1_4D50: ADV_MAINMENU per-frame OnExec (every mode).
PPC_EXTERN_FUNC(sub_90004E3C_orig);
void wrap_fn_1_4D50(PPCContext& ctx, uint8_t* base) {
    const uint32_t lr = ctx.lr;
    const uint32_t obj = ctx.r[3];
    static uint32_t s_obj = 0;
    if (obj != s_obj) {  // a new menu
        s_obj = obj;
        g_sel = false;
        g_quit_pending = false;
    }
    const uint32_t mode = sh::Read32(obj + 0x28u);
    static int s_trace = 0;  // TMPDBG
    if (Verbose() && g_quit_pending)
        s_trace = 40;
    if (s_trace > 0) {
        --s_trace;
        float head;
        const uint32_t hb = sh::Read32(obj + 0x34u);
        std::memcpy(&head, &hb, 4);
        sh::Log("TMPDBG modo %u pide %u cabezal %.1f ranura %u/%u/%u celda %u sel %d", mode, sh::Read32(obj + 0x2Cu), head,
                sh::Read32(obj + 0x380u), sh::Read32(obj + 0x384u), sh::Read32(obj + 0x388u), sh::Read32(obj + 0x90u),
                int(g_sel));
    }
    if (g_sel && mode != 5u && mode != 1u)
        g_sel = false;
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
    if (Ready(obj)) {
        Frame frame(ctx);
        if (g_quit_pending) {  // the decide animation has ended
            g_quit_pending = false;
            if (g_sel)  // the game's SetMode(5) put the slot back on +0x90's card
                SlotExit(ctx, base, obj);
            aurora_quitdlg_request_open();
            if (Verbose())
                sh::Log("menu principal: SALIR pulsado, se pregunta");
        }
        const uint32_t cell = sh::Read32(obj + 0x90u);
        bool handled = false;
        if (!g_sel) {
            if ((cell == 1 || cell == 3) && Dir(ctx, base, kDown)) {
                Sound(ctx, base, kSeCursor);
                g_sel = true;
                g_cell = cell;
                SlotExit(ctx, base, obj);
                if (Verbose())
                    sh::Log("menu principal: SALIR seleccionado (desde la celda %u)", cell);
                handled = true;
            }
        } else {
            handled = true;
            if (Dir(ctx, base, kUp)) {
                Sound(ctx, base, kSeCursor);
                g_sel = false;
                SlotCell(ctx, base, obj, g_cell);
                if (Verbose())
                    sh::Log("menu principal: vuelta a la celda %u", g_cell);
            } else {
                ctx.r[3] = obj, ctx.r[4] = 4;
                sub_900043C4(ctx, base);  // fn_1_42D8: the highlight loop
                ctx.r[3] = kPad, ctx.r[4] = 0xFFFFFFFFu;
                sub_800A9398(ctx, base);
                const uint32_t button = ctx.r[3];  // 1 back, 2 decide, 3 help
                if (button == 1) {
                    // The game's Back on this menu: to the title screen.
                    Sound(ctx, base, kSeBack);
                    g_sel = false;
                    SlotCell(ctx, base, obj, g_cell);
                    sh::Write32(obj + 0x48u, 0);
                    sh::Write32(obj + 0x2Cu, 2);
                } else if (button == 2) {
                    // As the game's decide: play exitent → exitented (mode 1), then back to mode 5.
                    Sound(ctx, base, kSeDecide);
                    sh::Write32(obj + 0x64u, kExitent);
                    sh::Write32(obj + 0x68u, kExitented);
                    sh::Write32(obj + 0x60u, 5);
                    sh::Write32(obj + 0x2Cu, 1);
                    g_quit_pending = true;
                }
            }
        }
        if (handled) {
            ctx.lr = lr;
            return;
        }
    } else {
        g_sel = false;
    }
    ctx.r[3] = obj;
    sub_900048C4_orig(ctx, base);
    ctx.lr = lr;
}
