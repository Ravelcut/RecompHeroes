// HD menu words: disc word textures (by texel hash) replaced by 4x versions with our text layers
// (HDMenus_<lang>.pak), built ahead on a worker thread.
// Notas: docs/notas_codigo.md#menu_words
#include "disc_assets.h"
#include "platform.h"
#include "runtime.h"

#include <xxhash.h>
#include <zstd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace gxruntime::gxcore {
extern std::atomic_uint g_texture_replace_generation;
}

namespace sh {
bool LoadFileRgba(const std::filesystem::path& path, std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h);  // custom_assets.cpp

namespace {

// By g_game_language. Only English and Spanish ship: French, German and Italian (branch
// idiomas-fr-de-it) are left out, and an HDMenus_<lang>.pak of theirs left by an older build is ignored.
const char* const kLangDir[5] = {"en", nullptr, nullptr, "es", nullptr};
constexpr uint32_t kScale = 4;

// A final 4x texture built ahead: zstd frame of its RGBA (a word is mostly clear, so 1-2 MB of RGBA
// keeps in tens of KB; unpacking it costs a fraction of a millisecond).
struct Packed {
    std::vector<uint8_t> z;
    uint32_t w = 0, h = 0;
};
using PackedPtr = std::shared_ptr<const Packed>;
std::mutex g_pack_mu;  // the hd slots below: written by the builder, read by the texture hook

PackedPtr Pack(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h) {
    auto p = std::make_shared<Packed>();
    p->z.resize(ZSTD_compressBound(rgba.size()));
    const size_t n = ZSTD_compress(p->z.data(), p->z.size(), rgba.data(), rgba.size(), 1);
    if (ZSTD_isError(n))
        return nullptr;
    p->z.resize(n);
    p->z.shrink_to_fit();
    p->w = w, p->h = h;
    return p;
}

bool Unpack(const Packed& p, std::vector<uint8_t>& out, uint32_t& w, uint32_t& h) {
    out.resize(size_t(p.w) * p.h * 4);
    const size_t n = ZSTD_decompress(out.data(), out.size(), p.z.data(), p.z.size());
    if (ZSTD_isError(n) || n != out.size())
        return false;
    w = p.w, h = p.h;
    return true;
}

PackedPtr Built(const PackedPtr& slot) {
    std::lock_guard lock(g_pack_mu);
    return slot;
}

struct Box {
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0, tx0 = 0, tx1 = 0;  // rebuild x0..x1, y0..y1 from the columns outside tx0..tx1
};
struct Word {
    std::string id;     // layer menu_words/<lang>/<id>.png (or menu_words/<id>.png when it has a '/')
    std::string layer;  // that path
    std::string arc;    // disc archive (build order)
    uint32_t w = 0, h = 0;
    bool art = false;   // letters over disc art: the boxes are cleaned, the texture upscaled, the layer on top
    int period = 0;     // "art/<p>": a bar of repeating cells, rebuilt from the same cell column p, 2p... away
    std::vector<Box> boxes;
    std::vector<uint8_t> rgba;  // the player's texture, decoded here
    PackedPtr hd;               // built ahead (g_pack_mu); valid for these exact texels
};

// Mission cards (stgtitle/mission/*S00.bmp): white text on black, loaded by the game from BMP
// files and converted to C4 at run time, so they are recognised by their pixels, compared with
// the player's own BMP files (grey levels within a few steps: the palette goes through RGB565).
constexpr uint32_t kMissionW = 512, kMissionH = 64;
struct Mission {
    std::string id;            // layer menu_words/<lang>/mission/<id>.png
    std::string layer;         // that path
    std::vector<uint8_t> lum;  // the disc card, kMissionW x kMissionH, top row first
    PackedPtr hd;              // built ahead (g_pack_mu)
};
// The words of one language, loaded the first time the game shows it (a language changed in the
// game's Options loads its own; the ones loaded stay, so the render thread never reads freed ones).
struct LangWords {
    std::string dir;  // "menu_words/<lang>/", set before its Worker starts
    std::unordered_multimap<uint64_t, Word> words;  // by XXH3 of the texels
    std::vector<Mission> missions;
    std::atomic<bool> ready{false};  // words and missions loaded (read without the lock from here on)
    std::vector<uint8_t> pause_word;  // pause_opciones.png decoded (MenuWordsPauseWord)
    uint32_t pause_w = 0, pause_h = 0;
    std::atomic<bool> pause_ready{false};
};
LangWords g_langs[5];
std::atomic<LangWords*> g_cur{nullptr};  // the game's language, when HD fonts are on and it has words

std::string LayerPath(const std::string& dir, const std::string& id) {
    return id.find('/') != std::string::npos ? "menu_words/" + id + ".png" : dir + id + ".png";
}

// 4 / 8 bit palettised BMP (BI_RGB) to grey levels, top row first.
bool BmpLum(const std::vector<uint8_t>& f, std::vector<uint8_t>& lum) {
    auto u16 = [&](size_t o) { return uint32_t(f[o] | f[o + 1] << 8); };
    auto u32 = [&](size_t o) { return u16(o) | u16(o + 2) << 16; };
    if (f.size() < 54 || f[0] != 'B' || f[1] != 'M')
        return false;
    const uint32_t off = u32(10), hdr = u32(14), w = u32(18), bpp = u16(28), comp = u32(30);
    const int32_t hs = int32_t(u32(22));
    const uint32_t h = uint32_t(hs < 0 ? -hs : hs);
    if (w != kMissionW || h != kMissionH || (bpp != 4 && bpp != 8) || comp != 0)
        return false;
    const uint32_t ncol = u32(46) ? u32(46) : (1u << bpp), pal = 14 + hdr;
    const size_t stride = ((size_t(w) * bpp + 31) / 32) * 4;
    if (pal + size_t(ncol) * 4 > f.size() || off + stride * h > f.size())
        return false;
    lum.assign(size_t(w) * h, 0);
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* row = &f[off + stride * (hs < 0 ? y : h - 1 - y)];
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t i = bpp == 8 ? row[x] : (x & 1 ? row[x / 2] & 15 : row[x / 2] >> 4);
            if (i < ncol) {
                const uint8_t* c = &f[pal + i * 4];  // B G R x
                lum[size_t(y) * w + x] = uint8_t((c[0] + c[1] + c[2]) / 3);
            }
        }
    }
    return true;
}

void LoadMissions(LangWords& L) {
    std::vector<uint8_t> txt;
    if (!PakFile(L.dir + "mission/missions.txt", txt))
        return;
    std::istringstream all(std::string(txt.begin(), txt.end()));
    for (std::string line; std::getline(all, line);) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty() || line[0] == '#')
            continue;
        std::istringstream ls(line);
        std::string layer, bmp;
        if (!(ls >> layer >> bmp))
            continue;
        Mission m;
        if (!BmpLum(disc::ReadAll(g_game_dir / "files" / "stgtitle" / "mission" /
                                        std::filesystem::path(std::u8string(bmp.begin(), bmp.end()))), m.lum)) {
            Log("menu words: %s no está en el disco", bmp.c_str());
            continue;
        }
        m.id = layer.size() > 4 && layer.compare(layer.size() - 4, 4, ".png") == 0 ? layer.substr(0, layer.size() - 4)
                                                                                   : layer;
        m.layer = L.dir + "mission/" + m.id + ".png";
        L.missions.push_back(std::move(m));
    }
    Log("menu words: %zu carteles de misión HD", L.missions.size());
}

// The disc card these pixels are, or null: mean grey difference under 12 levels (the cards differ
// from each other by whole letters).
const Mission* FindMission(const LangWords& L, const uint8_t* rgba) {
    const Mission* best = nullptr;
    uint64_t best_d = uint64_t(kMissionW) * kMissionH * 12u;
    for (const Mission& m : L.missions) {
        uint64_t d = 0;
        for (size_t i = 0; i < m.lum.size() && d < best_d; ++i)
            d += uint64_t(std::abs(int(m.lum[i]) - int(rgba[i * 4])));
        if (d < best_d)
            best_d = d, best = &m;
    }
    return best;
}
std::atomic<bool> g_active{false};  // HD fonts on and words for the game's language (read by the render thread)

void Load(LangWords& L) {
    std::vector<uint8_t> txt;
    if (!PakFile(L.dir + "words.txt", txt)) {
        Log("menu words: SonicHeroes.pak sin %swords.txt", L.dir.c_str());
        return;
    }
    std::map<std::string, std::vector<uint8_t>> txds;  // "<archive>|<txd>"
    std::string all(txt.begin(), txt.end());
    size_t pos = 0;
    int found = 0, missing = 0;
    while (pos < all.size()) {
        size_t end = all.find('\n', pos);
        if (end == std::string::npos)
            end = all.size();
        const std::string line = all.substr(pos, end - pos);
        pos = end + 1;
        if (line.empty() || line[0] == '#')
            continue;
        std::string arc, txd, tex, layer, mode;
        unsigned w = 0, h = 0;
        Word wd;
        std::istringstream ls(line);
        if (!(ls >> arc >> txd >> tex >> w >> h >> layer >> mode))
            continue;
        wd.art = mode.compare(0, 3, "art") == 0;
        if (wd.art && mode.size() > 4 && mode[3] == '/')
            wd.period = std::atoi(mode.c_str() + 4);
        bool bad = false;
        for (Box b; wd.art && (ls >> b.x0 >> b.y0 >> b.x1 >> b.y1 >> b.tx0 >> b.tx1);) {
            bad |= b.x0 < 0 || b.y0 < 0 || b.x1 >= int(w) || b.y1 >= int(h) || b.x0 > b.x1 || b.y0 > b.y1;
            wd.boxes.push_back(b);
        }
        if (bad)
            continue;
        const std::string key = arc + "|" + txd;
        auto it = txds.find(key);
        if (it == txds.end()) {
            std::vector<uint8_t> t;
            if (!disc::OneFile(disc::ReadAll(g_game_dir / "files" / arc), txd.c_str(), t))
                t.clear();
            it = txds.emplace(key, std::move(t)).first;
        }
        disc::Tex dt;
        std::vector<uint8_t> texels;
        if (it->second.empty() || !disc::TxdTexels(it->second, tex.c_str(), dt, texels) || dt.w != w || dt.h != h) {
            Log("menu words: %s no está en el disco", layer.c_str());
            ++missing;
            continue;
        }
        std::string id = layer;
        if (id.size() > 4 && id.compare(id.size() - 4, 4, ".png") == 0)
            id.resize(id.size() - 4);
        wd.id = id;
        wd.layer = LayerPath(L.dir, id);
        wd.arc = arc;
        wd.w = w, wd.h = h;
        wd.rgba = std::move(dt.rgba);
        L.words.emplace(XXH3_64bits(texels.data(), texels.size()), std::move(wd));
        ++found;
    }
    Log("menu words: %s%d texturas HD (%d no encontradas en el disco)", L.dir.c_str() + 11, found, missing);
    LoadMissions(L);
    L.ready.store(found > 0 || !L.missions.empty(), std::memory_order_release);
}

// 4x premultiplied Catmull-Rom of RGBA8 (no dark fringes at cut-out edges, no blocky photos).
std::vector<uint8_t> Upscale(const uint8_t* src, uint32_t w, uint32_t h) {
    const uint32_t W = w * kScale, H = h * kScale;
    std::vector<float> pm(size_t(w) * h * 4);
    for (size_t i = 0; i < size_t(w) * h; ++i) {
        const float a = src[i * 4 + 3] / 255.f;
        pm[i * 4 + 0] = src[i * 4 + 0] * a;
        pm[i * 4 + 1] = src[i * 4 + 1] * a;
        pm[i * 4 + 2] = src[i * 4 + 2] * a;
        pm[i * 4 + 3] = float(src[i * 4 + 3]);
    }
    auto cubic = [](float t) {
        t = std::fabs(t);
        constexpr float a = -0.5f;
        if (t < 1.f)
            return ((a + 2.f) * t - (a + 3.f)) * t * t + 1.f;
        if (t < 2.f)
            return ((a * t - 5.f * a) * t + 8.f * a) * t - 4.f * a;
        return 0.f;
    };
    struct Taps {
        int i[4];
        float k[4];
    };
    auto taps = [&](uint32_t n, uint32_t N) {
        std::vector<Taps> out(N);
        for (uint32_t X = 0; X < N; ++X) {
            const float f = (X + 0.5f) / kScale - 0.5f;
            const int x0 = int(std::floor(f));
            const float t = f - x0;
            Taps& tp = out[X];
            float sum = 0.f;
            for (int j = 0; j < 4; ++j) {
                tp.i[j] = std::clamp(x0 - 1 + j, 0, int(n) - 1);
                tp.k[j] = cubic(t - float(j - 1));
                sum += tp.k[j];
            }
            for (float& k : tp.k)
                k /= sum;
        }
        return out;
    };
    const std::vector<Taps> tx = taps(w, W), ty = taps(h, H);
    std::vector<float> mid(size_t(W) * h * 4);
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t X = 0; X < W; ++X) {
            const Taps& tp = tx[X];
            float* o = &mid[(size_t(y) * W + X) * 4];
            for (int j = 0; j < 4; ++j) {
                const float* s = &pm[(size_t(y) * w + tp.i[j]) * 4];
                for (int c = 0; c < 4; ++c)
                    o[c] += s[c] * tp.k[j];
            }
        }
    std::vector<uint8_t> out(size_t(W) * H * 4);
    for (uint32_t Y = 0; Y < H; ++Y) {
        const Taps& tp = ty[Y];
        for (uint32_t X = 0; X < W; ++X) {
            float v[4] = {0.f, 0.f, 0.f, 0.f};
            for (int j = 0; j < 4; ++j) {
                const float* s = &mid[(size_t(tp.i[j]) * W + X) * 4];
                for (int c = 0; c < 4; ++c)
                    v[c] += s[c] * tp.k[j];
            }
            uint8_t* o = &out[(size_t(Y) * W + X) * 4];
            const float a = std::clamp(v[3], 0.f, 255.f);
            if (a < 0.5f) {
                o[0] = o[1] = o[2] = o[3] = 0;
                continue;
            }
            for (int c = 0; c < 3; ++c)
                o[c] = uint8_t(std::lround(std::clamp(v[c] * 255.f / a, 0.f, 255.f)));
            o[3] = uint8_t(std::lround(a));
        }
    }
    // Clear texels take an opaque neighbour's colour (bilinear sampling of the edge).
    std::vector<uint8_t> bled = out;
    for (uint32_t Y = 0; Y < H; ++Y)
        for (uint32_t X = 0; X < W; ++X) {
            uint8_t* o = &bled[(size_t(Y) * W + X) * 4];
            if (o[3] != 0)
                continue;
            int sum[3] = {0, 0, 0}, cnt = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int sx = int(X) + dx, sy = int(Y) + dy;
                    if (sx < 0 || sy < 0 || sx >= int(W) || sy >= int(H))
                        continue;
                    const uint8_t* s = &out[(size_t(sy) * W + sx) * 4];
                    if (s[3] == 0)
                        continue;
                    sum[0] += s[0], sum[1] += s[1], sum[2] += s[2], ++cnt;
                }
            if (cnt)
                o[0] = uint8_t(sum[0] / cnt), o[1] = uint8_t(sum[1] / cnt), o[2] = uint8_t(sum[2] / cnt);
        }
    return bled;
}

// The letters' box rebuilt from each row's colour outside the letters (the bars behind the words
// are flat or vertical gradients): a trimmed mean per channel, a quarter of the samples dropped at
// each end, so an odd column (a frame edge) does not tint the row and a dither keeps its average.
void CleanBox(std::vector<uint8_t>& img, const Word& wd, const Box& b) {
    if (wd.period > 0) {  // the letters' columns copied from the nearest same-phase column outside them
        for (int y = b.y0; y <= b.y1; ++y)
            for (int x = std::max(b.tx0, b.x0); x <= std::min(b.tx1, b.x1); ++x)
                for (int k = 1; k < 64; ++k) {
                    int src = -1;
                    if (x - k * wd.period >= b.x0 && x - k * wd.period < b.tx0)
                        src = x - k * wd.period;
                    else if (x + k * wd.period <= b.x1 && x + k * wd.period > b.tx1)
                        src = x + k * wd.period;
                    if (src < 0)
                        continue;
                    std::memcpy(&img[(size_t(y) * wd.w + x) * 4], &img[(size_t(y) * wd.w + src) * 4], 4);
                    break;
                }
        return;
    }
    std::vector<uint8_t> v[4];
    for (int y = b.y0; y <= b.y1; ++y) {
        for (auto& c : v)
            c.clear();
        for (int x = b.x0; x <= b.x1; ++x) {
            if (x >= b.tx0 && x <= b.tx1)
                continue;
            const uint8_t* p = &img[(size_t(y) * wd.w + x) * 4];
            for (int c = 0; c < 4; ++c)
                v[c].push_back(p[c]);
        }
        const size_t n = v[0].size();
        if (n == 0)
            continue;
        const size_t k = n / 4, cnt = n - 2 * k;
        uint8_t m[4];
        for (int c = 0; c < 4; ++c) {
            std::sort(v[c].begin(), v[c].end());
            uint32_t sum = 0;
            for (size_t i = k; i < n - k; ++i)
                sum += v[c][i];
            m[c] = uint8_t((sum + cnt / 2) / cnt);
        }
        for (int x = b.x0; x <= b.x1; ++x)
            std::memcpy(&img[(size_t(y) * wd.w + x) * 4], m, 4);
    }
}

// Straight-alpha "over".
void Over(std::vector<uint8_t>& dst, const std::vector<uint8_t>& top) {
    for (size_t i = 0; i + 3 < dst.size() && i + 3 < top.size(); i += 4) {
        const uint32_t ta = top[i + 3];
        if (ta == 0)
            continue;
        if (ta == 255) {
            std::memcpy(&dst[i], &top[i], 4);
            continue;
        }
        const float a = ta / 255.f, b = dst[i + 3] / 255.f * (1.f - a), oa = a + b;
        for (int c = 0; c < 3; ++c)
            dst[i + c] = uint8_t(std::lround((top[i + c] * a + dst[i + c] * b) / oa));
        dst[i + 3] = uint8_t(std::lround(oa * 255.f));
    }
}

}  // namespace

namespace {

// HUD digits: font/a_num_sa.png + a_num_sb.png, which the game makes into one 128x128 RGB5A3 texture:
// colour = the white digits (0-9 : / star !), alpha = the same digits grown and blurred, so the black
// around them shows as their rim (score, time, rings, results). Redrawn at 4x from the player's own
// texture: the digits' edges traced sharp (bicubic to 16x, cut at half, box back to 4x) and the rim =
// those digits grown 3 HD px with a 1.2 px soft edge (the disc's rim width, fitted).
constexpr uint64_t kHudDigitsHash = 0xfe4c55f994e45326ull;
constexpr uint32_t kHudDigitsSize = 128;

float Cubic(float x) {  // Keys a = -0.5
    x = std::fabs(x);
    if (x < 1.f)
        return (1.5f * x - 2.5f) * x * x + 1.f;
    if (x < 2.f)
        return ((-0.5f * x + 2.5f) * x - 4.f) * x + 2.f;
    return 0.f;
}

// n source samples -> n*k, pixel centres aligned, edges clamped.
void CubicUp(const float* src, int n, int stride, int k, float* dst, int dstride) {
    for (int o = 0; o < n * k; o++) {
        const float x = (o + 0.5f) / k - 0.5f;
        const int x0 = int(std::floor(x));
        float v = 0.f;
        for (int t = -1; t <= 2; t++) {
            const int i = std::clamp(x0 + t, 0, n - 1);
            v += src[i * stride] * Cubic(x - float(x0 + t));
        }
        dst[o * dstride] = v;
    }
}

void HudDigits(const uint8_t* rgba, std::vector<uint8_t>& out) {
    constexpr int N = kHudDigitsSize, SS = 4, B = N * kScale * SS, H = N * kScale;  // B: 2048 samples
    std::vector<float> fill(N * N);
    for (int i = 0; i < N * N; i++) {
        const uint8_t* p = rgba + i * 4;
        const bool dot = p[0] > p[1] + 60;  // the red metric dots are not digits
        fill[i] = dot ? 0.f : (p[0] + p[1] + p[2]) / 765.f;
    }
    std::vector<float> rows(size_t(N) * B), big(size_t(B) * B);
    for (int y = 0; y < N; y++)
        CubicUp(&fill[size_t(y) * N], N, 1, kScale * SS, &rows[size_t(y) * B], 1);
    for (int x = 0; x < B; x++)
        CubicUp(&rows[x], N, B, kScale * SS, &big[x], B);
    std::vector<uint8_t> f4(size_t(H) * H), solid(size_t(H) * H);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < H; x++) {
            int c = 0;
            for (int sy = 0; sy < SS; sy++)
                for (int sx = 0; sx < SS; sx++)
                    c += big[size_t(y * SS + sy) * B + x * SS + sx] >= 0.5f;
            f4[size_t(y) * H + x] = uint8_t((c * 255 + SS * SS / 2) / (SS * SS));
            solid[size_t(y) * H + x] = f4[size_t(y) * H + x] >= 128 ? 255 : 0;
        }
    constexpr int R = 3;  // rim: square grow, then a small gaussian
    std::vector<uint8_t> t(solid.size()), g(solid.size());
    for (int y = 0; y < H; y++)
        for (int x = 0; x < H; x++) {
            uint8_t m = 0;
            for (int d = -R; d <= R; d++)
                m = std::max(m, solid[size_t(y) * H + std::clamp(x + d, 0, H - 1)]);
            t[size_t(y) * H + x] = m;
        }
    for (int y = 0; y < H; y++)
        for (int x = 0; x < H; x++) {
            uint8_t m = 0;
            for (int d = -R; d <= R; d++)
                m = std::max(m, t[size_t(std::clamp(y + d, 0, H - 1)) * H + x]);
            g[size_t(y) * H + x] = m;
        }
    constexpr float kSigma = 1.2f;
    constexpr int KR = 4;
    float kw[2 * KR + 1], ks = 0.f;
    for (int i = -KR; i <= KR; i++)
        ks += kw[i + KR] = std::exp(-0.5f * i * i / (kSigma * kSigma));
    std::vector<float> bh(solid.size());
    for (int y = 0; y < H; y++)
        for (int x = 0; x < H; x++) {
            float v = 0.f;
            for (int i = -KR; i <= KR; i++)
                v += kw[i + KR] * g[size_t(y) * H + std::clamp(x + i, 0, H - 1)];
            bh[size_t(y) * H + x] = v / ks;
        }
    out.assign(size_t(H) * H * 4, 0);
    for (int y = 0; y < H; y++)
        for (int x = 0; x < H; x++) {
            float v = 0.f;
            for (int i = -KR; i <= KR; i++)
                v += kw[i + KR] * bh[size_t(std::clamp(y + i, 0, H - 1)) * H + x];
            const size_t o = size_t(y) * H + x;
            const uint8_t f = f4[o];
            uint8_t* p = &out[o * 4];
            p[0] = p[1] = p[2] = f;
            p[3] = std::max(f, uint8_t(std::lround(std::min(255.f, v / ks))));
        }
}

// ---- Built ahead ----------------------------------------------------------------------------

// The final texture of a word, from the player's texture (rgba, w x h) and its layer.
bool ComposeWord(const Word& wd, const uint8_t* rgba, std::vector<uint8_t>& out, uint32_t& out_w, uint32_t& out_h) {
    std::vector<uint8_t> layer;
    uint32_t lw = 0, lh = 0;
    if (!PakLoad(wd.layer, layer, lw, lh) || lw != wd.w * kScale || lh != wd.h * kScale)
        return false;
    if (wd.art) {
        std::vector<uint8_t> base(rgba, rgba + size_t(wd.w) * wd.h * 4);
        for (const Box& b : wd.boxes)
            CleanBox(base, wd, b);
        out = Upscale(base.data(), wd.w, wd.h);
        Over(out, layer);
    } else {
        out = std::move(layer);
    }
    out_w = lw;
    out_h = lh;
    return true;
}

bool ComposeMission(const Mission& m, std::vector<uint8_t>& out, uint32_t& out_w, uint32_t& out_h) {
    return PakLoad(m.layer, out, out_w, out_h) && out_w == kMissionW * kScale &&
           out_h == kMissionH * kScale;
}

// HUD digits: the game builds its texture from font/a_num_sa.png (colour) and a_num_sb.png (alpha =
// its red) into RGB5A3, opaque texels 5:5:5, the others 4:4:4 with 3 bits of alpha. The same here,
// from the player's disc, decoded as gxcore decodes it: the hook compares it with the real one.
std::vector<uint8_t> g_hud_lo, g_hud_hd;
std::atomic<bool> g_hud_ready{false};

void BuildHudDigits() {
    std::vector<uint8_t> a, b;
    uint32_t aw = 0, ah = 0, bw = 0, bh = 0;
    const auto dir = g_game_dir / "files" / "font";
    if (!LoadFileRgba(dir / "a_num_sa.png", a, aw, ah) || !LoadFileRgba(dir / "a_num_sb.png", b, bw, bh) ||
        aw != kHudDigitsSize || ah != kHudDigitsSize || bw != kHudDigitsSize || bh != kHudDigitsSize)
        return;
    const auto x5 = [](int v) { return uint8_t(v << 3 | v >> 2); };
    const auto x4 = [](int v) { return uint8_t(v * 0x11); };
    const auto x3 = [](int v) { return uint8_t(v << 5 | v << 2 | v >> 1); };
    std::vector<uint8_t> lo(size_t(kHudDigitsSize) * kHudDigitsSize * 4);
    for (size_t i = 0; i < size_t(kHudDigitsSize) * kHudDigitsSize; ++i) {
        const uint8_t* c = &a[i * 4];
        uint8_t* o = &lo[i * 4];
        const int al = b[i * 4];
        if (al == 255)
            o[0] = x5(c[0] >> 3), o[1] = x5(c[1] >> 3), o[2] = x5(c[2] >> 3), o[3] = 255;
        else
            o[0] = x4(c[0] >> 4), o[1] = x4(c[1] >> 4), o[2] = x4(c[2] >> 4), o[3] = x3(al >> 5);
    }
    HudDigits(lo.data(), g_hud_hd);
    g_hud_lo = std::move(lo);
    g_hud_ready.store(true, std::memory_order_release);
}


// Disc archives in the order the game shows them: title and main menu first.
int ArcRank(const std::string& arc) {
    static const char* const kOrder[] = {"adv_title", "adv_mainmenu", "adv_fileselect", "game_disp", "adv_option",
                                         "adv_story", "adv_challenge", "stgtitle", "bob", "result", "adv_2p"};
    for (size_t i = 0; i < std::size(kOrder); ++i)
        if (arc.find(kOrder[i]) != std::string::npos)
            return int(i);
    return int(std::size(kOrder));
}

void Build(LangWords& L) {
    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    std::vector<Word*> order;
    for (auto& [hash, wd] : L.words)
        order.push_back(&wd);
    std::stable_sort(order.begin(), order.end(),
                     [](const Word* x, const Word* y) { return ArcRank(x->arc) < ArcRank(y->arc); });
    size_t raw = 0, packed = 0;
    int words = 0, missions = 0;
    for (Word* wd : order) {
        std::vector<uint8_t> out;
        uint32_t ow = 0, oh = 0;
        if (!ComposeWord(*wd, wd->rgba.data(), out, ow, oh))
            continue;
        PackedPtr p = Pack(out, ow, oh);
        if (!p)
            continue;
        raw += out.size(), packed += p->z.size(), ++words;
        std::lock_guard lock(g_pack_mu);
        wd->hd = std::move(p);
    }
    if (PakLoad(L.dir + "pause_opciones.png", L.pause_word, L.pause_w, L.pause_h))
        L.pause_ready.store(true, std::memory_order_release);
    static std::once_flag s_hud;  // the same in every language
    std::call_once(s_hud, BuildHudDigits);
    for (Mission& m : L.missions) {
        std::vector<uint8_t> out;
        uint32_t ow = 0, oh = 0;
        if (!ComposeMission(m, out, ow, oh))
            continue;
        PackedPtr p = Pack(out, ow, oh);
        if (!p)
            continue;
        raw += out.size(), packed += p->z.size(), ++missions;
        std::lock_guard lock(g_pack_mu);
        m.hd = std::move(p);
    }
    Log("menu words: listas %d texturas y %d carteles HD, dígitos del HUD %s (%.1f MB en memoria, %.0f MB sin comprimir), %.0f ms",
        words, missions, g_hud_ready.load() ? "sí" : "no", packed / 1048576.0, raw / 1048576.0,
        std::chrono::duration<double, std::milli>(Clock::now() - t0).count());
}

void Worker(LangWords* L) {
    plat::LowerThreadPriority();
    Load(*L);         // the hash of each texture: the hook can tell them (ready)
    if (L->ready.load(std::memory_order_acquire))
        Build(*L);    // then every final texture
}

std::atomic<bool> g_hd_on{false};  // "Fuente HD" as the texture hook sees it (switched with the cache flush)

// The word drawn for a disc texture (same texels, closest decoded colours: dim / lit buttons).
// out_d (optional): its texel distance (0 = exact).
const Word* FindWord(const LangWords& L, uint64_t hash, uint32_t w, uint32_t h, const uint8_t* rgba,
                     uint64_t* out_d = nullptr) {
    const auto range = L.words.equal_range(hash);
    const Word* best = nullptr;
    uint64_t best_d = ~0ull;
    for (auto it = range.first; it != range.second && best_d != 0; ++it) {
        const Word& wd = it->second;
        if (wd.w != w || wd.h != h)
            continue;
        uint64_t d = 0;
        for (size_t i = 0; i < wd.rgba.size() && d < best_d; ++i)
            d += uint64_t(std::abs(int(wd.rgba[i]) - int(rgba[i])));
        if (d < best_d)
            best_d = d, best = &wd;
    }
    if (out_d != nullptr)
        *out_d = best_d;
    return best;
}

}  // namespace

bool MenuWordsReplace(uint64_t hash, uint32_t w, uint32_t h, const uint8_t* rgba, std::vector<uint8_t>& out,
                      uint32_t& out_w, uint32_t& out_h) {
    const LangWords* L = g_cur.load(std::memory_order_acquire);
    if (!g_active.load(std::memory_order_relaxed) || L == nullptr || !L->ready.load(std::memory_order_acquire))
        return false;
    static const bool s_log = std::getenv("SH_MENU_WORDS_LOG") != nullptr;
    // SH_MENU_WORDS_VERIFY=1: each texture built ahead is also made the old way (from the texels the
    // hook got, at the moment) and compared byte for byte.
    static const bool s_verify = std::getenv("SH_MENU_WORDS_VERIFY") != nullptr;
    using Clock = std::chrono::steady_clock;
    const auto t0 = s_log ? Clock::now() : Clock::time_point{};
    const auto ms = [&] { return std::chrono::duration<double, std::milli>(Clock::now() - t0).count(); };
    if (hash == kHudDigitsHash && w == kHudDigitsSize && h == kHudDigitsSize) {
        const bool ready = g_hud_ready.load(std::memory_order_acquire) &&
                           std::memcmp(rgba, g_hud_lo.data(), g_hud_lo.size()) == 0;
        if (ready) {
            out = g_hud_hd;
            if (s_verify) {  // what the hook made from these texels before
                std::vector<uint8_t> now;
                HudDigits(rgba, now);
                Log("menu words: verificación dígitos del HUD: %s", now == out ? "idéntica" : "DIFERENTE");
            }
        } else {
            static std::vector<uint8_t> s_hd;  // built once (the disc texture never changes)
            static std::once_flag s_once;
            std::call_once(s_once, [rgba] { HudDigits(rgba, s_hd); });
            out = s_hd;
        }
        out_w = out_h = kHudDigitsSize * kScale;
        if (s_log)
            Log("menu words: dígitos del HUD (%016llx) %s %.2f ms", (unsigned long long)hash, ready ? "lista" : "al momento",
                ms());
        return true;
    }
    if (w == kMissionW && h == kMissionH && !L->missions.empty()) {
        if (const Mission* m = FindMission(*L, rgba)) {
            const PackedPtr p = Built(m->hd);
            if ((p && Unpack(*p, out, out_w, out_h)) || ComposeMission(*m, out, out_w, out_h)) {
                if (p && s_verify) {
                    std::vector<uint8_t> now;
                    uint32_t nw = 0, nh = 0;
                    Log("menu words: verificación misión %s: %s", m->id.c_str(),
                        ComposeMission(*m, now, nw, nh) && now == out && nw == out_w && nh == out_h ? "idéntica"
                                                                                                   : "DIFERENTE");
                }
                if (s_log)
                    Log("menu words: misión %s %s %.2f ms", m->id.c_str(), p ? "lista" : "al momento", ms());
                return true;
            }
        }
    }
    uint64_t best_d = ~0ull;
    const Word* best = FindWord(*L, hash, w, h, rgba, &best_d);
    if (best == nullptr)
        return false;
    // Built from the disc's own decode: valid unless the art under the letters differs (it never
    // did in tests; then it is made from these texels, as before).
    const PackedPtr p = !best->art || best_d == 0 ? Built(best->hd) : nullptr;
    if (!(p && Unpack(*p, out, out_w, out_h)) && !ComposeWord(*best, rgba, out, out_w, out_h))
        return false;
    if (p && s_verify) {
        std::vector<uint8_t> now;
        uint32_t nw = 0, nh = 0;
        Log("menu words: verificación %s: %s", best->id.c_str(),
            ComposeWord(*best, rgba, now, nw, nh) && now == out && nw == out_w && nh == out_h ? "idéntica" : "DIFERENTE");
    }
    if (s_log)
        Log("menu words: %s (%016llx) %s d=%llu %.2f ms", best->id.c_str(), (unsigned long long)hash,
            p ? "lista" : "al momento", (unsigned long long)best_d, ms());
    return true;
}

bool MenuWordsActive() { return g_active.load(std::memory_order_relaxed); }
bool MenuWordsReady() {
    const LangWords* L = g_cur.load(std::memory_order_acquire);
    return MenuWordsActive() && L != nullptr && L->ready.load(std::memory_order_acquire);
}

// A disc word texture in two parts (main menu EXIT card, main_menu_exit.cpp): its 4x letter layer
// (transparent elsewhere) and its 4x art with the letters' boxes cleaned. False: no HD word for it.
bool MenuWordsParts(uint64_t hash, uint32_t w, uint32_t h, const uint8_t* rgba, std::vector<uint8_t>* art,
                    std::vector<uint8_t>* layer) {
    if (!MenuWordsReady())
        return false;
    const Word* wd = FindWord(*g_cur.load(std::memory_order_acquire), hash, w, h, rgba);
    if (wd == nullptr || !wd->art)
        return false;
    if (layer != nullptr) {
        uint32_t lw = 0, lh = 0;
        if (!PakLoad(wd->layer, *layer, lw, lh) || lw != w * kScale || lh != h * kScale)
            return false;
    }
    if (art != nullptr) {
        std::vector<uint8_t> base(rgba, rgba + size_t(w) * h * 4);
        for (const Box& b : wd->boxes)
            CleanBox(base, *wd, b);
        *art = Upscale(base.data(), w, h);
    }
    return true;
}

bool HdFontOn() { return g_hd_on.load(std::memory_order_relaxed); }

// The PC pause menu's "Opciones" line (pause_options.cpp builds it from the disc's pause words):
// its HD version, in the style of the HD pause words.
bool MenuWordsPauseWord(std::vector<uint8_t>& rgba, uint32_t& w, uint32_t& h) {
    const LangWords* L = g_cur.load(std::memory_order_acquire);
    if (!MenuWordsActive() || L == nullptr)
        return false;
    if (L->pause_ready.load(std::memory_order_acquire)) {
        rgba = L->pause_word, w = L->pause_w, h = L->pause_h;
        return true;
    }
    return PakLoad(L->dir + "pause_opciones.png", rgba, w, h);
}

// "Fuente HD", once per game frame (game thread): both HD fonts switch here together, with one
// flush of the decoded textures. The old one (hd_font.cpp: the text atlases redrawn with Nunito,
// any language) has its letters prepared off the render thread; the menu words of the game's
// language are loaded and built (Worker) on another thread.
void MenuWordsFrame() {
    const bool on = g_settings.hd_font;
    static unsigned frames = 0;
    if (on) {
        HdFontPreload();
        if (++frames % 600u == 0)  // about every 10 s
            HdFontSaveLetters();
    }
    const int lang = g_game_language >= 0 ? g_game_language : g_settings.language;
    // Each language's words are loaded the first time the game shows it (also when the game's own
    // Options change it mid-session: the game then loads that language's textures).
    static bool checked[5] = {}, has[5] = {}, started[5] = {};
    static bool was_ready = false;
    const bool valid = lang >= 0 && lang < 5;
    if (valid && !checked[lang]) {
        checked[lang] = true;
        std::vector<uint8_t> probe;
        has[lang] = kLangDir[lang] != nullptr &&
                    PakFile(std::string("menu_words/") + kLangDir[lang] + "/words.txt", probe);
    }
    const bool want = on && valid && has[lang];
    if (want && !started[lang]) {
        started[lang] = true;
        g_langs[lang].dir = std::string("menu_words/") + kLangDir[lang] + "/";
        std::thread(Worker, &g_langs[lang]).detach();  // reads and unpacks the disc archives off the game thread
    }
    LangWords* cur = want ? &g_langs[lang] : nullptr;
    const bool switched = cur != g_cur.load(std::memory_order_relaxed);
    if (switched)
        g_cur.store(cur, std::memory_order_release);
    const bool ready = cur != nullptr && cur->ready.load(std::memory_order_acquire);
    // Cached decodes made before the words were ready, or with the other setting, are dropped.
    bool flush = false;
    if (on != g_hd_on.load(std::memory_order_relaxed)) {
        g_hd_on.store(on, std::memory_order_relaxed);
        flush = true;
    }
    if (switched || want != g_active.load(std::memory_order_relaxed) || (want && ready && !was_ready)) {
        g_active.store(want, std::memory_order_relaxed);
        flush = true;
    }
    if (flush)
        ++gxruntime::gxcore::g_texture_replace_generation;
    was_ready = ready;
}

}  // namespace sh
