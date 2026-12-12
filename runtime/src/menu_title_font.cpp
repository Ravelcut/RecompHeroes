// Words in the game's title font (white fill, blue outline) for the PC options menu: its title and
// the section tabs.
//
// The game has no font for these: every title is a pre-rendered word texture in
// advertise/<lang>/adv_*.one of the disc (the Options, 2P, Audio Room, Challenge and main menu
// titles, in E, F, G, I and S). At run time the letters are cut from those words on the player's
// own disc (nothing of the disc is shipped), remapped onto one palette and set side by side with
// the game's spacing. Letters the disc lacks are built from others: y (u with g's descender), '/'
// (a slanted bar with the same outline) and accented letters (a letter plus the mark of another).
//
// Prototype with the same algorithm (pixel for pixel): the A1 phase scripts (tfont.py, tword.py).
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "runtime.h"

// Disc helpers of options_hex.cpp (shared with pause_options.cpp).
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
using sh::disc::Tex;

// Colours packed as 0xRRGGBBAA: numeric order = (r, g, b, a) order.
inline int CR(uint32_t c) { return int(c >> 24); }
inline int CG(uint32_t c) { return int((c >> 16) & 255u); }
inline int CB(uint32_t c) { return int((c >> 8) & 255u); }
inline int CA(uint32_t c) { return int(c & 255u); }
inline uint32_t Pack(int r, int g, int b, int a) {
    return (uint32_t(r) << 24) | (uint32_t(g) << 16) | (uint32_t(b) << 8) | uint32_t(a);
}
// A letter's white fill.
inline bool IsCore(uint32_t c) { return CA(c) > 128 && std::min(CR(c), CG(c)) > 128; }
// Fill plus its anti-aliased rim: drawn over every outline.
inline bool IsFillLayer(uint32_t c) { return CA(c) > 128 && std::min(CR(c), CG(c)) > 64; }
inline int FloorDiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }  // b > 0

constexpr int kR2 = 25;         // outline reach around a letter's fill (squared pixels)
constexpr int kInf = 1 << 30;
constexpr int kXH = 16, kCapH = 22;  // fill rows above the baseline row: x-height, cap height
constexpr int kSpace10 = 114;   // fill-to-fill gap across a space, tenths of a pixel (game: 11-12)

// The game's title words used as letter sources: file, texture (same name in every language) and
// the text in E, F, G, I, S (UTF-8). A word whose letters do not match its text is skipped.
struct Src {
    const char* file;
    const char* tex;
    const char* text[5];
};
const char* const kLangs[5] = {"E", "F", "G", "I", "S"};
const Src kSrc[] = {
    {"adv_option", "option_037",
     {"Audio Setting", "Param\xC3\xA8tres audio", "Audio-Einstellungen", "Impostazioni audio", "Configurar audio"}},
    {"adv_option", "option_040",
     {"Rumble Setting", "Param\xC3\xA8tres vibration", "Rumble-Einstellungen", "Impostazioni Rumble",
      "Configurar vibraci\xC3\xB3n"}},
    {"adv_option", "option_043",
     {"Game Data", "Donn\xC3\xA9" "es du jeu", "Spieldaten", "Dati di gioco", "Datos de juego"}},
    {"adv_option", "option_046",
     {"Language Setting", "Param\xC3\xA8tres langue", "Spracheinstellungen", "Impostazioni lingua", "Configurar idioma"}},
    {"adv_option", "option_004", {"OPTIONS", "OPTIONS", "OPTIONEN", "OPZIONI", "OPCIONES"}},
    {"adv_audio", "audio_y_001", {"Audio Room", "Salle audio", "Audio-Raum", "Stanza Audio", "Sala de audio"}},
    {"adv_mainmenu", "main_075", {"EXTRA", "EXTRA", "EXTRA", "EXTRA", "EXTRA"}},
    {"adv_mainmenu", "main_033", {"1P PLAY", "MODE 1J", "MODUS F\xC3\x9CR 1 SP", "MODALIT\xC3\x80 1G", "MODO 1J"}},
    {"adv_challenge", "title_003", {"CHALLENGE", "D\xC3\x89" "FI", "HERAUSFORDERUNG", "SFIDA", "DESAF\xC3\x8DO"}},
    {"adv_2p", "title_004",
     {"Action Race", "Course d\xE2\x80\x99" "action", "Action-Rennen", "Gara d\xE2\x80\x99" "azione", "Carrera de acci\xC3\xB3n"}},
    {"adv_2p", "title_007", {"Battle", "Bataille", "Kampf", "Battaglia", "Batalla"}},
    {"adv_2p", "title_010",
     {"Special Stage", "\xC3\x89tape sp\xC3\xA9" "ciale", "Spezial-Ebene", "Quadro speciale", "Etapa especial"}},
    {"adv_2p", "title_013", {"Ring Race", "Course Ring", "Ring-Rennen", "Gara Ring", "Carrera Ring"}},
    {"adv_2p", "title_016", {"Bobsled Race", "Course de bobsleigh", "Bob-Rennen", "Gara di bob", "Carrera de bobsleigh"}},
    {"adv_2p", "title_019", {"Quick Race", "Course rapide", "Schnelles Rennen", "Gara veloce", "Carrera r\xC3\xA1pida"}},
    {"adv_2p", "title_022",
     {"Expert Race", "Course d\xE2\x80\x99" "experts", "Profi-Rennen", "Gara per esperti", "Carrera de expertos"}},
};

// Side bearings in tenths of a pixel (left, right), fitted to the fill gaps of every letter pair
// of the game's title words (gap = right of the first + left of the second; the game laid its
// words out with sub-pixel advances, hence the fractions). Others: 1.0 / 1.0.
struct Kern {
    char32_t c;
    int l, r;
};
const Kern kKern[] = {
    {0x2D, 20, 12}, {0x2F, 12, 12}, {0x31, 10, 4},  {0x41, 13, 4},  {0x42, 10, 1},  {0x43, 16, 11}, {0x44, 17, 1},
    {0x45, 13, 14}, {0x46, 12, 14}, {0x47, 13, 2},  {0x48, 9, 7},   {0x49, 22, 12}, {0x4A, 16, 10}, {0x4B, 10, 11},
    {0x4C, 14, 12}, {0x4D, 10, 7},  {0x4E, 13, 13}, {0x4F, 13, 10}, {0x50, 11, 14}, {0x51, 10, 4},  {0x52, 16, 16},
    {0x53, 16, 12}, {0x54, 14, 2},  {0x55, 9, 8},   {0x58, 6, 6},   {0x59, 16, 10}, {0x5A, 16, 8},  {0x61, 9, 16},
    {0x62, 9, 11},  {0x63, 8, 10},  {0x64, 6, 10},  {0x65, 10, 17}, {0x66, 9, 22},  {0x67, 8, 12},  {0x68, 9, 6},
    {0x69, 8, 16},  {0x6A, 10, 12}, {0x6B, 10, 10}, {0x6C, 8, 15},  {0x6D, 7, 18},  {0x6E, 7, 10},  {0x6F, 9, 8},
    {0x70, 10, 10}, {0x72, 8, 16},  {0x73, 7, 17},  {0x74, 10, 13}, {0x75, 6, 20},  {0x76, 10, 11}, {0x78, 7, 10},
    {0x79, 10, 11}, {0x7A, 5, 12},  {0x2019, 10, 20},
};

// Accented letters: base letter + mark (g grave, a acute, c circumflex, d diaeresis, t tilde). The
// order matters: a missing one takes the mark of the first letter here with that mark.
struct Acc {
    char32_t c, base;
    char kind;
};
const Acc kAcc[] = {
    {0xE0, 'a', 'g'}, {0xE1, 'a', 'a'}, {0xE2, 'a', 'c'}, {0xE4, 'a', 'd'}, {0xE3, 'a', 't'}, {0xE8, 'e', 'g'},
    {0xE9, 'e', 'a'}, {0xEA, 'e', 'c'}, {0xEB, 'e', 'd'}, {0xEC, 'i', 'g'}, {0xED, 'i', 'a'}, {0xEE, 'i', 'c'},
    {0xEF, 'i', 'd'}, {0xF2, 'o', 'g'}, {0xF3, 'o', 'a'}, {0xF4, 'o', 'c'}, {0xF6, 'o', 'd'}, {0xF5, 'o', 't'},
    {0xF9, 'u', 'g'}, {0xFA, 'u', 'a'}, {0xFB, 'u', 'c'}, {0xFC, 'u', 'd'}, {0xF1, 'n', 't'}, {0xC0, 'A', 'g'},
    {0xC1, 'A', 'a'}, {0xC2, 'A', 'c'}, {0xC4, 'A', 'd'}, {0xC3, 'A', 't'}, {0xC8, 'E', 'g'}, {0xC9, 'E', 'a'},
    {0xCA, 'E', 'c'}, {0xCB, 'E', 'd'}, {0xCC, 'I', 'g'}, {0xCD, 'I', 'a'}, {0xCE, 'I', 'c'}, {0xCF, 'I', 'd'},
    {0xD2, 'O', 'g'}, {0xD3, 'O', 'a'}, {0xD4, 'O', 'c'}, {0xD6, 'O', 'd'}, {0xD5, 'O', 't'}, {0xD9, 'U', 'g'},
    {0xDA, 'U', 'a'}, {0xDB, 'U', 'c'}, {0xDC, 'U', 'd'}, {0xD1, 'N', 't'},
};
const Acc* FindAcc(char32_t c) {
    for (const Acc& a : kAcc)
        if (a.c == c)
            return &a;
    return nullptr;
}
bool IsLowerBase(char32_t b) { return b >= 'a' && b <= 'z'; }

void KernOf(char32_t c, int& l, int& r) {
    if (const Acc* a = FindAcc(c))
        c = a->base;
    l = r = 10;
    for (const Kern& k : kKern)
        if (k.c == c) {
            l = k.l, r = k.r;
            return;
        }
}

std::vector<char32_t> Utf8(const char* s) {
    std::vector<char32_t> out;
    const auto* p = reinterpret_cast<const unsigned char*>(s);
    while (p != nullptr && *p) {
        char32_t c = *p++;
        int more = 0;
        if (c >= 0xF0)
            c &= 0x07, more = 3;
        else if (c >= 0xE0)
            c &= 0x0F, more = 2;
        else if (c >= 0xC0)
            c &= 0x1F, more = 1;
        for (; more > 0 && (*p & 0xC0) == 0x80; --more)
            c = (c << 6) | (*p++ & 0x3F);
        out.push_back(c);
    }
    return out;
}

// ---- Palette ----

// Outline colour of a title (most common opaque non-fill colour; ties: the higher colour).
int OutlineBlue(const std::vector<uint32_t>& px) {
    std::map<uint32_t, int> cnt;
    for (uint32_t p : px)
        if (CA(p) == 255 && std::min(CR(p), CG(p)) < 128)
            ++cnt[p];
    uint32_t best = 0;
    int bn = -1;
    for (const auto& [c, n] : cnt)
        if (n > bn || (n == bn && c > best))
            best = c, bn = n;
    return bn < 0 ? 255 : CB(best);
}

uint32_t Snap(uint32_t p, const std::vector<uint32_t>& pal) {
    int bd = kInf;
    uint32_t best = p;
    for (uint32_t c : pal) {
        const int dr = CR(p) - CR(c), dg = CG(p) - CG(c), db = CB(p) - CB(c), da = CA(p) - CA(c);
        const int d = dr * dr + dg * dg + db * db + da * da;
        if (d < bd)
            bd = d, best = c;
    }
    return best;
}

// Every colour of a title onto the reference palette. The art is d * lerp(outline, white, m) with
// a blue-only outline (0,0,B): red / green carry the white mix, so only blue - red is rescaled from
// this texture's outline blue to the reference one (255); then the nearest palette colour. (The
// "Datos" word, source of the PC Settings s, has a darker outline, 222, than the other words.)
void Normalize(std::vector<uint32_t>& px, const std::vector<uint32_t>& pal) {
    const int bs = std::max(1, OutlineBlue(px));
    std::unordered_map<uint32_t, uint32_t> memo;
    for (uint32_t& p : px) {
        const auto it = memo.find(p);
        if (it != memo.end()) {
            p = it->second;
            continue;
        }
        uint32_t q = 0;
        if (CA(p) != 0) {
            const int r = CR(p), b = CB(p);
            const int nb = b > r ? r + (b - r) * 255 / bs : b;
            q = Snap(Pack(r, CG(p), std::min(255, nb), CA(p)), pal);
        }
        memo.emplace(p, q);
        p = q;
    }
}

// ---- Letters ----

struct Glyph {
    int w = 0, h = 0;
    std::vector<uint32_t> px;
    int base = 0;           // baseline row
    int fx0 = 0, fx1 = 0;   // fill columns (spacing)
    int ox = 0, oy = 0;     // canvas origin in its source
    int score = 0;          // outline pixels rebuilt from the profile (fewer = cleaner cut)
    Glyph() = default;
    Glyph(int w_, int h_) : w(w_), h(h_), px(size_t(w_) * h_, 0u) {}
};

// Outline colour by squared distance from the fill (index 0..kR2; 0 = transparent).
using Profile = std::vector<uint32_t>;

// Letters of a word: 4-connected fills; fills overlapping in x are one letter (i, accents).
int Segment(int w, int h, const std::vector<uint32_t>& px, std::vector<int>& lab) {
    std::vector<int> comp(size_t(w) * h, -1);
    int n = 0;
    std::vector<int> st;
    for (int i = 0; i < w * h; i++) {
        if (comp[i] >= 0 || !IsCore(px[i]))
            continue;
        st.assign(1, i);
        comp[i] = n;
        while (!st.empty()) {
            const int j = st.back();
            st.pop_back();
            const int x = j % w, y = j / w;
            const int d[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (const auto& v : d) {
                const int X = x + v[0], Y = y + v[1];
                if (X >= 0 && X < w && Y >= 0 && Y < h) {
                    const int k = Y * w + X;
                    if (comp[k] < 0 && IsCore(px[k]))
                        comp[k] = n, st.push_back(k);
                }
            }
        }
        ++n;
    }
    std::vector<int> lo(n, 1 << 20), hi(n, -1);
    for (int i = 0; i < w * h; i++)
        if (comp[i] >= 0)
            lo[comp[i]] = std::min(lo[comp[i]], i % w), hi[comp[i]] = std::max(hi[comp[i]], i % w);
    std::vector<int> order(n), letter(n, 0);
    for (int i = 0; i < n; i++)
        order[i] = i;
    std::sort(order.begin(), order.end(), [&](int a, int b) { return lo[a] != lo[b] ? lo[a] < lo[b] : a < b; });
    int L = -1, right = -1;
    for (int c : order) {
        if (L < 0 || lo[c] > right)
            ++L, right = hi[c];
        else
            right = std::max(right, hi[c]);
        letter[c] = L;
    }
    lab.assign(size_t(w) * h, -1);
    for (int i = 0; i < w * h; i++)
        if (comp[i] >= 0)
            lab[i] = letter[comp[i]];
    return L + 1;
}

// Fill pixels of letter k next to a non-fill pixel (distances only need these).
std::vector<std::pair<int, int>> EdgePixels(int w, int h, const std::vector<int>& lab, int k) {
    std::vector<std::pair<int, int>> out;
    for (int i = 0; i < w * h; i++) {
        if (lab[i] != k)
            continue;
        const int x = i % w, y = i / w;
        const int d[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        for (const auto& v : d) {
            const int X = x + v[0], Y = y + v[1];
            if (X < 0 || X >= w || Y < 0 || Y >= h || lab[Y * w + X] != k) {
                out.emplace_back(x, y);
                break;
            }
        }
    }
    return out;
}

int MinDist(const std::vector<std::pair<int, int>>& e, int x, int y) {
    int m = kInf;
    for (const auto& [ex, ey] : e)
        m = std::min(m, (ex - x) * (ex - x) + (ey - y) * (ey - y));
    return m;
}

// Every letter of a word with its own outline. Outline pixels nearer to this letter's fill than to
// any other (ties shared) are copied; where a neighbour's fill or nearer outline sat (tight pairs),
// the outline is rebuilt from the profile, so a letter keeps its full outline whatever its new
// neighbours are.
bool CutWord(int w, int h, const std::vector<uint32_t>& px, int nl, const std::vector<int>& lab,
             const Profile& prof, std::vector<Glyph>& out) {
    std::vector<std::vector<std::pair<int, int>>> edges(nl);
    struct Box {
        int x0, y0, x1, y1;   // fill
        int rx0, ry0, rw, rh; // distance window
        std::vector<int> d;   // squared distance, -1 beyond reach
    };
    std::vector<Box> bx(nl);
    for (int k = 0; k < nl; k++) {
        edges[k] = EdgePixels(w, h, lab, k);
        if (edges[k].empty())
            return false;
        Box& b = bx[k];
        b.x0 = b.y0 = 1 << 20, b.x1 = b.y1 = -1;
        for (const auto& [x, y] : edges[k])
            b.x0 = std::min(b.x0, x), b.y0 = std::min(b.y0, y), b.x1 = std::max(b.x1, x), b.y1 = std::max(b.y1, y);
        b.rx0 = std::max(0, b.x0 - 5), b.ry0 = std::max(0, b.y0 - 5);
        b.rw = std::min(w, b.x1 + 6) - b.rx0, b.rh = std::min(h, b.y1 + 6) - b.ry0;
        b.d.assign(size_t(b.rw) * b.rh, -1);
        for (int y = b.ry0; y < b.ry0 + b.rh; y++)
            for (int x = b.rx0; x < b.rx0 + b.rw; x++) {
                const int m = lab[y * w + x] == k ? 0 : MinDist(edges[k], x, y);
                if (m <= kR2)
                    b.d[size_t(y - b.ry0) * b.rw + (x - b.rx0)] = m;
            }
    }
    auto dist_at = [&](int j, int x, int y) {
        const Box& b = bx[j];
        if (x < b.rx0 || y < b.ry0 || x >= b.rx0 + b.rw || y >= b.ry0 + b.rh)
            return kInf;
        const int v = b.d[size_t(y - b.ry0) * b.rw + (x - b.rx0)];
        return v < 0 ? kInf : v;
    };
    // Baseline: the most common fill bottom row of the word's letters (ties: the lower one).
    std::map<int, int> cnt;
    for (int k = 0; k < nl; k++)
        ++cnt[bx[k].y1];
    int base = 0, bn = -1;
    for (const auto& [row, n] : cnt)
        if (n > bn || (n == bn && row > base))
            base = row, bn = n;
    out.clear();
    for (int k = 0; k < nl; k++) {
        const Box& b = bx[k];
        Glyph g(b.x1 - b.x0 + 11, b.y1 - b.y0 + 11);
        g.base = base - (b.y0 - 5);
        g.fx0 = 5, g.fx1 = 5 + b.x1 - b.x0;
        g.ox = b.x0 - 5, g.oy = b.y0 - 5;
        for (int y = b.ry0; y < b.ry0 + b.rh; y++)
            for (int x = b.rx0; x < b.rx0 + b.rw; x++) {
                const int dk = b.d[size_t(y - b.ry0) * b.rw + (x - b.rx0)];
                if (dk < 0)
                    continue;
                const size_t gi = size_t(y - g.oy) * g.w + (x - g.ox);
                if (dk == 0) {
                    g.px[gi] = px[size_t(y) * w + x];
                    continue;
                }
                bool own = lab[size_t(y) * w + x] < 0;  // else another letter's fill
                for (int j = 0; own && j < nl; j++)
                    if (j != k && dist_at(j, x, y) < dk)
                        own = false;
                if (own) {
                    g.px[gi] = px[size_t(y) * w + x];
                } else {
                    g.px[gi] = prof[size_t(dk)];
                    ++g.score;
                }
            }
        out.push_back(std::move(g));
    }
    return true;
}

// The most common colour at each distance among the reference word's outline pixels that belong to
// one letter only (ties: higher alpha, then blue, then colour). The outline ends at the first
// distance that is mostly empty.
Profile BuildProfile(int w, int h, const std::vector<uint32_t>& px, int nl, const std::vector<int>& lab) {
    std::vector<std::vector<std::pair<int, int>>> edges(nl);
    for (int k = 0; k < nl; k++)
        edges[k] = EdgePixels(w, h, lab, k);
    std::vector<std::map<uint32_t, int>> votes(kR2 + 1);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            if (lab[size_t(y) * w + x] >= 0)
                continue;
            int d0 = kInf, d1 = kInf;
            for (int k = 0; k < nl; k++) {
                const int m = MinDist(edges[k], x, y);
                if (m < d0)
                    d1 = d0, d0 = m;
                else if (m < d1)
                    d1 = m;
            }
            if (d0 > kR2 || d1 <= kR2)
                continue;
            ++votes[size_t(d0)][px[size_t(y) * w + x]];
        }
    Profile prof(kR2 + 1, 0u);
    bool end = false;
    for (int d = 0; d <= kR2; d++) {
        if (votes[d].empty())
            continue;
        uint32_t best = 0;
        int bn = -1;
        for (const auto& [c, n] : votes[d]) {
            const bool better = n != bn ? n > bn : CA(c) != CA(best) ? CA(c) > CA(best) : CB(c) != CB(best) ? CB(c) > CB(best) : c > best;
            if (better)
                best = c, bn = n;
        }
        end = end || CA(best) == 0;
        prof[d] = end ? 0u : best;
    }
    return prof;
}

// ---- Composition ----

struct Part {
    const Glyph* g;
    int x, y;  // canvas top-left
};

// Outlines merge by coverage (higher alpha, then brighter blue: the union of the strokes, never a
// darker double edge); fills and their rims go over every outline (brighter wins), as in the
// game's own words.
std::vector<uint32_t> Compose(const std::vector<Part>& parts, int W, int H) {
    std::vector<uint32_t> out(size_t(W) * H, 0u);
    for (int fill_pass = 0; fill_pass < 2; fill_pass++)
        for (const Part& p : parts)
            for (int gy = 0; gy < p.g->h; gy++) {
                const int y = p.y + gy;
                if (y < 0 || y >= H)
                    continue;
                for (int gx = 0; gx < p.g->w; gx++) {
                    const int x = p.x + gx;
                    const uint32_t s = p.g->px[size_t(gy) * p.g->w + gx];
                    if (CA(s) == 0 || x < 0 || x >= W || IsFillLayer(s) != (fill_pass == 1))
                        continue;
                    uint32_t& d = out[size_t(y) * W + x];
                    if (fill_pass == 1) {
                        if (!IsFillLayer(d) || CR(s) > CR(d))
                            d = s;
                    } else if (CA(s) > CA(d) || (CA(s) == CA(d) && CB(s) > CB(d))) {
                        d = s;
                    }
                }
            }
    return out;
}

bool FillBox(const Glyph& g, int& x0, int& y0, int& x1, int& y1) {
    x0 = y0 = 1 << 20, x1 = y1 = -1;
    for (int i = 0; i < g.w * g.h; i++)
        if (IsCore(g.px[i]))
            x0 = std::min(x0, i % g.w), x1 = std::max(x1, i % g.w), y0 = std::min(y0, i / g.w),
            y1 = std::max(y1, i / g.w);
    return x1 >= 0;
}

// One glyph from parts placed anywhere (negative offsets allowed).
Glyph Merged(const std::vector<Part>& parts, int base_row) {
    int mx = kInf, my = kInf, Mx = -kInf, My = -kInf;
    for (const Part& p : parts) {
        mx = std::min({mx, p.x, p.x + p.g->w}), Mx = std::max({Mx, p.x, p.x + p.g->w});
        my = std::min({my, p.y, p.y + p.g->h}), My = std::max({My, p.y, p.y + p.g->h});
    }
    Glyph g(Mx - mx, My - my);
    std::vector<Part> moved;
    for (const Part& p : parts)
        moved.push_back({p.g, p.x - mx, p.y - my});
    g.px = Compose(moved, g.w, g.h);
    g.base = base_row - my;
    int x0, y0, x1, y1;
    FillBox(g, x0, y0, x1, y1);
    g.fx0 = x0, g.fx1 = x1;
    return g;
}

// ---- The alphabet ----

struct Alphabet {
    std::map<char32_t, Glyph> g;
    std::vector<uint32_t> pal;
    Profile prof;
    int asc = 0, desc = 0;  // rows above / below the baseline row of every word
    std::string made;       // synthesized letters (log)
};

bool LoadTex(int lang, const char* file, const char* tex, std::vector<uint32_t>& px, int& w, int& h) {
    const auto one = sh::disc::ReadAll(sh::g_game_dir / "files" / "advertise" / kLangs[lang] / (std::string(file) + ".one"));
    std::vector<uint8_t> txd;
    Tex t;
    if (one.empty() || !sh::disc::OneFile(one, (std::string(file) + ".TXD").c_str(), txd) ||
        !sh::disc::TxdTexture(txd, tex, t))
        return false;
    w = int(t.w), h = int(t.h);
    px.resize(size_t(w) * h);
    for (size_t i = 0; i < px.size(); i++)
        px[i] = Pack(t.rgba[i * 4], t.rgba[i * 4 + 1], t.rgba[i * 4 + 2], t.rgba[i * 4 + 3]);
    return true;
}

bool RefPalette(std::vector<uint32_t>& pal, std::vector<uint32_t>* ref_px, int* rw, int* rh) {
    std::vector<uint32_t> px;
    int w = 0, h = 0;
    if (!LoadTex(0, "adv_option", "option_037", px, w, h))  // "Audio Setting"
        return false;
    pal = px;
    std::sort(pal.begin(), pal.end());
    pal.erase(std::unique(pal.begin(), pal.end()), pal.end());
    if (ref_px)
        *ref_px = std::move(px), *rw = w, *rh = h;
    return true;
}

// The marks of a letter (fill parts entirely above top_row), each cut with its own outline.
bool SplitMarks(const Glyph& g, int top_row, const Profile& prof, std::vector<Glyph>& marks) {
    const int w = g.w, h = g.h;
    std::vector<int> comp(size_t(w) * h, -1), bottoms;
    int n = 0;
    std::vector<int> st;
    for (int i = 0; i < w * h; i++) {
        if (comp[i] >= 0 || !IsCore(g.px[i]))
            continue;
        st.assign(1, i);
        comp[i] = n;
        int bot = i / w;
        while (!st.empty()) {
            const int j = st.back();
            st.pop_back();
            const int x = j % w, y = j / w;
            bot = std::max(bot, y);
            const int d[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
            for (const auto& v : d) {
                const int X = x + v[0], Y = y + v[1];
                if (X >= 0 && X < w && Y >= 0 && Y < h) {
                    const int k = Y * w + X;
                    if (comp[k] < 0 && IsCore(g.px[k]))
                        comp[k] = n, st.push_back(k);
                }
            }
        }
        bottoms.push_back(bot);
        ++n;
    }
    std::vector<int> idx(n, -1);
    int nm = 0;
    for (int c = 0; c < n; c++)
        if (bottoms[c] < top_row)
            idx[c] = nm++;
    if (nm == 0)
        return false;
    std::vector<int> lab(size_t(w) * h, -1);
    for (int i = 0; i < w * h; i++)
        if (comp[i] >= 0)
            lab[i] = idx[comp[i]] >= 0 ? idx[comp[i]] : nm;
    std::vector<Glyph> gl;
    if (!CutWord(w, h, g.px, nm + 1, lab, prof, gl))
        return false;
    gl.resize(size_t(nm));
    marks = std::move(gl);
    return true;
}

// base with the marks of src (above row top of src) moved down by shift rows; each mark keeps its
// offset from the body's fill centre, scaled to the new body's width.
bool AddMarks(const Glyph& base, const Glyph& src, int top, int shift, const Profile& prof, Glyph& out) {
    std::vector<Glyph> marks;
    if (!SplitMarks(src, top, prof, marks))
        return false;
    int bx0 = -1, bx1 = -1;
    for (int i = 0; i < src.w * src.h; i++)
        if (IsCore(src.px[i]) && i / src.w >= top) {
            const int x = i % src.w;
            bx0 = bx0 < 0 ? x : std::min(bx0, x), bx1 = bx1 < 0 ? x : std::max(bx1, x);
        }
    int tx0, ty0, tx1, ty1;
    if (bx0 < 0 || !FillBox(base, tx0, ty0, tx1, ty1))
        return false;
    std::vector<Part> parts{{&base, 0, 0}};
    for (const Glyph& m : marks) {
        int mx0, my0, mx1, my1;
        FillBox(m, mx0, my0, mx1, my1);
        // centres doubled to stay in integers
        const int sc2 = bx0 + bx1, mc2 = (m.ox + mx0) + (m.ox + mx1), tc2 = tx0 + tx1;
        const int off2 = FloorDiv((mc2 - sc2) * (tx1 - tx0), std::max(1, bx1 - bx0));
        parts.push_back({&m, FloorDiv(tc2 + off2 - (mx0 + mx1), 2), m.oy - src.base + base.base + shift});
    }
    out = Merged(parts, base.base);
    return true;
}

// Lowest row of a letter's counters (non-fill pixels not reachable from the canvas border); -1: none.
int HoleBottom(const Glyph& g) {
    const int w = g.w, h = g.h;
    std::vector<char> seen(size_t(w) * h, 0);
    std::vector<int> st;
    for (int i = 0; i < w * h; i++)
        if ((i % w == 0 || i % w == w - 1 || i / w == 0 || i / w == h - 1) && !IsCore(g.px[i]))
            seen[i] = 1, st.push_back(i);
    while (!st.empty()) {
        const int j = st.back();
        st.pop_back();
        const int x = j % w, y = j / w;
        const int d[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
        for (const auto& v : d) {
            const int X = x + v[0], Y = y + v[1];
            if (X >= 0 && X < w && Y >= 0 && Y < h) {
                const int k = Y * w + X;
                if (!seen[k] && !IsCore(g.px[k]))
                    seen[k] = 1, st.push_back(k);
            }
        }
    }
    int bot = -1;
    for (int i = 0; i < w * h; i++)
        if (!seen[i] && !IsCore(g.px[i]))
            bot = std::max(bot, i / w);
    return bot;
}

// y: the g with its bowl opened at the top. In this font the g is a closed bowl on a short hooked
// tail; the u's two stems down to the bottom of g's counter, then g's bowl bottom, right stem and
// hook below it, read as a y (a plain u + g's tail looked like a u). Right stems aligned.
bool MakeY(const Alphabet& A, Glyph& y) {
    const auto u = A.g.find('u'), g = A.g.find('g');
    if (u == A.g.end() || g == A.g.end())
        return false;
    const Glyph &U = u->second, &G = g->second;
    const int r = HoleBottom(G) + 1;  // first g row under its counter
    if (r <= 0)
        return false;
    const int X = U.fx1 - G.fx1, Y = U.base - G.base;
    const int ru = r + Y;  // the same row in u's canvas
    Glyph ut(U.w, U.h), gb(G.w, G.h);
    ut.base = U.base, gb.base = G.base;
    for (int i = 0; i < ut.w * ut.h; i++)
        if (i / ut.w < ru)
            ut.px[i] = U.px[i];  // u's stems
    for (int i = 0; i < gb.w * gb.h; i++)
        if (i / gb.w >= r)
            gb.px[i] = G.px[i];  // g's bowl bottom, stem and hook
    y = Merged({{&ut, 0, 0}, {&gb, X, Y}}, U.base);
    y.fx0 = U.fx0 - std::min(0, X), y.fx1 = U.fx1 - std::min(0, X);
    return true;
}

// '/': a slanted bar as thick as the l's stem, cap height, its outline from the profile.
Glyph MakeSlash(const Alphabet& A) {
    int sw = 5;
    const auto l = A.g.find('l');
    int x0, y0, x1, y1;
    if (l != A.g.end() && FillBox(l->second, x0, y0, x1, y1))
        sw = x1 - x0 + 1;
    const int hgt = kCapH + 1, slant = 9, M = 5;
    const int w = sw + slant + 2 * M + 1, h = hgt + 2 * M;
    Glyph g(w, h);
    g.base = M + hgt - 1;
    // 4x4 supersampling of the parallelogram (left edge x = M + slant * (M + hgt - y) / hgt), in
    // exact integers: sample (x + (2sx+1)/8, y + (2sy+1)/8), everything times 8 * hgt.
    std::vector<int> cov(size_t(w) * h, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int c = 0;
            for (int sy = 0; sy < 4; sy++) {
                const int fy8 = 8 * y + 2 * sy + 1;
                if (fy8 < 8 * M || fy8 > 8 * (M + hgt))
                    continue;
                const int lx = 8 * M * hgt + slant * (8 * (M + hgt) - fy8);
                for (int sx = 0; sx < 4; sx++) {
                    const int fx = (8 * x + 2 * sx + 1) * hgt;
                    if (lx <= fx && fx < lx + 8 * sw * hgt)
                        ++c;
                }
            }
            cov[size_t(y) * w + x] = c;
        }
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const int c = cov[size_t(y) * w + x];
            if (c > 0) {
                const int k = c * 255 / 16;
                g.px[size_t(y) * w + x] = Snap(Pack(k, k, 255, 255), A.pal);
                continue;
            }
            int m = kInf;
            for (int yy = std::max(0, y - 5); yy < std::min(h, y + 6); yy++)
                for (int xx = std::max(0, x - 5); xx < std::min(w, x + 6); xx++)
                    if (cov[size_t(yy) * w + xx] >= 8)
                        m = std::min(m, (xx - x) * (xx - x) + (yy - y) * (yy - y));
            if (m <= kR2)
                g.px[size_t(y) * w + x] = A.prof[size_t(m)];
        }
    FillBox(g, x0, y0, x1, y1);
    g.fx0 = x0, g.fx1 = x1;
    return g;
}

// '?' (and '¿', the same turned round, down to the descender as in Spanish): a hook as thick as the
// l's stem over a short stem and a round dot, cap height, filled and outlined as '/' is.
Glyph MakeQuestion(const Alphabet& A, bool inverted) {
    int sw = 5;
    const auto l = A.g.find('l');
    int x0, y0, x1, y1;
    if (l != A.g.end() && FillBox(l->second, x0, y0, x1, y1))
        sw = x1 - x0 + 1;
    const int hgt = kCapH + 1, M = 5;
    const int fw = std::max(sw * 2 + 4, (hgt * 3 + 2) / 5);  // fill width
    const int w = fw + 2 * M + 1, h = hgt + 2 * M;
    const float hs = sw * 0.5f, r = (fw - sw) * 0.5f;
    const float cx = M + fw * 0.5f, cy = M + hs + r;
    std::vector<std::pair<float, float>> line;  // the stroke's centre line
    for (int i = 0; i <= 28; ++i) {
        const float t = 3.35f - float(i) * (3.35f + 0.95f) / 28.f;  // from left of centre, over the top, to lower right
        line.push_back({cx + r * std::cos(t), cy - r * std::sin(t)});
    }
    const float dot_r = sw * 0.62f, dot_y = M + hgt - dot_r;
    line.push_back({cx, cy + r + hs * 0.6f});
    line.push_back({cx, dot_y - dot_r - sw * 0.9f});
    auto inside = [&](float x, float y) {
        if ((x - cx) * (x - cx) + (y - dot_y) * (y - dot_y) <= dot_r * dot_r)
            return true;
        for (size_t i = 1; i < line.size(); ++i) {
            const float ax = line[i - 1].first, ay = line[i - 1].second, bx = line[i].first, by = line[i].second;
            const float dx = bx - ax, dy = by - ay, len2 = dx * dx + dy * dy;
            const float t = len2 > 0.f ? std::clamp(((x - ax) * dx + (y - ay) * dy) / len2, 0.f, 1.f) : 0.f;
            const float ex = ax + dx * t - x, ey = ay + dy * t - y;
            if (ex * ex + ey * ey <= hs * hs)
                return true;
        }
        return false;
    };
    std::vector<int> cov(size_t(w) * h, 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int c = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sx = 0; sx < 4; sx++)
                    c += inside(x + (2 * sx + 1) / 8.f, y + (2 * sy + 1) / 8.f) ? 1 : 0;
            cov[inverted ? size_t(h - 1 - y) * w + (w - 1 - x) : size_t(y) * w + x] = c;
        }
    Glyph g(w, h);
    // '¿' hangs from the x-height: its turned dot on top, its hook below the baseline.
    g.base = M + hgt - 1 - (inverted ? hgt - 1 - kXH : 0);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            const int c = cov[size_t(y) * w + x];
            if (c > 0) {
                const int k = c * 255 / 16;
                g.px[size_t(y) * w + x] = Snap(Pack(k, k, 255, 255), A.pal);
                continue;
            }
            int m = kInf;
            for (int yy = std::max(0, y - 5); yy < std::min(h, y + 6); yy++)
                for (int xx = std::max(0, x - 5); xx < std::min(w, x + 6); xx++)
                    if (cov[size_t(yy) * w + xx] >= 8)
                        m = std::min(m, (xx - x) * (xx - x) + (yy - y) * (yy - y));
            if (m <= kR2)
                g.px[size_t(y) * w + x] = A.prof[size_t(m)];
        }
    FillBox(g, x0, y0, x1, y1);
    g.fx0 = x0, g.fx1 = x1;
    return g;
}

void Complete(Alphabet& A) {
    if (!A.g.count('y')) {
        Glyph y;
        if (MakeY(A, y))
            A.g['y'] = std::move(y), A.made += " y(u stems + g under its counter)";
    }
    if (!A.g.count('/'))
        A.g['/'] = MakeSlash(A), A.made += " /";
    if (!A.g.count('?'))
        A.g['?'] = MakeQuestion(A, false), A.made += " ?";
    if (!A.g.count(U'\u00BF'))
        A.g[U'\u00BF'] = MakeQuestion(A, true), A.made += " inverted ?";
    for (const Acc& a : kAcc) {
        if (A.g.count(a.c) || !A.g.count(a.base))
            continue;
        // the mark of a letter of the same case first; an uppercase mark moves down to a lowercase
        // letter (and the other way round) by the cap height minus the x-height
        const Acc* src = nullptr;
        for (const Acc& c : kAcc)
            if (c.kind == a.kind && A.g.count(c.c) && IsLowerBase(c.base) == IsLowerBase(a.base)) {
                src = &c;
                break;
            }
        if (src == nullptr)
            for (const Acc& c : kAcc)
                if (c.kind == a.kind && A.g.count(c.c)) {
                    src = &c;
                    break;
                }
        if (src == nullptr)
            continue;
        const Glyph& sg = A.g[src->c];
        const int top = sg.base - (IsLowerBase(src->base) ? kXH : kCapH);
        int shift = 0;
        if (IsLowerBase(src->base) != IsLowerBase(a.base))
            shift = IsLowerBase(a.base) ? kCapH - kXH : -(kCapH - kXH);
        Glyph g;
        if (AddMarks(A.g[a.base], sg, top, shift, A.prof, g)) {
            A.g[a.c] = std::move(g);
            char buf[24];
            std::snprintf(buf, sizeof buf, " U+%04X", unsigned(a.c));
            A.made += buf;
        }
    }
    // Rows of every word: all letters but the uppercase accented ones (a word with one grows).
    for (const auto& [c, g] : A.g) {
        const Acc* acc = FindAcc(c);
        if (acc && !IsLowerBase(acc->base))
            continue;
        for (int i = 0; i < g.w * g.h; i++)
            if (CA(g.px[i]))
                A.asc = std::max(A.asc, g.base - i / g.w), A.desc = std::max(A.desc, i / g.w - g.base);
    }
}

std::unique_ptr<Alphabet> Build() {
    auto A = std::make_unique<Alphabet>();
    std::vector<uint32_t> ref;
    int w = 0, h = 0;
    if (!RefPalette(A->pal, &ref, &w, &h))
        return nullptr;
    std::vector<int> lab;
    int nl = Segment(w, h, ref, lab);
    A->prof = BuildProfile(w, h, ref, nl, lab);
    std::map<char32_t, int> best_score;
    int words = 0;
    for (int L = 0; L < 5; L++)
        for (const Src& s : kSrc) {
            std::vector<uint32_t> px;
            if (!LoadTex(L, s.file, s.tex, px, w, h))
                continue;
            Normalize(px, A->pal);
            nl = Segment(w, h, px, lab);
            std::vector<char32_t> chars;
            for (char32_t c : Utf8(s.text[L]))
                if (c != ' ')
                    chars.push_back(c);
            std::vector<Glyph> gl;
            if (nl != int(chars.size()) || !CutWord(w, h, px, nl, lab, A->prof, gl))
                continue;  // not the word we expect on this disc
            ++words;
            for (size_t i = 0; i < chars.size(); i++) {
                const auto it = best_score.find(chars[i]);
                if (it == best_score.end() || gl[i].score < it->second) {
                    best_score[chars[i]] = gl[i].score;
                    A->g[chars[i]] = std::move(gl[i]);
                }
            }
        }
    if (words == 0)
        return nullptr;
    Complete(*A);
    sh::Log("menu_title_font: %d palabras del disco, %zu letras; sintetizadas:%s", words, A->g.size(), A->made.c_str());
    return A;
}

std::mutex g_mutex;
std::unique_ptr<Alphabet> g_alpha;
bool g_tried = false;

const Alphabet* Get() {
    // callers hold g_mutex
    if (!g_tried) {
        g_tried = true;
        g_alpha = Build();
        if (!g_alpha)
            sh::Log("menu_title_font: no se encontraron los titulos del disco (advertise/*/adv_*.one)");
    }
    return g_alpha.get();
}

bool Word(const Alphabet& A, const char* utf8, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
    std::vector<Part> placed;
    int pos10 = 0;
    char32_t prev = 0;
    bool space = false;
    for (char32_t c : Utf8(utf8)) {
        if (c == ' ') {
            space = true;
            continue;
        }
        auto it = A.g.find(c);
        if (it == A.g.end())
            if (const Acc* a = FindAcc(c))
                it = A.g.find(a->base);  // no mark to build it from: the plain letter
        if (it == A.g.end())
            continue;
        const Glyph& g = it->second;
        if (prev != 0) {
            int l1, r1, l2, r2;
            KernOf(prev, l1, r1), KernOf(c, l2, r2);
            pos10 += space ? kSpace10 : r1 + l2;
        }
        space = false;
        const int x = (pos10 + 5) / 10;
        placed.push_back({&g, x - g.fx0, 0});
        pos10 += (g.fx1 - g.fx0 + 1) * 10;
        prev = c;
    }
    if (placed.empty())
        return false;
    int asc = A.asc, desc = A.desc;
    for (const Part& p : placed)  // rows of an uppercase accent
        for (int i = 0; i < p.g->w * p.g->h; i++)
            if (CA(p.g->px[i]))
                asc = std::max(asc, p.g->base - i / p.g->w), desc = std::max(desc, i / p.g->w - p.g->base);
    const int H = asc + desc + 1;
    int mx = kInf, Mx = -kInf;
    for (const Part& p : placed)
        mx = std::min(mx, p.x), Mx = std::max(Mx, p.x + p.g->w);
    const int W = Mx - mx;
    for (Part& p : placed)
        p.x -= mx, p.y = asc - p.g->base;
    const auto px = Compose(placed, W, H);
    int x0 = -1, x1 = -1;  // trim empty columns
    for (int x = 0; x < W; x++)
        for (int y = 0; y < H; y++)
            if (CA(px[size_t(y) * W + x])) {
                x0 = x0 < 0 ? x : x0, x1 = x;
                break;
            }
    if (x0 < 0)
        return false;
    w = uint32_t(x1 - x0 + 1), h = uint32_t(H);
    rgba.resize(size_t(w) * h * 4);
    for (int y = 0; y < H; y++)
        for (int x = x0; x <= x1; x++) {
            const uint32_t c = px[size_t(y) * W + x];
            uint8_t* d = &rgba[(size_t(y) * w + (x - x0)) * 4];
            d[0] = uint8_t(CR(c)), d[1] = uint8_t(CG(c)), d[2] = uint8_t(CB(c)), d[3] = uint8_t(CA(c));
        }
    return true;
}
}  // namespace

namespace sh::disc {
// A title texture's colours onto the reference title palette (the "Audio Setting" word of
// adv_option E): GameTitle uses it so the PC Settings letters, cut from several words, share one
// blue (the s of "Datos" is darker in the disc).
bool TitleNormalize(std::vector<uint8_t>& rgba) {
    static std::mutex m;
    static std::vector<uint32_t> pal;
    static bool tried = false;
    std::lock_guard<std::mutex> lock(m);
    if (!tried)
        tried = true, RefPalette(pal, nullptr, nullptr, nullptr);
    if (pal.empty())
        return false;
    std::vector<uint32_t> px(rgba.size() / 4);
    for (size_t i = 0; i < px.size(); i++)
        px[i] = Pack(rgba[i * 4], rgba[i * 4 + 1], rgba[i * 4 + 2], rgba[i * 4 + 3]);
    Normalize(px, pal);
    for (size_t i = 0; i < px.size(); i++)
        rgba[i * 4] = uint8_t(CR(px[i])), rgba[i * 4 + 1] = uint8_t(CG(px[i])), rgba[i * 4 + 2] = uint8_t(CB(px[i])),
                  rgba[i * 4 + 3] = uint8_t(CA(px[i]));
    return true;
}
}  // namespace sh::disc

namespace sh {
// A word (UTF-8) in the game's title font from the player's disc: RGBA, transparent background,
// no shadow, trimmed left / right; every word has the same rows (baseline at the same row), so
// words line up when drawn at the same y. The letters are cut once (first call) and kept.
bool MenuTitleWord(const char* utf8, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
    std::lock_guard<std::mutex> lock(g_mutex);
    const Alphabet* A = Get();
    return A != nullptr && Word(*A, utf8, rgba, w, h);
}

// custom\menu_text\<lang>_<id>_v<kGenVersion>.png (lang 0 en, 1 de, 2 fr, 3 es, 4 it): an edited
// file wins; else the word is generated from the disc and saved there, ready to edit. The version
// in the name changes whenever the generator's output changes, so files saved by an older one are
// left aside (not used, not deleted) and the new words appear without the player deleting anything.
constexpr int kGenVersion = 2;  // 2: y rebuilt (read as u in 1)
bool MenuTitleWordCached(int lang, const char* id, const char* utf8, std::vector<uint8_t>& rgba, uint32_t& w,
                         uint32_t& h) {
    static const char* const kCodes[5] = {"en", "de", "fr", "es", "it"};
    const std::string name = std::string("menu_text/") + kCodes[lang >= 0 && lang < 5 ? lang : 0] + "_" + id + "_v" +
                             std::to_string(kGenVersion) + ".png";
    if (CustomLoad(name, rgba, w, h))
        return true;
    if (!MenuTitleWord(utf8, rgba, w, h))
        return false;
    CustomSave(name, rgba, w, h);  // nothing written with SH_NO_CUSTOM (tests)
    return true;
}
}  // namespace sh
