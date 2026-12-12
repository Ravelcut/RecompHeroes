// HD dialog letters for atlases the texture pack lacks: cells matched against the pack's letters.
// Notas: docs/notas_codigo.md#hd_text
#include "runtime.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include <cstdint>

namespace gxruntime::gxcore {  // gxcore.hpp (not on the runtime's include path)
using HdTextCellsFn = void (*)(const std::uint8_t* lo, std::uint32_t width, std::uint32_t height,
                               std::uint8_t* hd4x);
extern HdTextCellsFn g_hd_text_cells;
}  // namespace gxruntime::gxcore

namespace sh {
namespace {

constexpr int kCell = 24, kScale = 4, kHdCell = kCell * kScale, kAtlas = 512;
constexpr float kMaxError = 0.035f;  // mean squared error (0..1 channels) for a match

struct Glyph {
    float lo[kCell * kCell][2];  // alpha, premultiplied luminance (box-downscaled HD)
    int top = 0;                 // first row with ink (low-res)
    std::vector<uint8_t> hd;     // kHdCell^2 RGBA
};

std::once_flag g_once;
std::vector<Glyph> g_glyphs;
std::vector<std::vector<uint8_t>> g_saved;  // accented letters built here (custom/hd_font_accents.png)

float luma(const uint8_t* p) { return (0.299f * p[0] + 0.587f * p[1] + 0.114f * p[2]) / 255.f; }

void LoadSheet(const char* name, bool saved) {
    std::vector<uint8_t> px;
    uint32_t w = 0, h = 0;
    if (!CustomLoad(name, px, w, h) || w % kHdCell != 0 || h % kHdCell != 0)
        return;
    for (uint32_t cy = 0; cy < h / kHdCell; ++cy)
        for (uint32_t cx = 0; cx < w / kHdCell; ++cx) {
            Glyph g;
            g.hd.resize(size_t(kHdCell) * kHdCell * 4);
            bool ink = false;
            for (int y = 0; y < kHdCell; ++y)
                std::memcpy(&g.hd[size_t(y) * kHdCell * 4],
                            &px[((size_t(cy) * kHdCell + y) * w + size_t(cx) * kHdCell) * 4], kHdCell * 4);
            g.top = kCell;
            for (int y = 0; y < kCell; ++y)
                for (int x = 0; x < kCell; ++x) {
                    float a = 0.f, l = 0.f;
                    for (int sy = 0; sy < kScale; ++sy)
                        for (int sx = 0; sx < kScale; ++sx) {
                            const uint8_t* p = &g.hd[(size_t(y * kScale + sy) * kHdCell + x * kScale + sx) * 4];
                            a += p[3] / 255.f;
                            l += luma(p) * p[3] / 255.f;
                        }
                    g.lo[y * kCell + x][0] = a / (kScale * kScale);
                    g.lo[y * kCell + x][1] = l / (kScale * kScale);
                    if (g.lo[y * kCell + x][0] > 0.25f) {
                        ink = true;
                        if (y < g.top)
                            g.top = y;
                    }
                }
            if (ink) {
                if (saved)
                    g_saved.push_back(g.hd);
                g_glyphs.push_back(std::move(g));
            }
        }
}

void LoadGlyphs() {
    LoadSheet("hd_font_glyphs.png", false);
    if (g_glyphs.empty())
        return;  // no pack letters to build on
    const size_t pack = g_glyphs.size();
    LoadSheet("hd_font_accents.png", true);
    Log("hd text: %zu HD letters, %zu accented", pack, g_glyphs.size() - pack);
}

// Accented letters built so far, 21 per row (same layout as hd_font_glyphs.png).
void SaveAccents() {
    constexpr uint32_t kCols = 21;
    const uint32_t rows = uint32_t((g_saved.size() + kCols - 1) / kCols);
    const uint32_t sw = kCols * kHdCell, sh = rows * kHdCell;
    std::vector<uint8_t> sheet(size_t(sw) * sh * 4, 0);
    for (size_t i = 0; i < g_saved.size(); ++i)
        for (int y = 0; y < kHdCell; ++y)
            std::memcpy(&sheet[((size_t(i / kCols) * kHdCell + y) * sw + (i % kCols) * kHdCell) * 4],
                        &g_saved[i][size_t(y) * kHdCell * 4], kHdCell * 4);
    CustomReplace("hd_font_accents.png", sheet, sw, sh);
}

// Mean squared error of the cell against a glyph over rows [y0, kCell).
float CellError(const float (*cell)[2], const Glyph& g, int y0) {
    float e = 0.f;
    int n = 0;
    for (int y = y0; y < kCell; ++y)
        for (int x = 0; x < kCell; ++x) {
            const float* c = cell[y * kCell + x];
            const float* q = g.lo[y * kCell + x];
            if (c[0] <= 0.f && q[0] < 0.05f)
                continue;
            const float da = c[0] - q[0], dl = c[1] - q[1];
            e += da * da + dl * dl;
            ++n;
        }
    return n ? e / n : 1.f;
}

// Crisp 4x of a cell's top rows (an accent the pack has no HD letter for): bilinear, then the
// alpha and luminance pushed to their ends so the stroke keeps sharp edges instead of a blur.
float Smooth(float a, float b, float x) {
    const float t = std::fmin(std::fmax((x - a) / (b - a), 0.f), 1.f);
    return t * t * (3.f - 2.f * t);
}

void PasteAccent(const uint8_t* lo, uint32_t w, int cx, int cy, int rows, uint8_t* hd4x, uint32_t hw) {
    for (int y = 0; y < rows * kScale; ++y)
        for (int x = 0; x < kHdCell; ++x) {
            const float fx = (x + 0.5f) / kScale - 0.5f, fy = (y + 0.5f) / kScale - 0.5f;
            const int x0 = int(std::floor(fx)), y0 = int(std::floor(fy));
            const float tx = fx - x0, ty = fy - y0;
            float acc[4] = {0.f, 0.f, 0.f, 0.f};
            for (int j = 0; j < 2; ++j)
                for (int i = 0; i < 2; ++i) {
                    const int sx = std::min(std::max(x0 + i, 0), kCell - 1);
                    const int sy = std::min(std::max(y0 + j, 0), kCell - 1);
                    const uint8_t* p = &lo[((size_t(cy) * kCell + sy) * w + size_t(cx) * kCell + sx) * 4];
                    const float wt = (i ? tx : 1.f - tx) * (j ? ty : 1.f - ty), a = p[3] / 255.f;
                    for (int c = 0; c < 3; ++c)
                        acc[c] += p[c] * a * wt;
                    acc[3] += a * wt;
                }
            uint8_t* o = &hd4x[((size_t(cy) * kHdCell + y) * hw + size_t(cx) * kHdCell + x) * 4];
            const float a = Smooth(0.2f, 0.55f, acc[3]);
            if (a <= 0.f) {
                o[0] = o[1] = o[2] = o[3] = 0;
                continue;
            }
            const float r = acc[0] / acc[3], g = acc[1] / acc[3], b = acc[2] / acc[3];
            const float l = std::fmax((0.299f * r + 0.587f * g + 0.114f * b) / 255.f, 1e-3f);
            const float k = (0.32f + 0.68f * Smooth(0.45f, 0.8f, l)) / l;  // dark outline .. white fill
            o[0] = uint8_t(std::fmin(r * k, 255.f));
            o[1] = uint8_t(std::fmin(g * k, 255.f));
            o[2] = uint8_t(std::fmin(b * k, 255.f));
            o[3] = uint8_t(a * 255.f);
        }
}

void HdTextCells(const uint8_t* lo, uint32_t w, uint32_t h, uint8_t* hd4x) {
    std::call_once(g_once, LoadGlyphs);
    if (g_glyphs.empty() || w != kAtlas || h != kAtlas)
        return;
    static FILE* s_log = std::getenv("SH_PACK_LOG") ? std::fopen("hd_text_log.txt", "w") : nullptr;
    const uint32_t hw = w * kScale;
    int matched = 0, accents = 0, missed = 0;
    float cell[kCell * kCell][2];
    for (int cy = 0; cy < kAtlas / kCell; ++cy)
        for (int cx = 0; cx < kAtlas / kCell; ++cx) {
            int top = kCell;
            for (int y = 0; y < kCell; ++y)
                for (int x = 0; x < kCell; ++x) {
                    const uint8_t* p = &lo[((size_t(cy) * kCell + y) * w + size_t(cx) * kCell + x) * 4];
                    cell[y * kCell + x][0] = p[3] / 255.f;
                    cell[y * kCell + x][1] = luma(p) * p[3] / 255.f;
                    if (p[3] != 0 && y < top)
                        top = y;
                }
            if (top == kCell)
                continue;  // empty cell
            // Whole letter.
            int best = -1;
            float bestE = 1e9f;
            for (size_t i = 0; i < g_glyphs.size(); ++i) {
                const float e = CellError(cell, g_glyphs[i], 0);
                if (e < bestE)
                    bestE = e, best = int(i);
            }
            int fromRow = 0;
            if (bestE > kMaxError) {
                // Accented letter: the base letter below extra ink (the accent) above its top row.
                int bestA = -1;
                float bestAE = 1e9f;
                for (size_t i = 0; i < g_glyphs.size(); ++i) {
                    const Glyph& g = g_glyphs[i];
                    if (g.top <= top + 1 || g.top >= kCell)
                        continue;
                    const float e = CellError(cell, g, g.top);
                    if (e < bestAE)
                        bestAE = e, bestA = int(i);
                }
                if (bestA >= 0 && bestAE <= kMaxError) {
                    best = bestA, bestE = bestAE;
                    fromRow = g_glyphs[bestA].top - 1;  // keep the smoothed accent above
                    ++accents;
                } else {
                    best = -1;
                }
            }
            if (s_log != nullptr)
                std::fprintf(s_log, "cell %d,%d top %d best %d err %.4f%s\n", cx, cy, top, best, bestE,
                             fromRow ? " accent" : "");
            if (best < 0) {
                ++missed;
                continue;  // stays smoothed
            }
            if (fromRow == 0)
                ++matched;
            const Glyph& g = g_glyphs[best];
            if (fromRow != 0)
                PasteAccent(lo, w, cx, cy, fromRow, hd4x, hw);
            for (int y = fromRow * kScale; y < kHdCell; ++y)
                std::memcpy(&hd4x[((size_t(cy) * kHdCell + y) * hw + size_t(cx) * kHdCell) * 4],
                            &g.hd[size_t(y) * kHdCell * 4], kHdCell * 4);
            if (fromRow != 0) {
                // Keep the built letter: next time it matches whole, and the player gets it in custom/.
                Glyph n;
                std::memcpy(n.lo, cell, sizeof n.lo);
                n.top = top;
                n.hd.resize(size_t(kHdCell) * kHdCell * 4);
                for (int y = 0; y < kHdCell; ++y)
                    std::memcpy(&n.hd[size_t(y) * kHdCell * 4],
                                &hd4x[((size_t(cy) * kHdCell + y) * hw + size_t(cx) * kHdCell) * 4], kHdCell * 4);
                g_saved.push_back(n.hd);
                g_glyphs.push_back(std::move(n));
                SaveAccents();
            }
        }
    if (s_log != nullptr) {
        std::fprintf(s_log, "atlas: %d letters, %d accented, %d smoothed\n", matched, accents, missed);
        std::fflush(s_log);
    }
}

}  // namespace

void HdTextInit() { gxruntime::gxcore::g_hd_text_cells = HdTextCells; }

}  // namespace sh
