// Controller button icons: GameCube prompts (by texture hash) swapped for Xbox / PlayStation ones,
// drawn at 4x (GDI+ on Windows, own rasterizer on Linux).
// Notas: docs/notas_codigo.md#button_icons
#include <array>
#include <atomic>
#include <aurora/key_prompt.hpp>
#include <aurora/pad_prompt.hpp>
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
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <type_traits>
#include <vector>

namespace gxruntime::gxcore {
using TextureReplaceFn = bool (*)(std::uint64_t, std::uint8_t, std::uint32_t, std::uint32_t, const std::uint8_t*,
                                  std::vector<std::uint8_t>&, std::uint32_t&, std::uint32_t&);
extern TextureReplaceFn g_texture_replace;
using PromptKeyFn = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint8_t);
extern PromptKeyFn g_prompt_key;
using TextureDrawScaleFn = float (*)(std::uint64_t, std::uint8_t, float*);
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
    {0xcb8650ce2252de5bull, Face::West, Kind::Full},           // B: red round prompt (32x32)
    {0x6dcc6e71ce1bbb46ull, Face::North, Kind::Full},          // Y: team switch, 1P gameplay HUD (16x32)
    {0x3cb280f903c2d007ull, Face::East, Kind::Full},           // X: team switch, 1P gameplay HUD (16x32)
    {0x4ee2a6bccc7fe0aeull, Face::North, Kind::Full},          // Y: team switch, 2P gameplay HUD (16x32)
    {0xb3d308420e42821full, Face::East, Kind::Full},           // X: team switch, 2P gameplay HUD (16x32)
    {0x1dbc624c4f4a5ddcull, Face::North, Kind::Overlay},       // Y inside the menu capsule (61x38)
    {0x21a880eda0fe8354ull, Face::RightShoulder, Kind::Full},  // Z: Team Blast prompt (32x16)
};

// Behind the Team Blast prompt the game flashes two pills of the Z button's shape (32x16): a white
// glow and a dark shadow. They take the silhouette of the shoulder art in use instead.
const uint64_t kShoulderBacks[] = {0x3b7e3de870fe60f2ull, 0x6af5870b36c742a3ull};
constexpr uint64_t kShoulderHash = 0x21a880eda0fe8354ull;

constexpr uint32_t kPromptButtons[] = {PAD_BUTTON_B, PAD_BUTTON_X, PAD_BUTTON_Y, PAD_TRIGGER_Z};
using KeyLabels = std::array<std::string, 4>;

// Only the render thread reads/writes resolved prompts. The game publishes
// the actual input routing used at the SI latch per port, never a borrowed PAD pointer.
struct PortState {
    int style = 0;  // resolved: 1 GameCube, 2 Xbox, 3 PlayStation, 4 keyboard
    bool swap_back = false;
    std::array<int, 4> native{-2, -2, -2, -2};
    KeyLabels key_labels;
    uint64_t revision = 0;
};
PortState g_ports[2];
std::atomic_uint g_route[2]{};
std::atomic_int g_requested_style{0};
std::atomic_bool g_refresh{true};
#ifdef _WIN32
ULONG_PTR g_gdiplus = 0;
#else
bool g_hooked = false;
#endif
std::mutex g_draw_mutex;

PortState& PortFor(uint8_t player) { return g_ports[player < 2u ? player : 0u]; }

int ResolveStyleForIndex(int setting, int32_t pad_index) {
    if (setting != 0)
        return setting;
    if (pad_index < 0)
        return 1;
    switch (PADGetControllerTypeForIndex(static_cast<uint32_t>(pad_index))) {
    case PAD_TYPE_XBOX360:
    case PAD_TYPE_XBOXONE:
    case PAD_TYPE_STANDARD:
        return 2;
    case PAD_TYPE_PS3:
    case PAD_TYPE_PS4:
    case PAD_TYPE_PS5:
        return 3;
    case PAD_TYPE_UNKNOWN: {
        if (pad_index != 0)
            return 1;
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



// Flat button look shared with the PNGs in SonicHeroes.pak (menu/buttons, buttons): one rim, one
// body colour, no shine or shadow.
constexpr uint32_t kRim = 0x0C0C10, kBody = 0x22242C, kLabel = 0xDEDEE4;
constexpr float kRimK = 0.055f;  // rim width / diameter
constexpr uint32_t kKeyInk = 0x101016;  // key name on the keyboard caps (as the PC menu's)

uint32_t FaceColor(int style, Face f) {
    if (style == 2) {
        switch (f) {
        case Face::RightShoulder: return 0xFFFFFF;
        case Face::South: return 0x5BD84F;  // A green
        case Face::East: return 0xF0473F;   // B red
        case Face::West: return 0x3D8FF0;   // X blue
        case Face::North: return 0xF5C21B;  // Y yellow
        }
    }
    switch (f) {
    case Face::RightShoulder: return 0xFFFFFF;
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
    // Flat: rim, then the body inset by the rim width (no shadow, no shading; same look as the
    // icons in SonicHeroes.pak).
    SolidBrush rim(Argb(kRim));
    g.FillEllipse(&rim, cx - r, cy - r, d, d);
    const float ri = r - d * kRimK;
    SolidBrush body(Argb(kBody));
    g.FillEllipse(&body, cx - ri, cy - ri, 2 * ri, 2 * ri);

    const Color c = Argb(FaceColor(style, face));
    if (style == 2) {
        static const wchar_t* kLetters[] = {L"A", L"B", L"X", L"Y"};
        FontFamily family(L"Segoe UI");
        Font font(&family, d * 0.56f, FontStyleBold, UnitPixel);
        StringFormat fmt;
        fmt.SetAlignment(StringAlignmentCenter);
        fmt.SetLineAlignment(StringAlignmentCenter);
        SolidBrush brush(c);
        g.DrawString(kLetters[(int)face], 1, &font, RectF(cx - r, cy - r + d * 0.02f, d, d), &fmt, &brush);
        return;
    }
    const float s = d * 0.24f;  // symbol half-size
    Pen pen(c, d * 0.08f);
    pen.SetLineJoin(LineJoinRound);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    switch (face) {
    case Face::RightShoulder: break;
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
void DrawShoulder(Graphics& g, float w, float h, const char* text) {
    const float m = h * 0.06f, x = m, y = m, cw = w - 2 * m, ch = h - 2 * m, r = ch / 2.f;
    GraphicsPath body;
    body.AddArc(x, y, 2 * r, ch, 90.f, 180.f);
    body.AddArc(x + cw - 2 * r, y, 2 * r, ch, 270.f, 180.f);
    body.CloseFigure();
    SolidBrush fill(Argb(kBody));
    g.FillPath(&fill, &body);
    Pen rim(Argb(kRim), h * 0.06f);
    g.DrawPath(&rim, &body);
    FontFamily family(L"Segoe UI");
    Font font(&family, ch * 0.62f, FontStyleBold, UnitPixel);
    StringFormat fmt;
    fmt.SetAlignment(StringAlignmentCenter);
    fmt.SetLineAlignment(StringAlignmentCenter);
    SolidBrush brush(Argb(kLabel));
    const std::string s8(text);
    const std::wstring label(s8.begin(), s8.end());
    Font label_font(&family, ch * (label.size() <= 2 ? 0.62f : 0.44f), FontStyleBold, UnitPixel);
    g.DrawString(label.c_str(), (INT)label.size(), &label_font, RectF(x, y + ch * 0.02f, cw, ch), &fmt, &brush);
}

// Key name on a key cap (keyboard prompts): dark ink, centred in the rect.
void DrawKeyText(Graphics& g, const std::string& s, float em, float x, float y, float w, float h) {
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), nullptr, 0);
    if (count <= 0)
        return;
    std::wstring ws(size_t(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), int(s.size()), ws.data(), count);
    FontFamily family(L"Segoe UI");
    StringFormat fmt;
    fmt.SetFormatFlags(StringFormatFlagsNoWrap);
    Font probe(&family, em, FontStyleBold, UnitPixel);
    RectF extent;
    g.MeasureString(ws.c_str(), count, &probe, PointF(0, 0), &fmt, &extent);
    if (extent.Width > w * 0.9f)
        em *= w * 0.9f / extent.Width;
    Font font(&family, em, FontStyleBold, UnitPixel);
    fmt.SetAlignment(StringAlignmentCenter);
    fmt.SetLineAlignment(StringAlignmentCenter);
    SolidBrush brush(Argb(kKeyInk));
    g.DrawString(ws.c_str(), (INT)ws.size(), &font, RectF(x, y, w, h), &fmt, &brush);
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
    std::vector<int> glyphs;
    while (*s) {
        const int cp = int(SDL_StepUTF8(&s, nullptr));
        glyphs.push_back(stbtt_FindGlyphIndex(&f.info, cp) ? cp : '?');
    }
    if (glyphs.empty())
        return;
    glyphs.push_back(0);
    float scale = stbtt_ScaleForMappingEmToPixels(&f.info, em);
    float adv = 0.f;
    for (const int* p = glyphs.data(); *p; ++p) {
        int a = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f.info, *p, &a, &lsb);
        adv += a;
        if (p[1])
            adv += stbtt_GetCodepointKernAdvance(&f.info, p[0], p[1]);
    }
    if (adv * scale > rw * 0.9f) {
        const float k = rw * 0.9f / (adv * scale);
        em *= k;
        scale *= k;
    }
    adv *= scale;
    int hx0 = 0, hy0 = 0, hx1 = 0, hy1 = 0;
    stbtt_GetCodepointBox(&f.info, 'H', &hx0, &hy0, &hx1, &hy1);
    const float base = ry + rh * 0.5f + 0.064f * em + hy1 * scale * 0.5f;
    float x = rx + (rw - adv) * 0.5f;
    const float fy = std::floor(base);
    for (const int* p = glyphs.data(); *p; ++p) {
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
    // Flat: rim, then the body inset by the rim width (no shadow, no shading; same look as the
    // icons in SonicHeroes.pak).
    g.Fill([&](float x, float y) { return std::hypot(x - cx, y - cy) - r; }, Argb(kRim));
    g.Fill([&](float x, float y) { return std::hypot(x - cx, y - cy) - (r - d * kRimK); }, Argb(kBody));

    const Rgba c = Argb(FaceColor(style, face));
    if (style == 2) {
        static const char* kLetters[] = {"A", "B", "X", "Y"};
        DrawLabel(g, kLetters[(int)face], d * 0.56f, cx - r, cy - r + d * 0.02f, d, d, c);
        return;
    }
    const float s = d * 0.24f;    // symbol half-size
    const float hw = d * 0.04f;   // half pen width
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
void DrawShoulder(Canvas& g, float w, float h, const char* text) {
    const float m = h * 0.06f, x = m, y = m, cw = w - 2 * m, ch = h - 2 * m, r = ch / 2.f;
    const float ax = x + r, bx = (std::max)(x + cw - r, x + r), ay = y + r;
    auto body = [&](float px, float py) { return SegDist(px, py, ax, ay, bx, ay) - r; };
    g.Fill(body, Argb(kBody));
    const float hw = h * 0.03f;
    g.Fill([&](float px, float py) { return std::fabs(body(px, py)) - hw; }, Argb(kRim));
    DrawLabel(g, text, ch * (std::strlen(text) <= 2 ? 0.62f : 0.44f), x, y + ch * 0.02f, cw, ch, Argb(kLabel));
}

// Key name on a key cap (keyboard prompts): dark ink, centred in the rect.
void DrawKeyText(Canvas& g, const std::string& s, float em, float x, float y, float w, float h) {
    DrawLabel(g, s.c_str(), em, x, y, w, h, Argb(kKeyInk));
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

// GameCube button of each prompt art (keyboard prompts show the key bound to it).
uint32_t GcButtonOf(const PortState& port, uint64_t hash) {
    switch (hash) {
    case 0xcb8650ce2252de5bull: return port.swap_back ? PAD_BUTTON_X : PAD_BUTTON_B;
    case 0x6dcc6e71ce1bbb46ull:
    case 0x4ee2a6bccc7fe0aeull:
    case 0x1dbc624c4f4a5ddcull: return PAD_BUTTON_Y;
    case 0x3cb280f903c2d007ull:
    case 0xb3d308420e42821full: return port.swap_back ? PAD_BUTTON_B : PAD_BUTTON_X;
    default: return PAD_TRIGGER_Z;
    }
}

// The controller input this port has on a GameCube button (Controles remap; aurora's default
// mapping otherwise): SDL_GamepadButton, PAD_NATIVE_TRIGGER_*, or -1 if none.
int NativeFor(const PortState& port, uint32_t pad_button) {
    for (size_t i = 0; i < port.native.size(); ++i)
        if (kPromptButtons[i] == pad_button)
            return port.native[i];
    return -2;
}

// Default face of each prompt (GameCube B = west, Y = north, X = east, Z = right shoulder): a
// remap away from it draws the remapped input and skips the saved custom\buttons file.
bool Remapped(const PortState& port, const Slot& s) {
    if (port.style < 1 || port.style > 3)
        return false;
    const int nb = NativeFor(port, GcButtonOf(port, s.hash));
    if (nb == -2)  // no controller connected
        return false;
    switch (s.face) {
    case Face::West: return nb != SDL_GAMEPAD_BUTTON_WEST;
    case Face::North: return nb != SDL_GAMEPAD_BUTTON_NORTH;
    case Face::East: return nb != SDL_GAMEPAD_BUTTON_EAST;
    case Face::South: return nb != SDL_GAMEPAD_BUTTON_SOUTH;
    case Face::RightShoulder: return nb != SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER;
    }
    return false;
}

// Keyboard prompt: the PC menu's blank key cap (menu/buttons/btn_kb_blank.png, also used by
// Controles) with the key's name, height ch centred at (cx, cy) on a W x H canvas (over bg if given).
// Long names stretch the cap's middle; its ends keep their shape.
std::vector<uint8_t> KeyCap(uint32_t W, uint32_t H, const uint8_t* bg, float cx, float cy, float ch,
                            const std::string& label, const char* art = nullptr) {
    // The key's own art when the pak has it (btn_kb_hud_e, btn_kb_hud_esc...: key_prompt::art), else the blank
    // cap with the name written on it.
    static std::map<std::string, std::vector<uint8_t>> s_art;
    static std::map<std::string, std::pair<uint32_t, uint32_t>> s_size;
    const std::string own = art ? art : key_prompt::art(label);
    auto load = [&](const std::string& n) {
        if (!s_size.count(n)) {
            uint32_t w = 0, h = 0;
            if (!sh::PakLoad("menu/buttons/" + n + ".png", s_art[n], w, h))
                w = h = 0;
            s_size[n] = {w, h};
        }
        return s_size[n].first > 0;
    };
    const bool has_own = !own.empty() && load(own);
    if (!has_own)
        load("btn_kb_blank");
    const std::string art_name = has_own ? own : std::string("btn_kb_blank");
    const std::vector<uint8_t>& blank = s_art[art_name];
    const uint32_t bw = s_size[art_name].first, bh = s_size[art_name].second;
    std::vector<uint8_t> canvas(size_t(W) * H * 4, 0);
    // Keep square prompts pixel-exact inside the tall X/Y and wide Z quads.
    // Let the GPU filter once, without resampling the glyph on the CPU first.
    if (has_own && !bg && bw == bh && bw == (std::min)(W, H)) {
        const uint32_t left = (W - bw) / 2, top = (H - bh) / 2;
        for (uint32_t row = 0; row < bh; ++row)
            std::copy_n(blank.data() + row * bw * 4, bw * 4, canvas.data() + ((row + top) * W + left) * 4);
        return canvas;
    }
    if (bg != nullptr)
        canvas.assign(bg, bg + canvas.size());
    if (has_own) {
        const float room = 2.f * (std::min)(cx, W - cx);
        ch = (std::min)(ch, (std::min)(room * bh / bw, 2.f * (std::min)(cy, H - cy)));
    }
    const size_t chars = SDL_utf8strlen(label.c_str());
    const float em = ch * (chars <= 1 ? 0.40f : 0.26f);
    float cw = bw > 0 ? ch * bw / bh : ch;
    if (!has_own)
        cw = (std::max)(cw, em * 0.62f * chars + ch * 0.5f);
    cw = (std::min)(cw, 2.f * (std::min)(cx, W - cx));
    const float x0 = cx - cw * 0.5f, y0 = cy - ch * 0.5f;
    if (bw > 0) {
        const float end = (std::min)(ch * bw / bh * 0.3f, cw * 0.5f);  // one end on screen
        for (uint32_t y = 0; y < H; y++) {
            const float v = (y + 0.5f - y0) / ch;
            if (v < 0.f || v >= 1.f)
                continue;
            for (uint32_t x = 0; x < W; x++) {
                const float px = x + 0.5f - x0;
                if (px < 0.f || px >= cw)
                    continue;
                float u;  // texture x (0..1): ends 1:1 (30 % of the art each), middle stretched
                if (has_own)
                    u = px / cw;
                else if (px < end)
                    u = px / end * 0.3f;
                else if (px > cw - end)
                    u = 0.7f + (px - (cw - end)) / end * 0.3f;
                else
                    u = 0.3f + (px - end) / (std::max)(cw - 2 * end, 1.f) * 0.4f;
                const uint32_t sx = (std::min)(uint32_t(u * bw), bw - 1), sy = (std::min)(uint32_t(v * bh), bh - 1);
                const uint8_t* s = &blank[(size_t(sy) * bw + sx) * 4];
                uint8_t* d = &canvas[(size_t(y) * W + x) * 4];
                const float a = s[3] / 255.f, da = d[3] / 255.f, oa = a + da * (1.f - a);
                for (int c = 0; c < 3; c++)
                    d[c] = oa > 0.f ? uint8_t((s[c] * a + d[c] * da * (1.f - a)) / oa + 0.5f) : 0;
                d[3] = uint8_t(oa * 255.f + 0.5f);
            }
        }
    }
    if (has_own)
        return canvas;
    return Render(W, H, canvas.data(),
                  [&](Gfx& g) { DrawKeyText(g, label, em, x0, y0 - ch * 0.04f, cw, ch); });
}

bool WideBlastInput(int input) {
    return input == SDL_GAMEPAD_BUTTON_LEFT_SHOULDER || input == SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER ||
           input == PAD_NATIVE_TRIGGER_LEFT || input == PAD_NATIVE_TRIGGER_RIGHT;
}

// Team-switch prompts beside the gameplay team icons: the GameCube art is a tall kidney
// button filling its 16x32 quad, hugging the icon; a round button fits only the quad's width,
// so it is drawn a little larger (scaled about its centre).
// Leave space above the enlarged Team Blast input for the yellow banner.
// Add 1/8 canvas height above, preserving the quad's 2:1 aspect ratio.
constexpr uint32_t kBlastInsetDivisor = 8;
constexpr float kBlastCanvasScale = 1.f + 1.f / kBlastInsetDivisor;

// GameCube formation (team switch, left Y / right X) for 1P and 2P HUDs: the game's own art,
// captured when uploaded. A slot bound to the other face button mirrors the other button's art.
constexpr uint64_t kFormationHash[2][2] = {
    {0x6dcc6e71ce1bbb46ull, 0x3cb280f903c2d007ull},  // 1P: Y left, X right
    {0x4ee2a6bccc7fe0aeull, 0xb3d308420e42821full},  // 2P: Y left, X right
};
struct FormationArt {
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
};
FormationArt g_formation[2][2];

int FormationIndex(uint64_t hash, int* set_out) {
    for (int set = 0; set < 2; ++set)
        for (int own = 0; own < 2; ++own)
            if (kFormationHash[set][own] == hash) {
                if (set_out)
                    *set_out = set;
                return own;
            }
    return -1;
}

// Which original a formation slot shows: 0 the game's Y, 1 its X; -1 another input (drawn as usual).
int GameCubeSide(const PortState& port, const Slot& s) {
    const int own = FormationIndex(s.hash, nullptr);
    if (port.style != 1 || s.kind != Kind::Full || own < 0)
        return -1;
    const int input = NativeFor(port, GcButtonOf(port, s.hash));
    if (input == -2)
        return own;
    return input == SDL_GAMEPAD_BUTTON_NORTH ? 0 : input == SDL_GAMEPAD_BUTTON_EAST ? 1 : -1;
}

// ReplaceEditable, GameCube style: false keeps the game's texture as it is.
bool GameCubeFormation(PortState& port, const Slot& s, uint32_t w, uint32_t h, const uint8_t* rgba,
                       std::vector<uint8_t>& out, uint32_t& out_w, uint32_t& out_h, bool* handled) {
    *handled = false;
    int set = 0;
    const int own = FormationIndex(s.hash, &set);
    if (own < 0)
        return false;
    FormationArt& mine = g_formation[set][own];
    if (mine.w == 0) {
        mine.rgba.assign(rgba, rgba + size_t(w) * h * 4);
        mine.w = w, mine.h = h;
        ++port.revision;  // the other slot may be waiting for this art: both are drawn again (once)
    }
    const int show = GameCubeSide(port, s);
    *handled = show >= 0;
    if (show < 0 || show == own)
        return false;
    const FormationArt& src = g_formation[set][show];
    if (src.w == 0)
        return false;  // not seen yet: the next frame draws it (port.revision)
    out_w = src.w, out_h = src.h;
    out.resize(size_t(out_w) * out_h * 4);
    for (uint32_t y = 0; y < out_h; ++y)
        for (uint32_t x = 0; x < out_w; ++x)
            std::copy_n(&src.rgba[(size_t(y) * out_w + (out_w - 1 - x)) * 4], 4, &out[(size_t(y) * out_w + x) * 4]);
    return true;
}

float DrawScale(uint64_t hash, uint8_t player, float* shift_x) {
    *shift_x = 0.f;
    const PortState& port = PortFor(player);
    if (port.style < 1)
        return 1.f;
    if (hash == kShoulderHash || hash == kShoulderBacks[0] || hash == kShoulderBacks[1]) {
        const Slot shoulder{kShoulderHash, Face::RightShoulder, Kind::Full};
        if (port.style == 1 && !Remapped(port, shoulder))
            return 1.f;
        const int input = port.style == 4 ? -1 : NativeFor(port, PAD_TRIGGER_Z);
        const bool wide = WideBlastInput(input) || (input == -2 && port.style != 4);
        const float rim = hash == kShoulderHash ? 0.f : 0.12f;
        return wide ? 1.f : kBlastCanvasScale * (1.15f + rim);
    }
    for (const Slot& s : kSlots)
        if (s.hash == hash && s.kind == Kind::Full && (s.face == Face::North || s.face == Face::East)) {
            return GameCubeSide(port, s) >= 0 ? 1.f : 1.25f;
        }
    return 1.f;
}

// Original Team Blast shoulder, including user overrides.
bool ShoulderArt(int style, uint32_t w, uint32_t h, std::vector<uint8_t>& out, uint32_t& out_w, uint32_t& out_h,
                 bool* from_file) {
    char name[96];
    std::snprintf(name, sizeof name, "buttons/%s_%016llx.png", style == 2 ? "xbox" : "playstation",
                  (unsigned long long)kShoulderHash);
    *from_file = sh::CustomLoad(name, out, out_w, out_h);
    if (*from_file)
        return true;
    out_w = w * 4;
    out_h = h * 4;
    out = Render(out_w, out_h, nullptr, [&](Gfx& g) { DrawShoulder(g, (float)out_w, (float)out_h, style == 2 ? "RB" : "R1"); });
    return true;
}

bool FitShoulder(const std::vector<uint8_t>& src, uint32_t w, uint32_t h,
                 std::vector<uint8_t>& dst, uint32_t W, uint32_t H, uint32_t margin, bool trigger) {
    uint32_t left = w, right = 0, top = h, bottom = 0;
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x)
            if (src[(y * w + x) * 4 + 3] >= 128) {
                left = (std::min)(left, x);
                right = (std::max)(right, x + 1);
                top = (std::min)(top, y);
                bottom = (std::max)(bottom, y + 1);
            }
    if (left >= right || top >= bottom || (std::min)(W, H) <= 2 * margin)
        return false;
    // Keep trigger proportions below the banner. Legacy shoulder art
    // still fills the low-profile slot.
    const uint32_t inset = trigger ? (std::max)(margin, H / kBlastInsetDivisor) : margin;
    const float step = (std::max)(float(right - left) / (W - 2 * margin),
                                  float(bottom - top) / (H - inset - margin));
    dst.assign(size_t(W) * H * 4, 0);
    for (uint32_t y = 0; y < H; ++y) {
        const int sy = int(std::floor(trigger
            ? (top + bottom) * 0.5f + (y + 0.5f - (H + inset - margin) * 0.5f) * step
            : top + (y + 0.5f - margin) * (bottom - top) / (H - 2 * margin)));
        if (sy < 0 || sy >= int(h))
            continue;
        for (uint32_t x = 0; x < W; ++x) {
            const int sx = int(std::floor(trigger
                ? (left + right) * 0.5f + (x + 0.5f - W * 0.5f) * step
                : left + (x + 0.5f - margin) * (right - left) / (W - 2 * margin)));
            if (sx >= 0 && sx < int(w))
                std::copy_n(src.data() + (sy * w + sx) * 4, 4, dst.data() + (y * W + x) * 4);
        }
    }
    return true;
}

bool Draw(const PortState& port, uint64_t hash, uint32_t w, uint32_t h, const uint8_t* rgba,
          std::vector<uint8_t>& out, uint32_t& out_w, uint32_t& out_h, Face face_override);

// Glow / shadow pill behind the prompt: the active art's silhouette in the pill's own colour and
// opacity, so it keeps following the button's shape.
bool ShoulderBack(const PortState& port, const uint8_t* rgba, uint32_t w, uint32_t h, std::vector<uint8_t>& out,
                  uint32_t& out_w, uint32_t& out_h) {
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
    const Slot shoulder{kShoulderHash, Face::RightShoulder, Kind::Full};
    if (port.style == 4 || Remapped(port, shoulder)) {
        if (!Draw(port, kShoulderHash, w, h, rgba, art, aw, ah, shoulder.face))
            return false;
    } else {
        if (port.style <= 1)
            return false;
        std::lock_guard lk(g_draw_mutex);
        if (!ShoulderArt(port.style, w, h, art, aw, ah, &from_file))
            return false;
    }
    out_w = aw, out_h = ah;
    out.assign(size_t(aw) * ah * 4, 0);
    for (size_t i = 0; i < size_t(aw) * ah; i++) {
        uint8_t* d = &out[i * 4];
        d[0] = uint8_t(sum[0] / n + 0.5), d[1] = uint8_t(sum[1] / n + 0.5), d[2] = uint8_t(sum[2] / n + 0.5);
        d[3] = uint8_t(art[i * 4 + 3] * amax / 255);
    }
    return true;
}

bool Draw(const PortState& port, uint64_t hash, uint32_t w, uint32_t h, const uint8_t* rgba,
          std::vector<uint8_t>& out, uint32_t& out_w, uint32_t& out_h, Face face_override) {
    const Slot* slot = nullptr;
    for (const Slot& s : kSlots)
        if (s.hash == hash)
            slot = &s;
    if (slot == nullptr)
        return false;
    std::lock_guard lk(g_draw_mutex);
    const uint32_t k = slot->kind == Kind::Full && (std::min)(w, h) == 16 &&
                       (port.style == 4 || Remapped(port, *slot)) ? 8 : 4;
    out_w = w * k;
    out_h = h * k;
    const int style = port.style;
    const Face face = face_override;
    auto full_prompt = [&](const std::string& label, const char* art, float fill) {
        const float size = (std::min)(out_w, out_h) * fill;
        if (hash != kShoulderHash) {
            out = KeyCap(out_w, out_h, nullptr, out_w / 2.f, out_h / 2.f, size, label, art);
            return;
        }
        const auto icon = KeyCap(out_w, out_h, nullptr, out_w / 2.f, out_h / 2.f, size, label, art);
        const uint32_t left = out_w / (2 * kBlastInsetDivisor), top = out_h / kBlastInsetDivisor;
        const uint32_t pitch = out_w + 2 * left;
        out.assign(size_t(pitch) * (out_h + top) * 4, 0);
        for (uint32_t y = 0; y < out_h; ++y)
            std::copy_n(icon.data() + y * out_w * 4, out_w * 4, out.data() + ((y + top) * pitch + left) * 4);
        out_w = pitch;
        out_h += top;
    };
    std::string key;
    if (style == 4) {
        const auto button = GcButtonOf(port, hash);
        for (size_t i = 0; i < port.key_labels.size(); ++i)
            if (kPromptButtons[i] == button)
                key = port.key_labels[i];
        if (key.empty())
            key = "-";
        if (slot->kind == Kind::Full || face == Face::RightShoulder) {
            // Square cap (the PC menu's key art is square), fitting the narrower side.
            full_prompt(key, nullptr, 0.92f);
            return true;
        }
    }
    const char* overlay_art = nullptr;
    if (face == slot->face && Remapped(port, *slot)) {
        const int input = NativeFor(port, GcButtonOf(port, hash));
        const auto* art = pad_prompt::pad_art(style, input);
        // Team Blast has its own low-profile shoulders. Keep the taller menu
        // artwork for other prompts, including X/Y remapped to a shoulder.
        if (hash == kShoulderHash) {
            const char* name = nullptr;
            switch (input) {
            case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER:
                if (style == 2 || style == 3)
                    name = style == 2 ? "buttons/xbox_blast_lb.png" : "buttons/playstation_blast_l1.png";
                break;
            case PAD_NATIVE_TRIGGER_LEFT:
                name = style == 1 ? "buttons/gamecube_blast_l.png" :
                       style == 2 ? "buttons/xbox_blast_lt.png" : "buttons/playstation_blast_l2.png";
                break;
            case PAD_NATIVE_TRIGGER_RIGHT:
                name = style == 1 ? "buttons/gamecube_blast_r.png" :
                       style == 2 ? "buttons/xbox_blast_rt.png" : "buttons/playstation_blast_r2.png";
                break;
            }
            if (name && sh::PakLoad(name, out, out_w, out_h))
                return true;
        }
        if (hash == kShoulderHash && WideBlastInput(input)) {
            // Fit triggers and legacy pak artwork without the menu padding.
            std::vector<uint8_t> button;
            uint32_t bw = 0, bh = 0;
            if (sh::PakLoad(std::string("menu/buttons/") + art + ".png", button, bw, bh)) {
                const bool trigger = input == PAD_NATIVE_TRIGGER_LEFT || input == PAD_NATIVE_TRIGGER_RIGHT;
                const uint32_t scale = trigger ? 8u : 4u;
                out_w = w * scale;
                out_h = h * scale;
                const uint32_t margin = (style == 2 ? 3u : 2u) * (scale / 4);
                if (FitShoulder(button, bw, bh, out, out_w, out_h, margin, trigger))
                    return true;
            }
        }
        if (slot->kind == Kind::Full) {
            full_prompt("", art, 0.94f);
            return true;
        }
        overlay_art = art;
    }
    if (face == Face::RightShoulder) {
        out = Render(out_w, out_h, nullptr, [&](Gfx& g) { DrawShoulder(g, (float)out_w, (float)out_h, style == 2 ? "RB" : "R1"); });
        return true;
    }
    if (slot->kind == Kind::Full) {
        const float d = (std::min)(out_w, out_h) * 0.94f;
        out = Render(out_w, out_h, nullptr,
                     [&](Gfx& g) { DrawButton(g, out_w / 2.f, out_h / 2.f, d, style, face); });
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
    if (style == 4 || overlay_art)
        out = KeyCap(out_w, out_h, bg.data(), cx, cy, d * 1.05f, key, overlay_art);
    else
        out = Render(out_w, out_h, bg.data(), [&](Gfx& g) { DrawButton(g, cx, cy, d, style, face); });
    return true;
}

// custom\buttons\<style>_<hash>.png: an edited file replaces the drawn icon (any size).
bool ReplaceEditable(uint64_t hash, uint8_t player, uint32_t w, uint32_t h, const uint8_t* rgba,
                     std::vector<uint8_t>& out, uint32_t& out_w, uint32_t& out_h) {
    if (sh::MainExitReplace(w, h, rgba, out, out_w, out_h))  // main menu EXIT card (main_menu_exit.cpp)
        return true;
    if (sh::StageLangReplace(hash, w, h, out, out_w, out_h))  // language changed in a stage (stage_language.cpp)
        return true;
    if (sh::MenuWordsReplace(hash, w, h, rgba, out, out_w, out_h))  // HD menu words (menu_words.cpp)
        return true;
    PortState& port = PortFor(player);
    for (const uint64_t b : kShoulderBacks)
        if (b == hash)
            return ShoulderBack(port, rgba, w, h, out, out_w, out_h);
    if (port.style == 1) {
        for (const Slot& s : kSlots) {
            if (s.hash != hash)
                continue;
            bool handled = false;
            const bool drawn = GameCubeFormation(port, s, w, h, rgba, out, out_w, out_h, &handled);
            if (handled)
                return drawn;
            if (Remapped(port, s))
                return Draw(port, hash, w, h, rgba, out, out_w, out_h, s.face);
        }
        return false;
    }
    if (port.style == 4) {  // keyboard: key caps (no custom/buttons files: keys can be rebound)
        for (const Slot& s : kSlots)
            if (s.hash == hash)
                return Draw(port, hash, w, h, rgba, out, out_w, out_h, s.face);
        return false;
    }
    // menu_east_back outside stages: the round B prompt is Back on East. The player's own art for it
    // (custom\menu_assets\buttons) still wins while East is on its default action.
    if (hash == 0xcb8650ce2252de5bull && port.swap_back && NativeFor(port, PAD_BUTTON_X) == SDL_GAMEPAD_BUTTON_EAST) {
        const char* btn = port.style == 2 ? "buttons/btn_xb_b.png" : "buttons/btn_ps_circle.png";
        if (sh::CustomLoad(std::string("menu_assets/") + btn, out, out_w, out_h))
            return true;
    }
    for (const Slot& s : kSlots)  // remapped in Controles: the real input, no saved file
        if (s.hash == hash && Remapped(port, s))
            return Draw(port, hash, w, h, rgba, out, out_w, out_h, s.face);
    if (hash == kShoulderHash) {
        // Player's file or the pak's art, else the drawn one (saved to custom\buttons to edit).
        bool from_file = false;
        {
            std::lock_guard lk(g_draw_mutex);
            if (!ShoulderArt(port.style, w, h, out, out_w, out_h, &from_file))
                return false;
        }
        if (!from_file) {
            char name[96];
            std::snprintf(name, sizeof name, "buttons/%s_%016llx.png", port.style == 2 ? "xbox" : "playstation",
                          (unsigned long long)hash);
            sh::CustomSave(name, out, out_w, out_h);
        }
        return true;
    }
    const Slot* found = nullptr;
    for (const Slot& s : kSlots)
        if (s.hash == hash)
            found = &s;
    if (found == nullptr)
        return false;
    char name[96];
    std::snprintf(name, sizeof name, "buttons/%s_%016llx.png", port.style == 2 ? "xbox" : "playstation",
                  (unsigned long long)hash);
    if (sh::CustomLoad(name, out, out_w, out_h))
        return true;
    if (!Draw(port, hash, w, h, rgba, out, out_w, out_h, found->face))
        return false;
    sh::CustomSave(name, out, out_w, out_h);
    return true;
}

void RefreshPort(uint32_t port_idx) {
    PortState& port = g_ports[port_idx];
    const unsigned route = g_route[port_idx].load();
    const bool keyboard = (route & 1u) != 0;
    const bool swap = (route & 2u) != 0;
    KeyLabels labels;
    std::array<int, 4> inputs{-2, -2, -2, -2};
    int style = 4;
    {
        std::lock_guard lock{aurora::input::g_GameControllersMutex};
        if (keyboard) {
            for (size_t i = 0; i < labels.size(); ++i)
                labels[i] = KeyNameFor(kPromptButtons[i]);
        } else {
            const int index = PADGetIndexForPort(port_idx);
            style = ResolveStyleForIndex(g_requested_style.load(), index < 0 && port_idx == 0 ? 0 : index);
            u32 count = 0;
            const auto* map = PADGetButtonMappings(port_idx, &count);
            for (u32 j = 0; map && j < count; ++j)
                for (size_t i = 0; i < inputs.size(); ++i)
                    if (uint32_t(map[j].padButton) == kPromptButtons[i])
                        inputs[i] = int(map[j].nativeButton);
        }
    }
    if (style == port.style && swap == port.swap_back && inputs == port.native && labels == port.key_labels)
        return;
    if (style != port.style)
        Log("button icons%s: %s", port_idx == 0 ? "" : " (2P)",
            style == 4 ? "teclado" : style == 2 ? "xbox" : style == 3 ? "playstation" : "gamecube");
    port.style = style;
    port.swap_back = swap;
    port.native = inputs;
    port.key_labels.swap(labels);
    ++port.revision;
}

void RefreshPrompts() {
    RefreshPort(0);
    RefreshPort(1);
}

uint64_t PromptKey(uint64_t hash, uint64_t frame, uint8_t player) {
    if (hash != kShoulderBacks[0] && hash != kShoulderBacks[1] &&
        std::none_of(std::begin(kSlots), std::end(kSlots), [hash](const Slot& s) { return s.hash == hash; }))
        return 0;
    static uint64_t last = ~uint64_t(0);
    static unsigned s_bindings = ~0u, s_layout = ~0u;
    if (frame != last || frame == 0) {
        last = frame;
        // A remap in Controles or a keyboard layout switch redraws the prompts at once.
        const unsigned bindings = pad_prompt::g_bindings_generation.load(), layout = key_prompt::generation();
        if (bindings != s_bindings || layout != s_layout) {
            s_bindings = bindings, s_layout = layout;
            g_refresh.store(true);
        }
        if (g_refresh.exchange(false))
            RefreshPrompts();
    }
    const PortState& port = PortFor(player);
    return (port.revision * 0x9e3779b97f4a7c15ULL) ^ (player != 0u ? 0x517cc1b727220a95ULL : 0ULL);
}

}  // namespace

bool MenuEastIsBackForPort(uint32_t port) {
    if (!g_settings.menu_east_back)
        return false;
    std::lock_guard lock{aurora::input::g_GameControllersMutex};
    const int32_t idx = PADGetIndexForPort(port);
    if (idx < 0)
        return false;
    return ResolveStyleForIndex(g_settings.button_style, idx) >= 2;
}

void ButtonIconsInit() {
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
    gxruntime::gxcore::g_prompt_key = &PromptKey;
}

void RequestButtonIcons() { g_refresh.store(true); }

void ButtonIconsUpdate() {
    g_requested_style.store(g_settings.button_style);
    RequestButtonIcons();
}

void ButtonIconsDevice(uint32_t port, bool keyboard, bool swap_back) {
    if (port >= 2u)
        return;
    // Each port's controller too (index and type): switching pads or reconnecting one redraws its
    // prompts at once instead of on the next once-a-second refresh.
    unsigned pad = 0;
    if (!keyboard) {
        std::lock_guard lock{aurora::input::g_GameControllersMutex};
        if (const int32_t index = PADGetIndexForPort(port); index >= 0)
            pad = (unsigned(index + 1) & 0xFFu) | (unsigned(PADGetControllerTypeForIndex(u32(index))) & 0xFFu) << 8;
    }
    const unsigned route = unsigned(keyboard) | (unsigned(swap_back) << 1) | (pad << 2);
    if (g_route[port].load() != route) {
        g_route[port].store(route);
        RequestButtonIcons();
    }
}

}  // namespace sh
