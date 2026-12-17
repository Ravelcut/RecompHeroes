// SPDX-License-Identifier: GPL-3.0-or-later
#include <atomic>
#include "gxruntime/gxcore/gxcore.hpp"
#include "gxruntime/gxcore/shader.hpp"
#include "gxruntime/gxcore/texture_decode.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <bit>
#include <cstring>
#include <algorithm>
#include <chrono>
#include <limits>
#include <type_traits>
#include <utility>
#include <unordered_map>
#include <mutex>
#include <vector>

namespace gxruntime::gxcore {

float g_perspective_x_scale = 1.f;
bool g_ui_smooth = false;
int g_ui_filter = 1;  // HUD/menu art: 0 game sampling, 1 bilinear, 2 scale2x 4x upscale
bool g_stage_active = false;
bool g_hud_force_4x3 = false;
bool g_split_screen = false;
bool g_hide_ui_2d = false;
bool g_interp_no_merge_3d = false;
std::uint32_t g_hud_frame = 0;  // presented frames (HUD text-line grouping)
std::uint64_t g_watch_hash[kWatchMax] = {};
std::uint32_t g_watch_seen[kWatchMax] = {};
unsigned g_watch_count = 0;
std::uint32_t g_opt_alive_frame = 0;
bool g_opt_pc_selected = false;
unsigned g_opt_title_slot = 1;
PauseOpt g_pause_opt;
namespace {
// PE pixel format (BP 0x43 bits 0-2): only RGBA6_Z24 (1) keeps alpha in the EFB (Dolphin
// EFBHasAlphaChannel). Never written = GXInit's RGB8_Z24.
bool efb_format_has_alpha(bool zcontrol_valid, std::uint32_t zcontrol) {
  return zcontrol_valid && (zcontrol & 7u) == 1u;
}
// Whether our EFB stores alpha writes and clears (see efb_format_has_alpha for the hardware rule).
bool efb_has_alpha(bool zcontrol_valid, std::uint32_t zcontrol) {
  // Off by default (0.9.4): the shipped pipeline seed (assets/pipelines) and players' caches hold the
  // alpha-kept states, and the Dolphin rule fixed nothing visible (issue #4). SH_EFB_NO_ALPHA=1 = Dolphin
  // rule (tests); making it the default needs a new seed and GXCorePipelineConfigVersion bump.
  static const bool dolphin = std::getenv("SH_EFB_NO_ALPHA") != nullptr;
  return !dolphin || efb_format_has_alpha(zcontrol_valid, zcontrol);
}
// Options PC hexagon textures, GX RGBA8 (4x4 tiles: 32 bytes AR then 32 bytes GB per tile).
struct OptTex {
  std::vector<std::uint8_t> gx;
  std::uint32_t w = 0, h = 0;
  float scale = 1.f;  // texels per texel of the low-resolution art (HD art: 4)
  std::uint32_t levels = 1;  // mip levels stored back to back in gx
};
// Slots 0-3: options PC hexagon. 4-7: unused. 8/9: main menu EXIT card (plain / selected).
constexpr unsigned kOptSlots = 10;
OptTex g_opt_tex[kOptSlots];
// Hexagon layout: everything moves left so the third upper hexagon fits (game's 4:3 NDC).
constexpr float kOptLayoutDx = -0.10f;

bool opt_screen_active() {
  if (g_opt_alive_frame != 0u && g_hud_frame - g_opt_alive_frame <= 3u)
    return true;
  for (unsigned i = 0; i < 2u && i < g_watch_count; ++i)
    if (g_watch_seen[i] != 0u && g_hud_frame - g_watch_seen[i] <= 3u)
      return true;
  return false;
}

// Appends w x h RGBA8 as GX RGBA8 tiles (partial tiles padded with transparent texels).
void append_gx_rgba8(std::vector<std::uint8_t>& gx, const std::uint8_t* rgba, std::uint32_t w,
                     std::uint32_t h) {
  for (std::uint32_t ty = 0; ty < h; ty += 4u)
    for (std::uint32_t tx = 0; tx < w; tx += 4u)
      for (int pass = 0; pass < 2; ++pass)
        for (std::uint32_t y = 0; y < 4u; ++y)
          for (std::uint32_t x = 0; x < 4u; ++x) {
            const std::uint32_t sx = tx + x, sy = ty + y;
            std::uint8_t p[4] = {0, 0, 0, 0};
            if (sx < w && sy < h)
              std::memcpy(p, rgba + (std::size_t(sy) * w + sx) * 4u, 4);
            gx.push_back(pass == 0 ? p[3] : p[1]);
            gx.push_back(pass == 0 ? p[0] : p[2]);
          }
}
}  // namespace

void set_opt_texture_scaled(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba,
                            float scale) {
  if (slot >= kOptSlots || rgba == nullptr || w == 0u || h == 0u)
    return;
  OptTex t;
  t.w = (w + 3u) & ~3u;
  t.h = (h + 3u) & ~3u;
  t.gx.reserve(std::size_t(t.w) * t.h * 4u);
  append_gx_rgba8(t.gx, rgba, w, h);
  t.scale = scale > 0.f ? scale : 1.f;
  g_opt_tex[slot] = std::move(t);
}
void set_opt_texture_mipped(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba) {
  if (slot >= kOptSlots || rgba == nullptr || w == 0u || h == 0u)
    return;
  OptTex t;
  t.w = (w + 3u) & ~3u;
  t.h = (h + 3u) & ~3u;
  t.levels = 0;
  // Premultiplied level (box filter without dark edges), level 0 padded to whole tiles.
  std::vector<float> cur(std::size_t(t.w) * t.h * 4u, 0.f);
  for (std::uint32_t y = 0; y < h; ++y)
    for (std::uint32_t x = 0; x < w; ++x) {
      const std::uint8_t* p = rgba + (std::size_t(y) * w + x) * 4u;
      float* q = &cur[(std::size_t(y) * t.w + x) * 4u];
      const float a = p[3] / 255.f;
      q[0] = p[0] / 255.f * a, q[1] = p[1] / 255.f * a, q[2] = p[2] / 255.f * a, q[3] = a;
    }
  std::uint32_t lw = t.w, lh = t.h;
  for (;;) {
    std::vector<std::uint8_t> level(std::size_t(lw) * lh * 4u);
    for (std::size_t i = 0; i < std::size_t(lw) * lh; ++i) {
      const float a = cur[i * 4u + 3u];
      for (int c = 0; c < 3; ++c)
        level[i * 4u + c] = a > 0.f ? std::uint8_t(std::min(cur[i * 4u + c] / a, 1.f) * 255.f + 0.5f) : 0u;
      level[i * 4u + 3u] = std::uint8_t(std::min(a, 1.f) * 255.f + 0.5f);
    }
    bleed_transparent(level, lw, lh, 2);  // bilinear edges blend into the art's colour, not black
    append_gx_rgba8(t.gx, level.data(), lw, lh);
    ++t.levels;
    if ((lw == 1u && lh == 1u) || t.levels == 11u)
      break;
    const std::uint32_t nw = std::max(lw >> 1, 1u), nh = std::max(lh >> 1, 1u);
    std::vector<float> next(std::size_t(nw) * nh * 4u, 0.f);
    for (std::uint32_t y = 0; y < nh; ++y)
      for (std::uint32_t x = 0; x < nw; ++x) {
        const std::uint32_t x0 = std::min(x * 2u, lw - 1u), x1 = std::min(x * 2u + 1u, lw - 1u);
        const std::uint32_t y0 = std::min(y * 2u, lh - 1u), y1 = std::min(y * 2u + 1u, lh - 1u);
        float* q = &next[(std::size_t(y) * nw + x) * 4u];
        for (int c = 0; c < 4; ++c)
          q[c] = 0.25f * (cur[(std::size_t(y0) * lw + x0) * 4u + c] + cur[(std::size_t(y0) * lw + x1) * 4u + c] +
                          cur[(std::size_t(y1) * lw + x0) * 4u + c] + cur[(std::size_t(y1) * lw + x1) * 4u + c]);
      }
    cur.swap(next);
    lw = nw, lh = nh;
  }
  g_opt_tex[slot] = std::move(t);
}
void set_opt_texture(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba) {
  set_opt_texture_scaled(slot, w, h, rgba, 1.f);
}
void set_opt_texture_exact(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba) {
  if (slot >= kOptSlots || rgba == nullptr || w == 0u || h == 0u)
    return;
  OptTex t;
  t.w = w, t.h = h;  // GX tiles padded past the edge (append_gx_rgba8), as the game's own textures
  t.gx.reserve(std::size_t((w + 3u) & ~3u) * ((h + 3u) & ~3u) * 4u);
  append_gx_rgba8(t.gx, rgba, w, h);
  g_opt_tex[slot] = std::move(t);
}
float g_perspective_min_width = 600.f;
bool g_hud_widescreen = false;
// Aspect (width / height) of the area the widescreen HUD is anchored to; 0 = the whole window.
// 1.6 (HUD 16:10): on a wider window the HUD stays a little closer to the centre.
float g_hud_area = 0.f;
std::uint32_t g_world_draw_count = 0;
std::uint32_t g_movie_draw_count = 0;
namespace {
std::mutex g_movie_mu;
MovieFrame g_movie;
}  // namespace
void set_movie_frame(const MovieFrame& frame) {
  std::lock_guard<std::mutex> l(g_movie_mu);
  g_movie = frame;
}
MovieFrame movie_frame() {
  std::lock_guard<std::mutex> l(g_movie_mu);
  return g_movie;
}
std::uint32_t g_still_draw_count = 0;
std::uint32_t g_logo_draw_count = 0;
std::uint64_t g_total_draws = 0;
std::uint64_t g_total_vertices = 0;
std::uint64_t g_particle_merged = 0;  // particle draws joined into a run (SH_DECODE_PROF)
bool g_prof_on = std::getenv("SH_DECODE_PROF") != nullptr;
static std::uint64_t g_prof_ns[9];
void prof_add(unsigned slot, std::uint64_t ns) { g_prof_ns[slot < 9u ? slot : 8u] += ns; }
std::uint64_t prof_now() {
  return std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::steady_clock::now().time_since_epoch())
                           .count());
}
static std::uint64_t g_prof_span = 0, g_prof_span_uniq = 0, g_prof_payload = 0;
static std::unordered_map<std::uint64_t, std::uint32_t> g_prof_spans;
static void prof_draw_inputs(const gxruntime::aurora_recomp::ConsumedDraw& draw) {
  g_prof_payload += draw.vertex_payload.size();
  for (std::uint32_t a = 0; a < draw.array_input_count; ++a) {
    const auto& in = draw.arrays[a];
    g_prof_span += in.span_size;
    if (g_prof_spans.emplace(std::uint64_t(in.base) << 32 | in.span_size, 1u).second)
      g_prof_span_uniq += in.span_size;
  }
}
static void prof_frame() {
  static std::uint64_t s_last = 0, s_frames = 0, s_draws0 = 0, s_verts0 = 0;
  const std::uint64_t now = prof_now();
  // Frames over 25 ms: their own split too (spikes vanish in the 120-frame average).
  static std::uint64_t s_snap[9] = {}, s_sd = 0, s_sv = 0, s_sp = 0;
  if (s_last != 0 && now - s_last > 25000000ull) {
    if (FILE* f = std::fopen("decodeprof.txt", "a")) {
      const double k = 1e-6;
      std::fprintf(f, "PICO frame %.1f: draw %.2f build %.2f (decode %.2f unif %.2f 2d %.2f resto %.2f) submit %.2f ms | %llu draws %llu verts, %llu particulas unidas\n",
                   (now - s_last) * k, (g_prof_ns[0] - s_snap[0]) * k, (g_prof_ns[1] - s_snap[1]) * k,
                   (g_prof_ns[4] - s_snap[4]) * k, (g_prof_ns[5] - s_snap[5]) * k, (g_prof_ns[6] - s_snap[6]) * k,
                   (g_prof_ns[7] - s_snap[7]) * k, (g_prof_ns[2] - s_snap[2]) * k,
                   (unsigned long long)(g_total_draws - s_sd), (unsigned long long)(g_total_vertices - s_sv), (unsigned long long)(g_particle_merged - s_sp));
      std::fclose(f);
    }
  }
  if (s_last != 0)
    g_prof_ns[3] += now - s_last;
  s_last = now;
  std::memcpy(s_snap, g_prof_ns, sizeof s_snap);
  s_sd = g_total_draws;
  s_sv = g_total_vertices;
  s_sp = g_particle_merged;
  if (++s_frames < 120)
    return;
  std::memset(s_snap, 0, sizeof s_snap);
  if (FILE* f = std::fopen("decodeprof.txt", "a")) {
    const double k = 1e-6 / double(s_frames);
    std::fprintf(f, "draw %.2f build %.2f (decode %.2f unif %.2f 2d %.2f resto %.2f) submit %.2f frame %.2f ms | %llu draws %llu verts per frame\n",
                 g_prof_ns[0] * k, g_prof_ns[1] * k, g_prof_ns[4] * k, g_prof_ns[5] * k, g_prof_ns[6] * k, g_prof_ns[7] * k, g_prof_ns[2] * k, g_prof_ns[3] * k,
                 (unsigned long long)((g_total_draws - s_draws0) / s_frames),
                 (unsigned long long)((g_total_vertices - s_verts0) / s_frames));
    std::fclose(f);
  }
  if (FILE* f = std::fopen("decodeprof.txt", "a")) {
    std::fprintf(f, "  entradas: payload %.2f MB, spans %.2f MB (unicos %.2f MB) por frame, draws NBT %.1f%c",
                 g_prof_payload / double(s_frames) / 1048576.0, g_prof_span / double(s_frames) / 1048576.0,
                 g_prof_span_uniq / double(s_frames) / 1048576.0, g_prof_ns[8] / double(s_frames), 10);
    std::fclose(f);
  }
  g_prof_span = g_prof_span_uniq = g_prof_payload = 0;
  s_draws0 = g_total_draws;
  s_verts0 = g_total_vertices;
  s_frames = 0;
  for (auto& v : g_prof_ns)
    v = 0;
}
bool g_texgen_normal_source = true;
int g_subtitle_bg = 0;
float g_subtitle_scale = 1.f;
bool g_texture_smooth = true;
bool g_movie_pillarbox = true;
// Menus in 4:3 (option menus_4_3, set per frame outside levels): every 2D element keeps the 4:3
// layout, centred (no anchoring or stretching to the window edges); the 3D view stays hor+ and the
// black side bars cover what lies outside the 4:3 area.
bool g_menu_4x3 = false;
unsigned g_texture_anisotropy = 8;
TextureReplaceFn g_texture_replace = nullptr;
HdTextCellsFn g_hd_text_cells = nullptr;
HdFontAtlasFn g_hd_font_atlas = nullptr;
HdFontCellsFn g_hd_font_cells = nullptr;
TextureDrawScaleFn g_texture_draw_scale = nullptr;
namespace {
std::unordered_map<std::uint64_t, std::pair<float, float>> g_ui_draw_scales;
std::uint64_t ui_scale_key(std::uint32_t address, std::uint8_t player) {
  return static_cast<std::uint64_t>(address) | (static_cast<std::uint64_t>(player) << 32);
}
}
void set_ui_draw_scale(std::uint32_t address, std::uint8_t player, float scale, float shift_x) {
  const std::uint64_t k = ui_scale_key(address, player);
  if (scale == 1.f && shift_x == 0.f)
    g_ui_draw_scales.erase(k);
  else
    g_ui_draw_scales[k] = {scale, shift_x};
}
float ui_draw_scale(std::uint32_t address, std::uint8_t player, float* shift_x) {
  *shift_x = 0.f;
  if (g_ui_draw_scales.empty())
    return 1.f;
  const auto it = g_ui_draw_scales.find(ui_scale_key(address, player));
  if (it == g_ui_draw_scales.end())
    return 1.f;
  *shift_x = it->second.second;
  return it->second.first;
}
std::atomic_uint g_texture_replace_generation = 0;
PromptKeyFn g_prompt_key = nullptr;
unsigned g_pack_texture_hits = 0;

namespace {

namespace ar = gxruntime::aurora_recomp;

std::uint32_t bits(std::uint32_t value, std::uint32_t count,
                   std::uint32_t shift) {
  return (value >> shift) & ((1u << count) - 1u);
}

// FogParam0/FogParam3 FloatValue (Dolphin BPMemory.cpp): mant(11)/exp(8)/sign(1)
// re-expanded to an IEEE-754 f32 (mantissa scaled from 11 to 23 bits).
float fog_param_float(std::uint32_t raw) {
  const std::uint32_t integral =
      (bits(raw, 1, 19) << 31) | (bits(raw, 8, 11) << 23) | (bits(raw, 11, 0) << 12);
  float f;
  std::memcpy(&f, &integral, sizeof f);
  return f;
}

} // namespace

// --- Register state ----------------------------------------------------------

void GxCoreState::reset() { *this = GxCoreState{}; }

void GxCoreState::apply(const ar::RenderStatePacket& state) {
  using ar::RenderStateKind;
  switch (state.kind) {
  case RenderStateKind::BpReg:
    if (state.index < 256u) {
      bp_regs_[state.index] = state.value;
      bp_valid_[state.index] = true;
      // TEV color/konst registers (BP 0xE0-0xE7, TevReg RA/BG). The TevRegType
      // bit (23) selects konst vs tev-color; the two alias the same address, so
      // route each half to its own store to keep both (BPMemory.h TevReg).
      if (state.index >= 0xE0u && state.index <= 0xE7u) {
        const std::uint32_t idx = (state.index - 0xE0u) / 2u;
        const bool is_bg = ((state.index - 0xE0u) & 1u) != 0u;
        auto sx11 = [](std::uint32_t v) {
          return static_cast<std::int32_t>(v << 21) >> 21; // sign-extend 11 bits
        };
        std::int32_t(&dst)[4] =
            bits(state.value, 1, 23) != 0u ? konst_color_[idx] : tev_color_[idx];
        if (!is_bg) {
          dst[0] = sx11(bits(state.value, 11, 0));  // red
          dst[3] = sx11(bits(state.value, 11, 12)); // alpha
        } else {
          dst[2] = sx11(bits(state.value, 11, 0));  // blue
          dst[1] = sx11(bits(state.value, 11, 12)); // green
        }
      }
    }
    break;
  case RenderStateKind::CpVcd:
    if (state.index == 0u) {
      vcd_lo_ = state.value;
      vcd_lo_valid_ = true;
    } else {
      vcd_hi_ = state.value;
      vcd_hi_valid_ = true;
    }
    break;
  case RenderStateKind::CpVat:
    if (state.index < 8u && state.aux0 < 3u) {
      vat_[state.index][state.aux0] = state.value;
      vat_valid_[state.index] |= static_cast<std::uint8_t>(1u << state.aux0);
    }
    break;
  default:
    break; // arrays/cull/etc. are handled by the inner consumer
  }
}

// --- Vertex decode (Dolphin VertexLoader semantics) ---------------------------

namespace {

// One payload element in GC attribute order. attr uses CP array numbering
// (0 pos, 1 nrm, 2/3 colors, 4-11 tex); matrix-index bytes use kMatIdx.
struct WalkEntry {
  enum Kind : std::uint8_t {
    kPosMtxIdx,
    kTexMtxIdx,
    kPos,
    kNormal,
    kColor,
    kTex,
  };
  Kind kind = kPos;
  std::uint8_t attr = 0;      // CP array index for indexed fetch
  std::uint8_t vcd_type = 0;  // 1 direct, 2 idx8, 3 idx16
  std::uint8_t format = 0;    // ComponentFormat / ColorFormat
  std::uint8_t count = 0;     // components (pos 2/3, tex 1/2, normal 3/9)
  std::uint8_t frac = 0;
  std::uint8_t out_slot = 0;  // color: 0/1; tex: 0-7
  std::uint32_t element_size = 0; // bytes of one element in the source array
};

bool component_scalar_size(std::uint32_t format, std::uint32_t* out) {
  switch (format) {
  case 0u: // u8
  case 1u: // s8
    *out = 1u;
    return true;
  case 2u: // u16
  case 3u: // s16
    *out = 2u;
    return true;
  case 4u: // f32
    *out = 4u;
    return true;
  default:
    return false;
  }
}

bool color_element_size(std::uint32_t format, std::uint32_t* out) {
  switch (format) {
  case 0u: // RGB565
  case 3u: // RGBA4444
    *out = 2u;
    return true;
  case 1u: // RGB888
  case 4u: // RGBA6666
    *out = 3u;
    return true;
  case 2u: // RGB888x
  case 5u: // RGBA8888
    *out = 4u;
    return true;
  default:
    return false;
  }
}

struct WalkLayout {
  WalkEntry entries[24];
  std::uint32_t entry_count = 0;
  std::uint32_t vertex_size = 0;
  bool has_pos_mtx_idx = false;
  bool has_tex_mtx_idx = false;
  bool has_normal = false;
  bool has_nbt = false; // normal attr carries binormal+tangent (emboss inputs)
  bool has_color[2] = {false, false};
  std::uint8_t uv_mask = 0;          // tex0-7 presence
  std::uint8_t tex_mtx_idx_mask = 0; // per-vertex TEXMTXIDX per texgen (0..3)
};

// Derive the payload walk from raw VCD/VAT (CPMemory.h bit positions).
bool derive_walk(std::uint32_t vcd_lo, std::uint32_t vcd_hi,
                 const std::uint32_t vat[3], WalkLayout& out) {
  out = WalkLayout{};
  std::uint32_t offset = 0;
  auto add = [&](const WalkEntry& entry, std::uint32_t payload_size) {
    out.entries[out.entry_count++] = entry;
    offset += payload_size;
  };

  if (bits(vcd_lo, 1, 0) != 0u) { // PosMatIdx
    out.has_pos_mtx_idx = true;
    add({.kind = WalkEntry::kPosMtxIdx, .vcd_type = 1}, 1u);
  }
  for (std::uint32_t t = 0; t < 8; ++t) { // TexMatIdx0-7
    if (bits(vcd_lo, 1, 1 + t) != 0u) {
      out.has_tex_mtx_idx = true;
      if (t < 4u)
        out.tex_mtx_idx_mask |= static_cast<std::uint8_t>(1u << t);
      add({.kind = WalkEntry::kTexMtxIdx,
           .vcd_type = 1,
           .out_slot = static_cast<std::uint8_t>(t)},
          1u);
    }
  }

  auto index_size = [](std::uint32_t type) -> std::uint32_t {
    return type == 2u ? 1u : 2u;
  };

  // Position (VCD bits 9-10; VAT g0 bits 0-8).
  {
    const std::uint32_t type = bits(vcd_lo, 2, 9);
    if (type == 0u)
      return false; // a draw without position is malformed
    const std::uint32_t elements = bits(vat[0], 1, 0) != 0u ? 3u : 2u;
    const std::uint32_t format = bits(vat[0], 3, 1);
    const std::uint32_t frac = bits(vat[0], 5, 4);
    std::uint32_t scalar = 0;
    if (!component_scalar_size(format, &scalar))
      return false;
    WalkEntry entry{.kind = WalkEntry::kPos,
                    .attr = 0,
                    .vcd_type = static_cast<std::uint8_t>(type),
                    .format = static_cast<std::uint8_t>(format),
                    .count = static_cast<std::uint8_t>(elements),
                    .frac = static_cast<std::uint8_t>(frac),
                    .element_size = elements * scalar};
    add(entry, type == 1u ? elements * scalar : index_size(type));
  }

  // Normal (VCD bits 11-12; VAT g0 bits 9-12). Decoded for stride only.
  {
    const std::uint32_t type = bits(vcd_lo, 2, 11);
    if (type != 0u) {
      out.has_normal = true;
      const bool nbt = bits(vat[0], 1, 9) != 0u;
      out.has_nbt = nbt;
      const std::uint32_t format = bits(vat[0], 3, 10);
      const bool index3 = bits(vat[0], 1, 31) != 0u;
      std::uint32_t scalar = 0;
      if (!component_scalar_size(format, &scalar))
        return false;
      const std::uint32_t elements = nbt ? 9u : 3u;
      // Normals use a FIXED fractional scale (not the VAT frac field): s8 => 6,
      // s16 => 14, f32 => 0 (GX/Dolphin VertexLoader normal decode).
      const std::uint32_t nfrac = format == 1u ? 6u : format == 3u ? 14u : 0u;
      WalkEntry entry{.kind = WalkEntry::kNormal,
                      .attr = 1,
                      .vcd_type = static_cast<std::uint8_t>(type),
                      .format = static_cast<std::uint8_t>(format),
                      .count = static_cast<std::uint8_t>(elements),
                      .frac = static_cast<std::uint8_t>(nfrac),
                      .element_size = nbt && index3 ? 3u * scalar
                                                    : elements * scalar};
      if (type == 1u) {
        add(entry, elements * scalar);
      } else if (nbt && index3) {
        // Three separate indices, one per 3-component normal.
        for (std::uint32_t n = 0; n < 3; ++n) {
          WalkEntry part = entry;
          part.count = 3;
          add(part, index_size(type));
        }
      } else {
        add(entry, index_size(type));
      }
    }
  }

  // Colors (VCD bits 13-14 / 15-16; VAT g0 bits 13-16 / 17-20).
  for (std::uint32_t c = 0; c < 2; ++c) {
    const std::uint32_t type = bits(vcd_lo, 2, 13 + 2 * c);
    if (type == 0u)
      continue;
    out.has_color[c] = true;
    const std::uint32_t format = bits(vat[0], 3, 14 + 4 * c);
    std::uint32_t element = 0;
    if (!color_element_size(format, &element))
      return false;
    WalkEntry entry{.kind = WalkEntry::kColor,
                    .attr = static_cast<std::uint8_t>(2 + c),
                    .vcd_type = static_cast<std::uint8_t>(type),
                    .format = static_cast<std::uint8_t>(format),
                    .out_slot = static_cast<std::uint8_t>(c),
                    .element_size = element};
    add(entry, type == 1u ? element : index_size(type));
  }

  // Tex coords 0-7 (VCD hi 2 bits each; VAT g0/g1/g2 per CPMemory.h).
  for (std::uint32_t t = 0; t < 8; ++t) {
    const std::uint32_t type = bits(vcd_hi, 2, 2 * t);
    if (type == 0u)
      continue;
    std::uint32_t elements_bit = 0, format = 0, frac = 0;
    switch (t) {
    case 0:
      elements_bit = bits(vat[0], 1, 21);
      format = bits(vat[0], 3, 22);
      frac = bits(vat[0], 5, 25);
      break;
    case 1:
      elements_bit = bits(vat[1], 1, 0);
      format = bits(vat[1], 3, 1);
      frac = bits(vat[1], 5, 4);
      break;
    case 2:
      elements_bit = bits(vat[1], 1, 9);
      format = bits(vat[1], 3, 10);
      frac = bits(vat[1], 5, 13);
      break;
    case 3:
      elements_bit = bits(vat[1], 1, 18);
      format = bits(vat[1], 3, 19);
      frac = bits(vat[1], 5, 22);
      break;
    case 4:
      elements_bit = bits(vat[1], 1, 27);
      format = bits(vat[1], 3, 28);
      frac = bits(vat[2], 5, 0);
      break;
    case 5:
      elements_bit = bits(vat[2], 1, 5);
      format = bits(vat[2], 3, 6);
      frac = bits(vat[2], 5, 9);
      break;
    case 6:
      elements_bit = bits(vat[2], 1, 14);
      format = bits(vat[2], 3, 15);
      frac = bits(vat[2], 5, 18);
      break;
    case 7:
      elements_bit = bits(vat[2], 1, 23);
      format = bits(vat[2], 3, 24);
      frac = bits(vat[2], 5, 27);
      break;
    }
    const std::uint32_t elements = elements_bit != 0u ? 2u : 1u;
    std::uint32_t scalar = 0;
    if (!component_scalar_size(format, &scalar))
      return false;
    out.uv_mask |= static_cast<std::uint8_t>(1u << t);
    WalkEntry entry{.kind = WalkEntry::kTex,
                    .attr = static_cast<std::uint8_t>(4 + t),
                    .vcd_type = static_cast<std::uint8_t>(type),
                    .format = static_cast<std::uint8_t>(format),
                    .count = static_cast<std::uint8_t>(elements),
                    .frac = static_cast<std::uint8_t>(frac),
                    .out_slot = static_cast<std::uint8_t>(t),
                    .element_size = elements * scalar};
    add(entry, type == 1u ? elements * scalar : index_size(type));
  }

  out.vertex_size = offset;
  return out.entry_count > 0;
}

std::uint32_t read_be(const std::uint8_t* p, std::uint32_t size) {
  std::uint32_t v = 0;
  for (std::uint32_t i = 0; i < size; ++i)
    v = (v << 8) | p[i];
  return v;
}

float decode_component(const std::uint8_t* p, std::uint32_t format,
                       std::uint32_t frac) {
  switch (format) {
  case 0u: // u8
    return static_cast<float>(p[0]) / static_cast<float>(1u << frac);
  case 1u: // s8
    return static_cast<float>(static_cast<std::int8_t>(p[0])) /
           static_cast<float>(1u << frac);
  case 2u: // u16
    return static_cast<float>(read_be(p, 2)) / static_cast<float>(1u << frac);
  case 3u: { // s16
    const auto raw = static_cast<std::int16_t>(read_be(p, 2));
    return static_cast<float>(raw) / static_cast<float>(1u << frac);
  }
  case 4u: { // f32 big-endian
    const std::uint32_t v = read_be(p, 4);
    float f;
    std::memcpy(&f, &v, sizeof f);
    return f;
  }
  default:
    return 0.f;
  }
}

// Same as decode_component with a precomputed 1/(1<<frac) scale (exact: power
// of two) and fixed-width big-endian loads.
inline float decode_component_scaled(const std::uint8_t* p, std::uint32_t format,
                                     float scale) {
  switch (format) {
  case 0u:
    return static_cast<float>(p[0]) * scale;
  case 1u:
    return static_cast<float>(static_cast<std::int8_t>(p[0])) * scale;
  case 2u:
    return static_cast<float>((static_cast<std::uint32_t>(p[0]) << 8) | p[1]) * scale;
  case 3u:
    return static_cast<float>(static_cast<std::int16_t>(
               (static_cast<std::uint32_t>(p[0]) << 8) | p[1])) * scale;
  case 4u: {
    const std::uint32_t v = (static_cast<std::uint32_t>(p[0]) << 24) |
                            (static_cast<std::uint32_t>(p[1]) << 16) |
                            (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
    float f;
    std::memcpy(&f, &v, sizeof f);
    return f;
  }
  default:
    return 0.f;
  }
}

// decode_component_scaled with the format fixed at compile time (F 5 = unknown -> 0), for the
// attribute-major vertex decode: one format switch per attribute instead of per component.
template <unsigned F>
inline float decode_fixed(const std::uint8_t* p, float scale) {
  if constexpr (F == 0u)
    return static_cast<float>(p[0]) * scale;
  else if constexpr (F == 1u)
    return static_cast<float>(static_cast<std::int8_t>(p[0])) * scale;
  else if constexpr (F == 2u)
    return static_cast<float>((static_cast<std::uint32_t>(p[0]) << 8) | p[1]) * scale;
  else if constexpr (F == 3u)
    return static_cast<float>(static_cast<std::int16_t>(
               (static_cast<std::uint32_t>(p[0]) << 8) | p[1])) * scale;
  else if constexpr (F == 4u) {
    const std::uint32_t v = (static_cast<std::uint32_t>(p[0]) << 24) |
                            (static_cast<std::uint32_t>(p[1]) << 16) |
                            (static_cast<std::uint32_t>(p[2]) << 8) | p[3];
    float f;
    std::memcpy(&f, &v, sizeof f);
    return f;
  } else
    return 0.f;
}
template <class Fn>
inline void dispatch_format(std::uint32_t format, Fn&& fn) {
  switch (format) {
  case 0u: fn(std::integral_constant<unsigned, 0u>{}); break;
  case 1u: fn(std::integral_constant<unsigned, 1u>{}); break;
  case 2u: fn(std::integral_constant<unsigned, 2u>{}); break;
  case 3u: fn(std::integral_constant<unsigned, 3u>{}); break;
  case 4u: fn(std::integral_constant<unsigned, 4u>{}); break;
  default: fn(std::integral_constant<unsigned, 5u>{}); break;
  }
}

std::uint8_t expand5(std::uint32_t v) {
  return static_cast<std::uint8_t>((v << 3) | (v >> 2));
}
std::uint8_t expand6(std::uint32_t v) {
  return static_cast<std::uint8_t>((v << 2) | (v >> 4));
}
std::uint8_t expand4(std::uint32_t v) {
  return static_cast<std::uint8_t>(v * 17u);
}

// One GX vertex color as the packed RGBA8 word the fixed vertex layout stores (r in the low byte).
void decode_color(const std::uint8_t* p, std::uint32_t format, float* out) {
  std::uint8_t r = 255, g = 255, b = 255, a = 255;
  switch (format) {
  case 0u: { // RGB565
    const std::uint32_t v = read_be(p, 2);
    r = expand5(bits(v, 5, 11));
    g = expand6(bits(v, 6, 5));
    b = expand5(bits(v, 5, 0));
    break;
  }
  case 1u: // RGB888
    r = p[0];
    g = p[1];
    b = p[2];
    break;
  case 2u: // RGB888x
    r = p[0];
    g = p[1];
    b = p[2];
    break;
  case 3u: { // RGBA4444
    const std::uint32_t v = read_be(p, 2);
    r = expand4(bits(v, 4, 12));
    g = expand4(bits(v, 4, 8));
    b = expand4(bits(v, 4, 4));
    a = expand4(bits(v, 4, 0));
    break;
  }
  case 4u: { // RGBA6666
    const std::uint32_t v = read_be(p, 3);
    r = expand6(bits(v, 6, 18));
    g = expand6(bits(v, 6, 12));
    b = expand6(bits(v, 6, 6));
    a = expand6(bits(v, 6, 0));
    break;
  }
  case 5u: // RGBA8888
    r = p[0];
    g = p[1];
    b = p[2];
    a = p[3];
    break;
  }
  const std::uint32_t word = std::uint32_t(r) | std::uint32_t(g) << 8 | std::uint32_t(b) << 16 |
                            std::uint32_t(a) << 24;
  std::memcpy(out, &word, sizeof word);
}

// Opaque white (both vertex colors' default when the format has none).
inline void set_white(float* slot) {
  const std::uint32_t white = 0xFFFFFFFFu;
  std::memcpy(slot, &white, sizeof white);
  std::memcpy(slot + 1, &white, sizeof white);
}

const ar::ConsumedArrayInput* find_array(const ar::ConsumedDraw& draw,
                                         std::uint32_t attr) {
  for (std::uint32_t i = 0; i < draw.array_input_count; ++i) {
    if (draw.arrays[i].attr == attr)
      return &draw.arrays[i];
  }
  return nullptr;
}

// Matrix-memory row -> 4 floats, from the draw's captured XF matrix state.
// Rows 0-29 live in position_matrices (3 rows per matrix), rows 30-62 in
// tex_matrices. Returns false when any word of the row was never written.
bool load_matrix_row(const ar::ConsumedDraw& draw, std::uint32_t row,
                     float out[4]) {
  if (row < 30u) {
    const std::uint32_t matrix = row / 3u;
    const std::uint32_t base = (row % 3u) * 4u;
    const std::uint16_t mask = draw.position_matrix_valid_mask;
    for (std::uint32_t w = 0; w < 4; ++w)
      out[w] = draw.position_matrices[matrix][base + w];
    return (mask & (1u << matrix)) != 0u;
  }
  if (row < 63u) {
    const std::uint32_t rel = row - 30u;
    const std::uint32_t matrix = rel / 3u;
    const std::uint32_t base = (rel % 3u) * 4u;
    bool valid = true;
    for (std::uint32_t w = 0; w < 4; ++w) {
      out[w] = draw.tex_matrices[matrix][base + w];
      if ((draw.tex_matrix_word_mask[matrix] & (1u << (base + w))) == 0u)
        valid = false;
    }
    return valid;
  }
  out[0] = out[1] = out[2] = out[3] = 0.f;
  return false;
}

void identity_rows(float rows[3][4]) {
  std::memset(rows, 0, sizeof(float) * 12);
  rows[0][0] = 1.f;
  rows[1][1] = 1.f;
  rows[2][2] = 1.f;
}

} // namespace

// Recycled vertex/index storage: a plan's buffers return here after submission so
// thousands of draws per frame do not allocate.
thread_local std::vector<float> t_plan_vertex_pool;
thread_local std::vector<std::uint16_t> t_plan_index_pool;
// Title screen character art (set by build_draw_plan): 1 = cut by the left edge, 2 = wide
// art cut by the right edge, 3 = narrow art reaching the right edge. The sink draws 1 after
// 2 so the left art sits in front of the right one.
thread_local int t_title_art = 0;
std::uint64_t g_merged_draws = 0;  // draws folded into the previous plan (same state)

DrawPlan GxCoreState::build_draw_plan(const ar::ConsumedDraw& draw,
                                      GapCounters& counters,
                                      CachedVertexAttrs* cached) const {
  DrawPlan plan;
  build_draw_plan_into(plan, draw, counters, cached);
  return plan;
}

// Resets `plan` in place (value-initialised, its vector buffers kept): a fresh DrawPlan per draw
// was a ~4 KB zero-fill plus a ~4 KB move on return, thousands of times a frame.
bool GxCoreState::build_draw_plan_into(DrawPlan& plan, const ar::ConsumedDraw& draw,
                                       GapCounters& counters,
                                       CachedVertexAttrs* cached) const {
  {
    std::vector<float> keep_v = std::move(plan.vertices);
    std::vector<std::uint16_t> keep_i = std::move(plan.indices);
    plan.~DrawPlan();
    ::new (static_cast<void*>(&plan)) DrawPlan();
    plan.vertices = std::move(keep_v);
    plan.indices = std::move(keep_i);
  }
  t_title_art = 0;
  plan.vertices.swap(t_plan_vertex_pool);
  plan.vertices.clear();
  plan.indices.swap(t_plan_index_pool);
  plan.indices.clear();
  auto skip = [&](const char* reason) {
    plan.ok = false;
    plan.skip_reason = reason;
    ++counters.draws_skipped;
    return false;
  };

  if (draw.cull_all) {
    ++counters.cull_all_draws;
    return skip("cull-all state");
  }
  if (!vcd_lo_valid_ || !vcd_hi_valid_ || draw.vtx_fmt >= 8u ||
      (vat_valid_[draw.vtx_fmt] & 0x7u) != 0x7u) {
    ++counters.missing_vcd;
    return skip("VCD/VAT not yet seen");
  }
  if ((draw.transform_flags &
       ar::kDrawTransformProjectionValid) == 0u) {
    ++counters.vertex_decode_failures;
    return skip("projection never captured");
  }
  if (draw.vertex_payload.empty()) {
    ++counters.vertex_decode_failures;
    return skip("draw carried no payload");
  }

  // BP-derived pipeline state.
  const std::uint32_t gen_mode = bp_valid_[0x00] ? bp_regs_[0x00] : 0u;
  const std::uint32_t cull = bits(gen_mode, 2, 14);
  if (cull == static_cast<std::uint32_t>(CullMode::All)) {
    ++counters.cull_all_draws;
    return skip("genMode culls all");
  }
  if (bits(gen_mode, 3, 16) != 0u)
    ++counters.indirect_ignored;
  // Alpha test is consumed by the TEV path (below); only count it as ignored
  // when no combiner was captured and we fall back to the passthrough fragment.
  if (!bp_valid_[0xC0] && bp_valid_[0xF3]) {
    const std::uint32_t ac = bp_regs_[0xF3];
    if (bits(ac, 3, 16) != 7u || bits(ac, 3, 19) != 7u)
      ++counters.alpha_compare_ignored;
  }

  // Payload walk from raw VCD/VAT.
  // derive_walk is a pure function of VCD + this format's VAT; cache it per
  // vertex format (thousands of draws/frame share a handful of layouts).
  struct WalkCacheEntry {
    bool valid = false;
    bool ok = false;
    std::uint32_t lo = 0, hi = 0, vat[3]{};
    WalkLayout layout;
  };
  thread_local WalkCacheEntry t_walk_cache[8];
  WalkCacheEntry& wc = t_walk_cache[draw.vtx_fmt];
  if (!wc.valid || wc.lo != vcd_lo_ || wc.hi != vcd_hi_ ||
      std::memcmp(wc.vat, vat_[draw.vtx_fmt], sizeof(wc.vat)) != 0) {
    wc.ok = derive_walk(vcd_lo_, vcd_hi_, vat_[draw.vtx_fmt], wc.layout);
    wc.lo = vcd_lo_;
    wc.hi = vcd_hi_;
    std::memcpy(wc.vat, vat_[draw.vtx_fmt], sizeof(wc.vat));
    wc.valid = true;
  }
  const WalkLayout& walk = wc.layout;
  if (!wc.ok) {
    ++counters.vertex_decode_failures;
    return skip("VCD/VAT walk underivable");
  }
  if (walk.vertex_size != draw.vertex_size) {
    // Layout disagreement with the frontend is a correctness bug, not data.
    ++counters.vertex_decode_failures;
    return skip("walk stride != frontend stride");
  }
  // Shader key.
  ShaderKey& key = plan.pipeline.shader;
  const std::uint32_t xf_numtexgens_reg = 0x103Fu - 0x1018u;
  std::uint32_t num_tex_gens = 0;
  if (draw.xf_reg_mask & (1ull << xf_numtexgens_reg))
    num_tex_gens = draw.xf_regs[xf_numtexgens_reg] & 0xFu;
  else
    num_tex_gens = bits(gen_mode, 4, 0);
  if (num_tex_gens > kMaxTexGens) {
    ++counters.unsupported_texgen;
    num_tex_gens = kMaxTexGens;
  }
  key.num_tex_gens = static_cast<std::uint8_t>(num_tex_gens);
  // XF 0x104F (reserved): the runtime tags the playable characters' draws (sh::GxTagPlayer).
  const std::uint32_t xf_player_reg = 0x104Fu - 0x1018u;
  const bool player_draw =
      (draw.xf_reg_mask & (1ull << xf_player_reg)) != 0u && draw.xf_regs[xf_player_reg] != 0u;
  const bool shine_off = !g_texgen_normal_source && player_draw;
  // XF 0x104C/0x104D (reserved): the runtime's object tags (sh::GxTagObject), for interp pairing.
  if (const std::uint32_t xa = 0x104Cu - 0x1018u; draw.xf_reg_mask & (1ull << xa))
    plan.obj_atomic = draw.xf_regs[xa];
  if (const std::uint32_t xi = 0x104Du - 0x1018u; draw.xf_reg_mask & (1ull << xi))
    plan.obj_inst = draw.xf_regs[xi];
  std::uint32_t shine_texgens = 0;  // env-map texgens of a playable character with shine off
  std::uint32_t env_texgens = 0;    // texgens from normals (env maps), any draw
  std::uint32_t uv_texgens = 0;     // texgens from texture coordinates (base textures)
  key.has_pos_mtx_idx = walk.has_pos_mtx_idx ? 1u : 0u;
  key.has_tex_mtx_idx = walk.has_tex_mtx_idx ? 1u : 0u;
  key.tex_mtx_idx_mask = walk.tex_mtx_idx_mask;
  key.has_color0 = walk.has_color[0] ? 1u : 0u;
  key.has_color1 = walk.has_color[1] ? 1u : 0u;
  key.uv_mask = static_cast<std::uint8_t>(walk.uv_mask & 0xFu);
  // Vertex-format N/B/T presence (GC packs all three in one NBT attribute, so
  // binormal/tangent presence follows has_nbt). A lit/emboss draw that omits
  // one substitutes the cached fallback from the uniform instead of a
  // per-vertex input (Dolphin I_CACHED_NORMAL, populated below from the last
  // decoded vertex of a draw that DID carry the attribute).
  key.has_vertex_normal = walk.has_normal ? 1u : 0u;
  key.has_vertex_binormal = walk.has_nbt ? 1u : 0u;
  key.has_vertex_tangent = walk.has_nbt ? 1u : 0u;
  if (g_prof_on && walk.has_nbt)
    prof_add(8, 1);

  // Lighting key (S15). LitChannel bitfields (XFMemory.h): matsource@0,
  // enablelighting@1, lightMask0_3@2, ambsource@6, diffusefunc@7, attnfunc@9,
  // lightMask4_7@11. chan_regs slot = xf_addr - 0x1009: [0]=numColorChans,
  // [1..4]=amb0/amb1/mat0/mat1, [5..8]=color0/color1/alpha0/alpha1 ctrl.
  auto lit_chan = [&](std::uint32_t slot, LightChanKey& ch) {
    if ((draw.chan_reg_mask & (1u << slot)) == 0u)
      return;
    const std::uint32_t v = draw.chan_regs[slot];
    ch.matsource = static_cast<std::uint8_t>(bits(v, 1, 0));
    ch.enablelighting = static_cast<std::uint8_t>(bits(v, 1, 1));
    ch.ambsource = static_cast<std::uint8_t>(bits(v, 1, 6));
    ch.diffusefunc = static_cast<std::uint8_t>(bits(v, 2, 7));
    ch.attnfunc = static_cast<std::uint8_t>(bits(v, 2, 9));
    const std::uint32_t mask = bits(v, 4, 2) | (bits(v, 4, 11) << 4);
    ch.light_mask = ch.enablelighting ? static_cast<std::uint8_t>(mask) : 0u;
  };
  lit_chan(5u, key.litchan[0]);
  lit_chan(6u, key.litchan[1]);
  lit_chan(7u, key.litchan[2]);
  lit_chan(8u, key.litchan[3]);
  // Record which channel-control regs were actually loaded (slots 5..8 map to
  // litchan 0..3). A captured channel selecting MatSource::Register drives the
  // material register; an unconfigured channel stays vertex-color passthrough.
  for (std::uint32_t j = 0; j < 4u; ++j)
    if (draw.chan_reg_mask & (1u << (5u + j)))
      key.chan_captured_mask |= static_cast<std::uint8_t>(1u << j);
  if (draw.chan_reg_mask & 0x1u) {
    std::uint32_t n = bits(draw.chan_regs[0], 2, 0);
    if (n > 2u)
      n = 2u;
    key.num_color_chans = static_cast<std::uint8_t>(n);
  } else {
    // numColorChans reg (XF 0x1009) never captured. GX games always program it;
    // a 0 here is a capture artifact, not "no channels". Assume both channels
    // present so the WGSL numColorChans gate never spuriously blacks a draw whose
    // count we simply did not observe.
    key.num_color_chans = 2u;
  }
  key.lit_valid = (key.litchan[0].enablelighting || key.litchan[1].enablelighting ||
                    key.litchan[2].enablelighting || key.litchan[3].enablelighting)
                      ? 1u
                      : 0u;
  // Only count normals/lighting as ignored when we fall back to passthrough.
  if (walk.has_normal && key.lit_valid == 0u)
    ++counters.normals_ignored;
  if (key.lit_valid == 0u && (draw.chan_reg_mask & (1u << 5)) &&
      (draw.chan_regs[5] & 0x2u) != 0u)
    ++counters.lighting_ignored;

  for (std::uint32_t i = 0; i < num_tex_gens; ++i) {
    const std::uint32_t reg = (0x1040u - 0x1018u) + i;
    TexGenKey& tg = key.tex_gens[i];
    tg.enabled = 1;
    if (draw.xf_reg_mask & (1ull << reg)) {
      const std::uint32_t info = draw.xf_regs[reg];
      // XFMemory.h TexMtxInfo bitfields.
      tg.projection = static_cast<std::uint8_t>(bits(info, 1, 1));
      tg.inputform = static_cast<std::uint8_t>(bits(info, 1, 2));
      tg.texgentype = static_cast<std::uint8_t>(bits(info, 3, 4));
      tg.sourcerow = static_cast<std::uint8_t>(bits(info, 5, 7));
      if (tg.sourcerow >= 1u && tg.sourcerow <= 4u)
        env_texgens |= 1u << i;
      else if (tg.sourcerow >= static_cast<std::uint8_t>(TexSourceRow::Tex0))
        uv_texgens |= 1u << i;
      tg.embosssourceshift = static_cast<std::uint8_t>(bits(info, 3, 12));
      tg.embosslightshift = static_cast<std::uint8_t>(bits(info, 3, 15));
    } else {
      tg.sourcerow =
          static_cast<std::uint8_t>(TexSourceRow::Tex0) +
          static_cast<std::uint8_t>(i);
      uv_texgens |= 1u << i;
    }
    // Regular / Color0 / Color1 / Emboss are all generated (item 5). Emboss
    // needs the NBT binormal/tangent vertex inputs; without them in the layout
    // the offset can't be computed, so count that residual case as a gap.
    if (static_cast<TexGenType>(tg.texgentype) == TexGenType::EmbossMap &&
        !walk.has_nbt)
      ++counters.unsupported_texgen;
  }
  // Shine off only where the env map is a reflection over a base texture (UV texgen). A material
  // made only of env maps (Rouge's suit: env x light + env x alpha) takes its colour from them:
  // reading black there turned it black.
  if (uv_texgens == 0u)
    env_texgens = 0u;
  if (shine_off && env_texgens != 0u) {
    for (std::uint32_t i = 0; i < num_tex_gens; ++i)
      if (env_texgens & (1u << i))
        key.tex_gens[i].sourcerow = 0xFFu;  // no normal input needed: its TEV texture reads black
    shine_texgens = env_texgens;
  }
  const std::uint32_t tex_format = draw.texture.format;
  if (draw.texture.valid &&
      (tex_format == 0x8u || tex_format == 0x9u || tex_format == 0xAu))
    ++counters.tlut_texture;
  key.textured = (draw.texture.valid && draw.texture.resolved &&
                  num_tex_gens > 0u && draw.texture.width > 0u &&
                  draw.texture.height > 0u)
                      ? 1u
                      : 0u;

  // TEV combiner (S14). Combiner reg 0xC0 present => port the integer TEV;
  // otherwise leave tev_valid 0 and the passthrough fragment renders (used by
  // synthetic slices that never write combiner state).
  if (bp_valid_[0xC0]) {
    key.tev_valid = 1;
    std::uint32_t stages = bits(gen_mode, 4, 10) + 1u; // numtevstages + 1
    if (stages > kMaxTevStages) {
      counters.tev_stages_over += stages - kMaxTevStages;
      stages = kMaxTevStages;
    }
    key.num_tev_stages = static_cast<std::uint8_t>(stages);
    key.num_ind_stages = static_cast<std::uint8_t>(bits(gen_mode, 3, 16));
    if (key.num_ind_stages > 4u)
      key.num_ind_stages = 4u;
    const std::uint32_t iref = bp_valid_[0x27] ? bp_regs_[0x27] : 0u;
    for (std::uint32_t i = 0; i < 4u; ++i) {
      key.ind_texmap[i] = static_cast<std::uint8_t>(bits(iref, 3, 6 * i));
      key.ind_texcoord[i] = static_cast<std::uint8_t>(bits(iref, 3, 6 * i + 3));
      const std::uint32_t ssr = 0x25u + i / 2u;
      const std::uint32_t ssv = bp_valid_[ssr] ? bp_regs_[ssr] : 0u;
      const std::uint32_t sh = (i & 1u) * 8u;
      key.ind_scale[i] = static_cast<std::uint8_t>(bits(ssv, 4, sh) | (bits(ssv, 4, sh + 4) << 4));
    }
    auto swap_table = [&](std::uint32_t id, std::uint8_t out[4]) {
      const std::uint32_t rg = bp_regs_[0xF6u + 2u * id];
      const std::uint32_t ba = bp_regs_[0xF6u + 2u * id + 1u];
      out[0] = static_cast<std::uint8_t>(bits(rg, 2, 0)); // swap_rb -> red
      out[1] = static_cast<std::uint8_t>(bits(rg, 2, 2)); // swap_ga -> green
      out[2] = static_cast<std::uint8_t>(bits(ba, 2, 0)); // blue
      out[3] = static_cast<std::uint8_t>(bits(ba, 2, 2)); // alpha
    };
    for (std::uint32_t n = 0; n < stages; ++n) {
      TevStageKey& ts = key.tev_stages[n];
      const std::uint32_t cc = bp_regs_[0xC0u + 2u * n]; // ColorCombiner
      const std::uint32_t ac = bp_regs_[0xC1u + 2u * n]; // AlphaCombiner
      ts.cc_d = static_cast<std::uint8_t>(bits(cc, 4, 0));
      ts.cc_c = static_cast<std::uint8_t>(bits(cc, 4, 4));
      ts.cc_b = static_cast<std::uint8_t>(bits(cc, 4, 8));
      ts.cc_a = static_cast<std::uint8_t>(bits(cc, 4, 12));
      ts.cc_bias = static_cast<std::uint8_t>(bits(cc, 2, 16));
      ts.cc_op = static_cast<std::uint8_t>(bits(cc, 1, 18));
      ts.cc_clamp = static_cast<std::uint8_t>(bits(cc, 1, 19));
      ts.cc_scale = static_cast<std::uint8_t>(bits(cc, 2, 20));
      ts.cc_dest = static_cast<std::uint8_t>(bits(cc, 2, 22));
      ts.ac_a = static_cast<std::uint8_t>(bits(ac, 3, 13));
      ts.ac_b = static_cast<std::uint8_t>(bits(ac, 3, 10));
      ts.ac_c = static_cast<std::uint8_t>(bits(ac, 3, 7));
      ts.ac_d = static_cast<std::uint8_t>(bits(ac, 3, 4));
      ts.ac_bias = static_cast<std::uint8_t>(bits(ac, 2, 16));
      ts.ac_op = static_cast<std::uint8_t>(bits(ac, 1, 18));
      ts.ac_clamp = static_cast<std::uint8_t>(bits(ac, 1, 19));
      ts.ac_scale = static_cast<std::uint8_t>(bits(ac, 2, 20));
      ts.ac_dest = static_cast<std::uint8_t>(bits(ac, 2, 22));
      // TwoTevStageOrders (BP 0x28 + n/2), even/odd halves.
      const std::uint32_t ord = bp_regs_[0x28u + n / 2u];
      const bool odd = (n & 1u) != 0u;
      ts.tevorders_texmap =
          static_cast<std::uint8_t>(odd ? bits(ord, 3, 12) : bits(ord, 3, 0));
      ts.tevorders_texcoord =
          static_cast<std::uint8_t>(odd ? bits(ord, 3, 15) : bits(ord, 3, 3));
      ts.tevorders_enable =
          static_cast<std::uint8_t>(odd ? bits(ord, 1, 18) : bits(ord, 1, 6));
      ts.tevorders_colorchan =
          static_cast<std::uint8_t>(odd ? bits(ord, 3, 19) : bits(ord, 3, 7));
      if (bp_valid_[0x10u + n]) {
        const std::uint32_t ic = bp_regs_[0x10u + n] & 0x1FFFFFu;
        ts.ind[0] = static_cast<std::uint8_t>(ic);
        ts.ind[1] = static_cast<std::uint8_t>(ic >> 8);
        ts.ind[2] = static_cast<std::uint8_t>(ic >> 16);
      }
      if (ts.tevorders_enable != 0u && ts.tevorders_texmap != 0u)
        ++counters.tev_multi_texmap;
      // Konst selectors (AllTevKSels ksel[n/2]).
      const std::uint32_t ksel = bp_regs_[0xF6u + n / 2u];
      ts.ksel_kc =
          static_cast<std::uint8_t>(odd ? bits(ksel, 5, 14) : bits(ksel, 5, 4));
      ts.ksel_ka =
          static_cast<std::uint8_t>(odd ? bits(ksel, 5, 19) : bits(ksel, 5, 9));
      swap_table(bits(ac, 2, 0), ts.ras_swap); // rswap
      swap_table(bits(ac, 2, 2), ts.tex_swap); // tswap
      // Shine off: the characters add their env map (stage n: env x light -> register, a later
      // stage adds register x konst). Moving its coordinates leaves a view-dependent sample
      // (white flashes at some angles); reading black instead removes the reflection.
      // Some stages (Grand Metropolis) also draw the same character models outside the tagged
      // display functions: an env map seen on a tagged draw marks those draws too.
      bool env_off = false;
      if (env_texgens != 0u && ts.tevorders_enable != 0u &&
          (env_texgens & (1u << ts.tevorders_texcoord)) != 0u) {
        static std::uint32_t s_player_env[8] = {};  // env map textures of the playable characters
        static std::uint32_t s_player_env_next = 0;
        const ar::ConsumedTexture& et = draw.textures[ts.tevorders_texmap & 7u];
        const std::uint32_t ea = et.valid ? et.address : 0u;
        bool known = false;
        for (const std::uint32_t a : s_player_env)
          known = known || (ea != 0u && a == ea);
        if (player_draw && ea != 0u && !known)
          s_player_env[s_player_env_next++ & 7u] = ea;
        env_off = (shine_texgens & (1u << ts.tevorders_texcoord)) != 0u ||
                  (!g_texgen_normal_source && !player_draw && known);
      }
      if (env_off) {
        for (std::uint8_t* a : {&ts.cc_a, &ts.cc_b, &ts.cc_c, &ts.cc_d})
          if (*a == 8u || *a == 9u)  // TEXC / TEXA -> ZERO
            *a = 15u;
        for (std::uint8_t* a : {&ts.ac_a, &ts.ac_b, &ts.ac_c, &ts.ac_d})
          if (*a == 4u)  // TEXA -> ZERO
            *a = 7u;
      }
    }
    // Subtitle background (option): the subtitles are drawn from a 256x256 C8 font sheet in two
    // passes, a shadow (blend dst * (1 - src colour), src colour = letter; drawn offset) and the
    // letters (src * src alpha + dst * (1 - src colour)). Both are tagged: the sink holds them back
    // and draws a band under them first (GxCoreSink::flush_held_sub).
    if ((g_subtitle_bg > 0 || g_subtitle_scale < 0.999f) && draw.texture.width == 256u &&
        draw.texture.height == 256u && draw.texture.format == 9u) {
      const std::uint32_t cm = bp_valid_[0x41] ? bp_regs_[0x41] : 0u;
      if (bits(cm, 1, 0) != 0u && bits(cm, 1, 11) == 0u && bits(cm, 3, 5) == 3u)
        plan.sub_pass = bits(cm, 3, 8) == 0u ? 1u : 2u;
    }
    if (bp_valid_[0xF3]) { // AlphaTest (BP 0xF3)
      const std::uint32_t at = bp_regs_[0xF3];
      key.alpha_comp0 = static_cast<std::uint8_t>(bits(at, 3, 16));
      key.alpha_comp1 = static_cast<std::uint8_t>(bits(at, 3, 19));
      key.alpha_logic = static_cast<std::uint8_t>(bits(at, 2, 22));
    }
  }

  PipelineKey& pipe = plan.pipeline;
  pipe.cull_mode = static_cast<std::uint8_t>(cull);
  const std::uint32_t zmode = bp_valid_[0x40] ? bp_regs_[0x40] : 0x17u;
  pipe.depth_test = static_cast<std::uint8_t>(bits(zmode, 1, 0));
  pipe.depth_func = static_cast<std::uint8_t>(bits(zmode, 3, 1));
  pipe.depth_update = static_cast<std::uint8_t>(bits(zmode, 1, 4));
  const std::uint32_t cmode0 = bp_valid_[0x41] ? bp_regs_[0x41] : 0u;
  pipe.blend_enable = static_cast<std::uint8_t>(bits(cmode0, 1, 0));
  pipe.blend_subtract = static_cast<std::uint8_t>(bits(cmode0, 1, 11));
  pipe.dst_factor = static_cast<std::uint8_t>(bits(cmode0, 3, 5));
  pipe.src_factor = static_cast<std::uint8_t>(bits(cmode0, 3, 8));
  pipe.color_update = static_cast<std::uint8_t>(bits(cmode0, 1, 3));
  pipe.alpha_update = static_cast<std::uint8_t>(bits(cmode0, 1, 4));
  // EFB without alpha (PE pixel format, BP 0x43 bits 0-2, other than RGBA6_Z24; the game runs RGB8_Z24):
  // a DSTALPHA blend reads 1 (Dolphin RenderState). Our EFB keeps an alpha channel that the draws write,
  // so the Lost Jungle rain (rain Disp state 2: INVDSTALPHA / SRCCLR) drew its texture wherever a shadow
  // (SUBTRACT, alpha too) had lowered alpha: light rectangles under enemies (issue #4). Only draws using
  // DSTALPHA change key; alpha writes stay (shipped pipeline seed) unless SH_EFB_NO_ALPHA.
  if (!efb_format_has_alpha(bp_valid_[0x43], bp_regs_[0x43])) {
    if (pipe.src_factor == 6u || pipe.src_factor == 7u)  // DSTALPHA = 1 / INVDSTALPHA = 0
      pipe.src_factor = pipe.src_factor == 6u ? 1u : 0u;
    if (pipe.dst_factor == 6u || pipe.dst_factor == 7u)
      pipe.dst_factor = pipe.dst_factor == 6u ? 1u : 0u;
  }
  if (!efb_has_alpha(bp_valid_[0x43], bp_regs_[0x43]))
    pipe.alpha_update = 0u;
  if (bits(cmode0, 1, 1) != 0u)
    ++counters.logic_op_ignored;

  // Topology.
  const auto primitive =
      static_cast<ar::GxPrimitive>(draw.primitive & 0xF8u);
  const std::uint32_t index_count = ar::build_topology_indices(
      primitive, 0u, static_cast<std::uint16_t>(draw.vertex_count),
      &plan.indices);
  if (index_count == 0u) {
    ++counters.vertex_decode_failures;
    return skip("line/point primitive (outside slice)");
  }

  // Vertex decode to the fixed layout.
  const std::uint64_t prof_dec0 = g_prof_on ? prof_now() : 0;
  plan.vertex_count = draw.vertex_count;
  plan.vertices.assign(
      static_cast<std::size_t>(draw.vertex_count) * kVertexFloats, 0.f);
  const std::uint8_t* payload = draw.vertex_payload.data();
  const std::size_t payload_size = draw.vertex_payload.size();
  // Per-draw entry prep: resolve indexed arrays, scalar sizes and fixed-point
  // scales once instead of per vertex.
  struct EntryPrep {
    const std::uint8_t* base = nullptr;
    std::uint64_t stride = 0;
    std::uint64_t avail = 0;
    std::uint32_t scalar = 0;
    float scale = 1.f;
  };
  EntryPrep prep[24];
  for (std::uint32_t e = 0; e < walk.entry_count; ++e) {
    const WalkEntry& entry = walk.entries[e];
    EntryPrep& pr = prep[e];
    component_scalar_size(entry.format, &pr.scalar);
    pr.scale = 1.f / static_cast<float>(1u << entry.frac);
    if (entry.kind == WalkEntry::kPosMtxIdx ||
        entry.kind == WalkEntry::kTexMtxIdx || entry.vcd_type == 1u)
      continue;
    const ar::ConsumedArrayInput* array = find_array(draw, entry.attr);
    if (array == nullptr || !array->resolved || array->host_data == nullptr) {
      ++counters.vertex_decode_failures;
      return skip("indexed attr has no resolved array");
    }
    pr.base = static_cast<const std::uint8_t*>(array->host_data);
    pr.stride = array->stride;
    pr.avail = array->host_available;
  }
  // SH_VERTEX_DECODE: 0 (default) attribute-major decode, 1 the per-vertex decode it replaced,
  // 2 both, compared (stderr counts mismatching draws).
  static const int s_decode_mode = [] {
    const char* e = std::getenv("SH_VERTEX_DECODE");
    return e != nullptr ? std::atoi(e) : 0;
  }();
  thread_local std::vector<float> t_decode_check;
  if (s_decode_mode != 0) {
    for (std::uint32_t v = 0; v < draw.vertex_count; ++v) {
      float* out_vertex = plan.vertices.data() +
                          static_cast<std::size_t>(v) * kVertexFloats;
      // Defaults: color0/1 white, uv 0, posmtx = current matrix's first row.
      set_white(out_vertex + kVertexColor0Offset / 4u);
      // NBT part ordinal for index3 (three separate normal/binormal/tangent
      // entries); a single 9-component entry decodes all three at once.
      std::uint32_t normal_part = 0;
      std::uint32_t posmtx_row = draw.current_pn_matrix * 3u;
      std::uint32_t texmtxidx_packed = 0; // one byte per texgen (item-5 TEXMTXIDX)
      std::size_t offset =
          static_cast<std::size_t>(v) * walk.vertex_size;
      for (std::uint32_t e = 0; e < walk.entry_count; ++e) {
        const WalkEntry& entry = walk.entries[e];
        if (offset >= payload_size) {
          ++counters.vertex_decode_failures;
          return skip("payload overrun");
        }
        const std::uint8_t* p = payload + offset;
        const std::uint8_t* element = nullptr;
        std::uint32_t advance = 0;
        if (entry.kind == WalkEntry::kPosMtxIdx) {
          posmtx_row = p[0];
          offset += 1;
          continue;
        }
        if (entry.kind == WalkEntry::kTexMtxIdx) {
          // GX per-vertex TEXMTXIDX: the byte is a matrix-memory row index (GX
          // pre-multiplies by 3, same convention as PNMTXIDX). Pack one byte per
          // texgen so the VS can select transformmatrices[row] per vertex.
          if (entry.out_slot < 4u)
            texmtxidx_packed |= static_cast<std::uint32_t>(p[0])
                                << (8u * entry.out_slot);
          offset += 1;
          continue;
        }
        if (entry.vcd_type == 1u) {
          element = p;
          advance = entry.element_size;
        } else {
          const std::uint32_t idx_size = entry.vcd_type == 2u ? 1u : 2u;
          const std::uint32_t index =
              idx_size == 1u ? p[0] : (static_cast<std::uint32_t>(p[0]) << 8) | p[1];
          advance = idx_size;
          const EntryPrep& pr = prep[e];
          const std::uint64_t element_offset =
              static_cast<std::uint64_t>(index) * pr.stride;
          if (element_offset + entry.element_size > pr.avail) {
            ++counters.vertex_decode_failures;
            return skip("indexed element outside resolved array");
          }
          element = pr.base + element_offset;
        }
        offset += advance;
        const std::uint32_t scalar = prep[e].scalar;
        const float scale = prep[e].scale;

        switch (entry.kind) {
        case WalkEntry::kPos: {
          for (std::uint32_t c = 0; c < entry.count && c < 3u; ++c)
            out_vertex[c] =
                decode_component_scaled(element + c * scalar, entry.format, scale);
          if (entry.count == 2u)
            out_vertex[2] = 0.f;
          break;
        }
        case WalkEntry::kColor: {
          decode_color(element, entry.format,
                       out_vertex + (entry.out_slot == 0u ? kVertexColor0Offset : kVertexColor1Offset) / 4u);
          break;
        }
        case WalkEntry::kTex: {
          if (entry.out_slot < kMaxRawTex) {
            float* dst = out_vertex + kVertexUvOffset / 4u + 2u * entry.out_slot;
            dst[0] = decode_component_scaled(element, entry.format, scale);
            dst[1] = entry.count == 2u
                         ? decode_component_scaled(element + scalar, entry.format,
                                                   scale)
                         : 0.f;
          }
          break;
        }
        case WalkEntry::kNormal: {
          // Normal (+ NBT binormal/tangent for emboss texgens). A single 9-part
          // entry (direct or non-index3 indexed) holds N,B,T contiguously; index3
          // arrives as three count==3 entries routed by normal_part.
          auto decode3 = [&](const std::uint8_t* src, std::uint32_t dst_off) {
            float v[3];
            for (std::uint32_t c = 0; c < 3u; ++c)
              v[c] = decode_component_scaled(src + c * scalar, entry.format, scale);
            float* dst = out_vertex + dst_off / 4u;
            if (dst_off == kVertexNormalOffset)
              std::memcpy(dst, v, sizeof v);
            else
              store_half3(v, dst);  // binormal / tangent
          };
          if (entry.count >= 9u) {
            decode3(element, kVertexNormalOffset);
            decode3(element + 3u * scalar, kVertexBinormalOffset);
            decode3(element + 6u * scalar, kVertexTangentOffset);
            normal_part = 3;
          } else if (normal_part == 0u) {
            decode3(element, kVertexNormalOffset);
            normal_part = 1;
          } else if (normal_part == 1u) {
            decode3(element, kVertexBinormalOffset);
            normal_part = 2;
          } else if (normal_part == 2u) {
            decode3(element, kVertexTangentOffset);
            normal_part = 3;
          }
          break;
        }
        default:
          break;
        }
      }
      std::memcpy(out_vertex + 3, &posmtx_row, sizeof posmtx_row);
      std::memcpy(out_vertex + kVertexTexMtxIdxOffset / 4u, &texmtxidx_packed,
                  sizeof texmtxidx_packed);
    }
    if (s_decode_mode == 2) {
      t_decode_check = plan.vertices;
      std::fill(plan.vertices.begin(), plan.vertices.end(), 0.f);
    }
  }
  if (s_decode_mode != 1) {
    // Attribute-major: every entry sits at the same offset in each vertex, so each attribute is
    // decoded for all vertices in one loop with its format fixed (dispatch_format), instead of
    // switching on kind and format for every component of every vertex.
    const std::uint32_t n = draw.vertex_count;
    const std::size_t vsize = walk.vertex_size;
    std::uint32_t eoff[24];
    std::uint8_t nbt_dst[24];  // normal entry target: 0 N, 1 B, 2 T, 3 all three, 255 none
    {
      std::uint32_t off = 0, part = 0;
      for (std::uint32_t e = 0; e < walk.entry_count; ++e) {
        const WalkEntry& entry = walk.entries[e];
        eoff[e] = off;
        if (entry.kind == WalkEntry::kPosMtxIdx || entry.kind == WalkEntry::kTexMtxIdx)
          off += 1u;
        else
          off += entry.vcd_type == 1u ? entry.element_size : entry.vcd_type == 2u ? 1u : 2u;
        nbt_dst[e] = 255u;
        if (entry.kind == WalkEntry::kNormal) {
          if (entry.count >= 9u) {
            nbt_dst[e] = 3u;
            part = 3u;
          } else if (part < 3u) {
            nbt_dst[e] = static_cast<std::uint8_t>(part++);
          }
        }
      }
      if (n != 0u && walk.entry_count != 0u &&
          static_cast<std::size_t>(n - 1u) * vsize + eoff[walk.entry_count - 1u] >= payload_size) {
        ++counters.vertex_decode_failures;
        return skip("payload overrun");
      }
    }
    float* const vbase = plan.vertices.data();
    const std::uint32_t pn_row0 = draw.current_pn_matrix * 3u;
    for (std::uint32_t v = 0; v < n; ++v) {
      float* o = vbase + static_cast<std::size_t>(v) * kVertexFloats;
      set_white(o + kVertexColor0Offset / 4u);
      std::memcpy(o + 3, &pn_row0, sizeof pn_row0);
    }
    for (std::uint32_t e = 0; e < walk.entry_count; ++e) {
      const WalkEntry& entry = walk.entries[e];
      const std::uint8_t* src = payload + eoff[e];
      if (entry.kind == WalkEntry::kPosMtxIdx) {
        for (std::uint32_t v = 0; v < n; ++v) {
          const std::uint32_t row = src[static_cast<std::size_t>(v) * vsize];
          std::memcpy(vbase + static_cast<std::size_t>(v) * kVertexFloats + 3, &row, sizeof row);
        }
        continue;
      }
      if (entry.kind == WalkEntry::kTexMtxIdx) {
        if (entry.out_slot < 4u) {
          for (std::uint32_t v = 0; v < n; ++v) {
            float* slot = vbase + static_cast<std::size_t>(v) * kVertexFloats + kVertexTexMtxIdxOffset / 4u;
            std::uint32_t packed;
            std::memcpy(&packed, slot, sizeof packed);
            packed |= static_cast<std::uint32_t>(src[static_cast<std::size_t>(v) * vsize]) << (8u * entry.out_slot);
            std::memcpy(slot, &packed, sizeof packed);
          }
        }
        continue;
      }
      const EntryPrep& pr = prep[e];
      const std::uint32_t vt = entry.vcd_type;
      const std::uint32_t scalar = pr.scalar;
      const float scale = pr.scale;
      bool bad = false;
      // Source element of vertex v (nullptr: index outside the resolved array).
      auto element_of = [&](std::uint32_t v) -> const std::uint8_t* {
        const std::uint8_t* p = src + static_cast<std::size_t>(v) * vsize;
        if (vt == 1u)
          return p;
        const std::uint32_t index = vt == 2u ? p[0] : (static_cast<std::uint32_t>(p[0]) << 8) | p[1];
        const std::uint64_t element_offset = static_cast<std::uint64_t>(index) * pr.stride;
        if (element_offset + entry.element_size > pr.avail)
          return nullptr;
        return pr.base + element_offset;
      };
      // Runs body(out_vertex, element) for every vertex; stops at a bad index.
      auto each = [&](auto&& body) {
        for (std::uint32_t v = 0; v < n; ++v) {
          const std::uint8_t* element = element_of(v);
          if (element == nullptr) {
            bad = true;
            return;
          }
          body(vbase + static_cast<std::size_t>(v) * kVertexFloats, element);
        }
      };
      switch (entry.kind) {
      case WalkEntry::kPos: {
        const std::uint32_t cnt = entry.count < 3u ? entry.count : 3u;
        dispatch_format(entry.format, [&](auto f) {
          constexpr unsigned F = decltype(f)::value;
          if (cnt == 3u)
            each([&](float* o, const std::uint8_t* el) {
              o[0] = decode_fixed<F>(el, scale);
              o[1] = decode_fixed<F>(el + scalar, scale);
              o[2] = decode_fixed<F>(el + 2u * scalar, scale);
            });
          else
            each([&](float* o, const std::uint8_t* el) {
              for (std::uint32_t c = 0; c < cnt; ++c)
                o[c] = decode_fixed<F>(el + c * scalar, scale);
              if (cnt == 2u)
                o[2] = 0.f;
            });
        });
        break;
      }
      case WalkEntry::kColor: {
        const std::uint32_t dst = (entry.out_slot == 0u ? kVertexColor0Offset : kVertexColor1Offset) / 4u;
        const std::uint32_t format = entry.format;
        each([&](float* o, const std::uint8_t* el) { decode_color(el, format, o + dst); });
        break;
      }
      case WalkEntry::kTex: {
        if (entry.out_slot >= kMaxRawTex) {
          each([](float*, const std::uint8_t*) {});
          break;
        }
        const std::uint32_t dst = kVertexUvOffset / 4u + 2u * entry.out_slot;
        const bool two = entry.count == 2u;
        dispatch_format(entry.format, [&](auto f) {
          constexpr unsigned F = decltype(f)::value;
          each([&](float* o, const std::uint8_t* el) {
            o[dst] = decode_fixed<F>(el, scale);
            o[dst + 1u] = two ? decode_fixed<F>(el + scalar, scale) : 0.f;
          });
        });
        break;
      }
      case WalkEntry::kNormal: {
        const std::uint32_t target = nbt_dst[e];
        dispatch_format(entry.format, [&](auto f) {
          constexpr unsigned F = decltype(f)::value;
          auto decode3 = [&](const std::uint8_t* s, float* dst) {
            dst[0] = decode_fixed<F>(s, scale);
            dst[1] = decode_fixed<F>(s + scalar, scale);
            dst[2] = decode_fixed<F>(s + 2u * scalar, scale);
          };
          auto decode3h = [&](const std::uint8_t* s, float* dst) {  // binormal / tangent: halves
            float v[3];
            decode3(s, v);
            store_half3(v, dst);
          };
          if (target == 3u)
            each([&](float* o, const std::uint8_t* el) {
              decode3(el, o + kVertexNormalOffset / 4u);
              decode3h(el + 3u * scalar, o + kVertexBinormalOffset / 4u);
              decode3h(el + 6u * scalar, o + kVertexTangentOffset / 4u);
            });
          else if (target == 0u)
            each([&](float* o, const std::uint8_t* el) { decode3(el, o + kVertexNormalOffset / 4u); });
          else if (target < 3u) {
            const std::uint32_t off = (target == 1u ? kVertexBinormalOffset : kVertexTangentOffset) / 4u;
            each([&](float* o, const std::uint8_t* el) { decode3h(el, o + off); });
          } else
            each([](float*, const std::uint8_t*) {});
        });
        break;
      }
      default:
        each([](float*, const std::uint8_t*) {});
        break;
      }
      if (bad) {
        ++counters.vertex_decode_failures;
        return skip("indexed element outside resolved array");
      }
    }
    if (s_decode_mode == 2) {
      static unsigned s_draws = 0, s_bad = 0;
      ++s_draws;
      if (t_decode_check.size() != plan.vertices.size() ||
          std::memcmp(t_decode_check.data(), plan.vertices.data(), plan.vertices.size() * sizeof(float)) != 0)
        ++s_bad;
      if ((s_draws & 0xFFFFu) == 0u)
        std::fprintf(stderr, "[vertex decode] %u draws compared, %u differ\n", s_draws, s_bad);
    }
  }

  std::uint64_t prof_sec = 0;
  if (g_prof_on) {
    prof_sec = prof_now();
    prof_add(4, prof_sec - prof_dec0);
  }
  // Uniforms.
  VertexShaderConstants& c = plan.constants;
  const std::uint32_t pn_row = draw.current_pn_matrix * 3u;
  if (key.has_pos_mtx_idx != 0u || key.has_tex_mtx_idx != 0u) {
    // Per-vertex matrix indices: the VS may address any XF matrix row.
    // XF matrix memory rows 0-29 = position matrices, 30-62 = tex matrices,
    // both stored as contiguous 3x4 row blocks: two block copies.
    static_assert(sizeof(draw.position_matrices) == 30u * 4u * sizeof(float));
    static_assert(sizeof(draw.tex_matrices) == 33u * 4u * sizeof(float));
    std::memcpy(c.transformmatrices[0], draw.position_matrices,
                sizeof(draw.position_matrices));
    std::memcpy(c.transformmatrices[30], draw.tex_matrices,
                sizeof(draw.tex_matrices));
  } else {
    // Only the current position matrix is referenced (CPU-side HUD extent).
    for (std::uint32_t k = 0; k < 3u && pn_row + k < 64u; ++k)
      (void)load_matrix_row(draw, pn_row + k, c.transformmatrices[pn_row + k]);
  }
  for (std::uint32_t k = 0; k < 3u; ++k)
    (void)load_matrix_row(draw, pn_row + k, c.posnormalmatrix[k]);
  // Normal matrix (XF 0x400): matrix M = current_pn_matrix, 3 rows of
  // 3 (Dolphin VertexShaderManager normalMatrices[3*(PosNormalMtxIdx&31)] == our
  // per-matrix [M] slot). Fall back to the position rows when it was never
  // captured (keeps the A1 behavior for uncaptured draws).
  {
    const std::uint32_t m = draw.current_pn_matrix;
    const bool nm_valid =
        m < DOL_GX_RECOMP_NORMAL_MATRIX_COUNT &&
        draw.normal_matrix_word_mask[m] ==
            ((1u << DOL_GX_RECOMP_NORMAL_MATRIX_WORDS) - 1u);
    for (std::uint32_t k = 0; k < 3u; ++k) {
      if (nm_valid) {
        c.posnormalmatrix[3u + k][0] = draw.normal_matrices[m][3u * k + 0u];
        c.posnormalmatrix[3u + k][1] = draw.normal_matrices[m][3u * k + 1u];
        c.posnormalmatrix[3u + k][2] = draw.normal_matrices[m][3u * k + 2u];
        c.posnormalmatrix[3u + k][3] = 0.f;
      } else {
        (void)load_matrix_row(draw, pn_row + k, c.posnormalmatrix[3u + k]);
      }
    }
  }

  // Lighting uniforms: 8 XF lights + material / ambient registers, read only when used.
  // Notas: docs/notas_codigo.md#gxcore-lighting-uniforms
  auto unpack_rgba8 = [](std::uint32_t col, std::int32_t out[4]) {
    out[0] = static_cast<std::int32_t>((col >> 24) & 0xFFu);
    out[1] = static_cast<std::int32_t>((col >> 16) & 0xFFu);
    out[2] = static_cast<std::int32_t>((col >> 8) & 0xFFu);
    out[3] = static_cast<std::int32_t>(col & 0xFFu);
  };
  if (key.lit_valid) {
    auto f32_of = [](std::uint32_t raw) {
      float f;
      std::memcpy(&f, &raw, sizeof f);
      return f;
    };
    for (std::uint32_t i = 0; i < 8u; ++i) {
      const std::uint32_t* w = draw.light_words[i];
      unpack_rgba8(w[3], c.lights[i].color);
      for (std::uint32_t k = 0; k < 3u; ++k) {
        c.lights[i].cosatt[k] = f32_of(w[4 + k]);
        c.lights[i].distatt[k] = f32_of(w[7 + k]);
        c.lights[i].pos[k] = f32_of(w[10 + k]);
        c.lights[i].dir[k] = f32_of(w[13 + k]);
      }
    }
  }
  if (channel_lit_path(key, 0u) || channel_lit_path(key, 1u)) {
    // I_MATERIALS: [0]=amb0(0x100A), [1]=amb1(0x100B), [2]=mat0(0x100C),
    // [3]=mat1(0x100D) — chan_regs slots 1..4.
    const std::uint32_t mat_slot[4] = {1u, 2u, 3u, 4u};
    for (std::uint32_t m = 0; m < 4u; ++m) {
      const std::uint32_t col = (draw.chan_reg_mask & (1u << mat_slot[m]))
                                    ? draw.chan_regs[mat_slot[m]]
                                    : 0u;
      unpack_rgba8(col, c.materials[m]);
    }
  }
  // Projection (GC 6-param form; Dolphin VertexShaderManager layout).
  const float* pr = draw.projection;
  const bool split_half_vp = g_split_screen &&
                             (draw.transform_flags & ar::kDrawTransformViewportValid) != 0u &&
                             draw.viewport[0] * 2.f >= 280.f && std::fabs(draw.viewport[1]) * 2.f >= 360.f;
  const bool full_viewport = (draw.transform_flags & ar::kDrawTransformViewportValid) == 0u ||
                             draw.viewport[0] * 2.f >= g_perspective_min_width;
  // Widescreen 2D (menus, HUD, loading screens): the game lays 2D out for a 4:3 screen. Each 2D
  // draw is mapped linearly so that whatever touches the left/right edge of the 4:3 area reaches
  // the window edge (backgrounds, bars, panels extend) while everything else keeps its 4:3
  // proportions, centred (text, buttons, icons are not stretched). ndc_* are the draw's x extent
  // in the game's 4:3 NDC; returns (a, b) for ndc' = a * ndc + b.
  if (g_prof_on) {
    const std::uint64_t t = prof_now();
    prof_add(5, t - prof_sec);
    prof_sec = t;
  }
  // Per-vertex x in the game's NDC (NaN = vertex not used), filled by the loops below.
  thread_local std::vector<float> t_ndc;
  // Filled (NaN = unused) only by the 2D/HUD paths that read it: 3D draws skip the fill.
  auto reset_ndc = [&] { t_ndc.assign(plan.vertex_count, std::numeric_limits<float>::quiet_NaN()); };
  // True when the draw's triangles leave an uncovered horizontal gap: one draw holding separate
  // pieces (loading screen teeth on the left and right, scattered sprites). Those keep the 4:3
  // layout, centred; only continuous surfaces are extended to the window edges.
  auto split_pieces = [&](float ndc_min, float ndc_max) {
    thread_local std::vector<std::pair<float, float>> spans;
    spans.clear();
    const std::size_t n = plan.indices.size() / 3u;
    for (std::size_t t = 0; t < n; ++t) {
      float lo = 1e9f, hi = -1e9f;
      bool ok = true;
      for (int k = 0; k < 3; ++k) {
        const std::uint16_t i = plan.indices[t * 3u + k];
        const float x = i < t_ndc.size() ? t_ndc[i] : std::numeric_limits<float>::quiet_NaN();
        if (x != x) {
          ok = false;
          break;
        }
        lo = std::min(lo, x);
        hi = std::max(hi, x);
      }
      if (ok)
        spans.emplace_back(lo, hi);
    }
    if (spans.size() < 2u)
      return false;
    std::sort(spans.begin(), spans.end());
    float reach = spans[0].second;
    for (const auto& s : spans) {
      if (s.first - reach > 0.1f * (ndc_max - ndc_min) && s.first - reach > 0.05f)
        return true;
      reach = std::max(reach, s.second);
    }
    return false;
  };
  // Textures recently drawn as moving objects (see below) keep proportional mapping for a
  // while: a scrolling element (the big menu logo text) otherwise flips between mappings,
  // jumping sideways, on the frames where it happens to cover both edges.
  // A panel that slid in and stopped (the Options title bar) is released as soon as it rests at
  // the same place for a few frames; a scrolling one never rests.
  struct MovingTex {
    std::chrono::steady_clock::time_point time;
    float last_min = 1e9f;
    std::uint32_t last_frame = 0, stable = 0;
  };
  static std::unordered_map<std::uint64_t, MovingTex> s_moving_tex;
  const std::uint64_t tex_id = key.textured != 0u
                                   ? (std::uint64_t)draw.texture.address << 24 ^
                                         (std::uint64_t)draw.texture.width << 12 ^ draw.texture.height
                                   : 0u;
  auto wide_2d_map = [&](float xs, float ndc_min, float ndc_max, float* a, float* b) {
    constexpr float kEdge = 0.98f;
    constexpr float kBeyond = 1.02f;
    // Tiny draws parked just outside the 4:3 area (a 4x4 quad left of every menu) stay outside.
    if (ndc_max - ndc_min < 0.1f && (ndc_max <= -1.f || ndc_min >= 1.f)) {
      *a = xs;
      *b = ndc_max <= -1.f ? -(1.f - xs) : 1.f - xs;
      return;
    }
    // A narrow piece close to an edge without reaching it (last tile of a row of tiles) is a
    // positioned element, not an edge panel: it keeps its size.
    const float edge = ndc_max - ndc_min < 0.25f ? 0.999f : kEdge;
    const bool left = ndc_min <= -edge, right = ndc_max >= edge;
    // Solid fills (tiny textures stretched over a band) have no proportions to keep, and one
    // such texture is shared by many draws: never treat them as moving content.
    const bool solid = draw.texture.width <= 8u && draw.texture.height <= 8u;
    const auto now = std::chrono::steady_clock::now();
    if ((left || right) && tex_id != 0u && !solid) {
      const auto it = s_moving_tex.find(tex_id);
      if (it != s_moving_tex.end() && now - it->second.time < std::chrono::seconds(3)) {
        MovingTex& m = it->second;
        if (m.last_frame != g_hud_frame) {
          m.stable = std::fabs(ndc_min - m.last_min) < 1e-4f ? m.stable + 1u : 0u;
          m.last_frame = g_hud_frame;
        } else if (std::fabs(ndc_min - m.last_min) >= 1e-4f) {
          m.stable = 0u;  // drawn twice in one frame at different places: scrolling
        }
        m.last_min = ndc_min;
        if (m.stable < 3u) {
          *a = xs;
          *b = 0.f;
          return;
        }
      }
    }
    if ((left || right) && split_pieces(ndc_min, ndc_max)) {
      *a = xs;
      *b = 0.f;
      return;
    }
    // Content that continues past one edge (save cards scrolling off, pieces sliding in) is a
    // real object, not an edge panel: keep its proportions; the wider window shows more of it.
    if (left != right && (ndc_min < -kBeyond || ndc_max > kBeyond)) {
      if (tex_id != 0u && !solid) {
        if (s_moving_tex.size() > 4096u)
          s_moving_tex.clear();
        MovingTex& m = s_moving_tex[tex_id];
        m.time = now;
        m.stable = 0u;
        m.last_min = ndc_min;
        m.last_frame = g_hud_frame;
      }
      *a = xs;
      *b = 0.f;
      return;
    }
    const float lp = left ? -1.f : ndc_min, lq = left ? -1.f : ndc_min * xs;
    const float rp = right ? 1.f : ndc_max, rq = right ? 1.f : ndc_max * xs;
    if (rp - lp < 1e-4f) {
      *a = xs;
      *b = 0.f;
      return;
    }
    *a = (rq - lq) / (rp - lp);
    *b = lq - *a * lp;
  };
  // Full-screen 640x480 art stays 4:3 with edges continued; FMV frames zoomed to fill (aspect kept).
  // Notas: docs/notas_codigo.md#gxcore-full-screen-art-and-fmv
  constexpr float kMovieOverscan = 1.f + 2.f / 640.f;
  const bool still_tex = draw.texture.width == 640u && draw.texture.height == 480u;
  const bool picture_tex = (draw.texture.width == 512u || draw.texture.width == 1024u) &&
                           draw.texture.height == 512u && draw.texture.format == 6u;  // FMV frames
  const auto split_player = [&](float ndcx_min, float ndcx_max, float ndcy_min, float ndcy_max) -> std::uint8_t {
    if (!g_split_screen)
      return 0u;
    if ((draw.transform_flags & ar::kDrawTransformViewportValid) != 0u) {
      const float vw = std::fabs(draw.viewport[0]) * 2.f;
      const float vh = std::fabs(draw.viewport[1]) * 2.f;
      if (vw > 2.f && vw < 480.f)
        return (draw.viewport[3] - 342.f) >= 320.f ? 1u : 0u;
      if (vh > 2.f && vh < 360.f)
        return (draw.viewport[4] - 342.f) >= 224.f ? 1u : 0u;
    }
    if (bp_valid_[0x20] && bp_valid_[0x21]) {
      const std::uint32_t s0 = bp_regs_[0x20], s1 = bp_regs_[0x21];
      std::int32_t xoff = 0, yoff = 0;
      if (bp_valid_[0x59]) {
        const std::uint32_t o = bp_regs_[0x59];
        xoff = static_cast<std::int32_t>(o & 0x3FFu) * 2 - 342;
        yoff = static_cast<std::int32_t>((o >> 10) & 0x3FFu) * 2 - 342;
      }
      const std::int32_t top = static_cast<std::int32_t>(s0 & 0x7FFu) - 342 - yoff;
      const std::int32_t left = static_cast<std::int32_t>((s0 >> 12) & 0x7FFu) - 342 - xoff;
      const std::int32_t bottom = static_cast<std::int32_t>(s1 & 0x7FFu) - 342 - yoff;
      const std::int32_t right = static_cast<std::int32_t>((s1 >> 12) & 0x7FFu) - 342 - xoff;
      const std::int32_t w = right + 1 - left;
      if (w > 0 && w < 480)
        return (left + right) >= 640 ? 1u : 0u;
      const std::int32_t h = bottom + 1 - top;
      if (h > 0 && h < 360)
        return (top + bottom) >= 448 ? 1u : 0u;
    }
    if (ndcx_min <= ndcx_max)
      return (ndcx_min + ndcx_max) > 0.f ? 1u : 0u;
    if (ndcy_min <= ndcy_max)
      return (ndcy_min + ndcy_max) < 0.f ? 1u : 0u;
    return 0u;
  };
  float yz = 1.f;
  if (draw.projection_type == 1u) { // orthographic
    plan.ui_2d = true;
    if (g_split_screen && draw.texture.width != 0u) {
      float ndcx_min = 1e9f, ndcx_max = -1e9f;
      float ndcy_min = 1e9f, ndcy_max = -1e9f;
      for (std::uint32_t v = 0; v < plan.vertex_count; ++v) {
        const float* vx = plan.vertices.data() + static_cast<std::size_t>(v) * kVertexFloats;
        std::uint32_t row = 0;
        std::memcpy(&row, vx + 3, sizeof row);
        if (row > 60u)
          continue;
        const float* m0 = c.transformmatrices[row];
        const float* m1 = c.transformmatrices[row + 1u];
        const float nx = pr[0] * (m0[0] * vx[0] + m0[1] * vx[1] + m0[2] * vx[2] + m0[3]) + pr[1];
        const float ny = pr[2] * (m1[0] * vx[0] + m1[1] * vx[1] + m1[2] * vx[2] + m1[3]) + pr[3];
        ndcx_min = std::min(ndcx_min, nx);
        ndcx_max = std::max(ndcx_max, nx);
        ndcy_min = std::min(ndcy_min, ny);
        ndcy_max = std::max(ndcy_max, ny);
      }
      plan.prompt_player = split_player(ndcx_min, ndcx_max, ndcy_min, ndcy_max);
    }
    {  // debug: SH_SKIP_TEX=ortho drops the orthographic draws
      static const char* s_sk = std::getenv("SH_SKIP_TEX");
      if (s_sk != nullptr && std::strcmp(s_sk, "ortho") == 0)
        return skip("dbg");
    }
    float oa = 1.f, ob = 0.f;
    static const char* s_ol = std::getenv("SH_ORTHO_LOG");
    if (s_ol != nullptr) {  // debug: ortho draws
      static const auto t0 = std::chrono::steady_clock::now();
      const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      if (t >= std::atof(s_ol) && t <= std::atof(s_ol) + 1.0) {
        static FILE* of = std::fopen("ortho_log.txt", "w");
        if (of)
          std::fprintf(of, "t=%.3f tex=%08X %ux%u f%u full=%d xs=%.3f verts=%u\n", t, draw.texture.address,
                       draw.texture.width, draw.texture.height, draw.texture.format, full_viewport ? 1 : 0,
                       g_perspective_x_scale, plan.vertex_count);
      }
    }
    if (g_perspective_x_scale != 1.f && (full_viewport || split_half_vp)) {
      reset_ndc();
      float ndc_min = 1e9f, ndc_max = -1e9f;
      for (std::uint32_t v = 0; v < plan.vertex_count; ++v) {
        const float* vx = plan.vertices.data() + static_cast<std::size_t>(v) * kVertexFloats;
        std::uint32_t row = 0;
        std::memcpy(&row, vx + 3, sizeof row);
        if (row > 60u)
          continue;
        const float* m0 = c.transformmatrices[row];
        const float nx = pr[0] * (m0[0] * vx[0] + m0[1] * vx[1] + m0[2] * vx[2] + m0[3]) + pr[1];
        t_ndc[v] = nx;
        ndc_min = std::min(ndc_min, nx);
        ndc_max = std::max(ndc_max, nx);
      }
      if (ndc_min <= ndc_max)
        wide_2d_map(g_perspective_x_scale, ndc_min, ndc_max, &oa, &ob);
      else
        oa = g_perspective_x_scale;
      // "Try another story!" after the credits: a 1024x512 C8 art drawn over the whole 4:3 screen.
      const bool ortho_still = still_tex || (draw.texture.width == 1024u && draw.texture.height == 512u &&
                                             draw.texture.format == 9u);
      if ((picture_tex || ortho_still) && ndc_min <= -0.98f && ndc_max >= 0.98f) {
        // Prerendered videos (#95) and full-screen 640x480 stills ("Try another story!" after the
        // credits): two formats only, GameCube 4:3 with side bars or stretched to the window. The
        // still used to be zoomed to the window width (sides of the art cut off, top/bottom too).
        // The boot logos (640x480 stills) always keep 4:3 with side bars; videos and the other
        // stills follow the option.
        if (still_tex)
          ++g_logo_draw_count;  // black side bars (SettingsUpdateFrame)
        else if (ortho_still)
          ++g_still_draw_count;
        if (g_movie_pillarbox || still_tex) {
          oa = g_perspective_x_scale * kMovieOverscan, ob = 0.f;  // 4:3 with side bars
        } else {
          oa = 1.f, ob = 0.f;  // stretched over the whole window
        }
      } else if (g_menu_4x3) {
        oa = g_perspective_x_scale, ob = 0.f;  // menus in 4:3: uniform, centred
      }
    }
    c.projection[0][0] = pr[0] * oa;
    c.projection[0][3] = pr[1] * oa + ob;
    c.projection[1][1] = pr[2] * yz;
    c.projection[1][3] = pr[3] * yz;
    c.projection[2][2] = pr[4];
    c.projection[2][3] = pr[5];
    c.projection[3][3] = 1.f;
  } else { // perspective
    const bool main_vp = full_viewport || split_half_vp;
    float xs = (g_perspective_x_scale != 1.f && main_vp) ? g_perspective_x_scale : 1.f;
    if (main_vp && bp_valid_[0x40] && (bp_regs_[0x40] & 0x11u) == 0x11u)
      ++g_world_draw_count;
    // Widescreen HUD (flat perspective plane, z ALWAYS) mapped like 2D; side elements anchored to the
    // edges in levels. Text sheets on a flat plane (LEQUAL) too (#96).
    // Notas: docs/notas_codigo.md#gxcore-widescreen-hud
    if ((draw.texture.format == 8u || draw.texture.format == 9u) && draw.texture.width == draw.texture.height &&
        (draw.texture.width == 256u || draw.texture.width == 512u) && plan.vertex_count <= 64u) {
      float z0 = 1e9f, z1 = -1e9f;
      for (std::uint32_t v = 0; v < plan.vertex_count; ++v) {
        const float* vx = plan.vertices.data() + static_cast<std::size_t>(v) * kVertexFloats;
        std::uint32_t row = 0;
        std::memcpy(&row, vx + 3, sizeof row);
        if (row > 60u)
          continue;
        const float* m2 = c.transformmatrices[row + 2u];
        const float pz = m2[0] * vx[0] + m2[1] * vx[1] + m2[2] * vx[2] + m2[3];
        z0 = std::min(z0, pz), z1 = std::max(z1, pz);
      }
      plan.flat_text = z0 <= z1 && z1 - z0 < 1e-3f && z1 > -16.f;
    }
    float x_shift = 0.f;
    float ui_scale = 1.f, ui_shift = 0.f, hud_ndc[4] = {0.f, 0.f, 0.f, 0.f};
    int edge_fill = 0;  // -1 / +1 / 2: extend this quad to the left / right / both window edges
    if (bp_valid_[0x40] && ((bp_regs_[0x40] >> 1) & 7u) == 7u) {
      reset_ndc();
      float ndc_min = 1e9f, ndc_max = -1e9f, vz_min = 1e9f, vz_max = -1e9f;
      float ndcy_min = 1e9f, ndcy_max = -1e9f;
      for (std::uint32_t v = 0; v < plan.vertex_count; ++v) {
        const float* vx = plan.vertices.data() + static_cast<std::size_t>(v) * kVertexFloats;
        std::uint32_t row = 0;
        std::memcpy(&row, vx + 3, sizeof row);
        if (row > 60u)
          continue;
        const float* m0 = c.transformmatrices[row];
        const float* m2 = c.transformmatrices[row + 2u];
        const float px = m0[0] * vx[0] + m0[1] * vx[1] + m0[2] * vx[2] + m0[3];
        const float pz = m2[0] * vx[0] + m2[1] * vx[1] + m2[2] * vx[2] + m2[3];
        if (pz > -1e-6f)
          continue;
        const float nx = (pr[0] * px + pr[1] * pz) / -pz;
        const float* m1 = c.transformmatrices[row + 1u];
        const float py = m1[0] * vx[0] + m1[1] * vx[1] + m1[2] * vx[2] + m1[3];
        const float ny = (pr[2] * py + pr[3] * pz) / -pz;
        ndcy_min = std::min(ndcy_min, ny);
        ndcy_max = std::max(ndcy_max, ny);
        t_ndc[v] = nx;
        ndc_min = std::min(ndc_min, nx);
        ndc_max = std::max(ndc_max, nx);
        vz_min = std::min(vz_min, pz);
        vz_max = std::max(vz_max, pz);
      }
      const bool hud = vz_min <= vz_max && vz_max - vz_min < 1e-3f && vz_max > -16.f;
      plan.ui_2d = hud;
      {  // debug: SH_SKIP_TEX=hud | nh | <texture address, hex> drops those draws (find a HUD piece)
        static const char* s_sk = std::getenv("SH_SKIP_TEX");
        if (s_sk != nullptr && ((hud && std::strcmp(s_sk, "hud") == 0) || (!hud && std::strcmp(s_sk, "nh") == 0) ||
                                std::strtoul(s_sk, nullptr, 16) == draw.texture.address))
          return skip("dbg");
      }
      // Debug: SH_WIDE_LOG=<from_s>,<to_s> logs the z ALWAYS draws, HUD (H) and others (NH), in that
      // time window to wide_log.txt.
      static const char* s_wl = std::getenv("SH_WIDE_LOG");
      if (s_wl != nullptr) {
        static const auto t0 = std::chrono::steady_clock::now();
        static double from = std::atof(s_wl), to = std::strchr(s_wl, ',') ? std::atof(std::strchr(s_wl, ',') + 1) : 1e9;
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (t >= from && t <= to) {
          static FILE* wf = std::fopen("wide_log.txt", "w");
          if (wf) {
            std::fprintf(wf, "%s t=%.3f tex=%08X %ux%u f%u wrap=%X prim=%02X verts=%u x[%.3f,%.3f] y[%.3f,%.3f] z=%.3f dz=%.5f at=%06X cm0=%04X m0=%X\n",
                         hud ? "H " : "NH", t, draw.texture.address, draw.texture.width, draw.texture.height, draw.texture.format,
                         plan.tex_mode0 & 0xFu, draw.primitive & 0xF8u, plan.vertex_count, ndc_min, ndc_max, ndcy_min, ndcy_max, vz_max,
                         vz_max - vz_min,
                         bp_valid_[0xF3] ? bp_regs_[0xF3] & 0xFFFFFFu : 0xFFFFFFu,
                         bp_valid_[0x41] ? bp_regs_[0x41] & 0xFFFFu : 0u, plan.tex_mode0 & 0xFFu);
            std::fflush(wf);
          }
        }
      }
      if (hud && draw.texture.width != 0u) {
        plan.prompt_player = split_player(ndc_min, ndc_max, ndcy_min, ndcy_max);
        ui_scale = ui_draw_scale(draw.texture.address, plan.prompt_player, &ui_shift);
        hud_ndc[0] = ndc_min, hud_ndc[1] = ndc_max, hud_ndc[2] = ndcy_min, hud_ndc[3] = ndcy_max;
      }
      if (hud && xs != 1.f) {
        const float touch_edge = ndc_max - ndc_min < 0.25f ? 0.999f : 0.98f;  // see wide_2d_map
        const bool touch_l = ndc_min <= -touch_edge, touch_r = ndc_max >= touch_edge;
        const bool touches = touch_l || touch_r;
        const bool still_full = still_tex && ndc_min <= -0.98f && ndc_max >= 0.98f;
        const bool movie_full = picture_tex && ndc_min <= -0.98f && ndc_max >= 0.98f;
        // Prerendered videos (#95): GameCube 4:3 with side bars, or (option off) stretched to the
        // window; no zoom / crop any more.
        const bool movie_box = movie_full && g_movie_pillarbox;
        const bool movie_stretch = movie_full && !g_movie_pillarbox;
        // Audio Room playback screen (advertiseD ADV_AUDIO): above and below the song band a white
        // line with slanted tiles (642x42 C8 art) scrolls sideways, drawn as two quads 640 texels
        // apart (one 4:3 screen width, 2 texels overlap): enough for 4:3 only.
        const bool band_art = draw.texture.width == 642u && draw.texture.height == 42u &&
                              draw.texture.format == 9u && plan.vertex_count == 4u && plan.indices.size() == 6u &&
                              std::fabs((ndc_max - ndc_min) * 640.f / 642.f - 2.f) < 0.01f;
        bool band_fill = false;
        const float center = 0.5f * (ndc_min + ndc_max);
        // Title screen: its backdrop (1024x512 CMPR, wider than the 4:3 area) comes first in each
        // of its frames. The big character art below is only for that screen: the main menu's
        // background and rotating emblem pass the same size tests (stretched background with a
        // black gap beside its tiles; emblem scaled differently at each step of its rotation).
        static std::uint32_t s_title_frame = ~0u;
        if (draw.texture.width == 1024u && draw.texture.height == 512u && draw.texture.format == 14u &&
            touch_l && touch_r)
          s_title_frame = g_hud_frame;
        const bool title_screen = s_title_frame != ~0u && g_hud_frame - s_title_frame <= 1u;
        // Levels: side elements anchored without stretching; stage loading screen stays 4:3, edges continued.
        // Notas: docs/notas_codigo.md#gxcore-loading-screen-layout
        static std::uint32_t s_world_seen = 0;
        static auto s_world_time = std::chrono::steady_clock::now();
        static bool s_was_stage = false;
        const auto hud_now = std::chrono::steady_clock::now();
        if (g_stage_active && !s_was_stage) {
          s_world_seen = g_world_draw_count;
          s_world_time = hud_now - std::chrono::seconds(1);
        }
        s_was_stage = g_stage_active;
        if (g_world_draw_count != s_world_seen) {
          s_world_seen = g_world_draw_count;
          s_world_time = hud_now;
        }
        bool loading_screen =
            g_stage_active && hud_now - s_world_time > std::chrono::milliseconds(300);
        // The loading overlay stays up while the stage is revealed behind it (world drawn
        // again): textures drawn on the pure loading screen keep its mapping while in use.
        static std::unordered_map<std::uint64_t, std::chrono::steady_clock::time_point> s_loading_tex;
        if (tex_id != 0u) {
          if (loading_screen) {
            if (s_loading_tex.size() > 1024u)
              s_loading_tex.clear();
            s_loading_tex[tex_id] = hud_now;
          } else if (g_stage_active) {
            const auto it = s_loading_tex.find(tex_id);
            if (it != s_loading_tex.end() && hud_now - it->second < std::chrono::seconds(1)) {
              it->second = hud_now;
              loading_screen = true;
            }
          }
        }
        // Text lines (subtitles, hints) are drawn glyph by glyph: quads of one texture format
        // on the same rows. A line reaching the middle third stays centred as a whole instead
        // of its side glyphs being anchored to the window edges (extents from the last frame).
        bool text_line = false;
        // HUD elements anchored to a window edge (this and the previous frame): a piece drawn over
        // one of them (Tails' flight gauge, quarter discs turning inside his ring) follows it.
        struct AnchorRect {
          float x0, x1, y0, y1;
        };
        static std::vector<AnchorRect> s_anchor_prev, s_anchor_cur;
        // Textures of side HUD anchored in the top / bottom bands (counter digits): a score popup
        // using them low in the stack is HUD too, not a centred title (issue #30).
        static std::vector<std::uint32_t> s_side_tex_prev, s_side_tex_cur;
        static std::uint32_t s_anchor_frame = ~0u;
        if (s_anchor_frame != g_hud_frame) {
          s_anchor_prev.swap(s_anchor_cur);
          s_anchor_cur.clear();
          s_side_tex_prev.swap(s_side_tex_cur);
          s_side_tex_cur.clear();
          s_anchor_frame = g_hud_frame;
        }
        const float center_y = 0.5f * (ndcy_min + ndcy_max);
        const auto over_anchor = [&]() {
          for (const auto* v : {&s_anchor_prev, &s_anchor_cur})
            for (const AnchorRect& r : *v)
              if (center > r.x0 && center < r.x1 && center_y > r.y0 && center_y < r.y1)
                return true;
          return false;
        };
        const auto side_hud_tex = [&]() {
          for (const auto* v : {&s_side_tex_prev, &s_side_tex_cur})
            if (std::find(v->begin(), v->end(), draw.texture.address) != v->end())
              return true;
          return false;
        };
        if (g_hud_widescreen && !g_hud_force_4x3 && !touches) {
          struct RowExt {
            float lo, hi;
            std::uint32_t n;
          };
          static std::unordered_map<std::uint64_t, RowExt> s_rows_prev, s_rows_cur;
          static std::uint32_t s_rows_frame = ~0u;
          if (s_rows_frame != g_hud_frame) {
            s_rows_prev.swap(s_rows_cur);
            s_rows_cur.clear();
            s_rows_frame = g_hud_frame;
          }
          const auto q = [](float v) {
            return static_cast<std::uint64_t>(static_cast<std::uint16_t>(std::lround(v * 100.f)));
          };
          const std::uint64_t row_key = q(ndcy_min) | q(ndcy_max) << 16 |
                                        std::uint64_t(draw.texture.format) << 32;
          auto [rit, fresh] = s_rows_cur.try_emplace(row_key, RowExt{ndc_min, ndc_max, 0u});
          rit->second.lo = std::min(rit->second.lo, ndc_min);
          rit->second.hi = std::max(rit->second.hi, ndc_max);
          ++rit->second.n;
          if (const auto pit = s_rows_prev.find(row_key); pit != s_rows_prev.end()) {
            const RowExt& r = pit->second;
            text_line = r.n >= 3u && r.lo < 0.3f && r.hi > -0.3f &&
                        r.hi - r.lo > 2.f * (ndc_max - ndc_min);
          }
          // Glyphs from the game's text atlas (subtitles, hints, dialogue: C8 square 256/512, the
          // sheet hd_font redraws) always keep the 4:3 layout. The row history above misses the
          // first frames of a line (and every frame while it animates in), which split it apart.
          if (draw.texture.format == 9u && draw.texture.width == draw.texture.height &&
              (draw.texture.width == 512u || draw.texture.width == 256u))
            text_line = true;
          // Titles across the middle of the screen (boss names, issue #24): one texture per letter,
          // each zooming in around its place, the line growing letter by letter. The row history
          // misses them (the line reaches the middle third late, an animating letter never has the
          // same extents twice) and their side letters and effects were anchored to the window
          // edges, then jumped. HUD anchored to the sides stays in the top and bottom bands.
          if (std::fabs(ndcy_min + ndcy_max) < 0.5f && ndcy_max - ndcy_min < 0.8f && ndc_max - ndc_min < 0.8f &&
              !over_anchor() && !side_hud_tex())
            text_line = true;
        }
        // Results screen (MISSION CLEAR): big translucent panels on both halves of the 4:3 area.
        // Anchoring its side elements to the window edges would pull each panel apart from its
        // frame, text and middle column: while such panels are up the whole layout stays 4:3,
        // centred (flags from this and the previous frame).
        static std::uint32_t s_panel_frame = ~0u;
        static std::uint8_t s_panel_cur = 0u, s_panel_prev = 0u;  // bit 0: left panel, bit 1: right
        if (s_panel_frame != g_hud_frame) {
          s_panel_prev = s_panel_cur;
          s_panel_cur = 0u;
          s_panel_frame = g_hud_frame;
        }
        // Loading-overlay art (team emblems) still drawn while the stage is revealed is not a
        // results panel: counting it centred the whole HUD in 4:3 for a few frames (flicker).
        if (!loading_screen && !touches && ndc_max - ndc_min >= 0.6f && ndcy_max - ndcy_min >= 0.4f)
          s_panel_cur |= center < -0.15f ? 1u : center > 0.15f ? 2u : 0u;
        const bool panel_screen = g_hud_widescreen && (s_panel_cur | s_panel_prev) == 3u;
        static const char* s_fl = std::getenv("SH_FLAG_LOG");
        if (s_fl != nullptr) {
          static const auto f0 = std::chrono::steady_clock::now();
          const double ft = std::chrono::duration<double>(std::chrono::steady_clock::now() - f0).count();
          static FILE* ff = std::fopen("flag_log.txt", "w");
          if (ff != nullptr && ft >= std::atof(s_fl) && ft <= std::atof(s_fl) + 30.0)
            std::fprintf(ff, "%u %.3f ls=%d ps=%d pc=%u pp=%u tl=%d hw=%d tex=%08X %ux%u x[%.3f,%.3f] y[%.3f,%.3f]%c", g_hud_frame, ft,
                         loading_screen ? 1 : 0, panel_screen ? 1 : 0, s_panel_cur, s_panel_prev, text_line ? 1 : 0,
                         g_hud_widescreen ? 1 : 0, draw.texture.address, draw.texture.width, draw.texture.height,
                         ndc_min, ndc_max, ndcy_min, ndcy_max, 10);
        }
        if (movie_box) {
          // video frame in 4:3, centred, side bars (option "Vídeos en 4:3")
          xs *= kMovieOverscan;
        } else if (movie_stretch) {
          xs = 1.f;  // video stretched over the whole window width
        } else if (still_full) {
          // 640x480 still (boot logos): 4:3 centred with black side bars, whatever the video
          // option says.
          ++g_logo_draw_count;
          xs *= kMovieOverscan;  // boot logos: always 4:3, edge column under the bars
        } else if (g_menu_4x3) {
          // menus in 4:3 (option menus_4_3): uniform, centred, under the side bars
        } else if (band_art) {
          // Audio Room scrolling band: uniform, centred; continued to the window edges below
          band_fill = true;
        } else if (loading_screen && touch_l != touch_r) {
          edge_fill = touch_l ? -1 : 1;  // uniform mapping (xs, no shift) + edge strip below
        } else if (loading_screen && !touches) {
          // uniform, centred
        } else if (loading_screen) {
          // full-width loading bars / backdrop (touch_l && touch_r): fill window width
          float a = xs, b = 0.f;
          wide_2d_map(xs, ndc_min, ndc_max, &a, &b);
          xs = a;
          x_shift = b;
        } else if (g_hud_force_4x3) {
          // goal / results screen and 2P split HUD: plain 4:3, nothing anchored or pulled apart.
          // Full-screen (or half-screen solid) dim/fade overlays in 2P still expand to fill the
          // widescreen window (pause backdrop, fades, continue/results dim).
          const bool split_full_overlay =
              g_split_screen &&
              ((touch_l && touch_r) ||
               (touch_l != touch_r && draw.texture.width <= 8u && draw.texture.height <= 8u &&
                ((touch_l && ndc_max >= -0.05f) || (touch_r && ndc_min <= 0.05f))));
          if (split_full_overlay) {
            float a = xs, b = 0.f;
            wide_2d_map(xs, ndc_min, ndc_max, &a, &b);
            xs = a;
            x_shift = b;
          } else if (full_viewport && g_split_screen && g_hud_widescreen && !touches &&
                     ndc_max - ndc_min < 0.75f) {
            const bool split_outer = center_y > 0.15f && (center < -0.53f || center > 0.40f);
            if (split_outer || over_anchor()) {
              const float edge = g_hud_area > 0.f ? std::min(1.f, xs * g_hud_area * 0.75f) : 1.f;
              x_shift = center < 0.f ? -(edge - xs) : edge - xs;
              if (split_outer && s_anchor_cur.size() < 256u)
                s_anchor_cur.push_back({ndc_min, ndc_max, ndcy_min, ndcy_max});
            }
          }
        } else if (text_line || (panel_screen && !loading_screen)) {
          // whole line centred (wide_2d_map below would also do, but keep it explicit)
          float a = xs, b = 0.f;
          wide_2d_map(xs, ndc_min, ndc_max, &a, &b);
          xs = a;
          x_shift = b;
        } else if (title_screen && touch_l != touch_r && ndcy_max - ndcy_min >= 1.5f &&
                   (ndcy_min < -1.02f || ndcy_max > 1.02f) && ndc_max - ndc_min < 1.9f &&
                   draw.texture.width >= 128u && draw.texture.height >= 128u) {
          // Big character art cut by one side and bleeding off the top or bottom (title
          // screen characters), proportions kept, never stretched like an edge panel.
          if (touch_r && ndc_max < 1.05f && ndc_max - ndc_min < 1.f) {
            // Narrow art that only just reaches the right edge (Tails): keeps its 4:3 place,
            // over the art beside it, instead of drifting to the window edge.
            // A touch bigger, grown around its own centre so it stays in place.
            constexpr float kGrow = 1.04f;
            const float cx = 0.5f * (ndc_min + ndc_max);
            x_shift = (1.f - kGrow) * xs * cx;
            xs *= kGrow;
            yz = kGrow;
            t_title_art = 3;
          } else if (touch_l) {
            // Cut by the left edge (Sonic): held on that edge (its cut never shows), bigger so it
            // reaches further towards the centre.
            constexpr float kGrow = 1.14f;
            xs *= kGrow;
            yz = kGrow;
            x_shift = xs - 1.f;
            t_title_art = 1;
          } else {
            // Wide art cut by the right edge (Knuckles): a little bigger and only a fifth of the
            // way to that edge, near the centre; its far side is empty, nothing shows the cut.
            constexpr float kGrow = 1.06f;
            x_shift = 0.2f * (1.f - xs);
            xs *= kGrow;
            yz = kGrow;
            t_title_art = 2;
          }
        } else if (g_hud_widescreen && touch_l != touch_r) {
          const float edge = g_hud_area > 0.f ? std::min(1.f, xs * g_hud_area * 0.75f) : 1.f;
          x_shift = touch_l ? -(edge - xs) : edge - xs;
        } else if (g_hud_widescreen && !touches && (center < -0.3f || center > 0.3f)) {
          const float edge = g_hud_area > 0.f ? std::min(1.f, xs * g_hud_area * 0.75f) : 1.f;
          x_shift = center < 0.f ? -(edge - xs) : edge - xs;
          if (s_anchor_cur.size() < 256u)
            s_anchor_cur.push_back({ndc_min, ndc_max, ndcy_min, ndcy_max});
          if (std::fabs(ndcy_min + ndcy_max) >= 0.5f && draw.texture.address != 0u && s_side_tex_cur.size() < 64u &&
              std::find(s_side_tex_cur.begin(), s_side_tex_cur.end(), draw.texture.address) == s_side_tex_cur.end())
            s_side_tex_cur.push_back(draw.texture.address);
        } else {
          float a = xs, b = 0.f;
          wide_2d_map(xs, ndc_min, ndc_max, &a, &b);
          xs = a;
          x_shift = b;  // projection below gives ndc' = xs * ndc + x_shift
        }
        // Scrolling band: copies one period apart continue the pattern to the window edges, each
        // place of the row drawn once per frame (a game quad landing on a copy is collapsed). Only
        // while the band loops (two quads on its row) or rests on the 4:3 area; sliding in or out
        // it stays as the game draws it.
        if (band_fill && plan.vertices.size() == 4u * kVertexFloats) {
          struct BandRow {
            std::uint64_t key;
            std::uint32_t frame, count, prev_count, drawn;  // drawn: bit n + 15 = place ref + n * period
            float ref;
            bool filled;
          };
          static std::vector<BandRow> s_band_rows;
          const auto q = [](float v) { return std::uint64_t(std::uint16_t(std::lround(v * 1000.f))); };
          const std::uint64_t key = q(ndcy_min) | q(ndcy_max) << 16 | std::uint64_t(draw.texture.address) << 32;
          BandRow* r = nullptr;
          for (BandRow& b : s_band_rows)
            if (b.key == key)
              r = &b;
          if (r == nullptr) {
            if (s_band_rows.size() >= 64u)
              s_band_rows.clear();
            r = &s_band_rows.emplace_back(BandRow{key, ~0u, 0u, 0u, 0u, 0.f, false});
          }
          if (r->frame != g_hud_frame) {
            r->prev_count = r->frame == g_hud_frame - 1u ? r->count : 0u;
            r->frame = g_hud_frame;
            r->count = r->drawn = 0u;
            r->ref = ndc_min;
            r->filled = false;
          }
          ++r->count;
          const float w = ndc_max - ndc_min, period = w * 640.f / 642.f;
          const float rel = (ndc_min - r->ref) / period;
          const long n = std::lround(rel);
          const bool on = std::fabs(rel - float(n)) * period < 0.01f && n >= -15 && n <= 16;
          std::vector<float>& vb = plan.vertices;
          const bool taken = on && (r->drawn & (1u << (n + 15))) != 0u;
          if (taken) {
            for (std::uint32_t v = 1; v < 4u; ++v)  // zero area: this place already has a copy
              vb[v * kVertexFloats] = vb[0];
          } else if (on) {
            r->drawn |= 1u << (n + 15);
          }
          const bool rest = std::fabs(ndc_min + 1.f) < 0.003f;
          if (on && !taken && !r->filled && (r->prev_count >= 2u || r->count >= 2u || rest)) {
            r->filled = true;
            // Model x step per NDC step (flat plane without rotation: x maps to screen x only).
            std::uint32_t row = 0;
            std::memcpy(&row, &vb[3], sizeof row);
            const float* m0 = row <= 60u ? c.transformmatrices[row] : nullptr;
            const float* m1 = row <= 60u ? c.transformmatrices[row + 1u] : nullptr;
            const float* m2 = row <= 60u ? c.transformmatrices[row + 2u] : nullptr;
            const float pz = m2 != nullptr ? m2[0] * vb[0] + m2[1] * vb[1] + m2[2] * vb[2] + m2[3] : 0.f;
            if (m0 != nullptr && std::fabs(m0[0]) > 1e-6f && std::fabs(pr[0]) > 1e-6f && pz < -1e-6f &&
                std::fabs(m1[0]) < 1e-4f * std::fabs(m0[0]) && std::fabs(m2[0]) < 1e-4f * std::fabs(m0[0])) {
              const float dx_per_ndc = -pz / (pr[0] * m0[0]);
              const float lim = 1.f / xs;  // window edge in the game's NDC (uniform mapping)
              const std::uint16_t i_src[6] = {plan.indices[0], plan.indices[1], plan.indices[2],
                                              plan.indices[3], plan.indices[4], plan.indices[5]};
              for (long k = -15; k <= 16; ++k) {
                const float lo = r->ref + float(k) * period;
                if ((r->drawn & (1u << (k + 15))) != 0u || lo + w <= -lim || lo >= lim)
                  continue;
                r->drawn |= 1u << (k + 15);
                const float dx = (lo - ndc_min) * dx_per_ndc;
                const std::uint32_t base = plan.vertex_count;
                vb.resize((base + 4u) * kVertexFloats);
                for (std::uint32_t v = 0; v < 4u; ++v) {
                  float* d = &vb[(base + v) * kVertexFloats];
                  std::copy_n(&vb[v * kVertexFloats], kVertexFloats, d);
                  d[0] += dx;
                }
                for (std::uint16_t i : i_src)
                  plan.indices.push_back(static_cast<std::uint16_t>(i + base));
                plan.vertex_count = base + 4u;
              }
            }
          }
        }
      }
      // Options screen: hexagons (and the icons on them) laid out 3+3; roles for the PC
      // hexagon injection in on_consumed_draw (draw order: lower row, then upper row, each
      // right to left; every icon right after its hexagon; then the title).
      if (hud && draw.texture.width != 0u && opt_screen_active()) {
        static std::uint32_t s_frame = ~0u;
        static float s_hex[4];
        static bool s_have_hex = false, s_top_seen = false;
        if (s_frame != g_hud_frame) {
          s_frame = g_hud_frame;
          s_have_hex = s_top_seen = false;
        }
        const float cx = 0.5f * (ndc_min + ndc_max), cy = 0.5f * (ndcy_min + ndcy_max);
        std::uint8_t role = kOptNone;
        if (draw.texture.width == 140u && draw.texture.height == 150u) {
          s_hex[0] = ndc_min, s_hex[1] = ndc_max, s_hex[2] = ndcy_min, s_hex[3] = ndcy_max;
          s_have_hex = true;
          role = cy <= 0.f ? kOptHexBottom : s_top_seen ? kOptHex : kOptHexTopFirst;
          s_top_seen |= cy > 0.f;
        } else if (s_have_hex && cx > s_hex[0] && cx < s_hex[1] && cy > s_hex[2] && cy < s_hex[3] &&
                   ndc_max - ndc_min < s_hex[1] - s_hex[0]) {
          role = kOptIcon;
        } else if (draw.texture.height >= 24u && draw.texture.height <= 40u && draw.texture.width >= 96u &&
                   ndc_min < -0.75f && cy > 0.38f && cy < 0.53f) {
          role = kOptTitle;
        }
        if (role != kOptNone && role != kOptTitle)
          x_shift += xs * kOptLayoutDx;
        plan.opt_role = role;
        plan.opt_xs = xs;
        plan.opt_left = xs * ndc_min + x_shift;
        plan.opt_w = xs * (ndc_max - ndc_min);
        plan.opt_h = (ndcy_max - ndcy_min) * yz;
        plan.opt_cx = xs * cx + x_shift;
        plan.opt_cy = cy * yz;
      }
      // In-stage pause menu Options line (runtime pause_options.cpp). Draw order there: box art,
      // Continue, Restart, Quit, the PAUSE label, then the selection bar (4x4 texture); the bar is
      // the first 4x4 texture after the Quit word in the frame.
      if (hud && draw.texture.width != 0u && g_pause_opt.frame != 0u && g_hud_frame - g_pause_opt.frame <= 3u) {
        static std::uint32_t s_quit_frame = ~0u, s_bar_frame = ~0u;
        const std::uint32_t a = draw.texture.address & 0x1FFFFFFFu;
        std::uint8_t role = kOptNone;
        if (a == (g_pause_opt.head & 0x1FFFFFFFu)) {
          role = kPauseHead;
        } else if (a == (g_pause_opt.quit & 0x1FFFFFFFu)) {
          role = kPauseQuit;
          s_quit_frame = g_hud_frame;
        } else if (draw.texture.width == 4u && draw.texture.height == 4u && s_quit_frame == g_hud_frame &&
                   s_bar_frame != g_hud_frame) {
          role = kPauseBar;
          s_bar_frame = g_hud_frame;
        }
        if (role != kOptNone) {
          plan.opt_role = role;
          plan.opt_xs = xs;
          plan.opt_left = xs * ndc_min + x_shift;
          plan.opt_w = xs * (ndc_max - ndc_min);
          plan.opt_h = (ndcy_max - ndcy_min) * yz;
          plan.opt_cx = xs * 0.5f * (ndc_min + ndc_max) + x_shift;
          plan.opt_cy = 0.5f * (ndcy_min + ndcy_max) * yz;
        }
      }
    }
    c.projection[0][0] = pr[0] * xs;
    c.projection[0][2] = pr[1] * xs - x_shift;
    c.projection[1][1] = pr[2] * yz;
    c.projection[1][2] = pr[3] * yz;
    if (edge_fill != 0 && plan.vertex_count == 4u && plan.indices.size() == 6u &&
        plan.vertices.size() == 4u * kVertexFloats && t_ndc.size() >= 4u) {
      // Append a strip from the quad's outer side to the window edge, sampling the outermost
      // texel column (half a texel inside, so repeat wrapping does not blend the far side).
      // edge_fill 2: both sides (strip per side).
      int ord[4] = {0, 1, 2, 3};
      std::sort(ord, ord + 4, [&](int p, int q) { return t_ndc[p] < t_ndc[q]; });
      const float tw = static_cast<float>(std::max(draw.texture.width, 1u));
      const float th = static_cast<float>(std::max(draw.texture.height, 1u));
      std::vector<float>& vb = plan.vertices;
      const int sides[2] = {edge_fill == 2 ? -1 : edge_fill, 1};
      for (int si = 0; si < (edge_fill == 2 ? 2 : 1); ++si) {
      const int side = sides[si];
      const int outer[2] = {side > 0 ? ord[3] : ord[0], side > 0 ? ord[2] : ord[1]};
      const int inner[2] = {side > 0 ? ord[0] : ord[3], side > 0 ? ord[1] : ord[2]};
      const float target = static_cast<float>(side) / xs;  // pre-mapping ndc of the edge
      const std::uint32_t base = plan.vertex_count;
      vb.resize((base + 4u) * kVertexFloats);
      bool ok = true;
      for (int k = 0; k < 2 && ok; ++k) {
        const int o = outer[k];
        // Partner on the same row: the inner vertex closest in model y.
        const float oy = vb[o * kVertexFloats + 1];
        const int p = std::fabs(vb[inner[0] * kVertexFloats + 1] - oy) <=
                              std::fabs(vb[inner[1] * kVertexFloats + 1] - oy)
                          ? inner[0]
                          : inner[1];
        float* a = &vb[(base + 2u * k) * kVertexFloats];
        float* b = a + kVertexFloats;
        std::copy_n(&vb[o * kVertexFloats], kVertexFloats, a);
        std::copy_n(&vb[o * kVertexFloats], kVertexFloats, b);
        const float* in = &vb[p * kVertexFloats];
        for (std::uint32_t s = 0; s < kMaxRawTex; ++s) {
          const std::size_t u = kVertexUvOffset / 4u + 2u * s;
          const float du = in[u] - a[u], dv = in[u + 1] - a[u + 1];
          const float len = std::max(std::fabs(du) * tw, std::fabs(dv) * th);
          if (len > 1e-6f) {
            const float f = 0.5f / len;
            a[u] = b[u] = a[u] + du * f;
            a[u + 1] = b[u + 1] = a[u + 1] + dv * f;
          }
        }
        std::uint32_t row = 0;
        std::memcpy(&row, b + 3, sizeof row);
        if (row > 60u) {
          ok = false;
          break;
        }
        const float* m0 = c.transformmatrices[row];
        const float* m2 = c.transformmatrices[row + 2u];
        const float px = m0[0] * b[0] + m0[1] * b[1] + m0[2] * b[2] + m0[3];
        const float pz = m2[0] * b[0] + m2[1] * b[1] + m2[2] * b[2] + m2[3];
        if (std::fabs(m0[0]) < 1e-6f || std::fabs(pr[0]) < 1e-6f || pz > -1e-6f) {
          ok = false;
          break;
        }
        const float want_px = (target * -pz - pr[1] * pz) / pr[0];
        b[0] += (want_px - px) / m0[0];
      }
      if (ok) {
        // Same winding as the original first triangle (model xy).
        auto area = [&](std::uint32_t i0, std::uint32_t i1, std::uint32_t i2) {
          const float* p0 = &vb[i0 * kVertexFloats];
          const float* p1 = &vb[i1 * kVertexFloats];
          const float* p2 = &vb[i2 * kVertexFloats];
          return (p1[0] - p0[0]) * (p2[1] - p0[1]) - (p1[1] - p0[1]) * (p2[0] - p0[0]);
        };
        const float ref = area(plan.indices[0], plan.indices[1], plan.indices[2]);
        const std::uint16_t q0 = static_cast<std::uint16_t>(base);
        std::uint16_t t0[3] = {q0, std::uint16_t(q0 + 1u), std::uint16_t(q0 + 3u)},
                      t1[3] = {q0, std::uint16_t(q0 + 3u), std::uint16_t(q0 + 2u)};
        if ((area(q0, q0 + 1u, q0 + 3u) < 0.f) != (ref < 0.f)) {
          std::swap(t0[1], t0[2]);
          std::swap(t1[1], t1[2]);
        }
        plan.indices.insert(plan.indices.end(), {t0[0], t0[1], t0[2], t1[0], t1[1], t1[2]});
        plan.vertex_count = base + 4u;
      } else {
        vb.resize(base * kVertexFloats);
      }
      }
    }
    // Enlarged HUD element (replaced button icon): scale about its on-screen centre.
    // ndc' = k * ndc + (1 - k) * centre, i.e. clip' = k * clip - (1 - k) * centre * z.
    if (ui_scale != 1.f || ui_shift != 0.f) {
      const float k = ui_scale;
      const float cx = 0.5f * (hud_ndc[0] + hud_ndc[1]) * xs + x_shift;  // ndc' = xs * ndc + x_shift
      const float cy = 0.5f * (hud_ndc[2] + hud_ndc[3]) * yz;
      c.projection[0][0] *= k;
      c.projection[0][2] = c.projection[0][2] * k - (1.f - k) * cx;
      c.projection[1][1] *= k;
      c.projection[1][2] = c.projection[1][2] * k - (1.f - k) * cy;
      // Horizontal move by ui_shift element widths (ndc' += t  <=>  z coefficient -= t).
      c.projection[0][2] -= ui_shift * (hud_ndc[1] - hud_ndc[0]) * xs * k;
    }
    c.projection[2][2] = pr[4];
    c.projection[2][3] = pr[5];
    c.projection[3][2] = -1.f;
    // XF 0x104E (reserved): the runtime's depth bias for these draws (sh::GxDepthBias, float bits,
    // 0 = none). z += bias * z_eye keeps it a constant NDC offset (w = -z_eye); negative = closer.
    if (const std::uint32_t xr = 0x104Eu - 0x1018u;
        (draw.xf_reg_mask & (1ull << xr)) != 0u && draw.xf_regs[xr] != 0u)
      c.projection[2][2] += std::bit_cast<float>(draw.xf_regs[xr]);
  }
  if (g_prof_on) {
    const std::uint64_t t = prof_now();
    prof_add(6, t - prof_sec);
    prof_sec = t;
  }
  struct ProfTail {
    std::uint64_t t0;
    ~ProfTail() {
      if (g_prof_on)
        prof_add(7, prof_now() - t0);
    }
  } prof_tail{prof_sec};
  // Per-texgen matrix rows via XF MatrixIndexA/B (CPMemory.h TMatrixIndexA/B).
  const bool mat_idx_a_valid = (draw.xf_reg_mask & 0x1ull) != 0ull;
  const bool mat_idx_b_valid = (draw.xf_reg_mask & 0x2ull) != 0ull;
  const std::uint32_t mat_idx_a = draw.xf_regs[0];
  const std::uint32_t mat_idx_b = draw.xf_regs[1];
  for (std::uint32_t i = 0; i < key.num_tex_gens; ++i) {
    std::uint32_t row = 60u; // GX_IDENTITY row when never configured
    bool row_known = false;
    if (i < 4u && mat_idx_a_valid) {
      row = bits(mat_idx_a, 6, 6 + 6 * i);
      row_known = true;
    } else if (i >= 4u && mat_idx_b_valid) {
      row = bits(mat_idx_b, 6, 6 * (i - 4u));
      row_known = true;
    }
    // An ST texgen (projection 0) reads only two rows: games load those as a 2x4 matrix
    // (GXLoadTexMtxImm GX_MTX2x4, 8 words), so the third row may never have been written.
    // Requiring it turned Sonic's shine matrix at the start of Ocean Palace into the identity
    // (faint, patchy shine until the game loaded a 3x4 there).
    float rows[3][4];
    bool resolved = row_known;
    const std::uint32_t used_rows = key.tex_gens[i].projection != 0u ? 3u : 2u;
    for (std::uint32_t k = 0; k < 3u; ++k) {
      const bool ok = load_matrix_row(draw, row + k, rows[k]);
      if (k < used_rows)
        resolved = ok && resolved;
    }
    if (!resolved) {
      // Never-written matrix memory: pass raw ST through (identity) and
      // count it loudly instead of collapsing every UV to zero.
      identity_rows(rows);
      ++counters.unresolved_tex_matrix;
    }
    for (std::uint32_t k = 0; k < 3u; ++k)
      std::memcpy(c.texmatrices[3u * i + k], rows[k], sizeof rows[k]);
  }

  // Viewport + texture.
  if ((draw.transform_flags & ar::kDrawTransformViewportValid) != 0u) {
    plan.viewport_valid = true;
    std::memcpy(plan.viewport, draw.viewport, sizeof plan.viewport);
  }
  if (bp_valid_[0x20] && bp_valid_[0x21]) {
    const std::uint32_t s0 = bp_regs_[0x20], s1 = bp_regs_[0x21];
    std::int32_t xoff = 0, yoff = 0;
    if (bp_valid_[0x59]) {
      const std::uint32_t o = bp_regs_[0x59];
      xoff = static_cast<std::int32_t>(o & 0x3FFu) * 2 - 342;
      yoff = static_cast<std::int32_t>((o >> 10) & 0x3FFu) * 2 - 342;
    }
    const std::int32_t top = static_cast<std::int32_t>(s0 & 0x7FFu) - 342 - yoff;
    const std::int32_t left = static_cast<std::int32_t>((s0 >> 12) & 0x7FFu) - 342 - xoff;
    const std::int32_t bottom = static_cast<std::int32_t>(s1 & 0x7FFu) - 342 - yoff;
    const std::int32_t right = static_cast<std::int32_t>((s1 >> 12) & 0x7FFu) - 342 - xoff;
    if (right >= left && bottom >= top) {
      plan.scissor_valid = true;
      plan.scissor[0] = std::max(left, 0);
      plan.scissor[1] = std::max(top, 0);
      plan.scissor[2] = right + 1 - plan.scissor[0];
      plan.scissor[3] = bottom + 1 - plan.scissor[1];
    }
  }
  if (key.textured != 0u) {
    plan.has_texture = true;
    // draw.texture is the last texture loaded, whatever its texmap. When the TEV reads a single
    // texmap, sample the texture bound to that texmap (Espio's eye: atlas on texmap 0, a
    // highlight texture loaded last on texmap 1).
    const ar::ConsumedTexture* src_tex = &draw.texture;
    if (const std::uint32_t um = used_texmap_mask(key); texmap_popcount(um) == 1u) {
      std::uint32_t slot = 0;
      while (slot < 7u && (um & (1u << slot)) == 0u)
        ++slot;
      const ar::ConsumedTexture& bt = draw.textures[slot];
      if (bt.valid && bt.resolved && bt.width != 0u && bt.height != 0u)
        src_tex = &bt;
    }
    plan.tex_address = src_tex->address;
    plan.tex_size = src_tex->size;
    plan.tex_format = src_tex->format;
    plan.tex_width = src_tex->width;
    plan.tex_height = src_tex->height;
    plan.tex_data = src_tex->host_data;
    plan.tex_available = src_tex->host_available;
    // Carry the resolved TLUT palette for CI-format textures (A3 decode
    // consumer). Frontend leaves has_tlut false for non-CI/unresolved.
    plan.has_tlut = src_tex->has_tlut;
    plan.tlut_address = src_tex->tlut_address;
    plan.tlut_format = src_tex->tlut_format;
    plan.tlut_entries = src_tex->tlut_entries;
    plan.tlut_data = src_tex->tlut_host_data;
    plan.tlut_available = src_tex->tlut_host_available;
    // Sampler state (TX_SETMODE0: BP 0x80-0x83 texmaps 0-3, 0xA0-0xA3 4-7).
    auto texmode0 = [&](std::uint32_t t) -> std::uint32_t {
      const std::uint32_t reg = t < 4u ? 0x80u + t : 0xA0u + (t - 4u);
      return bp_valid_[reg] ? bp_regs_[reg] : 0x95u;
    };
    auto texmode1 = [&](std::uint32_t t) -> std::uint32_t {
      const std::uint32_t reg = t < 4u ? 0x84u + t : 0xA4u + (t - 4u);
      return bp_valid_[reg] ? bp_regs_[reg] : 0u;
    };
    {
      const std::uint32_t used0 = used_texmap_mask(key);
      std::uint32_t first = 0;
      while (first < 8u && used0 != 0u && (used0 & (1u << first)) == 0u)
        ++first;
      plan.tex_mode0 = texmode0(first < 8u ? first : 0u);
      plan.tex_mode1 = texmode1(first < 8u ? first : 0u);
      if (key.num_tex_gens > 0u && key.tex_gens[0].sourcerow == 5u && key.tex_gens[0].projection == 0u) {
        const float* r0 = plan.constants.texmatrices[0];
        const float* r1 = plan.constants.texmatrices[1];
        const bool ident = r0[0] == 1.f && r0[1] == 0.f && r0[3] == 0.f && r1[0] == 0.f && r1[1] == 1.f &&
                           r1[3] == 0.f;
        bool unit = ident && plan.vertex_count > 0u;
        for (std::uint32_t v = 0; unit && v < plan.vertex_count; ++v) {
          const float* uv = plan.vertices.data() + static_cast<std::size_t>(v) * kVertexFloats + kVertexUvOffset / 4u;
          unit = uv[0] >= -0.001f && uv[0] <= 1.001f && uv[1] >= -0.001f && uv[1] <= 1.001f;
        }
        plan.tex_uv_unit = unit;
        // Bilinear HUD filter on a sub-rectangle of an atlas (font glyphs): pull the quad's UVs
        // half a texel inside so the filter never reaches the neighbouring glyph (thin lines
        // between letters otherwise).
        // Text strings come as one draw per line: GX_QUADS (4 vertices per glyph) or
        // GX_TRIANGLES (6 per glyph). Inset each glyph rectangle on its own.
        const std::uint32_t prim = draw.primitive & 0xF8u;
        const std::uint32_t group = plan.vertex_count == 4u                            ? 4u
                                    : prim == 0x80u && plan.vertex_count % 4u == 0u ? 4u
                                    : prim == 0x90u && plan.vertex_count % 6u == 0u ? 6u
                                                                                    : 0u;
        if (ident && plan.ui_2d && g_ui_filter != 0 && group != 0u &&
            plan.tex_width != 0u && plan.tex_height != 0u) {
          const float half[2] = {0.5f / float(plan.tex_width), 0.5f / float(plan.tex_height)};
          for (std::uint32_t q = 0; q + group <= plan.vertex_count; q += group) {
            float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
            for (std::uint32_t v = q; v < q + group; ++v) {
              const float* uv = plan.vertices.data() + static_cast<std::size_t>(v) * kVertexFloats + kVertexUvOffset / 4u;
              for (int k = 0; k < 2; ++k)
                lo[k] = std::min(lo[k], uv[k]), hi[k] = std::max(hi[k], uv[k]);
            }
            bool rect = true; // every UV on a corner of the glyph rectangle
            for (std::uint32_t v = q; rect && v < q + group; ++v) {
              const float* uv = plan.vertices.data() + static_cast<std::size_t>(v) * kVertexFloats + kVertexUvOffset / 4u;
              for (int k = 0; k < 2; ++k)
                rect = rect && (uv[k] == lo[k] || uv[k] == hi[k]);
            }
            if (!rect)
              continue;
            for (std::uint32_t v = q; v < q + group; ++v) {
              float* uv = plan.vertices.data() + static_cast<std::size_t>(v) * kVertexFloats + kVertexUvOffset / 4u;
              for (int k = 0; k < 2; ++k) {
                // Only a sub-range of the atlas; a whole-texture axis keeps its UVs.
                if (hi[k] - lo[k] <= 4.f * half[k] || (lo[k] <= 0.001f && hi[k] >= 0.999f))
                  continue;
                if (uv[k] == lo[k])
                  uv[k] += half[k];
                else
                  uv[k] -= half[k];
              }
            }
          }
        }
      }
    }
    // Multi-texmap (63/Mfin): when a TEV combines >1 texmap (THP YUV Y/U/V) the
    // single flat texture above is not enough. Populate the per-texmap set from
    // the per-slot bound textures. texmap_mask stays 0 for <=1 distinct texmap
    // so single-texmap draws keep the flat fast path byte-for-byte.
    const std::uint32_t used = used_texmap_mask(key);
    if (texmap_popcount(used) > 1u) {
      plan.texmap_mask = used;
      for (std::uint32_t t = 0; t < 8u; ++t) {
        if ((used & (1u << t)) == 0u)
          continue;
        const ar::ConsumedTexture& src = draw.textures[t];
        PlanTexture& dst = plan.textures[t];
        dst.valid = src.valid && src.resolved && src.width > 0u &&
                    src.height > 0u;
        dst.address = src.address;
        dst.size = src.size;
        dst.format = src.format;
        dst.width = src.width;
        dst.height = src.height;
        dst.data = src.host_data;
        dst.available = src.host_available;
        dst.has_tlut = src.has_tlut;
        dst.tlut_address = src.tlut_address;
        dst.tlut_format = src.tlut_format;
        dst.tlut_entries = src.tlut_entries;
        dst.tlut_data = src.tlut_host_data;
        dst.tlut_available = src.tlut_host_available;
        dst.mode0 = texmode0(t);
        dst.mode1 = texmode1(t);
      }
    }
  }

  // Pixel-shader uniforms (S14): TEV color/konst registers + alpha refs.
  for (std::uint32_t r = 0; r < 4u; ++r)
    for (std::uint32_t ch = 0; ch < 4u; ++ch) {
      plan.pixel_constants.colors[r][ch] = tev_color_[r][ch];
      plan.pixel_constants.kcolors[r][ch] = konst_color_[r][ch];
    }
  // Indirect matrices (BP 0x06-0x0E) and per-texcoord sizes (SU_SSIZE/TSIZE 0x30+2i).
  for (std::uint32_t m = 0; m < 3u; ++m) {
    std::int32_t v[6]{};
    std::uint32_t scale = 0;
    for (std::uint32_t k = 0; k < 3u; ++k) {
      const std::uint32_t reg = 0x06u + 3u * m + k;
      const std::uint32_t r = bp_valid_[reg] ? bp_regs_[reg] : 0u;
      v[2 * k] = static_cast<std::int32_t>(bits(r, 11, 0) << 21) >> 21;
      v[2 * k + 1] = static_cast<std::int32_t>(bits(r, 11, 11) << 21) >> 21;
      scale |= bits(r, 2, 22) << (2u * k);
    }
    auto& a = plan.pixel_constants.indmtx[2 * m];
    auto& b = plan.pixel_constants.indmtx[2 * m + 1];
    a[0] = v[0]; a[1] = v[2]; a[2] = v[4]; a[3] = 17 - static_cast<std::int32_t>(scale);
    b[0] = v[1]; b[1] = v[3]; b[2] = v[5]; b[3] = 17 - static_cast<std::int32_t>(scale);
  }
  for (std::uint32_t i = 0; i < 8u; ++i) {
    const std::uint32_t sr = 0x30u + 2u * i, tr = sr + 1u;
    plan.pixel_constants.tcdims[i][0] =
        bp_valid_[sr] ? static_cast<float>(bits(bp_regs_[sr], 16, 0) + 1u) : 1.f;
    plan.pixel_constants.tcdims[i][1] =
        bp_valid_[tr] ? static_cast<float>(bits(bp_regs_[tr], 16, 0) + 1u) : 1.f;
    // .zw: size of texmap i itself. Indirect lookups and indirect-warped TEV samples normalise their
    // fixed-point texel coordinates by the sampled texmap (Dolphin I_TEXDIMS), not by the texcoord's
    // scale: Seaside Hill's water warps a 256x256 reflection with a 64x64 ripple map through
    // texcoord 0 (scale 256), so the ripple map came out 4x too coarse (issue #31).
    const ar::ConsumedTexture& tm = draw.textures[i];
    static const bool s_ind_old = std::getenv("SH_IND_OLD") != nullptr;  // debug: texcoord scale, as before #31
    const bool tm_ok = !s_ind_old && tm.valid && tm.resolved && tm.width != 0u && tm.height != 0u;
    plan.pixel_constants.tcdims[i][2] = tm_ok ? static_cast<float>(tm.width) : 0.f;
    plan.pixel_constants.tcdims[i][3] = tm_ok ? static_cast<float>(tm.height) : 0.f;
  }
  // Debug: SH_TEV_DUMP logs the first multi-texmap TEV setups.
  static const char* s_tev_dump_env = std::getenv("SH_TEV_DUMP");
  static const bool s_tev_dump = s_tev_dump_env != nullptr;
  static const bool s_tev_dump_player = s_tev_dump && std::strcmp(s_tev_dump_env, "player") == 0;
  static const bool s_tev_dump_sub = s_tev_dump && std::strcmp(s_tev_dump_env, "sub") == 0;  // 256x256 font sheets
  // SH_TEV_DUMP=tex:<hex address>: only draws binding that guest texture (blend/alpha compare in the key).
  static const std::uint32_t s_tev_dump_tex =
      s_tev_dump && std::strncmp(s_tev_dump_env, "tex:", 4) == 0 ? (std::uint32_t)std::strtoul(s_tev_dump_env + 4, nullptr, 16) : 0u;
  bool tev_tex_hit = s_tev_dump_tex == 0u || plan.tex_address == s_tev_dump_tex;
  for (std::uint32_t t = 0; t < 8u && !tev_tex_hit; ++t)
    tev_tex_hit = (plan.texmap_mask & (1u << t)) && plan.textures[t].address == s_tev_dump_tex;
  if (s_tev_dump && tev_tex_hit && (!s_tev_dump_player || player_draw) &&
      (!s_tev_dump_sub || (plan.tex_width == 256u && plan.tex_height == 256u))) {
    std::uint64_t h = 1469598103934665603ull;
    auto mix = [&](const void* p, std::size_t n) {
      for (std::size_t i = 0; i < n; ++i)
        h = (h ^ static_cast<const std::uint8_t*>(p)[i]) * 1099511628211ull;
    };
    mix(key.tev_stages, sizeof(TevStageKey) * key.num_tev_stages);
    mix(&plan.tex_format, sizeof plan.tex_format);
    mix(&plan.texmap_mask, sizeof plan.texmap_mask);
    mix(key.tex_gens, sizeof(TexGenKey) * key.num_tex_gens);
    static const bool s_tev_dump_blend = s_tev_dump && std::strcmp(s_tev_dump_env, "blend") == 0;
    if (s_tev_dump_sub || s_tev_dump_tex != 0u || s_tev_dump_blend) {
      mix(&bp_regs_[0x41], sizeof bp_regs_[0x41]);
      mix(&bp_regs_[0xF3], sizeof bp_regs_[0xF3]);
    }  // the shadow and letter passes differ only there
    if (plan.tex_width == 640u && plan.has_tlut && plan.tlut_data != nullptr) {
      mix(&plan.pixel_constants, sizeof plan.pixel_constants);
      mix(plan.tlut_data, 32);
      if (FILE* f = std::fopen("tevdump.txt", "a")) {
        const auto* t = static_cast<const std::uint8_t*>(plan.tlut_data);
        std::fprintf(f, "tlut addr%08X fmt%u n%u avail%u:", plan.tlut_address, plan.tlut_format, plan.tlut_entries,
                     plan.tlut_available);
        for (int i = 0; i < 16; ++i)
          std::fprintf(f, " %02X%02X", t[2 * i], t[2 * i + 1]);
        std::fprintf(f, "\n");
      }
    }
    static std::uint64_t s_seen[512];
    static int s_dumped = 0;
    bool seen = false;
    for (int i = 0; i < s_dumped; ++i)
      seen = seen || s_seen[i] == h;
    if (!seen && s_dumped < 512) {
      s_seen[s_dumped++] = h;
      if (FILE* f = std::fopen("tevdump.txt", "a")) {
        std::fprintf(f, "draw stages=%u texgens=%u mask=%X textured=%u fmt%u %ux%u blend=%08X acmp=%08X player%d zmode=%08X cmode1=%08X addr%08X zc=%08X tm0=%08X tm1=%08X fog=%06X,%06X,%06X,%06X,%06X\n",
                     key.num_tev_stages, key.num_tex_gens, plan.texmap_mask,
                     (unsigned)key.textured, plan.tex_format, plan.tex_width, plan.tex_height,
                     bp_regs_[0x41], bp_regs_[0xF3], (int)player_draw, bp_regs_[0x40], bp_regs_[0x42],
                     plan.tex_address, bp_regs_[0x43], bp_regs_[0x80], bp_regs_[0x84], bp_regs_[0xEE],
                     bp_regs_[0xEF], bp_regs_[0xF0], bp_regs_[0xF1], bp_regs_[0xF2]);
        for (std::uint32_t n = 0; n < key.num_tev_stages; ++n) {
          const TevStageKey& t = key.tev_stages[n];
          std::fprintf(f,
                       " s%u cc a%u b%u c%u d%u bias%u op%u cl%u sc%u dst%u | ac a%u b%u c%u d%u bias%u op%u cl%u sc%u dst%u | kc%u ka%u tc%u tm%u en%u ch%u swT%u%u%u%u swR%u%u%u%u\n",
                       n, t.cc_a, t.cc_b, t.cc_c, t.cc_d, t.cc_bias, t.cc_op, t.cc_clamp,
                       t.cc_scale, t.cc_dest, t.ac_a, t.ac_b, t.ac_c, t.ac_d, t.ac_bias,
                       t.ac_op, t.ac_clamp, t.ac_scale, t.ac_dest, t.ksel_kc, t.ksel_ka,
                       t.tevorders_texcoord, t.tevorders_texmap, t.tevorders_enable,
                       t.tevorders_colorchan, t.tex_swap[0], t.tex_swap[1], t.tex_swap[2],
                       t.tex_swap[3], t.ras_swap[0], t.ras_swap[1], t.ras_swap[2],
                       t.ras_swap[3]);
        }
        for (std::uint32_t i = 0; i < key.num_tex_gens; ++i) {
          const TexGenKey& g = key.tex_gens[i];
          const std::uint32_t preg = 0x1050u - 0x1018u + i;
          std::fprintf(f, " tg%u type%u src%u proj%u form%u post%s%08X lit%u nrm%u\n", i,
                       g.texgentype, g.sourcerow, g.projection, g.inputform,
                       (draw.xf_reg_mask & (1ull << preg)) ? "" : "?",
                       (draw.xf_reg_mask & (1ull << preg)) ? draw.xf_regs[preg] : 0u,
                       (unsigned)key.lit_valid, (unsigned)key.has_vertex_normal);
        }
        for (std::uint32_t r = 0; r < 4u; ++r)
          std::fprintf(f, " reg%u col %d %d %d %d  konst %d %d %d %d\n", r, tev_color_[r][0],
                       tev_color_[r][1], tev_color_[r][2], tev_color_[r][3], konst_color_[r][0],
                       konst_color_[r][1], konst_color_[r][2], konst_color_[r][3]);
        for (std::uint32_t t = 0; t < 8u; ++t)
          if (plan.texmap_mask & (1u << t))
            std::fprintf(f, " tex%u valid%d fmt%u %ux%u addr%08X avail%u\n", t,
                         (int)plan.textures[t].valid, plan.textures[t].format,
                         plan.textures[t].width, plan.textures[t].height,
                         plan.textures[t].address, (unsigned)plan.textures[t].available);
        for (std::uint32_t ch = 0; ch < 4u; ++ch) {
          const LightChanKey& lc = key.litchan[ch];
          std::fprintf(f, " chan%u en%u mat%u amb%u diff%u attn%u mask%02X\n", ch, lc.enablelighting,
                       lc.matsource, lc.ambsource, lc.diffusefunc, lc.attnfunc, lc.light_mask);
        }
        std::uint8_t lights = 0;
        for (std::uint32_t ch = 0; ch < 4u; ++ch)
          lights |= key.litchan[ch].light_mask;
        for (std::uint32_t i = 0; i < 8u; ++i)
          if (lights & (1u << i))
            std::fprintf(f, " light%u col %d %d %d %d cos %g %g %g dist %g %g %g dir %g %g %g\n", i,
                         c.lights[i].color[0], c.lights[i].color[1], c.lights[i].color[2], c.lights[i].color[3],
                         c.lights[i].cosatt[0], c.lights[i].cosatt[1], c.lights[i].cosatt[2], c.lights[i].distatt[0],
                         c.lights[i].distatt[1], c.lights[i].distatt[2], c.lights[i].dir[0], c.lights[i].dir[1],
                         c.lights[i].dir[2]);
        for (std::uint32_t m = 0; m < 4u; ++m)
          std::fprintf(f, " material%u %d %d %d %d\n", m, c.materials[m][0], c.materials[m][1], c.materials[m][2],
                       c.materials[m][3]);
        std::fclose(f);
      }
    }
  }
  if (bp_valid_[0xF3]) {
    plan.pixel_constants.alpha_ref[0] =
        static_cast<std::int32_t>(bits(bp_regs_[0xF3], 8, 0));
    plan.pixel_constants.alpha_ref[1] =
        static_cast<std::int32_t>(bits(bp_regs_[0xF3], 8, 8));
  }

  // Fog (S16, Dolphin PixelShaderManager fog constants). The fog uniform lives
  // in PixelShaderConstants, bound only on the TEV path, so fog emits on TEV
  // draws; a fog-enabled non-TEV draw is counted and renders fog-free.
  if (bp_valid_[0xF1]) {
    const std::uint32_t p3 = bp_regs_[0xF1];
    const std::uint32_t fsel = bits(p3, 3, 21);
    if (fsel != 0u) {
      if (key.tev_valid) {
        key.fog_fsel = static_cast<std::uint8_t>(fsel);
        key.fog_proj = static_cast<std::uint8_t>(bits(p3, 1, 20));
        // A (FogParam0 0xEE) and C (FogParam3 0xF1); the inf/inf NaN case
        // (Dolphin FogParams::GetA/GetC) maps to A=0, C=+-inf.
        const std::uint32_t p0 = bp_valid_[0xEE] ? bp_regs_[0xEE] : 0u;
        const bool nan_case =
            bits(p0, 8, 11) == 255u && bits(p3, 8, 11) == 255u;
        const float inf = std::numeric_limits<float>::infinity();
        plan.pixel_constants.fogf[0] = nan_case ? 0.f : fog_param_float(p0);
        plan.pixel_constants.fogf[1] =
            nan_case ? ((bits(p0, 1, 19) == 0u && bits(p3, 1, 19) == 0u) ? -inf
                                                                         : inf)
                     : fog_param_float(p3);
        plan.pixel_constants.fogi[1] = static_cast<std::int32_t>(
            bp_valid_[0xEF] ? (bp_regs_[0xEF] & 0xFFFFFFu) : 1u);
        plan.pixel_constants.fogi[3] = static_cast<std::int32_t>(
            bp_valid_[0xF0] ? (bp_regs_[0xF0] & 0xFFFFFFu) : 1u);
        const std::uint32_t col = bp_valid_[0xF2] ? bp_regs_[0xF2] : 0u;
        plan.pixel_constants.fogcolor[0] = static_cast<std::int32_t>(bits(col, 8, 16));
        plan.pixel_constants.fogcolor[1] = static_cast<std::int32_t>(bits(col, 8, 8));
        plan.pixel_constants.fogcolor[2] = static_cast<std::int32_t>(bits(col, 8, 0));
        // Range adjust (fogRange base 0xE8 + K[0..4] 0xE9..0xED). Center/width
        // need the viewport (Dolphin PixelShaderManager); fall back to Dolphin's
        // disabled default (center 0, width 1) when off or viewport-less.
        const std::uint32_t base = bp_valid_[0xE8] ? bp_regs_[0xE8] : 0u;
        if (bits(base, 1, 10) != 0u && plan.viewport_valid) {
          key.fog_range = 1;
          const float two_wd = 4.f * plan.viewport[0]; // viewport[0] = wd/2
          const int center = static_cast<int>(bits(base, 10, 0)) - 342;
          float ssc = two_wd != 0.f ? static_cast<float>(center) / two_wd : 0.f;
          plan.pixel_constants.fogf[2] = ssc * 2.f - 1.f;
          plan.pixel_constants.fogf[3] = two_wd;
          for (std::uint32_t i = 0, vi = 0; i < 5u; ++i) {
            const std::uint32_t kw =
                bp_valid_[0xE9u + i] ? bp_regs_[0xE9u + i] : 0u;
            // FogRangeKElement HI=bits(0,12) LO=bits(12,12); GetValue*scale(4).
            plan.pixel_constants.fogrange[vi / 4][vi % 4] =
                static_cast<float>(bits(kw, 12, 12)) / 256.f * 4.f; // LO
            ++vi;
            plan.pixel_constants.fogrange[vi / 4][vi % 4] =
                static_cast<float>(bits(kw, 12, 0)) / 256.f * 4.f; // HI
            ++vi;
          }
        } else {
          plan.pixel_constants.fogf[2] = 0.f;
          plan.pixel_constants.fogf[3] = 1.f;
        }
      } else {
        ++counters.fog_ignored;
      }
    }
  }

  // Cached N/B/T (as Dolphin): a draw lacking them reads the last decoded vertex's values.
  // Notas: docs/notas_codigo.md#gxcore-cached-normals
  if (cached != nullptr) {
    // Only where the shader reads them (gxcore_shader: vsc.cached_* replaces a missing input):
    // a draw carrying the attribute keeps zeros, so consecutive draws of one model have equal
    // constants and merge (story select: the last vertex's normal differed on every draw).
    for (std::uint32_t k = 0; k < 3u; ++k) {
      if (!walk.has_normal)
        c.cached_normal[k] = cached->normal[k];
      if (!walk.has_nbt) {
        c.cached_tangent[k] = cached->tangent[k];
        c.cached_binormal[k] = cached->binormal[k];
      }
    }
    if (plan.vertex_count > 0u) {
      const float* last =
          plan.vertices.data() +
          static_cast<std::size_t>(plan.vertex_count - 1u) * kVertexFloats;
      if (walk.has_normal)
        for (std::uint32_t k = 0; k < 3u; ++k)
          cached->normal[k] = last[kVertexNormalOffset / 4u + k];
      if (walk.has_nbt) {
        load_half3(last + kVertexBinormalOffset / 4u, cached->binormal);
        load_half3(last + kVertexTangentOffset / 4u, cached->tangent);
      }
    }
  }

  plan.ok = true;
  ++counters.draws_planned;
  return true;
}

// --- Sink ---------------------------------------------------------------------

GxCoreSink::GxCoreSink() {
  consumer_.set_streaming(true);
  consumer_.set_draw_observer(&GxCoreSink::on_consumed_draw, this);
}

namespace {
// Texture binding of a draw (the hexagon art is swapped between the plain and highlighted one).
struct OptTexBind {
  bool has_texture = false;
  std::uint32_t address = 0, size = 0, format = 0, width = 0, height = 0, available = 0;
  const void* data = nullptr;
  bool has_tlut = false;
  std::uint32_t tlut_address = 0, tlut_format = 0, tlut_entries = 0, tlut_available = 0;
  const void* tlut_data = nullptr;
  std::uint32_t texmap_mask = 0;
  PlanTexture textures[8]{};
};
OptTexBind opt_get(const DrawPlan& p) {
  OptTexBind b;
  b.has_texture = p.has_texture, b.address = p.tex_address, b.size = p.tex_size, b.format = p.tex_format;
  b.width = p.tex_width, b.height = p.tex_height, b.data = p.tex_data, b.available = p.tex_available;
  b.has_tlut = p.has_tlut, b.tlut_address = p.tlut_address, b.tlut_format = p.tlut_format;
  b.tlut_entries = p.tlut_entries, b.tlut_data = p.tlut_data, b.tlut_available = p.tlut_available;
  b.texmap_mask = p.texmap_mask;
  std::copy(std::begin(p.textures), std::end(p.textures), std::begin(b.textures));
  return b;
}
void opt_set(DrawPlan& p, const OptTexBind& b) {
  p.has_texture = b.has_texture, p.tex_address = b.address, p.tex_size = b.size, p.tex_format = b.format;
  p.tex_width = b.width, p.tex_height = b.height, p.tex_data = b.data, p.tex_available = b.available;
  p.has_tlut = b.has_tlut, p.tlut_address = b.tlut_address, p.tlut_format = b.tlut_format;
  p.tlut_entries = b.tlut_entries, p.tlut_data = b.tlut_data, p.tlut_available = b.tlut_available;
  p.texmap_mask = b.texmap_mask;
  std::copy(std::begin(b.textures), std::end(b.textures), std::begin(p.textures));
}
// Our own RGBA8 art in place of the draw's texture (same sampler/TEV setup).
bool opt_set_custom(DrawPlan& p, unsigned slot) {
  const OptTex& t = g_opt_tex[slot];
  if (t.gx.empty())
    return false;
  OptTexBind b;
  b.has_texture = true;
  b.address = 0x7F800000u + slot * 0x100000u;  // not guest memory: a cache identity only
  b.size = b.available = static_cast<std::uint32_t>(t.gx.size());
  b.format = 6u;  // RGBA8
  b.width = t.w, b.height = t.h, b.data = t.gx.data();
  b.texmap_mask = p.texmap_mask;
  for (std::uint32_t i = 0; i < 8u; ++i) {
    b.textures[i] = p.textures[i];
    if (p.texmap_mask & (1u << i)) {
      PlanTexture& pt = b.textures[i];
      pt.valid = true, pt.address = b.address, pt.size = b.size, pt.format = 6u;
      pt.width = t.w, pt.height = t.h, pt.data = b.data, pt.available = b.available;
      pt.has_tlut = false, pt.tlut_address = 0, pt.tlut_format = 0, pt.tlut_entries = 0;
      pt.tlut_data = nullptr, pt.tlut_available = 0;
    }
  }
  opt_set(p, b);
  if (t.levels > 1u) {
    // Mipmapped art (HD, drawn smaller than its size): linear + mip linear over all its levels.
    const std::uint32_t m1 = ((t.levels - 1u) * 16u) << 8;
    p.tex_mode0 = (p.tex_mode0 & ~0xF0u) | 0x10u | (6u << 5);
    p.tex_mode1 = m1;
    for (std::uint32_t i = 0; i < 8u; ++i)
      if (p.texmap_mask & (1u << i)) {
        p.textures[i].mode0 = (p.textures[i].mode0 & ~0xF0u) | 0x10u | (6u << 5);
        p.textures[i].mode1 = m1;
      }
  }
  return true;
}
// Move a perspective HUD draw by (tx, ty) in final NDC (z coefficient of the projection).
void opt_move(DrawPlan& p, float tx, float ty) {
  p.constants.projection[0][2] -= tx;
  p.constants.projection[1][2] -= ty;
}
// Rotate a HUD sprite by ang (radians) and scale it by k about its own centre. The HUD's view
// units are not square on screen: r = screen size of one x unit / one y unit (4:3 frame).
void opt_spin(DrawPlan& p, float ang, float k, float r) {
  float cx = 0.f, cy = 0.f;
  std::uint32_t n = 0, rows[8];
  std::uint32_t nrows = 0;
  for (std::uint32_t v = 0; v < p.vertex_count; ++v) {
    const float* vx = p.vertices.data() + std::size_t(v) * kVertexFloats;
    std::uint32_t row = 0;
    std::memcpy(&row, vx + 3, sizeof row);
    if (row > 60u)
      continue;
    const float* m0 = p.constants.transformmatrices[row];
    const float* m1 = p.constants.transformmatrices[row + 1u];
    cx += m0[0] * vx[0] + m0[1] * vx[1] + m0[2] * vx[2] + m0[3];
    cy += m1[0] * vx[0] + m1[1] * vx[1] + m1[2] * vx[2] + m1[3];
    ++n;
    bool have = false;
    for (std::uint32_t i = 0; i < nrows; ++i)
      have |= rows[i] == row;
    if (!have && nrows < 8u)
      rows[nrows++] = row;
  }
  if (n == 0u)
    return;
  cx /= float(n), cy /= float(n);
  const float c = std::cos(ang) * k, s = std::sin(ang) * k;
  const float sx = s / r, sy = s * r;  // rotation in screen-square units
  // Without per-vertex matrix indices the shader reads the current matrix copy (posnormalmatrix).
  bool pn = false;
  for (std::uint32_t i = 0; i < nrows; ++i)
    pn |= std::memcmp(p.constants.transformmatrices[rows[i]], p.constants.posnormalmatrix[0],
                      sizeof(float) * 8u) == 0;
  if (pn && nrows < 8u)
    rows[nrows++] = 0xFFFFu;
  for (std::uint32_t i = 0; i < nrows; ++i) {
    float* m0 = rows[i] == 0xFFFFu ? p.constants.posnormalmatrix[0] : p.constants.transformmatrices[rows[i]];
    float* m1 = rows[i] == 0xFFFFu ? p.constants.posnormalmatrix[1] : p.constants.transformmatrices[rows[i] + 1u];
    for (int j = 0; j < 4; ++j) {
      const float a = m0[j], b = m1[j];
      m0[j] = c * a - sx * b;
      m1[j] = sy * a + c * b;
    }
    m0[3] += cx - (c * cx - sx * cy);
    m1[3] += cy - (sy * cx + c * cy);
  }
}

struct OptFrame {
  std::uint32_t frame = ~0u;
  int n_bottom = 0;
  OptTexBind bottom_tex[3];
  float bottom_cx[3] = {}, bottom_cy = 0.f;
  float last_hex_cx = 0.f, last_hex_cy = 0.f;
  bool last_hex_bottom = false;
  DrawPlan icon_tpl;  // icon of the rightmost lower hexagon: template for the PC icon
  float icon_hex_cx = -1e9f, icon_hex_cy = 0.f;
  bool have_icon = false;
  // The game's cursor stays on the hexagon left of the PC one (Rumble) while the PC one is
  // selected, so that icon would play its "selected" animation: it is drawn at rest instead
  // (geometry kept from a frame where it was not selected; kept across frames).
  bool after_top_first = false, top_lit = false;
  int top_icon = 0;  // icons drawn so far on that hexagon (Rumble: vibration lines, then hand)
  float top_cx = 0.f, top_cy = 0.f;
  static constexpr int kRestIcons = 4;
  DrawPlan rest_icon[kRestIcons];
  bool have_rest[kRestIcons] = {};
  float rest_hex_cx = 0.f, rest_hex_cy = 0.f;
  // PC icon: turns while selected.
  float spin = 0.f;
  std::chrono::steady_clock::time_point spin_time{};
};
OptFrame g_optf;
float g_pause_line = 0.f;  // pause menu line spacing in final NDC (from this frame's Quit word)

void opt_emit(DrawPlan& plan, void (*observer)(const DrawPlan&, void*), void* user) {
  OptFrame& f = g_optf;
  if (f.frame != g_hud_frame) {
    f.frame = g_hud_frame;
    f.n_bottom = 0;
    f.have_icon = false;
    f.icon_hex_cx = -1e9f;
  }
  switch (plan.opt_role) {
  case kOptHexBottom:
    f.after_top_first = false;
    if (f.n_bottom < 3) {
      f.bottom_tex[f.n_bottom] = opt_get(plan);
      f.bottom_cx[f.n_bottom] = plan.opt_cx;
      ++f.n_bottom;
    }
    f.bottom_cy = plan.opt_cy;
    f.last_hex_cx = plan.opt_cx, f.last_hex_cy = plan.opt_cy, f.last_hex_bottom = true;
    break;
  case kOptIcon:
    if (f.last_hex_bottom && f.last_hex_cx > f.icon_hex_cx) {
      f.icon_tpl = plan;
      f.icon_hex_cx = f.last_hex_cx, f.icon_hex_cy = f.last_hex_cy;
      f.have_icon = true;
    }
    if (f.after_top_first && f.top_icon < OptFrame::kRestIcons) {
      const int k = f.top_icon++;
      DrawPlan& rest = f.rest_icon[k];
      if (!g_opt_pc_selected) {
        if (!f.top_lit) {
          rest.vertices = plan.vertices;
          rest.indices = plan.indices;
          rest.vertex_count = plan.vertex_count;
          std::memcpy(rest.constants.transformmatrices, plan.constants.transformmatrices,
                      sizeof plan.constants.transformmatrices);
          std::memcpy(rest.constants.posnormalmatrix, plan.constants.posnormalmatrix,
                      sizeof plan.constants.posnormalmatrix);
          std::memcpy(rest.constants.projection, plan.constants.projection, sizeof plan.constants.projection);
          std::memcpy(rest.constants.texmatrices, plan.constants.texmatrices, sizeof plan.constants.texmatrices);
          f.rest_hex_cx = f.top_cx, f.rest_hex_cy = f.top_cy;
          f.have_rest[k] = true;
        }
      } else if (f.have_rest[k]) {
        plan.vertices = rest.vertices;
        plan.indices = rest.indices;
        plan.vertex_count = rest.vertex_count;
        std::memcpy(plan.constants.transformmatrices, rest.constants.transformmatrices,
                    sizeof plan.constants.transformmatrices);
        std::memcpy(plan.constants.posnormalmatrix, rest.constants.posnormalmatrix,
                    sizeof plan.constants.posnormalmatrix);
        std::memcpy(plan.constants.projection, rest.constants.projection, sizeof plan.constants.projection);
        std::memcpy(plan.constants.texmatrices, rest.constants.texmatrices, sizeof plan.constants.texmatrices);
        opt_move(plan, f.top_cx - f.rest_hex_cx, f.top_cy - f.rest_hex_cy);
      }
    }
    break;
  case kOptHexTopFirst: {
    f.last_hex_cx = plan.opt_cx, f.last_hex_cy = plan.opt_cy, f.last_hex_bottom = false;
    // Plain hexagon art: the address most lower-row hexagons use (at most one is highlighted).
    int plain = -1;
    for (int i = 0; i < f.n_bottom && plain < 0; ++i) {
      int same = 0;
      for (int j = 0; j < f.n_bottom; ++j)
        same += f.bottom_tex[j].address == f.bottom_tex[i].address;
      if (same * 2 > f.n_bottom || f.n_bottom == 1)
        plain = i;
    }
    float spacing = 0.4195f * plan.opt_xs;
    if (f.n_bottom >= 2) {
      float lo = 1e9f, hi = -1e9f;
      for (int i = 0; i < f.n_bottom; ++i)
        lo = std::min(lo, f.bottom_cx[i]), hi = std::max(hi, f.bottom_cx[i]);
      spacing = (hi - lo) / float(f.n_bottom - 1);
    }
    const bool here_lit = plain >= 0 && plan.tex_address != f.bottom_tex[plain].address;
    f.after_top_first = true;
    f.top_icon = 0;
    f.top_lit = here_lit;
    f.top_cx = plan.opt_cx, f.top_cy = plan.opt_cy;
    // PC hexagon: right of this one; lit while selected (the game then highlights this one,
    // which it still has as its cursor).
    DrawPlan pc = plan;
    if (!g_opt_pc_selected && plain >= 0)
      opt_set(pc, f.bottom_tex[plain]);
    opt_move(pc, spacing, 0.f);
    observer(pc, user);
    if (f.have_icon) {
      DrawPlan icon = f.icon_tpl;
      if (opt_set_custom(icon, 0u)) {
        // Selected: turns at a steady pace (one turn every 2.5 s); upright otherwise.
        const auto now = std::chrono::steady_clock::now();
        const float dt = f.spin_time.time_since_epoch().count() == 0
                             ? 0.f
                             : std::min(std::chrono::duration<float>(now - f.spin_time).count(), 0.1f);
        f.spin_time = now;
        f.spin = g_opt_pc_selected ? std::fmod(f.spin + dt * 6.2831853f / 2.5f, 6.2831853f) : 0.f;
        const float p00 = icon.constants.projection[0][0], p11 = icon.constants.projection[1][1];
        const float r = std::fabs(p11) > 1e-6f && icon.opt_xs > 1e-6f
                            ? std::fabs(p00 / icon.opt_xs / p11) * (4.f / 3.f)
                            : 1.f;
        opt_spin(icon, f.spin, 1.3f, r);  // logo +30 % over the game icon quad (fits turning)
        opt_move(icon, plan.opt_cx + spacing - f.icon_hex_cx, plan.opt_cy - f.icon_hex_cy);
        observer(icon, user);
      }
    }
    if (g_opt_pc_selected && here_lit && plain >= 0)
      opt_set(plan, f.bottom_tex[plain]);
    break;
  }
  case kOptHex:
    f.after_top_first = false;
    f.last_hex_cx = plan.opt_cx, f.last_hex_cy = plan.opt_cy, f.last_hex_bottom = false;
    break;
  case kOptTitle:
    if (!g_opt_pc_selected && plan.tex_height == 36u && plan.opt_h > 0.f) {
      // The game places these titles by their top edge; the 36-texel-tall ones (room for
      // accents) keep a texel more below their words than the 34-tall ones: lift that texel.
      opt_move(plan, 0.f, plan.opt_h / 36.f);
    }
    if (const unsigned ts = g_opt_title_slot < kOptSlots && g_opt_tex[g_opt_title_slot].h != 0u ? g_opt_title_slot : 1u;
        g_opt_pc_selected && plan.opt_w > 0.f && g_opt_tex[ts].h != 0u) {
      const OptTex& t = g_opt_tex[ts];
      // Same texel scale as the game's title (our title is built from the game's own title
      // art): scale from the left edge and the top edge.
      const float ow = plan.tex_width != 0u ? float(plan.tex_width) : float(t.w);
      const float oh = plan.tex_height != 0u ? float(plan.tex_height) : float(t.h);
      const float a = float(t.w) / t.scale / ow, L = plan.opt_left;
      const float b = float(t.h) / t.scale / oh, T = plan.opt_cy + 0.5f * plan.opt_h;
      if (opt_set_custom(plan, ts)) {
        plan.constants.projection[0][0] *= a;
        plan.constants.projection[0][2] = plan.constants.projection[0][2] * a - (1.f - a) * L;
        plan.constants.projection[1][1] *= b;
        plan.constants.projection[1][2] = plan.constants.projection[1][2] * b - (1.f - b) * T;
      }
    }
    break;
  case kPauseHead: {
    // Pause box art with the box one line taller (slot 3, rows added inside the box): drawn at
    // the game's texel scale, so the quad grows away from its top edge (texture row 0) by the
    // height ratio, in its own plane (the art spins in when the menu opens).
    const OptTex& t = g_opt_tex[3];
    if (t.h != 0u && plan.tex_height != 0u && plan.vertex_count >= 3u) {
      constexpr std::uint32_t kU = kVertexUvOffset / 4u, kV = kU + 1u;
      const float b = float(t.h) / float(plan.tex_height);
      float vmin = 1e30f, vmax = -1e30f;
      for (std::uint32_t i = 0; i < plan.vertex_count; ++i) {
        const float v = plan.vertices[std::size_t(i) * kVertexFloats + kV];
        vmin = std::min(vmin, v), vmax = std::max(vmax, v);
      }
      if (vmax - vmin > 1e-6f && opt_set_custom(plan, 3u)) {
        const std::vector<float> src = plan.vertices;
        for (std::uint32_t i = 0; i < plan.vertex_count; ++i) {
          // Each vertex moves away from the top-edge vertex in its column (closest u).
          const float* q = src.data() + std::size_t(i) * kVertexFloats;
          const float* top = nullptr;
          for (std::uint32_t j = 0; j < plan.vertex_count; ++j) {
            const float* c = src.data() + std::size_t(j) * kVertexFloats;
            if (c[kV] - vmin < 1e-4f * (vmax - vmin) + 1e-7f &&
                (top == nullptr || std::fabs(c[kU] - q[kU]) < std::fabs(top[kU] - q[kU])))
              top = c;
          }
          float* d = plan.vertices.data() + std::size_t(i) * kVertexFloats;
          for (int k = 0; k < 3 && top != nullptr; ++k)
            d[k] = top[k] + (q[k] - top[k]) * b;
        }
      }
    }
    break;
  }
  case kPauseQuit: {
    // "Options" (slot 2, same size as the game's words) in the Quit line, with the Quit draw's
    // own state (fades, colour); Quit itself one line lower (the rows the box art gained).
    g_pause_line = plan.tex_height != 0u && g_opt_tex[3].h != 0u
                       ? plan.opt_h * float(g_pause_opt.extra_rows) / float(plan.tex_height)
                       : 0.f;
    if (g_pause_line > 0.f && g_opt_tex[2].h != 0u) {
      DrawPlan word = plan;
      if (opt_set_custom(word, 2u))
        observer(word, user);
      opt_move(plan, 0.f, -g_pause_line);
    }
    break;
  }
  case kPauseBar:
    // The game's cursor is on its third line for both Options and Quit: the bar follows Quit down.
    if (g_pause_opt.sel == 3 && g_pause_line > 0.f)
      opt_move(plan, 0.f, -g_pause_line);
    break;
  default:
    break;
  }
  observer(plan, user);
}
}  // namespace

namespace {
bool same_plan_state(const DrawPlan& a, const DrawPlan& b) {
  if (a.ui_2d != b.ui_2d || a.prompt_player != b.prompt_player || a.tex_uv_unit != b.tex_uv_unit ||
      a.viewport_valid != b.viewport_valid ||
      a.scissor_valid != b.scissor_valid || a.has_texture != b.has_texture || a.has_tlut != b.has_tlut ||
      a.texmap_mask != b.texmap_mask || a.tex_address != b.tex_address || a.tex_data != b.tex_data ||
      a.tex_size != b.tex_size || a.tex_format != b.tex_format || a.tex_width != b.tex_width ||
      a.tex_height != b.tex_height || a.tex_available != b.tex_available || a.tex_mode0 != b.tex_mode0 ||
      a.tex_mode1 != b.tex_mode1 || a.tlut_address != b.tlut_address || a.tlut_format != b.tlut_format ||
      a.tlut_entries != b.tlut_entries || a.tlut_data != b.tlut_data || a.tlut_available != b.tlut_available)
    return false;
  if (a.viewport_valid && std::memcmp(a.viewport, b.viewport, sizeof a.viewport) != 0)
    return false;
  if (a.scissor_valid && std::memcmp(a.scissor, b.scissor, sizeof a.scissor) != 0)
    return false;
  // Bitwise (padding zeroed by value-init): a mismatch only means no merge.
  return std::memcmp(&a.pipeline, &b.pipeline, sizeof a.pipeline) == 0 &&
         std::memcmp(a.textures, b.textures, sizeof a.textures) == 0 &&
         std::memcmp(&a.pixel_constants, &b.pixel_constants, sizeof a.pixel_constants) == 0 &&
         std::memcmp(&a.constants, &b.constants, sizeof a.constants) == 0;
}
}  // namespace

bool plans_same_state(const DrawPlan& a, const DrawPlan& b) { return same_plan_state(a, b); }

bool plans_mergeable(const DrawPlan& a, const DrawPlan& b) {
  return a.ok && b.ok && a.vertices.size() == std::size_t(a.vertex_count) * kVertexFloats &&
         b.vertices.size() == std::size_t(b.vertex_count) * kVertexFloats &&
         a.vertex_count + b.vertex_count <= 0xFFFEu && same_plan_state(a, b);
}

namespace {
// Particle runs (Bullet Station's canyon after the cannon: ~9,500 small wall pieces a frame, 2026-12-16;
// in general small draws each on its own position matrix). A small draw qualifies when nothing in its shader reads the
// raw position or the matrices other than to place the vertex: no lighting, no per-vertex texture
// matrices, texture coordinates only from UVs or colours. Its vertices can then be moved into the
// first draw's matrix space (inverse(M0) * Mi) and drawn with that draw's constants: same picture,
// one draw. The run keeps the first draw's matrix, so frame interpolation still moves it with the
// camera.
constexpr std::uint32_t kTinyMaxVerts = 32;
bool particle_safe(const DrawPlan& p) {
  if (!p.ok || p.ui_2d || p.opt_role != kOptNone || p.sub_pass != 0u || p.flat_text ||
      p.vertex_count == 0u || p.vertex_count > kTinyMaxVerts ||
      p.vertices.size() != std::size_t(p.vertex_count) * kVertexFloats)
    return false;
  const ShaderKey& k = p.pipeline.shader;
  if (k.has_tex_mtx_idx != 0u)
    return false;
  // Lit draws (special stage 34's 4,200 small lit pieces) join only runs on the same matrix
  // (particle_lit_same, merge loop): their normals stay as they are.
  for (std::uint32_t i = 0; i < k.num_tex_gens && i < kMaxTexGens; ++i) {
    const TexGenKey& tg = k.tex_gens[i];
    const auto ty = static_cast<TexGenType>(tg.texgentype);
    if (ty == TexGenType::EmbossMap)
      return false;
    if (ty == TexGenType::Regular && tg.sourcerow != static_cast<std::uint8_t>(TexSourceRow::Colors) &&
        tg.sourcerow < static_cast<std::uint8_t>(TexSourceRow::Tex0))
      return false;  // position / normal / binormal sourced
  }
  return true;
}
bool particle_lit(const DrawPlan& p) {
  for (const LightChanKey& c : p.pipeline.shader.litchan)
    if (c.enablelighting != 0u)
      return true;
  return false;
}
// Same state except the position matrices (posnormalmatrix, transformmatrices). Lit: same normal
// matrix, lights and cached normal too.
bool particle_same(const DrawPlan& a, const DrawPlan& b) {
  if (a.obj_atomic != b.obj_atomic || a.obj_inst != b.obj_inst)
    return false;  // interp pairs each object's draws on their own
  if (particle_lit(a) &&
      (std::memcmp(a.constants.posnormalmatrix[3], b.constants.posnormalmatrix[3], 3 * sizeof(float[4])) != 0 ||
       std::memcmp(a.constants.lights, b.constants.lights, sizeof a.constants.lights) != 0 ||
       std::memcmp(a.constants.cached_normal, b.constants.cached_normal, sizeof a.constants.cached_normal) != 0))
    return false;
  if (a.ui_2d != b.ui_2d || a.tex_uv_unit != b.tex_uv_unit || a.viewport_valid != b.viewport_valid ||
      a.scissor_valid != b.scissor_valid || a.has_texture != b.has_texture || a.has_tlut != b.has_tlut ||
      a.texmap_mask != b.texmap_mask || a.tex_address != b.tex_address || a.tex_data != b.tex_data ||
      a.tex_size != b.tex_size || a.tex_format != b.tex_format || a.tex_width != b.tex_width ||
      a.tex_height != b.tex_height || a.tex_available != b.tex_available || a.tex_mode0 != b.tex_mode0 ||
      a.tex_mode1 != b.tex_mode1 || a.tlut_address != b.tlut_address || a.tlut_format != b.tlut_format ||
      a.tlut_entries != b.tlut_entries || a.tlut_data != b.tlut_data || a.tlut_available != b.tlut_available)
    return false;
  if (a.viewport_valid && std::memcmp(a.viewport, b.viewport, sizeof a.viewport) != 0)
    return false;
  if (a.scissor_valid && std::memcmp(a.scissor, b.scissor, sizeof a.scissor) != 0)
    return false;
  const VertexShaderConstants& x = a.constants;
  const VertexShaderConstants& y = b.constants;
  return std::memcmp(&a.pipeline, &b.pipeline, sizeof a.pipeline) == 0 &&
         std::memcmp(a.textures, b.textures, sizeof a.textures) == 0 &&
         std::memcmp(&a.pixel_constants, &b.pixel_constants, sizeof a.pixel_constants) == 0 &&
         std::memcmp(x.projection, y.projection, sizeof x.projection) == 0 &&
         std::memcmp(x.texmatrices, y.texmatrices, sizeof x.texmatrices) == 0 &&
         std::memcmp(x.materials, y.materials, sizeof x.materials) == 0;
}
// SH_PART_STATS: which state ends a particle run.
std::uint32_t g_pbreak[10] = {};
void particle_break_reason(const DrawPlan& a, const DrawPlan& b) {
  if (a.tex_address != b.tex_address || a.tex_data != b.tex_data) { ++g_pbreak[0]; return; }
  if (a.tex_mode0 != b.tex_mode0 || a.tex_mode1 != b.tex_mode1 || a.texmap_mask != b.texmap_mask) { ++g_pbreak[1]; return; }
  if (std::memcmp(&a.pipeline, &b.pipeline, sizeof a.pipeline) != 0) { ++g_pbreak[2]; return; }
  if (std::memcmp(a.textures, b.textures, sizeof a.textures) != 0) { ++g_pbreak[3]; return; }
  if (std::memcmp(&a.pixel_constants, &b.pixel_constants, sizeof a.pixel_constants) != 0) { ++g_pbreak[4]; return; }
  if (std::memcmp(a.constants.projection, b.constants.projection, sizeof a.constants.projection) != 0) { ++g_pbreak[5]; return; }
  if (std::memcmp(a.constants.texmatrices, b.constants.texmatrices, sizeof a.constants.texmatrices) != 0) { ++g_pbreak[6]; return; }
  if (std::memcmp(a.constants.materials, b.constants.materials, sizeof a.constants.materials) != 0) { ++g_pbreak[7]; return; }
  if (a.viewport_valid != b.viewport_valid || a.scissor_valid != b.scissor_valid ||
      (a.viewport_valid && std::memcmp(a.viewport, b.viewport, sizeof a.viewport) != 0) ||
      (a.scissor_valid && std::memcmp(a.scissor, b.scissor, sizeof a.scissor) != 0)) { ++g_pbreak[8]; return; }
  ++g_pbreak[9];
}
// Position matrix rows of vertex v of p (3x4, row-major like XF).
const float (*particle_mtx(const DrawPlan& p, const float* v, std::uint32_t* word))[4] {
  if (p.pipeline.shader.has_pos_mtx_idx == 0u) {
    if (word != nullptr)
      std::memcpy(word, v + 3, 4);
    return p.constants.posnormalmatrix;
  }
  std::uint32_t row = 0;
  std::memcpy(&row, v + 3, 4);
  if (word != nullptr)
    *word = row;
  return row <= 61u ? &p.constants.transformmatrices[row] : nullptr;
}
bool invert_3x4(const float (*m)[4], float (*out)[4]) {
  const double a = m[0][0], b = m[0][1], c = m[0][2], d = m[1][0], e = m[1][1], f = m[1][2], g = m[2][0],
               h = m[2][1], i = m[2][2];
  const double A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
  const double det = a * A + b * B + c * C;
  if (!(std::fabs(det) > 1e-12))
    return false;
  const double r = 1.0 / det;
  const double inv[3][3] = {{A * r, -(b * i - c * h) * r, (b * f - c * e) * r},
                            {B * r, (a * i - c * g) * r, -(a * f - c * d) * r},
                            {C * r, -(a * h - b * g) * r, (a * e - b * d) * r}};
  for (int row = 0; row < 3; ++row) {
    for (int col = 0; col < 3; ++col)
      out[row][col] = float(inv[row][col]);
    out[row][3] = float(-(inv[row][0] * m[0][3] + inv[row][1] * m[1][3] + inv[row][2] * m[2][3]));
  }
  return true;
}
}  // namespace

// SH_PART_STATS=1: what the small draws are (partstats.txt). Per frame with 1000+ small draws
// (<=32 vertices): how many land on screen, their size in pixels, alpha, and by texture/blend.
namespace {
const bool g_pstat_on = std::getenv("SH_PART_STATS") != nullptr;
struct PStatKey {
  std::uint32_t tex, wh, fmt, vc, blend;
  bool operator==(const PStatKey& o) const {
    return tex == o.tex && wh == o.wh && fmt == o.fmt && vc == o.vc && blend == o.blend;
  }
};
struct PStatKeyHash {
  std::size_t operator()(const PStatKey& k) const {
    return std::size_t(k.tex * 2654435761u ^ k.wh * 40503u ^ k.fmt ^ k.vc << 24 ^ k.blend << 8);
  }
};
struct PStatVal {
  std::uint32_t n = 0, on = 0, sub = 0, a0 = 0, safe = 0;
  double area = 0, amax = 0, zsum = 0;
};
std::unordered_map<PStatKey, PStatVal, PStatKeyHash> g_pstat;
std::uint32_t g_pstat_n = 0, g_pstat_on_n = 0, g_pstat_off = 0, g_pstat_behind = 0, g_pstat_sub = 0,
              g_pstat_a0 = 0, g_pstat_safe = 0, g_pstat_rows = 0;
double g_pstat_area = 0;
std::uint64_t g_pstat_rowmask[2] = {};
char g_pstat_m[256] = "";
void pstat_draw(const DrawPlan& p) {
  if (!p.ok || p.ui_2d || p.vertex_count == 0u || p.vertex_count > 32u ||
      p.vertices.size() != std::size_t(p.vertex_count) * kVertexFloats)
    return;
  ++g_pstat_n;
  const bool safe = particle_safe(p);
  if (g_pstat_m[0] == 0 && p.tex_address == 0x01071920u) {  // first canyon rock draw's matrix and vertex 0 (frame log)
    const float(*m0)[4] = particle_mtx(p, p.vertices.data(), nullptr);
    if (m0 != nullptr)
      std::snprintf(g_pstat_m, sizeof g_pstat_m, "mtx [%.3f %.3f %.3f %.1f | %.3f %.3f %.3f %.1f | %.3f %.3f %.3f %.1f] v0 %.1f %.1f %.1f a %.3f",
                    m0[0][0], m0[0][1], m0[0][2], m0[0][3], m0[1][0], m0[1][1], m0[1][2], m0[1][3], m0[2][0], m0[2][1], m0[2][2], m0[2][3],
                    p.vertices[0], p.vertices[1], p.vertices[2], p.vertices[7]);
  }
  const auto& pr = p.constants.projection;
  float x0 = 1e30f, y0 = 1e30f, x1 = -1e30f, y1 = -1e30f, amax = 0, zs = 0;
  int behind = 0;
  for (std::uint32_t v = 0; v < p.vertex_count; ++v) {
    const float* in = p.vertices.data() + std::size_t(v) * kVertexFloats;
    std::uint32_t row = 0;
    const float(*m)[4] = particle_mtx(p, in, &row);
    if (m == nullptr)
      return;
    if (p.pipeline.shader.has_pos_mtx_idx != 0u && row < 128u)
      g_pstat_rowmask[row >> 6] |= 1ull << (row & 63u);
    float e[3];
    for (int r = 0; r < 3; ++r)
      e[r] = m[r][0] * in[0] + m[r][1] * in[1] + m[r][2] * in[2] + m[r][3];
    float c[4];
    for (int r = 0; r < 4; ++r)
      c[r] = pr[r][0] * e[0] + pr[r][1] * e[1] + pr[r][2] * e[2] + pr[r][3];
    zs += e[2];
    if (c[3] <= 1e-6f) {
      ++behind;
      continue;
    }
    const float nx = c[0] / c[3], ny = c[1] / c[3];
    x0 = std::min(x0, nx); x1 = std::max(x1, nx);
    y0 = std::min(y0, ny); y1 = std::max(y1, ny);
    amax = std::max(amax, in[kVertexColor0Offset / 4 + 3]);
  }
  // Alpha the channel feeds the TEV: vertex colour or material register.
  const LightChanKey& ach = p.pipeline.shader.litchan[2];
  const float alpha = ach.matsource != 0u ? amax : float(p.constants.materials[2][3]) / 255.f;
  const bool on = behind < int(p.vertex_count) && x1 >= -1.f && x0 <= 1.f && y1 >= -1.f && y0 <= 1.f;
  double area = 0;
  if (on) {
    const double w = (std::min(x1, 1.f) - std::max(x0, -1.f)) * 320.0;
    const double h = (std::min(y1, 1.f) - std::max(y0, -1.f)) * 240.0;
    area = w * h;
  }
  const bool sub = on && area < 1.0;
  const bool a0 = alpha <= 2.f / 255.f;
  g_pstat_on_n += on;
  g_pstat_off += !on && behind < int(p.vertex_count);
  g_pstat_behind += behind == int(p.vertex_count);
  g_pstat_sub += sub;
  g_pstat_a0 += a0;
  g_pstat_safe += safe;
  g_pstat_area += area;
  const PipelineKey& pk = p.pipeline;
  PStatKey k{p.tex_address, p.tex_width << 16 | p.tex_height, p.tex_format, p.vertex_count,
             std::uint32_t(pk.blend_enable) | pk.src_factor << 1 | pk.dst_factor << 4 | pk.depth_update << 7 |
                 pk.depth_test << 8 | ach.matsource << 9};
  PStatVal& s = g_pstat[k];
  ++s.n; s.on += on; s.sub += sub; s.a0 += a0; s.safe += safe; s.area += area;
  s.amax = std::max<double>(s.amax, alpha);
  s.zsum += zs / float(p.vertex_count);
}
void pstat_frame() {
  static std::uint32_t s_frame = 0, s_big = 0;
  ++s_frame;
  if (g_pstat_n >= 1000u && (s_big++ % 6u) == 0u) {
    if (FILE* f = std::fopen("partstats.txt", "a")) {
      const int rows = std::popcount(g_pstat_rowmask[0]) + std::popcount(g_pstat_rowmask[1]);
      std::fprintf(f, "frame %u: %u small, en pantalla %u (subpixel %u, area %.0f px), fuera %u, detras %u, alfa0 %u, seguras %u, filas mtx %d\n",
                   s_frame, g_pstat_n, g_pstat_on_n, g_pstat_sub, g_pstat_area, g_pstat_off, g_pstat_behind,
                   g_pstat_a0, g_pstat_safe, rows);
      std::fprintf(f, "  %s\n", g_pstat_m);
      std::fprintf(f, "  cortes: tex %u modo %u pipeline %u texturas %u pixel %u proy %u texmtx %u material %u vp %u no-apta %u\n",
                   g_pbreak[0], g_pbreak[1], g_pbreak[2], g_pbreak[3], g_pbreak[4], g_pbreak[5], g_pbreak[6], g_pbreak[7], g_pbreak[8], g_pbreak[9]);
      std::vector<std::pair<PStatKey, PStatVal>> v(g_pstat.begin(), g_pstat.end());
      std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second.n > b.second.n; });
      for (std::size_t i = 0; i < v.size() && i < 6u; ++i) {
        const auto& [k, s] = v[i];
        std::fprintf(f, "  tex %08X %ux%u fmt %u vc %u blend %03X: %u (pant %u sub %u area %.0f alfa0 %u alfamax %.3f z %.0f seguras %u)\n",
                     k.tex, k.wh >> 16, k.wh & 0xFFFFu, k.fmt, k.vc, k.blend, s.n, s.on, s.sub, s.area, s.a0,
                     s.amax, s.zsum / s.n, s.safe);
      }
      std::fclose(f);
    }
  }
  g_pstat.clear();
  g_pstat_n = g_pstat_on_n = g_pstat_off = g_pstat_behind = g_pstat_sub = g_pstat_a0 = g_pstat_safe = 0;
  g_pstat_area = 0;
  g_pstat_rowmask[0] = g_pstat_rowmask[1] = 0;
  std::memset(g_pbreak, 0, sizeof g_pbreak);
  g_pstat_m[0] = 0;
}
}  // namespace

void GxCoreSink::flush_merge() {
  if (!merge_held_)
    return;
  merge_held_ = false;
  merge_tiny_ = false;
  if (plan_observer_ != nullptr)
    plan_observer_(merge_, plan_observer_user_);
  merge_.vertices.clear();
  merge_.indices.clear();
}

void GxCoreSink::on_consumed_draw(const ar::ConsumedDraw& draw,
                                  unsigned long long, void* user) {
  auto* self = static_cast<GxCoreSink*>(user);
  ++g_total_draws;
  g_total_vertices += draw.vertex_count;
  if (self->plan_observer_ == nullptr)
    return;
  static const bool s_no_draw = std::getenv("SH_NO_DRAW") != nullptr;  // perf experiment
  if (s_no_draw)
    return;
  DrawPlan& plan = self->scratch_;
  const std::uint64_t prof_t0 = g_prof_on ? prof_now() : 0;
  if (g_prof_on)
    prof_draw_inputs(draw);
  self->pending_state_.build_draw_plan_into(plan, draw, self->counters_, &self->cached_attrs_);
  if (g_pstat_on)
    pstat_draw(plan);
  if (g_prof_on)
    prof_add(1, prof_now() - prof_t0);
  struct ProfDraw {
    std::uint64_t t0;
    ~ProfDraw() {
      if (g_prof_on)
        prof_add(0, prof_now() - t0);
    }
  } prof_draw{prof_t0};
  // Off by default: in story select consecutive strips almost always change constants (skinning
  // matrices), 6443 -> 6240 draws for +1.2 ms of compares. SH_MERGE=1 to try it.
  static const bool s_no_merge = std::getenv("SH_NO_MERGE") != nullptr;
  // SH_MERGE_STATS=1: what differs between consecutive plans (merge_stats.txt every 600 frames).
  static const bool s_mstats = std::getenv("SH_MERGE_STATS") != nullptr;
  if (s_mstats && plan.ok) {
    static DrawPlan s_prev;
    static bool s_have = false;
    static std::uint64_t n = 0, vs_eq = 0, ps_eq = 0, pipe_eq = 0, tex_eq = 0, all_eq = 0, pnm_eq = 0, xf_eq = 0;
    static std::uint64_t last_frame = 0, frames = 0;
    if (s_have) {
      ++n;
      const bool vs = std::memcmp(&s_prev.constants, &plan.constants, sizeof plan.constants) == 0;
      vs_eq += vs;
      pnm_eq += std::memcmp(s_prev.constants.posnormalmatrix, plan.constants.posnormalmatrix,
                            sizeof plan.constants.posnormalmatrix) == 0;
      xf_eq += std::memcmp(s_prev.constants.transformmatrices, plan.constants.transformmatrices,
                           sizeof plan.constants.transformmatrices) == 0;
      ps_eq += std::memcmp(&s_prev.pixel_constants, &plan.pixel_constants, sizeof plan.pixel_constants) == 0;
      pipe_eq += std::memcmp(&s_prev.pipeline, &plan.pipeline, sizeof plan.pipeline) == 0;
      tex_eq += std::memcmp(s_prev.textures, plan.textures, sizeof plan.textures) == 0 &&
                s_prev.tex_address == plan.tex_address;
      all_eq += same_plan_state(s_prev, plan);
    }
    s_prev.constants = plan.constants;
    s_prev.pixel_constants = plan.pixel_constants;
    s_prev.pipeline = plan.pipeline;
    std::memcpy(s_prev.textures, plan.textures, sizeof plan.textures);
    s_prev.tex_address = plan.tex_address;
    s_have = true;
    if (g_hud_frame != last_frame) {
      last_frame = g_hud_frame;
      if (++frames % 120 == 0 && n != 0) {
        if (FILE* f = std::fopen("merge_stats.txt", "a")) {
          std::fprintf(f, "draws %llu: vs %.1f%% (posnormal %.1f%%, xfmem %.1f%%) ps %.1f%% pipe %.1f%% tex %.1f%% todo %.1f%% (sizeof vs %zu ps %zu)",
                       (unsigned long long)n, 100.0 * vs_eq / n, 100.0 * pnm_eq / n, 100.0 * xf_eq / n,
                       100.0 * ps_eq / n, 100.0 * pipe_eq / n, 100.0 * tex_eq / n, 100.0 * all_eq / n,
                       sizeof plan.constants, sizeof plan.pixel_constants);
          std::fputc(10, f);
          std::fclose(f);
        }
        n = vs_eq = ps_eq = pipe_eq = tex_eq = all_eq = pnm_eq = xf_eq = 0;
      }
    }
  }
  const bool mergeable = !s_no_merge && plan.ok && plan.opt_role == kOptNone && plan.sub_pass == 0u &&
                         t_title_art == 0 && !(g_hide_ui_2d && plan.ui_2d) && (plan.ui_2d || !g_interp_no_merge_3d) &&
                         plan.vertices.size() == std::size_t(plan.vertex_count) * kVertexFloats;
  if (mergeable && self->merge_held_ && !self->held_title_ && self->held_sub_.empty() &&
      self->merge_.vertex_count + plan.vertex_count <= 0xFFFEu && same_plan_state(self->merge_, plan)) {
    const std::uint32_t base = self->merge_.vertex_count;
    self->merge_.vertices.insert(self->merge_.vertices.end(), plan.vertices.begin(), plan.vertices.end());
    const std::size_t i0 = self->merge_.indices.size();
    self->merge_.indices.resize(i0 + plan.indices.size());
    for (std::size_t i = 0; i < plan.indices.size(); ++i)
      self->merge_.indices[i0 + i] = static_cast<std::uint16_t>(plan.indices[i] + base);
    self->merge_.vertex_count += plan.vertex_count;
    ++g_merged_draws;
    t_plan_vertex_pool.swap(plan.vertices);
    t_plan_index_pool.swap(plan.indices);
    return;
  }
  // SH_NO_PARTICLE_MERGE=1: particle runs drawn one draw each (as before 2026-12-16).
  static const bool s_no_pmerge = std::getenv("SH_NO_PARTICLE_MERGE") != nullptr;
  const bool tiny = !s_no_merge && !s_no_pmerge && t_title_art == 0 && particle_safe(plan);
  if (tiny && self->merge_held_ && self->merge_tiny_ && !self->held_title_ && self->held_sub_.empty() &&
      self->merge_.vertex_count + plan.vertex_count <= 0xFFFEu && particle_same(self->merge_, plan)) {
    const std::size_t v0 = self->merge_.vertices.size();
    self->merge_.vertices.insert(self->merge_.vertices.end(), plan.vertices.begin(), plan.vertices.end());
    float* out = self->merge_.vertices.data() + v0;
    const float(*inv)[4] = self->merge_inv_;
    const bool lit = particle_lit(plan);
    bool ok = true, moved = false;
    for (std::uint32_t k = 0; k < plan.vertex_count; ++k, out += kVertexFloats) {
      const float(*m)[4] = particle_mtx(plan, out, nullptr);
      if (m == nullptr) {
        ok = false;
        break;
      }
      // The run's own matrix (Bullet Station canyon: every piece on the camera matrix): the vertices
      // as they are. Through inverse(M0) * M0 they picked up rounding that differed with each frame's
      // camera, so the runs never matched the geometry cache or the previous frame (~5 MB uploaded a
      // game frame).
      if (std::memcmp(m, self->merge_m_, sizeof self->merge_m_) == 0) {
        std::memcpy(out + 3, &self->merge_row_, 4);
        continue;
      }
      if (lit) {  // normals would need the matrix change too
        ok = false;
        break;
      }
      moved = true;
      const float x = out[0], y = out[1], z = out[2];
      float w[3];
      for (int r = 0; r < 3; ++r)
        w[r] = m[r][0] * x + m[r][1] * y + m[r][2] * z + m[r][3];
      for (int r = 0; r < 3; ++r)
        out[r] = inv[r][0] * w[0] + inv[r][1] * w[1] + inv[r][2] * w[2] + inv[r][3];
      std::memcpy(out + 3, &self->merge_row_, 4);
    }
    if (ok) {
      const std::uint32_t base = self->merge_.vertex_count;
      const std::size_t i0 = self->merge_.indices.size();
      self->merge_.indices.resize(i0 + plan.indices.size());
      for (std::size_t i = 0; i < plan.indices.size(); ++i)
        self->merge_.indices[i0 + i] = static_cast<std::uint16_t>(plan.indices[i] + base);
      self->merge_.vertex_count += plan.vertex_count;
      self->merge_.particles = true;
      self->merge_.particles_mixed |= moved;
      ++g_merged_draws;
      ++g_particle_merged;
      t_plan_vertex_pool.swap(plan.vertices);
      t_plan_index_pool.swap(plan.indices);
      return;
    }
    self->merge_.vertices.resize(v0);
  }
  if (g_pstat_on && self->merge_held_ && self->merge_tiny_) {
    if (tiny)
      particle_break_reason(self->merge_, plan);
    else
      ++g_pbreak[9];  // a draw that cannot join (not a particle)
  }
  self->flush_merge();
  // Title screen characters keep the game's draw order (Sonic first, behind Knuckles).
  self->flush_held_title();
  if (plan.sub_pass != 0u && plan.ok) {
    self->held_sub_.push_back(std::move(plan));
    return;
  }
  self->flush_held_sub();
  if (g_hide_ui_2d && plan.ui_2d) {
    // PC options menu up in a stage: its opaque backdrop covers the game, and the frames read
    // back for that backdrop must not hold the pause box.
    t_plan_vertex_pool.swap(plan.vertices);
    t_plan_index_pool.swap(plan.indices);
    return;
  }
  if (plan.opt_role != kOptNone) {
    opt_emit(plan, self->plan_observer_, self->plan_observer_user_);
  } else if (mergeable || tiny) {
    // Held: the next draws may join it. plan gets the old (flushed, empty) merge buffers.
    std::swap(self->merge_, plan);
    self->merge_held_ = true;
    if (tiny) {
      const float(*m)[4] = particle_mtx(self->merge_, self->merge_.vertices.data(), &self->merge_row_);
      self->merge_tiny_ = m != nullptr && invert_3x4(m, self->merge_inv_);
      if (self->merge_tiny_)
        std::memcpy(self->merge_m_, m, sizeof self->merge_m_);
    }
  } else {
    self->plan_observer_(plan, self->plan_observer_user_);
  }
  t_plan_vertex_pool.swap(plan.vertices);
  t_plan_index_pool.swap(plan.indices);
}

void GxCoreSink::flush_held_title() {
  if (!held_title_)
    return;
  held_title_ = false;
  if (plan_observer_ != nullptr)
    plan_observer_(held_title_plan_, plan_observer_user_);
  held_title_plan_ = DrawPlan{};
}

namespace {
// Background band of a run of subtitle passes: one rectangle per line of the letter passes (their
// glyph quads cover the whole letter, accents and descenders included; the shadow pass is drawn
// offset), padded by about 4 sheet pixels, consecutive lines joined halfway. Drawn black (or
// translucent) with alpha blending, in the letters' own coordinates.
bool build_sub_band(const std::vector<DrawPlan>& held, DrawPlan& band) {
  struct Line {
    float x0, x1, y0, y1;
  };
  constexpr int kMaxLines = 16;
  Line lines[kMaxLines];
  int n = 0;
  const DrawPlan* tpl = nullptr;
  float quad_h = 0.f, ratio = 0.f;  // glyph quad height (NDC); NDC x per NDC y of a square
  static const bool s_log = std::getenv("SH_SUB_LOG") != nullptr;
  static int s_logged = 0;
  FILE* log = s_log && s_logged < 6 ? std::fopen("sublog.txt", "a") : nullptr;
  if (log != nullptr)
    std::fprintf(log, "run: %zu passes\n", held.size());
  // Each glyph is its own draw, placed by its own matrix and projection (the HUD mapping can
  // differ per draw): the lines are gathered in NDC.
  for (const DrawPlan& p : held) {
    if (p.sub_pass != 2u || p.vertex_count == 0u || p.vertices.size() < kVertexFloats)
      continue;
    if (tpl == nullptr)
      tpl = &p;
    const float* v = p.vertices.data();
    const std::size_t nv = p.vertices.size() / kVertexFloats;
    const bool idx = p.pipeline.shader.has_pos_mtx_idx != 0u;
    const float(*pr)[4] = p.constants.projection;
    for (std::size_t t = 0; t + 2u < p.indices.size(); t += 3u) {
      float x0 = 1e30f, x1 = -1e30f, y0 = 1e30f, y1 = -1e30f, vy0 = 1e30f, vy1 = -1e30f, vx0 = 1e30f,
            vx1 = -1e30f;
      bool ok = true;
      for (std::size_t k = 0; k < 3u && ok; ++k) {
        const std::size_t i = p.indices[t + k];
        ok = i < nv;
        if (!ok)
          break;
        const float* q = v + i * kVertexFloats;
        std::uint32_t row = 0;
        std::memcpy(&row, q + 3, sizeof row);
        ok = !idx || row <= 61u;
        if (!ok)
          break;
        const float(*m)[4] = idx ? &p.constants.transformmatrices[row] : p.constants.posnormalmatrix;
        float e[4];
        for (int r = 0; r < 3; ++r)
          e[r] = m[r][0] * q[0] + m[r][1] * q[1] + m[r][2] * q[2] + m[r][3];
        e[3] = 1.f;
        float c[4];
        for (int r = 0; r < 4; ++r)
          c[r] = pr[r][0] * e[0] + pr[r][1] * e[1] + pr[r][2] * e[2] + pr[r][3] * e[3];
        ok = std::fabs(c[3]) > 1e-6f;
        if (!ok)
          break;
        x0 = std::min(x0, c[0] / c[3]), x1 = std::max(x1, c[0] / c[3]);
        y0 = std::min(y0, c[1] / c[3]), y1 = std::max(y1, c[1] / c[3]);
        vy0 = std::min(vy0, e[1]), vy1 = std::max(vy1, e[1]);
        vx0 = std::min(vx0, e[0]), vx1 = std::max(vx1, e[0]);
      }
      if (!ok || x1 <= x0 || y1 <= y0)
        continue;
      if (log != nullptr)
        std::fprintf(log, " tri ndc x %.4f..%.4f y %.4f..%.4f view h %.3f idx%d\n", x0, x1, y0, y1, vy1 - vy0, int(idx));
      quad_h = std::max(quad_h, y1 - y0);
      // The letters' view space has square pixels: the glyph's NDC/view scales per axis give
      // the NDC width of a square on screen.
      if (ratio == 0.f && vx1 > vx0 && vy1 > vy0)
        ratio = ((x1 - x0) / (vx1 - vx0)) / ((y1 - y0) / (vy1 - vy0));
      int j = 0;
      while (j < n && !(y0 < lines[j].y1 && y1 > lines[j].y0))
        ++j;
      if (j == n) {
        if (n == kMaxLines)
          continue;
        lines[n++] = {x0, x1, y0, y1};
      } else {
        Line& l = lines[j];
        l.x0 = std::min(l.x0, x0), l.x1 = std::max(l.x1, x1);
        l.y0 = std::min(l.y0, y0), l.y1 = std::max(l.y1, y1);
      }
    }
  }
  if (log != nullptr) {
    std::fprintf(log, " lines %d\n", n);
    std::fclose(log);
    s_logged += n > 0;
  }
  if (tpl == nullptr || n == 0)
    return false;
  std::sort(lines, lines + n, [](const Line& a, const Line& b) { return a.y0 < b.y0; });
  // Margin: 0.4 of the capital height all round (a glyph quad spans the capital top to the
  // descender bottom: 21.5 sheet rows, capitals 18), below the descender line too.
  const float py = quad_h * (0.4f * 18.f / 21.5f);
  const float px = py * (ratio > 0.f ? ratio : 1.f);
  for (int i = 0; i < n; ++i)
    lines[i].x0 -= px, lines[i].x1 += px, lines[i].y0 -= py, lines[i].y1 += py;
  for (int i = 0; i + 1 < n; ++i)
    if (lines[i + 1].y0 - lines[i].y1 < lines[i].y1 - lines[i].y0) {
      const float mid = 0.5f * (lines[i].y1 + lines[i + 1].y0);
      lines[i].y1 = lines[i + 1].y0 = mid;
    }
  // Each subtitle line can come in its own run: a band next to one drawn before in this frame
  // starts where that one ends (touching, no overlap: translucent bands would darken there).
  static std::uint32_t s_frame = ~0u;
  static std::vector<Line> s_prev;
  if (s_frame != g_hud_frame)
    s_frame = g_hud_frame, s_prev.clear();
  for (int i = 0; i < n; ++i) {
    Line& l = lines[i];
    const float h = l.y1 - l.y0;
    for (const Line& q : s_prev) {
      if (l.x1 <= q.x0 || l.x0 >= q.x1)
        continue;
      if (l.y0 + l.y1 < q.y0 + q.y1) {  // below that band (or overlapping it from below)
        if (q.y0 - l.y1 < h)
          l.y1 = q.y0;
      } else if (l.y0 - q.y1 < h) {
        l.y0 = q.y1;
      }
    }
    if (l.y1 > l.y0)
      s_prev.push_back(l);
  }
  band = *tpl;
  band.sub_pass = 0u;
  band.flat_text = true;  // screen-space band: never blended by frame interpolation
  // Untextured: the band must not resolve (and cache) the glyph sheet with the letters' palette.
  band.has_texture = false, band.tex_data = nullptr, band.tex_available = 0u;
  band.has_tlut = false, band.tlut_data = nullptr, band.tlut_available = 0u;
  band.texmap_mask = 0u;
  band.pipeline.shader.textured = 0u;
  band.vertices.resize(std::size_t(n) * 4u * kVertexFloats);
  band.indices.clear();
  // The band is in NDC already: identity position matrix and projection (depth: the first
  // letter's).
  float src[kVertexFloats];
  std::memcpy(src, tpl->vertices.data(), sizeof src);
  {
    const bool idx = tpl->pipeline.shader.has_pos_mtx_idx != 0u;
    std::uint32_t row = 0;
    std::memcpy(&row, src + 3, sizeof row);
    if (idx && row > 61u)
      return false;
    float(*m)[4] = idx ? &band.constants.transformmatrices[row] : band.constants.posnormalmatrix;
    float e[4] = {0.f, 0.f, 0.f, 1.f};
    for (int r = 0; r < 3; ++r)
      e[r] = m[r][0] * src[0] + m[r][1] * src[1] + m[r][2] * src[2] + m[r][3];
    const float(*pr)[4] = tpl->constants.projection;
    const float cz = pr[2][0] * e[0] + pr[2][1] * e[1] + pr[2][2] * e[2] + pr[2][3];
    const float cw = pr[3][0] * e[0] + pr[3][1] * e[1] + pr[3][2] * e[2] + pr[3][3];
    src[2] = std::fabs(cw) > 1e-6f ? cz / cw : cz;
    for (int r = 0; r < 3; ++r)
      for (int c = 0; c < 4; ++c)
        m[r][c] = r == c ? 1.f : 0.f;
    for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c)
        band.constants.projection[r][c] = r == c ? 1.f : 0.f;
  }
  for (int i = 0; i < n; ++i) {
    const float xs[4] = {lines[i].x0, lines[i].x1, lines[i].x1, lines[i].x0};
    const float ys[4] = {lines[i].y0, lines[i].y0, lines[i].y1, lines[i].y1};
    for (int c = 0; c < 4; ++c) {
      float* o = &band.vertices[(std::size_t(i) * 4u + std::size_t(c)) * kVertexFloats];
      std::memcpy(o, src, sizeof(float) * kVertexFloats);
      o[0] = xs[c], o[1] = ys[c];
    }
    const std::uint16_t b = static_cast<std::uint16_t>(i * 4);
    for (const std::uint16_t k : {0, 1, 2, 0, 2, 3})
      band.indices.push_back(static_cast<std::uint16_t>(b + k));
  }
  band.vertex_count = static_cast<std::uint32_t>(n) * 4u;
  ShaderKey& key = band.pipeline.shader;
  TevStageKey& ts = key.tev_stages[0];
  ts = TevStageKey{};
  ts.cc_a = ts.cc_b = ts.cc_c = ts.cc_d = 15u;  // black
  ts.ac_a = ts.ac_b = ts.ac_c = 7u, ts.ac_d = 6u;  // konst alpha
  ts.cc_clamp = ts.ac_clamp = 1u;
  ts.ksel_ka = g_subtitle_bg >= 2 ? 0u : 3u;  // 1 or 5/8
  for (std::uint8_t i = 0; i < 4u; ++i)
    ts.ras_swap[i] = ts.tex_swap[i] = i;
  key.num_tev_stages = 1u;
  key.num_ind_stages = 0u;
  PipelineKey& pipe = band.pipeline;
  pipe.cull_mode = 0u;
  pipe.blend_enable = 1u, pipe.blend_subtract = 0u;
  pipe.src_factor = 4u, pipe.dst_factor = 5u;  // src alpha, 1 - src alpha
  pipe.color_update = 1u;
  // The band never touches depth: written at the first letter's depth it could hide letters
  // a line draws at a different depth (Omega's lines in Team Dark's opening).
  pipe.depth_test = 0u, pipe.depth_update = 0u;
  return true;
}
// Subtitle size (option < 100%): every pass of the run is scaled in NDC about the screen's centre
// column and the top of the frame's first subtitle line (the game places that line at a fixed
// height: lines below it, and their spacing, shrink towards it). Each glyph has its own
// projection: ndc' = a + s (ndc - a) is folded into its x / y rows (clip x' = s x + (1 - s) a w).
void scale_sub_run(std::vector<DrawPlan>& held) {
  static std::uint32_t s_frame = ~0u;
  static bool s_have = false;
  static float s_top = 0.f;
  if (s_frame != g_hud_frame)
    s_frame = g_hud_frame, s_have = false;
  for (const std::uint8_t pass : {std::uint8_t{2u}, std::uint8_t{1u}}) {
    for (const DrawPlan& p : held) {
      if (s_have)
        break;
      if (p.sub_pass != pass || p.vertices.size() < kVertexFloats)
        continue;
      const bool idx = p.pipeline.shader.has_pos_mtx_idx != 0u;
      const float(*pr)[4] = p.constants.projection;
      float top = -1e30f;
      for (std::size_t i = 0; i + kVertexFloats <= p.vertices.size(); i += kVertexFloats) {
        const float* q = &p.vertices[i];
        std::uint32_t row = 0;
        std::memcpy(&row, q + 3, sizeof row);
        if (idx && row > 61u)
          continue;
        const float(*m)[4] = idx ? &p.constants.transformmatrices[row] : p.constants.posnormalmatrix;
        float e[4] = {0.f, 0.f, 0.f, 1.f};
        for (int r = 0; r < 3; ++r)
          e[r] = m[r][0] * q[0] + m[r][1] * q[1] + m[r][2] * q[2] + m[r][3];
        const float cy = pr[1][0] * e[0] + pr[1][1] * e[1] + pr[1][2] * e[2] + pr[1][3];
        const float cw = pr[3][0] * e[0] + pr[3][1] * e[1] + pr[3][2] * e[2] + pr[3][3];
        if (std::fabs(cw) > 1e-6f)
          top = std::max(top, cy / cw);
      }
      if (top > -1e29f)
        s_top = top, s_have = true;
    }
  }
  if (!s_have)
    return;
  const float s = std::clamp(g_subtitle_scale, 0.25f, 1.f), ax = 0.f, ay = s_top;
  for (DrawPlan& p : held) {
    float(*pr)[4] = p.constants.projection;
    for (int c = 0; c < 4; ++c) {
      pr[0][c] = s * pr[0][c] + (1.f - s) * ax * pr[3][c];
      pr[1][c] = s * pr[1][c] + (1.f - s) * ay * pr[3][c];
    }
  }
}
}  // namespace

void GxCoreSink::flush_held_sub() {
  if (held_sub_.empty())
    return;
  if (plan_observer_ != nullptr) {
    if (g_subtitle_scale < 0.999f)
      scale_sub_run(held_sub_);
    DrawPlan band;
    if (g_subtitle_bg > 0 && build_sub_band(held_sub_, band))
      plan_observer_(band, plan_observer_user_);
    for (const DrawPlan& p : held_sub_)
      plan_observer_(p, plan_observer_user_);
  }
  held_sub_.clear();
}

bool GxCoreSink::submit_packet(const ar::RenderPacket& packet) {
  if (packet.kind == ar::RenderPacketKind::State) {
    live_state_.apply(packet.state);
    live_dirty_ = true;
    // A BP 0x52 with no copy observer (headless Mode A) is a stubbed copy;
    // when an observer is registered the copy is performed (counted below on
    // its resolved CopyDestination packet, which carries the real params).
    if (packet.state.kind == ar::RenderStateKind::BpReg &&
        packet.state.index == 0x52u && copy_observer_ == nullptr)
      ++counters_.efb_copy_ignored;
  }
  // EFB copy: the resolved CopyDestination carries the copy params. Flush the
  // pending draw FIRST (its geometry must be in the pass the copy resolves),
  // then perform the copy at its true stream position.
  if (packet.kind == ar::RenderPacketKind::Resource &&
      packet.resource.kind == ar::RenderResourceKind::CopyDestination &&
      copy_observer_ != nullptr) {
    consumer_.flush_assembly();
    flush_merge();
    flush_held_title();  // its geometry belongs before the copy too
    flush_held_sub();
    const ar::RenderResourcePacket& r = packet.resource;
    // BP 0x4F clear R/A, 0x50 clear B/G, 0x51 clear Z (GXSetCopyClear encoding).
    const std::uint32_t c0 = live_state_.bp(0x4Fu);
    const std::uint32_t c1 = live_state_.bp(0x50u);
    const std::uint32_t cz = live_state_.bp(0x51u);
    // Clear write masks (Dolphin BPStructs ClearScreen): cmode0 bits 3/4,
    // zmode bit 4. Default enabled when the trace never wrote the reg
    // (GXInit leaves color/alpha/z update on).
    const bool cmode0_seen = live_state_.bp_valid(0x41u);
    const bool zmode_seen = live_state_.bp_valid(0x40u);
    const std::uint32_t cmode0 = live_state_.bp(0x41u);
    const std::uint32_t zmode = live_state_.bp(0x40u);
    const bool efb_alpha = efb_has_alpha(live_state_.bp_valid(0x43u), live_state_.bp(0x43u));
    const EfbCopyCommand cmd{
        .dest_address = r.address,
        .byte_size = r.size,
        .format = r.format,
        .src_x = r.copy_src_x,
        .src_y = r.copy_src_y,
        .width = r.width,
        .height = r.height,
        .clear = r.copy_clear != 0u,
        .clear_r = (c0 >> 0u) & 0xFFu,
        .clear_g = (c1 >> 8u) & 0xFFu,
        .clear_b = (c1 >> 0u) & 0xFFu,
        // EFB without alpha: a clear writes alpha 1 (Dolphin ClearEFB), the value copies and DSTALPHA see.
        .clear_a = efb_alpha ? (c0 >> 8u) & 0xFFu : 0xFFu,
        .clear_z = cz & 0xFFFFFFu,
        .color_update = !cmode0_seen || ((cmode0 >> 3u) & 1u) != 0u,
        .alpha_update = !efb_alpha || !cmode0_seen || ((cmode0 >> 4u) & 1u) != 0u,
        .depth_update = !zmode_seen || ((zmode >> 4u) & 1u) != 0u,
    };
    copy_observer_(cmd, copy_observer_user_);
    if (r.format == 0xFu) {
      ++counters_.efb_display_copies;
    } else {
      ++counters_.efb_copies;
      // The frontend folds PE_CONTROL Z24 into the format's GXTexFmt Z bit.
      if ((r.format & 0x10u) != 0u)
        ++counters_.efb_copy_depth;
    }
  }
  // Forward first: a Draw packet makes the PREVIOUS draw span-complete and
  // fires the observer, which must see the state that was current at that
  // previous draw (pending_state_), not this packet's.
  const bool ok = consumer_.submit_packet(packet);
  if (packet.kind == ar::RenderPacketKind::Draw && live_dirty_) {
    pending_state_ = live_state_;
    live_dirty_ = false;
  }
  return ok;
}

void GxCoreSink::flush_frame() {
  consumer_.flush_assembly();
  flush_merge();
  flush_held_sub();
  ++g_hud_frame;
  if (g_prof_on)
    prof_frame();
  g_prof_spans.clear();
  if (g_pstat_on)
    pstat_frame();
}

} // namespace gxruntime::gxcore
