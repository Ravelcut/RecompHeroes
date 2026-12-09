// PC options menu art, handed to aurora's pc_menu.cpp (which only draws):
// - images by name: custom\menu_assets\<file> (the player's edits) -> SonicHeroes.pak menu/<file>;
// - words in the game's title font, requested by (language, id, text): see MenuWord below;
// - the game's subtitle font (font/a_euascii_0..2.png of the player's disc, via hd_font.cpp) at 4x and
//   2x, white with the letter coverage in alpha, plus each cp1252 glyph's box.
// Everything is cached for the life of the process (the menu uploads each image once). A thread
// started at init decodes it all ahead, so the first opening does not wait for PNG decoding.
#include "platform.h"
#include "runtime.h"

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

extern "C" {
// Layout shared with lib/GXRuntime/graphics/aurora/lib/pc_menu.hpp.
struct AuroraMenuImage {
    const uint8_t* rgba;
    uint32_t width, height;
};
struct AuroraMenuGlyph {
    int16_t sheet;
    uint16_t x0, x1;
    uint16_t y0;
};
struct AuroraMenuFont {
    AuroraMenuImage atlas[2];
    int scale[2];
    AuroraMenuGlyph glyphs[256];
    float top, bottom;
    float cap, base;
};
struct AuroraMenuAssets {
    bool (*image)(const char* name, AuroraMenuImage* out);
    bool (*word)(int lang, const char* id, const char* utf8, AuroraMenuImage* out);
    bool (*font)(bool hd, AuroraMenuFont* out);
};
void aurora_pcmenu_set_assets(const AuroraMenuAssets* assets);
}

namespace sh {
namespace disc {  // options_hex.cpp
std::vector<uint8_t> ReadAll(const std::filesystem::path& p);
bool OneFile(const std::vector<uint8_t>& one, const char* name, std::vector<uint8_t>& out);
struct Tex {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba;
};
bool TxdTexture(const std::vector<uint8_t>& t, const char* name, Tex& out);
}  // namespace disc
namespace {

struct Img {
    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    bool ok = false;
};
struct Font {
    MenuFontSheets sheets;
    std::vector<uint8_t> rgba2x;
    bool ok = false;
};

std::recursive_mutex g_mutex;  // the provisional words build on the font (same lock)
std::map<std::string, Img> g_images;
std::map<std::string, Img> g_words;
std::map<bool, Font> g_fonts;

// Transparent texels take their opaque neighbours' colour, spreading a few texels out: the menu
// scales these images with bilinear filtering, which would otherwise blend their edges towards
// the black of empty texels (title words, the title card's slanted end).
void BleedFar(std::vector<uint8_t>& rgba, uint32_t w, uint32_t h, int passes) {
    std::vector<uint8_t> filled(size_t(w) * h);
    for (size_t i = 0; i < filled.size(); ++i)
        filled[i] = rgba[i * 4 + 3] != 0;
    for (int p = 0; p < passes; ++p) {
        std::vector<uint8_t> next_filled = filled;
        bool any = false;
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                if (filled[size_t(y) * w + x])
                    continue;
                int sum[3] = {0, 0, 0}, n = 0;
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dx = -1; dx <= 1; ++dx) {
                        const int sx = int(x) + dx, sy = int(y) + dy;
                        if (sx < 0 || sy < 0 || sx >= int(w) || sy >= int(h) || !filled[size_t(sy) * w + sx])
                            continue;
                        const uint8_t* s = &rgba[(size_t(sy) * w + sx) * 4];
                        sum[0] += s[0], sum[1] += s[1], sum[2] += s[2], ++n;
                    }
                if (n == 0)
                    continue;
                uint8_t* o = &rgba[(size_t(y) * w + x) * 4];
                o[0] = uint8_t(sum[0] / n), o[1] = uint8_t(sum[1] / n), o[2] = uint8_t(sum[2] / n);
                next_filled[size_t(y) * w + x] = 1;
                any = true;
            }
        filled.swap(next_filled);
        if (!any)
            break;
    }
}

// Columns with no ink at either side are dropped (rows are kept: words of one size share one
// line height, so they line up and scale alike).
void TrimSides(Img& im) {
    uint32_t x0 = im.w, x1 = 0;
    for (uint32_t y = 0; y < im.h; ++y)
        for (uint32_t x = 0; x < im.w; ++x)
            if (im.rgba[(size_t(y) * im.w + x) * 4 + 3] > 8)
                x0 = std::min(x0, x), x1 = std::max(x1, x + 1);
    if (x1 <= x0 || (x0 == 0 && x1 == im.w))
        return;
    const uint32_t nw = x1 - x0;
    std::vector<uint8_t> out(size_t(nw) * im.h * 4);
    for (uint32_t y = 0; y < im.h; ++y)
        std::memcpy(&out[size_t(y) * nw * 4], &im.rgba[(size_t(y) * im.w + x0) * 4], size_t(nw) * 4);
    im.rgba.swap(out);
    im.w = nw;
}

// 2x2 box average (halves the size).
std::vector<uint8_t> Half(const std::vector<uint8_t>& src, uint32_t w, uint32_t h) {
    const uint32_t hw = w / 2, hh = h / 2;
    std::vector<uint8_t> out(size_t(hw) * hh * 4);
    for (uint32_t y = 0; y < hh; ++y)
        for (uint32_t x = 0; x < hw; ++x)
            for (int c = 0; c < 4; ++c) {
                const size_t a = (size_t(y * 2) * w + x * 2) * 4 + c, b = a + size_t(w) * 4;
                out[(size_t(y) * hw + x) * 4 + c] = uint8_t((src[a] + src[a + 4] + src[b] + src[b + 4] + 2) / 4);
            }
    return out;
}

// UTF-8 to the subtitle font's cp1252 codes ('?' for what it cannot show).
std::vector<uint8_t> ToCp1252(const char* s) {
    static const uint16_t k80[32] = {0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
                                     0x2039, 0x0152, 0, 0x017D, 0, 0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
                                     0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0x0178};
    std::vector<uint8_t> out;
    const auto* p = reinterpret_cast<const unsigned char*>(s);
    while (p != nullptr && *p != 0) {
        uint32_t c = *p++;
        int extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        c &= extra == 3 ? 0x07 : extra == 2 ? 0x0F : extra == 1 ? 0x1F : 0x7F;
        for (; extra > 0 && (*p & 0xC0) == 0x80; --extra)
            c = (c << 6) | (*p++ & 0x3F);
        if (c < 0x80 || (c >= 0xA0 && c <= 0xFF)) {
            out.push_back(uint8_t(c));
            continue;
        }
        uint8_t b = '?';
        for (int i = 0; i < 32; ++i)
            if (k80[i] == c && c != 0)
                b = uint8_t(0x80 + i);
        out.push_back(b);
    }
    return out;
}

// (under g_mutex)
Font& GetFont(bool hd) {
    auto it = g_fonts.find(hd);
    if (it != g_fonts.end())
        return it->second;
    Font& f = g_fonts[hd];
    if (HdFontMenuSheets(hd, f.sheets)) {
        f.rgba2x = Half(f.sheets.rgba4x, 1024, 3072);
        f.ok = true;
    }
    Log("menu: fuente de subtitulos %s (%s)", f.ok ? "lista" : "no disponible", hd ? "HD" : "original");
    return f;
}

// Provisional title-font word (until phase A2): the subtitle font, white with a two-tone blue
// border like the game's titles, at 2x. Rows 2..24 of the font's 26-pixel row: one line height.
bool SubtitleWord(const char* utf8, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
    Font& f = GetFont(false);
    if (!f.ok)
        return false;
    const MenuFontSheets& s = f.sheets;
    const std::vector<uint8_t> text = ToCp1252(utf8);
    constexpr int kS = 4, kPad = 12, kOuter = 10, kInner = 7;
    int adv = 0;
    for (uint8_t c : text)
        if (s.sheet[c] >= 0)
            adv += s.x1[c] - s.x0[c];
    if (adv == 0)
        return false;
    const int W = adv * kS + kPad * 2, H = 22 * kS + kPad * 2;
    std::vector<uint8_t> a(size_t(W) * H, 0);
    int pen = kPad;
    for (uint8_t c : text) {
        if (s.sheet[c] < 0)
            continue;
        const int bw = (s.x1[c] - s.x0[c]) * kS;
        for (int y = 0; y < 22 * kS; ++y)
            for (int x = 0; x < bw; ++x) {
                const uint8_t v = s.rgba4x[((size_t(s.y0[c] + 2) * kS + y) * 1024 + size_t(s.x0[c]) * kS + x) * 4 + 3];
                uint8_t& d = a[size_t(kPad + y) * W + pen + x];
                d = std::max(d, v);
            }
        pen += bw;
    }
    // Grow by an octagon of radius r (a square, then single-step crosses: round enough for a
    // border, and separable, so a word takes a few ms instead of a disc's tens).
    auto dilate = [&](int r) {
        const int sq = int(std::lround(r * 0.42f)), steps = r - sq;
        std::vector<uint8_t> o = a, t(a.size());
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                uint8_t m = 0;
                for (int dx = std::max(0, x - sq); dx <= std::min(W - 1, x + sq); ++dx)
                    m = std::max(m, a[size_t(y) * W + dx]);
                t[size_t(y) * W + x] = m;
            }
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                uint8_t m = 0;
                for (int dy = std::max(0, y - sq); dy <= std::min(H - 1, y + sq); ++dy)
                    m = std::max(m, t[size_t(dy) * W + x]);
                o[size_t(y) * W + x] = m;
            }
        for (int i = 0; i < steps; ++i) {
            t = o;
            for (int y = 0; y < H; ++y)
                for (int x = 0; x < W; ++x) {
                    uint8_t m = t[size_t(y) * W + x];
                    if (x > 0)
                        m = std::max(m, t[size_t(y) * W + x - 1]);
                    if (x + 1 < W)
                        m = std::max(m, t[size_t(y) * W + x + 1]);
                    if (y > 0)
                        m = std::max(m, t[size_t(y - 1) * W + x]);
                    if (y + 1 < H)
                        m = std::max(m, t[size_t(y + 1) * W + x]);
                    o[size_t(y) * W + x] = m;
                }
        }
        return o;
    };
    const std::vector<uint8_t> outer = dilate(kOuter), inner = dilate(kInner);
    std::vector<uint8_t> big(size_t(W) * H * 4);
    for (size_t i = 0; i < size_t(W) * H; ++i) {
        // Layers over each other: dark blue edge, bright blue border, white letter.
        float r = 12, g = 16, b = 110, al = outer[i] / 255.f;
        const float ib = inner[i] / 255.f, il = a[i] / 255.f;
        r += (36 - r) * ib, g += (56 - g) * ib, b += (235 - b) * ib;
        r += (255 - r) * il, g += (255 - g) * il, b += (255 - b) * il;
        al = std::max(al, std::max(ib, il));
        uint8_t* o = &big[i * 4];
        o[0] = uint8_t(r), o[1] = uint8_t(g), o[2] = uint8_t(b), o[3] = uint8_t(al * 255.f + 0.5f);
    }
    rgba = Half(big, uint32_t(W), uint32_t(H));
    w = uint32_t(W / 2), h = uint32_t(H / 2);
    return true;
}

bool MenuTitleWordProvisional(int lang, const char* id, const char* utf8, std::vector<uint8_t>& rgba, uint32_t& w,
                              uint32_t& h) {
    (void)lang;
    if (std::strcmp(id, "title") == 0 &&
        (CustomLoad("pc_settings_title_hd.png", rgba, w, h) || CustomLoad("pc_settings_title.png", rgba, w, h)))
        return true;
    return SubtitleWord(utf8, rgba, w, h);
}

// The one place that says where the menu's title-font words come from: the game's title font cut
// from the player's disc (menu_title_font.cpp). The provisional source stays as a fallback for a
// disc whose title textures cannot be read.
bool MenuWord(int lang, const char* id, const char* utf8, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
    return MenuTitleWordCached(lang, id, utf8, rgba, w, h) || MenuTitleWordProvisional(lang, id, utf8, rgba, w, h);
}

// 4x larger with Catmull-Rom on premultiplied alpha: the 64x64 HUD faces are shown ~4x their size.
std::vector<uint8_t> Upscale4(const std::vector<uint8_t>& src, uint32_t w, uint32_t h) {
    const uint32_t W = w * 4, H = h * 4;
    std::vector<float> pm(size_t(w) * h * 4);
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        const float a = src[i * 4 + 3] / 255.f;
        for (int c = 0; c < 3; ++c)
            pm[i * 4 + c] = src[i * 4 + c] * a;
        pm[i * 4 + 3] = src[i * 4 + 3];
    }
    auto wgt = [](float t) {
        t = std::fabs(t);
        return t < 1.f ? 1.5f * t * t * t - 2.5f * t * t + 1.f
                       : t < 2.f ? -0.5f * t * t * t + 2.5f * t * t - 4.f * t + 2.f : 0.f;
    };
    std::vector<uint8_t> out(size_t(W) * H * 4);
    for (uint32_t y = 0; y < H; ++y) {
        const float sy = (float(y) + 0.5f) / 4.f - 0.5f;
        const int y0 = int(std::floor(sy));
        for (uint32_t x = 0; x < W; ++x) {
            const float sx = (float(x) + 0.5f) / 4.f - 0.5f;
            const int x0 = int(std::floor(sx));
            float acc[4] = {0.f, 0.f, 0.f, 0.f};
            for (int j = -1; j <= 2; ++j) {
                const float wy = wgt(sy - float(y0 + j));
                const int yy = std::clamp(y0 + j, 0, int(h) - 1);
                for (int i = -1; i <= 2; ++i) {
                    const float wv = wy * wgt(sx - float(x0 + i));
                    const float* p = &pm[(size_t(yy) * w + size_t(std::clamp(x0 + i, 0, int(w) - 1))) * 4];
                    for (int c = 0; c < 4; ++c)
                        acc[c] += p[c] * wv;
                }
            }
            uint8_t* o = &out[(size_t(y) * W + x) * 4];
            const float a = std::clamp(acc[3], 0.f, 255.f);
            o[3] = uint8_t(a + 0.5f);
            for (int c = 0; c < 3; ++c)
                o[c] = a > 0.f ? uint8_t(std::clamp(acc[c] * 255.f / a, 0.f, 255.f) + 0.5f) : 0;
        }
    }
    return out;
}

// For the 2P panel and the Co-op menu. "coop_<n>p_<L>": the 2P team select's player arrow (red 1J /
// blue 2J, team_bar1p_001 / team_bar2p_001 of advertise/<L>/adv_2p.one), L the language folder
// (E, F, G, I, S): its word "1P" / "1J" is in the game's language.
bool LoadCoop(const std::string& name, Img& im) {
    if (name.size() != 9 || (name[5] != '1' && name[5] != '2'))
        return false;
    const char lang[2] = {name[8], 0};
    const auto one = disc::ReadAll(g_game_dir / "files" / "advertise" / lang / "adv_2p.one");
    std::vector<uint8_t> txd;
    disc::Tex tex;
    const std::string tn = std::string("team_bar") + name[5] + "p_001";
    if (one.empty() || !disc::OneFile(one, "ADV_2P.TXD", txd) || !disc::TxdTexture(txd, tn.c_str(), tex) ||
        tex.w == 0 || tex.h == 0)
        return false;
    im.rgba = Upscale4(tex.rgba, tex.w, tex.h);
    im.w = tex.w * 4, im.h = tex.h * 4;
    return true;
}

const char* FileOf(const std::string& name) {
    if (name == "title_card")
        return "title_card.png";
    if (name == "background_standard")
        return "background_standard.png";
    if (name == "background_standard_4_3")
        return "background_standard_4_3.png";
    if (name == "options_background")
        return "options_background.jpg";
    return nullptr;
}

// (under g_mutex)
Img& GetImage(const std::string& name) {
    auto it = g_images.find(name);
    if (it != g_images.end())
        return it->second;
    Img& im = g_images[name];
    // Button prompt icons (btn_ps_l1, btn_xb_x, ...): our own drawings in menu/buttons/.
    std::string file = FileOf(name) != nullptr ? FileOf(name) : "";
    if (file.empty() && name.rfind("btn_", 0) == 0)
        file = "buttons/" + name + ".png";
    if (name.rfind("coop_", 0) == 0) {
        im.ok = LoadCoop(name, im);
        if (im.ok)
            BleedFar(im.rgba, im.w, im.h, 4);
    } else if (!file.empty()) {
        im.ok = CustomLoad("menu_assets/" + file, im.rgba, im.w, im.h) ||
                PakLoad("menu/" + file, im.rgba, im.w, im.h);
        if (im.ok)
            BleedFar(im.rgba, im.w, im.h, 4);
    }
    Log("menu: %s %s", name.c_str(), im.ok ? "cargada" : "no disponible");
    return im;
}

bool CbImage(const char* name, AuroraMenuImage* out) {
    std::lock_guard lock(g_mutex);
    const Img& im = GetImage(name);
    if (!im.ok)
        return false;
    *out = {im.rgba.data(), im.w, im.h};
    return true;
}

bool CbWord(int lang, const char* id, const char* utf8, AuroraMenuImage* out) {
    std::lock_guard lock(g_mutex);
    const std::string key = std::to_string(lang) + "|" + id + "|" + utf8;
    auto it = g_words.find(key);
    if (it == g_words.end()) {
        Img im;
        im.ok = MenuWord(lang, id, utf8, im.rgba, im.w, im.h) && im.w > 0 && im.h > 0;
        if (im.ok) {
            TrimSides(im);
            BleedFar(im.rgba, im.w, im.h, 4);
        }
        it = g_words.emplace(key, std::move(im)).first;
    }
    if (!it->second.ok)
        return false;
    *out = {it->second.rgba.data(), it->second.w, it->second.h};
    return true;
}

bool CbFont(bool hd, AuroraMenuFont* out) {
    std::lock_guard lock(g_mutex);
    const Font& f = GetFont(hd);
    if (!f.ok)
        return false;
    out->atlas[0] = {f.sheets.rgba4x.data(), 1024, 3072};
    out->atlas[1] = {f.rgba2x.data(), 512, 1536};
    out->scale[0] = 4, out->scale[1] = 2;
    for (int c = 0; c < 256; ++c)
        out->glyphs[c] = {f.sheets.sheet[c], f.sheets.x0[c], f.sheets.x1[c], f.sheets.y0[c]};
    out->top = 2.f, out->bottom = 23.5f;  // the rows the game's quads show (hd_font.cpp)
    out->cap = float(f.sheets.cap), out->base = float(f.sheets.base);
    return true;
}

void Preload() {
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    AuroraMenuImage im{};
    for (const char* n : {"title_card", "background_standard", "background_standard_4_3", "options_background"})
        CbImage(n, &im);
    AuroraMenuFont* f = new AuroraMenuFont{};
    CbFont(g_settings.hd_font, f);
    delete f;
}

}  // namespace

void MenuAssetsInvalidateFont() {
    std::lock_guard lock(g_mutex);
    g_fonts.erase(true);
}

void MenuAssetsInit() {
    static const AuroraMenuAssets kAssets{&CbImage, &CbWord, &CbFont};
    aurora_pcmenu_set_assets(&kAssets);
    std::thread(Preload).detach();
}

}  // namespace sh
