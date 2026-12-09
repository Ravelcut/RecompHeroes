// HD font: the game's text atlases redrawn at 4x with Nunito (SIL OFL, fonts/Nunito.ttf in
// SonicHeroes.pak).
//
// Menus, dialogs and hints draw their letters into a 512x512 C8 atlas: one letter per 24x24 cell,
// left-aligned, white. Which letter each cell holds is not known here, so each cell is recognised
// against reference letters drawn with Arial (a close match to the game's font, from Windows; on
// Linux the metric-compatible Liberation Sans, SIL OFL, in SonicHeroes.pak): the shapes that could
// be confused (l / I / |) look alike in Nunito too. The recognised letter is then
// drawn with Nunito into the cell of the 4x atlas, centred where the game's letter was, on the same
// baseline and cap height. Cells that are not recognised keep the smoothed original.
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#else
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_surface.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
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

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "platform.h"
#include "runtime.h"

extern "C" void aurora_set_shared_font(const uint8_t* ttf_bytes, uint32_t size);
extern "C" void aurora_pcmenu_invalidate_font();

namespace gxruntime::gxcore {  // gxcore.hpp (not on the runtime's include path)
using HdFontAtlasFn = bool (*)(const std::uint8_t* lo, std::uint32_t width, std::uint32_t height,
                               std::uint8_t* hd4x);
extern HdFontAtlasFn g_hd_font_atlas;
extern unsigned g_texture_replace_generation;
std::vector<std::uint8_t> upscale_ui_4x(const std::uint8_t* rgba, std::uint32_t width, std::uint32_t height);
}  // namespace gxruntime::gxcore

namespace sh {
namespace {
#ifdef _WIN32
using namespace Gdiplus;
#endif

constexpr int kCell = 24, kScale = 4, kHd = kCell * kScale, kAtlas = 512;
constexpr int kFw = 12, kFh = 16;            // recognition feature size
constexpr int kCapTop = 4, kBaseline = 20;   // game letters: cap top row, first row under the baseline
constexpr float kAccept = 0.20f;             // max recognition distance
constexpr int kAw = 6, kAh = 3;              // accent feature size

// Accented letters never shrink under the game's own: its sheets draw E, A, O under the accent 15 rows
// of the 18 of H (the accent goes up into the rows its quads cut) and e, a, o not shrunk at all. Under
// that, the accent's top is cut instead (it was: "É" as small as the lowercase, 0.76 of H).
float AccentFloor(int code) {
    const bool upper = (code >= 0xC0 && code <= 0xDE && code != 0xD7) || code == 0x152 || code == 0x160 ||
                       code == 0x17D || code == 0x178;
    const bool lower = (code >= 0xDF && code <= 0xFF && code != 0xF7) || code == 0x153 || code == 0x161 ||
                       code == 0x17E;
    return upper ? 15.f / 18.f : lower ? 1.f : 0.f;
}

// Shape cues the 12x16 average blurs: how open the right side is at mid height (C, G, e against
// O, Q, o) and the mark above the letter (é è ê ë, dots), sampled on its own box and sorted by
// its shape (the game's thick acute is closer to Arial's circumflex than to its thin acute in
// the area average alone: "êxito").
enum AccentKind : uint8_t { kAccDot, kAccAcute, kAccGrave, kAccCirc, kAccCaron, kAccRing, kAccFlat, kAccDiaer };
struct Cues {
    float openR;          // mid-height rows with no ink in the right 30% (0..1)
    bool acc;             // ink, an empty row, then the letter (in the top half)
    AccentKind kind;      // that top ink's shape
    float a[kAw * kAh];   // that top ink, area average over its own box
};

struct Ref {
    wchar_t ch;
    float f[kFw * kFh];
    Cues cue;
    int top, bottom, width;  // ink rows relative to the cap top, ink width
    bool desc;               // ink under the baseline (g, p, Q, ...)
};

std::once_flag g_once;
bool g_ready = false;
std::vector<Ref> g_refs;
#ifdef _WIN32
std::vector<uint8_t> g_font_bytes;
std::unique_ptr<PrivateFontCollection> g_fonts;
std::unique_ptr<FontFamily> g_nunito;
#endif
float g_capH = 1.f, g_base = 0.f;  // Nunito 'H' at em 100: cap height, baseline
std::mutex g_mutex;
std::unordered_map<uint64_t, int> g_class;                    // cell mask hash -> letter (or -1)
std::unordered_map<uint64_t, std::vector<uint8_t>> g_drawn;   // (letter, ink span) -> 96x96 alpha

struct SharedFontEntry {
    std::string name;
    std::string path;
    bool built_in = true;
};
std::mutex g_font_list_mutex;
std::vector<SharedFontEntry> g_font_entries;
bool g_font_list_scanned = false;
std::string g_loaded_font_name;

bool EqualsIgnoreCase(const std::string& a, const std::string& b) {
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    return true;
}

void EnsureFontList() {
    std::lock_guard lk(g_font_list_mutex);
    if (g_font_list_scanned)
        return;
    g_font_list_scanned = true;
    g_font_entries.push_back({"Nunito", "fonts/Nunito.ttf", true});
    g_font_entries.push_back({"Liberation Sans Bold", "fonts/LiberationSans-Bold.ttf", true});
    g_font_entries.push_back({"Liberation Sans", "fonts/LiberationSans-Regular.ttf", true});

    const std::filesystem::path dir = plat::ExeDir() / "custom" / "fonts";
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec))
        return;
    std::vector<SharedFontEntry> custom;
    for (const auto& ent : std::filesystem::directory_iterator(dir, ec)) {
        if (!ent.is_regular_file(ec))
            continue;
        std::string ext = ent.path().extension().string();
        for (char& ch : ext)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        if (ext != ".ttf" && ext != ".otf")
            continue;
        std::string stem = ent.path().stem().string();
        if (stem.empty())
            continue;
        bool dup = false;
        for (const SharedFontEntry& e : g_font_entries)
            if (EqualsIgnoreCase(e.name, stem)) {
                dup = true;
                break;
            }
        if (!dup)
            custom.push_back({std::move(stem), ent.path().string(), false});
    }
    std::sort(custom.begin(), custom.end(),
              [](const SharedFontEntry& a, const SharedFontEntry& b) { return a.name < b.name; });
    for (SharedFontEntry& e : custom)
        g_font_entries.push_back(std::move(e));
}

bool ReadFontBytes(const SharedFontEntry& e, std::vector<uint8_t>& out) {
    out.clear();
    if (e.built_in) {
#ifndef _WIN32
        if (e.path == "fonts/Nunito.ttf") {
            if (PakFile("fonts/Nunito-Regular.ttf", out) && !out.empty())
                return true;
            out.clear();
        }
#endif
        return PakFile(e.path, out) && !out.empty();
    }
    std::ifstream in(e.path, std::ios::binary | std::ios::ate);
    if (!in)
        return false;
    const auto sz = in.tellg();
    if (sz <= 0)
        return false;
    out.resize(static_cast<size_t>(sz));
    in.seekg(0);
    return bool(in.read(reinterpret_cast<char*>(out.data()), sz));
}

// Ink mask (alpha > threshold) -> bounding box and a kFw x kFh feature (area average).
bool Feature(const uint8_t* m, int w, int h, float* f, int& x0, int& y0, int& x1, int& y1) {
    x0 = w, y0 = h, x1 = -1, y1 = -1;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            if (m[y * w + x])
                x0 = std::min(x0, x), y0 = std::min(y0, y), x1 = std::max(x1, x), y1 = std::max(y1, y);
    if (x1 < 0)
        return false;
    const int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
    for (int j = 0; j < kFh; ++j)
        for (int i = 0; i < kFw; ++i) {
            float acc = 0.f;
            for (int sy = 0; sy < 4; ++sy)
                for (int sx = 0; sx < 4; ++sx) {
                    const int px = x0 + std::min(bw - 1, int((i + (sx + 0.5f) / 4.f) * bw / kFw));
                    const int py = y0 + std::min(bh - 1, int((j + (sy + 0.5f) / 4.f) * bh / kFh));
                    acc += m[py * w + px] ? 1.f : 0.f;
                }
            f[j * kFw + i] = acc / 16.f;
        }
    return true;
}

void Cue(const uint8_t* m, int w, int x0, int y0, int x1, int y1, Cues& c) {
    const int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
    auto rowInk = [&](int y, int xa, int xb) {
        for (int x = xa; x <= xb; ++x)
            if (m[y * w + x])
                return true;
        return false;
    };
    int open = 0, rows = 0;
    for (int y = y0 + bh * 35 / 100; y <= y0 + bh * 65 / 100; ++y, ++rows)
        open += !rowInk(y, x0 + bw * 7 / 10, x1);
    c.openR = rows > 0 ? float(open) / float(rows) : 0.f;
    c.acc = false;
    int gap = -1;
    for (int y = y0 + 1; y <= y0 + bh / 2 && gap < 0; ++y)
        if (!rowInk(y, x0, x1))
            gap = y;
    if (gap < 0)
        return;
    int ax0 = x1, ax1 = x0;
    for (int y = y0; y < gap; ++y)
        for (int x = x0; x <= x1; ++x)
            if (m[y * w + x])
                ax0 = std::min(ax0, x), ax1 = std::max(ax1, x);
    const int aw = ax1 - ax0 + 1, ah = gap - y0;
    c.acc = true;
    // Shape: two marks side by side (an empty column through it), apex on top (^) or below (caron),
    // a loop (ring), wide and low (tilde), else the slope of its row centres (acute rises to the
    // right) or a dot.
    auto runs = [&](int y) {
        int n = 0;
        for (int x = ax0; x <= ax1; ++x)
            n += m[y * w + x] && (x == ax0 || !m[y * w + x - 1]);
        return n;
    };
    auto centre = [&](int y) {
        int s = 0, n = 0;
        for (int x = ax0; x <= ax1; ++x)
            if (m[y * w + x])
                s += x, ++n;
        return n > 0 ? float(s) / float(n) : 0.f;
    };
    bool emptyCol = false;
    for (int x = ax0; x <= ax1 && !emptyCol; ++x) {
        bool ink = false;
        for (int y = y0; y < gap; ++y)
            ink |= m[y * w + x] != 0;
        emptyCol = !ink;
    }
    const int rTop = runs(y0), rBot = runs(gap - 1);
    int rMax = 0;
    for (int y = y0; y < gap; ++y)
        rMax = std::max(rMax, runs(y));
    const float slope = ah > 1 ? (centre(gap - 1) - centre(y0)) / float(ah - 1) : 0.f;
    c.kind = emptyCol                                     ? kAccDiaer
             : rTop == 1 && rBot >= 2                     ? kAccCirc
             : rTop >= 2 && rBot == 1                     ? kAccCaron
             : ah >= 3 && rTop == 1 && rBot == 1 && rMax >= 2 ? kAccRing
             : aw * 2 > ah * 3                            ? kAccFlat
             : slope <= -0.3f                             ? kAccAcute
             : slope >= 0.3f                              ? kAccGrave
                                                          : kAccDot;
    for (int j = 0; j < kAh; ++j)
        for (int i = 0; i < kAw; ++i) {
            float acc = 0.f;
            for (int sy = 0; sy < 4; ++sy)
                for (int sx = 0; sx < 4; ++sx) {
                    const int px = ax0 + std::min(aw - 1, int((i + (sx + 0.5f) / 4.f) * aw / kAw));
                    const int py = y0 + std::min(ah - 1, int((j + (sy + 0.5f) / 4.f) * ah / kAh));
                    acc += m[py * w + px] ? 1.f : 0.f;
                }
            c.a[j * kAw + i] = acc / 16.f;
        }
}

float CueDist(const Cues& a, const Cues& b) {
    // Openness only counts past a dead zone (C against Q / O); small differences are just how
    // each font draws s, e, E.
    float d = 0.15f * std::max(0.f, std::abs(a.openR - b.openR) - 0.3f);
    if (a.acc != b.acc)
        return d + 0.05f;
    if (a.acc) {
        if (a.kind != b.kind)
            d += 0.15f;
        float s = 0.f;
        for (int k = 0; k < kAw * kAh; ++k)
            s += (a.a[k] - b.a[k]) * (a.a[k] - b.a[k]);
        d += 0.1f * s / (kAw * kAh);  // light: the game's marks are thicker than Arial's
    }
    return d;
}

#ifdef _WIN32
// Reference letters: Arial regular and bold at the sizes around the game's.
void BuildRefs() {
    FontFamily arial(L"Arial");
    if (!arial.IsAvailable())
        return;
    std::wstring set;
    for (wchar_t c = 0x21; c < 0x7F; ++c)
        set += c;
    for (wchar_t c = 0xA1; c <= 0xFF; ++c)
        if (c != 0xAD)
            set += c;
    set += L"Œœ€‘’“”„…–—";
    constexpr int kB = 48;
    for (int style : {FontStyleRegular, FontStyleBold})
        for (int size = 19; size <= 22; ++size) {
            Font font(&arial, float(size), style, UnitPixel);
            auto draw = [&](wchar_t ch, std::vector<uint8_t>& m) {
                Bitmap bmp(kB, kB, PixelFormat32bppARGB);
                Graphics g(&bmp);
                g.SetTextRenderingHint(TextRenderingHintAntiAlias);
                g.Clear(Color(0, 0, 0, 0));
                SolidBrush white(Color(255, 255, 255, 255));
                const wchar_t s[2] = {ch, 0};
                g.DrawString(s, 1, &font, PointF(6.f, 4.f), &white);
                m.assign(kB * kB, 0);
                BitmapData d;
                Rect r(0, 0, kB, kB);
                if (bmp.LockBits(&r, ImageLockModeRead, PixelFormat32bppARGB, &d) != Ok)
                    return;
                for (int y = 0; y < kB; ++y)
                    for (int x = 0; x < kB; ++x)
                        m[y * kB + x] = static_cast<const uint8_t*>(d.Scan0)[y * d.Stride + x * 4 + 3] > 110;
                bmp.UnlockBits(&d);
            };
            std::vector<uint8_t> m;
            float f[kFw * kFh];
            int x0, y0, x1, y1;
            draw(L'H', m);
            if (!Feature(m.data(), kB, kB, f, x0, y0, x1, y1))
                continue;
            const int cap = y0, base = y1;
            for (wchar_t ch : set) {
                draw(ch, m);
                Ref r;
                if (!Feature(m.data(), kB, kB, r.f, x0, y0, x1, y1))
                    continue;
                r.ch = ch, r.top = y0 - cap, r.bottom = y1 - cap, r.width = x1 - x0 + 1;
                r.desc = y1 > base + 1;
                Cue(m.data(), kB, x0, y0, x1, y1, r.cue);
                g_refs.push_back(r);
            }
        }
}

bool LoadOutputFontLocked(const std::vector<uint8_t>& bytes, const std::string& label) {
    if (bytes.empty())
        return false;
    std::vector<uint8_t> tmp_bytes = bytes;
    auto fonts = std::make_unique<PrivateFontCollection>();
    if (fonts->AddMemoryFont(tmp_bytes.data(), INT(tmp_bytes.size())) != Ok || fonts->GetFamilyCount() < 1) {
        Log("hd font: %s no se pudo cargar en GDI+", label.c_str());
        return false;
    }
    auto fam = std::make_unique<FontFamily>();
    INT found = 0;
    fonts->GetFamilies(1, fam.get(), &found);
    if (found < 1)
        return false;
    GraphicsPath p(FillModeWinding);
    p.AddString(L"H", 1, fam.get(), FontStyleRegular, 100.f, PointF(0, 0), StringFormat::GenericTypographic());
    RectF b;
    p.GetBounds(&b);
    if (b.Height <= 1.f)
        return false;
    g_drawn.clear();
    g_font_bytes = std::move(tmp_bytes);
    g_fonts = std::move(fonts);
    g_nunito = std::move(fam);
    g_capH = b.Height;
    g_base = b.Y + b.Height;
    g_ready = !g_refs.empty() && g_capH > 1.f;
    g_loaded_font_name = label;
    return true;
}

void Init() {
    static ULONG_PTR token = 0;
    GdiplusStartupInput in;
    if (GdiplusStartup(&token, &in, nullptr) != Ok)
        return;
    BuildRefs();
    EnsureFontList();
    int idx = 0;
    {
        std::lock_guard lk(g_font_list_mutex);
        for (size_t i = 0; i < g_font_entries.size(); ++i)
            if (EqualsIgnoreCase(g_font_entries[i].name, g_settings.font_name)) {
                idx = int(i);
                break;
            }
    }
    SharedFontEntry entry;
    {
        std::lock_guard lk(g_font_list_mutex);
        if (!g_font_entries.empty())
            entry = g_font_entries[size_t(idx)];
    }
    std::vector<uint8_t> bytes;
    if (!ReadFontBytes(entry, bytes)) {
        std::lock_guard lk(g_font_list_mutex);
        if (!g_font_entries.empty()) {
            entry = g_font_entries[0];
            ReadFontBytes(entry, bytes);
        }
    }
    {
        std::lock_guard lock(g_mutex);
        LoadOutputFontLocked(bytes, entry.name);
    }
    if (!bytes.empty())
        aurora_set_shared_font(bytes.data(), uint32_t(bytes.size()));
    Log("hd font: %s, %zu letras de referencia%s", entry.name.c_str(), g_refs.size(),
        g_ready ? "" : " (Arial no disponible)");
}
#else
// Linux: the same pieces through stb_truetype (ImGui's copy, compiled static in this file).
// Outlines in GDI+ path coordinates (y down, origin at the left / top of the em box), flattened
// and filled with the non-zero rule as FillModeWinding does (Nunito is a variable font: its
// overlapping contours must not cancel out). Pixel i covers [i, i + 1] (PixelOffsetModeHalf).
struct PathV {
    uint8_t type;
    float x, y, cx, cy, cx1, cy1;
};
struct TtFont {
    std::vector<uint8_t> bytes;
    stbtt_fontinfo info{};
};
struct Box {
    float x = 0.f, y = 0.f, w = 0.f, h = 0.f;
};
TtFont g_nunito;

bool TtLoad(TtFont& f) {
    return !f.bytes.empty() && stbtt_InitFont(&f.info, f.bytes.data(), stbtt_GetFontOffsetForIndex(f.bytes.data(), 0)) != 0;
}

// Liberation Sans as Arial vertically (font units, both 2048 per em): Arial's capitals and digits
// are 1466 tall, Liberation's 1409; Arial's ascenders (b d l ...) end at that same 1466, Liberation's
// at 1484. Without this I and l, which Arial draws the same height (the game's l / I cells look
// alike too), differ by a pixel and the game's I came out as l ("lnicio"); Liberation's t, shorter
// against the cap height than Arial's 1409, came out as f or not at all.
float ArialY(float y, int cp, float yMax) {
    const bool upper = (cp >= '0' && cp <= '9') || (cp >= 'A' && cp <= 'Z') || (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7) ||
                       cp == 0x152 || cp == 0x20AC;
    if (upper)
        return y * (1466.f / 1409.f);
    const bool lower = (cp >= 'a' && cp <= 'z') || (cp >= 0xDF && cp <= 0xFF && cp != 0xF7) || cp == 0x153;
    if (lower && yMax > 1400.f && y > 1082.f)
        return 1082.f + (y - 1082.f) * ((1466.f - 1082.f) / (1484.f - 1082.f));
    if (lower && yMax > 1200.f && y > 1082.f)  // t: Arial's ends at 1409, Liberation's at 1324
        return 1082.f + (y - 1082.f) * ((1409.f - 1082.f) / (yMax - 1082.f));
    return y;
}

// The glyph at emPx pixels per em; (ox, oy) = left of the origin, top of the cell ascent. arial:
// Liberation reshaped to Arial's heights (ArialY).
std::vector<PathV> TtGlyph(const TtFont& f, int cp, float emPx, float ox, float oy, bool arial = false) {
    std::vector<PathV> out;
    const int g = stbtt_FindGlyphIndex(&f.info, cp);
    if (g == 0)
        return out;
    stbtt_vertex* v = nullptr;
    const int n = stbtt_GetGlyphShape(&f.info, g, &v);
    const float s = stbtt_ScaleForMappingEmToPixels(&f.info, emPx);
    int asc = 0, desc = 0, gap = 0;
    stbtt_GetFontVMetrics(&f.info, &asc, &desc, &gap);
    const float base = oy + float(asc) * s;
    int gx0 = 0, gy0 = 0, gx1 = 0, gy1 = 0;
    stbtt_GetGlyphBox(&f.info, g, &gx0, &gy0, &gx1, &gy1);
    auto Y = [&](short y) { return base - (arial ? ArialY(float(y), cp, float(gy1)) : float(y)) * s; };
    for (int i = 0; i < n; ++i)
        out.push_back({v[i].type, ox + v[i].x * s, Y(v[i].y), ox + v[i].cx * s, Y(v[i].cy), ox + v[i].cx1 * s, Y(v[i].cy1)});
    if (v != nullptr)
        stbtt_FreeShape(&f.info, v);
    return out;
}

// Curves into polylines (error under ~0.05 px), one point list per contour.
void TtFlatten(const std::vector<PathV>& p, std::vector<stbtt__point>& pts, std::vector<int>& counts) {
    float px = 0.f, py = 0.f;
    auto add = [&](float x, float y) {
        pts.push_back({x, y});
        ++counts.back();
    };
    auto steps = [](float d) { return std::clamp(int(std::ceil(std::sqrt(d / 0.4f))), 1, 64); };
    for (const PathV& v : p) {
        if (v.type == STBTT_vmove) {
            counts.push_back(0);
            add(v.x, v.y);
        } else if (counts.empty()) {
            continue;
        } else if (v.type == STBTT_vline) {
            add(v.x, v.y);
        } else if (v.type == STBTT_vcurve) {
            const int n = steps(std::hypot(px - 2.f * v.cx + v.x, py - 2.f * v.cy + v.y));
            for (int i = 1; i <= n; ++i) {
                const float t = float(i) / float(n), u = 1.f - t;
                add(u * u * px + 2.f * u * t * v.cx + t * t * v.x, u * u * py + 2.f * u * t * v.cy + t * t * v.y);
            }
        } else if (v.type == STBTT_vcubic) {
            const float d = std::max(std::hypot(px - 2.f * v.cx + v.cx1, py - 2.f * v.cy + v.cy1),
                                     std::hypot(v.cx - 2.f * v.cx1 + v.x, v.cy - 2.f * v.cy1 + v.y));
            const int n = steps(1.5f * d);
            for (int i = 1; i <= n; ++i) {
                const float t = float(i) / float(n), u = 1.f - t;
                add(u * u * u * px + 3.f * u * u * t * v.cx + 3.f * u * t * t * v.cx1 + t * t * t * v.x,
                    u * u * u * py + 3.f * u * u * t * v.cy + 3.f * u * t * t * v.cy1 + t * t * t * v.y);
            }
        }
        px = v.x, py = v.y;
    }
}

// Tight bounds (GraphicsPath::GetBounds).
Box TtBounds(const std::vector<PathV>& p) {
    std::vector<stbtt__point> pts;
    std::vector<int> counts;
    TtFlatten(p, pts, counts);
    Box b;
    if (pts.empty())
        return b;
    float x0 = pts[0].x, y0 = pts[0].y, x1 = x0, y1 = y0;
    for (const stbtt__point& q : pts)
        x0 = std::min(x0, q.x), y0 = std::min(y0, q.y), x1 = std::max(x1, q.x), y1 = std::max(y1, q.y);
    b.x = x0, b.y = y0, b.w = x1 - x0, b.h = y1 - y0;
    return b;
}

// Antialiased fill into a W x H alpha buffer.
void TtFill(const std::vector<PathV>& p, int W, int H, uint8_t* out) {
    std::vector<stbtt__point> pts;
    std::vector<int> counts;
    TtFlatten(p, pts, counts);
    if (pts.empty())
        return;
    stbtt__bitmap bm{W, H, W, out};
    stbtt__rasterize(&bm, pts.data(), counts.data(), int(counts.size()), 1.f, 1.f, 0.f, 0.f, 0, 0, 0, nullptr);
}

// Liberation Sans (metric-compatible with Arial, SIL OFL) from SonicHeroes.pak, else the system's.
bool LoadRefFont(const char* file, TtFont& f) {
    if (PakFile(std::string("fonts/") + file, f.bytes) && TtLoad(f))
        return true;
    static const char* const kDirs[] = {"/usr/share/fonts/liberation-sans-fonts/", "/usr/share/fonts/liberation-sans/",
                                        "/usr/share/fonts/truetype/liberation/", "/usr/share/fonts/truetype/liberation2/",
                                        "/usr/share/fonts/liberation/", "/usr/share/fonts/TTF/",
                                        "/usr/local/share/fonts/liberation-sans-fonts/"};
    for (const char* dir : kDirs) {
        FILE* fp = std::fopen((std::string(dir) + file).c_str(), "rb");
        if (fp == nullptr)
            continue;
        f.bytes.clear();
        uint8_t buf[65536];
        for (size_t n; (n = std::fread(buf, 1, sizeof(buf), fp)) > 0;)
            f.bytes.insert(f.bytes.end(), buf, buf + n);
        std::fclose(fp);
        if (TtLoad(f)) {
            Log("hd font: %s no esta en SonicHeroes.pak, usando %s%s", file, dir, file);
            return true;
        }
    }
    Log("hd font: %s no encontrada (ni en SonicHeroes.pak ni en el sistema)", file);
    return false;
}

// Reference letters: Liberation Sans regular and bold at the sizes around the game's, drawn as
// GDI+ DrawString does (PointF(6, 4), 1/6 em of leading space, pixel centres on integers).
void BuildRefs() {
    static TtFont fonts[2];
    if (!LoadRefFont("LiberationSans-Regular.ttf", fonts[0]) || !LoadRefFont("LiberationSans-Bold.ttf", fonts[1]))
        return;
    std::wstring set;
    for (wchar_t c = 0x21; c < 0x7F; ++c)
        set += c;
    for (wchar_t c = 0xA1; c <= 0xFF; ++c)
        if (c != 0xAD)
            set += c;
    set += L"Œœ€‘’“”„…–—";
    constexpr int kB = 48;
    // Each size also at a few subpixel offsets: which pixels pass the threshold at an edge depends on
    // where the outline falls, and GDI+'s exact placement and gamma are not reproduced; the closest
    // of them stands in for Arial's mask (one size alone left t and a against the limit).
    static const float kPhase[][2] = {{0.f, 0.f}, {0.5f, 0.f}, {0.f, 0.5f}, {0.5f, 0.5f}, {0.25f, 0.25f}, {0.75f, 0.75f}};
    constexpr int phases = 6;
    for (const TtFont& tf : fonts)
        for (int size = 19; size <= 22; ++size)
        for (int ph = 0; ph < phases; ++ph) {
            std::vector<uint8_t> a(kB * kB);
            auto draw = [&](wchar_t ch, std::vector<uint8_t>& m) {
                std::fill(a.begin(), a.end(), uint8_t(0));
                TtFill(TtGlyph(tf, int(ch), float(size), 6.f + float(size) / 6.f + 0.5f + kPhase[ph][0],
                               4.f + 0.5f + kPhase[ph][1], true),
                       kB, kB, a.data());
                m.assign(kB * kB, 0);
                for (int i = 0; i < kB * kB; ++i)
                    m[i] = a[i] > 110;
            };
            std::vector<uint8_t> m;
            float f[kFw * kFh];
            int x0, y0, x1, y1;
            draw(L'H', m);
            if (!Feature(m.data(), kB, kB, f, x0, y0, x1, y1))
                continue;
            const int cap = y0, base = y1;
            for (wchar_t ch : set) {
                draw(ch, m);
                Ref r;
                if (!Feature(m.data(), kB, kB, r.f, x0, y0, x1, y1))
                    continue;
                r.ch = ch, r.top = y0 - cap, r.bottom = y1 - cap, r.width = x1 - x0 + 1;
                r.desc = y1 > base + 1;
                Cue(m.data(), kB, x0, y0, x1, y1, r.cue);
                g_refs.push_back(r);
            }
        }
}

bool LoadOutputFontLocked(const std::vector<uint8_t>& bytes, const std::string& label) {
    g_drawn.clear();
    g_ready = false;
    if (bytes.empty())
        return false;
    TtFont next;
    next.bytes = bytes;
    if (!TtLoad(next)) {
        Log("hd font: %s no se pudo cargar", label.c_str());
        return false;
    }
    const Box b = TtBounds(TtGlyph(next, 'H', 100.f, 0.f, 0.f));
    if (b.h <= 1.f)
        return false;
    g_nunito = std::move(next);
    g_capH = b.h;
    g_base = b.y + b.h;
    g_ready = !g_refs.empty() && g_capH > 1.f;
    g_loaded_font_name = label;
    return true;
}

void Init() {
    BuildRefs();
    EnsureFontList();
    int idx = 0;
    {
        std::lock_guard lk(g_font_list_mutex);
        for (size_t i = 0; i < g_font_entries.size(); ++i)
            if (EqualsIgnoreCase(g_font_entries[i].name, g_settings.font_name)) {
                idx = int(i);
                break;
            }
    }
    SharedFontEntry entry;
    {
        std::lock_guard lk(g_font_list_mutex);
        if (!g_font_entries.empty())
            entry = g_font_entries[size_t(idx)];
    }
    std::vector<uint8_t> bytes;
    if (!ReadFontBytes(entry, bytes)) {
        std::lock_guard lk(g_font_list_mutex);
        if (!g_font_entries.empty()) {
            entry = g_font_entries[0];
            ReadFontBytes(entry, bytes);
        }
    }
    {
        std::lock_guard lock(g_mutex);
        LoadOutputFontLocked(bytes, entry.name);
    }
    if (!bytes.empty())
        aurora_set_shared_font(bytes.data(), uint32_t(bytes.size()));
    Log("hd font: %s, %zu letras de referencia%s", entry.name.c_str(), g_refs.size(),
        g_ready ? "" : " (Liberation Sans no disponible)");
}
#endif

int Classify(const uint8_t* mask, int& x0, int& x1) {
    float f[kFw * kFh];
    int y0, y1;
    if (!Feature(mask, kCell, kCell, f, x0, y0, x1, y1))
        return -1;
    uint64_t h = 1469598103934665603ull;
    for (int i = 0; i < kCell * kCell; ++i)
        h = (h ^ mask[i]) * 1099511628211ull;
    if (auto it = g_class.find(h); it != g_class.end())
        return it->second;
    // A solid block (cursor / box) is not a letter.
    int ink = 0;
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
            ink += mask[y * kCell + x];
    const int bw = x1 - x0 + 1, bh = y1 - y0 + 1;
    Cues cue;
    Cue(mask, kCell, x0, y0, x1, y1, cue);
    int best = -1;
    float bestD = 1e9f;
    if (!(bw > 6 && bh > 6 && ink > bw * bh * 85 / 100)) {
        for (size_t i = 0; i < g_refs.size(); ++i) {
            const Ref& r = g_refs[i];
            // C is not Q, o is not p. Ink one row lower than round letters reach (the game's Q tail,
            // its comma) may or may not be a descender in Arial: both kinds are compared then.
            if (y1 != kBaseline + 1 && r.desc != (y1 > kBaseline))
                continue;
            // The other terms only add: stop once the shape alone is past the best so far.
            const float lim = bestD * (kFw * kFh);
            float d = 0.f;
            for (int k = 0; k < kFw * kFh && (d <= lim || (k & 15) != 0); ++k)
                d += (f[k] - r.f[k]) * (f[k] - r.f[k]);
            if (d > lim)
                continue;
            d = d / (kFw * kFh) + 0.02f * std::abs((y0 - kCapTop) - r.top) +
                0.03f * std::abs((y1 - kCapTop) - r.bottom) + 0.01f * std::abs(bw - r.width) +
                CueDist(cue, r.cue);
            if (d < bestD)
                bestD = d, best = int(i);
        }
    }
    // The game's comma is a slanted block unlike Arial's (0.25 away): small enough that only a comma
    // comes that close, so it gets more room.
    const float accept = best >= 0 && g_refs[best].ch == ',' && bh <= 6 && bw <= 5 ? 0.35f : kAccept;
    int code = best >= 0 && bestD <= accept ? int(g_refs[best].ch) : -1;
    // I and l are the same plain bar in Arial (same height too), so the shape cannot tell them apart
    // and l came out as I ("Volver", "Slot"). The game's font draws I 2 px wide and l 3 px wide:
    // a solid bar goes by its width.
    if ((code == 'I' || code == 'l') && bw <= 4 && ink == bw * bh)
        code = bw >= 3 ? 'l' : 'I';
    static FILE* s_log = std::getenv("SH_PACK_LOG") ? std::fopen("hd_font_log.txt", "w") : nullptr;
    if (s_log != nullptr) {
        std::fprintf(s_log, "cell -> U+%04X dist %.4f%s y %d-%d x %d-%d\n", best >= 0 ? unsigned(g_refs[best].ch) : 0u, bestD,
                     code < 0 ? " (original)" : "", y0, y1, x0, x1);
        std::fflush(s_log);
    }
    g_class.emplace(h, code);
    return code;
}

// The letter drawn with Nunito in a 96x96 cell: centred on the game letter's ink span [x0, x1]
// (low-res columns), same cap height and baseline, squeezed if wider than that span allows.
// cw x ch low-res box (cap top / baseline rows in it), drawn at 4x. Ink stays inside 4x rows
// [topHd, botHd] (0 = the whole box): accents above shrink the letter about the baseline, as the
// game's font does with its accented capitals; descenders below only shorten the part under the
// baseline (j, g, ¡), so the letter keeps its size.
#ifdef _WIN32
const std::vector<uint8_t>& Draw(int code, int x0, int x1, int capTop = kCapTop, int baseline = kBaseline,
                                 int cw = kCell, int ch = kCell, int topHd = 0, int botHd = 0) {
    // (the limits are fixed per kind of texture: one bit tells them apart)
    const uint64_t key = (uint64_t(topHd != 0) << 63) | (uint64_t(code) << 40) | (uint64_t(x0) << 32) |
                         (uint64_t(x1) << 24) | (uint64_t(capTop) << 18) | (uint64_t(baseline) << 12) |
                         (uint64_t(cw) << 6) | uint64_t(ch);
    if (auto it = g_drawn.find(key); it != g_drawn.end())
        return it->second;
    const int W = cw * kScale, H = ch * kScale;
    std::vector<uint8_t> a(size_t(W) * H, 0);
    GraphicsPath p(FillModeWinding);  // variable font: overlapping contours must not cancel out
    // Nunito's l ends in a tail to the right; the game's l is a plain bar and its quad only as wide:
    // the tail was cut and the stem, centred with it, half cut too (a hairline). l is drawn as
    // Nunito's I (a plain bar) stretched up to the height of its l.
    const wchar_t s[2] = {wchar_t(code == 'l' ? 'I' : code), 0};
    p.AddString(s, 1, g_nunito.get(), FontStyleRegular, 100.f, PointF(0, 0), StringFormat::GenericTypographic());
    RectF b;
    p.GetBounds(&b);
    if (code == 'l' && b.Height > 0.f) {
        GraphicsPath l(FillModeWinding);
        l.AddString(L"l", 1, g_nunito.get(), FontStyleRegular, 100.f, PointF(0, 0), StringFormat::GenericTypographic());
        RectF lb;
        l.GetBounds(&lb);
        if (lb.Y < b.Y) {
            Matrix st;
            st.Translate(0.f, g_base);
            st.Scale(1.f, (g_base - lb.Y) / (g_base - b.Y));
            st.Translate(0.f, -g_base);
            p.Transform(&st);
            p.GetBounds(&b);
        }
    }
    if (b.Width > 0.f && b.Height > 0.f) {
        const float scale = float((baseline - capTop) * kScale) / g_capH;
        // The game spaces letters by its own widths and its quads end about where its ink does:
        // a wider letter is squeezed into that ink (w lost its sides past it). Thin letters (l, i, !)
        // get up to 1 px of bleed each side so their stroke is not squeezed to a hairline. Nunito
        // runs narrower than the game's letters: those are widened a little towards its ink, or
        // the gaps between letters look too wide.
        const int inkPx = x1 - x0 + 1;
        const float natural = b.Width * scale;
        const float inkW = float(inkPx) * kScale;
        const float span = inkPx <= 5 ? inkW + 2.f * kScale : inkW;
        const float sx = natural < inkW ? std::min(inkW / natural, 1.12f) : std::min(1.f, span / natural);
        const float cx = (x0 + x1 + 1) * 0.5f * kScale, base = float(baseline * kScale);
        const float topLim = topHd > 0 ? float(topHd) : 1.f;
        const float botLim = botHd > 0 ? float(botHd) : H - 1.f;
        // Accents: shrink about the baseline until the top fits. A letter without accent that is
        // only too tall (Nunito's l, d, b, k rise above its capitals) is squeezed in height alone:
        // shrinking it whole left l as a thin bar the height of an I.
        const float top = base + (b.Y - g_base) * scale;
        float k = 1.f;
        if (top < topLim)
            k = (base - topLim) / (base - top);
        if (code >= 0x80)
            k = std::max(k, std::min(1.f, AccentFloor(code)));
        Matrix mx;
        mx.Translate(cx, base);
        const float kx = code < 0x80 ? 1.f : k;
        mx.Scale(scale * sx * kx, scale * k);
        mx.Translate(-(b.X + b.Width * 0.5f), -g_base);
        p.Transform(&mx);
        // Descenders: squeeze only what is under the baseline (control points included, so the
        // curves stay inside too).
        if (const INT n = p.GetPointCount(); n > 0) {
            std::vector<PointF> pts(static_cast<size_t>(n));
            std::vector<BYTE> types(static_cast<size_t>(n));
            p.GetPathPoints(pts.data(), n);
            p.GetPathTypes(types.data(), n);
            float bottom = base;
            for (const PointF& q : pts)
                bottom = std::max(bottom, q.Y);
            if (bottom > botLim) {
                const float f = (botLim - base) / (bottom - base);
                for (PointF& q : pts)
                    if (q.Y > base)
                        q.Y = base + (q.Y - base) * f;
                GraphicsPath squeezed(pts.data(), types.data(), n, FillModeWinding);
                p.Reset();
                p.AddPath(&squeezed, FALSE);
            }
        }
        Bitmap bmp(W, H, PixelFormat32bppARGB);
        Graphics g(&bmp);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.Clear(Color(0, 0, 0, 0));
        SolidBrush white(Color(255, 255, 255, 255));
        g.FillPath(&white, &p);
        BitmapData d;
        Rect r(0, 0, W, H);
        if (bmp.LockBits(&r, ImageLockModeRead, PixelFormat32bppARGB, &d) == Ok) {
            for (int y = 0; y < H; ++y)
                for (int x = 0; x < W; ++x)
                    a[size_t(y) * W + x] = static_cast<const uint8_t*>(d.Scan0)[y * d.Stride + x * 4 + 3];
            bmp.UnlockBits(&d);
        }
    }
    return g_drawn.emplace(key, std::move(a)).first->second;
}
#else
const std::vector<uint8_t>& Draw(int code, int x0, int x1, int capTop = kCapTop, int baseline = kBaseline,
                                 int cw = kCell, int ch = kCell, int topHd = 0, int botHd = 0) {
    // (the limits are fixed per kind of texture: one bit tells them apart)
    const uint64_t key = (uint64_t(topHd != 0) << 63) | (uint64_t(code) << 40) | (uint64_t(x0) << 32) |
                         (uint64_t(x1) << 24) | (uint64_t(capTop) << 18) | (uint64_t(baseline) << 12) |
                         (uint64_t(cw) << 6) | uint64_t(ch);
    if (auto it = g_drawn.find(key); it != g_drawn.end())
        return it->second;
    const int W = cw * kScale, H = ch * kScale;
    std::vector<uint8_t> a(size_t(W) * H, 0);
    // l: Nunito's I stretched up to its l (see the Windows path).
    std::vector<PathV> p = TtGlyph(g_nunito, code == 'l' ? 'I' : code, 100.f, 0.f, 0.f);
    Box b = TtBounds(p);
    if (code == 'l' && b.h > 0.f) {
        const Box lb = TtBounds(TtGlyph(g_nunito, 'l', 100.f, 0.f, 0.f));
        if (lb.y < b.y) {
            const float f = (g_base - lb.y) / (g_base - b.y);
            for (PathV& v : p)
                v.y = g_base + (v.y - g_base) * f, v.cy = g_base + (v.cy - g_base) * f,
                v.cy1 = g_base + (v.cy1 - g_base) * f;
            b = TtBounds(p);
        }
    }
    if (b.w > 0.f && b.h > 0.f) {
        // Same fit as the Windows path (see there).
        const float scale = float((baseline - capTop) * kScale) / g_capH;
        const int inkPx = x1 - x0 + 1;
        const float natural = b.w * scale;
        const float inkW = float(inkPx) * kScale;
        const float span = inkPx <= 5 ? inkW + 2.f * kScale : inkW;
        const float sx = natural < inkW ? std::min(inkW / natural, 1.12f) : std::min(1.f, span / natural);
        const float cx = (x0 + x1 + 1) * 0.5f * kScale, base = float(baseline * kScale);
        const float topLim = topHd > 0 ? float(topHd) : 1.f;
        const float botLim = botHd > 0 ? float(botHd) : H - 1.f;
        // Accents: shrink about the baseline until the top fits. A letter without accent that is
        // only too tall (Nunito's l, d, b, k rise above its capitals) is squeezed in height alone:
        // shrinking it whole left l as a thin bar the height of an I.
        const float top = base + (b.y - g_base) * scale;
        float k = 1.f;
        if (top < topLim)
            k = (base - topLim) / (base - top);
        if (code >= 0x80)
            k = std::max(k, std::min(1.f, AccentFloor(code)));
        const float kx = code < 0x80 ? 1.f : k;
        const float mx = scale * sx * kx, my = scale * k, ox = b.x + b.w * 0.5f;
        float bottom = base;
        for (PathV& v : p) {
            v.x = cx + (v.x - ox) * mx, v.cx = cx + (v.cx - ox) * mx, v.cx1 = cx + (v.cx1 - ox) * mx;
            v.y = base + (v.y - g_base) * my, v.cy = base + (v.cy - g_base) * my, v.cy1 = base + (v.cy1 - g_base) * my;
            bottom = std::max(bottom, v.y);
            if (v.type == STBTT_vcurve || v.type == STBTT_vcubic)
                bottom = std::max(bottom, v.cy);
            if (v.type == STBTT_vcubic)
                bottom = std::max(bottom, v.cy1);
        }
        // Descenders: squeeze only what is under the baseline (control points included).
        if (bottom > botLim) {
            const float f = (botLim - base) / (bottom - base);
            for (PathV& v : p)
                for (float* y : {&v.y, &v.cy, &v.cy1})
                    if (*y > base)
                        *y = base + (*y - base) * f;
        }
        TtFill(p, W, H, a.data());
    }
    return g_drawn.emplace(key, std::move(a)).first->second;
}
#endif

// ---- Font sheets drawn as they are (level subtitles): font/a_euascii_0..2.png of the disc ----
// 256x256, rows of 26 pixels; red dots on a row's first line mark where each glyph starts. The
// three sheets hold cp1252 0x20..0xFF in order. The texture is recognised by its ink matching the
// disc file, and each glyph box is redrawn with Nunito at 4x (the marker line is kept).
constexpr int kSheet = 256, kRow = 26;
struct Sheet {
    std::vector<uint8_t> ink;  // alpha > 0, 256x256
    std::vector<uint8_t> red;  // marker dots
    std::vector<uint8_t> grey; // letter coverage (the antialiased grey), 0 on markers (PC menu)
    int first = 0;             // cp1252 code of its first glyph
    std::vector<uint8_t> hd;   // 4x alpha, built once
};
std::vector<Sheet> g_sheets;
int g_sheetCap = 3, g_sheetBase = 20;  // from the 'H' of sheet 0

#ifdef _WIN32
void LoadSheets() {
    int code = 0x20;
    for (int i = 0; i < 3; ++i) {
        const std::wstring path =
            (g_game_dir / "files" / "font" / ("a_euascii_" + std::to_string(i) + ".png")).wstring();
        Bitmap bmp(path.c_str());
        if (bmp.GetLastStatus() != Ok || bmp.GetWidth() != kSheet || bmp.GetHeight() != kSheet)
            return;
        Sheet sh;
        sh.ink.assign(kSheet * kSheet, 0);
        sh.red.assign(kSheet * kSheet, 0);
        sh.grey.assign(kSheet * kSheet, 0);
        BitmapData d;
        Rect r(0, 0, kSheet, kSheet);
        if (bmp.LockBits(&r, ImageLockModeRead, PixelFormat32bppARGB, &d) != Ok)
            return;
        for (int y = 0; y < kSheet; ++y)
            for (int x = 0; x < kSheet; ++x) {
                const uint8_t* q = static_cast<const uint8_t*>(d.Scan0) + y * d.Stride + x * 4;  // BGRA
                const bool red = q[2] > 200 && q[1] < 80 && q[0] < 80 && q[3] > 0;
                sh.red[y * kSheet + x] = red;
                sh.ink[y * kSheet + x] = !red && q[3] > 0 && q[0] + q[1] + q[2] > 384;
                sh.grey[y * kSheet + x] = red ? 0 : uint8_t((q[0] + q[1] + q[2]) / 3 * q[3] / 255);
            }
        bmp.UnlockBits(&d);
        sh.first = code;
        for (int y0 = 0; y0 + kRow <= kSheet; y0 += kRow) {
            int last = -1, n = 0;
            for (int x = 0; x < kSheet; ++x)
                if (sh.red[y0 * kSheet + x]) {
                    if (last >= 0 && x - last > 1)
                        ++n;
                    last = x;
                }
            code += n;
        }
        g_sheets.push_back(std::move(sh));
    }
}
#else
void LoadSheets() {
    int code = 0x20;
    for (int i = 0; i < 3; ++i) {
        const std::string path = (g_game_dir / "files" / "font" / ("a_euascii_" + std::to_string(i) + ".png")).string();
        SDL_IOStream* io = SDL_IOFromFile(path.c_str(), "rb");
        SDL_Surface* src = io != nullptr ? SDL_LoadPNG_IO(io, true) : nullptr;
        if (src == nullptr)
            return;
        SDL_Surface* bmp = SDL_ConvertSurface(src, SDL_PIXELFORMAT_BGRA32);  // bytes B, G, R, A as GDI+
        SDL_DestroySurface(src);
        if (bmp == nullptr)
            return;
        if (bmp->w != kSheet || bmp->h != kSheet) {
            SDL_DestroySurface(bmp);
            return;
        }
        Sheet sh;
        sh.ink.assign(kSheet * kSheet, 0);
        sh.red.assign(kSheet * kSheet, 0);
        sh.grey.assign(kSheet * kSheet, 0);
        for (int y = 0; y < kSheet; ++y)
            for (int x = 0; x < kSheet; ++x) {
                const uint8_t* q = static_cast<const uint8_t*>(bmp->pixels) + y * bmp->pitch + x * 4;  // BGRA
                const bool red = q[2] > 200 && q[1] < 80 && q[0] < 80 && q[3] > 0;
                sh.red[y * kSheet + x] = red;
                sh.ink[y * kSheet + x] = !red && q[3] > 0 && q[0] + q[1] + q[2] > 384;
                sh.grey[y * kSheet + x] = red ? 0 : uint8_t((q[0] + q[1] + q[2]) / 3 * q[3] / 255);
            }
        SDL_DestroySurface(bmp);
        sh.first = code;
        for (int y0 = 0; y0 + kRow <= kSheet; y0 += kRow) {
            int last = -1, n = 0;
            for (int x = 0; x < kSheet; ++x)
                if (sh.red[y0 * kSheet + x]) {
                    if (last >= 0 && x - last > 1)
                        ++n;
                    last = x;
                }
            code += n;
        }
        g_sheets.push_back(std::move(sh));
    }
}

// cp1252 byte -> Unicode (MultiByteToWideChar(1252): 0x81 0x8D 0x8F 0x90 0x9D map to C1 codes).
wchar_t Cp1252(unsigned char b) {
    static const uint16_t k[32] = {0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                                   0x2039, 0x0152, 0x008D, 0x017D, 0x008F, 0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                   0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178};
    return b >= 0x80 && b < 0xA0 ? wchar_t(k[b - 0x80]) : wchar_t(b);
}
#endif

// Glyph boxes of a sheet: (x0, x1 exclusive, y0) in order.
std::vector<std::array<int, 3>> Boxes(const Sheet& sh) {
    std::vector<std::array<int, 3>> v;
    for (int y0 = 0; y0 + kRow <= kSheet; y0 += kRow) {
        int last = -1;
        for (int x = 0; x < kSheet; ++x)
            if (sh.red[y0 * kSheet + x]) {
                if (last >= 0 && x - last > 1)
                    v.push_back({last, x, y0});
                last = x;
            }
    }
    return v;
}

void BuildSheet(Sheet& sh) {
    const int H4 = kSheet * kScale;
    sh.hd.assign(size_t(H4) * H4, 0);
    const auto boxes = Boxes(sh);
    for (size_t i = 0; i < boxes.size(); ++i) {
        const auto [bx0, bx1, y0] = boxes[i];
        const unsigned char byte = (unsigned char)(sh.first + int(i));
        wchar_t wc = 0;
#ifdef _WIN32
        if (MultiByteToWideChar(1252, MB_ERR_INVALID_CHARS, (const char*)&byte, 1, &wc, 1) != 1 || wc <= 0x20)
            continue;
#else
        if ((wc = Cp1252(byte)) <= 0x20)
            continue;
#endif
        int x0 = kSheet, x1 = -1;
        for (int y = y0 + 1; y < y0 + kRow; ++y)
            for (int x = bx0; x < bx1; ++x)
                if (sh.ink[y * kSheet + x])
                    x0 = std::min(x0, x - bx0), x1 = std::max(x1, x - bx0);
        if (x1 < 0)
            continue;
        // The game's quads show rows 2 to 23.5 of the 26 (row 0: markers; measured in game).
        const std::vector<uint8_t>& a =
            Draw(wc, x0, x1, g_sheetCap, g_sheetBase, bx1 - bx0, kRow, 2 * kScale, 23 * kScale + 1);
        const int W = (bx1 - bx0) * kScale;
        for (int y = kScale; y < kRow * kScale; ++y)  // below the marker line
            for (int x = 0; x < W; ++x)
                sh.hd[size_t(y0 * kScale + y) * H4 + bx0 * kScale + x] = a[size_t(y) * W + x];
    }
}

// (under g_mutex)
void EnsureSheets() {
    static bool done = false;
    if (done)
        return;
    done = true;
    {
        LoadSheets();
        if (g_sheets.size() == 3) {
            // Cap top / baseline from sheet 0's 'H' (box 0x48 - 0x20).
            const auto boxes = Boxes(g_sheets[0]);
            if (boxes.size() > 0x28) {
                const auto [bx0, bx1, y0] = boxes[0x28];
                int top = kRow, bottom = -1;
                for (int y = y0 + 1; y < y0 + kRow; ++y)
                    for (int x = bx0; x < bx1; ++x)
                        if (g_sheets[0].ink[y * kSheet + x])
                            top = std::min(top, y - y0), bottom = std::max(bottom, y - y0);
                if (bottom > top)
                    g_sheetCap = top, g_sheetBase = bottom + 1;
            }
        }
        Log("hd font: %zu hojas de fuente (cap %d, base %d)", g_sheets.size(), g_sheetCap, g_sheetBase);
    }
}

bool HdFontSheet(const uint8_t* lo, uint8_t* hd4x) {
    EnsureSheets();
    for (Sheet& sh : g_sheets) {
        int same = 0, total = 0;
        for (int i = 0; i < kSheet * kSheet; i += 3) {
            if (sh.red[i])
                continue;
            const bool ink = lo[size_t(i) * 4 + 3] > 0 && lo[size_t(i) * 4] > 128;
            same += ink == (sh.ink[i] != 0);
            ++total;
        }
        if (std::getenv("SH_PACK_LOG"))
            Log("hd font: hoja %d coincide %d/%d (fondo %d,%d)", int(&sh - g_sheets.data()), same, total,
                lo[(size_t(kSheet * kSheet) - 1) * 4], lo[(size_t(kSheet * kSheet) - 1) * 4 + 3]);
        if (same < total * 97 / 100)
            continue;
        if (hd4x == nullptr)
            return true;
        if (sh.hd.empty()) {
            BuildSheet(sh);
            if (std::getenv("SH_PACK_LOG")) {  // debug: the 4x alpha as a PGM
                char name[32];
                std::snprintf(name, sizeof name, "hd_sheet_%d.pgm", int(&sh - g_sheets.data()));
                if (FILE* f = std::fopen(name, "wb")) {
                    std::fprintf(f, "P5 %d %d 255\n", kSheet * kScale, kSheet * kScale);
                    std::fwrite(sh.hd.data(), 1, sh.hd.size(), f);
                    std::fclose(f);
                }
            }
        }
        // In memory the sheet keeps its black background opaque (the game keys on the colour), so
        // the letter goes as grey = coverage then; with a transparent background, white + alpha.
        int opaque = 0, empty = 0;
        for (int i = 0; i < kSheet * kSheet; i += 7)
            if (!sh.ink[i] && !sh.red[i])
                ++empty, opaque += lo[size_t(i) * 4 + 3] > 128;
        const bool opaqueBg = opaque * 2 > empty;
        const int H4 = kSheet * kScale;
        for (int y = 0; y < H4; ++y) {
            if ((y / kScale) % kRow == 0) {  // marker line (never shown): the original, enlarged
                for (int x = 0; x < H4; ++x)
                    std::memcpy(&hd4x[(size_t(y) * H4 + x) * 4], &lo[(size_t(y / kScale) * kSheet + x / kScale) * 4], 4);
                continue;
            }
            for (int x = 0; x < H4; ++x) {
                uint8_t* o = &hd4x[(size_t(y) * H4 + x) * 4];
                const uint8_t a = sh.hd[size_t(y) * H4 + x];
                if (opaqueBg)
                    o[0] = o[1] = o[2] = a, o[3] = 255;
                else
                    o[0] = o[1] = o[2] = 255, o[3] = a;
            }
        }
        return true;
    }
    return false;
}

// One block of the atlas smoothed as the whole atlas would be (2 texels of its neighbours around
// it, so the smoothing at its edges is the same), into hd4x.
void UpscaleBlock(const uint8_t* lo, uint32_t w, uint32_t h, int x0, int y0, int bw, int bh, uint8_t* hd4x) {
    constexpr int kM = 2;
    const int ex0 = std::max(0, x0 - kM), ey0 = std::max(0, y0 - kM);
    const int ex1 = std::min(int(w), x0 + bw + kM), ey1 = std::min(int(h), y0 + bh + kM);
    const int ew = ex1 - ex0, eh = ey1 - ey0;
    std::vector<uint8_t> src(size_t(ew) * eh * 4);
    for (int y = 0; y < eh; ++y)
        std::memcpy(&src[size_t(y) * ew * 4], &lo[(size_t(ey0 + y) * w + ex0) * 4], size_t(ew) * 4);
    const std::vector<uint8_t> up = gxruntime::gxcore::upscale_ui_4x(src.data(), uint32_t(ew), uint32_t(eh));
    const size_t hw = size_t(w) * kScale, uw = size_t(ew) * kScale;
    for (int y = 0; y < bh * kScale; ++y)
        std::memcpy(&hd4x[((size_t(y0) * kScale + y) * hw + size_t(x0) * kScale) * 4],
                    &up[((size_t(y0 - ey0) * kScale + y) * uw + size_t(x0 - ex0) * kScale) * 4], size_t(bw) * kScale * 4);
}

bool HdFontAtlas(const uint8_t* lo, uint32_t w, uint32_t h, uint8_t* hd4x) {
    if (!g_settings.hd_font)
        return false;
    std::call_once(g_once, Init);
    if (!g_ready)
        return false;
    if (w == kSheet && h == kSheet) {
        std::lock_guard lock(g_mutex);
        return HdFontSheet(lo, hd4x);
    }
    if (w != kAtlas || h != kAtlas)
        return false;
    // A text atlas: white letters (grey antialiased edges), nothing under the 21 rows of cells.
    // Anything else there (ink under the rows, a coloured cell) is no letter and gets smoothed,
    // while the rest of the atlas is still redrawn: rejecting the whole atlas for one such cell left
    // a whole dialog in the original letters (#63). Such an atlas must be mostly letters, though.
    const auto coloured = [](const uint8_t* p) {
        return p[3] != 0 && (std::abs(p[0] - p[1]) > 8 || std::abs(p[1] - p[2]) > 8);
    };
    std::lock_guard lock(g_mutex);
    // gxcore asks twice per new atlas (test with hd4x null, then draw): the cell classification of
    // the test is kept and reused by the draw when the texels are the same (it was half the cost).
    // The game fills the cells in reading order (21 per row) with the distinct letters of its text
    // and leaves the rest of the buffer as it was: after a stage that is stale memory, coloured noise
    // in hundreds of cells, never sampled ("Continue without saving" on leaving a stage, #90). A
    // leading run of letters (empty cells allowed) is enough then; the noise after it is copied
    // as it is, at 4x, without the smoothing.
    struct Cell {
        int16_t cx, cy, bw, bh;
        int code, x0, x1;
        bool lead;  // inside the leading run of letters / empty cells
    };
    static std::vector<uint8_t> s_lo;
    static std::vector<Cell> s_cells;
    static int s_letters = 0, s_count = 0, s_lead = 0;
    static bool s_strict = true, s_lead0 = false;  // s_lead0: the first cell holds a letter
    static int s_gen = 0;                          // new classifications (SH_FONT_DUMP)
    const size_t bytes = size_t(w) * h * 4;
    if (!(hd4x != nullptr && s_lo.size() == bytes && std::memcmp(s_lo.data(), lo, bytes) == 0)) {
        bool strict = true;
        for (uint32_t y = 21 * kCell; y < h && strict; ++y)
            for (uint32_t x = 0; x < w; ++x)
                if (lo[(size_t(y) * w + x) * 4 + 3] != 0) {
                    strict = false;
                    break;
                }
        for (size_t i = 0; i < size_t(w) * h && strict; i += 7)
            strict = !coloured(&lo[i * 4]);
        s_cells.clear();
        s_letters = s_count = s_lead = 0;
        s_strict = strict;
        s_lead0 = false;
        bool run = true;  // still in the leading run
        uint8_t mask[kCell * kCell];
        for (int cy = 0; cy * kCell < kAtlas; ++cy)
            for (int cx = 0; cx * kCell < kAtlas; ++cx) {
                const int bw = std::min(kCell, kAtlas - cx * kCell), bh = std::min(kCell, kAtlas - cy * kCell);
                bool any = false, faint = false, colour = false;
                for (int y = 0; y < bh; ++y)
                    for (int x = 0; x < bw; ++x) {
                        const uint8_t* p = &lo[((size_t(cy) * kCell + y) * w + size_t(cx) * kCell + x) * 4];
                        if (bw == kCell && bh == kCell)
                            mask[y * kCell + x] = p[3] > 128;
                        any |= p[3] > 128;
                        faint |= p[3] != 0;
                        colour |= !strict && coloured(p);
                    }
                if (!faint)
                    continue;
                ++s_count;
                int code = -1, x0 = 0, x1 = 0;
                if (any && !colour && bw == kCell && bh == kCell && cy < 21)
                    code = Classify(mask, x0, x1);
                s_letters += code >= 0;
                const bool grid = cx < 21 && cy < 21;  // the partial column / row hold no letters
                if (grid && run && code < 0)
                    run = false;
                const bool lead = run && grid;
                s_lead += lead && code >= 0;
                if (cx == 0 && cy == 0)
                    s_lead0 = code >= 0;
                s_cells.push_back({int16_t(cx), int16_t(cy), int16_t(bw), int16_t(bh), code, x0, x1, lead});
            }
        s_lo.assign(lo, lo + bytes);
        ++s_gen;
        // SH_FONT_DUMP=<dir>: each new text atlas as atlasNNN.raw (SHFR, raw2png) + atlasNNN.txt, the
        // letters read from it in cell order ('?' = not a letter): checks the recognition in any dialog.
        static const char* dump = std::getenv("SH_FONT_DUMP");
        static int dumped = 0;
        if (dump != nullptr && dumped < 999) {
            char name[64];
            std::snprintf(name, sizeof name, "/atlas%03d", dumped++);
            const std::string base = std::string(dump) + name;
            if (FILE* f = std::fopen((base + ".raw").c_str(), "wb")) {
                const uint32_t hdr[6] = {0x52464853u, w, h, w * 4u, 0u, 0u};
                std::fwrite(hdr, 1, sizeof hdr, f);
                std::fwrite(lo, 1, bytes, f);
                std::fclose(f);
            }
            if (FILE* f = std::fopen((base + ".txt").c_str(), "wb")) {
                int row = -1;
                for (const Cell& c : s_cells) {
                    if (c.cy != row)
                        std::fprintf(f, row < 0 ? "%02d " : "\n%02d ", c.cy), row = c.cy;
                    const unsigned u = c.code < 0 ? '?' : unsigned(c.code);
                    if (u < 0x80)
                        std::fputc(int(u), f);
                    else if (u < 0x800)
                        std::fputc(int(0xC0 | (u >> 6)), f), std::fputc(int(0x80 | (u & 63)), f);
                    else
                        std::fputc(int(0xE0 | (u >> 12)), f), std::fputc(int(0x80 | ((u >> 6) & 63)), f),
                            std::fputc(int(0x80 | (u & 63)), f);
                }
                std::fprintf(f, "\n%s %d letras %d celdas %d racha\n", s_strict ? "strict" : "mixed", s_letters,
                             s_count, s_lead);
                std::fclose(f);
            }
        }
    }
    const bool strict = s_strict;
    const int letters = s_letters, cells = s_count, lead = s_lead;
    const bool mostly = strict || (letters >= 4 && letters * 3 >= cells);
    // Otherwise the atlas must start with a run of letters at the first cell, where the game puts
    // the first one. Letters after a cell that is not one are still a real text atlas with odd
    // cells ("Save successful" in Options, file select): it used to stay original whole. Cells up
    // to the last letter found are smoothed, the rest (stale memory the game does not sample)
    // copied 4x.
    const bool ok = strict ? letters > 0 : mostly || (s_lead0 && lead >= 3);
    size_t last_letter = 0;
    for (size_t i = 0; i < s_cells.size(); ++i)
        if (s_cells[i].code >= 0)
            last_letter = i;
    if (hd4x != nullptr && ok) {
        // hd4x is filled whole: empty space transparent white, letters from Nunito, and only the
        // cells that are not letters smoothed from the original (the 2048x2048 smoothing of the
        // whole atlas cost 80-200 ms per text screen).
        const uint32_t hw = w * kScale;
        std::fill_n(reinterpret_cast<uint32_t*>(hd4x), size_t(hw) * h * kScale, 0x00FFFFFFu);  // 255,255,255,0
        for (size_t ci = 0; ci < s_cells.size(); ++ci) {
            const Cell& c = s_cells[ci];
            if (c.code < 0) {
                if (mostly || c.lead || ci < last_letter)
                    UpscaleBlock(lo, w, h, c.cx * kCell, c.cy * kCell, c.bw, c.bh, hd4x);
                else
                    for (int y = 0; y < c.bh * kScale; ++y) {  // stale memory: plain 4x copy
                        const uint32_t* src = reinterpret_cast<const uint32_t*>(
                            &lo[((size_t(c.cy) * kCell + y / kScale) * w + size_t(c.cx) * kCell) * 4]);
                        uint32_t* dst = reinterpret_cast<uint32_t*>(
                            &hd4x[((size_t(c.cy) * kHd + y) * hw + size_t(c.cx) * kHd) * 4]);
                        for (int x = 0; x < c.bw * kScale; ++x)
                            dst[x] = src[x / kScale];
                    }
                continue;
            }
            const std::vector<uint8_t>& a = Draw(c.code, c.x0, c.x1);
            for (int y = 0; y < kHd; ++y) {
                uint8_t* row = &hd4x[((size_t(c.cy) * kHd + y) * hw + size_t(c.cx) * kHd) * 4 + 3];
                const uint8_t* src = &a[size_t(y) * kHd];
                for (int x = 0; x < kHd; ++x)
                    row[size_t(x) * 4] = src[x];
            }
        }
    }
    // SH_FONT_DUMP: the redrawn atlas too (atlasNNN_hd.raw, 4x), once per new atlas.
    static const char* s_dumpHd = std::getenv("SH_FONT_DUMP");
    static int s_hdLast = 0;
    if (s_dumpHd != nullptr && hd4x != nullptr && ok && s_hdLast != s_gen) {
        s_hdLast = s_gen;
        static int n = 0;
        char name[64];
        std::snprintf(name, sizeof name, "/atlas_hd%03d.raw", n++);
        if (FILE* f = std::fopen((std::string(s_dumpHd) + name).c_str(), "wb")) {
            const uint32_t hw = w * kScale, hh = h * kScale;
            const uint32_t hdr[6] = {0x52464853u, hw, hh, hw * 4u, 0u, 0u};
            std::fwrite(hdr, 1, sizeof hdr, f);
            std::fwrite(hd4x, 1, size_t(hw) * hh * 4u, f);
            std::fclose(f);
        }
    }
    static int s_told = 0;
    if (!strict && hd4x == nullptr && s_told < 8) {
        ++s_told;
        Log("hd font: atlas con celdas que no son letras (%d letras de %d celdas, %d al principio): %s", letters,
            cells, lead, !ok ? "se queda original" : mostly ? "HD salvo esas celdas" : "HD, resto memoria vieja");
    }
    return ok;
}

// Reference letters and the subtitle sheets built off the render thread when the game starts, so
// the first text that appears does not wait for them (about 0.6 s).
void Preload() {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#else
    setpriority(PRIO_PROCESS, id_t(syscall(SYS_gettid)), 5);  // per thread on Linux
#endif
    std::call_once(g_once, Init);
    if (!g_ready)
        return;
    {
        std::lock_guard lock(g_mutex);
        EnsureSheets();
    }
    for (size_t i = 0;; ++i) {
        std::lock_guard lock(g_mutex);  // one sheet at a time: a text atlas waits less
        if (i >= g_sheets.size())
            break;
        if (g_sheets[i].hd.empty())
            BuildSheet(g_sheets[i]);
    }
    Log("hd font: precargada");
}

}  // namespace

void HdFontPreload() {
    static std::atomic<bool> started{false};
    if (!g_settings.hd_font || started.exchange(true))
        return;
    std::thread(Preload).detach();
}

void HdFontInit() {
    gxruntime::gxcore::g_hd_font_atlas = HdFontAtlas;
    HdFontPreload();
}

int SharedFontCount() {
    EnsureFontList();
    std::lock_guard lk(g_font_list_mutex);
    return int(g_font_entries.size());
}

const char* SharedFontName(int index) {
    EnsureFontList();
    std::lock_guard lk(g_font_list_mutex);
    if (index < 0 || index >= int(g_font_entries.size()))
        return "";
    return g_font_entries[size_t(index)].name.c_str();
}

int SharedFontIndexByName(const std::string& name) {
    EnsureFontList();
    std::lock_guard lk(g_font_list_mutex);
    for (size_t i = 0; i < g_font_entries.size(); ++i)
        if (EqualsIgnoreCase(g_font_entries[i].name, name))
            return int(i);
    return 0;
}

void SharedFontApply(const std::string& name) {
    std::call_once(g_once, Init);
    EnsureFontList();
    const int idx = SharedFontIndexByName(name);
    SharedFontEntry entry;
    {
        std::lock_guard lk(g_font_list_mutex);
        if (g_font_entries.empty())
            return;
        entry = g_font_entries[size_t(idx)];
    }
    {
        std::lock_guard lock(g_mutex);
        if (EqualsIgnoreCase(g_loaded_font_name, entry.name))
            return;
    }
    std::vector<uint8_t> bytes;
    if (!ReadFontBytes(entry, bytes))
        return;
    bool gdi_ok = false;
    {
        std::lock_guard lock(g_mutex);
        gdi_ok = LoadOutputFontLocked(bytes, entry.name);
        if (gdi_ok) {
            for (Sheet& sh : g_sheets)
                sh.hd.clear();
        } else {
            g_loaded_font_name = entry.name;
        }
    }
    aurora_set_shared_font(bytes.data(), uint32_t(bytes.size()));
    MenuAssetsInvalidateFont();
    aurora_pcmenu_invalidate_font();
    ++gxruntime::gxcore::g_texture_replace_generation;
    Log("shared font: applied %s%s", entry.name.c_str(), gdi_ok ? "" : " (overlay only; GDI+ fallback kept)");
}

// The subtitle font for the PC menu (menu_assets.cpp): the three sheets stacked at 4x. The
// original letters are smoothed with the UI upscaler; with hd, every glyph the Nunito redraw
// produced replaces its smoothed box (a glyph it did not recognise keeps the original).
bool HdFontMenuSheets(bool hd, MenuFontSheets& out) {
    bool use_hd = false;
    if (hd) {
        std::call_once(g_once, Init);
        use_hd = g_ready;
    }
    std::lock_guard lock(g_mutex);
    EnsureSheets();
    if (g_sheets.size() != 3)
        return false;
    constexpr int kW = kSheet, kH = kSheet * 3, kW4 = kW * kScale;
    std::vector<uint8_t> lo(size_t(kW) * kH * 4, 255);
    for (int s = 0; s < 3; ++s)
        for (int i = 0; i < kSheet * kSheet; ++i)
            lo[(size_t(s) * kSheet * kSheet + i) * 4 + 3] = g_sheets[s].grey[i];
    out.rgba4x = gxruntime::gxcore::upscale_ui_4x(lo.data(), kW, kH);
    if (out.rgba4x.size() != size_t(kW4) * kH * kScale * 4)
        return false;
    for (int c = 0; c < 256; ++c)
        out.sheet[c] = -1, out.x0[c] = out.x1[c] = out.y0[c] = 0;
    for (int s = 0; s < 3; ++s) {
        Sheet& sh = g_sheets[s];
        if (use_hd && sh.hd.empty())
            BuildSheet(sh);
        const auto boxes = Boxes(sh);
        for (size_t i = 0; i < boxes.size(); ++i) {
            const int code = sh.first + int(i);
            if (code < 0x20 || code > 0xFF)
                continue;
            const auto [bx0, bx1, y0] = boxes[i];
            out.sheet[code] = int16_t(s);
            out.x0[code] = uint16_t(bx0), out.x1[code] = uint16_t(bx1), out.y0[code] = uint16_t(s * kSheet + y0);
            if (!use_hd || sh.hd.empty())
                continue;
            bool ink = false;
            for (int y = (y0 + 1) * kScale; y < (y0 + kRow) * kScale && !ink; ++y)
                for (int x = bx0 * kScale; x < bx1 * kScale; ++x)
                    if (sh.hd[size_t(y) * kW4 + x] != 0) {
                        ink = true;
                        break;
                    }
            if (!ink)
                continue;
            for (int y = (y0 + 1) * kScale; y < (y0 + kRow) * kScale; ++y)
                for (int x = bx0 * kScale; x < bx1 * kScale; ++x) {
                    uint8_t* o = &out.rgba4x[((size_t(s) * kSheet * kScale + y) * kW4 + x) * 4];
                    o[0] = o[1] = o[2] = 255;
                    o[3] = sh.hd[size_t(y) * kW4 + x];
                }
        }
    }
    // A sheet box is wider than its letter (the markers leave room on both sides): trimmed to the
    // ink plus one pixel each side, so letters sit about two pixels apart as in the game's lines.
    for (int c = 0x21; c < 256; ++c) {
        if (out.sheet[c] < 0)
            continue;
        int i0 = 1 << 20, i1 = -1;
        for (int y = (out.y0[c] + 2) * kScale; y < (out.y0[c] + kRow) * kScale; ++y)
            for (int x = out.x0[c] * kScale; x < out.x1[c] * kScale; ++x)
                if (out.rgba4x[(size_t(y) * kW4 + x) * 4 + 3] > 24)
                    i0 = std::min(i0, x), i1 = std::max(i1, x);
        if (i1 < 0)
            continue;
        const int nx0 = std::max(int(out.x0[c]), i0 / kScale - 1), nx1 = std::min(int(out.x1[c]), i1 / kScale + 2);
        out.x0[c] = uint16_t(nx0), out.x1[c] = uint16_t(nx1);
    }
    if (out.sheet[0x20] >= 0)
        out.x1[0x20] = uint16_t(out.x0[0x20] + std::min(7, out.x1[0x20] - out.x0[0x20]));
    out.cap = g_sheetCap, out.base = g_sheetBase;
    return true;
}

}  // namespace sh
