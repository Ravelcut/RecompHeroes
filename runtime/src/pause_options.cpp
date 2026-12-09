// In-stage pause menu with an Options line: Continue / Restart / Options / Quit.
//
// The game's 1-player pause menu has three lines; fn_80019BFC (ACTION::EnterPauseMode, called
// every frame of pause mode 6 before the START confirm test) moves its cursor (+0x24C, 0..2) with
// up / down, skipping Restart when restarting is not allowed. It is wrapped here
// (config/recomp.ini [wrap]) by the same logic over four lines; the game's cursor is kept on its
// third line (Quit) for both Options and Quit, and START on Options is taken from the pad state
// before the game sees it: it opens the PC options menu (the game stays paused underneath, its pad
// blocked while the menu is up) and closing that menu comes back to the pause menu.
//
// Drawing (gxcore kPause* roles): the box art is drawn one line taller, "Options" in the Quit
// line and Quit (plus the selection bar while it is selected) one line lower. The "Options" word
// and the taller box are built at startup from the pause menu's own textures on the player's disc
// (game_disp<lang>.one): the letters are cut from the game's pre-rendered words (Continue,
// Restart, Quit in the five languages) and set side by side, so the word uses the game's font and
// shading. Nothing of the disc is shipped. The 2-player pause menu (split screen, game_disp2) uses
// the same art and the same cursor function: it gets the Options line too.

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <vector>

#include "ppc_recomp_shared.h"
#include "runtime.h"

extern "C" void aurora_pcmenu_request_open();
extern "C" bool aurora_pcmenu_is_open();
extern "C" uint32_t aurora_pcmenu_take_sounds();
namespace gxruntime::gxcore {
extern std::uint32_t g_hud_frame;
struct PauseOpt {
  std::uint32_t frame = 0;
  std::uint32_t head = 0, quit = 0;
  std::uint32_t extra_rows = 0;
  int sel = 0;
};
extern PauseOpt g_pause_opt;
void set_opt_texture(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba);
}  // namespace gxruntime::gxcore

namespace sh::disc {
std::vector<uint8_t> ReadAll(const std::filesystem::path& p);
bool OneFile(const std::vector<uint8_t>& one, const char* name, std::vector<uint8_t>& out);
struct Tex {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba;
};
bool TxdTexture(const std::vector<uint8_t>& t, const char* name, Tex& out);
}  // namespace sh::disc

namespace {
namespace gxc = gxruntime::gxcore;
using sh::disc::Tex;

constexpr uint32_t kSoundMan = 0x8042C388u;  // sound manager pointer
constexpr uint32_t kSeCursor = 0xE007u, kSeDecide = 0xE008u;
constexpr uint32_t kPadPorts = 0x802408F8u;  // controller port of player 1 / player 2
constexpr uint32_t kPadState = 0x8029BBD0u;  // pad state per port (0x4C bytes): +0x48 repeat record, +0x50 pressed
constexpr uint32_t kTxdDict = 0x8042C3F0u;   // the stage HUD texture dictionary (game_disp)
constexpr uint32_t kDown = 4u, kUp = 8u, kA = 0x100u, kB = 0x200u, kX = 0x400u, kStart = 0x1000u;
constexpr int kExtraRows = 29;  // rows the box art gains: the game's spacing between its lines

// ---- The art ----

constexpr int kW = 128, kH = 32;  // the game's word textures
constexpr int kGH = 40;           // glyph canvas rows (room for the p descender)

bool IsFill(const uint8_t* p) { return p[3] > 0 && std::min({p[0], p[1], p[2]}) >= 0x80; }

// One letter: its white fill and its own share of the dark shading / shadow, rows in texture rows.
struct Glyph {
    int w = 0;
    std::vector<uint8_t> px;  // w x kGH RGBA, alpha 0 = empty
    uint8_t* at(int x, int y) { return &px[(size_t(y) * w + x) * 4]; }
    const uint8_t* at(int x, int y) const { return &px[(size_t(y) * w + x) * 4]; }
    bool has(int x, int y) const { return x >= 0 && x < w && y >= 0 && y < kGH && at(x, y)[3] > 0; }
    // Fill bounding box.
    bool Fb(int& x0, int& y0, int& x1, int& y1) const {
        x0 = y0 = 1 << 20, x1 = y1 = -1;
        for (int y = 0; y < kGH; ++y)
            for (int x = 0; x < w; ++x)
                if (IsFill(at(x, y)))
                    x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
        return x1 >= 0;
    }
    // Rows / columns: copies of a straight segment inserted, or removed, keep the pixel art exact.
    void DupRows(int y, int n) {
        std::vector<uint8_t> o(px.size(), 0);
        for (int r = 0; r < kGH; ++r) {
            const int s = r <= y ? r : r <= y + n ? y : r - n;
            std::memcpy(&o[size_t(r) * w * 4], &px[size_t(s) * w * 4], size_t(w) * 4);
        }
        px.swap(o);
    }
    void DelRows(int y, int n) {
        std::vector<uint8_t> o(px.size(), 0);
        for (int r = 0; r < kGH; ++r) {
            const int d = r < y ? r : r >= y + n ? r - n : -1;
            if (d >= 0)
                std::memcpy(&o[size_t(d) * w * 4], &px[size_t(r) * w * 4], size_t(w) * 4);
        }
        px.swap(o);
    }
    void Shift(int dy) {
        std::vector<uint8_t> o(px.size(), 0);
        for (int r = 0; r < kGH; ++r)
            if (r + dy >= 0 && r + dy < kGH)
                std::memcpy(&o[size_t(r + dy) * w * 4], &px[size_t(r) * w * 4], size_t(w) * 4);
        px.swap(o);
    }
    void DupCols(int x, int n) {
        const int nw = w + n;
        std::vector<uint8_t> o(size_t(nw) * kGH * 4, 0);
        for (int y = 0; y < kGH; ++y)
            for (int c = 0; c < nw; ++c) {
                const int s = c <= x ? c : c <= x + n ? x : c - n;
                std::memcpy(&o[(size_t(y) * nw + c) * 4], at(s, y), 4);
            }
        px.swap(o), w = nw;
    }
    void DelCols(int x, int n) {
        const int nw = w - n;
        std::vector<uint8_t> o(size_t(nw) * kGH * 4, 0);
        for (int y = 0; y < kGH; ++y)
            for (int c = 0; c < nw; ++c)
                std::memcpy(&o[(size_t(y) * nw + c) * 4], at(c < x ? c : c + n, y), 4);
        px.swap(o), w = nw;
    }
};

// The letters of a word texture: 4-connected white fills (fills overlapping in x make one letter,
// e.g. i and its dot), each dark pixel given to the letter whose fill is next to it (the shadow
// falls right / down, so left / up first).
std::vector<Glyph> Segment(const Tex& t) {
    std::vector<Glyph> out;
    if (t.w != uint32_t(kW) || t.h != uint32_t(kH))
        return out;
    const uint8_t* px = t.rgba.data();
    auto P = [&](int i) { return px + size_t(i) * 4; };
    std::vector<int> comp(kW * kH, -1);
    int n = 0;
    for (int i = 0; i < kW * kH; ++i) {
        if (comp[i] >= 0 || !IsFill(P(i)))
            continue;
        std::vector<int> st{i};
        comp[i] = n;
        while (!st.empty()) {
            const int j = st.back();
            st.pop_back();
            const int x = j % kW, y = j / kW;
            const int d[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (auto& v : d) {
                const int X = x + v[0], Y = y + v[1];
                if (X < 0 || X >= kW || Y < 0 || Y >= kH)
                    continue;
                const int k = Y * kW + X;
                if (comp[k] < 0 && IsFill(P(k)))
                    comp[k] = n, st.push_back(k);
            }
        }
        ++n;
    }
    std::vector<int> lo(n, 1 << 20), hi(n, -1);
    for (int i = 0; i < kW * kH; ++i)
        if (comp[i] >= 0)
            lo[comp[i]] = std::min(lo[comp[i]], i % kW), hi[comp[i]] = std::max(hi[comp[i]], i % kW);
    std::vector<int> order(n), letter(n, 0);
    for (int i = 0; i < n; ++i)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return lo[a] < lo[b]; });
    int L = -1, right = -1;
    for (int c : order) {
        if (L < 0 || lo[c] > right)
            ++L, right = hi[c];
        else
            right = std::max(right, hi[c]);
        letter[c] = L;
    }
    std::vector<int> own(kW * kH, -1);
    for (int i = 0; i < kW * kH; ++i)
        if (comp[i] >= 0)
            own[i] = letter[comp[i]];
    for (int i = 0; i < kW * kH; ++i) {
        if (P(i)[3] == 0 || own[i] >= 0)
            continue;
        const int x = i % kW, y = i / kW;
        const int d[8][2] = {{-1, 0}, {0, -1}, {-1, -1}, {1, 0}, {0, 1}, {1, 1}, {-1, 1}, {1, -1}};
        int best = -1;
        for (int r = 1; r < 4 && best < 0; ++r)
            for (auto& v : d) {
                const int X = x + v[0] * r, Y = y + v[1] * r;
                if (X >= 0 && X < kW && Y >= 0 && Y < kH && comp[Y * kW + X] >= 0) {
                    best = letter[comp[Y * kW + X]];
                    break;
                }
            }
        own[i] = best;
    }
    for (int g = 0; g <= L; ++g) {
        int x0 = 1 << 20, x1 = -1;
        for (int i = 0; i < kW * kH; ++i)
            if (own[i] == g)
                x0 = std::min(x0, i % kW), x1 = std::max(x1, i % kW);
        Glyph gl;
        gl.w = x1 >= x0 ? x1 - x0 + 1 : 0;
        gl.px.assign(size_t(gl.w) * kGH * 4, 0);
        for (int i = 0; i < kW * kH; ++i)
            if (own[i] == g)
                std::memcpy(gl.at(i % kW - x0, i / kW), P(i), 4);
        out.push_back(std::move(gl));
    }
    return out;
}

// Source words: [file language E F G I S][Continue, Restart, Quit].
struct Word {
    std::vector<Glyph> g;
    int base = 0;  // baseline: the most common fill bottom row of its letters
};
Word g_words[5][3];

enum { kE, kF, kG, kI, kS };
struct Ref {
    int lang, word, idx;
};

bool Letter(const Ref& r, Glyph& out) {
    const Word& w = g_words[r.lang][r.word];
    if (r.idx < 0 || r.idx >= int(w.g.size()) || w.g[r.idx].w == 0)
        return false;
    out = w.g[r.idx];
    out.Shift(24 - w.base);  // every word on one baseline
    return true;
}
int StrokeW(const Glyph& g, int y) {
    int x0, y0, x1, y1;
    g.Fb(x0, y0, x1, y1);
    int n = 0;
    while (x0 + n < g.w && IsFill(g.at(x0 + n, y)))
        ++n;
    return n;
}
// Capital O: the lowercase o made cap height (straight side rows repeated) and as wide as C.
bool MakeO(const Ref& r, int width, Glyph& g) {
    int x0, y0, x1, y1;
    if (!Letter(r, g) || !g.Fb(x0, y0, x1, y1))
        return false;
    const int add = 18 - (y1 - y0 + 1);
    if (add > 0) {
        g.DupRows((y0 + y1) / 2, add);
        g.Shift(-add);
    }
    g.Fb(x0, y0, x1, y1);
    const int d = width - (x1 - x0 + 1);
    if (d > 0)
        g.DupCols((x0 + x1) / 2, d);
    return true;
}
// p: the o with its left stem carried straight down below the baseline, ended like n's stems.
bool MakeP(const Ref& r, int depth, Glyph& g) {
    int x0, y0, x1, y1;
    if (!Letter(r, g) || !g.Fb(x0, y0, x1, y1) || y1 + depth + 1 >= kGH)
        return false;
    const int ym = (y0 + y1) / 2, sw = StrokeW(g, ym) + 1;
    if (x0 + sw + 1 > g.w)
        return false;
    std::vector<uint8_t> pat(size_t(sw) * 4), sh(size_t(sw + 1) * 4);
    for (int i = 0; i < sw; ++i)
        std::memcpy(&pat[size_t(i) * 4], g.at(x0 + i, ym), 4);
    for (int i = 0; i <= sw; ++i)
        std::memcpy(&sh[size_t(i) * 4], g.at(x0 + i, y1 + 1), 4);
    for (int y = ym + 1; y <= y1 + depth; ++y)
        for (int i = 0; i < sw; ++i)
            std::memcpy(g.at(x0 + i, y), &pat[size_t(i) * 4], 4);
    for (int i = 0; i <= sw; ++i)
        std::memcpy(g.at(x0 + i, y1 + depth + 1), &sh[size_t(i) * 4], 4);
    return true;
}
// c: the capital C brought down to the o's height and width (straight rows / columns removed).
bool MakeC(const Ref& rc, const Ref& ro, Glyph& g) {
    Glyph o;
    int x0, y0, x1, y1, ox0, oy0, ox1, oy1;
    if (!Letter(rc, g) || !Letter(ro, o) || !g.Fb(x0, y0, x1, y1) || !o.Fb(ox0, oy0, ox1, oy1))
        return false;
    const int dr = (y1 - y0) - (oy1 - oy0);
    if (dr > 0) {
        g.DelRows((y0 + y1) / 2 - dr / 2, dr);
        g.Shift(dr);
    }
    g.Fb(x0, y0, x1, y1);
    const int dc = (x1 - x0) - (ox1 - ox0);
    if (dc > 0)
        g.DelCols((x0 + x1) / 2, dc);
    return true;
}

// Letters side by side (one column between fills), centred in a word texture; shading first, so
// a letter's shadow never covers its neighbour's fill.
void Compose(const std::vector<Glyph>& gl, int gap, std::vector<uint8_t>& out) {
    out.assign(size_t(kW) * kH * 4, 0);
    std::vector<int> bx;
    int x = 0;
    for (const Glyph& g : gl) {
        int x0, y0, x1, y1;
        g.Fb(x0, y0, x1, y1);
        bx.push_back(x - x0);
        x += (x1 - x0 + 1) + gap;
    }
    const int off = (kW - (x - gap)) / 2;
    for (int pass = 0; pass < 2; ++pass)
        for (size_t k = 0; k < gl.size(); ++k)
            for (int y = 0; y < kH; ++y)
                for (int gx = 0; gx < gl[k].w; ++gx) {
                    const uint8_t* p = gl[k].at(gx, y);
                    const int X = gx + bx[k] + off;
                    if (p[3] == 0 || X < 0 || X >= kW || IsFill(p) != (pass == 1))
                        continue;
                    std::memcpy(&out[(size_t(y) * kW + X) * 4], p, 4);
                }
}

// "Options" in the language (0 en, 1 de, 2 fr, 3 es, 4 it). Each word matches the game's words of
// its language: English in the wide font of Continue / Restart / Quit, the others in the
// condensed one (letters missing in a language come from another language's word of the same
// width; O, p and c are made from o and C as above).
bool BuildWord(int lang, std::vector<uint8_t>& out) {
    std::vector<Glyph> gl;
    bool ok = true;
    auto L = [&](int l, int w, int i) {
        Glyph g;
        ok = ok && Letter({l, w, i}, g);
        gl.push_back(std::move(g));
    };
    auto O = [&](int l, int w, int i, int width) {
        Glyph g;
        ok = ok && MakeO({l, w, i}, width, g);
        gl.push_back(std::move(g));
    };
    auto Pp = [&](int l, int w, int i) {
        Glyph g;
        ok = ok && MakeP({l, w, i}, 3, g);
        gl.push_back(std::move(g));
    };
    switch (lang) {
    default:  // Options: o, t, i, n from Continue, s from Restart
        O(kE, 0, 1, 16), Pp(kE, 0, 1), L(kE, 0, 3), L(kE, 0, 4), L(kE, 0, 1), L(kE, 0, 2), L(kE, 1, 1);
        break;
    case 1:  // Optionen: o, i from Continuer; t from Neustart; e, n from Beenden
        O(kF, 0, 1, 12), Pp(kF, 0, 1), L(kG, 1, 4), L(kF, 0, 4), L(kF, 0, 1), L(kG, 2, 3), L(kG, 2, 1),
            L(kG, 2, 3);
        break;
    case 2:  // Options: Continuer; s from Neustart
        O(kF, 0, 1, 12), Pp(kF, 0, 1), L(kF, 0, 3), L(kF, 0, 4), L(kF, 0, 1), L(kF, 0, 2), L(kG, 1, 3);
        break;
    case 3: {  // Opciones: Continuar (c from its C); e from Continuer, s from Neustart
        O(kS, 0, 1, 11), Pp(kS, 0, 1);
        Glyph c;
        ok = ok && MakeC({kS, 0, 0}, {kS, 0, 1}, c);
        gl.push_back(std::move(c));
        L(kS, 0, 4), L(kS, 0, 1), L(kS, 0, 2), L(kF, 0, 7), L(kG, 1, 3);
        break;
    }
    case 4:  // Opzioni: Ricomincia; z from "Volver a empezar"
        O(kI, 1, 3, 10), Pp(kI, 1, 3), L(kS, 1, 9), L(kI, 1, 1), L(kI, 1, 3), L(kI, 1, 6), L(kI, 1, 1);
        break;
    }
    if (!ok)
        return false;
    Compose(gl, 1, out);
    return true;
}

// The box art with the box one line taller: the rows across the box's straight part are stretched
// (linear, premultiplied) by kExtraRows; everything below moves down.
bool BuildHead(const Tex& t, std::vector<uint8_t>& out, uint32_t& h) {
    if (t.w != 256u || t.h != 256u)
        return false;
    constexpr int b0 = 88, b1 = 157;  // box rows 77..166, rounded corners left alone
    const int src_n = b1 - b0, dst_n = src_n + kExtraRows;
    h = 256u + kExtraRows;
    out.assign(size_t(t.w) * h * 4, 0);
    auto row = [&](int y) { return &t.rgba[size_t(y) * t.w * 4]; };
    for (int y = 0; y < b0; ++y)
        std::memcpy(&out[size_t(y) * t.w * 4], row(y), size_t(t.w) * 4);
    for (int j = 0; j < dst_n; ++j) {
        const float s = std::clamp(b0 + (j + 0.5f) * float(src_n) / float(dst_n) - 0.5f, float(b0), float(b1 - 1));
        const int s0 = int(s), s1 = std::min(s0 + 1, b1 - 1);
        const float f = s - float(s0);
        const uint8_t *p = row(s0), *q = row(s1);
        uint8_t* d = &out[size_t(b0 + j) * t.w * 4];
        for (uint32_t x = 0; x < t.w; ++x, p += 4, q += 4, d += 4) {
            const float ap = p[3] / 255.f, aq = q[3] / 255.f, a = ap + (aq - ap) * f;
            for (int c = 0; c < 3; ++c) {
                const float v = a > 0.f ? (p[c] * ap + (q[c] * aq - p[c] * ap) * f) / a : 0.f;
                d[c] = uint8_t(std::clamp(v + 0.5f, 0.f, 255.f));
            }
            d[3] = uint8_t(std::clamp(a * 255.f + 0.5f, 0.f, 255.f));
        }
    }
    for (int y = b1; y < 256; ++y)
        std::memcpy(&out[size_t(y + kExtraRows) * t.w * 4], row(y), size_t(t.w) * 4);
    return true;
}

bool g_have_words = false;
std::vector<uint8_t> g_word[5];
bool g_word_ok[5] = {};
int g_word_slot_lang = -1;  // language of the word in gxcore slot 2
bool g_have_head = false;

void Dump(const char* name, const std::vector<uint8_t>& rgba) {
    if (FILE* f = std::fopen(name, "wb")) {
        std::fwrite(rgba.data(), 1, rgba.size(), f);
        std::fclose(f);
    }
}

// ---- The cursor ----

struct Frame {  // guest call with the caller's LR slot left alone (our own small frame)
    PPCContext& ctx;
    uint32_t sp;
    explicit Frame(PPCContext& c) : ctx(c), sp(c.r[1]) {
        ctx.r[1] = sp - 0x20u;
        sh::Write32(ctx.r[1], sp);
    }
    ~Frame() { ctx.r[1] = sp; }
};
void Sound(PPCContext& ctx, uint8_t* base, uint32_t se) {
    const uint32_t s = sh::Read32(kSoundMan);
    if (s == 0)
        return;
    Frame f(ctx);
    ctx.r[3] = s, ctx.r[4] = se, ctx.r[5] = 0, ctx.r[6] = 0;
    sub_800B52E8(ctx, base);
}
// The game's test for a direction: auto-repeat (12 frames, then every frame) or a stick flick.
bool Dir(PPCContext& ctx, uint8_t* base, uint32_t rec, uint32_t mask) {
    Frame f(ctx);
    ctx.r[3] = rec, ctx.r[4] = mask, ctx.r[5] = 12, ctx.r[6] = 1;
    sub_80015910(ctx, base);
    if (ctx.r[3] != 0)
        return true;
    ctx.r[3] = rec, ctx.r[4] = mask;
    sub_800158A0(ctx, base);
    return ctx.r[3] != 0;
}
uint8_t Read8(uint32_t ea) { return sh::g_base[ea]; }
bool IsRam(uint32_t ea) { return ea >= 0x80000000u && ea < 0x81800000u - 0x40u; }

// Texel addresses of the box art and of the Quit word in the loaded HUD dictionary (1-player
// game_disp or 2-player game_disp2: same pause textures); false when they are not there.
bool FindTextures(uint32_t& head, uint32_t& quit) {
    head = quit = 0;
    const uint32_t dict = sh::Read32(kTxdDict);
    if (!IsRam(dict))
        return false;
    const uint32_t list = dict + 8u;
    uint32_t node = sh::Read32(list);
    for (int n = 0; node != list && IsRam(node) && n < 1024; ++n, node = sh::Read32(node)) {
        const uint32_t tex = node - 8u;
        char name[33];
        for (int i = 0; i < 32; ++i)
            name[i] = char(Read8(tex + 0x10u + i));
        name[32] = 0;
        const uint32_t raster = sh::Read32(tex);
        if (!IsRam(raster))
            continue;
        if (std::strcmp(name, "pause_001") == 0)
            head = sh::Read32(raster + 0x4Cu);
        else if (std::strcmp(name, "pause_007") == 0)
            quit = sh::Read32(raster + 0x4Cu);
    }
    return head != 0 && quit != 0;
}

// Restart is skipped (as the game does) outside the modes that always allow it when no life is
// left or in a special / bonus stage.
bool SkipRestart(PPCContext& ctx, uint32_t self) {
    const uint32_t ms = sh::Read32(ctx.r[13] - 0x6BE0u);
    if (int8_t(Read8(ms + 0x1Eu)) != 0)
        return false;
    if (int32_t(sh::Read32(0x80303D44u)) <= 0)
        return true;
    if (sh::Read32(self + 0x34u) == 0)
        return false;
    const int32_t stage = int32_t(sh::Read32(sh::Read32(0x8029C344u) + 4u));
    return (stage >= 0x28 && stage <= 0x31) || (stage >= 0x50 && stage <= 0x59);
}

struct Cursor {
    uint32_t self = 0;
    int sel = 0;              // 0 Continue, 1 Restart, 2 Options, 3 Quit
    uint32_t written = ~0u;   // game cursor we left
    uint32_t last_frame = 0;  // g_hud_frame of the last call
    int wait_open = 0;        // frames left for the PC menu to open after our request
    bool menu_was_open = false;
    int swallow = 0;          // frames START is ignored after the PC menu closed
} g_cur;
}  // namespace

namespace sh {
void PauseOptionsInit() {
    using namespace sh::disc;
    static const char kFile[5] = {'E', 'F', 'G', 'I', 'S'};
    static const char* const kTex[3] = {"pause_003", "pause_005", "pause_007"};
    Tex head;
    bool all = true;
    for (int l = 0; l < 5; ++l) {
        char fname[32];
        std::snprintf(fname, sizeof fname, "game_disp%c.one", kFile[l]);
        std::vector<uint8_t> txd;
        if (!OneFile(ReadAll(g_game_dir / "files" / fname), "GAME_DISP.TXD", txd)) {
            all = false;
            continue;
        }
        for (int w = 0; w < 3; ++w) {
            Tex t;
            if (!TxdTexture(txd, kTex[w], t)) {
                all = false;
                continue;
            }
            Word& wd = g_words[l][w];
            wd.g = Segment(t);
            int best = 0, cnt = 0;
            for (const Glyph& a : wd.g) {
                int x0, y0, x1, y1, c = 0;
                if (!a.Fb(x0, y0, x1, y1))
                    continue;
                for (const Glyph& b : wd.g) {
                    int bx0, by0, bx1, by1;
                    c += b.Fb(bx0, by0, bx1, by1) && by1 == y1;
                }
                if (c > cnt)
                    cnt = c, best = y1;
            }
            wd.base = best;
        }
        if (l == kE)
            TxdTexture(txd, "pause_001", head);
    }
    const bool dump = std::getenv("SH_PAUSE_DUMP") != nullptr;
    for (int l = 0; l < 5; ++l) {
        g_word_ok[l] = all && BuildWord(l, g_word[l]);
        if (dump && g_word_ok[l]) {
            char n[40];
            std::snprintf(n, sizeof n, "pause_word_%d.rgba", l);
            Dump(n, g_word[l]);
        }
    }
    std::vector<uint8_t> tall;
    uint32_t th = 0;
    g_have_head = BuildHead(head, tall, th);
    if (g_have_head) {
        gxc::set_opt_texture(3, head.w, th, tall.data());
        if (dump)
            Dump("pause_head.rgba", tall);
    }
    Log("pause: Options line art %s (words %d%d%d%d%d)", g_have_head ? "ok" : "no disponible", g_word_ok[0],
        g_word_ok[1], g_word_ok[2], g_word_ok[3], g_word_ok[4]);
}
}  // namespace sh

// fn_80019BFC: pause menu cursor, four lines (Continue / Restart / Options / Quit).
PPC_EXTERN_FUNC(sub_80019BFC_orig);
void wrap_fn_80019BFC(PPCContext& ctx, uint8_t* base) {
    const uint32_t self = ctx.r[3];
    // Sounds of the PC options menu open over this screen, played by the game (cursor, decide, back).
    if (const uint32_t snd = aurora_pcmenu_take_sounds()) {
        if (snd & 1u)
            Sound(ctx, base, kSeCursor);
        if (snd & 2u)
            Sound(ctx, base, kSeDecide);
        if (snd & 4u)
            Sound(ctx, base, 0xE009u);  // the game's back / cancel sound
        ctx.r[3] = self;  // Sound() passes its arguments in r3..r6
    }
    const uint32_t player = sh::Read32(self + 0x24u);
    const int lang = std::clamp(sh::g_settings.language, 0, 4);
    uint32_t head = 0, quit = 0;
    const bool fresh = g_cur.last_frame == 0 || gxc::g_hud_frame - g_cur.last_frame > 5u || g_cur.self != self;
    if ((player != 1u && player != 2u) || !g_have_head || !g_word_ok[lang] || !FindTextures(head, quit)) {
        static int s_logged = 0;
        if (g_cur.last_frame != 0 || s_logged == 0) {
            if (s_logged++ < 4)
                sh::Log("pause: menu de pausa sin linea Opciones (jugador %u, textura caja %08X, Quit %08X)", player,
                        head, quit);
        }
        g_cur.last_frame = 0;
        sub_80019BFC_orig(ctx, base);
        return;
    }
    if (fresh) {
        // New pause: the word for the current language (gxcore does not draw slot 2 now, the
        // previous pause ended frames ago), the cursor taken from the game's.
        if (g_word_slot_lang != lang) {
            gxc::set_opt_texture(2, kW, kH, g_word[lang].data());
            g_word_slot_lang = lang;
        }
        g_cur = Cursor{};
        g_cur.self = self;
    }
    const uint32_t game = sh::Read32(self + 0x24Cu);
    if (game != g_cur.written)
        g_cur.sel = game >= 2u ? 3 : int(game);
    g_cur.last_frame = gxc::g_hud_frame;

    const uint32_t port = sh::Read32(kPadPorts + 4u * (player - 1u));
    const uint32_t pad = kPadState + port * 0x4Cu;
    const bool menu = aurora_pcmenu_is_open();
    if (menu) {
        g_cur.menu_was_open = true;
        g_cur.wait_open = 0;
    } else if (g_cur.menu_was_open) {
        // Closed: START still held (or a key mapped to it) must not confirm Options again.
        g_cur.menu_was_open = false;
        g_cur.swallow = 20;
    }
    const bool busy = menu || g_cur.wait_open > 0;
    if (g_cur.wait_open > 0)
        --g_cur.wait_open;
    if (busy || g_cur.swallow > 0) {
        if (g_cur.swallow > 0)
            --g_cur.swallow;
        sh::Write32(pad + 0x50u, sh::Read32(pad + 0x50u) & ~(kStart | kA | kB | kX));
    } else {
        const int before = g_cur.sel;
        if (Dir(ctx, base, pad + 0x48u, kDown)) {
            if (g_cur.sel < 3) {
                ++g_cur.sel;
                if (g_cur.sel == 1 && SkipRestart(ctx, self))
                    g_cur.sel = 2;
            }
        } else if (Dir(ctx, base, pad + 0x48u, kUp)) {
            if (g_cur.sel > 0) {
                --g_cur.sel;
                if (g_cur.sel == 1 && SkipRestart(ctx, self))
                    g_cur.sel = 0;
            }
        }
        if (g_cur.sel != before)
            Sound(ctx, base, kSeCursor);
        const uint32_t pressed = sh::Read32(pad + 0x50u);
        const uint32_t kBack = sh::MenuEastIsBackForPort(port) ? kX : kB;
        if ((pressed & kStart) != 0u) {
            if (fresh) {
                sh::Write32(pad + 0x50u, pressed & ~kStart);
            } else {
                g_cur.sel = 0;
                sh::Write32(pad + 0x50u, (pressed & ~(kA | kBack)) | kStart);
            }
        } else if ((pressed & kBack) != 0u) {
            g_cur.sel = 0;
            sh::Write32(pad + 0x50u, (pressed & ~(kA | kBack)) | kStart);
        } else if ((pressed & kA) != 0u) {
            if (g_cur.sel == 2) {
                // Options: the game must not see this confirm (its cursor is on Quit).
                sh::Write32(pad + 0x50u, pressed & ~(kA | kStart));
                Sound(ctx, base, kSeDecide);
                aurora_pcmenu_request_open();
                g_cur.wait_open = 30;
            } else {
                sh::Write32(pad + 0x50u, (pressed & ~kA) | kStart);
            }
        }
    }
    g_cur.written = g_cur.sel == 3 ? 2u : uint32_t(g_cur.sel);
    sh::Write32(self + 0x24Cu, g_cur.written);
    gxc::g_pause_opt.head = head;
    gxc::g_pause_opt.quit = quit;
    gxc::g_pause_opt.extra_rows = kExtraRows;
    gxc::g_pause_opt.sel = g_cur.sel;
    gxc::g_pause_opt.frame = gxc::g_hud_frame != 0u ? gxc::g_hud_frame : 1u;
}
