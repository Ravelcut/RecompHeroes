// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// gxcore consumer side: accumulates the normalized packet stream's
// register state (BP regs, CP VCD/VAT) and turns each span-complete
// ConsumedDraw into a DrawPlan — decoded vertices (Dolphin VertexLoader
// semantics), topology indices, packed uniforms, pipeline key. Headless: the
// GPU submission layer lives in the fork (lib/gfx/gxcore_draw.*).

#include <atomic>
#include "gxruntime/gxcore/shader.hpp"

#include "gxruntime/aurora_recomp/render_sink.hpp"

#include <cstdint>
#include <memory>
#include <vector>

namespace gxruntime::gxcore {

// Widescreen: horizontal scale applied to perspective projections whose viewport is at
// least g_perspective_min_width EFB pixels wide (1 = untouched, 0.75 = 4:3 -> 16:9).
extern float g_perspective_x_scale;
extern float g_perspective_min_width;
// Perspective, full-width, z-writing draws seen so far (3D world content).
extern std::uint32_t g_world_draw_count;
// New 512x512 RGBA8 texture uploads (each FMV frame is one); the runtime pillarboxes videos.
extern std::uint32_t g_movie_draw_count;
// Movie frames (runtime movie_player.cpp): draws of the guest texture at `address` (MEM1, any mirror)
// show this RGBA8 image instead, w x h of any size (the guest texture's coordinates map onto it whole):
// no guest copy, hash or decode. gen changes with each new frame. address 0: none.
struct MovieFrame {
  std::uint32_t address = 0, w = 0, h = 0;
  std::uint64_t gen = 0;
  std::shared_ptr<const std::vector<std::uint8_t>> rgba;
};
void set_movie_frame(const MovieFrame& frame);
MovieFrame movie_frame();
extern std::uint32_t g_still_draw_count;  // full-screen 1024x512 C8 stills ("Try another story!")
extern std::uint32_t g_logo_draw_count;   // full-screen 640x480 stills (boot logos): always 4:3
// Running totals of consumed draws / vertices (render thread writes; readers sample).
extern std::uint64_t g_total_draws;
extern std::uint64_t g_total_vertices;
// SH_DECODE_PROF=1: render-thread time per slot (0 consumed draw, 1 plan build, 2 submit, 3 frame),
// averaged per frame into decodeprof.txt every 120 frames.
extern bool g_prof_on;
void prof_add(unsigned slot, std::uint64_t ns);
std::uint64_t prof_now();
// "Model shine": false removes the env-map reflection of the playable characters' draws (tagged
// by the runtime in XF 0x104F); everything else keeps it.
extern bool g_texgen_normal_source;
// Subtitle background: 0 none (the game), 1 translucent, 2 black. The font sheet's shadow pass
// darkens its whole glyph boxes, a band behind the text.
extern int g_subtitle_bg;
// Subtitle size (0.25..1, 1 = the game): the subtitle passes are scaled in NDC (gxcore.cpp).
extern float g_subtitle_scale;
extern bool g_hud_widescreen;
// A stage is loaded (its loading screen included), whatever the HUD setting.
extern bool g_stage_active;
// Goal / results screen: every HUD draw keeps the plain 4:3 layout (uniform scale, centred).
extern bool g_hud_force_4x3;
// Active 2P split-screen stage (MODESWITCH +0x1E set): prompts differentiate P1 (top) vs P2 (bottom).
extern bool g_split_screen;
// PC options menu open in a stage: the game's 2D draws (pause box, HUD) are dropped, so the
// frame the menu reads back for its blurred backdrop shows only the scene (set by the runtime).
extern bool g_hide_ui_2d;
// Frame interpolation on (> 60 FPS, set by the backend each frame): 3D draws are not merged. It
// pairs every draw with the same draw of the previous game frame; a merge that groups pieces
// differently from one frame to the next (animated models) left them unpaired, drawn unblended
// beside blended neighbours: cracks between pieces and one-frame flicker.
extern bool g_interp_no_merge_3d;
// Two draws that can be drawn as one (same state and constants, vertices concatenated, indices
// rebased): the interpolation merges after pairing (aurora_interp.cpp).
struct DrawPlan;
bool plans_mergeable(const DrawPlan& a, const DrawPlan& b);
// The state part of plans_mergeable alone (pipeline, textures, constants, viewport, scissor): an
// equivalence (bitwise), so a run of plans each the same as the one before is the same as its first.
bool plans_same_state(const DrawPlan& a, const DrawPlan& b);
// Smooth (4x edge-directed upscale) the low-resolution textures of 2D/HUD draws.
extern bool g_ui_smooth;
extern int g_ui_filter;
// Presented frame counter (incremented by GxCoreSink::flush_frame).
extern std::uint32_t g_hud_frame;
// Texture watch: a draw whose texel hash equals g_watch_hash[i] stores g_hud_frame in
// g_watch_seen[i] (screen detection, e.g. the game's Options menu).
inline constexpr unsigned kWatchMax = 8;
extern std::uint64_t g_watch_hash[kWatchMax];
extern std::uint32_t g_watch_seen[kWatchMax];
extern unsigned g_watch_count;
// Options screen PC hexagon (runtime options_hex.cpp): the game's 5 option hexagons are laid out
// 3+3 and a 6th one (PC options) is drawn with the game's own hexagon art plus our icon.
extern std::uint32_t g_opt_alive_frame;  // g_hud_frame when the options selection last ran
extern bool g_opt_pc_selected;           // cursor on the PC hexagon
extern unsigned g_opt_title_slot;        // the PC hexagon's title: plain (1) or HD (9) art
// slot 0: icon (RGBA8), slot 1: title shown while the PC hexagon is selected,
// slot 2: pause menu "Options" word, slot 3: pause menu box art one line taller.
// In-stage pause menu Options line (runtime pause_options.cpp): the game's box art and its
// Restart / Quit words are recognised by their texel addresses (physical) while the game's pause
// cursor runs; the box is drawn one line taller, "Options" in the Quit line, Quit one line lower.
struct PauseOpt {
  std::uint32_t frame = 0;          // g_hud_frame when the pause cursor last ran (0: never)
  std::uint32_t head = 0, quit = 0;  // texel addresses of the box art and of the Quit word
  std::uint32_t extra_rows = 0;      // texel rows the box art (slot 3) gained
  int sel = 0;                       // highlighted line: 0 Continue, 1 Restart, 2 Options, 3 Quit
};
extern PauseOpt g_pause_opt;
void set_opt_texture(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba);
// Same, the texture keeping its exact width (no rounding up to whole tiles: art that maps 1:1 on a
// game sprite of that width).
void set_opt_texture_exact(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba);
// Same with a mip chain (art drawn smaller than its size, e.g. an HD icon): trilinear.
void set_opt_texture_mipped(unsigned slot, std::uint32_t w, std::uint32_t h, const std::uint8_t* rgba);
// Texture filtering: smooth = always bilinear/trilinear (+anisotropy); false = game filters.
extern bool g_texture_smooth;
// Full-screen videos in 4:3 with side bars (else zoomed to fill a wider window).
extern bool g_movie_pillarbox;
extern bool g_menu_4x3;
extern unsigned g_texture_anisotropy;
// Texture substitution (e.g. controller button icons). Called once per newly decoded texture
// with its content hash and decoded RGBA8 level 0. Return true after filling out (RGBA8,
// out_w x out_h, any size: texture coordinates are normalized, so a larger replacement is
// simply sharper). Bump g_texture_replace_generation to drop cached decodes.
using TextureReplaceFn = bool (*)(std::uint64_t hash, std::uint8_t player, std::uint32_t width,
                                  std::uint32_t height, const std::uint8_t* rgba,
                                  std::vector<std::uint8_t>& out, std::uint32_t& out_w,
                                  std::uint32_t& out_h);
extern TextureReplaceFn g_texture_replace;
// Dialog glyph atlas the texture pack lacks (another language): pastes HD letters into its
// smoothed 4x version (lo = guest atlas RGBA, hd4x = 4x RGBA, edited in place). Set by the runtime.
using HdTextCellsFn = void (*)(const std::uint8_t* lo, std::uint32_t width, std::uint32_t height,
                               std::uint8_t* hd4x);
extern HdTextCellsFn g_hd_text_cells;
// HD font (game side): a 512x512 C8 text atlas redrawn at 4x. Called with hd4x == nullptr to
// ask whether this texture is a text atlas; then with the smoothed 4x image to paste into.
using HdFontAtlasFn = bool (*)(const std::uint8_t* lo, std::uint32_t width, std::uint32_t height,
                               std::uint8_t* hd4x);
extern HdFontAtlasFn g_hd_font_atlas;
// Per-cell signature of the HD atlas just drawn (22x22 cells of 24 texels, 0 = empty; nullptr when
// the last call drew none): the renderer keeps a few atlas textures and uploads only the cells that
// differ from what the one it rewrites holds.
using HdFontCellsFn = const std::uint64_t* (*)(std::uint32_t* count);
extern HdFontCellsFn g_hd_font_cells;
extern std::atomic_uint g_texture_replace_generation;
// Per-prompt cache identity, sampled by the renderer before texture lookup.
using PromptKeyFn = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint8_t);
extern PromptKeyFn g_prompt_key;
// Textures served by a texture pack (mods/), for the log / tests.
extern unsigned g_pack_texture_hits;
// Optional on-screen size factor for HUD draws using a texture (by content hash), e.g. to
// enlarge a replaced button icon around its centre. 1 = unchanged.
// shift_x moves it horizontally, in units of its own on-screen width.
using TextureDrawScaleFn = float (*)(std::uint64_t hash, std::uint8_t player, float* shift_x);
extern TextureDrawScaleFn g_texture_draw_scale;
// Per guest texture address and prompt player, recorded at decode time (render thread only).
void set_ui_draw_scale(std::uint32_t address, std::uint8_t player, float scale, float shift_x);
float ui_draw_scale(std::uint32_t address, std::uint8_t player, float* shift_x);

// Loud-counter taxonomy for everything the slice does not implement yet.
// Consumers print non-zero counters after a replay; a growing counter is the
// demand signal that schedules the S13-S16 module work.
struct GapCounters {
  unsigned long long draws_planned = 0;
  unsigned long long draws_skipped = 0;         // plan.ok == false
  unsigned long long cull_all_draws = 0;        // culled by state, not a gap
  unsigned long long missing_vcd = 0;           // draw before VCD/VAT seen
  unsigned long long vertex_decode_failures = 0;
  unsigned long long unsupported_texgen = 0;    // emboss/SRTG or >kMaxTexGens
  unsigned long long per_vertex_tex_mtx = 0;    // TEXMTXIDX attrs (stubbed)
  unsigned long long unresolved_tex_matrix = 0; // matrix rows never written
  unsigned long long normals_ignored = 0;       // decoded past, not lit (S15)
  unsigned long long lighting_ignored = 0;      // chanctrl wants lighting (S15)
  unsigned long long tlut_texture = 0;          // C4/C8/C14X2 binds (S13)
  unsigned long long alpha_compare_ignored = 0; // BP 0xF3 non-always, no TEV
  unsigned long long tev_stages_over = 0;        // numtevstages > kMaxTevStages
  unsigned long long tev_multi_texmap = 0;       // stage reads texmap != 0
  unsigned long long efb_copy_ignored = 0;      // BP 0x52 copies, no observer
  unsigned long long efb_copies = 0;            // EFB copies performed (S16)
  unsigned long long efb_copy_depth = 0;        // of which Z-source (PE Z24)
  unsigned long long efb_display_copies = 0;    // GXCopyDisp (clear-only, 0xF)
  unsigned long long fog_ignored = 0;           // fog enabled on a non-TEV draw
  unsigned long long indirect_ignored = 0;      // genMode ind stages (nonscope)
  unsigned long long logic_op_ignored = 0;      // cmode0 logic-op enable
};

// Cross-draw cached vertex attributes (Dolphin VertexLoaderManager::
// normal_cache / tangent_cache / binormal_cache): the RAW object-space N/B/T of
// the LAST vertex of the most recent draw that decoded that attribute. A later
// draw whose vertex format omits the attribute reuses this value (Dolphin's
// I_CACHED_NORMAL fallback). Persists across draws in stream order, so it lives
// in the sink (not a per-draw state snapshot). Seeded to zero, matching
// Dolphin's zero-initialized caches before any normal is decoded.
struct CachedVertexAttrs {
  float normal[3]{0.f, 0.f, 0.f};
  float tangent[3]{0.f, 0.f, 0.f};
  float binormal[3]{0.f, 0.f, 0.f};
};

// Register-state model rebuilt from RenderStatePacket stream. Only the
// registers the slice consumes are decoded; everything arrives raw so later
// modules extend decode without frontend changes.
class GxCoreState {
public:
  void reset();
  void apply(const gxruntime::aurora_recomp::RenderStatePacket& state);

  // Build the plan for one span-complete draw. `counters` collects gap
  // signals; the plan is self-contained (vertices/indices/uniforms copied).
  // `cached` (optional) carries the cross-draw N/B/T fallback: it is READ to
  // fill the uniform when this draw's format omits an attribute, and UPDATED
  // to this draw's last-vertex value when the format carries it (Dolphin
  // VertexLoaderManager normal_cache write on m_remaining==0). nullptr in unit
  // tests that don't exercise the fallback (fields stay zero, matching a fresh
  // cache).
  DrawPlan build_draw_plan(const gxruntime::aurora_recomp::ConsumedDraw& draw,
                           GapCounters& counters,
                           CachedVertexAttrs* cached = nullptr) const;
  // Same, into `plan` (reset first, vector capacity kept). Returns plan.ok.
  bool build_draw_plan_into(DrawPlan& plan,
                            const gxruntime::aurora_recomp::ConsumedDraw& draw,
                            GapCounters& counters,
                            CachedVertexAttrs* cached = nullptr) const;

  std::uint32_t bp(std::uint8_t reg) const { return bp_regs_[reg]; }
  bool bp_valid(std::uint8_t reg) const { return bp_valid_[reg]; }

private:
  std::uint32_t bp_regs_[256]{};
  bool bp_valid_[256]{};
  // TEV color registers (BP 0xE0-0xE7). Konst and tev-color writes alias the
  // same BP address, disambiguated only by the TevRegType bit; tracking them
  // separately at write time (not from the last bp_regs_ snapshot) keeps both.
  std::int32_t tev_color_[4][4]{};  // I_COLORS: [0] prev seed, [1..3] c0/c1/c2
  std::int32_t konst_color_[4][4]{}; // I_KCOLORS: K0-K3
  std::uint32_t vcd_lo_ = 0;
  std::uint32_t vcd_hi_ = 0;
  bool vcd_lo_valid_ = false;
  bool vcd_hi_valid_ = false;
  std::uint32_t vat_[8][3]{};
  std::uint8_t vat_valid_[8]{}; // bit per group
};

// AuroraRenderSink that owns a ConsumingAuroraRenderSink (streaming mode) and
// pairs every span-complete draw with the register state that was current at
// its Draw packet. The observer receives (plan-ready) ConsumedDraws; the
// register snapshot is taken when the Draw packet passes through — state
// packets that arrive later belong to the NEXT draw.
class GxCoreSink final : public gxruntime::aurora_recomp::AuroraRenderSink {
public:
  using PlanObserver = void (*)(const DrawPlan& plan, void* user);
  // Fires when a CopyDestination packet arrives, AFTER the pending draw is
  // flushed (its geometry is in the pass) — so a GPU observer can resolve the
  // EFB into a texture at the copy's stream position.
  using CopyObserver = void (*)(const EfbCopyCommand& cmd, void* user);

  GxCoreSink();

  void set_guest_resolver(const DolGuestAddressResolver* resolver) {
    consumer_.set_guest_resolver(resolver);
  }
  void set_plan_observer(PlanObserver observer, void* user) {
    plan_observer_ = observer;
    plan_observer_user_ = user;
  }
  void set_copy_observer(CopyObserver observer, void* user) {
    copy_observer_ = observer;
    copy_observer_user_ = user;
  }

  bool submit_packet(
      const gxruntime::aurora_recomp::RenderPacket& packet) override;
  // Frame boundary: plan the final pending draw of the frame.
  void flush_frame();

  const GapCounters& counters() const { return counters_; }
  GapCounters& counters() { return counters_; }
  const gxruntime::aurora_recomp::ConsumingAuroraRenderSink& consumer() const {
    return consumer_;
  }
  const char* failure_reason() const { return consumer_.failure_reason(); }

private:
  static void on_consumed_draw(
      const gxruntime::aurora_recomp::ConsumedDraw& draw,
      unsigned long long cumulative_draw, void* user);
  void flush_held_title();
  void flush_held_sub();
  // Consecutive plans with identical state (same pipeline, constants, textures, viewport,
  // scissor) merged into one: the game draws each strip as its own GXBegin (story select: 6400
  // draws/frame), and every plan costs a full submit on the render thread.
  void flush_merge();
  DrawPlan merge_{};
  bool merge_held_ = false;
  // Particle runs (gxcore.cpp, particle_safe): merge_ is a small unlit draw that later small draws
  // with another position matrix may join, their vertices moved into merge_'s first matrix space.
  bool merge_tiny_ = false;
  float merge_m_[3][4]{};         // that matrix (same matrix: vertices copied untouched)
  float merge_inv_[3][4]{};       // inverse of that matrix
  std::uint32_t merge_row_ = 0;   // its posmtx word (per-vertex index draws)

  // Subtitle passes held back until the run ends, to draw the background band under them first.
  std::vector<DrawPlan> held_sub_;
  // Title screen: left character art held back to draw after the right one (gxcore.cpp).
  bool held_title_ = false;
  DrawPlan held_title_plan_{};
  gxruntime::aurora_recomp::ConsumingAuroraRenderSink consumer_;
  GxCoreState live_state_;    // updated by every state packet
  GxCoreState pending_state_; // snapshot paired with the pending draw
  // live_state_ changed since pending_state_ was copied from it (the ~1.6 KB copy per draw is
  // skipped while consecutive draws share the register state: story select 6400 draws/frame).
  bool live_dirty_ = true;
  // Reused plan storage for on_consumed_draw (no zero-fill + move of a fresh DrawPlan per draw).
  DrawPlan scratch_{};
  CachedVertexAttrs cached_attrs_{}; // cross-draw N/B/T fallback (stream order)
  PlanObserver plan_observer_ = nullptr;
  void* plan_observer_user_ = nullptr;
  CopyObserver copy_observer_ = nullptr;
  void* copy_observer_user_ = nullptr;
  GapCounters counters_{};
};

} // namespace gxruntime::gxcore
