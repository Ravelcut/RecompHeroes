// GDI+-like drawing for the Linux launcher / update window (ui_posix.h).
#include "bytes.h"
#include "ui_posix.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <fstream>

namespace sh::ui {
namespace {

constexpr float kPi = 3.14159265358979f;

ImU32 Col(Color c) { return IM_COL32(c.r, c.g, c.b, c.a); }


// (hhea ascender - descender) / unitsPerEm: ImGui sizes a font by that height, GDI+ by the em.
float EmToPixelHeight(const std::vector<uint8_t>& ttf) {
    if (ttf.size() < 12)
        return 1.f;
    const int n = Be16(&ttf[4]);
    int asc = 0, desc = 0, upem = 0;
    for (int i = 0; i < n && 12 + i * 16 + 16 <= (int)ttf.size(); i++) {
        const uint8_t* e = &ttf[12 + i * 16];
        const uint32_t off = Be32(e + 8);
        if (std::memcmp(e, "hhea", 4) == 0 && off + 8 <= ttf.size()) {
            asc = (int16_t)Be16(&ttf[off + 4]);
            desc = (int16_t)Be16(&ttf[off + 6]);
        } else if (std::memcmp(e, "head", 4) == 0 && off + 20 <= ttf.size()) {
            upem = Be16(&ttf[off + 18]);
        }
    }
    return upem > 0 && asc - desc > 0 ? float(asc - desc) / float(upem) : 1.f;
}

// JPEG frame size (SOFn marker).
bool JpegSize(const std::vector<uint8_t>& b, int& w, int& h) {
    size_t i = 2;
    while (i + 9 < b.size()) {
        if (b[i] != 0xFF) {
            i++;
            continue;
        }
        const uint8_t m = b[i + 1];
        if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7) || m == 0xFF) {
            i += m == 0xFF ? 1 : 2;
            continue;
        }
        const size_t len = Be16(&b[i + 2]);
        if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) {
            h = Be16(&b[i + 5]);
            w = Be16(&b[i + 7]);
            return w > 0 && h > 0;
        }
        i += 2 + len;
    }
    return false;
}

// Separable tent filter in premultiplied alpha: bilinear when enlarging, ~area average when shrinking.
std::vector<uint8_t> Resample(const std::vector<uint8_t>& src, int sw, int sh, int dw, int dh) {
    std::vector<float> pm(size_t(sw) * sh * 4);
    for (size_t i = 0; i < size_t(sw) * sh; i++) {
        const float a = src[i * 4 + 3] / 255.f;
        pm[i * 4 + 0] = src[i * 4 + 0] * a;
        pm[i * 4 + 1] = src[i * 4 + 1] * a;
        pm[i * 4 + 2] = src[i * 4 + 2] * a;
        pm[i * 4 + 3] = src[i * 4 + 3];
    }
    auto pass = [](const std::vector<float>& in, int w, int h, int nw, bool horizontal) {
        // Resizes the 'w' axis (horizontal) or the 'h' axis to nw.
        const int len = horizontal ? w : h, other = horizontal ? h : w;
        const float ratio = float(len) / float(nw);
        const float support = std::max(1.f, ratio);
        std::vector<float> out(size_t(nw) * other * 4);
        std::vector<float> wts;
        for (int d = 0; d < nw; d++) {
            const float centre = (d + 0.5f) * ratio - 0.5f;
            const int lo = std::max(0, (int)std::floor(centre - support)), hi = std::min(len - 1, (int)std::ceil(centre + support));
            wts.assign(size_t(hi - lo + 1), 0.f);
            float sum = 0.f;
            for (int s = lo; s <= hi; s++)
                sum += wts[size_t(s - lo)] = std::max(0.f, 1.f - std::fabs(s - centre) / support);
            if (sum <= 0.f)
                continue;
            for (int o = 0; o < other; o++) {
                float acc[4] = {0, 0, 0, 0};
                for (int s = lo; s <= hi; s++) {
                    const float wt = wts[size_t(s - lo)];
                    if (wt == 0.f)
                        continue;
                    const float* p = &in[(horizontal ? size_t(o) * w + s : size_t(s) * w + o) * 4];
                    for (int c = 0; c < 4; c++)
                        acc[c] += p[c] * wt;
                }
                float* q = &out[(horizontal ? size_t(o) * nw + d : size_t(d) * w + o) * 4];
                for (int c = 0; c < 4; c++)
                    q[c] = acc[c] / sum;
            }
        }
        return out;
    };
    std::vector<float> a = pass(pm, sw, sh, dw, true);
    std::vector<float> b = pass(a, dw, sh, dh, false);
    std::vector<uint8_t> out(size_t(dw) * dh * 4);
    for (size_t i = 0; i < size_t(dw) * dh; i++) {
        const float al = b[i * 4 + 3];
        const float k = al > 0.f ? 255.f / al : 0.f;
        for (int c = 0; c < 3; c++)
            out[i * 4 + c] = (uint8_t)std::clamp(std::lround(b[i * 4 + c] * k), 0l, 255l);
        out[i * 4 + 3] = (uint8_t)std::clamp(std::lround(al), 0l, 255l);
    }
    return out;
}

// UTF-8 -> code points.
std::vector<unsigned> Decode(const std::string& s) {
    std::vector<unsigned> cps;
    const char* p = s.c_str();
    const char* end = p + s.size();
    while (p < end) {
        unsigned c = 0;
        const int n = ImTextCharFromUtf8(&c, p, end);
        if (n <= 0)
            break;
        cps.push_back(c);
        p += n;
    }
    return cps;
}

std::string Encode(const std::vector<unsigned>& cps, size_t from, size_t to) {
    std::string s;
    for (size_t i = from; i < to && i < cps.size(); i++) {
        char buf[5] = {};
        s += ImTextCharToUtf8(buf, cps[i]);
    }
    return s;
}

constexpr unsigned kCheck = 0x2713;  // not in Nunito: drawn
constexpr float kCheckAdvance = 0.8f;  // em

}  // namespace

bool DecodeImage(const std::vector<uint8_t>& bytes, Image& out) {
    if (bytes.size() < 4)
        return false;
    if (bytes[0] == 0xFF && bytes[1] == 0xD8) {
        int w = 0, h = 0;
        if (!JpegSize(bytes, w, h))
            return false;
        out.rgba.assign(size_t(w) * h * 4, 0);
        if (!SDL_ConvertPixels(w, h, SDL_PIXELFORMAT_MJPG, bytes.data(), (int)bytes.size(), SDL_PIXELFORMAT_RGBA32,
                               out.rgba.data(), w * 4)) {
            out.rgba.clear();
            return false;
        }
        out.w = w;
        out.h = h;
        return true;
    }
    SDL_Surface* src = SDL_LoadPNG_IO(SDL_IOFromConstMem(bytes.data(), bytes.size()), true);
    if (src == nullptr)
        return false;
    SDL_Surface* s = SDL_ConvertSurface(src, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(src);
    if (s == nullptr)
        return false;
    out.w = s->w;
    out.h = s->h;
    out.rgba.resize(size_t(s->w) * s->h * 4);
    for (int y = 0; y < s->h; y++)
        std::memcpy(&out.rgba[size_t(y) * s->w * 4], (const uint8_t*)s->pixels + size_t(y) * s->pitch, size_t(s->w) * 4);
    SDL_DestroySurface(s);
    return true;
}

bool LoadImageFile(const std::filesystem::path& path, Image& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return DecodeImage(bytes, out);
}

// ------------------------------------------------------------------ canvas

Canvas::Canvas() {
    shared_ = std::make_unique<ImDrawListSharedData>();
    shared_->SetCircleTessellationMaxError(0.3f);
    shared_->CurveTessellationTol = 1.25f;
    shared_->InitialFringeScale = 1.f;
    shared_->InitialFlags = ImDrawListFlags_AntiAliasedLines | ImDrawListFlags_AntiAliasedFill | ImDrawListFlags_AllowVtxOffset;
    dl_ = std::make_unique<ImDrawList>(shared_.get());
}

Canvas::~Canvas() {
    dl_.reset();
    atlas_.reset();
    if (ren_ != nullptr)
        SDL_DestroyRenderer(ren_);  // and every texture made with it
    if (surface_ != nullptr)
        SDL_DestroySurface(surface_);
    if (win_ != nullptr) {
        SDL_DestroyWindow(win_);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
}

bool Canvas::OpenWindow(const char* title, int w, int h) {
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
        return false;
    win_ = SDL_CreateWindow(title, w, h, SDL_WINDOW_BORDERLESS | SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
    if (win_ == nullptr) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return false;
    }
    ren_ = SDL_CreateRenderer(win_, nullptr);
    if (ren_ == nullptr)
        ren_ = SDL_CreateRenderer(win_, SDL_SOFTWARE_RENDERER);
    if (ren_ == nullptr)
        return false;
    SDL_SetRenderVSync(ren_, 1);
    return true;
}

bool Canvas::OpenOffscreen(int w, int h) {
    surface_ = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32);
    if (surface_ == nullptr)
        return false;
    ren_ = SDL_CreateSoftwareRenderer(surface_);
    return ren_ != nullptr;
}

float Canvas::PixelDensity() const { return win_ != nullptr ? SDL_GetWindowPixelDensity(win_) : 1.f; }

void Canvas::SetFont(std::vector<uint8_t> ttf, std::vector<float> em_sizes) {
    ttf_ = std::move(ttf);
    sizes_ = std::move(em_sizes);
    em_to_px_ = EmToPixelHeight(ttf_);
    BuildFonts();
}

void Canvas::SetTransform(float s, float x, float y) {
    scale = s;
    ox = x;
    oy = y;
    if (s != font_scale_ && !ttf_.empty())
        BuildFonts();
}

void Canvas::BuildFonts() {
    font_scale_ = scale;
    fonts_.clear();
    atlas_ = std::make_unique<ImFontAtlas>();
    static const ImWchar kRanges[] = {0x0020, 0x00FF, 0x2010, 0x2027, 0};
    for (float em : sizes_) {
        ImFontConfig cfg;
        cfg.FontDataOwnedByAtlas = false;
        cfg.OversampleH = 2;
        cfg.OversampleV = 1;
        if (ImFont* f = atlas_->AddFontFromMemoryTTF(ttf_.data(), (int)ttf_.size(), em * em_to_px_ * scale, &cfg, kRanges))
            fonts_[em] = f;
    }
    if (fonts_.empty() || !atlas_->Build()) {
        fonts_.clear();
        return;
    }
    unsigned char* px = nullptr;
    int w = 0, h = 0;
    atlas_->GetTexDataAsRGBA32(&px, &w, &h);
    if (font_tex_ != nullptr)
        SDL_DestroyTexture(font_tex_);
    font_tex_ = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (font_tex_ != nullptr) {
        SDL_UpdateTexture(font_tex_, nullptr, px, w * 4);
        SDL_SetTextureBlendMode(font_tex_, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(font_tex_, SDL_SCALEMODE_LINEAR);
    }
    atlas_->SetTexID((ImTextureID)(uintptr_t)font_tex_);
    shared_->TexUvWhitePixel = atlas_->TexUvWhitePixel;
    shared_->TexUvLines = atlas_->TexUvLines;
    shared_->Font = fonts_.begin()->second;
    shared_->FontSize = shared_->Font->FontSize;
}

ImFont* Canvas::FontFor(float em, float* draw_px) {
    *draw_px = em * em_to_px_ * scale;
    ImFont* best = nullptr;
    float diff = FLT_MAX;
    for (const auto& [size, f] : fonts_)
        if (std::fabs(size - em) < diff) {
            diff = std::fabs(size - em);
            best = f;
        }
    return best;
}

void Canvas::Begin() {
    dl_->_ResetForNewFrame();
    dl_->PushTextureID((ImTextureID)(uintptr_t)font_tex_);
    dl_->PushClipRect(ImVec2(-8192.f, -8192.f), ImVec2(8192.f, 8192.f));
    clips_.clear();
}

void Canvas::End() {
    SDL_SetRenderDrawColor(ren_, 0, 0, 0, 255);
    SDL_SetRenderClipRect(ren_, nullptr);
    SDL_RenderClear(ren_);
    const ImDrawList& d = *dl_;
    std::vector<SDL_Vertex> verts((size_t)d.VtxBuffer.Size);
    for (int i = 0; i < d.VtxBuffer.Size; i++) {
        const ImDrawVert& v = d.VtxBuffer[i];
        verts[(size_t)i].position = {v.pos.x, v.pos.y};
        verts[(size_t)i].tex_coord = {v.uv.x, v.uv.y};
        verts[(size_t)i].color = {(v.col & 0xFF) / 255.f, ((v.col >> 8) & 0xFF) / 255.f, ((v.col >> 16) & 0xFF) / 255.f,
                                  ((v.col >> 24) & 0xFF) / 255.f};
    }
    std::vector<int> idx;
    int out_w = 0, out_h = 0;
    SDL_GetCurrentRenderOutputSize(ren_, &out_w, &out_h);
    for (const ImDrawCmd& cmd : d.CmdBuffer) {
        if (cmd.ElemCount == 0 || cmd.UserCallback != nullptr)
            continue;
        const int x0 = std::max(0, (int)std::floor(cmd.ClipRect.x)), y0 = std::max(0, (int)std::floor(cmd.ClipRect.y));
        const int x1 = std::min(out_w, (int)std::ceil(cmd.ClipRect.z)), y1 = std::min(out_h, (int)std::ceil(cmd.ClipRect.w));
        if (x1 <= x0 || y1 <= y0)
            continue;
        const SDL_Rect clip{x0, y0, x1 - x0, y1 - y0};
        SDL_SetRenderClipRect(ren_, &clip);
        idx.resize(cmd.ElemCount);
        for (unsigned i = 0; i < cmd.ElemCount; i++)
            idx[i] = (int)d.IdxBuffer[(int)(cmd.IdxOffset + i)] + (int)cmd.VtxOffset;
        SDL_RenderGeometry(ren_, (SDL_Texture*)(uintptr_t)cmd.GetTexID(), verts.data(), (int)verts.size(), idx.data(),
                           (int)idx.size());
    }
    SDL_SetRenderClipRect(ren_, nullptr);
    SDL_RenderPresent(ren_);
}

bool Canvas::SavePng(const char* path) { return surface_ != nullptr && SDL_SavePNG(surface_, path); }

std::vector<Pt> Canvas::RoundPts(const Rect& r, float rad) const {
    rad = std::min(rad, std::min(r.w, r.h) / 2);
    const int seg = std::clamp((int)std::ceil(rad * scale * 0.6f), 3, 24);
    std::vector<Pt> pts;
    pts.reserve(size_t(seg + 1) * 4);
    const Pt c[4] = {{r.x + rad, r.y + rad}, {r.R() - rad, r.y + rad}, {r.R() - rad, r.B() - rad}, {r.x + rad, r.B() - rad}};
    for (int k = 0; k < 4; k++) {
        const float a0 = kPi * (1.f + 0.5f * k);
        for (int i = 0; i <= seg; i++) {
            const float a = a0 + 0.5f * kPi * i / seg;
            pts.push_back({c[k].x + std::cos(a) * rad, c[k].y + std::sin(a) * rad});
        }
    }
    return pts;
}

void Canvas::FillPoly(const std::vector<Pt>& pts, Color c, bool aa) {
    if (pts.size() < 3)
        return;
    float area = 0.f;
    for (size_t i = 0; i < pts.size(); i++) {
        const Pt& a = pts[i];
        const Pt& b = pts[(i + 1) % pts.size()];
        area += a.x * b.y - b.x * a.y;
    }
    std::vector<ImVec2> dp(pts.size());
    for (size_t i = 0; i < pts.size(); i++) {
        const Pt p = D(area >= 0 ? pts[i] : pts[pts.size() - 1 - i]);  // clockwise (screen) for the AA fringe
        dp[i] = ImVec2(p.x, p.y);
    }
    const ImDrawListFlags flags = dl_->Flags;
    if (!aa)
        dl_->Flags &= ~ImDrawListFlags_AntiAliasedFill;
    dl_->AddConvexPolyFilled(dp.data(), (int)dp.size(), Col(c));
    dl_->Flags = flags;
}

void Canvas::Shade(int from, Pt p0, Pt p1, Color c0, Color c1) {
    const Pt a = D(p0), b = D(p1);
    const float dx = b.x - a.x, dy = b.y - a.y, len2 = std::max(1e-6f, dx * dx + dy * dy);
    for (int i = from; i < dl_->VtxBuffer.Size; i++) {
        ImDrawVert& v = dl_->VtxBuffer[i];
        const float t = std::clamp(((v.pos.x - a.x) * dx + (v.pos.y - a.y) * dy) / len2, 0.f, 1.f);
        const float k = ((v.col >> 24) & 0xFF) / 255.f;  // AA fringe
        auto mix = [t](uint8_t x, uint8_t y) { return x + (y - x) * t; };
        v.col = IM_COL32((int)std::lround(mix(c0.r, c1.r)), (int)std::lround(mix(c0.g, c1.g)), (int)std::lround(mix(c0.b, c1.b)),
                         (int)std::lround(mix(c0.a, c1.a) * k));
    }
}

void Canvas::FillPolyGrad(const std::vector<Pt>& pts, Pt p0, Pt p1, Color c0, Color c1, bool aa) {
    const int from = dl_->VtxBuffer.Size;
    FillPoly(pts, Rgba(255, 255, 255), aa);
    Shade(from, p0, p1, c0, c1);
}

void Canvas::FillRadial(const Rect& e, Color centre, Color edge) {
    const int n = 96;
    dl_->PrimReserve(n * 3, n + 1);
    const ImDrawIdx base = (ImDrawIdx)dl_->_VtxCurrentIdx;
    const ImVec2 uv = shared_->TexUvWhitePixel;
    const Pt c = D({e.x + e.w / 2, e.y + e.h / 2});
    dl_->PrimWriteVtx(ImVec2(c.x, c.y), uv, Col(centre));
    for (int i = 0; i < n; i++) {
        const float a = 2.f * kPi * i / n;
        const Pt p = D({e.x + e.w / 2 + std::cos(a) * e.w / 2, e.y + e.h / 2 + std::sin(a) * e.h / 2});
        dl_->PrimWriteVtx(ImVec2(p.x, p.y), uv, Col(edge));
    }
    for (int i = 0; i < n; i++) {
        dl_->PrimWriteIdx(base);
        dl_->PrimWriteIdx((ImDrawIdx)(base + 1 + i));
        dl_->PrimWriteIdx((ImDrawIdx)(base + 1 + (i + 1) % n));
    }
}

void Canvas::Stroke(const std::vector<Pt>& pts, bool closed, Color c, float width, bool round) {
    if (pts.size() < 2)
        return;
    std::vector<ImVec2> dp(pts.size());
    for (size_t i = 0; i < pts.size(); i++) {
        const Pt p = D(pts[i]);
        dp[i] = ImVec2(p.x, p.y);
    }
    dl_->AddPolyline(dp.data(), (int)dp.size(), Col(c), closed ? ImDrawFlags_Closed : ImDrawFlags_None, width * scale);
    if (round)  // round caps and joins
        for (const ImVec2& p : dp)
            dl_->AddCircleFilled(p, width * scale / 2, Col(c), 0);
}

void Canvas::StrokeDashed(const std::vector<Pt>& pts, Color c, float width, float dash, float gap) {
    float phase = 0.f;  // distance into the current dash+gap period
    for (size_t i = 0; i < pts.size(); i++) {
        const Pt a = pts[i], b = pts[(i + 1) % pts.size()];
        const float len = std::hypot(b.x - a.x, b.y - a.y);
        float at = 0.f;
        while (at < len) {
            const bool on = phase < dash;
            const float step = std::min(len - at, on ? dash - phase : dash + gap - phase);
            if (on) {
                const float t0 = at / len, t1 = (at + step) / len;
                Line({a.x + (b.x - a.x) * t0, a.y + (b.y - a.y) * t0}, {a.x + (b.x - a.x) * t1, a.y + (b.y - a.y) * t1}, c, width);
            }
            at += step;
            phase = std::fmod(phase + step, dash + gap);
        }
    }
}

void Canvas::Arc(const Rect& r, float start_deg, float sweep_deg, Color c, float width) {
    const int n = 48;
    std::vector<Pt> pts;
    for (int i = 0; i <= n; i++) {
        const float a = (start_deg + sweep_deg * i / n) * kPi / 180.f;
        pts.push_back({r.x + r.w / 2 + std::cos(a) * r.w / 2, r.y + r.h / 2 + std::sin(a) * r.h / 2});
    }
    Stroke(pts, false, c, width);
    for (const Pt& p : {pts.front(), pts.back()}) {
        const Pt d = D(p);
        dl_->AddCircleFilled(ImVec2(d.x, d.y), width * scale / 2, Col(c), 0);
    }
}

void Canvas::DrawImage(Image& img, const Rect& r) {
    if (!img)
        return;
    const int x = (int)std::lround(r.x * scale + ox), y = (int)std::lround(r.y * scale + oy);
    const int pw = std::max(1, (int)std::lround(r.w * scale)), ph = std::max(1, (int)std::lround(r.h * scale));
    if (img.tex == nullptr || img.tw != pw || img.th != ph) {
        if (img.tex != nullptr)
            SDL_DestroyTexture(img.tex);
        const std::vector<uint8_t> px = pw == img.w && ph == img.h ? img.rgba : Resample(img.rgba, img.w, img.h, pw, ph);
        img.tex = SDL_CreateTexture(ren_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, pw, ph);
        if (img.tex == nullptr)
            return;
        SDL_UpdateTexture(img.tex, nullptr, px.data(), pw * 4);
        SDL_SetTextureBlendMode(img.tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(img.tex, SDL_SCALEMODE_NEAREST);  // drawn 1:1
        img.tw = pw;
        img.th = ph;
    }
    dl_->AddImage((ImTextureID)(uintptr_t)img.tex, ImVec2((float)x, (float)y), ImVec2((float)(x + pw), (float)(y + ph)));
}

void Canvas::PushClip(const Rect& r) {
    dl_->PushClipRect(ImVec2(r.x * scale + ox, r.y * scale + oy), ImVec2(r.R() * scale + ox, r.B() * scale + oy), true);
}

void Canvas::PopClip() { dl_->PopClipRect(); }

// ------------------------------------------------------------------ text

float Canvas::TextWidth(const std::string& s, float em) {
    float px = 0.f;
    ImFont* f = FontFor(em, &px);
    if (f == nullptr)
        return 0.f;
    float w = 0.f;
    for (unsigned c : Decode(s)) {
        if (c == kCheck) {
            w += kCheckAdvance * em * scale;
            continue;
        }
        if (const ImFontGlyph* g = f->FindGlyph((ImWchar)c))
            w += g->AdvanceX * px / f->FontSize;
    }
    return w / scale;
}

Rect Canvas::Ink(const std::string& s, float em) {
    float px = 0.f;
    ImFont* f = FontFor(em, &px);
    if (f == nullptr)
        return {};
    const float k = px / f->FontSize;
    float x = 0.f, x0 = FLT_MAX, y0 = FLT_MAX, x1 = -FLT_MAX, y1 = -FLT_MAX;
    for (unsigned c : Decode(s)) {
        if (c == kCheck) {
            const float a = kCheckAdvance * em * scale, lh = LineHeight(em) * scale;
            x0 = std::min(x0, x + a * 0.1f), x1 = std::max(x1, x + a * 0.85f);
            y0 = std::min(y0, lh * 0.3f), y1 = std::max(y1, lh * 0.72f);
            x += a;
            continue;
        }
        const ImFontGlyph* g = f->FindGlyph((ImWchar)c);
        if (g == nullptr)
            continue;
        if (g->Visible) {
            x0 = std::min(x0, x + g->X0 * k), x1 = std::max(x1, x + g->X1 * k);
            y0 = std::min(y0, g->Y0 * k), y1 = std::max(y1, g->Y1 * k);
        }
        x += g->AdvanceX * k;
    }
    if (x0 > x1)
        return {};
    return {x0 / scale, y0 / scale, (x1 - x0) / scale, (y1 - y0) / scale};
}

void Canvas::DrawRun(const std::string& s, float em, Color c, float x, float y, bool bold) {
    float px = 0.f;
    ImFont* f = FontFor(em, &px);
    if (f == nullptr)
        return;
    float dx = std::floor(x * scale + ox);
    const float dy = std::floor(y * scale + oy);
    const std::vector<unsigned> cps = Decode(s);
    size_t i = 0;
    while (i < cps.size()) {
        if (cps[i] == kCheck) {
            const float a = kCheckAdvance * em * scale, lh = LineHeight(em) * scale, wd = std::max(1.5f, em * 0.13f * scale);
            const ImVec2 p[3] = {ImVec2(dx + a * 0.14f, dy + lh * 0.52f), ImVec2(dx + a * 0.38f, dy + lh * 0.68f),
                                 ImVec2(dx + a * 0.82f, dy + lh * 0.32f)};
            dl_->AddPolyline(p, 3, Col(c), ImDrawFlags_None, wd);
            for (const ImVec2& q : p)
                dl_->AddCircleFilled(q, wd / 2, Col(c), 0);
            dx += a;
            i++;
            continue;
        }
        size_t j = i;
        while (j < cps.size() && cps[j] != kCheck)
            j++;
        const std::string run = Encode(cps, i, j);
        dl_->AddText(f, px, ImVec2(dx, dy), Col(c), run.c_str(), run.c_str() + run.size());
        if (bold)  // Nunito has no bold: a second pass one pixel right
            dl_->AddText(f, px, ImVec2(dx + std::max(1.f, std::round(em * scale / 20.f)), dy), Col(c), run.c_str(),
                         run.c_str() + run.size());
        dx += f->CalcTextSizeA(px, FLT_MAX, 0.f, run.c_str(), run.c_str() + run.size()).x;
        i = j;
    }
}

std::vector<std::string> Canvas::Wrap(const std::string& s, float em, float width) {
    std::vector<std::string> lines;
    std::string line;
    size_t at = 0;
    while (at <= s.size()) {
        size_t sp = s.find(' ', at);
        if (sp == std::string::npos)
            sp = s.size();
        const std::string word = s.substr(at, sp - at);
        const std::string tryline = line.empty() ? word : line + " " + word;
        if (!line.empty() && TextWidth(tryline, em) > width) {
            lines.push_back(line);
            line = word;
        } else {
            line = tryline;
        }
        at = sp + 1;
    }
    if (!line.empty())
        lines.push_back(line);
    return lines;
}

std::string Canvas::Ellipsize(const std::string& s, float em, float width) {
    if (TextWidth(s, em) <= width)
        return s;
    const std::vector<unsigned> cps = Decode(s);
    // Keep the start and the end, drop the middle (GDI+ EllipsisPath).
    for (size_t drop = 1; drop < cps.size(); drop++) {
        const size_t keep = cps.size() - drop, head = keep / 2, tail = keep - head;
        const std::string t = Encode(cps, 0, head) + "\xE2\x80\xA6" + Encode(cps, cps.size() - tail, cps.size());
        if (TextWidth(t, em) <= width)
            return t;
    }
    return "\xE2\x80\xA6";
}

void Canvas::Text(const std::string& s, float em, bool bold, Color c, const Rect& r, Align h, Align v, bool ellipsis,
                  bool wrap) {
    const float pad = em / 6.f, avail = r.w - 2.f * pad;
    std::vector<std::string> lines;
    if (wrap)
        lines = Wrap(s, em, avail);
    else
        lines.push_back(ellipsis ? Ellipsize(s, em, avail) : s);
    const float lh = LineHeight(em), total = lh * lines.size();
    float y = v == Align::Near ? r.y : v == Align::Center ? r.y + (r.h - total) / 2 : r.B() - total;
    PushClip(r);
    for (const std::string& line : lines) {
        const float w = TextWidth(line, em);
        const float x = h == Align::Near ? r.x + pad : h == Align::Center ? r.x + (r.w - w) / 2 : r.R() - pad - w;
        DrawRun(line, em, c, x, y, bold);
        y += lh;
    }
    PopClip();
}

void Canvas::OutlinedAt(const std::string& s, float em, Pt p, Color fill, float outline, Color line) {
    // The outline: the text stamped around a ring of radius outline/2 (device pixels).
    const float rd = outline / 2 * scale;
    const int n = (int)std::ceil(rd);
    for (int dy = -n; dy <= n; dy++)
        for (int dx = -n; dx <= n; dx++) {
            const float d = std::sqrt(float(dx * dx + dy * dy));
            if ((dx == 0 && dy == 0) || d > rd + 0.35f || d < rd - 1.2f)
                continue;
            DrawRun(s, em, line, p.x + dx / scale, p.y + dy / scale, false);
        }
    DrawRun(s, em, fill, p.x, p.y, false);
}

Rect Canvas::Outlined(const std::string& s, float em, const Rect& r, Color fill, float outline, Color line) {
    const Rect ink = Ink(s, em);
    const Pt at{r.x + (r.w - ink.w) / 2 - ink.x, r.y + (r.h - ink.h) / 2 - ink.y};
    OutlinedAt(s, em, at, fill, outline, line);
    return {at.x + ink.x, at.y + ink.y, ink.w, ink.h};
}

}  // namespace sh::ui
