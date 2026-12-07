// Controller button icons: the game's GameCube button art (identified by texture content hash)
// can be swapped for Xbox- or PlayStation-style prompts. Icons are drawn procedurally here (plain
// circles, letters and geometric symbols) at 4x the texture size, so they stay sharp.
//
// The pad mapping is positional (aurora pad.cpp): south = A, west = B, east = X, north = Y. A prompt
// for a GameCube button therefore shows the face button the player actually presses.
//
// Windows draws with GDI+ (Segoe UI letters); Linux with a small anti-aliased rasterizer here
// (signed distances per pixel) and Liberation Sans Bold from SonicHeroes.pak through ImGui's
// stb_truetype (compiled static in this file, as hd_font.cpp does).
#include "runtime.h"

#ifdef _WIN32
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#else
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "imstb_truetype.h"  // ImGui's stb_truetype (static here: no clash with imgui_draw.cpp's)
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#endif

#include <dolphin/pad.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <type_traits>
#include <vector>

namespace gxruntime::gxcore {
using TextureReplaceFn = bool (*)(std::uint64_t, std::uint32_t, std::uint32_t, const std::uint8_t*,
                                  std::vector<std::uint8_t>&, std::uint32_t&, std::uint32_t&);
extern TextureReplaceFn g_texture_replace;
extern unsigned g_texture_replace_generation;
using TextureDrawScaleFn = float (*)(std::uint64_t, float*);
extern TextureDrawScaleFn g_texture_draw_scale;
}  // namespace gxruntime::gxcore

namespace sh {
namespace {

#ifdef _WIN32
using namespace Gdiplus;
#endif

enum class Face { South, East, West, North, RightShoulder };  // physical button (GC Z = RB / R1)
enum class Kind { Full, Overlay };             // whole texture / paint over the light glyph area

struct Slot {
    uint64_t hash;
    Face face;
    Kind kind;
};

// GameCube button art seen in the game: XXH3 of the texels only (palettes vary between runs).
const Slot kSlots[] = {
    {0xcb8650ce2252de5bull, Face::West, Kind::Full},      // B: red round prompt (32x32)
    {0x6dcc6e71ce1bbb46ull, Face::North, Kind::Full},     // Y: team switch, gameplay HUD (16x32)
    {0x3cb280f903c2d007ull, Face::East, Kind::Full},      // X: team switch, gameplay HUD (16x32)
    {0x1dbc624c4f4a5ddcull, Face::North, Kind::Overlay},  // Y inside the menu capsule (61x38)
    {0x21a880eda0fe8354ull, Face::RightShoulder, Kind::Full},  // Z: Team Blast prompt (32x16)
};

// Behind the Team Blast prompt the game flashes two pills of the Z button's shape (32x16): a white
// glow and a dark shadow. They take the silhouette of the shoulder art in use instead.
const uint64_t kShoulderBacks[] = {0x3b7e3de870fe60f2ull, 0x6af5870b36c742a3ull};
constexpr uint64_t kShoulderHash = 0x21a880eda0fe8354ull;

int g_style = 0;  // resolved: 1 GameCube, 2 Xbox, 3 PlayStation
#ifdef _WIN32
ULONG_PTR g_gdiplus = 0;
#else
bool g_hooked = false;
#endif
std::mutex g_draw_mutex;

int ResolveStyle(int setting) {
    if (setting != 0)
        return setting;
    switch (PADGetControllerTypeForIndex(0)) {
    case PAD_TYPE_XBOX360:
    case PAD_TYPE_XBOXONE:
    case PAD_TYPE_STANDARD:
        return 2;
    case PAD_TYPE_PS3:
    case PAD_TYPE_PS4:
    case PAD_TYPE_PS5:
        return 3;
    case PAD_TYPE_UNKNOWN: {
        // No known pad yet: the controller RecompLauncher saw (RECOMPLAUNCHER_PAD), else GameCube.
        static const int launcher_pad = [] {
            const char* p = std::getenv("RECOMPLAUNCHER_PAD");
            if (p == nullptr)
                return 1;
            return std::strcmp(p, "xbox") == 0 ? 2 : std::strcmp(p, "playstation") == 0 ? 3 : 1;
        }();
        return launcher_pad;
    }
    default:
        return 1;
    }
}

uint32_t FaceColor(int style, Face f) {
    if (style == 2) {
        switch (f) {
        case Face::South: return 0x5BD84F;  // A green
        case Face::East: return 0xF0473F;   // B red
        case Face::West: return 0x3D8FF0;   // X blue
        case Face::North: return 0xF5C21B;  // Y yellow
        }
    }
    switch (f) {
    case Face::South: return 0x8EB4FF;  // cross
    case Face::East: return 0xFF6464;   // circle
    case Face::West: return 0xF08AD6;   // square
    case Face::North: return 0x46D6A0;  // triangle
    }
    return 0xFFFFFF;
}

#ifdef _WIN32
Color Argb(uint32_t rgb, int a = 255) {
    return Color((BYTE)a, (BYTE)(rgb >> 16), (BYTE)(rgb >> 8), (BYTE)rgb);
}

using Gfx = Graphics;

// One round button of diameter d centred at (cx, cy).
void DrawButton(Graphics& g, float cx, float cy, float d, int style, Face face) {
    const float r = d / 2.f;
    // Drop shadow, body, rim.
    SolidBrush shadow(Argb(0x000000, 90));
    g.FillEllipse(&shadow, cx - r + d * 0.03f, cy - r + d * 0.06f, d, d);
    GraphicsPath body;
    body.AddEllipse(cx - r, cy - r, d, d);
    PathGradientBrush shade(&body);
    shade.SetCenterPoint(PointF(cx - r * 0.3f, cy - r * 0.4f));
    shade.SetCenterColor(Argb(0x4A505A));
    Color edge = Argb(0x15171B);
    INT n = 1;
    shade.SetSurroundColors(&edge, &n);
    g.FillPath(&shade, &body);
    Pen rim(Argb(0x0A0B0D), d * 0.05f);
    g.DrawEllipse(&rim, cx - r + d * 0.025f, cy - r + d * 0.025f, d * 0.95f, d * 0.95f);

    const Color c = Argb(FaceColor(style, face));
    if (style == 2) {
        static const wchar_t* kLetters[] = {L"A", L"B", L"X", L"Y"};
        FontFamily family(L"Segoe UI");
        Font font(&family, d * 0.62f, FontStyleBold, UnitPixel);
        StringFormat fmt;
        fmt.SetAlignment(StringAlignmentCenter);
        fmt.SetLineAlignment(StringAlignmentCenter);
        SolidBrush brush(c);
        g.DrawString(kLetters[(int)face], 1, &font, RectF(cx - r, cy - r + d * 0.02f, d, d), &fmt, &brush);
        return;
    }
    const float s = d * 0.27f;  // symbol half-size
    Pen pen(c, d * 0.085f);
    pen.SetLineJoin(LineJoinRound);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    switch (face) {
    case Face::South:
        g.DrawLine(&pen, cx - s, cy - s, cx + s, cy + s);
        g.DrawLine(&pen, cx - s, cy + s, cx + s, cy - s);
        break;
    case Face::East:
        g.DrawEllipse(&pen, cx - s, cy - s, 2 * s, 2 * s);
        break;
    case Face::West:
        g.DrawRectangle(&pen, cx - s * 0.9f, cy - s * 0.9f, 1.8f * s, 1.8f * s);
        break;
    case Face::North: {
        const PointF tri[3] = {{cx, cy - s * 1.05f}, {cx + s * 1.1f, cy + s * 0.75f}, {cx - s * 1.1f, cy + s * 0.75f}};
        g.DrawPolygon(&pen, tri, 3);
        break;
    }
    }
}

// Shoulder button (GameCube Z -> RB / R1): dark capsule with its label, filling w x h.
void DrawShoulder(Graphics& g, float w, float h, int style) {
    const float m = h * 0.06f, x = m, y = m, cw = w - 2 * m, ch = h - 2 * m, r = ch / 2.f;
    GraphicsPath body;
    body.AddArc(x, y, 2 * r, ch, 90.f, 180.f);
    body.AddArc(x + cw - 2 * r, y, 2 * r, ch, 270.f, 180.f);
    body.CloseFigure();
    SolidBrush shadow(Argb(0x000000, 90));
    {
        Matrix off;
        off.Translate(w * 0.01f, h * 0.05f);
        GraphicsPath sh;
        sh.AddPath(&body, FALSE);
        sh.Transform(&off);
        g.FillPath(&shadow, &sh);
    }
    LinearGradientBrush shade(PointF(0, y), PointF(0, y + ch), Argb(0x4A505A), Argb(0x15171B));
    g.FillPath(&shade, &body);
    Pen rim(Argb(0x0A0B0D), h * 0.05f);
    g.DrawPath(&rim, &body);
    FontFamily family(L"Segoe UI");
    Font font(&family, ch * 0.62f, FontStyleBold, UnitPixel);
    StringFormat fmt;
    fmt.SetAlignment(StringAlignmentCenter);
    fmt.SetLineAlignment(StringAlignmentCenter);
    SolidBrush brush(Argb(0xF2F2F2));
    const wchar_t* label = style == 2 ? L"RB" : L"R1";
    g.DrawString(label, 2, &font, RectF(x, y + ch * 0.02f, cw, ch), &fmt, &brush);
}

// Renders into a 32-bit ARGB bitmap and copies out as RGBA8.
template <typename Fn>
std::vector<uint8_t> Render(uint32_t w, uint32_t h, const uint8_t* background_rgba, Fn&& draw) {
    Bitmap bmp((INT)w, (INT)h, PixelFormat32bppARGB);
    {
        Graphics g(&bmp);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.Clear(Color(0, 0, 0, 0));
        if (background_rgba != nullptr) {
            BitmapData bd;
            Rect all(0, 0, (INT)w, (INT)h);
            Bitmap bg((INT)w, (INT)h, PixelFormat32bppARGB);
            bg.LockBits(&all, ImageLockModeWrite, PixelFormat32bppARGB, &bd);
            for (uint32_t y = 0; y < h; y++) {
                auto* row = (uint8_t*)bd.Scan0 + y * bd.Stride;
                for (uint32_t x = 0; x < w; x++) {
                    const uint8_t* s = background_rgba + (size_t(y) * w + x) * 4;
                    row[x * 4 + 0] = s[2];
                    row[x * 4 + 1] = s[1];
                    row[x * 4 + 2] = s[0];
                    row[x * 4 + 3] = s[3];
                }
            }
            bg.UnlockBits(&bd);
            g.DrawImage(&bg, 0, 0, (INT)w, (INT)h);
        }
        draw(g);
    }
    std::vector<uint8_t> out(size_t(w) * h * 4);
    BitmapData bd;
    Rect all(0, 0, (INT)w, (INT)h);
    bmp.LockBits(&all, ImageLockModeRead, PixelFormat32bppARGB, &bd);
    for (uint32_t y = 0; y < h; y++) {
        const auto* row = (const uint8_t*)bd.Scan0 + y * bd.Stride;
        for (uint32_t x = 0; x < w; x++) {
            uint8_t* d = out.data() + (size_t(y) * w + x) * 4;
            d[0] = row[x * 4 + 2];
            d[1] = row[x * 4 + 1];
            d[2] = row[x * 4 + 0];
            d[3] = row[x * 4 + 3];
        }
    }
    bmp.UnlockBits(&bd);
    return out;
}
#else
// Linux: the same drawing on a float canvas. Shapes are signed distances (pixels, negative inside)
// sampled at pixel centres (GDI+ PixelOffsetModeHalf) with a one-pixel anti-aliased edge; pens are
// centred on the outline with round joins and caps, as the GDI+ pens above.
struct Rgba {
    float r, g, b, a;  // straight colour, 0..1
};

Rgba Argb(uint32_t rgb, int a = 255) {
    return {((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, a / 255.f};
}

Rgba Mix(const Rgba& a, const Rgba& b, float t) {
    return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

float SegDist(float px, float py, float ax, float ay, float bx, float by) {
    const float vx = bx - ax, vy = by - ay, wx = px - ax, wy = py - ay;
    const float l = vx * vx + vy * vy;
    const float t = l > 0.f ? std::clamp((wx * vx + wy * vy) / l, 0.f, 1.f) : 0.f;
    return std::hypot(wx - vx * t, wy - vy * t);
}

class Canvas {
public:
    Canvas(uint32_t w, uint32_t h) : w_(w), h_(h), px_(size_t(w) * h * 4, 0.f) {}

    void Background(const uint8_t* rgba) {  // straight RGBA8, w x h
        for (size_t i = 0; i < size_t(w_) * h_; i++) {
            const float a = rgba[i * 4 + 3] / 255.f;
            for (int c = 0; c < 3; c++)
                px_[i * 4 + c] = rgba[i * 4 + c] / 255.f * a;
            px_[i * 4 + 3] = a;
        }
    }

    // Source-over (premultiplied inside) of colour c at coverage cov.
    void Blend(int x, int y, const Rgba& c, float cov) {
        if (x < 0 || y < 0 || x >= (int)w_ || y >= (int)h_)
            return;
        const float a = c.a * cov;
        if (a <= 0.f)
            return;
        float* p = &px_[(size_t(y) * w_ + x) * 4];
        p[0] = c.r * a + p[0] * (1.f - a);
        p[1] = c.g * a + p[1] * (1.f - a);
        p[2] = c.b * a + p[2] * (1.f - a);
        p[3] = a + p[3] * (1.f - a);
    }

    // sd(x, y): signed distance of the shape; paint: an Rgba or a functor (x, y) -> Rgba.
    template <typename Sd, typename Paint>
    void Fill(Sd&& sd, Paint&& paint) {
        for (uint32_t y = 0; y < h_; y++)
            for (uint32_t x = 0; x < w_; x++) {
                const float fx = x + 0.5f, fy = y + 0.5f;
                const float cov = std::clamp(0.5f - sd(fx, fy), 0.f, 1.f);
                if (cov <= 0.f)
                    continue;
                if constexpr (std::is_same_v<std::decay_t<Paint>, Rgba>)
                    Blend((int)x, (int)y, paint, cov);
                else
                    Blend((int)x, (int)y, paint(fx, fy), cov);
            }
    }

    std::vector<uint8_t> Rgba8() const {
        std::vector<uint8_t> out(size_t(w_) * h_ * 4);
        for (size_t i = 0; i < size_t(w_) * h_; i++) {
            const float a = px_[i * 4 + 3];
            for (int c = 0; c < 3; c++)
                out[i * 4 + c] = a > 0.f ? (uint8_t)std::lround(std::clamp(px_[i * 4 + c] / a, 0.f, 1.f) * 255.f) : 0;
            out[i * 4 + 3] = (uint8_t)std::lround(std::clamp(a, 0.f, 1.f) * 255.f);
        }
        return out;
    }

private:
    uint32_t w_, h_;
    std::vector<float> px_;
};

using Gfx = Canvas;

struct TtFont {
    std::vector<uint8_t> bytes;
    stbtt_fontinfo info{};
    bool ok = false;
};

// Letters: Liberation Sans Bold (SIL OFL, SonicHeroes.pak) where Windows uses Segoe UI Bold.
const TtFont& LabelFont() {
    static const TtFont* font = [] {
        auto* f = new TtFont;
        if (PakFile("fonts/LiberationSans-Bold.ttf", f->bytes) && !f->bytes.empty())
            f->ok = stbtt_InitFont(&f->info, f->bytes.data(), stbtt_GetFontOffsetForIndex(f->bytes.data(), 0)) != 0;
        if (!f->ok)
            Log("button icons: fonts/LiberationSans-Bold.ttf no esta en SonicHeroes.pak (iconos sin letras)");
        return f;
    }();
    return *font;
}

// Text of em size `em` (pixels) centred in the rect like GDI+ StringAlignmentCenter: centred on its
// advance width; vertically GDI+ centres Segoe UI's line (ascent 2210, line 2724 per 2048 em), which
// puts the capitals' middle 0.064 em below the rect's centre.
void DrawLabel(Canvas& g, const char* s, float em, float rx, float ry, float rw, float rh, const Rgba& col) {
    const TtFont& f = LabelFont();
    if (!f.ok)
        return;
    const float scale = stbtt_ScaleForMappingEmToPixels(&f.info, em);
    float adv = 0.f;
    for (const char* p = s; *p; p++) {
        int a = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f.info, *p, &a, &lsb);
        adv += a;
        if (p[1])
            adv += stbtt_GetCodepointKernAdvance(&f.info, p[0], p[1]);
    }
    adv *= scale;
    int hx0 = 0, hy0 = 0, hx1 = 0, hy1 = 0;
    stbtt_GetCodepointBox(&f.info, 'H', &hx0, &hy0, &hx1, &hy1);
    const float base = ry + rh * 0.5f + 0.064f * em + hy1 * scale * 0.5f;
    float x = rx + (rw - adv) * 0.5f;
    const float fy = std::floor(base);
    for (const char* p = s; *p; p++) {
        const float fx = std::floor(x);
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        stbtt_GetCodepointBitmapBoxSubpixel(&f.info, *p, scale, scale, x - fx, base - fy, &x0, &y0, &x1, &y1);
        const int gw = x1 - x0, gh = y1 - y0;
        if (gw > 0 && gh > 0) {
            std::vector<unsigned char> bm(size_t(gw) * gh);
            stbtt_MakeCodepointBitmapSubpixel(&f.info, bm.data(), gw, gh, gw, scale, scale, x - fx, base - fy, *p);
            for (int j = 0; j < gh; j++)
                for (int i = 0; i < gw; i++)
                    if (const unsigned char v = bm[size_t(j) * gw + i])
                        g.Blend((int)fx + x0 + i, (int)fy + y0 + j, col, v / 255.f);
        }
        int a = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f.info, *p, &a, &lsb);
        x += a * scale;
        if (p[1])
            x += stbtt_GetCodepointKernAdvance(&f.info, p[0], p[1]) * scale;
    }
}

// One round button of diameter d centred at (cx, cy).
void DrawButton(Canvas& g, float cx, float cy, float d, int style, Face face) {
    const float r = d / 2.f;
    // Drop shadow, body (radial shade from an off-centre highlight), rim.
    const float sx = cx + d * 0.03f, sy = cy + d * 0.06f;
    g.Fill([&](float x, float y) { return std::hypot(x - sx, y - sy) - r; }, Argb(0x000000, 90));
    const float hx = cx - r * 0.3f, hy = cy - r * 0.4f;
    const Rgba centre = Argb(0x4A505A), edge = Argb(0x15171B);
    g.Fill([&](float x, float y) { return std::hypot(x - cx, y - cy) - r; },
           [&](float x, float y) {
               // PathGradientBrush: centre colour at the highlight, edge colour on the circle, linear
               // along each ray from the highlight.
               const float dx = x - hx, dy = y - hy, len = std::hypot(dx, dy);
               if (len < 1e-4f)
                   return centre;
               const float ux = dx / len, uy = dy / len, ox = hx - cx, oy = hy - cy;
               const float b = ux * ox + uy * oy, c = ox * ox + oy * oy - r * r;
               const float reach = -b + std::sqrt((std::max)(b * b - c, 0.f));
               return Mix(centre, edge, reach > 0.f ? (std::min)(len / reach, 1.f) : 1.f);
           });
    g.Fill([&](float x, float y) { return std::fabs(std::hypot(x - cx, y - cy) - d * 0.475f) - d * 0.025f; },
           Argb(0x0A0B0D));

    const Rgba c = Argb(FaceColor(style, face));
    if (style == 2) {
        static const char* kLetters[] = {"A", "B", "X", "Y"};
        DrawLabel(g, kLetters[(int)face], d * 0.62f, cx - r, cy - r + d * 0.02f, d, d, c);
        return;
    }
    const float s = d * 0.27f;      // symbol half-size
    const float hw = d * 0.0425f;   // half pen width
    switch (face) {
    case Face::South:
        g.Fill([&](float x, float y) {
            return (std::min)(SegDist(x, y, cx - s, cy - s, cx + s, cy + s), SegDist(x, y, cx - s, cy + s, cx + s, cy - s)) - hw;
        }, c);
        break;
    case Face::East:
        g.Fill([&](float x, float y) { return std::fabs(std::hypot(x - cx, y - cy) - s) - hw; }, c);
        break;
    case Face::West: {
        const float half = s * 0.9f;
        g.Fill([&](float x, float y) {
            const float qx = std::fabs(x - cx) - half, qy = std::fabs(y - cy) - half;
            const float box = std::hypot((std::max)(qx, 0.f), (std::max)(qy, 0.f)) + (std::min)((std::max)(qx, qy), 0.f);
            return std::fabs(box) - hw;
        }, c);
        break;
    }
    case Face::North: {
        const float tx[3] = {cx, cx + s * 1.1f, cx - s * 1.1f};
        const float ty[3] = {cy - s * 1.05f, cy + s * 0.75f, cy + s * 0.75f};
        g.Fill([&](float x, float y) {
            float m = 1e9f;
            for (int i = 0; i < 3; i++)
                m = (std::min)(m, SegDist(x, y, tx[i], ty[i], tx[(i + 1) % 3], ty[(i + 1) % 3]));
            return m - hw;
        }, c);
        break;
    }
    default:
        break;
    }
}

// Shoulder button (GameCube Z -> RB / R1): dark capsule with its label, filling w x h.
void DrawShoulder(Canvas& g, float w, float h, int style) {
    const float m = h * 0.06f, x = m, y = m, cw = w - 2 * m, ch = h - 2 * m, r = ch / 2.f;
    const float ax = x + r, bx = (std::max)(x + cw - r, x + r), ay = y + r;
    auto body = [&](float px, float py) { return SegDist(px, py, ax, ay, bx, ay) - r; };
    const float ox = w * 0.01f, oy = h * 0.05f;
    g.Fill([&](float px, float py) { return body(px - ox, py - oy); }, Argb(0x000000, 90));
    const Rgba top = Argb(0x4A505A), bottom = Argb(0x15171B);
    g.Fill(body, [&](float, float py) { return Mix(top, bottom, std::clamp((py - y) / ch, 0.f, 1.f)); });
    const float hw = h * 0.025f;
    g.Fill([&](float px, float py) { return std::fabs(body(px, py)) - hw; }, Argb(0x0A0B0D));
    DrawLabel(g, style == 2 ? "RB" : "R1", ch * 0.62f, x, y + ch * 0.02f, cw, ch, Argb(0xF2F2F2));
}

template <typename Fn>
std::vector<uint8_t> Render(uint32_t w, uint32_t h, const uint8_t* background_rgba, Fn&& draw) {
    Canvas g(w, h);
    if (background_rgba != nullptr)
        g.Background(background_rgba);
    draw(g);
    return g.Rgba8();
}
#endif

// Bilinear 4x upscale of the original art (background for overlay slots).
std::vector<uint8_t> Upscale(const uint8_t* src, uint32_t w, uint32_t h, uint32_t k) {
    std::vector<uint8_t> out(size_t(w) * k * h * k * 4);
    for (uint32_t y = 0; y < h * k; y++)
        for (uint32_t x = 0; x < w * k; x++) {
            const float fx = std::clamp((x + 0.5f) / k - 0.5f, 0.f, (float)w - 1.f);
            const float fy = std::clamp((y + 0.5f) / k - 0.5f, 0.f, (float)h - 1.f);
            const uint32_t x0 = (uint32_t)fx, y0 = (uint32_t)fy;
            const uint32_t x1 = (std::min)(x0 + 1, w - 1), y1 = (std::min)(y0 + 1, h - 1);
            const float ax = fx - x0, ay = fy - y0;
            for (int c = 0; c < 4; c++) {
                auto at = [&](uint32_t xx, uint32_t yy) { return (float)src[(size_t(yy) * w + xx) * 4 + c]; };
                const float v = (at(x0, y0) * (1 - ax) + at(x1, y0) * ax) * (1 - ay) +
                                (at(x0, y1) * (1 - ax) + at(x1, y1) * ax) * ay;
                out[(size_t(y) * w * k + x) * 4 + c] = (uint8_t)std::lround(v);
            }
        }
    return out;
}

// Team-switch prompts beside the gameplay team icons: the GameCube art is a tall kidney
// button filling its 16x32 quad, hugging the icon; a round button fits only the quad's width,
// so it is drawn a little larger (scaled about its centre).
float DrawScale(uint64_t hash, float* shift_x) {
    *shift_x = 0.f;
    if (g_style <= 1)
        return 1.f;
    for (const Slot& s : kSlots)
        if (s.hash == hash && s.kind == Kind::Full && (s.face == Face::North || s.face == Face::East)) {
            return 1.25f;
        }
    return 1.f;
}

// Shoulder (R1 / RB) art for the Team Blast prompt: the player's custom\buttons file, else the
// default art in SonicHeroes.pak, else the drawn capsule (w x h = the game texture, drawn at 4x).
bool ShoulderArt(int style, uint32_t w, uint32_t h, std::vector<uint8_t>& out, uint32_t& out_w, uint32_t& out_h,
                 bool* from_file) {
    char name[96];
    std::snprintf(name, sizeof name, "buttons/%s_%016llx.png", style == 2 ? "xbox" : "playstation",
                  (unsigned long long)kShoulderHash);
    *from_file = sh::CustomLoad(name, out, out_w, out_h);
    if (*from_file)
        return true;
    out_w = w * 4, out_h = h * 4;
    out = Render(out_w, out_h, nullptr, [&](Gfx& g) { DrawShoulder(g, (float)out_w, (float)out_h, style); });
    return true;
}

// Glow / shadow pill behind the prompt: the shoulder art's silhouette in the pill's own colour and
// opacity, so it keeps following the button's shape.
bool ShoulderBack(const uint8_t* rgba, uint32_t w, uint32_t h, std::vector<uint8_t>& out, uint32_t& out_w,
                  uint32_t& out_h) {
    double sum[3] = {0, 0, 0};
    uint32_t n = 0;
    uint8_t amax = 0;
    for (size_t i = 0; i < size_t(w) * h; i++) {
        const uint8_t* p = rgba + i * 4;
        amax = (std::max)(amax, p[3]);
        if (p[3] > 128)
            sum[0] += p[0], sum[1] += p[1], sum[2] += p[2], ++n;
    }
    if (n == 0)
        return false;
    std::vector<uint8_t> art;
    uint32_t aw = 0, ah = 0;
    bool from_file = false;
    if (!ShoulderArt(g_style, w, h, art, aw, ah, &from_file))
        return false;
    out_w = aw, out_h = ah;
    out.assign(size_t(aw) * ah * 4, 0);
    for (size_t i = 0; i < size_t(aw) * ah; i++) {
        uint8_t* d = &out[i * 4];
        d[0] = uint8_t(sum[0] / n + 0.5), d[1] = uint8_t(sum[1] / n + 0.5), d[2] = uint8_t(sum[2] / n + 0.5);
        d[3] = uint8_t(art[i * 4 + 3] * amax / 255);
    }
    return true;
}

bool Draw(uint64_t hash, uint32_t w, uint32_t h, const uint8_t* rgba, std::vector<uint8_t>& out,
          uint32_t& out_w, uint32_t& out_h) {
    if (g_style <= 1)
        return false;
    const Slot* slot = nullptr;
    for (const Slot& s : kSlots)
        if (s.hash == hash)
            slot = &s;
    if (slot == nullptr)
        return false;
    std::lock_guard lk(g_draw_mutex);
    constexpr uint32_t k = 4;
    out_w = w * k;
    out_h = h * k;
    const int style = g_style;
    if (slot->face == Face::RightShoulder) {
        out = Render(out_w, out_h, nullptr, [&](Gfx& g) { DrawShoulder(g, (float)out_w, (float)out_h, style); });
        return true;
    }
    if (slot->kind == Kind::Full) {
        const float d = (std::min)(out_w, out_h) * 0.94f;
        out = Render(out_w, out_h, nullptr,
                     [&](Gfx& g) { DrawButton(g, out_w / 2.f, out_h / 2.f, d, style, slot->face); });
        return true;
    }
    // Overlay: find the light glyph (the GameCube button) and cover it with the new button.
    uint32_t x0 = w, y0 = h, x1 = 0, y1 = 0;
    std::vector<uint8_t> src(rgba, rgba + size_t(w) * h * 4);
    if (const char* dump = std::getenv("SH_BTN_DUMP")) {  // debug: raw RGBA of the art
        if (FILE* fp = std::fopen(dump, "wb")) {
            std::fwrite(src.data(), 1, src.size(), fp);
            std::fclose(fp);
        }
    }
    // The GameCube glyph is the largest compact 4-connected cluster of light texels. The capsule's
    // light-blue rim highlight (top/bottom rows, rounded ends) passes the same colour test but
    // forms thin clusters: taking all light texels made the box span the whole capsule, so the
    // rim was painted over and the button grew past it.
    auto light = [&](uint32_t x, uint32_t y) {
        const uint8_t* p = &src[(size_t(y) * w + x) * 4];
        return p[3] > 128 && p[0] > 120 && p[1] > 150 && p[2] > 180;
    };
    std::vector<int> label(size_t(w) * h, -1);
    std::vector<uint32_t> stack;
    uint32_t best_n = 0;
    for (uint32_t sy = 0; sy < h; sy++)
        for (uint32_t sx = 0; sx < w; sx++) {
            if (label[size_t(sy) * w + sx] >= 0 || !light(sx, sy))
                continue;
            const int id = (int)(size_t(sy) * w + sx);
            uint32_t n = 0, cx0 = sx, cy0 = sy, cx1 = sx, cy1 = sy;
            label[size_t(sy) * w + sx] = id;
            stack.push_back(sy * w + sx);
            while (!stack.empty()) {
                const uint32_t i = stack.back();
                stack.pop_back();
                const uint32_t px = i % w, py = i / w;
                n++;
                cx0 = (std::min)(cx0, px), cx1 = (std::max)(cx1, px);
                cy0 = (std::min)(cy0, py), cy1 = (std::max)(cy1, py);
                auto visit = [&](uint32_t qx, uint32_t qy) {
                    const size_t j = size_t(qy) * w + qx;
                    if (label[j] < 0 && light(qx, qy)) {
                        label[j] = id;
                        stack.push_back((uint32_t)j);
                    }
                };
                if (px > 0) visit(px - 1, py);
                if (px + 1 < w) visit(px + 1, py);
                if (py > 0) visit(px, py - 1);
                if (py + 1 < h) visit(px, py + 1);
            }
            const uint32_t bw = cx1 - cx0 + 1, bh = cy1 - cy0 + 1;
            if (bw >= 4 && bh >= 4 && n * 10 >= bw * bh * 3 && n > best_n) {
                best_n = n;
                x0 = cx0, y0 = cy0, x1 = cx1, y1 = cy1;
            }
        }
    if (best_n == 0)
        return false;
    // Paint the glyph box (1 texel margin) row by row with the texel of the same row just left of
    // it: interior rows get the dark fill, rim rows keep the rim.
    const uint32_t px0 = x0 > 0 ? x0 - 1 : 0, px1 = (std::min)(x1 + 1, w - 1);
    const uint32_t py0 = y0 > 0 ? y0 - 1 : 0, py1 = (std::min)(y1 + 1, h - 1);
    const uint32_t sx = px0 > 2 ? px0 - 2 : 0;
    for (uint32_t y = py0; y <= py1; y++) {
        uint8_t f[4];
        std::copy_n(&src[(size_t(y) * w + sx) * 4], 4, f);
        for (uint32_t x = px0; x <= px1; x++)
            std::copy(f, f + 4, &src[(size_t(y) * w + x) * 4]);
    }
    // Capsule interior: the dark run through the glyph's middle row at that left column.
    auto dark = [&](uint32_t x, uint32_t y) {
        const uint8_t* p = &src[(size_t(y) * w + x) * 4];
        return p[3] > 128 && (std::max)({p[0], p[1], p[2]}) < 110;
    };
    uint32_t iy0 = y0, iy1 = y1;
    if (dark(sx, (y0 + y1) / 2)) {
        iy0 = iy1 = (y0 + y1) / 2;
        while (iy0 > 0 && dark(sx, iy0 - 1))
            iy0--;
        while (iy1 + 1 < h && dark(sx, iy1 + 1))
            iy1++;
    }
    const std::vector<uint8_t> bg = Upscale(src.data(), w, h, k);
    Log("button icons: overlay %ux%u glyph x%u-%u y%u-%u interior y%u-%u", w, h, x0, x1, y0, y1, iy0, iy1);
    const float cx = (x0 + x1 + 1) * 0.5f * k, cy = (iy0 + iy1 + 1) * 0.5f * k;
    // Centred in the capsule interior, well inside its rim.
    const float d = (std::min)((y1 - y0 + 1) * k * 0.62f, (iy1 - iy0 + 1) * k * 0.66f);
    out = Render(out_w, out_h, bg.data(), [&](Gfx& g) { DrawButton(g, cx, cy, d, style, slot->face); });
    return true;
}

// custom\buttons\<style>_<hash>.png: an edited file replaces the drawn icon (any size).
bool ReplaceEditable(uint64_t hash, uint32_t w, uint32_t h, const uint8_t* rgba, std::vector<uint8_t>& out,
                     uint32_t& out_w, uint32_t& out_h) {
    if (g_style <= 1)
        return false;
    for (const uint64_t b : kShoulderBacks)
        if (b == hash) {
            std::lock_guard lk(g_draw_mutex);
            return ShoulderBack(rgba, w, h, out, out_w, out_h);
        }
    if (hash == kShoulderHash) {
        // Player's file or the pak's art, else the drawn one (saved to custom\buttons to edit).
        bool from_file = false;
        {
            std::lock_guard lk(g_draw_mutex);
            if (!ShoulderArt(g_style, w, h, out, out_w, out_h, &from_file))
                return false;
        }
        if (!from_file) {
            char name[96];
            std::snprintf(name, sizeof name, "buttons/%s_%016llx.png", g_style == 2 ? "xbox" : "playstation",
                          (unsigned long long)hash);
            sh::CustomSave(name, out, out_w, out_h);
        }
        return true;
    }
    bool known = false;
    for (const Slot& s : kSlots)
        known |= s.hash == hash;
    if (!known)
        return false;
    char name[96];
    std::snprintf(name, sizeof name, "buttons/%s_%016llx.png", g_style == 2 ? "xbox" : "playstation",
                  (unsigned long long)hash);
    if (sh::CustomLoad(name, out, out_w, out_h))
        return true;
    if (!Draw(hash, w, h, rgba, out, out_w, out_h))
        return false;
    sh::CustomSave(name, out, out_w, out_h);
    return true;
}

}  // namespace

void ButtonIconsUpdate() {
#ifdef _WIN32
    if (g_gdiplus == 0) {
        GdiplusStartupInput input;
        if (GdiplusStartup(&g_gdiplus, &input, nullptr) != Ok)
            return;
        gxruntime::gxcore::g_texture_replace = &ReplaceEditable;
        gxruntime::gxcore::g_texture_draw_scale = &DrawScale;
    }
#else
    if (!g_hooked) {
        g_hooked = true;
        gxruntime::gxcore::g_texture_replace = &ReplaceEditable;
        gxruntime::gxcore::g_texture_draw_scale = &DrawScale;
    }
#endif
    const int style = ResolveStyle(g_settings.button_style);
    if (style != g_style) {
        g_style = style;
        ++gxruntime::gxcore::g_texture_replace_generation;
        Log("button icons: %s", style == 2 ? "xbox" : style == 3 ? "playstation" : "gamecube");
    }
}

}  // namespace sh
