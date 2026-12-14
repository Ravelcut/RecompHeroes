// PC hexagon in the Options screen: fn_1_BF80 replaced by a 3+3 grid; A opens the PC menu.
// Notas: docs/notas_codigo.md#options_hex
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#else
#include "raster.h"
#endif
#include "platform.h"
#ifndef _WIN32
#include <strings.h>
#define _strnicmp strncasecmp
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <cstdint>
#include <vector>

#include "bytes.h"
#include "disc_assets.h"
#include "native_menu.h"
#include "ppc_recomp_shared.h"
#include "runtime.h"

extern "C" void aurora_pcmenu_request_open();
extern "C" bool aurora_pcmenu_is_open();
extern "C" void aurora_pcmenu_retake_backdrop();
extern "C" uint32_t aurora_pcmenu_take_sounds();
namespace gxruntime::gxcore {
extern std::uint32_t g_hud_frame;
extern std::uint32_t g_opt_alive_frame;
extern bool g_opt_pc_selected;
extern unsigned g_opt_title_slot;
void set_opt_texture(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba);
void set_opt_texture_scaled(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba, float scale);
void set_opt_texture_mipped(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba);
std::vector<std::uint8_t> decode_texture(std::uint32_t format, std::uint32_t width, std::uint32_t height,
                                         const std::uint8_t* data, std::size_t size);
std::vector<std::uint8_t> decode_ci(std::uint32_t format, std::uint32_t width, std::uint32_t height,
                                    const std::uint8_t* data, std::size_t size, std::uint32_t tlut_format,
                                    std::uint32_t tlut_entries, const std::uint8_t* tlut_data, std::size_t tlut_size);
}  // namespace gxruntime::gxcore

namespace {
using namespace sh::menu;
namespace gxc = gxruntime::gxcore;
#ifdef _WIN32
using namespace Gdiplus;
#endif

bool g_pc = false;  // PC hexagon selected


void SetOption(PPCContext& ctx, uint8_t* base, uint32_t obj, uint32_t id) {
    PlaySe(ctx, base, kSeCursor);
    sh::Write32(obj + 0x94u, id);
    ctx.r[3] = obj, ctx.r[4] = g_rel_sec[1][5] + 0xF48u, ctx.r[5] = id;
    sub_9000B128(ctx, base);  // title of the option
}
void Back(PPCContext& ctx, uint8_t* base, uint32_t obj) {
    ctx.r[3] = 0x803E774Cu;
    sub_80116B68(ctx, base);
    const int32_t r = (int32_t)ctx.r[3];
    if (r >= 0 && r < 0x63) {
        sh::Write32(obj + 0x2Cu, 0xC);
    } else {
        sh::Write32(obj + 0x48u, 1);
        sh::Write32(obj + 0x2Cu, 2);
    }
}

// ---- Our art (drawn at run time, nothing shipped) ----

#ifdef _WIN32
void ToRgba(Bitmap& bmp, std::vector<uint8_t>& out) {
    const UINT w = bmp.GetWidth(), h = bmp.GetHeight();
    out.assign(size_t(w) * h * 4, 0);
    BitmapData bd;
    Rect all(0, 0, (INT)w, (INT)h);
    if (bmp.LockBits(&all, ImageLockModeRead, PixelFormat32bppARGB, &bd) != Ok)
        return;
    for (UINT y = 0; y < h; y++) {
        const auto* row = (const uint8_t*)bd.Scan0 + y * bd.Stride;
        for (UINT x = 0; x < w; x++) {
            uint8_t* d = &out[(size_t(y) * w + x) * 4];
            d[0] = row[x * 4 + 2], d[1] = row[x * 4 + 1], d[2] = row[x * 4 + 0], d[3] = row[x * 4 + 3];
        }
    }
    bmp.UnlockBits(&bd);
}

// A combination spanner along +x centred at the origin (drawn into the current transform).
void Spanner(Graphics& g, Brush& fill, Brush& hole, float len, float shaft) {
    const float half = len * 0.5f, head = shaft * 1.55f;
    g.FillRectangle(&fill, -half + head * 0.6f, -shaft * 0.5f, len - head * 1.2f, shaft);
    // Ring end (left): disc with a hole.
    g.FillEllipse(&fill, -half - head * 0.1f, -head * 0.55f, head * 1.1f, head * 1.1f);
    g.FillEllipse(&hole, -half + head * 0.13f, -head * 0.3f, head * 0.6f, head * 0.6f);
    // Open end (right): disc with a jaw notch.
    g.FillEllipse(&fill, half - head * 1.0f, -head * 0.55f, head * 1.1f, head * 1.1f);
    PointF jaw[4] = {PointF(half - head * 0.45f, -head * 0.2f), PointF(half + head * 0.3f, -head * 0.42f),
                     PointF(half + head * 0.3f, head * 0.42f), PointF(half - head * 0.45f, head * 0.2f)};
    g.FillPolygon(&hole, jaw, 4);
}

void MakeIcon(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
    w = 160, h = 128;  // 2x the game's 80x64 icon quads
    Bitmap bmp((INT)w, (INT)h, PixelFormat32bppARGB);
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.Clear(Color(0, 255, 239, 173));
    SolidBrush orange(Color(255, 255, 107, 0));
    SolidBrush cream(Color(255, 255, 239, 173));
    const float len = 132.f, shaft = 17.f;
    for (int k = 0; k < 2; k++) {
        g.ResetTransform();
        g.TranslateTransform(80.f, 64.f);
        g.RotateTransform(k == 0 ? 38.f : -38.f);
        if (k == 1)
            g.ScaleTransform(-1.f, 1.f);  // mirrored: ring ends on opposite sides
        Spanner(g, orange, cream, len, shaft);
    }
    // Cut-out background: the holes keep the cream colour, the rest is transparent.
    ToRgba(bmp, rgba);
    for (size_t i = 0; i < rgba.size(); i += 4)
        if (rgba[i + 3] != 0 && rgba[i] == 255 && rgba[i + 1] == 239 && rgba[i + 2] == 173)
            rgba[i + 3] = 255;
}

// Shift the visible part of an image (alpha > 20) to the middle of its canvas (same size).
#else
// Linux: same spanner art with the small rasterizer (raster.h).
void Spanner(sh::raster::Canvas& g, const uint8_t* fill, const uint8_t* hole, float len, float shaft) {
    const float half = len * 0.5f, head = shaft * 1.55f;
    g.FillRect(-half + head * 0.6f, -shaft * 0.5f, len - head * 1.2f, shaft, fill);
    g.FillEllipse(-half - head * 0.1f, -head * 0.55f, head * 1.1f, head * 1.1f, fill);
    g.FillEllipse(-half + head * 0.13f, -head * 0.3f, head * 0.6f, head * 0.6f, hole);
    g.FillEllipse(half - head * 1.0f, -head * 0.55f, head * 1.1f, head * 1.1f, fill);
    g.FillPolygon({{half - head * 0.45f, -head * 0.2f}, {half + head * 0.3f, -head * 0.42f},
                   {half + head * 0.3f, head * 0.42f}, {half - head * 0.45f, head * 0.2f}},
                  hole);
}

void MakeIcon(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
    w = 160, h = 128;  // 2x the game's 80x64 icon quads
    static const uint8_t clear[4] = {255, 239, 173, 0}, orange[4] = {255, 107, 0, 255}, cream[4] = {255, 239, 173, 255};
    sh::raster::Canvas g((int)w, (int)h, clear);
    const float len = 132.f, shaft = 17.f;
    for (int k = 0; k < 2; k++) {
        g.ResetTransform();
        g.Translate(80.f, 64.f);
        g.Rotate(k == 0 ? 38.f : -38.f);
        if (k == 1)
            g.Scale(-1.f, 1.f);
        Spanner(g, orange, cream, len, shaft);
    }
    rgba = std::move(g.rgba);
    for (size_t i = 0; i < rgba.size(); i += 4)
        if (rgba[i + 3] != 0 && rgba[i] == 255 && rgba[i + 1] == 239 && rgba[i + 2] == 173)
            rgba[i + 3] = 255;
}

#endif

void CentreArt(std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    int x0 = int(w), y0 = int(h), x1 = -1, y1 = -1;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            if (rgba[(size_t(y) * w + x) * 4 + 3] > 20)
                x0 = std::min(x0, int(x)), y0 = std::min(y0, int(y)), x1 = std::max(x1, int(x)),
                y1 = std::max(y1, int(y));
    if (x1 < 0)
        return;
    const int dx = (int(w) - 1 - x1 - x0) / 2, dy = (int(h) - 1 - y1 - y0) / 2;
    if (dx == 0 && dy == 0)
        return;
    std::vector<uint8_t> out(rgba.size(), 0);
    for (int y = 0; y < int(h); y++)
        for (int x = 0; x < int(w); x++) {
            const int sx = x - dx, sy = y - dy;
            if (sx >= 0 && sy >= 0 && sx < int(w) && sy < int(h))
                std::memcpy(&out[(size_t(y) * w + x) * 4], &rgba[(size_t(sy) * w + sx) * 4], 4);
        }
    rgba.swap(out);
}

// Square icon art (the player's own logo, centred in its file): kept as drawn, so it turns about
// the file's centre, and padded to the game's 5:4 icon quad (80x64) so it is not stretched.
void PadToQuad(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
    const uint32_t side = w;
    const uint32_t ch = (side + 3u) & ~3u, cw = (ch * 5u / 4u + 2u) / 4u * 4u;  // whole GX tiles
    std::vector<uint8_t> out(size_t(cw) * ch * 4, 0);
    const uint32_t ox = (cw - side) / 2, oy = (ch - side) / 2;
    for (uint32_t y = 0; y < side; y++)
        std::memcpy(&out[((size_t(y) + oy) * cw + ox) * 4], &rgba[size_t(y) * side * 4], size_t(side) * 4);
    rgba.swap(out);
    w = cw, h = ch;
}

// ---- "PC Settings" title built from the game's own Options title art ----
// The titles are pre-rendered words (white fill, blue outline) in advertise/<lang>/adv_option.one
// of the player's disc. The letters P, C, "Setting" and s are cut from those words at startup and
// set side by side, so the title uses the game's font. Nothing of the disc is shipped.
}  // namespace

// Disc file helpers (.one archives, RenderWare texture dictionaries), shared with the pause menu
// Options line (pause_options.cpp).
namespace sh::disc {
std::vector<uint8_t> ReadAll(const std::filesystem::path& p) {
    std::vector<uint8_t> v;
    if (FILE* f = sh::plat::Fopen(p, "rb")) {
        std::fseek(f, 0, SEEK_END);
        const long n = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        if (n > 0) {
            v.resize(size_t(n));
            if (std::fread(v.data(), 1, v.size(), f) != v.size())
                v.clear();
        }
        std::fclose(f);
    }
    return v;
}

// SEGA PRS (LZ77) decompression.
bool Prs(const uint8_t* s, size_t n, std::vector<uint8_t>& out) {
    size_t i = 0;
    uint32_t bits = 0;
    int nb = 0;
    bool bad = false;
    auto byte = [&]() -> uint32_t {
        if (i >= n) {
            bad = true;
            return 0;
        }
        return s[i++];
    };
    auto bit = [&]() -> uint32_t {
        if (nb == 0)
            bits = byte(), nb = 8;
        const uint32_t b = bits & 1u;
        bits >>= 1, --nb;
        return b;
    };
    while (!bad) {
        if (bit()) {
            out.push_back(uint8_t(byte()));
            continue;
        }
        int64_t off;
        size_t len;
        if (bit()) {
            const uint32_t lo = byte();
            const uint32_t hi = byte();
            const uint32_t v = lo | (hi << 8);
            if (v == 0)
                return !bad;
            off = int64_t(v >> 3) - 0x2000;
            len = v & 7u;
            len = len == 0 ? size_t(byte()) + 1 : len + 2;
        } else {
            const uint32_t b1 = bit();
            const uint32_t b0 = bit();
            len = ((b1 << 1) | b0) + 2;
            off = int64_t(byte()) - 0x100;
        }
        if (-off > int64_t(out.size()))
            return false;
        for (size_t k = 0; k < len; ++k) {
            const uint8_t c = out[size_t(int64_t(out.size()) + off)];
            out.push_back(c);
        }
    }
    return false;
}


// One file of a Heroes .one archive (name table, then PRS-compressed entries).
bool OneFile(const std::vector<uint8_t>& one, const char* name, std::vector<uint8_t>& out) {
    if (one.size() < 0x18 || Le32(&one[0x0C]) != 1u)
        return false;
    const size_t names = Le32(&one[0x10]);
    size_t p = 0x18 + names;
    while (p + 12 <= one.size()) {
        const uint32_t idx = Le32(&one[p]), size = Le32(&one[p + 4]);
        p += 12;
        if (p + size > one.size())
            return false;
        const size_t at = 0x18 + size_t(idx) * 64;
        if (at + 64 <= 0x18 + names && _strnicmp((const char*)&one[at], name, 64) == 0)
            return Prs(&one[p], size, out);
        p += size;
    }
    return false;
}

void Rgb565(uint32_t v, uint8_t* d) {
    d[0] = uint8_t(((v >> 11) & 31) * 255 / 31);
    d[1] = uint8_t(((v >> 5) & 63) * 255 / 63);
    d[2] = uint8_t((v & 31) * 255 / 31);
    d[3] = 255;
}

void Rgb5a3(uint32_t v, uint8_t* d) {
    if (v & 0x8000u) {
        d[0] = uint8_t(((v >> 10) & 31) * 255 / 31), d[1] = uint8_t(((v >> 5) & 31) * 255 / 31);
        d[2] = uint8_t((v & 31) * 255 / 31), d[3] = 255;
    } else {
        d[0] = uint8_t(((v >> 8) & 15) * 17), d[1] = uint8_t(((v >> 4) & 15) * 17);
        d[2] = uint8_t((v & 15) * 17), d[3] = uint8_t(((v >> 12) & 7) * 255 / 7);
    }
}

// A C4/C8 or RGB5A3 texture by name from a RenderWare GameCube texture dictionary.
bool TxdTexture(const std::vector<uint8_t>& t, const char* name, Tex& out) {
    bool found = false;
    auto walk = [&](auto&& self, size_t p, size_t end, int depth) -> void {
        while (!found && p + 12 <= end) {
            const uint32_t type = Le32(&t[p]), size = Le32(&t[p + 4]);
            const size_t body = p + 12;
            if (body + size > end)
                return;
            if (type == 0x16u || type == 0x15u) {
                self(self, body, body + size, depth + 1);
            } else if (type == 1u && depth == 2 && size > 0x6C && t[body + 3] == 6u &&
                       _strnicmp((const char*)&t[body + 0x18], name, 32) == 0) {
                const uint8_t* s = &t[body];
                const uint32_t w = Be16(s + 0x5C), h = Be16(s + 0x5E), fmt = s[0x62];
                const uint32_t colors = fmt == 8u ? 16u : fmt == 9u ? 256u : 0u;
                const bool direct = fmt == 5u || fmt == 4u;  // RGB5A3 (challenge team bars), RGB565 (CG theatre)
                const size_t q = 0x68 + size_t(colors) * 2;
                if ((colors == 0 && !direct) || w == 0 || h == 0 || q + 4 > size)
                    return;
                const uint32_t dsz = Be32(s + q);
                const uint32_t tw = direct ? 4u : 8u, th = fmt == 8u ? 8u : 4u;
                const uint32_t W = (w + tw - 1) / tw * tw, H = (h + th - 1) / th * th;
                if (q + 4 + dsz > size || dsz < (fmt == 8u ? W * H / 2 : direct ? W * H * 2 : W * H))
                    return;
                uint8_t pal[256][4];
                for (uint32_t i = 0; i < colors; i++)
                    Rgb5a3(Be16(s + 0x68 + i * 2), pal[i]);
                const uint8_t* d = s + q + 4;
                out.w = w, out.h = h;
                out.rgba.assign(size_t(w) * h * 4, 0);
                uint32_t i = 0;
                for (uint32_t ty = 0; ty < H; ty += th)
                    for (uint32_t tx = 0; tx < W; tx += tw)
                        for (uint32_t y = 0; y < th; y++)
                            for (uint32_t x = 0; x < tw; x++, i++) {
                                const uint32_t X = tx + x, Y = ty + y;
                                if (X >= w || Y >= h)
                                    continue;
                                uint8_t* o = &out.rgba[(size_t(Y) * w + X) * 4];
                                if (direct) {
                                    if (fmt == 4u)
                                        Rgb565(Be16(d + size_t(i) * 2), o);
                                    else
                                        Rgb5a3(Be16(d + size_t(i) * 2), o);
                                    continue;
                                }
                                const uint32_t v = fmt == 8u ? ((i & 1) ? d[i / 2] & 15 : d[i / 2] >> 4) : d[i];
                                std::memcpy(o, pal[v], 4);
                            }
                found = true;
                return;
            }
            p = body + size;
        }
    };
    walk(walk, 0, t.size(), 0);
    return found;
}

// A C4/C8 or RGB5A3 texture's raw GameCube texels (level 0, as the game uploads them: the texture hook's
// XXH3 key) plus its RGBA decode, the hook's own (gxcore: its colour expansion differs from
// TxdTexture's by a step here and there), so what is built from it matches the game's texture exactly.
bool TxdTexels(const std::vector<uint8_t>& t, const char* name, Tex& out, std::vector<uint8_t>& texels) {
    const bool decoded = TxdTexture(t, name, out);  // CMPR is not decoded here: its texels and size only
    bool found = false;
    auto walk = [&](auto&& self, size_t p, size_t end, int depth) -> void {
        while (!found && p + 12 <= end) {
            const uint32_t type = Le32(&t[p]), size = Le32(&t[p + 4]);
            const size_t body = p + 12;
            if (body + size > end)
                return;
            if (type == 0x16u || type == 0x15u) {
                self(self, body, body + size, depth + 1);
            } else if (type == 1u && depth == 2 && size > 0x6C && t[body + 3] == 6u &&
                       _strnicmp((const char*)&t[body + 0x18], name, 32) == 0) {
                const uint8_t* s = &t[body];
                const uint32_t w = Be16(s + 0x5C), h = Be16(s + 0x5E), fmt = s[0x62];
                const uint32_t colors = fmt == 8u ? 16u : fmt == 9u ? 256u : 0u;
                const size_t q = 0x68 + size_t(colors) * 2;
                const bool direct = fmt == 5u || fmt == 4u;
                const bool half = fmt == 8u || fmt == 14u;  // C4, CMPR (title screen): 4 bits a texel, 8x8 tiles
                const uint32_t tw = direct ? 4u : 8u, th = half ? 8u : 4u;
                const uint32_t W = (w + tw - 1) / tw * tw, H = (h + th - 1) / th * th;
                const size_t l0 = half ? size_t(W) * H / 2 : direct ? size_t(W) * H * 2 : size_t(W) * H;
                if (q + 4 + l0 > size)
                    return;
                if (!decoded && fmt != 14u)
                    return;
                if (!decoded) {
                    out.w = w;
                    out.h = h;
                    out.rgba.clear();
                }
                texels.assign(s + q + 4, s + q + 4 + l0);
                if (decoded) {
                    std::vector<uint8_t> rgba =
                        colors != 0 ? gxruntime::gxcore::decode_ci(fmt, w, h, texels.data(), texels.size(), 2u /* RGB5A3 */,
                                                                   colors, s + 0x68, size_t(colors) * 2)
                                    : gxruntime::gxcore::decode_texture(fmt, w, h, texels.data(), texels.size());
                    if (rgba.size() == size_t(w) * h * 4)
                        out.rgba = std::move(rgba);
                }
                found = true;
                return;
            }
            p = body + size;
        }
    };
    walk(walk, 0, t.size(), 0);
    return found;
}
}  // namespace sh::disc

namespace {
using namespace sh::disc;

bool IsFill(const uint8_t* p) { return p[3] > 128 && std::min(p[0], p[1]) > 128; }

// The letters whose white fill lies in columns [x0, x1) of a title, with their own share of the
// outline (each outline pixel goes to the nearest letter fill).
struct Glyph {
    int w = 0, h = 0, fill_x = 0, fill_w = 0, top = 0;
    std::vector<uint8_t> rgba;
};
bool Cut(const Tex& t, int x0, int x1, Glyph& g) {
    const int w = int(t.w), h = int(t.h);
    std::vector<uint8_t> lab(size_t(w) * h, 0);
    std::vector<int> q;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (IsFill(&t.rgba[(size_t(y) * w + x) * 4])) {
                lab[size_t(y) * w + x] = x >= x0 && x < x1 ? 1 : 2;
                q.push_back(y * w + x);
            }
    for (size_t k = 0; k < q.size(); k++) {
        const int x = q[k] % w, y = q[k] / w;
        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++) {
                const int X = x + dx, Y = y + dy;
                if (X < 0 || Y < 0 || X >= w || Y >= h || lab[size_t(Y) * w + X] != 0 ||
                    t.rgba[(size_t(Y) * w + X) * 4 + 3] == 0)
                    continue;
                lab[size_t(Y) * w + X] = lab[size_t(y) * w + x];
                q.push_back(Y * w + X);
            }
    }
    int bx0 = w, by0 = h, bx1 = -1, by1 = -1;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (lab[size_t(y) * w + x] == 1)
                bx0 = std::min(bx0, x), by0 = std::min(by0, y), bx1 = std::max(bx1, x), by1 = std::max(by1, y);
    if (bx1 < 0)
        return false;
    g.w = bx1 - bx0 + 1, g.h = by1 - by0 + 1;
    g.fill_x = x0 - bx0, g.fill_w = x1 - x0, g.top = by0;
    g.rgba.assign(size_t(g.w) * g.h * 4, 0);
    for (int y = 0; y < g.h; y++)
        for (int x = 0; x < g.w; x++)
            if (lab[size_t(by0 + y) * w + bx0 + x] == 1)
                std::memcpy(&g.rgba[(size_t(y) * g.w + x) * 4], &t.rgba[(size_t(by0 + y) * w + bx0 + x) * 4], 4);
    return true;
}

void Over(uint8_t* d, const uint8_t* s) {
    const float sa = s[3] / 255.f, da = d[3] / 255.f, oa = sa + da * (1.f - sa);
    if (oa <= 0.f)
        return;
    for (int k = 0; k < 3; k++)
        d[k] = uint8_t((s[k] * sa + d[k] * da * (1.f - sa)) / oa + 0.5f);
    d[3] = uint8_t(oa * 255.f + 0.5f);
}

// normalize: every letter on one palette (the s of "Datos" is darker on the disc); false gives the
// cut of older versions, still recognised in custom\ as an unedited file.
bool GameTitle(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h, bool normalize = true) {
    struct Part {
        int lang;         // index into kLangs
        const char* tex;  // nullptr: word space
        uint32_t tw, th;  // expected texture size on this disc
        int x0, x1;       // letter fill columns
    };
    static const char* const kLangs[3] = {"E", "F", "S"};
    // P (French "Parametres"), C (Spanish "Configurar"), "Setting" (English "Audio Setting"),
    // s (Spanish "Datos").
    static const Part kParts[] = {
        {1, "option_046", 314, 34, 4, 25},
        {2, "option_046", 288, 34, 4, 25},
        {0, nullptr, 0, 0, 0, 0},
        {0, "option_037", 236, 32, 105, 232},
        {2, "option_043", 256, 34, 86, 103},
    };
    std::vector<uint8_t> txd[3];
    for (int i = 0; i < 3; i++) {
        const auto one = ReadAll(sh::g_game_dir / "files" / "advertise" / kLangs[i] / "adv_option.one");
        if (!OneFile(one, "ADV_OPTION.TXD", txd[i]))
            return false;
    }
    std::vector<Glyph> glyphs;
    std::vector<int> xs;
    int x = 4;
    for (const Part& p : kParts) {
        if (p.tex == nullptr) {
            x += 9;  // 11-pixel word gap (2 already added)
            continue;
        }
        Tex t;
        Glyph g;
        if (!TxdTexture(txd[p.lang], p.tex, t) || t.w != p.tw || t.h != p.th)
            return false;
        if (normalize)
            TitleNormalize(t.rgba);
        if (!Cut(t, p.x0, p.x1, g))
            return false;
        xs.push_back(x - g.fill_x);
        x += g.fill_w + 2;
        glyphs.push_back(std::move(g));
    }
    w = uint32_t(x - 2 + 4);
    h = 0;
    for (const Glyph& g : glyphs)
        h = std::max(h, uint32_t(g.top + g.h + 1));
    rgba.assign(size_t(w) * h * 4, 0);
    // Outlines first, then every fill on top (letters meet outline to outline, like the game's).
    for (int pass = 0; pass < 2; pass++)
        for (size_t i = 0; i < glyphs.size(); i++) {
            const Glyph& g = glyphs[i];
            for (int y = 0; y < g.h; y++)
                for (int gx = 0; gx < g.w; gx++) {
                    const uint8_t* s = &g.rgba[(size_t(y) * g.w + gx) * 4];
                    const int X = xs[i] + gx, Y = g.top + y;
                    if (s[3] == 0 || X < 0 || X >= int(w) || Y >= int(h))
                        continue;
                    if (pass == 1 && !(s[3] > 128 && std::min(s[0], s[1]) > 64))
                        continue;
                    Over(&rgba[(size_t(Y) * w + X) * 4], s);
                }
        }
    return true;
}

#ifdef _WIN32
void MakeTitle(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h, const wchar_t* text = L"PC Settings") {
    h = 64;  // 2x the game's 32-pixel titles
    FontFamily fam(L"Arial Black");
    const FontFamily* f = fam.IsAvailable() ? &fam : FontFamily::GenericSansSerif();
    GraphicsPath path;
    const float em = 50.f;
    path.AddString(text, -1, f, FontStyleBold, em, PointF(0, 0), StringFormat::GenericTypographic());
    RectF b;
    path.GetBounds(&b);
    const float outline = 7.f;
    w = (uint32_t)std::ceil(b.Width + outline * 2.f + 4.f);
    Matrix move(1.f, 0.f, 0.f, 1.f, -b.X + outline + 2.f, -b.Y + (h - b.Height) * 0.5f);
    path.Transform(&move);
    Bitmap bmp((INT)w, (INT)h, PixelFormat32bppARGB);
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.Clear(Color(0, 0, 0, 255));
    Pen blue(Color(255, 0, 0, 255), outline * 2.f);
    blue.SetLineJoin(LineJoinRound);
    g.DrawPath(&blue, &path);
    SolidBrush white(Color(255, 255, 255, 255));
    g.FillPath(&white, &path);
    ToRgba(bmp, rgba);
}

#else
void MakeTitle(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h, const wchar_t* = nullptr) {
    w = 8, h = 64;  // no system fonts here: transparent (the title cut from the disc is the normal path)
    rgba.assign(size_t(w) * h * 4, 0);
}
#endif

}  // namespace

namespace sh {
namespace {
// The PC SETTINGS title, plain and HD (kept: the slot is set again when "Fuente HD" changes).
std::vector<uint8_t> g_title, g_title_hd;
uint32_t g_title_w = 0, g_title_h = 0, g_title_hw = 0, g_title_hh = 0;
int g_title_is_hd = -1;  // slots filled: -1 not yet (or again), 0 plain only, 1 plain + HD (slot 9)
// Other languages: the same HD word the PC menu shows as its title (the game's title font cut from
// the disc, menu_title_font.cpp), so both say the same in the same letters. The English one above is
// cut from the disc's title letters (and its HD one is the pak's).
const char* const kTitleText[5] = {"PC Settings", "PC-Einstellungen", "Options PC", "Opciones PC", "Opzioni PC"};
std::vector<uint8_t> g_lang_title[5];
uint32_t g_lang_title_w[5] = {}, g_lang_title_h[5] = {};
int g_title_lang = -1;  // language slot 1 holds
// With "Fuente HD" / a texture pack: pc_settings_title_hd_<lang>.png (tools/hd_pc_title_lang.py, the
// English HD title's letters and style), loaded once; a custom\ one wins.
const char* const kLangCode[5] = {"en", "de", "fr", "es", "it"};
std::vector<uint8_t> g_lang_title_hd[5];
uint32_t g_lang_title_hw[5] = {}, g_lang_title_hh[5] = {};
bool g_lang_title_hd_tried[5] = {};

bool LangTitleHd(int lang) {
    if (!g_lang_title_hd_tried[lang]) {
        g_lang_title_hd_tried[lang] = true;
        const std::string name = std::string("pc_settings_title_hd_") + kLangCode[lang] + ".png";
        if (CustomLoad(name, g_lang_title_hd[lang], g_lang_title_hw[lang], g_lang_title_hh[lang]))
            Log("%s (%ux%u)", name.c_str(), g_lang_title_hw[lang], g_lang_title_hh[lang]);
        else
            g_lang_title_hd[lang].clear();
    }
    return !g_lang_title_hd[lang].empty();
}
}  // namespace

void OptionsHexInit() {
    // custom\pc_settings_icon.png / pc_settings_title.png: edited files win; else generated and saved there.
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    if (!CustomLoad("pc_settings_icon.png", rgba, w, h)) {
        MakeIcon(rgba, w, h);
        CustomSave("pc_settings_icon.png", rgba, w, h);
    }
    const uint32_t side = w;
    std::vector<uint8_t> hd;
    uint32_t hw = 0, hh = 0;
    if (w == h) {
        // settings_logo_hd.png: HD version of a square icon (mipmapped: drawn smaller than its size).
        if (CustomLoad("settings_logo_hd.png", hd, hw, hh) && hw == hh && hw > side) {
            PadToQuad(hd, hw, hh);
            gxc::set_opt_texture_mipped(0, hw, hh, hd.data());
            Log("custom: settings_logo_hd.png (%ux%u)", hw, hh);
        } else {
            PadToQuad(rgba, w, h);
            gxc::set_opt_texture(0, w, h, rgba.data());
        }
    } else {
        CentreArt(rgba, w, h);  // generated / non-square art: centred on the hexagon whatever its margins
        gxc::set_opt_texture(0, w, h, rgba.data());
    }
    // Title: custom\ file, else the pak's (drawn from the HD title), else cut from the disc's Options
    // title letters (its C and g are rough), else a plain font. Older versions saved that disc cut to
    // custom\: left unedited, it gives way to the pak's title (and the file is updated).
    std::vector<uint8_t> cut, old_cut;
    uint32_t cw = 0, ch = 0, ow = 0, oh = 0;
    const bool have_cut = GameTitle(cut, cw, ch);
    const bool have_old = GameTitle(old_cut, ow, oh, false);  // before the one-palette fix
    const bool loaded = CustomLoad("pc_settings_title.png", rgba, w, h);
    const bool unedited = loaded && ((have_cut && w == cw && h == ch && rgba == cut) ||
                                     (have_old && w == ow && h == oh && rgba == old_cut));
    if (unedited && PakLoad("pc_settings_title.png", rgba, w, h)) {
        CustomReplace("pc_settings_title.png", rgba, w, h);
        Log("custom: pc_settings_title.png (recorte del disco sin editar) -> titulo nuevo");
    } else if (!loaded) {
        if (have_cut)
            rgba = cut, w = cw, h = ch;
        else
            MakeTitle(rgba, w, h);  // disc layout not recognised: plain font
        CustomSave("pc_settings_title.png", rgba, w, h);
    }
    // pc_settings_title_hd.png: same title at a multiple of that size, drawn over the same area, while
    // a texture pack is on (next to the pack's 4x titles) or with "Fuente HD". A custom\ one always;
    // the pak's (CustomLoad falls back to it) only over the pak's own title (an edited one wins).
    std::vector<uint8_t> pak, pak_hd;
    uint32_t pw = 0, ph = 0, phw = 0, phh = 0;
    const bool pak_title = PakLoad("pc_settings_title.png", pak, pw, ph) && pw == w && ph == h && pak == rgba;
    if (CustomLoad("pc_settings_title_hd.png", hd, hw, hh) && hw > w && hh > h) {
        const bool from_pak = PakLoad("pc_settings_title_hd.png", pak_hd, phw, phh) && phw == hw && phh == hh &&
                              pak_hd == hd;
        if (!from_pak || pak_title) {
            g_title_hd = std::move(hd);
            g_title_hw = hw, g_title_hh = hh;
            Log("%s: pc_settings_title_hd.png (%ux%u)", from_pak ? "pak" : "custom", hw, hh);
        }
    }
    g_title = std::move(rgba);
    g_title_w = w, g_title_h = h;
    g_title_is_hd = -1;
    OptionsHexTitleFrame();
}

// Per frame: the title follows "Fuente HD" (and the texture packs). Both versions stay loaded, the
// plain one in slot 1 and the HD one in slot 9, and gxcore is told which to draw: switching "Fuente
// HD" with the Options screen up needs no new texels (gxcore reads them while it draws). The slots
// are refilled only for another language, while the Options screen is not drawn (a language
// change reloads it).
void OptionsHexTitleFrame() {
    if (g_title.empty())
        return;
    int lang = std::clamp(g_game_language >= 0 ? g_game_language : g_settings.language, 0, 4);
    if (lang != 0 && g_lang_title[lang].empty() &&
        !MenuTitleWordCached(lang, "title", kTitleText[lang], g_lang_title[lang], g_lang_title_w[lang],
                             g_lang_title_h[lang]))
        lang = 0;  // no title font on this disc: the English title
    const bool visible = gxc::g_opt_alive_frame != 0u && gxc::g_hud_frame - gxc::g_opt_alive_frame <= 3u;
    if ((lang != g_title_lang || g_title_is_hd < 0) && !(g_title_is_hd >= 0 && visible)) {
        g_title_lang = lang;
        if (lang != 0) {
            // drawn at the plain title's height, whatever the word's resolution
            gxc::set_opt_texture_scaled(1, g_lang_title_w[lang], g_lang_title_h[lang], g_lang_title[lang].data(),
                                        float(g_lang_title_h[lang]) / float(g_title_h));
            g_title_is_hd = LangTitleHd(lang);
            if (g_title_is_hd)
                gxc::set_opt_texture_scaled(9, g_lang_title_hw[lang], g_lang_title_hh[lang],
                                            g_lang_title_hd[lang].data(),
                                            float(g_lang_title_hh[lang]) / float(g_title_h));
        } else {
            gxc::set_opt_texture(1, g_title_w, g_title_h, g_title.data());
            g_title_is_hd = !g_title_hd.empty();
            if (g_title_is_hd)
                gxc::set_opt_texture_scaled(9, g_title_hw, g_title_hh, g_title_hd.data(),
                                            float(g_title_hw) / float(g_title_w));
        }
    }
    const bool hd_on = g_settings.hd_font || ModsTexturePacksLoaded() > 0;
    gxc::g_opt_title_slot = hd_on && g_title_is_hd > 0 ? 9u : 1u;
}
}  // namespace sh

// fn_1_BF80: Options screen selection, 3+3 grid with the PC hexagon (upper right).
void hle_fn_1_BF80(PPCContext& ctx, uint8_t* base) {
    const uint32_t lr = ctx.lr;
    const uint32_t obj = ctx.r[3];
    GuestFrame frame(ctx);
    // Sounds of the PC options menu open over this screen, played by the game (cursor, decide, back).
    if (const uint32_t snd = aurora_pcmenu_take_sounds()) {
        if (snd & 1u)
            PlaySe(ctx, base, kSeCursor);
        if (snd & 2u)
            PlaySe(ctx, base, kSeDecide);
        if (snd & 4u)
            PlaySe(ctx, base, kSeBack);
    }
    gxc::g_opt_alive_frame = gxc::g_hud_frame != 0 ? gxc::g_hud_frame : 1;
    ctx.r[3] = obj;
    sub_800A8120(ctx, base);
    const uint32_t grid = obj + 0x2CCu;
    const uint32_t cell = sh::Read32(grid + 0x84u);
    if (!g_pc) {
        // Upper right of the 3+3 grid: right from Rumble, up from Movie.
        const bool fromRumble = cell == 1 && PadDir(ctx, base, kRight);
        const bool fromMovie = cell == 4 && PadDir(ctx, base, kUp);
        if (fromRumble || fromMovie) {
            g_pc = true;
            if (fromMovie) {
                sh::Write32(grid + 0x84u, 1);
                SetOption(ctx, base, obj, 1);  // the game's cursor waits on Rumble
            } else {
                PlaySe(ctx, base, kSeCursor);
            }
        } else {
            ctx.r[3] = grid, ctx.r[4] = 2, ctx.r[5] = 3, ctx.r[6] = 0xFFFFFFFFu;
            sub_90011B94(ctx, base);
            const int32_t id = (int32_t)ctx.r[3];
            if (id != -1 && (uint32_t)id != sh::Read32(obj + 0x94u))
                SetOption(ctx, base, obj, (uint32_t)id);
        }
    } else if (PadDir(ctx, base, kLeft)) {
        g_pc = false;  // back to Rumble
        PlaySe(ctx, base, kSeCursor);
    } else if (PadDir(ctx, base, kDown)) {
        g_pc = false;  // down-left: Movie
        sh::Write32(grid + 0x84u, 4);
        SetOption(ctx, base, obj, 4);
    }
    gxc::g_opt_pc_selected = g_pc;

    const Button button = PadButton(ctx, base);
    const uint32_t id = sh::Read32(obj + 0x94u);
    if (button == kBack) {
        g_pc = false;
        gxc::g_opt_pc_selected = false;
        Back(ctx, base, obj);
    } else if (button == kDecide) {
        PlaySe(ctx, base, kSeDecide);
        if (g_pc) {
            aurora_pcmenu_request_open();
        } else if (id == 0 || id == 1 || id == 3) {
            sh::Write32(obj + 0x2Cu, 1);
            sh::Write32(obj + 0x60u, id + 7);
            sh::Write32(obj + 0x6Cu, 1);
            ctx.r[3] = obj + 0x64u, ctx.r[4] = g_rel_sec[1][5] + 0xF70u + id * 8u;
            sub_90007C10(ctx, base);
        } else if (id == 2) {
            sh::Write32(obj + 0x2Cu, 1);
            sh::Write32(obj + 0x60u, 2);
            sh::Write32(obj + 0x64u, 0x22);
            sh::Write32(obj + 0x68u, 0x23);
            sh::Write32(obj + 0x44u, 8);
        } else if (id == 4) {
            sh::Write32(obj + 0x2Cu, 1);
            sh::Write32(obj + 0x60u, 0xB);
            sh::Write32(obj + 0x64u, 0x22);
            sh::Write32(obj + 0x68u, 0x23);
        } else if (id == 5) {
            Back(ctx, base, obj);
        }
    } else if (button == kHelp && !g_pc) {
        ctx.r[3] = obj, ctx.r[4] = sh::Read32(g_rel_sec[1][5] + 0x1018u + id * 4u);
        sub_800A8174(ctx, base);
    }
    ctx.lr = lr;
}

namespace sh {
// Game language (settings block +0x13, game order 0 jp 1 en 2 fr 3 es 4 de 5 it 6 ko): ini language
// forced every frame; a change in the game's own Options is taken and saved. A change in the PC
// menu goes the way of the game's Options: SetModeSwitch, texts reloaded at the next screen and
// the menu screen on show reloaded once the PC menu closes.
// Notas: docs/notas_codigo.md#options_hex-game-language
int g_game_language = -1;
int g_lang_txd = -1;

namespace {
constexpr uint32_t kHost = 0x80303EC8u;  // EasySelect: the menu screens' host

// Settings block +0x13 through MODESWITCH::SetModeSwitch, as the game's Options: it also loads
// the language's texture dictionary kept in the DOL (fn_8011273C).
void SetLanguageByte(PPCContext& ctx, uint8_t* base, uint32_t ms, uint8_t lang) {
    const PPCContext saved = ctx;  // called from a hook: the guest's registers stay as they were
    ctx.r[1] = saved.r[1] - 0x40u;
    Write32(ctx.r[1], saved.r[1]);
    ctx.r[3] = ms, ctx.r[4] = 0x13u, ctx.r[5] = lang;
    ::sub_8001F4E8(ctx, base);
    ctx = saved;
}

// A REL function called from the frame hook (the guest's registers stay as they were).
void CallRel(PPCContext& ctx, uint8_t* base, void (*fn)(PPCContext&, uint8_t*), uint32_t r3, uint32_t r4) {
    const PPCContext saved = ctx;
    ctx.r[1] = saved.r[1] - 0x40u;
    Write32(ctx.r[1], saved.r[1]);
    ctx.r[3] = r3, ctx.r[4] = r4;
    fn(ctx, base);
    ctx = saved;
}

// The menu screen on show reloaded (its .one is per language), as the game's Options do after
// choosing a language: the screen leaves to itself (+0x48 0, +0x44 its id, mode 2) and the host
// loads it again. Only from the modes that wait for the player (the pad is neutral under the PC
// menu); the cursor / page / submenu is put back on the new object. Not: progressive scan (2),
// game files (3/8: the memory card is checked again), PAL (12), CG player (13), and any
// transition, window or a choice already made (those show the new language from the next screen).
// Notas: docs/notas_codigo.md#options_hex-game-language
struct ScreenReload {
    int phase = 0;  // 0 none, 1 reloading
    int step = 0;
    uint32_t id = 0, mode = 0, wait = 0;
    uint32_t v[6] = {};  // what the screen had (per id)
    bool music = false;
};

// BGM on (sound manager *(r13-0x773C) +0x29; sub_800CC280 clears it): logged around a reload.
bool BgmOn() {
    const uint32_t snd = Read32(0x8042B624u);
    return IsGuestRam(snd, 0x30u) && ppc_ld8(g_base, snd + 0x29u) != 0;
}

// The menus' texts (Text<lang>.utx) and Omochao hints in the new language now. The game's Options
// set host flag 0x10 instead (sub_800A9224), but that path also stops the music at the next
// screen (sub_800CC280, with the sound banks) and the screen's Load starts it from the top: only
// its text part is done here (sub_800CE010 / OnLangChange, sub_80110C18 / sub_80110C38), between
// hints, and host+0x5C is told (the game files' dtor compares it with the byte).
constexpr uint32_t kMessage = 0x8042C478u, kUtxUsers = 0x8042C768u, kUtxPtr = 0x8042C76Cu, kUtxTable = 0x8042C770u;
struct OldTexts {
    uint32_t screen, gen, message, utx, utx_table;
};
std::vector<OldTexts> g_old_texts;
// Bumped when a screen reload brings the new object up: the reloaded screen often gets the old
// one's address back, so the address alone never showed the old one gone (the texts piled up,
// ~300 KB a change, until the heap ran out: Options without its hexagons, then a crash).
uint32_t g_screen_gen = 0;
uint32_t ActiveScreen();

// Frees the texts a language change replaced once the screen alive then is gone (the game's own
// free functions, with the old ones put back in the globals for the call).
void FreeOldTexts(PPCContext& ctx, uint8_t* base) {
    for (size_t i = 0; i < g_old_texts.size();) {
        const OldTexts o = g_old_texts[i];
        if (ActiveScreen() == o.screen && g_screen_gen == o.gen) {
            ++i;
            continue;
        }
        if (o.message != 0u) {
            const uint32_t cur = Read32(kMessage);
            Write32(kMessage, o.message);
            CallRel(ctx, base, sub_800CE010, 0u, 0u);
            Write32(kMessage, cur);
        }
        if (o.utx != 0u) {
            const uint32_t users = Read32(kUtxUsers), ptr = Read32(kUtxPtr), table = Read32(kUtxTable);
            Write32(kUtxUsers, 1u);
            Write32(kUtxPtr, o.utx);
            Write32(kUtxTable, o.utx_table);
            CallRel(ctx, base, sub_8012ECE0, 0u, 0u);
            Write32(kUtxUsers, users);
            Write32(kUtxPtr, ptr);
            Write32(kUtxTable, table);
        }
        g_old_texts.erase(g_old_texts.begin() + std::ptrdiff_t(i));
        Log("idioma: textos antiguos liberados");
    }
}

bool ReloadMenuTexts(PPCContext& ctx, uint8_t* base, uint32_t ms) {
    const uint32_t task = Read32(0x8042C610u);
    if (IsGuestRam(task, 0x84u) && (Read32(task + 0x2Cu) != 0u || Read32(task + 0x58u) != 0xFFFFFFFFu))
        return false;  // a hint is on: later
    // The old MESSAGE (r13-0x68E8) and Text<lang>.utx (r13-0x65F4, its string table r13-0x65F0,
    // users r13-0x65F8) stay alive until the screen that may hold them is gone (FreeOldTexts): the
    // host frees them only between screens, and freeing them under a live screen corrupted the heap
    // (crash in the next screen's malloc). The new ones are loaded beside them.
    // MESSAGE is the font: OnLangChange builds the one western font (a_euascii) for every PC
    // language (1..5) only when there is none, so it stays; only Japanese / Korean ones change it.
    OldTexts old{ActiveScreen(), g_screen_gen, Read32(kMessage), Read32(kUtxPtr), Read32(kUtxTable)};
    if (const uint8_t lang = ppc_ld8(g_base, ms + 0x13u); lang >= 1u && lang <= 5u)
        old.message = 0u;
    else
        Write32(kMessage, 0u);
    CallRel(ctx, base, sub_800CE0CC, 0u, 0u);
    if (const uint32_t users = Read32(kUtxUsers); users != 0u && old.utx != 0u) {
        Write32(kUtxUsers, 0u);
        CallRel(ctx, base, sub_8012ED38, 0u, 0u);
        Write32(kUtxUsers, users);
    } else {
        old.utx = 0u;
    }
    if (old.message != 0u || old.utx != 0u)
        g_old_texts.push_back(old);
    if (IsGuestRam(task, 0x84u)) {
        CallRel(ctx, base, sub_80110C18, 0u, 0u);
        CallRel(ctx, base, sub_80110C38, 0u, 0u);
    }
    Write32(kHost + 0x5Cu, uint32_t(int32_t(int8_t(ppc_ld8(g_base, ms + 0x13u)))));
    Log("idioma: textos y pistas del menú recargados");
    return true;
}

uint32_t ActiveScreen() {
    const uint32_t box = Read32(kHost + 0x28u);
    return IsGuestRam(box, 0x18u) ? Read32(box + 0x14u) : 0u;
}

// Whether screen `id` in `mode` can be reloaded now; keeps what it needs to come back to.
bool Reloadable(uint32_t id, uint32_t mode, uint32_t obj, uint32_t v[6]) {
    switch (id) {
    // Not the title (1) nor the Audio room (9): their own Release / dtor stop the music and their
    // Load / ctor start it again from the top.
    case 4:  // main menu 5, 1P 6, EXTRA 8: the item
        if (mode != 5u && mode != 6u && mode != 8u)
            return false;
        v[0] = Read32(obj + (mode == 5u ? 0x90u : mode == 6u ? 0x80u : 0x88u));
        return true;
    case 5:  // Story: team page 6 (or a stage of it, 7); Last Story (page 4) is left
        v[0] = Read32(obj + 0x10Cu);
        return (mode == 6u || mode == 7u) && v[0] < 4u;
    case 6:  // Challenge: stage and team (5) or mission (6)
        v[0] = Read32(obj + 0x224u), v[1] = Read32(obj + 0x228u);
        return (mode == 5u || mode == 6u) && v[0] < 22u && v[1] < 4u;
    case 7:  // Options: the hexagons (the game's own reload goes back to Audio too)
        return mode == 6u;
    case 10:  // CG theatre list
        v[0] = Read32(obj + 0x80u);
        return mode == 6u && v[0] < 6u;
    case 11:  // 2P: category 5, teams 6 while not both ready; not the stage choice (8)
        v[0] = Read32(obj + 0x228u);
        v[1] = Read32(obj + 0x234u), v[2] = Read32(obj + 0x238u);
        v[3] = Read32(obj + 0x394u), v[4] = Read32(obj + 0x398u);
        return mode == 5u || (mode == 6u && Read32(obj + 0x35Cu) == 0u && v[1] < 4u && v[2] < 4u);
    default:
        return false;
    }
}

// The screen on show waits for the player (what Reloadable takes, and the title / Audio room ones).
bool ScreenIdle() {
    const uint32_t obj = ActiveScreen();
    if (Read32(kHost + 4u) != 4u || !IsGuestRam(obj, 0x400u))
        return false;
    const uint32_t id = Read32(kHost + 0xCu), mode = Read32(obj + 0x28u);
    if (Read32(obj + 0x2Cu) != mode)
        return false;
    uint32_t v[6];
    return Reloadable(id, mode, obj, v) || (id == 1u && mode == 6u && Read32(obj + 0x80u) == 0u) ||
           (id == 9u && (mode == 5u || mode == 7u || mode == 8u));
}

// The new object: the cursor back. Returns true when done.
bool Restore(PPCContext& ctx, uint8_t* base, ScreenReload& r, uint32_t obj) {
    const uint32_t m = Read32(obj + 0x28u), want = Read32(obj + 0x2Cu);
    switch (r.id) {
    case 4:  // before its first SetMode places the cursor
        if (m == 1u)
            Write32(obj + (r.mode == 5u ? 0x90u : r.mode == 6u ? 0x80u : 0x88u), r.v[0]);
        return true;
    case 5:  // before SetMode(6): the page (fn_1_7854) and its selector
        if (m == 0u || m == 5u || m == 1u) {
            CallRel(ctx, base, sub_90007940, obj, r.v[0]);
            CallRel(ctx, base, sub_90011ACC, obj + 0x80u, r.v[0]);
        }
        return true;
    case 7:  // the new screen starts on Audio (like the game's own reload): the PC hexagon too
        g_pc = false;
        gxc::g_opt_pc_selected = false;
        return true;
    case 6:  // once on the stage list (5): stage, team and the frame of that stage
        if (m != 5u || want != 5u)
            return false;
        CallRel(ctx, base, sub_90011ACC, obj + 0x80u, r.v[0]);
        CallRel(ctx, base, sub_90009CC0, obj, r.v[0]);
        CallRel(ctx, base, sub_90011ACC, obj + 0x10Cu, r.v[1]);
        CallRel(ctx, base, sub_90009CE4, obj, r.v[1]);
        if (const uint32_t anim = Read32(obj + 0x38u); IsGuestRam(anim, 0x10u)) {
            const uint32_t keys = Read32(anim + 8u);
            if (IsGuestRam(keys + (r.v[0] + 1u) * 8u, 8u))
                Write32(obj + 0x34u, Read32(keys + (r.v[0] + 1u) * 8u + 4u));
        }
        return true;
    case 10:
        if (m == 0u || m == 5u) {
            Write32(obj + 0x80u, r.v[0]);
            CallRel(ctx, base, sub_90011ACC, obj + 0x84u, r.v[0]);
        }
        return true;
    case 11:
        if (r.step == 0) {  // before its first SetMode(5): the category
            Write32(obj + 0x228u, r.v[0]);
            r.step = 1;
            return r.mode == 5u;
        }
        if (r.step == 1) {  // on the categories: into the teams, as A does
            if (m != 5u || want != 5u)
                return false;
            const uint32_t seg = g_rel_sec[1][5] + 0x15F4u + r.v[0] * 8u;
            Write32(obj + 0x64u, Read32(seg)), Write32(obj + 0x68u, Read32(seg + 4u));
            Write32(obj + 0x60u, 7u);
            Write32(obj + 0x2Cu, 1u);
            r.step = 2;
            return false;
        }
        if (m != 6u)  // on the teams: both players' teams (and ready) back
            return false;
        for (uint32_t j = 0; j < 2u; ++j) {
            Write32(obj + 0x234u + j * 4u, r.v[1 + j]);
            CallRel(ctx, base, sub_90011ACC, obj + 0x23Cu + j * 0x8Cu, r.v[1 + j]);
            CallRel(ctx, base, sub_9000F478, obj, j);
            if (r.v[3 + j] == 1u) {
                Write32(obj + 0x394u + j * 4u, 1u);
                CallRel(ctx, base, sub_9000F204, obj, j);
            }
        }
        return true;
    default:
        return true;
    }
}

// The game heap's free list (head 0x8042C0AC, block +4 next free, +0x10 size): free total and
// biggest block, logged after a reload.
void HeapFree(uint32_t& total_kb, uint32_t& big_kb) {
    uint64_t total = 0;
    uint32_t big = 0, b = Read32(0x8042C0ACu);
    for (int n = 0; n < 100000 && IsGuestRam(b, 0x20u); ++n, b = Read32(b + 4u)) {
        const uint32_t size = Read32(b + 0x10u);
        total += size;
        big = std::max(big, size);
    }
    total_kb = uint32_t(total >> 10), big_kb = big >> 10;
}

void StepScreenReload(PPCContext& ctx, uint8_t* base, ScreenReload& r, bool want) {
    const uint32_t state = Read32(kHost + 4u);
    const uint32_t obj = ActiveScreen();
    if (r.phase == 0) {
        if (!want || state != 4u || !IsGuestRam(obj, 0x400u))
            return;
        const uint32_t id = Read32(kHost + 0xCu), mode = Read32(obj + 0x28u);
        if (Read32(obj + 0x2Cu) != mode || !Reloadable(id, mode, obj, r.v))
            return;
        r.id = id, r.mode = mode, r.phase = 1, r.step = 0, r.wait = 0;
        // Its dtor makes host+0x0C the previous id (host+0x10), which only ADV_MAINMENU's ctor
        // reads: 5 → 1P, 10 → EXTRA, its own 4 → main.
        if (id == 4u && mode != 5u)
            Write32(kHost + 0xCu, mode == 6u ? 5u : 10u);
        Write32(obj + 0x48u, 0u);
        Write32(obj + 0x44u, id);
        Write32(obj + 0x2Cu, 2u);  // leave: the host loads the screen again
        r.music = BgmOn();
        Log("idioma: pantalla %u recargada (modo %u)", id, mode);
        return;
    }
    if (++r.wait > 900u) {
        r.phase = 0;  // left another way: nothing more to do
        return;
    }
    // The new one: the old one asked for mode 2 (and is in it by now); the ctor starts in 0 or 1.
    if (state != 4u || !IsGuestRam(obj, 0x400u) || Read32(obj + 0x2Cu) == 2u || Read32(obj + 0x28u) == 2u)
        return;
    if (Restore(ctx, base, r, obj)) {
        r.phase = 0;
        ++g_screen_gen;  // the old object is gone: its texts can go (FreeOldTexts)
        uint32_t free_kb = 0, big_kb = 0;
        HeapFree(free_kb, big_kb);
        Log("idioma: pantalla %u de nuevo, música %s -> %s, heap libre %u KB (mayor %u KB)", r.id,
            r.music ? "sonando" : "parada", BgmOn() ? "sonando" : "parada", free_kb, big_kb);
    }
}
}  // namespace

namespace {
bool g_lang_stage_seen = false;
// The PC menu's backdrop taken again once what is under it settled and its HD words are in, so
// closing the menu shows what it already showed.
void RetakeBackdrop(uint32_t& at, bool busy) {
    if (at == 0 || busy || gxc::g_hud_frame - at < 40u || (MenuWordsActive() && !MenuWordsReady()))
        return;
    at = 0;
    if (aurora_pcmenu_is_open())
        aurora_pcmenu_retake_backdrop();
}
}  // namespace

void SyncGameLanguage(PPCContext& ctx, uint8_t* base) {
    static const uint8_t kToGame[5] = {1, 4, 2, 3, 5};  // ours: 0 en, 1 de, 2 fr, 3 es, 4 it
    static int session = -1;
    static int seen = -1;
    static bool texts = false, screen = false;  // a PC menu change still to show in the menus
    static uint32_t changed_at = 0, retake_at = 0;
    static ScreenReload reload;
    bool changed = false;
    // SH_LANG_CYCLE="first:every:count" (automated tests): from HUD frame <first>, the next PC
    // language every <every> frames, <count> times, as the PC menu does.
    static int cycle_first = -1, cycle_every = 0, cycle_left = 0;
    if (cycle_first == -1) {
        cycle_first = -2;
        if (const char* e = std::getenv("SH_LANG_CYCLE"))
            if (std::sscanf(e, "%d:%d:%d", &cycle_first, &cycle_every, &cycle_left) != 3)
                cycle_first = -2;
    }
    if (cycle_first >= 0 && cycle_left > 0 && cycle_every > 0 && (int)gxc::g_hud_frame >= cycle_first) {
        g_settings.language = (std::clamp(g_settings.language, 0, 4) + 1) % 5;
        cycle_first = (int)gxc::g_hud_frame + cycle_every;
        --cycle_left;
    }
    if (session >= 0 && session != std::clamp(g_settings.language, 0, 4))
        changed = true;
    if (session < 0 || changed)
        session = std::clamp(g_settings.language, 0, 4);
    const uint32_t p = Read32(0x8042C180u);
    const uint32_t mode = IsGuestRam(p, 0x40u) ? Read32(p + 0x38u) : 0u;
    // In a stage: the language its HUD / pause art shows (stage_language.cpp), which the HD words
    // and the pause's Options word follow.
    if (mode != 2u || g_game_language < 0)
        g_game_language = session;
    if (!IsGuestRam(p, 0x40u))
        return;
    const bool menus = (mode == 0u || mode == 1u || mode == 4u) && g_rel_sec[1][2] != 0u &&
                       Read32(kHost + 4u) == 4u;
    const uint8_t cur = ppc_ld8(g_base, p + 0x13u);
    const uint8_t want = kToGame[session];
    if (cur != want) {
        const bool options = gxc::g_opt_alive_frame != 0 && gxc::g_hud_frame - gxc::g_opt_alive_frame < 60u * 30u;
        if (options && seen >= 0 && cur != seen) {
            for (int i = 0; i < 5; ++i)
                if (kToGame[i] == cur) {
                    session = i;
                    g_game_language = i;
                    g_settings.language = i;
                    SettingsSave();
                    seen = cur;
                    Log("idioma: cambiado en Opciones del juego (%d), guardado en el ini", i);
                    return;
                }
        }
        ppc_st8(g_base, p + 0x13u, want);
    }
    seen = want;
    if (menus && g_lang_txd != want)
        SetLanguageByte(ctx, base, p, want);
    if (changed) {
        texts = screen = true;
        changed_at = gxc::g_hud_frame;
        if (!menus) {  // in a stage: its texts now (the menus reload theirs with the screen)
            const PPCContext saved = ctx;
            ctx.r[1] = saved.r[1] - 0x40u;
            Write32(ctx.r[1], saved.r[1]);
            ::sub_800CE0CC(ctx, base);  // OnLangChange: the game reloads its texts for the language byte
            ctx = saved;  // the menus' Text<lang>.utx and the rest on their next idle screen (texts)
        }
        Log("idioma: cambiado en el menú PC (%d)", session);
    }
    if (mode == 2u) {  // a stage: its HUD art swapped and its hints reloaded once ready
        const int shown = StageLanguageFrame(ctx, base, session, true, changed);
        if (shown != g_game_language) {
            g_game_language = shown;
            retake_at = gxc::g_hud_frame;  // the PC menu's backdrop again once the HD words are in
        }
    } else if (g_lang_stage_seen) {
        StageLanguageFrame(ctx, base, session, false, false);
    }
    g_lang_stage_seen = mode == 2u;
    if (!g_old_texts.empty() && reload.phase == 0)
        FreeOldTexts(ctx, base);
    if (!menus && reload.phase == 0) {  // a screen being loaded or a stage: what comes next is in the new language
        screen = false;
        if (mode == 2u)
            RetakeBackdrop(retake_at, false);
        return;
    }
    if (texts && menus && ScreenIdle() && ReloadMenuTexts(ctx, base, p))
        texts = false;  // on a screen waiting for the player (no window holds them)
    // With the PC menu still up (its backdrop hides the game), once the choice has rested a moment.
    const bool go = screen && gxc::g_hud_frame - changed_at >= 15u;
    const int before = reload.phase;
    StepScreenReload(ctx, base, reload, go);
    if (before == 0 && reload.phase != 0)
        screen = false;
    if (before != 0 && reload.phase == 0)
        retake_at = gxc::g_hud_frame;
    RetakeBackdrop(retake_at, reload.phase != 0 || screen);
}
}  // namespace sh
