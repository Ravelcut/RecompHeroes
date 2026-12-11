// SPDX-License-Identifier: GPL-3.0-or-later
// Frame interpolation (more than 60 FPS without touching the game's 60 Hz logic).
//
// The game logic stays tied to its 60 Hz retrace. Instead of drawing each game frame once, the
// render thread records the frame's draws (gxcore DrawPlans) and EFB copies, pairs every draw with
// the same draw of the previous game frame, and presents extra frames in between: each paired
// draw's matrices (camera and object: modelview, normal, projection, texture and skinning
// matrices, light positions) are blended from the previous frame to the latest. The picture is
// one game frame behind (it shows the path from frame N-1 to N while N+1 is being made).
//
// Pairing: a key from the draw's textures, vertex/index counts and a sample of its object-space
// vertices (identical between frames for rigid models); draws sharing a key (rings, clones) pair
// with the previous draw nearest in view space. Unpaired draws, 2D/HUD draws and the special
// passes (subtitles, PC hexagon) are drawn as in the latest frame. Jumps (camera cuts, teleports)
// are drawn without blending.
#include "aurora_backend_private.h"

#include <aurora/aurora.h>
#include <aurora/gfx.h>

extern "C" unsigned long long aurora_thread_cycles();

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace aurora::gfx {
extern bool g_texHashHold;  // common.cpp: texel hashes of the previous present stay valid
void take_screen_stats(double long_ms, std::uint64_t* n, std::uint64_t* longer, double* mean, double* dev,
                       double* max) noexcept;  // common.cpp
extern thread_local std::int64_t g_ptraceShowNs;  // common.cpp (SH_PTRACE)
extern thread_local int g_ptraceKind;
// GeometryMark, geometry_mark, keep_geometry: gfx/common.hpp (via gx.hpp).
namespace gxcore {
struct Capture;
Capture* capture_new();
void capture_free(Capture* c);
void capture_begin(Capture* c);
void capture_end();
std::uint32_t capture_vs_offset(const Capture* c);
void capture_replay_reuse(const Capture* c, const gxruntime::gxcore::VertexShaderConstants* vs);
void capture_replay(const Capture* c, const gxruntime::gxcore::VertexShaderConstants* vs);
void capture_replay_verts(const Capture* c, const gxruntime::gxcore::VertexShaderConstants* vs, const float* verts,
                          std::size_t floats);
struct CaptureFlat;
CaptureFlat* capture_flat_new();
void capture_flat_clear(CaptureFlat* f);
std::uint32_t capture_flat_append(CaptureFlat* f, const Capture* c);
void capture_flat_replay(const CaptureFlat* f, std::uint32_t b, std::uint32_t e,
                         const gxruntime::gxcore::VertexShaderConstants* vs);
void capture_flat_replay_reuse(const CaptureFlat* f, std::uint32_t b, std::uint32_t e,
                               const gxruntime::gxcore::VertexShaderConstants* vs);
}  // namespace gxcore
}  // namespace aurora::gfx

namespace gx_aurora::interp {
namespace {

namespace gxc = gxruntime::gxcore;
using Clock = std::chrono::steady_clock;

// A draw's position matrix (3x4) and projection[3][3]: what pairing reads, copied out of the plan
// when recorded (record_plan, the plan still in cache).
struct Pose {
    float m[3][4];
    float p33;
};

struct Entry {
    bool copy = false;
    bool blend = false;  // eligible for blending (3D, regular pass)
    int prev = -1;       // paired draw of the previous frame
    // Unpaired, but a paired draw of this frame has the same matrices (level pieces whose vertex
    // count changes from frame to frame): that draw's partner, whose matrices it blends (#70).
    int mprev = -1;
    // Paired, but other pieces of its object (draws with the same latest matrices) paired with a
    // previous draw that fits better: position/normal and projection blend from that one instead,
    // so the object's pieces stay together in the in-between images (#70, pieces flying apart).
    int mfix = -1;
    // Paired, but turned over since (a blinking light flipped to hide it): only its translation
    // blends, its rotation is the latest one.
    bool rsnap = false;
    // Shares its partner with a twin drawn on the same matrices (see pair_frames): matrices blend,
    // vertices do not (the partner's are the twin's).
    bool share = false;
    std::uint64_t key = 0;
    // Read by pair_frames for every draw of two frames; kept ahead of the plan (4 KB) so they share
    // its first cache lines instead of each being a miss far into it.
    std::uint64_t mh = 0;    // mtx_hash of its constants (record_plan)
    // Fingerprints of its vertex samples, taken when recorded (vertices still in cache): fp16 of the
    // positions vert_dist samples (canonical: -0 and denormals as 0), fp48 of the words sample_pair
    // reads. 0: none.
    std::uint64_t fp16 = 0, fp48 = 0;
    Pose pose{};             // its position matrix rows and projection[3][3] (record_plan)
    gxc::DrawPlan plan;
    gxc::EfbCopyCommand cmd{};
    aurora::gfx::gxcore::Capture* cap = nullptr;  // its draw commands, for the in-between presents
    bool absorbed = false;  // drawn as part of an earlier draw (merged in draw_first)
    bool morph = false;     // skinned on the CPU: its vertices blend from its partner's (draw_first)
    bool vlerp = false;     // the first present drew blended vertices (draw_first)
    bool vsame = false;     // mezcla a las mismas constantes VS que la cabeza mezclada anterior (draw_first)
    int head = -1;          // first draw of its merged run (draw_first), -1 = not drawn yet
    // Precomputed once per game frame (CPU per frame, the picture unchanged):
    bool same_prev = false;  // plans_same_state with the draw recorded just before (record_plan, data still hot)
    bool smoved = false;     // sampled positions moved since its partner, same layout (pair_frames; for morphs)
    std::uint32_t bm = 0, fm = 0;  // blend_mask against blend_src / mfix (draw_first, heads)
};

// Texels copied when the frame was recorded (see snap_textures).
struct Snap {
    const void* src = nullptr;
    std::uint32_t len = 0;
    std::vector<std::uint8_t> bytes;
};

struct Frame {
    std::vector<Entry> e;  // capacity reused frame to frame (plans keep their vectors)
    std::size_t n = 0;
    std::vector<Snap> snaps;  // capacity reused too
    std::size_t ns = 0;
    Clock::time_point at{};
    bool valid = false;
    aurora::gfx::GeometryMark mark{};  // GPU bytes of its first present, kept by the later ones
    // Its first present went out (mark valid). Not mark.verts != 0: a frame whose geometry is all in
    // the cache (the pause screen) uploads no vertices, and its in-between presents were all skipped
    // (240 asked, 60 presents/s while paused, user 2026-12-08).
    bool first_ok = false;
    // Lo que redibujan los presents intermedios, en orden (draw_first): copias EFB y las cabezas dibujadas
    // de los grupos fusionados, sin los draws absorbidos.
    struct Again {
        std::uint32_t i;
        std::uint8_t kind;  // 0 copia EFB, 1 dibujada sin mezclar, 2 mezclada
        // SH_INTERP_FLAT: 1 = repetir de flat [fb, fe) sin leer la entrada (kind 1, o 2 con vsame);
        // 2 = mezclar desde la entrada (el resto).
        std::uint8_t how = 0;
        std::uint32_t fb = 0, fe = 0;
    };
    std::vector<Again> again;
    aurora::gfx::gxcore::CaptureFlat* flat = nullptr;
    bool first_blended = false;        // its first present used blended constants
    // Its in-between presents' blended draws and their morphed vertex bytes (the same for all of
    // them: worked out once by the first present, not by each from the scattered entries).
    std::uint64_t again_pushes = 0, again_morph = 0;
};

// Timeline (#70): each game frame is shown from a fixed time after its VI retrace (at), not from when
// it reached the renderer. That moment varies by a few ms with the game's and the renderer's work;
// timed by it, a frame interval was cut short or held and then jumped: the picture moved in uneven
// steps while the camera moved. A frame that arrives before its time waits as pending (g_pend).
Frame g_f[5];
Frame* g_rec = &g_f[0];   // being recorded (game frame N+2)
Frame* g_cur = &g_f[1];   // shown now (N), blended from g_prev
Frame* g_prev = &g_f[2];  // the one before (N-1): blend source
Frame* g_pend = nullptr;  // complete (N+1), waiting for its time
// Present thread only: taken from g_pend and paired with g_cur ahead of its time (pre_pair), in the
// slack between two presents; its promote is then only the rotation. A fifth frame lets the render
// thread hand over the next one meanwhile without waiting.
Frame* g_pre = nullptr;
Frame* g_spare = &g_f[3];
Frame* g_spare2 = &g_f[4];
Frame* take_spare() {
    Frame*& s = g_spare != nullptr ? g_spare : g_spare2;
    Frame* f = s;
    s = nullptr;
    return f;
}
void give_spare(Frame* f) { (g_spare == nullptr ? g_spare : g_spare2) = f; }
// Present thread: g_pend / g_spare (and the frame pointers while they change) are shared with the render
// thread, which hands each recorded frame over in frame_complete.
std::mutex g_fmx;
bool g_threaded = false;
std::atomic<unsigned long long> g_drop_n{0};  // frames replaced before the present thread took them
std::int64_t g_retrace_ns = 0;  // VI retrace of the frame being presented (gx thread)
float g_ready[64] = {};         // ms from retrace to arrival, recent frames
unsigned g_ready_n = 0;
double g_lat_ms = 8.0;          // shown this long after its retrace
std::atomic<std::uint64_t> g_late_n{0};    // frames that arrived after their time (interp.log)

int g_cap_rate = 0;        // presents/s really given when below the asked rate (pace guard, #96)
bool g_starved = false;    // the game slowed while interpolating: off until the rate is asked again
int g_fail_rate = 0;       // the rate the game last slowed at (pace guard climbs back to it slowly)
// When the guard last tripped and how often since the rate was asked. A short slowdown (another
// program busy, a hitch over several seconds) left interpolation off or capped for the rest of the
// level: 195 asked, stuck at 60 after a lag (#121). Retried after 10 s, doubling up to 160 s.
Clock::time_point g_trip_at{};
int g_trips = 0;
char g_note[200] = {};     // last pace guard decision, for the game log
std::atomic<int> g_note_ready{0};
std::atomic<int> g_rate{0};       // target presents per second (0 / <= 60: off)
int g_req_rate = 0;        // the rate asked for (settings); g_rate is it limited to the display
std::atomic<int> g_display_hz{0}; // refresh of the window's display (0 unknown), Linux limit below
std::atomic<bool> g_uncapped{false};// rate off the refresh, presented without vsync (mailbox / immediate)
bool g_free_present = false;  // aurora_uncapped_present() at the last update_rate
bool g_active = false;     // draws are recorded instead of submitted
extern "C" unsigned long long aurora_burst_frame();  // aurora.cpp (SH_INTERP_JLOG)
bool g_snap_frame = false; // camera cut / long gap: the latest frame without blending
double g_period_ms = 1000.0 / 60.0;  // measured game frame period (EMA, log only)
// The game logic runs on the emulated 60 Hz retrace: the blend steps by that, not by the (jittery)
// arrival times of the frames.
constexpr double kPeriodMs = 1000.0 / 60.0;
bool g_done = true;        // the latest frame has been shown at alpha 1
bool g_first_pending = false;  // the latest frame has not been presented yet (full submit)
bool g_retry = false;          // an in-between frame is due but no frame slot was free
Clock::time_point g_next{};
// Cadence (#70): at a rate that is a whole multiple of 60 (120, 180, 240...) each game frame gets
// exactly g_rate / 60 presents at alpha 1/k, 2/k ... 1, the display (FIFO vsync) setting the pace.
// Timed by the clock instead, the blend point of each present followed when the renderer happened
// to run and when the frame arrived: uneven steps, about one present in ten nearly a repeat of the
// one before (the jitter at 180 FPS, seen in a 180 fps capture of the real display).
int g_step = 0;  // presents of the shown frame so far (integer cadence)
// Fractional cadence (#70) for rates that are not a whole multiple of 60 (144, 165): each present
// advances the blend by 60/rate game-frames instead of following the clock, so the position steps
// stay even. The frame-boundary present clamps to alpha 1 and carries the overshoot to the next
// frame, keeping a constant step across frame boundaries.
double g_fstep = 0.0;   // blend position of the shown frame in game-frame units (0..1)
double g_carry = 0.0;   // overshoot past 1 carried into the next frame
std::uint64_t g_merge_n = 0;      // 3D draws merged after pairing (interp.log)
std::uint64_t g_split_n = 0;      // pieces of one object paired apart (cracks, interp.log)
std::uint64_t g_adopt_n = 0;
std::uint64_t g_fix_n = 0;  // pieces moved to their object's best source (interp.log)
std::uint64_t g_static_n = 0;     // 3D draws with no partner, moved by the camera only      // unpaired draws blended with a same-matrix draw's partner
std::uint32_t g_cur_bind_gen = 0;  // bind group generation of g_cur's capture
std::uint64_t g_skip_stale = 0;
std::uint64_t g_skip_empty = 0, g_skip_begin = 0;  // in-between presents not drawn: no vertices / no frame (interp.log)
float g_snap_dist = 200.f;  // view-space jump (game units) drawn without blending
std::uint64_t g_frames = 0, g_paired = 0, g_eligible = 0, g_presents = 0, g_skipped_full = 0;
// interp.log: render-thread time in first presents / in-between presents, and in-between skips.
double g_first_ms = 0, g_again_ms = 0, g_first_max = 0, g_again_max = 0;
unsigned long long g_acyc[2] = {}, g_acyc_n[2] = {};
// Ritmo de los presents (SH_INTERP_LOG): intervalo entre presents seguidos, ticks retrasados por espera del juego.
double g_iv_sum = 0, g_iv_sq = 0, g_iv_max = 0;
std::uint64_t g_iv_n = 0, g_iv_long = 0, g_blk_n[4] = {};
bool g_blk_noted = false;
std::uint64_t g_iv_long_k[2] = {};  // largos tras un intermedio / tras el primer present
int g_last_kind = 0;
double g_prom_ms = 0, g_prom_max = 0;
std::uint64_t g_prom_n = 0;
// Measured cost (ms, moving average) of a game frame's first present (pairing + its draws) and of an
// in-between one: the first starts early by the difference (lead_ms).
double g_cost_first = 0, g_cost_prom = 0, g_cost_again = 0, g_cost_pair = 0, g_cost_prehash = 0;
bool g_cur_prehashed = false;  // the shown frame's texel hashes were worked out ahead (prehash)
bool g_pre_hashed = false;     // g_pre's texel hashes worked out (in a later slack than its pairing)
double g_fp_ms[2] = {}, g_fp_n[2] = {};  // interp.log: first present ms without / with texel hashes ahead
std::uint64_t g_prepair_n = 0, g_inline_pair_n = 0;  // interp.log: frames paired ahead / at their promote
double sub_ms();
double lead_ms();
Clock::time_point g_last_present{};  // SH_WCYC: ciclos de draw_again por paridad
std::uint64_t g_first_n = 0, g_again_n = 0, g_skip_slot = 0, g_snap_n = 0, g_jump_n = 0;
std::uint64_t g_repeat_n = 0;  // presents repeating a frame already at alpha 1 (no vsync, interp.log)
std::uint64_t g_cut_n = 0;  // frames replaced before shown at alpha 1 (presents behind, interp.log)

std::uint64_t mix(std::uint64_t h, std::uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
    return h;
}

// Position/normal and projection matrices (pair_frames groups the pieces of an object by them).
std::uint64_t mtx_hash(const gxc::VertexShaderConstants& c) {
    std::uint64_t h = 0x9AE16A3B2F90404Full;
    std::uint32_t w[12 + 16];
    std::memcpy(w, c.posnormalmatrix, 12 * sizeof(float));
    std::memcpy(w + 12, c.projection, 16 * sizeof(float));
    for (std::uint32_t v : w)
        h = mix(h, v);
    return h;
}

std::uint64_t draw_key(const gxc::DrawPlan& p) {
    std::uint64_t h = 0x51ED270B7A5C0F11ull;
    h = mix(h, p.vertex_count);
    h = mix(h, p.indices.size());
    h = mix(h, p.has_texture ? p.tex_address : 0u);
    h = mix(h, p.tex_format);
    h = mix(h, p.texmap_mask);
    for (unsigned t = 0; t < 8; ++t)
        if (p.texmap_mask & (1u << t))
            h = mix(h, p.textures[t].address);
    // No vertex bytes: CPU-skinned / morphing models change them every frame. Draws sharing a key
    // pair by distance (pair_frames).
    return h;
}

void translation(const gxc::DrawPlan& p, float t[3]) {
    t[0] = p.constants.posnormalmatrix[0][3];
    t[1] = p.constants.posnormalmatrix[1][3];
    t[2] = p.constants.posnormalmatrix[2][3];
}

float dist2(const float a[3], const float b[3]) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x * x + y * y + z * z;
}

// Rotation by more than ~90 degrees in one frame (or a mirror), or orthographic <-> perspective:
// the two matrices cannot be the same object one frame apart.
bool flipped(const gxc::DrawPlan& a, const gxc::DrawPlan& b) {
    for (int r = 0; r < 3; ++r) {
        const float* ra = a.constants.posnormalmatrix[r];
        const float* rb = b.constants.posnormalmatrix[r];
        const float d = ra[0] * rb[0] + ra[1] * rb[1] + ra[2] * rb[2];
        const float la = ra[0] * ra[0] + ra[1] * ra[1] + ra[2] * ra[2];
        const float lb = rb[0] * rb[0] + rb[1] * rb[1] + rb[2] * rb[2];
        if (la > 1e-12f && lb > 1e-12f && d <= 0.f)
            return true;
    }
    // Orthographic <-> perspective (row 3 is (0,0,-1,0) or (0,0,0,1)).
    return std::fabs(a.constants.projection[3][3] - b.constants.projection[3][3]) > 0.5f;
}

// What flipped() reads of a previous frame's draw, packed (pair_frames tests it against many
// candidates: read from the plans, each a cache miss).
struct FlipInfo {
    float rows[3][3];
    float p33;
};

void flip_info(const gxc::DrawPlan& a, FlipInfo& f) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            f.rows[r][c] = a.constants.posnormalmatrix[r][c];
    f.p33 = a.constants.projection[3][3];
}

// flipped(a, b) with a's part packed: the same arithmetic.
bool flipped(const FlipInfo& a, const gxc::DrawPlan& b) {
    for (int r = 0; r < 3; ++r) {
        const float* ra = a.rows[r];
        const float* rb = b.constants.posnormalmatrix[r];
        const float d = ra[0] * rb[0] + ra[1] * rb[1] + ra[2] * rb[2];
        const float la = ra[0] * ra[0] + ra[1] * ra[1] + ra[2] * ra[2];
        const float lb = rb[0] * rb[0] + rb[1] * rb[1] + rb[2] * rb[2];
        if (la > 1e-12f && lb > 1e-12f && d <= 0.f)
            return true;
    }
    return std::fabs(a.p33 - b.constants.projection[3][3]) > 0.5f;
}

// A jump of the position between the two frames' matrices.
bool moved_far(const gxc::DrawPlan& a, const gxc::DrawPlan& b) {
    float ta[3], tb[3];
    translation(a, ta);
    translation(b, tb);
    // A jump moves the object far for its distance from the camera. Turning the camera sweeps far
    // objects by hundreds of units in view space per frame (distance x angle): an absolute limit
    // took every camera turn (stick, loops, scripted camera paths) for a cut and dropped to 60.
    // Now it must also be over half the distance (about 29 degrees of turn in one game frame).
    const float d2 = dist2(ta, tb);
    const float far2 = std::max(ta[0] * ta[0] + ta[1] * ta[1] + ta[2] * ta[2], tb[0] * tb[0] + tb[1] * tb[1] + tb[2] * tb[2]);
    return d2 > g_snap_dist * g_snap_dist && d2 > 0.25f * far2;
}

// Still where it was (within a tenth of its distance from the camera).
bool in_place(const gxc::DrawPlan& a, const gxc::DrawPlan& b) {
    float ta[3], tb[3];
    translation(a, ta);
    translation(b, tb);
    const float far2 = std::max(ta[0] * ta[0] + ta[1] * ta[1] + ta[2] * ta[2], tb[0] * tb[0] + tb[1] * tb[1] + tb[2] * tb[2]);
    return dist2(ta, tb) <= 0.01f * far2;
}

// A jump between the two frames' matrices: draw it without blending.
bool jumped(const gxc::DrawPlan& a, const gxc::DrawPlan& b) { return moved_far(a, b) || flipped(a, b); }

// The same tests on recorded poses (pair_frames: no reads into the plans).
void pose_of(const gxc::DrawPlan& p, Pose& o) {
    std::memcpy(o.m, p.constants.posnormalmatrix, sizeof o.m);
    o.p33 = p.constants.projection[3][3];
}

void translation(const Pose& p, float t[3]) {
    t[0] = p.m[0][3];
    t[1] = p.m[1][3];
    t[2] = p.m[2][3];
}

void flip_info(const Pose& a, FlipInfo& f) {
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c)
            f.rows[r][c] = a.m[r][c];
    f.p33 = a.p33;
}

bool flipped(const FlipInfo& a, const Pose& b) {
    for (int r = 0; r < 3; ++r) {
        const float* ra = a.rows[r];
        const float* rb = b.m[r];
        const float d = ra[0] * rb[0] + ra[1] * rb[1] + ra[2] * rb[2];
        const float la = ra[0] * ra[0] + ra[1] * ra[1] + ra[2] * ra[2];
        const float lb = rb[0] * rb[0] + rb[1] * rb[1] + rb[2] * rb[2];
        if (la > 1e-12f && lb > 1e-12f && d <= 0.f)
            return true;
    }
    return std::fabs(a.p33 - b.p33) > 0.5f;
}

bool flipped(const Pose& a, const Pose& b) {
    FlipInfo f;
    flip_info(a, f);
    return flipped(f, b);
}

bool moved_far(const Pose& a, const Pose& b) {
    float ta[3], tb[3];
    translation(a, ta);
    translation(b, tb);
    const float d2 = dist2(ta, tb);
    const float far2 = std::max(ta[0] * ta[0] + ta[1] * ta[1] + ta[2] * ta[2], tb[0] * tb[0] + tb[1] * tb[1] + tb[2] * tb[2]);
    return d2 > g_snap_dist * g_snap_dist && d2 > 0.25f * far2;
}

bool jumped(const Pose& a, const Pose& b) { return moved_far(a, b) || flipped(a, b); }

// Geometry made anew each frame (the lightning between two electric Egg Pawns): same vertex count,
// but the vertices themselves are thrown far in one frame. Each pawn's bolt took the other pawn's
// bolt of the previous frame and was blended across the gap between them at > 60 FPS. Skinned
// characters move their vertices by far less in one frame (see kMorphJump, morph_verts).
constexpr float kReshapeJump = 8.f;
// reshape: most of the sampled vertices moved that far (a running character's skinned limb can throw
// a few that far in one frame; taken for a reshape, its piece was drawn unblended while the pupils
// blended: white eyes when running, #118). moved: the sampled part of morphs (positions changed, same
// layout). One pass over the same samples: the vertex reads are the costly part (out of cache).
void sample_pair(const gxc::DrawPlan& a, const gxc::DrawPlan& b, bool& reshape, bool& moved) {
    reshape = moved = false;
    if (a.vertex_count != b.vertex_count || a.vertices.size() != b.vertices.size() || b.vertex_count == 0 ||
        b.vertices.size() != std::size_t(b.vertex_count) * gxc::kVertexFloats)
        return;
    const std::size_t n = b.vertex_count, step = n > 48 ? n / 48 : 1;
    std::size_t samples = 0, far = 0;
    bool mv = false;
    for (std::size_t v = 0; v < n; v += step) {
        const float* p = a.vertices.data() + v * gxc::kVertexFloats;
        const float* q = b.vertices.data() + v * gxc::kVertexFloats;
        if (std::memcmp(p + 3, q + 3, sizeof(float)) != 0)  // other matrix rows: another layout
            return;
        ++samples;
        mv |= std::memcmp(p, q, 3 * sizeof(float)) != 0;
        for (int c = 0; c < 3; ++c)
            if (!(std::fabs(q[c] - p[c]) <= kReshapeJump)) {
                ++far;
                break;
            }
    }
    reshape = far * 4 >= samples * 3;
    moved = mv;
}

bool samplable(const gxc::DrawPlan& b) {
    return b.vertex_count != 0 && b.vertices.size() == std::size_t(b.vertex_count) * gxc::kVertexFloats;
}

void vertex_fingerprints(Entry& e) {
    e.fp16 = e.fp48 = 0;
    const gxc::DrawPlan& b = e.plan;
    if (!e.blend || !samplable(b))
        return;
    const std::size_t n = b.vertex_count;
    std::uint32_t w[96 * 4 + 1];
    std::size_t k = 0;
    w[k++] = b.vertex_count;
    for (std::size_t v = 0, step = n > 16 ? n / 16 : 1; v < n; v += step) {
        const float* q = b.vertices.data() + v * gxc::kVertexFloats;
        for (int c = 0; c < 3; ++c) {
            const float x = std::fabs(q[c]) < 1.17549435e-38f ? 0.f : q[c];  // -0, denormals: 0
            std::memcpy(&w[k++], &x, 4);
        }
    }
    e.fp16 = XXH3_64bits(w, k * 4) | 1u;
    k = 0;
    w[k++] = b.vertex_count;
    for (std::size_t v = 0, step = n > 48 ? n / 48 : 1; v < n; v += step) {
        std::memcpy(&w[k], b.vertices.data() + v * gxc::kVertexFloats, 16);  // position, matrix row
        k += 4;
    }
    e.fp48 = XXH3_64bits(w, k * 4) | 1u;
}

// How far apart two draws' vertices are (sampled, summed). Draws of one key standing on the same
// matrices (both pawns' bolts, made in world space) are told apart by their vertices.
float vert_dist(const gxc::DrawPlan& a, const gxc::DrawPlan& b) {
    if (a.vertex_count != b.vertex_count || a.vertices.size() != b.vertices.size() || b.vertex_count == 0 ||
        b.vertices.size() != std::size_t(b.vertex_count) * gxc::kVertexFloats)
        return 1e30f;
    const std::size_t n = b.vertex_count, step = n > 16 ? n / 16 : 1;
    float s = 0.f;
    for (std::size_t v = 0; v < n; v += step) {
        const float* p = a.vertices.data() + v * gxc::kVertexFloats;
        const float* q = b.vertices.data() + v * gxc::kVertexFloats;
        s += std::fabs(q[0] - p[0]) + std::fabs(q[1] - p[1]) + std::fabs(q[2] - p[2]);
    }
    return s;
}

// Camera motion between the two frames: D = C * P^-1, with C and P a static object's position
// matrices now and before (the same for every static object). Pairing compares the draws after
// moving the previous frame's positions by D: identical pieces (block tops, pillars) closer together
// than the camera's sweep in one frame paired with the wrong copy and were blended between two
// places (#70). SH_INTERP_NOCAM=1 turns it off.
struct Affine {
    float m[3][4];
};

bool affine_inverse(const float (*p)[4], Affine& o) {
    const float a = p[0][0], b = p[0][1], c = p[0][2];
    const float d = p[1][0], e = p[1][1], f = p[1][2];
    const float g = p[2][0], h = p[2][1], k = p[2][2];
    const float A = e * k - f * h, B = f * g - d * k, C = d * h - e * g;
    const float det = a * A + b * B + c * C;
    if (!(std::fabs(det) > 1e-12f))
        return false;
    const float id = 1.f / det;
    const float r[3][3] = {{A * id, (c * h - b * k) * id, (b * f - c * e) * id},
                           {B * id, (a * k - c * g) * id, (c * d - a * f) * id},
                           {C * id, (b * g - a * h) * id, (a * e - b * d) * id}};
    for (int i = 0; i < 3; ++i) {
        o.m[i][0] = r[i][0];
        o.m[i][1] = r[i][1];
        o.m[i][2] = r[i][2];
        o.m[i][3] = -(r[i][0] * p[0][3] + r[i][1] * p[1][3] + r[i][2] * p[2][3]);
    }
    return true;
}

void affine_mul(const float (*c)[4], const Affine& b, Affine& o) {
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 4; ++j)
            o.m[i][j] = c[i][0] * b.m[0][j] + c[i][1] * b.m[1][j] + c[i][2] * b.m[2][j];
        o.m[i][3] += c[i][3];
    }
}

bool affine_close(const Affine& x, const Affine& y) {
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j)
            if (std::fabs(x.m[i][j] - y.m[i][j]) > 2e-3f)
                return false;
        if (std::fabs(x.m[i][3] - y.m[i][3]) > 0.5f + 2e-3f * std::fabs(x.m[i][3]))
            return false;
    }
    return true;
}

Affine g_cam{};
Affine g_cam_inv{};  // D^-1: a static object's matrix in the previous frame from its latest one
bool g_cam_ok = false;
int g_cam_votes = 0;  // agreeing samples of the last estimate (SH_INTERP_JLOG)
std::uint64_t g_cam_n = 0;  // frames with a camera estimate (interp.log)

// What pairing leaves for the blend besides the new frame's entries: the camera estimate and the cut
// flag. A frame paired ahead keeps its own until its promote (the shown frame still blends with its).
struct PairState {
    Affine cam, cam_inv;
    bool cam_ok;
    int cam_votes;
    bool snap;
};
PairState pair_state() { return {g_cam, g_cam_inv, g_cam_ok, g_cam_votes, g_snap_frame}; }
void set_pair_state(const PairState& s) {
    g_cam = s.cam;
    g_cam_inv = s.cam_inv;
    g_cam_ok = s.cam_ok;
    g_cam_votes = s.cam_votes;
    g_snap_frame = s.snap;
}
PairState g_pre_ps{};
const Frame* g_pre_with = nullptr;  // the frame g_pre was paired with (its previous one at promote)

// A frame's blended draws (not copies) grouped by key: indices in draw order, in flat arrays. The
// unordered_map of vectors it replaces (rebuilt every game frame, a node and a vector per key) was
// about a fifth of pair_frames on the present thread.
class KeyIndex {
public:
    struct Span {
        const int* b = nullptr;
        const int* e = nullptr;
        const int* begin() const { return b; }
        const int* end() const { return e; }
        std::size_t size() const { return static_cast<std::size_t>(e - b); }
        bool empty() const { return b == e; }
        int operator[](std::size_t i) const { return b[i]; }
    };
    void build(const Frame& f) {
        std::size_t n = 0;
        for (std::size_t i = 0; i < f.n; ++i)
            n += (!f.e[i].copy && f.e[i].blend) ? 1u : 0u;
        std::size_t cap = 16;
        while (cap < n * 2)
            cap <<= 1;
        if (m_slots.size() != cap)
            m_slots.assign(cap, Slot{});
        else
            std::fill(m_slots.begin(), m_slots.end(), Slot{});
        m_mask = cap - 1;
        for (std::size_t i = 0; i < f.n; ++i)
            if (!f.e[i].copy && f.e[i].blend)
                ++insert(f.e[i].key).count;
        std::uint32_t pos = 0;
        for (Slot& s : m_slots)
            if (s.count != 0) {
                s.start = pos;
                pos += s.count;
            }
        m_idx.resize(pos);
        for (std::size_t i = 0; i < f.n; ++i)
            if (!f.e[i].copy && f.e[i].blend) {
                Slot& s = insert(f.e[i].key);
                m_idx[s.start + s.fill++] = static_cast<int>(i);
            }
    }
    Span find(std::uint64_t key) const {
        for (std::size_t h = hash(key) & m_mask;; h = (h + 1) & m_mask) {
            const Slot& s = m_slots[h];
            if (s.count == 0)
                return {};
            if (s.key == key)
                return {m_idx.data() + s.start, m_idx.data() + s.start + s.count};
        }
    }

private:
    struct Slot {
        std::uint64_t key = 0;
        std::uint32_t start = 0, count = 0, fill = 0;
    };
    static std::size_t hash(std::uint64_t k) {
        k ^= k >> 33;
        k *= 0xFF51AFD7ED558CCDull;
        k ^= k >> 33;
        return static_cast<std::size_t>(k);
    }
    Slot& insert(std::uint64_t key) {
        for (std::size_t h = hash(key) & m_mask;; h = (h + 1) & m_mask) {
            Slot& s = m_slots[h];
            if (s.count == 0)
                s.key = key;
            if (s.key == key)
                return s;
        }
    }
    std::vector<Slot> m_slots{16};
    std::vector<int> m_idx;
    std::size_t m_mask = 15;
};

// D from the draws whose key is unique in both frames; the value most of them agree on (moving
// objects disagree). by_key: the previous frame's draws by key.
void estimate_camera(const KeyIndex& by_key) {
    g_cam_ok = false;
    static const bool s_off = std::getenv("SH_INTERP_NOCAM") != nullptr;
    if (s_off || !g_prev->valid)
        return;
    static KeyIndex count;
    count.build(*g_cur);
    static std::vector<Affine> cand;
    cand.clear();
    // Spread the samples over the frame (the level first, objects and characters later).
    const std::size_t stride = std::max<std::size_t>(1, g_cur->n / 256);
    for (std::size_t i = 0; i < g_cur->n && cand.size() < 48; i += stride) {
        const Entry& e = g_cur->e[i];
        if (e.copy || !e.blend || count.find(e.key).size() != 1)
            continue;
        const KeyIndex::Span it = by_key.find(e.key);
        if (it.size() != 1)
            continue;
        Affine inv, d;
        if (!affine_inverse(g_prev->e[it[0]].pose.m, inv))
            continue;
        affine_mul(e.pose.m, inv, d);
        cand.push_back(d);
    }
    int best = -1, best_votes = 0;
    for (std::size_t i = 0; i < cand.size(); ++i) {
        int votes = 0;
        for (std::size_t j = 0; j < cand.size(); ++j)
            votes += affine_close(cand[i], cand[j]) ? 1 : 0;
        if (votes > best_votes) {
            best_votes = votes;
            best = static_cast<int>(i);
        }
    }
    g_cam_votes = best_votes;
    if (best >= 0 && best_votes >= 3) {
        g_cam = cand[best];
        g_cam_ok = affine_inverse(g_cam.m, g_cam_inv);
        ++g_cam_n;
    }
}

void pair_frames() {
    // key -> indices of the previous frame's draws with that key
    static KeyIndex by_key;
    static std::vector<std::uint8_t> used;
    used.assign(g_prev->n, 0);
    by_key.build(*g_prev);
    estimate_camera(by_key);
    static const bool s_nofix = std::getenv("SH_INTERP_NOFIX") != nullptr;  // A/B tests: old pairing
    std::uint64_t eligible = 0, paired = 0, jumps = 0;
    // Where a previous draw would be now if it stood still (the camera's motion applied).
    // Worked out once per previous draw (the scans below visit each many times, and the plans lie
    // far apart in memory).
    // Its vertex fingerprint and matrix rows too, packed (s_fp, s_flip).
    static std::vector<float> s_pt;
    static std::vector<std::uint64_t> s_fp;
    static std::vector<FlipInfo> s_flip;
    s_pt.resize(3 * g_prev->n);
    s_fp.resize(g_prev->n);
    s_flip.resize(g_prev->n);
    for (std::size_t j = 0; j < g_prev->n; ++j) {
        float* tj = &s_pt[3 * j];
        const Entry& q = g_prev->e[j];
        if (q.copy || !q.blend)
            continue;
        s_fp[j] = q.fp16;
        flip_info(q.pose, s_flip[j]);
        translation(q.pose, tj);
        if (g_cam_ok) {
            const float x = tj[0], y = tj[1], z = tj[2];
            for (int r = 0; r < 3; ++r)
                tj[r] = g_cam.m[r][0] * x + g_cam.m[r][1] * y + g_cam.m[r][2] * z + g_cam.m[r][3];
        }
    }
    const auto predicted = [](int j, float tj[3]) {
        tj[0] = s_pt[3 * j];
        tj[1] = s_pt[3 * j + 1];
        tj[2] = s_pt[3 * j + 2];
    };
    // Two passes. First every draw standing exactly where a previous draw of its key would be takes
    // it; then the rest take the nearest one left. In one greedy pass in draw order, an earlier draw
    // (a moving copy) took the copy that a later one stood exactly on, which then paired with a copy
    // hundreds of units away: a piece flying across the screen in the in-between images (#70).
    static std::vector<int> pick;
    pick.assign(g_cur->n, -1);
    {
    for (std::size_t i = 0; i < g_cur->n; ++i) {
        Entry& e = g_cur->e[i];
        e.prev = -1;
        e.mfix = -1;
        e.rsnap = false;
        e.share = false;
        if (e.copy || !e.blend || !g_prev->valid)
            continue;
        ++eligible;
        if (s_nofix)
            continue;
        const KeyIndex::Span it = by_key.find(e.key);
        if (it.empty())
            continue;
        float t[3];
        translation(e.pose, t);
        // The candidates exactly there first (positions only); the vertices are compared only when
        // there are several (a single one is taken whatever its vertices: same result, without the
        // scattered vertex reads).
        // The first one there with the same vertex fingerprint is taken at once: the same sampled
        // positions (vert_dist 0, what the pick below looks for first), known from the fingerprints
        // alone. Before, every draw went on through its key's other candidates (some 30 a draw,
        // about 2000 draws a frame) and then read both draws' vertices to confirm it.
        static std::vector<int> exact;
        exact.clear();
        int scanned = 0, hit = -1;
        for (int j : it) {
            if (used[j])
                continue;
            float tj[3];
            predicted(j, tj);
            if (dist2(t, tj) <= 1e-2f) {
                if (e.fp16 != 0 && s_fp[j] == e.fp16) {
                    hit = j;
                    break;
                }
                exact.push_back(j);
            }
            if (++scanned >= 256)
                break;
        }
        if (hit < 0 && exact.size() == 1)
            hit = exact[0];
        if (hit < 0 && exact.size() > 1) {
            // Several exactly there: the one with the nearest vertices (equal for static meshes: the
            // first one stays).
            float hit_vd = 0.f;
            for (int j : exact) {
                const float vd = vert_dist(g_prev->e[j].plan, e.plan);
                if (hit < 0 || vd < hit_vd) {
                    hit = j;
                    hit_vd = vd;
                }
                if (vd == 0.f)
                    break;
            }
        }
        if (hit >= 0) {
            pick[i] = hit;
            used[hit] = 1;
        }
    }
    }
    // Draw order: the previous frame's draw at the same place in the sequence (offset of the last
    // paired draw before it). A character drawn twice a fraction of a unit apart (Vector and a dark
    // copy of him, event 313) had each copy's pieces take the other copy's: in the in-between images
    // the two swapped depth and the dark one covered the body (the body blinking). The draw in
    // sequence wins when it is about as near as the nearest one (kSeqSlack units more at most).
    constexpr float kSeqSlack = 2.f;
    std::ptrdiff_t seq_off = 0;
    for (std::size_t i = 0; i < g_cur->n; ++i) {
        Entry& e = g_cur->e[i];
        if (pick[i] >= 0) {
            seq_off = static_cast<std::ptrdiff_t>(pick[i]) - static_cast<std::ptrdiff_t>(i);
            continue;
        }
        if (e.copy || !e.blend || !g_prev->valid)
            continue;
        const KeyIndex::Span it = by_key.find(e.key);
        if (it.empty())
            continue;
        float t[3];
        translation(e.pose, t);
        // Nearest previous draw, preferring one turned the same way. A pair of mirrored pieces a
        // unit apart (a character's two pupils: same mesh and texture) crossed over when the
        // character moved against the camera's motion: each eye took the other's previous draw,
        // the mirror made both jumps, and unpaired they moved by the camera alone while the head
        // blended with its own motion: pupils behind the eye whites for whole shots (event 207,
        // Amy after the cut from Cream).
        int best = -1, best_ok = -1, twin = -1;
        float best_d = 0.f, best_ok_d = 0.f;
        int scanned = 0;
        for (int j : it) {
            float tj[3];
            predicted(j, tj);
            const float d = dist2(t, tj);
            if (used[j]) {
                if (twin < 0 && d <= 1e-2f && !flipped(s_flip[j], e.pose))
                    twin = j;
                continue;
            }
            if (best < 0 || d < best_d) {
                best = j;
                best_d = d;
            }
            if ((best_ok < 0 || d < best_ok_d) && !flipped(s_flip[j], e.pose)) {
                best_ok = j;
                best_ok_d = d;
            }
            if (++scanned >= 96)
                break;
        }
        if (best_ok >= 0) {
            best = best_ok;
            best_d = best_ok_d;
        }
        const std::ptrdiff_t js = static_cast<std::ptrdiff_t>(i) + seq_off;
        if (best >= 0 && js != best && js >= 0 && js < static_cast<std::ptrdiff_t>(g_prev->n)) {
            const int j = static_cast<int>(js);
            const Entry& q = g_prev->e[j];
            if (!used[j] && !q.copy && q.blend && q.key == e.key && !flipped(s_flip[j], e.pose)) {
                float tj[3];
                predicted(j, tj);
                if (std::sqrt(dist2(t, tj)) <= std::sqrt(best_d) + kSeqSlack)
                    best = j;
            }
        }
        // Two draws of one key on the same matrices (a character's pupils, told apart by their
        // vertices) where the previous frame drew only one there: the twin took it, and the other
        // paired with a copy units away (another bone), blending from there: the pupil off the eye
        // for a frame, the eye white showing (white eyes when running, #118). It shares the twin's.
        if (twin >= 0 && (best < 0 || best_d > 1.f)) {
            pick[i] = twin;
            e.share = true;
            seq_off = static_cast<std::ptrdiff_t>(twin) - static_cast<std::ptrdiff_t>(i);
            continue;
        }
        if (best < 0)
            continue;
        used[best] = 1;
        pick[i] = best;
        seq_off = static_cast<std::ptrdiff_t>(best) - static_cast<std::ptrdiff_t>(i);
    }
    for (std::size_t i = 0; i < g_cur->n; ++i) {
        g_cur->e[i].smoved = false;
        if (pick[i] < 0)
            continue;
        Entry& e = g_cur->e[i];
        const bool jump = jumped(g_prev->e[pick[i]].pose, e.pose);
        bool reshape = false;
        // Same sampled words (fingerprints from record time): nothing moved, no reshape, without
        // reading the vertices again.
        if (!jump && !(e.fp48 != 0 && e.fp48 == g_prev->e[pick[i]].fp48))
            sample_pair(g_prev->e[pick[i]].plan, e.plan, reshape, e.smoved);
        if (jump || reshape) {
            e.smoved = false;
            ++jumps;
            if (!jump)  // reshaped only: drawn as it is now, not snapped with its object
                continue;
            // Turned over in place (the walkie-talkie lights of the Chaotix events blink so): it
            // keeps moving with its object. Unpaired, the camera's motion alone moved it, and the
            // light stood out of the moving walkie-talkie for a frame (#110).
            if (in_place(g_prev->e[pick[i]].plan, e.plan)) {
                e.prev = pick[i];
                e.rsnap = true;
            }
            continue;
        }
        e.prev = pick[i];
        ++paired;
    }
    // Unpaired draws (a level piece whose vertex count changed, so its key did) take the matrices
    // of a paired draw with the same matrices this frame: drawn at the latest matrices while the
    // rest of the level blended, they stood apart from it by up to a frame of camera motion (#70).
    {
        static std::unordered_map<std::uint64_t, int> by_mtx;
        by_mtx.clear();
        const auto same_mtx = [](const gxc::VertexShaderConstants& a, const gxc::VertexShaderConstants& b) {
            return std::memcmp(a.posnormalmatrix, b.posnormalmatrix, sizeof a.posnormalmatrix) == 0 &&
                   std::memcmp(a.projection, b.projection, sizeof a.projection) == 0;
        };
        bool any_unpaired = false;
        for (std::size_t i = 0; i < g_cur->n; ++i) {
            Entry& e = g_cur->e[i];
            e.mprev = -1;
            if (e.copy || !e.blend)
                continue;
            if (e.prev >= 0 && !e.rsnap)
                by_mtx.emplace(e.mh, static_cast<int>(i));
            else if (e.prev < 0)
                any_unpaired = true;
        }
        if (any_unpaired && !by_mtx.empty()) {
            for (std::size_t i = 0; i < g_cur->n; ++i) {
                Entry& e = g_cur->e[i];
                if (e.copy || !e.blend || e.prev >= 0)
                    continue;
                auto it = by_mtx.find(e.mh);
                if (it == by_mtx.end())
                    continue;
                const Entry& m = g_cur->e[it->second];
                if (same_mtx(m.plan.constants, e.plan.constants)) {
                    e.mprev = m.prev;
                    ++g_adopt_n;
                }
            }
        }
        // Unpaired draws on matrices a previous draw had exactly (geometry the game rebuilds every
        // frame on an unchanged matrix: the Team Blast tornado and its particles) did not move: they
        // borrow that draw (no motion). Moved by the estimated camera motion instead (there a
        // character's, no level drawn), they turned with it: another camera in the in-between images.
        // SH_INTERP_NOSTILL=1 turns it off (A/B tests).
        static const bool s_nostill = std::getenv("SH_INTERP_NOSTILL") != nullptr;
        static std::unordered_map<std::uint64_t, int> prev_mtx;
        prev_mtx.clear();
        bool prev_built = false;
        for (std::size_t i = 0; !s_nostill && g_prev->valid && i < g_cur->n; ++i) {
            Entry& e = g_cur->e[i];
            if (e.copy || !e.blend || e.prev >= 0 || e.mprev >= 0)
                continue;
            if (!prev_built) {
                prev_built = true;
                for (std::size_t j = 0; j < g_prev->n; ++j) {
                    const Entry& q = g_prev->e[j];
                    if (!q.copy && q.blend)
                        prev_mtx.emplace(q.mh, static_cast<int>(j));
                }
            }
            // Position rows and projection (mtx_hash's part): unlit pieces keep a stale normal matrix.
            const auto it = prev_mtx.find(e.mh);
            if (it == prev_mtx.end())
                continue;
            const auto& pc = g_prev->e[it->second].plan.constants;
            if (std::memcmp(pc.posnormalmatrix, e.plan.constants.posnormalmatrix, 12 * sizeof(float)) == 0 &&
                std::memcmp(pc.projection, e.plan.constants.projection, sizeof pc.projection) == 0) {
                e.mprev = it->second;
                ++g_adopt_n;
            }
        }
        // Pieces of one object (same latest matrices) paired with different previous matrices: each
        // piece paired on its own, so one could take another copy of its mesh and blend from there,
        // flying apart from the rest of its object (Hang Castle, 80-280 units, #70). All of them
        // take the source that fits best: the one closest to where the camera's motion alone puts
        // the latest matrices (0 for a static object; for a moving one, the least motion).
        static std::unordered_map<std::uint64_t, std::pair<int, float>> best_src;  // hash -> (prev idx, misfit)
        best_src.clear();
        const auto misfit = [](const Entry& e, int s) {
            const auto& c = e.pose.m;
            const auto& p = g_prev->e[s].pose.m;
            float m = 0.f;
            for (int r = 0; r < 3; ++r)
                for (int k = 0; k < 4; ++k) {
                    float v = p[r][k];
                    if (g_cam_ok)
                        v = g_cam.m[r][0] * p[0][k] + g_cam.m[r][1] * p[1][k] + g_cam.m[r][2] * p[2][k] +
                            (k == 3 ? g_cam.m[r][3] : 0.f);
                    m = std::max(m, std::fabs(v - c[r][k]) * (k == 3 ? 1.f : 100.f));
                }
            return m;
        };
        // Pieces with no source at all join their object's too: the borrowing above needs the normal
        // matrix equal as well, and unlit pieces keep a stale one (Casino Park, Bingo Highway, Egg
        // Fleet: thousands of pieces a minute moved by the camera only, apart from their object).
        // The source is the one most of the object agrees on (votes weighted by vertex count; the
        // best fit only breaks ties). Taking the best fit alone picked the least motion: for a
        // running character a mispaired piece standing still, so its head blended from there while
        // its eyes (other bones) kept their own motion, and the pupils sank behind the eye whites
        // in the in-between images (white eyes, 0.9.0).
        struct Vote {
            std::uint64_t group;
            int src;
            float weight, mf;
        };
        static std::unordered_map<std::uint64_t, Vote> votes;  // (group, previous matrices) -> vote
        static std::unordered_map<std::uint64_t, std::uint64_t> first_pm;  // group -> a previous-matrix hash
        votes.clear();
        first_pm.clear();
        bool split = false, orphan = false;
        for (std::size_t i = 0; i < g_cur->n; ++i) {
            const Entry& e = g_cur->e[i];
            const int s = e.prev >= 0 ? e.prev : e.mprev;
            if (e.copy || !e.blend || e.rsnap)
                continue;
            if (s < 0) {
                orphan = true;
                continue;
            }
            const std::uint64_t g = e.mh, pm = g_prev->e[s].mh;
            auto [fp, fresh_g] = first_pm.emplace(g, pm);
            split |= !fresh_g && fp->second != pm;
            auto [v, fresh] = votes.emplace(mix(g, static_cast<std::uint32_t>(pm ^ (pm >> 32))), Vote{g, s, 0.f, misfit(e, s)});
            v->second.weight += static_cast<float>(std::max<std::uint32_t>(1u, e.plan.vertex_count));
        }
        static std::unordered_map<std::uint64_t, float> best_w;
        best_w.clear();
        for (const auto& [key, v] : votes) {
            auto [b, fresh] = best_src.emplace(v.group, std::make_pair(v.src, v.mf));
            auto [w, wfresh] = best_w.emplace(v.group, v.weight);
            if (fresh)
                continue;
            if (v.weight > w->second || (v.weight == w->second && v.mf < b->second.second)) {
                b->second = {v.src, v.mf};
                w->second = v.weight;
            }
        }
        static const bool s_nofix2 = std::getenv("SH_INTERP_NOFIX") != nullptr;
        if ((split || orphan) && !best_src.empty() && !s_nofix2) {
            const auto apart = [](int x, int y) {
                if (std::memcmp(g_prev->e[x].pose.m, g_prev->e[y].pose.m, sizeof(Pose::m)) != 0)
                    return true;
                const auto& a = g_prev->e[x].plan.constants;
                const auto& b = g_prev->e[y].plan.constants;
                return std::memcmp(a.projection, b.projection, sizeof a.projection) != 0;
            };
            for (std::size_t i = 0; i < g_cur->n; ++i) {
                Entry& e = g_cur->e[i];
                const int s = e.prev >= 0 ? e.prev : e.mprev;
                if (e.copy || !e.blend || e.rsnap)
                    continue;
                const auto bs = best_src.find(e.mh);
                if (bs == best_src.end())
                    continue;
                const int b = bs->second.first;
                if (s < 0) {
                    e.mprev = b;
                    ++g_fix_n;
                    continue;
                }
                if (b == s || !apart(b, s))
                    continue;
                if (e.prev >= 0)
                    e.mfix = b;
                else
                    e.mprev = b;
                ++g_fix_n;
            }
        }
    }
    // The other pieces drawn with the matrices of one turned over in place (the light's housing)
    // follow it: the latest rotation, its translation. Paired on their own (another light's
    // housing, unflipped) they split from it for a frame.
    {
        static std::unordered_map<std::uint64_t, int> snap_src;  // latest matrices -> rsnap entry
        snap_src.clear();
        const auto mhash = [](const Pose& c) {
            std::uint64_t h = 0x5C1D9E3Bull;
            std::uint32_t w[12];
            std::memcpy(w, c.m, sizeof w);
            for (std::uint32_t v : w)
                h = mix(h, v);
            return h;
        };
        for (std::size_t i = 0; i < g_cur->n; ++i)
            if (g_cur->e[i].rsnap)
                snap_src.emplace(mhash(g_cur->e[i].pose), static_cast<int>(i));
        if (!snap_src.empty())
            for (std::size_t i = 0; i < g_cur->n; ++i) {
                Entry& e = g_cur->e[i];
                if (e.copy || !e.blend || e.rsnap)
                    continue;
                const auto it = snap_src.find(mhash(e.pose));
                if (it == snap_src.end())
                    continue;
                const Entry& s = g_cur->e[it->second];
                if (std::memcmp(s.pose.m, e.pose.m, sizeof(Pose::m)) != 0)
                    continue;
                e.rsnap = true;
                if (e.prev >= 0)
                    e.mfix = s.prev;
                else
                    e.mprev = s.prev;
            }
    }
    if (g_cam_ok)
        for (std::size_t i = 0; i < g_cur->n; ++i) {
            const Entry& e = g_cur->e[i];
            g_static_n += (!e.copy && e.blend && e.prev < 0 && e.mprev < 0) ? 1u : 0u;
        }
    // Pieces of one object (consecutive draws with the same position matrix) blended from different
    // matrices: a crack (#70). Counted for interp.log only (with it off, a tenth of pairing for nothing:
    // the previous frame's matrices read far apart in memory).
    static const bool s_count_cracks = std::getenv("SH_INTERP_LOG") != nullptr;
    for (std::size_t i = 1; s_count_cracks && i < g_cur->n; ++i) {
        const Entry& a = g_cur->e[i - 1];
        const Entry& b = g_cur->e[i];
        if (a.copy || b.copy || !a.blend || !b.blend ||
            std::memcmp(a.pose.m, b.pose.m, sizeof(Pose::m)) != 0)
            continue;
        const int sa = a.prev >= 0 ? a.prev : a.mprev;
        const int sb = b.prev >= 0 ? b.prev : b.mprev;
        if (sa < 0 && sb < 0)
            continue;
        const auto apart = [](const float (*x)[4], const float (*y)[4]) {  // visibly different
            for (int r = 0; r < 3; ++r)
                for (int c = 0; c < 4; ++c)
                    if (std::fabs(x[r][c] - y[r][c]) > (c == 3 ? 0.05f : 1e-3f))
                        return true;
            return false;
        };
        if (sa < 0 || sb < 0 ||
            apart(g_prev->e[sa].plan.constants.posnormalmatrix, g_prev->e[sb].plan.constants.posnormalmatrix)) {
            ++g_split_n;
        }
    }
    // Most draws jumping together: a camera cut, draw the frame as it is.
    g_snap_frame = paired + jumps > 8 && jumps * 2 > paired + jumps;
    // SH_INTERP_JLOG=1 (tests): interp_jumps.log, geometry that would jump in the in-between images.
    //  crack: draws with the same latest matrices blending from different previous ones (pieces of
    //         one object drawn apart);
    //  mispair: a paired draw that moved against the camera while another previous draw of its key
    //         sat exactly where the camera put it (paired to the wrong copy: blends between places).
    static const bool s_jlog = std::getenv("SH_INTERP_JLOG") != nullptr;
    if (s_jlog && g_prev->valid && !g_snap_frame) {
        static FILE* s_jf = std::fopen("interp_jumps.log", "w");
        static std::uint64_t s_lines = 0, s_cracks = 0, s_mis = 0, s_frames = 0, s_pn = 0, s_pstill = 0, s_votes = 0;
        static std::unordered_map<std::uint64_t, int> first;
        first.clear();
        const auto src = [](const Entry& e, float out[3][4]) {
            const auto& c = e.plan.constants.posnormalmatrix;
            const int s = e.mfix >= 0 ? e.mfix : (e.prev >= 0 ? e.prev : e.mprev);
            if (s >= 0) {
                std::memcpy(out, g_prev->e[s].plan.constants.posnormalmatrix, 12 * sizeof(float));
                return s != e.prev ? 'A' : e.rsnap ? 'R' : 'P';
            }
            if (g_cam_ok) {
                const auto& d = g_cam_inv.m;
                for (int r = 0; r < 3; ++r) {
                    for (int k = 0; k < 4; ++k)
                        out[r][k] = d[r][0] * c[0][k] + d[r][1] * c[1][k] + d[r][2] * c[2][k];
                    out[r][3] += d[r][3];
                }
                return 'S';
            }
            std::memcpy(out, c, 12 * sizeof(float));
            return 'N';
        };
        const auto mhash = [](const gxc::VertexShaderConstants& c) {
            std::uint64_t h = 0x7A3D1E5Bull;
            std::uint32_t w[12 + 16];
            std::memcpy(w, c.posnormalmatrix, 12 * sizeof(float));
            std::memcpy(w + 12, c.projection, 16 * sizeof(float));
            for (std::uint32_t v : w)
                h = mix(h, v);
            return h;
        };
        const auto tdist = [](const float (*x)[4], const float (*y)[4]) {
            float m = 0.f;
            for (int r = 0; r < 3; ++r)
                for (int k = 0; k < 4; ++k)
                    m = std::max(m, std::fabs(x[r][k] - y[r][k]) * (k == 3 ? 1.f : 100.f));
            return m;  // translation units, or rotation x100
        };
        std::uint64_t cracks = 0, mis = 0;
        for (std::size_t i = 0; i < g_cur->n; ++i) {
            const Entry& e = g_cur->e[i];
            if (e.copy || !e.blend)
                continue;
            auto [it, fresh] = first.emplace(mhash(e.plan.constants), static_cast<int>(i));
            if (!fresh) {
                const Entry& f = g_cur->e[it->second];
                float sa[3][4], sb[3][4];
                const char ka = src(f, sa), kb = src(e, sb);
                const float d = tdist(sa, sb);
                if (d > 0.05f) {
                    ++cracks;
                    if (s_jf && s_lines < 4000) {
                        ++s_lines;
                        // Each source against where the camera alone puts the latest matrix (0 = static).
                        const auto cres = [&](const float (*sm)[4]) {
                            if (!g_cam_ok)
                                return -1.f;
                            float m[3], t[3];
                            translation(e.plan, t);
                            for (int r = 0; r < 3; ++r)
                                m[r] = g_cam.m[r][0] * sm[0][3] + g_cam.m[r][1] * sm[1][3] + g_cam.m[r][2] * sm[2][3] + g_cam.m[r][3];
                            return std::sqrt(dist2(t, m));
                        };
                        auto kc = by_key.find(f.key);
                        auto ke = by_key.find(e.key);
                        std::fprintf(s_jf, "f%llu p%llu crack %d(%c vc%u n%zu r%.2f) vs %zu(%c vc%u n%zu r%.2f) d=%.2f t=(%.0f %.0f %.0f)\n",
                                     (unsigned long long)g_frames, aurora_burst_frame(), it->second, ka, f.plan.vertex_count,
                                     kc.size(), cres(sa), i, kb, e.plan.vertex_count,
                                     ke.size(), cres(sb), d,
                                     e.plan.constants.posnormalmatrix[0][3], e.plan.constants.posnormalmatrix[1][3],
                                     e.plan.constants.posnormalmatrix[2][3]);
                    }
                }
            }
            if (e.prev < 0 || !g_cam_ok)
                continue;
            // Residual against the camera of its partner, and the best one of its key.
            const auto resid = [&](int j) {
                float tj[3], t[3];
                translation(g_prev->e[j].plan, tj);
                translation(e.plan, t);
                float m[3];
                for (int r = 0; r < 3; ++r)
                    m[r] = g_cam.m[r][0] * tj[0] + g_cam.m[r][1] * tj[1] + g_cam.m[r][2] * tj[2] + g_cam.m[r][3];
                return std::sqrt(dist2(t, m));
            };
            const float rp = resid(e.prev);
            ++s_pn;
            s_pstill += rp < 0.1f ? 1u : 0u;
            s_votes += g_cam_votes;
            if (rp < 1.f)
                continue;
            const KeyIndex::Span bk = by_key.find(e.key);
            if (bk.empty())
                continue;
            float rb = rp;
            int jb = e.prev;
            for (int j : bk) {
                const float r = resid(j);
                if (r < rb) {
                    rb = r;
                    jb = j;
                }
            }
            if (rb < 0.05f && jb != e.prev) {
                ++mis;
                if (s_jf && s_lines < 4000) {
                    ++s_lines;
                    int thief = -1;
                    for (std::size_t k = 0; k < g_cur->n; ++k)
                        if (pick[k] == jb)
                            thief = static_cast<int>(k);
                    float tt[3] = {}, te[3];
                    translation(e.plan, te);
                    if (thief >= 0)
                        translation(g_cur->e[thief].plan, tt);
                    std::fprintf(s_jf, "f%llu p%llu mispair %zu vc%u keyn%zu partner %d r=%.2f, best %d r=%.3f%s thief %d(%c%s vc%u) t=(%.1f %.1f %.1f) tt=(%.1f %.1f %.1f) flip %d/%d\n",
                                 (unsigned long long)g_frames, aurora_burst_frame(), i, e.plan.vertex_count, bk.size(), e.prev, rp,
                                 jb, rb, used[jb] ? " (used)" : "", thief,
                                 thief >= 0 ? (g_cur->e[thief].prev == jb ? 'P' : 'J') : '-',
                                 thief >= 0 && g_cur->e[thief].key == e.key ? " samekey" : "",
                                 thief >= 0 ? g_cur->e[thief].plan.vertex_count : 0u,
                                 te[0], te[1], te[2], tt[0], tt[1], tt[2],
                                 int(flipped(g_prev->e[jb].plan, e.plan)), int(flipped(g_prev->e[e.prev].plan, e.plan)));
                }
            }
        }
        s_cracks += cracks;
        s_mis += mis;
        if (s_jf && (++s_frames % 120) == 0) {
            std::fprintf(s_jf, "   still %.1f%% of paired, votes %.1f\n", s_pn ? 100.0 * double(s_pstill) / double(s_pn) : 0.0,
                         s_pn ? double(s_votes) / double(s_pn) : 0.0);
            s_pn = s_pstill = s_votes = 0;
            std::fprintf(s_jf, "== frames %llu: cracks %llu, mispairs %llu (last 120), cam %d\n",
                         (unsigned long long)g_frames, (unsigned long long)s_cracks, (unsigned long long)s_mis,
                         g_cam_ok ? 1 : 0);
            s_cracks = s_mis = 0;
            std::fflush(s_jf);
        }
    }
    g_jump_n += jumps;
    ++g_frames;
    g_eligible += eligible;
    g_paired += paired;
    static const bool s_log = std::getenv("SH_INTERP_LOG") != nullptr;
    if (s_log && (g_frames % 120) == 0) {
        static FILE* s_f = std::fopen("interp.log", "w");
        static auto s_t = Clock::now();
        static std::uint64_t s_p = 0;
        const auto tn = Clock::now();
        const double secs = std::chrono::duration<double>(tn - s_t).count();
        if (s_f != nullptr)
            std::fprintf(s_f, "[interp] %.1f presents/s, ", secs > 0 ? double(g_presents - s_p) / secs : 0.0);
        s_t = tn;
        s_p = g_presents;
        if (s_f != nullptr) std::fprintf(s_f, "frame %llu: draws %zu, 3D %llu, paired %llu (%.1f%%), jumps %llu, merged %llu/frame, split %llu, adopted %llu, fixed %llu, static %llu, cam %llu, late %llu, lat %.1f ms%s\n",
                     static_cast<unsigned long long>(g_frames), g_cur->n,
                     static_cast<unsigned long long>(eligible), static_cast<unsigned long long>(paired),
                     eligible ? 100.0 * static_cast<double>(paired) / static_cast<double>(eligible) : 0.0,
                     static_cast<unsigned long long>(jumps),
                     static_cast<unsigned long long>(g_merge_n / 120u), static_cast<unsigned long long>(g_split_n), static_cast<unsigned long long>(g_adopt_n), static_cast<unsigned long long>(g_fix_n), static_cast<unsigned long long>(g_static_n), static_cast<unsigned long long>(g_cam_n), static_cast<unsigned long long>(g_late_n), g_lat_ms, g_snap_frame ? " CUT" : "");
        g_merge_n = 0;
        g_split_n = 0;
        g_adopt_n = 0;
        g_fix_n = 0;
        g_static_n = 0;
        g_late_n = 0;
        g_cam_n = 0;
        if (s_f != nullptr) {
            std::fprintf(s_f, "    first %.2f ms (max %.1f) x%llu, again %.2f ms (max %.1f) x%llu, skip slot %llu full %llu, snaps %llu, jumped draws %llu, cut %llu, repeat %llu, stale %llu empty %llu nobegin %llu, dropped %llu, rate %d (asked %d, display %d)\n",
                         g_first_n ? g_first_ms / double(g_first_n) : 0.0, g_first_max, static_cast<unsigned long long>(g_first_n),
                         g_again_n ? g_again_ms / double(g_again_n) : 0.0, g_again_max, static_cast<unsigned long long>(g_again_n),
                         static_cast<unsigned long long>(g_skip_slot), static_cast<unsigned long long>(g_skipped_full),
                         static_cast<unsigned long long>(g_snap_n), static_cast<unsigned long long>(g_jump_n),
                         static_cast<unsigned long long>(g_cut_n), static_cast<unsigned long long>(g_repeat_n), static_cast<unsigned long long>(g_skip_stale), static_cast<unsigned long long>(g_skip_empty), static_cast<unsigned long long>(g_skip_begin), g_drop_n.load(), g_rate.load(), g_req_rate, g_display_hz.load());
            g_drop_n = 0;
            g_cut_n = 0;
            g_repeat_n = 0;
            g_skip_stale = g_skip_empty = g_skip_begin = 0;
            g_first_ms = g_again_ms = g_first_max = g_again_max = 0;
            g_first_n = g_again_n = g_skip_slot = g_skipped_full = g_snap_n = g_jump_n = 0;
            if (g_iv_n != 0) {
                const double m = g_iv_sum / double(g_iv_n);
                std::fprintf(s_f, "    ritmo: intervalo %.3f ms (desv %.3f, max %.2f), largos %llu de %llu | ticks retrasados: espera %llu, fences %llu, ambos %llu | largos tras primero %llu, tras intermedio %llu | promote %.2f ms (max %.1f)\n",
                             m, std::sqrt(std::max(0.0, g_iv_sq / double(g_iv_n) - m * m)), g_iv_max,
                             static_cast<unsigned long long>(g_iv_long), static_cast<unsigned long long>(g_iv_n),
                             static_cast<unsigned long long>(g_blk_n[1]), static_cast<unsigned long long>(g_blk_n[2]),
                             static_cast<unsigned long long>(g_blk_n[3]), static_cast<unsigned long long>(g_iv_long_k[1]),
                             static_cast<unsigned long long>(g_iv_long_k[0]), g_prom_n ? g_prom_ms / double(g_prom_n) : 0.0, g_prom_max);
                g_iv_long_k[0] = g_iv_long_k[1] = 0;
                g_prom_ms = g_prom_max = 0;
                g_prom_n = 0;
                g_iv_sum = g_iv_sq = g_iv_max = 0;
                g_iv_n = g_iv_long = 0;
                g_blk_n[1] = g_blk_n[2] = g_blk_n[3] = 0;
            }
            {
                std::uint64_t sn = 0, sl = 0;
                double sm = 0, sd = 0, sx = 0;
                aurora::gfx::take_screen_stats(sub_ms() * 1.5, &sn, &sl, &sm, &sd, &sx);
                if (sn != 0)
                    std::fprintf(s_f, "    pantalla: intervalo %.3f ms (desv %.3f, max %.2f), largos %llu de %llu | adelanto primer present %.2f ms (pairing %.2f, primero %.2f, intermedio %.2f) | emparejados antes %llu, al promover %llu (hash texturas antes %.2f ms)\n",
                                 sm, sd, sx, static_cast<unsigned long long>(sl), static_cast<unsigned long long>(sn),
                                 lead_ms(), g_cost_pair, g_cost_first, g_cost_again,
                                 static_cast<unsigned long long>(g_prepair_n), static_cast<unsigned long long>(g_inline_pair_n),
                                 g_cost_prehash);
                std::fprintf(s_f, "    primer present: sin hash antes %.2f ms x%.0f, con hash antes %.2f ms x%.0f\n",
                             g_fp_n[0] ? g_fp_ms[0] / g_fp_n[0] : 0.0, g_fp_n[0], g_fp_n[1] ? g_fp_ms[1] / g_fp_n[1] : 0.0, g_fp_n[1]);
                g_fp_ms[0] = g_fp_ms[1] = g_fp_n[0] = g_fp_n[1] = 0;
                g_prepair_n = g_inline_pair_n = 0;
            }
            if (g_acyc_n[0] + g_acyc_n[1] != 0) {  // SH_WCYC: ciclos del hilo render por present intermedio
                std::fprintf(s_f, "    again kcyc: par 0 %.1f x%llu | par 1 %.1f x%llu\n",
                             g_acyc_n[0] ? g_acyc[0] / 1000.0 / double(g_acyc_n[0]) : 0.0, g_acyc_n[0],
                             g_acyc_n[1] ? g_acyc[1] / 1000.0 / double(g_acyc_n[1]) : 0.0, g_acyc_n[1]);
                g_acyc[0] = g_acyc[1] = g_acyc_n[0] = g_acyc_n[1] = 0;
            }
            std::fflush(s_f);
        }
    }
}

inline void lerp_n(float* out, const float* a, const float* b, std::size_t n, float t) {
    for (std::size_t i = 0; i < n; ++i)
        out[i] = a[i] + (b[i] - a[i]) * t;
}

// Texture matrices: a scroll that wrapped (offset jumped back by a whole repeat) keeps the new value.
inline void lerp_wrap(float* out, const float* a, const float* b, std::size_t n, float t) {
    for (std::size_t i = 0; i < n; ++i)
        out[i] = std::fabs(b[i] - a[i]) > 0.5f ? b[i] : a[i] + (b[i] - a[i]) * t;
}

// out starts as a copy of b (the latest); blocks equal in both frames stay as they are. matrices_only:
// a borrowed partner (Entry::mprev), only its position/normal and projection matrices apply.
// Which blocks of blend() differ between a and b, found once per game frame (draw_first) instead of
// comparing ~1.8 KB of constants per draw in every present.
enum : std::uint32_t {
    kBmPn = 1u << 0,      // position/normal rows 0-5
    kBmPnLo = 1u << 1,    // rows 0-2
    kBmPnHi = 1u << 2,    // rows 3-5
    kBmClose = 1u << 3,   // rows 3-5 within 0.5 (matrices_only)
    kBmProj = 1u << 4,
    kBmTex = 1u << 5,
    kBmTm0 = 1u << 6,     // transform matrices rows 0-29
    kBmTm1 = 1u << 7,     // rows 30-63
    kBmLight = 1u << 8,   // + l: light l position/direction
};
std::uint32_t blend_mask(const gxc::VertexShaderConstants& a, const gxc::VertexShaderConstants& b) {
    const auto diff = [](const float* pa, const float* pb, std::size_t n) {
        return std::memcmp(pa, pb, n * sizeof(float)) != 0;
    };
    std::uint32_t m = 0;
    const bool lo = diff(&a.posnormalmatrix[0][0], &b.posnormalmatrix[0][0], 12);
    const bool hi = diff(&a.posnormalmatrix[3][0], &b.posnormalmatrix[3][0], 12);
    m |= (lo || hi) ? kBmPn : 0u;
    m |= lo ? kBmPnLo : 0u;
    m |= hi ? kBmPnHi : 0u;
    bool close = true;
    for (int k = 12; k < 24 && close; ++k)
        close = std::fabs((&a.posnormalmatrix[0][0])[k] - (&b.posnormalmatrix[0][0])[k]) < 0.5f;
    m |= close ? kBmClose : 0u;
    m |= diff(&a.projection[0][0], &b.projection[0][0], 16) ? kBmProj : 0u;
    m |= diff(&a.texmatrices[0][0], &b.texmatrices[0][0], 24 * 4) ? kBmTex : 0u;
    m |= diff(&a.transformmatrices[0][0], &b.transformmatrices[0][0], 30 * 4) ? kBmTm0 : 0u;
    m |= diff(&a.transformmatrices[30][0], &b.transformmatrices[30][0], 34 * 4) ? kBmTm1 : 0u;
    for (int l = 0; l < 8; ++l)
        m |= diff(a.lights[l].pos, b.lights[l].pos, 8) ? (kBmLight << l) : 0u;
    return m;
}

// blend() with the comparisons done (m = blend_mask(a, b)): the same lerps of the same blocks.
void blend_m(gxc::VertexShaderConstants& out, const gxc::VertexShaderConstants& a,
             const gxc::VertexShaderConstants& b, float t, bool matrices_only, std::uint32_t m) {
    if (!matrices_only) {
        if (m & kBmPn)
            lerp_n(&out.posnormalmatrix[0][0], &a.posnormalmatrix[0][0], &b.posnormalmatrix[0][0], 6 * 4, t);
    } else {
        if (m & kBmPnLo)
            lerp_n(&out.posnormalmatrix[0][0], &a.posnormalmatrix[0][0], &b.posnormalmatrix[0][0], 3 * 4, t);
        if ((m & kBmClose) && (m & kBmPnHi))
            lerp_n(&out.posnormalmatrix[3][0], &a.posnormalmatrix[3][0], &b.posnormalmatrix[3][0], 3 * 4, t);
    }
    if (m & kBmProj)
        lerp_n(&out.projection[0][0], &a.projection[0][0], &b.projection[0][0], 4 * 4, t);
    if (matrices_only)
        return;
    if (m & kBmTex)
        lerp_wrap(&out.texmatrices[0][0], &a.texmatrices[0][0], &b.texmatrices[0][0], 24 * 4, t);
    if (m & kBmTm0)
        lerp_n(&out.transformmatrices[0][0], &a.transformmatrices[0][0], &b.transformmatrices[0][0], 30 * 4, t);
    if (m & kBmTm1)
        lerp_wrap(&out.transformmatrices[30][0], &a.transformmatrices[30][0], &b.transformmatrices[30][0], 34 * 4, t);
    for (int l = 0; l < 8; ++l) {
        if (m & (kBmLight << l)) {
            lerp_n(out.lights[l].pos, a.lights[l].pos, b.lights[l].pos, 4, t);
            lerp_n(out.lights[l].dir, a.lights[l].dir, b.lights[l].dir, 4, t);
        }
    }
}

// The previous-frame draw an entry blends from: its partner, else a borrowed one (matrices only).
inline int blend_src(const Entry& e) { return e.prev >= 0 ? e.prev : e.mprev; }

// Entry::bm / fm for a draw drawn blended (draw_first, each head once per game frame).
void set_blend_masks(Entry& e) {
    const int s = blend_src(e);
    e.bm = s >= 0 ? blend_mask(g_prev->e[s].plan.constants, e.plan.constants) : 0u;
    e.fm = e.mfix >= 0 ? blend_mask(g_prev->e[e.mfix].plan.constants, e.plan.constants) : 0u;
}

// Blended at all: a partner, a borrowed one, or (3D draws with neither) the camera's motion.
inline bool blends(const Entry& e) { return blend_src(e) >= 0 || (g_cam_ok && e.blend && !e.copy); }

// No partner at all (a level piece whose key changed, with no paired draw sharing its matrices):
// it is taken as static and moved by the camera's motion, D^-1 applied to its latest matrices.
// Drawn at its latest matrices instead, it stood a frame of camera motion apart from the blended
// level around it: pieces jittering against each other while moving (#70).
void blend_static(gxc::VertexShaderConstants& out, const gxc::VertexShaderConstants& latest, float t) {
    const auto& c = latest.posnormalmatrix;
    const auto& d = g_cam_inv.m;
    float prev[6][4];
    for (int r = 0; r < 3; ++r) {
        for (int k = 0; k < 4; ++k)
            prev[r][k] = d[r][0] * c[0][k] + d[r][1] * c[1][k] + d[r][2] * c[2][k];
        prev[r][3] += d[r][3];
        // Normal matrix (rows 3-5): the rotation part only.
        for (int k = 0; k < 3; ++k)
            prev[3 + r][k] = d[r][0] * c[3][k] + d[r][1] * c[4][k] + d[r][2] * c[5][k];
        prev[3 + r][3] = c[3 + r][3];
    }
    lerp_n(&out.posnormalmatrix[0][0], &prev[0][0], &c[0][0], 6 * 4, t);
}

void blend_entry(gxc::VertexShaderConstants& out, const Entry& e, const gxc::VertexShaderConstants& latest, float t) {
    if (blend_src(e) < 0) {
        blend_static(out, latest, t);
        return;
    }
    blend_m(out, g_prev->e[blend_src(e)].plan.constants, latest, t, e.prev < 0, e.bm);
    if (e.mfix >= 0) {
        std::memcpy(out.posnormalmatrix, latest.posnormalmatrix, sizeof out.posnormalmatrix);
        std::memcpy(out.projection, latest.projection, sizeof out.projection);
        blend_m(out, g_prev->e[e.mfix].plan.constants, latest, t, true, e.fm);
    }
    if (e.rsnap) {  // the latest rotation (and normal matrix), the blended translation
        for (int r = 0; r < 3; ++r)
            std::memcpy(out.posnormalmatrix[r], latest.posnormalmatrix[r], 3 * sizeof(float));
        std::memcpy(out.posnormalmatrix[3], latest.posnormalmatrix[3], 12 * sizeof(float));
    }
}

// Meshes the game skins on the CPU (Vector's face and body in the Chaotix events): their vertices
// change every frame and the matrices only place the root, so blending the matrices left them at
// their latest shape while the rigid pieces drawn with them (pupils, eye whites) lagged a fraction
// of a frame behind: pupils hidden under the eyelids for a few frames while the head moved, pupils
// out of the body. Their partner's vertex positions and normals are blended instead.
constexpr std::size_t kNormalOff = gxc::kVertexNormalOffset / 4u;  // gxcore vertex layout
constexpr float kMorphJump = 8.f;  // a vertex moving more in one frame: another mesh, not blended
std::vector<float> g_lv;

// Sampled in pair_frames (Entry::smoved, set only for a draw paired with e.prev that moved); the index
// lists (long, out of cache) compared only for those.
bool morphs(const Entry& e) {
    if (e.copy || !e.blend || e.prev < 0 || e.rsnap || e.share || g_prev == nullptr || !e.smoved)
        return false;
    return g_prev->e[e.prev].plan.indices == e.plan.indices;
}

bool morph_verts(std::vector<float>& out, const Entry& e, float t) {
    const std::vector<float>& a = g_prev->e[e.prev].plan.vertices;
    const std::vector<float>& b = e.plan.vertices;
    out.assign(b.begin(), b.end());
    for (std::size_t k = 0; k < b.size(); k += gxc::kVertexFloats) {
        for (std::size_t q = 0; q < 3; ++q) {
            const float d = b[k + q] - a[k + q];
            if (!(std::fabs(d) <= kMorphJump))
                return false;
            out[k + q] = a[k + q] + d * t;
            out[k + kNormalOff + q] = a[k + kNormalOff + q] + (b[k + kNormalOff + q] - a[k + kNormalOff + q]) * t;
        }
    }
    return true;
}

// 3D draws are not merged by gxcore while interpolating (a grouping that changes from frame to
// frame left draws unpaired: cracks and flicker, #69). They are merged here, after pairing: a run
// of consecutive draws with the same state and constants whose previous-frame partners also share
// their constants (or that are all unpaired) blends to the same constants, so it is drawn as one.
// SH_INTERP_NO_MERGE=1 turns it off.
std::vector<float> g_mv;
std::vector<std::uint16_t> g_mi;

bool same_blend(const Entry& a, const Entry& b) {
    if (a.mfix != b.mfix || a.rsnap != b.rsnap)
        return false;
    if (a.prev < 0 || b.prev < 0)  // unpaired: the same borrowed matrices (or none)
        return a.prev < 0 && b.prev < 0 && a.mprev == b.mprev;
    const Entry& ea = g_prev->e[a.prev];
    const Entry& eb = g_prev->e[b.prev];
    if (ea.head >= 0 && ea.head == eb.head)  // drawn as one last frame: same constants
        return true;
    // mh hashes part of the constants (position rows, projection): different, they differ (no read of
    // the 2.3 KB of each, far apart in memory).
    return ea.mh == eb.mh && std::memcmp(&ea.plan.constants, &eb.plan.constants, sizeof ea.plan.constants) == 0;
}

// Entries after head that merge into it: the run's vertices/indices go to g_mv/g_mi. Returns the
// index after the run.
std::size_t merge_run(std::size_t head) {
    Entry& h = g_cur->e[head];
    std::size_t k = head + 1;
    if (h.morph)
        return k;
    std::uint32_t verts = h.plan.vertex_count;
    bool started = false;
    while (k < g_cur->n) {
        Entry& e = g_cur->e[k];
        // gxc::plans_mergeable(h.plan, e.plan) without comparing the plans again: every draw of the run
        // so far has h's state, so e has it when it has the state of the one before it (same_prev,
        // compared when recorded). Checked before same_blend (both must hold; it is the cheap one).
        const bool mergeable = h.plan.ok && e.plan.ok && e.same_prev &&
                               h.plan.vertices.size() == std::size_t(h.plan.vertex_count) * gxc::kVertexFloats &&
                               e.plan.vertices.size() == std::size_t(e.plan.vertex_count) * gxc::kVertexFloats &&
                               h.plan.vertex_count + e.plan.vertex_count <= 0xFFFEu;
        if (e.copy || !e.blend || e.morph || verts + e.plan.vertex_count > 0xFFFEu || !mergeable || !same_blend(h, e))
            break;
        if (!started) {
            started = true;
            g_mv.assign(h.plan.vertices.begin(), h.plan.vertices.end());
            g_mi.assign(h.plan.indices.begin(), h.plan.indices.end());
        }
        g_mv.insert(g_mv.end(), e.plan.vertices.begin(), e.plan.vertices.end());
        const std::size_t i0 = g_mi.size();
        g_mi.resize(i0 + e.plan.indices.size());
        for (std::size_t j = 0; j < e.plan.indices.size(); ++j)
            g_mi[i0 + j] = static_cast<std::uint16_t>(e.plan.indices[j] + verts);
        verts += e.plan.vertex_count;
        e.absorbed = true;
        e.head = static_cast<int>(head);
        ++g_merge_n;
        ++k;
    }
    return k;
}

// e mezcla a las mismas constantes VS que p con cualquier alpha (blend_entry con las mismas entradas).
// Las cabezas con morph suben sus vértices: nunca se reusan.
bool same_constants_of(int a, int b) {
    if ((a < 0) != (b < 0))
        return false;
    return a < 0 || a == b ||
           (g_prev->e[a].mh == g_prev->e[b].mh &&
            std::memcmp(&g_prev->e[a].plan.constants, &g_prev->e[b].plan.constants, sizeof(gxc::VertexShaderConstants)) == 0);
}
bool same_vs_blend(const Entry& p, const Entry& e) {
    if (e.morph || e.cap == nullptr || p.cap == nullptr || e.rsnap != p.rsnap || e.bm != p.bm || e.fm != p.fm ||
        (e.prev < 0) != (p.prev < 0) ||
        aurora::gfx::gxcore::capture_vs_offset(e.cap) != aurora::gfx::gxcore::capture_vs_offset(p.cap) ||
        aurora::gfx::gxcore::capture_vs_offset(e.cap) == UINT32_MAX)
        return false;
    if (e.mh != p.mh || std::memcmp(&e.plan.constants, &p.plan.constants, sizeof e.plan.constants) != 0)
        return false;
    return same_constants_of(blend_src(e), blend_src(p)) && same_constants_of(e.mfix, p.mfix);
}

// First present of a game frame: every draw submitted (its commands captured), moving draws with
// their blended constants.
void draw_first(float alpha) {
    g_cur->first_ok = false;
    if (!g_cur->valid || g_should_quit)
        return;
    if (!aurora_begin_frame()) {
        g_cur->mark = {};
        g_cur->first_ok = false;
        return;
    }
    const bool blend_on = alpha < 0.999f && !g_snap_frame && g_prev->valid;
    g_cur->first_blended = blend_on;
    static const bool s_no_merge = std::getenv("SH_INTERP_NO_MERGE") != nullptr;
    {
    for (std::size_t i = 0; i < g_cur->n; ++i) {
        Entry& e = g_cur->e[i];
        e.absorbed = false;
        e.morph = morphs(e);
        e.vlerp = false;
    }
    }
    g_cur->again.clear();
    aurora::gfx::gxcore::prehash_use(g_cur_prehashed);
    for (std::size_t i = 0; i < g_cur->n;) {
        Entry& e = g_cur->e[i];
        if (e.copy) {
            aurora::gfx::gxcore::copy_efb_to_texture(e.cmd);
            g_cur->again.push_back({static_cast<std::uint32_t>(i), 0});
            ++i;
            continue;
        }
        g_cur->again.push_back({static_cast<std::uint32_t>(i), static_cast<std::uint8_t>(blends(e) ? 2 : 1)});
        const std::size_t next = (!s_no_merge && e.blend) ? merge_run(i) : i + 1;
        const bool merged = next > i + 1;
        e.head = static_cast<int>(i);
        const std::uint32_t own_count = e.plan.vertex_count;
        if (merged) {  // the run's geometry in the head's plan for this submit
            e.plan.vertices.swap(g_mv);
            e.plan.indices.swap(g_mi);
            e.plan.vertex_count = static_cast<std::uint32_t>(e.plan.vertices.size() / gxc::kVertexFloats);
        }
        if (e.cap == nullptr)
            e.cap = aurora::gfx::gxcore::capture_new();
        aurora::gfx::gxcore::capture_begin(e.cap);
        if (blends(e))
            set_blend_masks(e);  // for this present and the in-between ones
        if (blend_on && blends(e)) {
            // Blended into a copy submitted in place of the plan's (the plan keeps the latest ones;
            // before: blended in the plan, then the latest copied back, 2.3 KB twice per draw).
            static gxc::VertexShaderConstants s_blended;
            s_blended = e.plan.constants;
            blend_entry(s_blended, e, e.plan.constants, alpha);
            e.vlerp = e.morph && morph_verts(g_lv, e, alpha);
            if (e.vlerp)
                e.plan.vertices.swap(g_lv);
            aurora::gfx::gxcore::submit_draw_plan_vs(e.plan, s_blended);
            if (e.vlerp)
                e.plan.vertices.swap(g_lv);
        } else {
            aurora::gfx::gxcore::submit_draw_plan(e.plan);
        }
        aurora::gfx::gxcore::capture_end();
        if (merged) {  // its own geometry back (g_mv/g_mi keep the run's capacity)
            e.plan.vertices.swap(g_mv);
            e.plan.indices.swap(g_mi);
            e.plan.vertex_count = own_count;
        }
        i = next;
    }
    aurora::gfx::gxcore::prehash_use(false);
    // Cabezas que mezclan a las mismas constantes VS que la cabeza mezclada anterior (la mayoría: las
    // piezas de un modelo, ~78 % en Ocean Palace): los presents intermedios reusan lo que subió esa en vez
    // de mezclar y subir otra vez. Mismas entradas a blend_entry: los mismos bytes con cualquier alpha.
    {
        const Entry* p = nullptr;
        for (const Frame::Again& a : g_cur->again) {
            if (a.kind != 2)
                continue;
            Entry& e = g_cur->e[a.i];
            e.vsame = p != nullptr && same_vs_blend(*p, e);
            p = &e;
        }
    }
    if (g_cur->flat == nullptr)
        g_cur->flat = aurora::gfx::gxcore::capture_flat_new();
    aurora::gfx::gxcore::capture_flat_clear(g_cur->flat);
    {
        std::uint32_t pos = 0;
        g_cur->again_pushes = g_cur->again_morph = 0;
        for (Frame::Again& a : g_cur->again) {
            a.how = 0;
            if (a.kind == 0)
                continue;
            const Entry& e = g_cur->e[a.i];
            if (a.kind == 2) {
                ++g_cur->again_pushes;
                if (e.morph || e.vlerp)
                    g_cur->again_morph += e.plan.vertices.size() * sizeof(float);
            }
            a.how = (a.kind == 1 || e.vsame) ? 1 : 2;
            a.fb = pos;
            a.fe = pos = aurora::gfx::gxcore::capture_flat_append(g_cur->flat, e.cap);
        }
    }
    g_cur->mark = aurora::gfx::geometry_mark();
    g_cur->first_ok = true;
    g_cur_bind_gen = aurora::gfx::bind_group_generation();
    aurora_end_frame();
    ++g_presents;
    static const bool s_dbg = std::getenv("SH_INTERP_DBG") != nullptr;
    if (s_dbg && g_frames >= 600 && g_frames < 606) {
        unsigned moving = 0;
        for (std::size_t i = 0; i < g_cur->n; ++i) {
            const Entry& e = g_cur->e[i];
            if (!e.copy && e.prev >= 0 &&
                std::memcmp(&e.plan.constants.posnormalmatrix, &g_prev->e[e.prev].plan.constants.posnormalmatrix,
                            sizeof(e.plan.constants.posnormalmatrix)) != 0)
                ++moving;
        }
        static FILE* f = std::fopen("interp_dbg.log", "w");
        if (f != nullptr) {
            std::fprintf(f, "frame %llu first alpha %.3f blend_on %d moving %u period %.2f snap %d\n",
                         static_cast<unsigned long long>(g_frames), alpha, blend_on ? 1 : 0, moving, g_period_ms,
                         g_snap_frame ? 1 : 0);
            std::fflush(f);
        }
    }
    // The next presents of this game frame bind the same textures: no new texel hashing.
    aurora::gfx::g_texHashHold = true;
}

// Later presents of the same game frame: the captured commands again, geometry kept on the GPU,
// only the moving draws' vertex constants uploaded.
void draw_again(float alpha) {
    if (!g_cur->valid || g_should_quit)
        return;
    if (!g_cur->first_ok) {
        ++g_skip_empty;
        return;
    }
    // The bind group cache was cleared since the capture (resolution / aspect change resizes the
    // frame buffer): its ids are gone. Wait for the next game frame (it hung the renderer, #66).
    if (aurora::gfx::bind_group_generation() != g_cur_bind_gen) {
        ++g_skip_stale;
        return;
    }
    // The kept bytes plus this present's new vertex constants must fit the per-frame buffers (team
    // select: big kept uniforms, every draw moving); else skip this in-between frame.
    const bool blend_on_est = alpha < 0.999f && !g_snap_frame && g_prev->valid;
    // SH_INTERP_VS_REUSE=0: se recorren todas las entradas y cada cabeza que mezcla se mezcla y se sube,
    // como antes; =2 (verificación): uno y otro camino en presents alternos.
    static const int s_list_mode = [] {
        const char* v = std::getenv("SH_INTERP_VS_REUSE");
        return v != nullptr ? std::atoi(v) : 1;
    }();
    const bool use_list = s_list_mode == 1 || (s_list_mode == 2 && (g_presents & 1u) != 0);
    std::uint64_t pushes = 0, morph_bytes = 0;
    if (use_list) {
        if (blend_on_est || g_cur->first_blended) {
            pushes = g_cur->again_pushes;
            morph_bytes = g_cur->again_morph;
        }
    } else {
        for (std::size_t i = 0; i < g_cur->n; ++i) {
            const Entry& e = g_cur->e[i];
            if (!e.copy && !e.absorbed && blends(e) && (blend_on_est || g_cur->first_blended)) {
                ++pushes;
                if (e.morph || e.vlerp)
                    morph_bytes += e.plan.vertices.size() * sizeof(float);
            }
        }
    }
    constexpr std::uint64_t kMargin = 4ull << 20;  // EFB copies, overlay, end-of-frame padding
    if (g_cur->mark.uniforms + pushes * 2560ull + kMargin > aurora::gfx::UniformBufferSize ||
        g_cur->mark.verts + morph_bytes + kMargin > aurora::gfx::VertexBufferSize ||
        g_cur->mark.indices + kMargin > aurora::gfx::IndexBufferSize ||
        g_cur->mark.storage + kMargin > aurora::gfx::StorageBufferSize) {
        ++g_skipped_full;
        return;
    }
    aurora_light_present(true);  // an empty ImGui frame may be skipped (aurora.cpp)
    const bool begun = aurora_begin_frame();
    aurora_light_present(false);
    if (!begun) {
        ++g_skip_begin;
        return;
    }
    aurora::gfx::keep_geometry(g_cur->mark);
    const bool blend_on = alpha < 0.999f && !g_snap_frame && g_prev->valid;
    static gxc::VertexShaderConstants vs;
    if (use_list) {
        // Los mismos draws, en el mismo orden y con los mismos bytes que el recorrido de abajo.
        // SH_INTERP_FLAT (1 por defecto): las cabezas sin mezclar y las que reusan constantes se repiten
        // desde la copia seguida de sus draws, sin leer la entrada; 0 = desde cada captura, como antes;
        // 2 = uno u otro según la paridad del present (verificación).
        static const int s_flat = [] {
            const char* v = std::getenv("SH_INTERP_FLAT");
            return v != nullptr ? std::atoi(v) : 1;
        }();
        const aurora::gfx::gxcore::CaptureFlat* flat =
            (s_flat == 1 || (s_flat == 2 && (g_presents & 1u) != 0)) ? g_cur->flat : nullptr;
        for (const Frame::Again& a : g_cur->again) {
            if (flat != nullptr && a.how == 1) {
                if (a.kind == 1) {
                    aurora::gfx::gxcore::capture_flat_replay(flat, a.fb, a.fe, nullptr);
                    continue;
                }
                if (blend_on) {
                    aurora::gfx::gxcore::capture_flat_replay_reuse(flat, a.fb, a.fe, &vs);
                    continue;
                }
            }
            Entry& e = g_cur->e[a.i];
            // SH_INTERP_FLAT_BLEND (1 por defecto): las cabezas que mezclan también repiten sus draws desde la
            // copia seguida (las constantes siguen saliendo de la entrada); 0 = desde su captura; 2 = alterna.
            static const int s_fblend = [] {
                const char* v = std::getenv("SH_INTERP_FLAT_BLEND");
                return v != nullptr ? std::atoi(v) : 1;
            }();
            const bool fb2 = g_cur->flat != nullptr && a.how == 2 &&
                             (s_fblend == 1 || (s_fblend == 2 && (g_presents & 1u) != 0));
            const auto replay = [&](const gxc::VertexShaderConstants* c) {
                if (fb2)
                    aurora::gfx::gxcore::capture_flat_replay(g_cur->flat, a.fb, a.fe, c);
                else
                    aurora::gfx::gxcore::capture_replay(e.cap, c);
            };
            if (a.kind == 0) {
                aurora::gfx::gxcore::copy_efb_to_texture(e.cmd);
                continue;
            }
            if (a.kind == 1) {
                aurora::gfx::gxcore::capture_replay(e.cap, nullptr);
                continue;
            }
            if (e.vsame && (blend_on || g_cur->first_blended)) {
                // vs (blend_on) o las constantes últimas de e: los bytes que subió la cabeza anterior.
                aurora::gfx::gxcore::capture_replay_reuse(e.cap, blend_on ? &vs : &e.plan.constants);
                continue;
            }
            if (blend_on) {
                vs = e.plan.constants;
                blend_entry(vs, e, e.plan.constants, alpha);
                if (e.morph && morph_verts(g_lv, e, alpha))
                    aurora::gfx::gxcore::capture_replay_verts(e.cap, &vs, g_lv.data(), g_lv.size());
                else if (e.vlerp)
                    aurora::gfx::gxcore::capture_replay_verts(e.cap, &vs, e.plan.vertices.data(), e.plan.vertices.size());
                else
                    replay(&vs);
            } else if (g_cur->first_blended) {
                if (e.vlerp)
                    aurora::gfx::gxcore::capture_replay_verts(e.cap, &e.plan.constants, e.plan.vertices.data(),
                                                              e.plan.vertices.size());
                else
                    replay(&e.plan.constants);
            } else {
                replay(nullptr);
            }
        }
        aurora_end_frame();
        ++g_presents;
        return;
    }
    for (std::size_t i = 0; i < g_cur->n; ++i) {
        Entry& e = g_cur->e[i];
        if (e.copy) {
            aurora::gfx::gxcore::copy_efb_to_texture(e.cmd);
            continue;
        }
        if (e.cap == nullptr || e.absorbed)
            continue;
        if (blend_on && blends(e)) {
            vs = e.plan.constants;
            blend_entry(vs, e, e.plan.constants, alpha);
            if (e.morph && morph_verts(g_lv, e, alpha))
                aurora::gfx::gxcore::capture_replay_verts(e.cap, &vs, g_lv.data(), g_lv.size());
            else if (e.vlerp)
                aurora::gfx::gxcore::capture_replay_verts(e.cap, &vs, e.plan.vertices.data(), e.plan.vertices.size());
            else
                aurora::gfx::gxcore::capture_replay(e.cap, &vs);
        } else if (blends(e) && g_cur->first_blended) {
            // The captured uniforms (and blended vertices) hold the first present's blend: the latest now.
            if (e.vlerp)
                aurora::gfx::gxcore::capture_replay_verts(e.cap, &e.plan.constants, e.plan.vertices.data(),
                                                          e.plan.vertices.size());
            else
                aurora::gfx::gxcore::capture_replay(e.cap, &e.plan.constants);
        } else {
            aurora::gfx::gxcore::capture_replay(e.cap, nullptr);
        }
    }
    aurora_end_frame();
    ++g_presents;
}

double ms_between(Clock::time_point a, Clock::time_point b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

double sub_ms() { return 1000.0 / static_cast<double>(g_rate); }
bool cadence_off() {
    static const bool off = [] { const char* e = std::getenv("SH_INTERP_CADENCE"); return e != nullptr && *e == '0'; }();
    return off;
}
// Cadence paces by FIFO back-pressure: it needs the rate to be the display's refresh. Below it (120
// on a 180 Hz screen) nothing holds the ticks back: each game frame's presents went out in a burst
// and then waited for the next frame (uneven, stuttering). There the steady clock is used. Refresh
// unknown (0): cadence, as before.
bool cadence_fits() { return !g_uncapped && (g_display_hz < 30 || g_rate + 2 >= g_display_hz); }
// Presents per game frame in integer cadence mode, 0 when the rate is not a whole multiple of 60.
int cadence_k() {
    return !cadence_off() && cadence_fits() && g_rate % 60 == 0 ? g_rate / 60 : 0;
}
// Fractional cadence for non-multiple rates (144, 165): paces by FIFO like integer cadence, but the
// blend advances by 60/rate per present and a game frame gets a variable number of presents.
bool cadence_frac() { return !cadence_off() && cadence_fits() && g_rate > 60 && g_rate % 60 != 0; }
// Either cadence path active (vs the jittery clock, SH_INTERP_CADENCE=0).
bool cadence_on() { return cadence_k() != 0 || cadence_frac(); }

// Lead of a game frame's first present on the clock (no cadence). It costs more than an in-between one
// (pairing the new frame, all its draws: 3.3 against 0.6 ms on 4 E-cores in Power Plant), so it reached
// the screen that much after its tick and the next one on time: 9.7 / 2.8 ms intervals at 165 instead of
// 6.1. It starts early by the measured difference; its blend is still the one for its tick.
// SH_INTERP_LEAD=0: off (A/B).
double lead_ms() {
    static const bool off = [] { const char* e = std::getenv("SH_INTERP_LEAD"); return e != nullptr && *e == '0'; }();
    if (off || g_rate == 0 || cadence_on())
        return 0.0;
    // Pairing only when the next frame has not been paired ahead (pre_pair).
    return std::clamp((g_pre != nullptr ? 0.0 : g_cost_pair) + g_cost_first - g_cost_again, 0.0, sub_ms() * 0.75);
}
std::chrono::microseconds lead_us() { return std::chrono::microseconds(static_cast<long long>(lead_ms() * 1000.0)); }
std::chrono::microseconds sub_us() { return std::chrono::microseconds(static_cast<long long>(sub_ms() * 1000.0)); }

}  // namespace

// The presents a second really used. Linux: never more than the display's refresh. Interpolation
// forces FIFO vsync, so the display takes at most one image per refresh; asking more (240 on a 180 Hz
// screen) gave cadence k = 4 at 180 presents/s: each game frame held 4 refreshes (22 ms) and every
// 4th frame skipped to catch up, the picture running at 3/4 speed with a jump (the "slow motion",
// FPS counter stuck at 180). Limited, 240 on 180 Hz runs k = 3; on a 60 Hz screen interpolation is
// off. Windows too (2026-12-07): with interpolation's forced vsync its presents stop at the refresh
// as well (120 asked on a 59 Hz screen: 60 presents/s, the pace guard then cut to 60 after a few
// seconds, "stuck at 60"). SH_INTERP_NOLIMIT=1: off.
// Rates above the refresh (2026-12-08): with the user's vsync off and a non-blocking present mode
// (mailbox, else immediate) the rate is kept, not limited: presents go out on the steady clock at the
// asked rate (180 on a 59 or 144 Hz screen: 180 presents/s) and the display shows the latest at each
// refresh, its blend matching the moment it was drawn (at most one present period, 5.6 ms at 180,
// away from the refresh). Below the refresh the same (120 on 144 Hz: under FIFO the clock lost ticks).
// FIFO + cadence stays for rates at the refresh (+-2; 180 on 180 Hz: mailbox there drifted against the
// refreshes, an image dropped or shown twice now and then). With vsync on (or no such mode) the old
// limit to the refresh applies.
void update_rate() {
    int r = g_req_rate;
    static const bool nolimit = std::getenv("SH_INTERP_NOLIMIT") != nullptr;
    static const bool nouncap = [] { const char* e = std::getenv("SH_INTERP_UNCAP"); return e != nullptr && *e == '0'; }();
    g_free_present = aurora_uncapped_present();
    const bool free_present = g_free_present && !nouncap;
    if (!nolimit && !free_present && g_display_hz >= 30 && r > g_display_hz)
        r = g_display_hz;
    if (g_cap_rate > 0 && r > g_cap_rate)
        r = g_cap_rate;
    if (g_starved)
        r = 0;
    g_rate = r > 60 ? r : 0;
    // Below the refresh too (120 on 144 Hz): under FIFO the steady clock fought the vblank waits and
    // lost ticks (the counter at 108 for 120 asked, user 2026-12-08); without vsync it keeps the rate.
    g_uncapped = free_present && g_rate > 60 && g_display_hz >= 30 &&
                 (g_rate > g_display_hz + 2 || g_rate + 2 < g_display_hz);
}

void note_display_hz(int hz) {
    if (hz == g_display_hz) {
        if (aurora_uncapped_present() != g_free_present)  // vsync option changed
            update_rate();
        return;
    }
    g_display_hz = hz;
    g_cap_rate = 0;  // another screen: measure again
    update_rate();
}

bool needs_vsync() { return g_active && !g_uncapped; }

namespace {
void pace_note(const char* fmt, double a, double b, double c) {
    std::snprintf(g_note, sizeof g_note, fmt, a, b, c);
    g_note_ready.store(1, std::memory_order_release);
}

// Pace guard (#96, Steam Deck report: the cutscenes before a level out of step with their voices
// above 60 FPS). Each in-between image draws the whole frame again. A GPU that cannot keep up holds
// the render thread and the game thread waits for it: the game ran below its 60 Hz while the sound
// kept real time (Linux, software GL, 120 asked: 22-62 presents/s and the game at ~30 frames/s; at 60
// the same machine kept the game at full speed). And a display slower than the asked rate (refresh
// unknown, e.g. Xvfb or a nested compositor) gives fewer presents than the cadence needs: frames cut,
// the picture skipping. Judged once a second from the frames' arrival (stall-free seconds only):
// the game under 54 frames/s for 3 seconds in a row turns interpolation off until the rate is asked
// again (next level); presents under 90 % of the cadence's need for 2 seconds cap the rate at the
// measured one (60 or less: off).
void pace_guard(Clock::time_point now) {
    static Clock::time_point s_t0{}, s_last{};
    static unsigned s_frames = 0, s_slow = 0, s_good = 0, s_warm = 0;
    static std::uint64_t s_p0 = 0;
    static bool s_stall = false;
    // Off by default (user 2026-12-09: "defaults to 60 after a lag, which is NOT GOOD"; 0.9.5 dropped
    // 144 -> 108 on a 144 Hz screen and the picture fell apart): the rate the user picked is kept,
    // whatever happens. SH_INTERP_GUARD=1 turns the guard back on (weak GPUs, #96, tests).
    static const bool s_off = [] { const char* e = std::getenv("SH_INTERP_GUARD"); return e == nullptr || *e != '1'; }();
    if (g_req_rate > 60 && g_starved && g_trip_at != Clock::time_point{} &&
        ms_between(g_trip_at, now) > 10000.0 * static_cast<double>(1 << std::min(std::max(g_trips - 1, 0), 4))) {
        g_starved = false;
        g_cap_rate = 0;
        g_trip_at = Clock::time_point{};
        update_rate();
        pace_note("interpolacion: reintento a %.0f (%.0f avisos)", static_cast<double>(g_rate),
                  static_cast<double>(g_trips), 0.0);
    }
    if (g_rate <= 60 || s_off) {
        s_t0 = s_last = Clock::time_point{};
        s_slow = s_good = 0;
        return;
    }
    if (s_last != Clock::time_point{}) {
        const double gap = ms_between(s_last, now);
        if (gap > 250.0)
            s_t0 = Clock::time_point{};  // loading: start over
        else if (gap > 50.0)
            s_stall = true;
    }
    s_last = now;
    if (s_t0 == Clock::time_point{}) {
        s_t0 = now;
        s_frames = 0;
        s_p0 = g_presents;
        s_stall = false;
        s_slow = 0;
        s_warm = 5;  // level start / after a load: pipelines and textures still coming, not judged
        return;
    }
    ++s_frames;
    const double secs = ms_between(s_t0, now) * 1e-3;
    if (secs < 1.0)
        return;
    const double fps = static_cast<double>(s_frames) / secs;
    const double pps = static_cast<double>(g_presents - s_p0) / secs;
    const bool stall = s_stall;
    s_t0 = now;
    s_frames = 0;
    s_p0 = g_presents;
    s_stall = false;
    if (s_warm > 0) {
        --s_warm;
        return;
    }
    if (stall)  // a hitch (pipelines, disc) in this second: not judged
        return;
    // No long locks (user 2026-12-08: "que nunca se bloquee abajo"; paused at 240, 66 presents/s
    // capped it to 60 until the next level). Fewer presents than asked is not judged any more: they go
    // out as the PC can (a paused or static picture gives fewer). Only the game slowing counts: under
    // 54 frames/s for 5 seconds (not the first 5 after a load) lowers the rate by a quarter (not below
    // 72); good seconds raise it again (a quarter of the asked rate every 2 s, up to the rate that
    // slowed it only after 20 s). Still slow at 72: off, retried after 10 s (#96, a GPU that cannot
    // draw the in-between frames). With vsync on no lower rate: under FIFO only the refresh paces
    // right (0.9.5: 144 -> 108 on a 144 Hz screen, the picture falling apart; user 2026-12-09), so
    // there it goes straight to off and retries.
    if (fps < 54.0) {
        s_good = 0;
        if (++s_slow >= 5) {
            s_slow = 0;
            g_fail_rate = g_rate;
            if (g_rate > 72 && g_free_present) {
                g_cap_rate = std::max(72, g_rate * 3 / 4);
                pace_note("interpolacion: juego a %.0f frames/s, ritmo %.0f -> %.0f", fps, static_cast<double>(g_rate),
                          static_cast<double>(g_cap_rate));
                update_rate();
                return;
            }
            g_starved = true;
            g_trip_at = now;
            ++g_trips;
            pace_note("interpolacion desactivada: juego a %.0f frames/s (pedido %.0f, %.0f presents/s)", fps,
                      static_cast<double>(g_req_rate), pps);
            update_rate();
        }
        return;
    }
    s_slow = 0;
    if (g_cap_rate > 0 && fps >= 58.0) {
        ++s_good;
        int next = g_cap_rate + std::max(12, g_req_rate / 4);
        bool risky = g_fail_rate > 0 && next >= g_fail_rate;  // back up to the rate that slowed it
        if (risky && g_cap_rate + 1 < g_fail_rate) {  // just under it first
            next = g_fail_rate - 1;
            risky = false;
        }
        if (s_good < (risky ? 20u : 2u))
            return;
        s_good = 0;
        g_cap_rate = next >= g_req_rate ? 0 : next;
        update_rate();
    }
}
}  // namespace

bool wanted() { return g_rate > 60; }
bool active() { return g_active; }
bool odd_frame() { return (g_frames & 1u) != 0; }
bool threaded() { return g_threaded; }
void set_threaded(bool on) { g_threaded = on; }
unsigned long long presents() { return g_presents; }

void set_active(bool on) {
    if (on == g_active)
        return;
    std::unique_lock glk(gx_aurora::gfx_mutex(), std::defer_lock);
    if (g_threaded)
        gx_aurora::lock_gfx_pumping(glk);  // not while the present thread draws
    std::lock_guard flk(g_fmx);
    g_active = on;
    // A held texel hash (set after a game frame's first present, cleared at the next one) must not
    // outlive interpolation: left set when a level at > 60 FPS ends, every later frame reused the
    // old hashes, so textures rewritten in place (FMV frames, the story ending's CGI) never changed:
    // black / stale video and wrong textures (#108).
    aurora::gfx::g_texHashHold = false;
    for (Frame& f : g_f) {
        f.n = 0;
        f.ns = 0;
        f.valid = false;
    }
    g_rec = &g_f[0];
    g_cur = &g_f[1];
    g_prev = &g_f[2];
    g_spare = &g_f[3];
    g_spare2 = &g_f[4];
    g_pend = nullptr;
    g_pre = nullptr;
    g_pre_with = nullptr;
    g_ready_n = 0;
    g_done = true;
    g_step = 0;
    g_fstep = 0.0;
    g_carry = 0.0;
}

namespace {
// Text sheets (subtitles, hints, dialogue): C4/C8, square 256/512. The game rewrites them when the
// text changes (the 512 atlas holds only the letters on screen; the 256 font pages are swapped in).
// The plan points at guest memory and its texels are read when it is drawn: a recorded frame is drawn
// up to a game frame later, by then holding the next line's letters (subtitles jumbled at each new
// line above 60 FPS, #96). Their texels (and palette) are copied when the frame is recorded.
bool text_sheet(std::uint32_t format, std::uint32_t w, std::uint32_t h) {
    return (format == 8u || format == 9u) && w == h && (w == 256u || w == 512u);
}

const void* snap_bytes(Frame& f, const void* src, std::uint32_t len) {
    if (src == nullptr || len == 0u)
        return src;
    for (std::size_t i = 0; i < f.ns; ++i)
        if (f.snaps[i].src == src && f.snaps[i].len == len)
            return f.snaps[i].bytes.data();
    if (f.ns == f.snaps.size())
        f.snaps.emplace_back();
    Snap& s = f.snaps[f.ns++];
    s.src = src;
    s.len = len;
    const auto* b = static_cast<const std::uint8_t*>(src);
    s.bytes.assign(b, b + len);
    return s.bytes.data();  // the buffer stays put when snaps grows (vectors move their storage)
}

template <class T>
void snap_one(Frame& f, std::uint32_t format, std::uint32_t w, std::uint32_t h, T& data, std::uint32_t& available,
              T& tlut_data, std::uint32_t& tlut_available, std::uint32_t tlut_entries) {
    if (data == nullptr || !text_sheet(format, w, h))
        return;
    const std::uint32_t need = format == 9u ? w * h : w * h / 2u;
    available = std::min(available, need);
    data = snap_bytes(f, data, available);
    if (tlut_data != nullptr) {
        tlut_available = std::min(tlut_available, std::max(tlut_entries, 16u) * 2u);
        tlut_data = snap_bytes(f, tlut_data, tlut_available);
    }
}

void snap_textures(Frame& f, gxc::DrawPlan& p) {
    if (p.has_texture)
        snap_one(f, p.tex_format, p.tex_width, p.tex_height, p.tex_data, p.tex_available, p.tlut_data,
                 p.tlut_available, p.tlut_entries);
    for (std::uint32_t t = 0; t < 8u; ++t) {
        if ((p.texmap_mask >> t & 1u) == 0u || !p.textures[t].valid)
            continue;
        auto& x = p.textures[t];
        snap_one(f, x.format, x.width, x.height, x.data, x.available, x.tlut_data, x.tlut_available, x.tlut_entries);
    }
}
}  // namespace

void record_plan(const gxc::DrawPlan& plan) {
    Frame& f = *g_rec;
    if (f.n == f.e.size())
        f.e.emplace_back();
    Entry& e = f.e[f.n++];
    e.copy = false;
    e.blend = !plan.ui_2d && plan.opt_role == 0 && plan.sub_pass == 0 && !plan.flat_text;
    e.key = e.blend ? draw_key(plan) : 0;  // before its vertices move
    e.prev = -1;
    e.mprev = -1;
    e.mfix = -1;
    e.rsnap = false;
    e.head = -1;
    // Take the plan's vertex/index vectors (the sink recycles them right after this call) and hand
    // it ours back, so nothing is copied and both keep their capacity.
    if (plan.opt_role != 0) {
        e.plan = plan;  // options-screen art: the sink may still use it after this call
    } else {
    auto& src = const_cast<gxc::DrawPlan&>(plan);
    std::vector<float> v = std::move(e.plan.vertices);
    std::vector<std::uint16_t> ix = std::move(e.plan.indices);
    e.plan = std::move(src);
    src.vertices = std::move(v);
    src.indices = std::move(ix);
    src.vertices.clear();
    src.indices.clear();
    }
    snap_textures(f, e.plan);
    // Compared here while both plans are still in cache (merge_run used to compare them cold).
    e.same_prev = e.blend && f.n >= 2 && !f.e[f.n - 2].copy && f.e[f.n - 2].blend &&
                  gxc::plans_same_state(f.e[f.n - 2].plan, e.plan);
    e.mh = mtx_hash(e.plan.constants);
    pose_of(e.plan, e.pose);
    vertex_fingerprints(e);
}

void record_copy(const gxc::EfbCopyCommand& cmd) {
    Frame& f = *g_rec;
    if (f.n == f.e.size())
        f.e.emplace_back();
    Entry& e = f.e[f.n++];
    e.copy = true;
    e.blend = false;
    e.cmd = cmd;
    e.prev = -1;
}

void note_retrace(std::int64_t steady_ns) { g_retrace_ns = steady_ns; }

// The pending frame becomes the one shown (blended from the previous one).
// Present thread, in the slack after a present: takes the pending frame and pairs it with the shown one
// ahead of its time. Paired at its promote, the pairing (1-1.9 ms on 4 slow cores) delayed the tick it
// fell before: a long screen interval, then a short one. The shown frame keeps blending with its own
// camera estimate and cut flag; the new frame's wait in g_pre_ps until its promote.
void pre_pair() {
    if (g_pre != nullptr || !g_cur->valid)
        return;
    {
        std::unique_lock lk(g_fmx, std::defer_lock);
        if (g_threaded)
            lk.lock();
        if (g_pend == nullptr)
            return;
        g_pre = g_pend;
        g_pend = nullptr;
    }
    const Clock::time_point t0 = Clock::now();
    const PairState shown = pair_state();
    Frame* const cur = g_cur;
    Frame* const prev = g_prev;
    g_prev = cur;
    g_cur = g_pre;
    pair_frames();
    g_pre_ps = pair_state();
    g_pre_with = cur;
    g_cur = cur;
    g_prev = prev;
    set_pair_state(shown);
    g_cost_pair += (ms_between(t0, Clock::now()) - g_cost_pair) * 0.1;
    g_pre_hashed = false;
    ++g_prepair_n;
}

// newest: g_pend is due too (or nothing paired ahead): it is shown, the one paired ahead dropped (the
// renderer ahead of the presents, as a pending frame replaced in frame_complete).
void promote(bool newest = true) {
    bool paired = false, g_pre_hashed_taken = false;
    {
        std::unique_lock lk(g_fmx, std::defer_lock);
        if (g_threaded)
            lk.lock();
        if (!g_done && g_cur->valid)
            ++g_cut_n;
        Frame* old = g_prev;
        g_prev = g_cur;
        Frame* next = g_pre;
        if (g_pend != nullptr && (newest || next == nullptr)) {
            if (next != nullptr) {
                next->n = 0;
                next->ns = 0;
                next->valid = false;
                give_spare(next);
                ++g_drop_n;
            }
            next = g_pend;
            g_pend = nullptr;
        } else {
            paired = g_pre_with == g_prev;
        }
        g_pre_hashed_taken = next == g_pre && g_pre_hashed;
        g_pre = nullptr;
        g_pre_with = nullptr;
        g_pre_hashed = false;
        g_cur = next;
        old->n = 0;
        old->ns = 0;
        old->valid = false;
        give_spare(old);
    }
    double gap = 1000.0 / 60.0;
    if (g_prev->valid) {
        gap = ms_between(g_prev->at, g_cur->at);
        if (gap > 8.0 && gap < 40.0)
            g_period_ms += (gap - g_period_ms) * 0.125;  // informative (log); the blend uses kPeriodMs
    }
    g_cur_prehashed = paired && g_pre_hashed_taken;
    if (paired) {
        set_pair_state(g_pre_ps);
    } else {
        const Clock::time_point t0 = Clock::now();
        pair_frames();
        g_cost_pair += (ms_between(t0, Clock::now()) - g_cost_pair) * 0.1;
        ++g_inline_pair_n;
    }
    if (!g_prev->valid || gap > 50.0) {
        // First frame or a long gap (loading, stall): nothing to blend from.
        g_snap_frame = true;
    }
    aurora::gfx::g_texHashHold = false;
    g_first_pending = true;
    g_done = false;
    g_step = 0;
    g_fstep = g_carry;  // continue the fractional cadence from where the last frame overshot
    g_carry = 0.0;
}

// Present of a game frame: the recorded frame waits for its time (its retrace + g_lat_ms: the
// latest a frame has arrived lately, so nearly all are in time), then is shown on a tick.
void frame_complete() {
    const Clock::time_point now = Clock::now();
    pace_guard(now);
    Clock::time_point at = now;
    const std::int64_t now_ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
    const double ready = g_retrace_ns != 0 ? static_cast<double>(now_ns - g_retrace_ns) * 1e-6 : -1.0;
    if (ready >= 0.0 && ready < 33.0) {
        g_ready[g_ready_n++ & 63u] = static_cast<float>(ready);
        const unsigned n = std::min(g_ready_n, 64u);
        float sorted[64];
        std::copy(g_ready, g_ready + n, sorted);
        const unsigned k = n - 1 - n / 16;  // ~95th percentile
        std::nth_element(sorted, sorted + k, sorted + n);
        // Rises at once, falls slowly: a steady timeline.
        const double want = std::min(static_cast<double>(sorted[k]) + 0.5, 15.0);
        g_lat_ms = want > g_lat_ms ? want : g_lat_ms + (want - g_lat_ms) * 0.02;
        at = Clock::time_point(std::chrono::duration_cast<Clock::duration>(
            std::chrono::nanoseconds(g_retrace_ns + static_cast<std::int64_t>(g_lat_ms * 1e6))));
        if (at < now) {
            at = now;
            ++g_late_n;
        }
    }
    if (g_threaded) {
        // Hand the frame to the present thread and go on parsing (the game waits on this thread). The last
        // one still pending (presents a whole game frame behind): this one replaces it and the skipped one
        // is recorded over, so parsing never waits on the presents.
        {
            std::lock_guard lk(g_fmx);
            if (g_pend != nullptr) {
                ++g_drop_n;
                std::swap(g_pend, g_rec);
            } else {
                g_pend = g_rec;
                g_rec = take_spare();
            }
            g_pend->valid = true;
            g_pend->at = at;
            g_rec->n = 0;
            g_rec->ns = 0;
            g_rec->valid = false;
        }
        gx_aurora::present_wake();
        return;
    }
    if (g_pend != nullptr || g_pre != nullptr)  // the previous one still waiting (renderer behind): show it now
        promote(g_pend != nullptr);
    g_pend = g_rec;
    g_pend->valid = true;
    g_pend->at = at;
    g_rec = take_spare();
    g_rec->n = 0;
    g_rec->ns = 0;
    g_rec->valid = false;
    pump();
}

// Render thread, between FIFO chunks: presents on a steady clock of g_rate ticks per second, each
// showing the latest game frames blended at that moment (one game frame behind).
void pump_body();

// Pairs the pending frame ahead (pre_pair) when it fits before the next tick. Not while the shown
// frame's first present is still to come (that goes first). SH_INTERP_PREPAIR=0: off (A/B).
void try_pre_pair() {
    static const bool s_off = [] { const char* e = std::getenv("SH_INTERP_PREPAIR"); return e != nullptr && *e == '0'; }();
    // Cadence too: a 26 presents/s run under Linux/Xvfb (cadence) was the test machine (WSL with a full
    // disk); three interleaved A/B pairs there were even (109 vs 109 presents/s, fewer full-slot skips).
    if (s_off || !g_cur->valid || g_first_pending)
        return;
    // Nothing to present before the new frame (cadence waiting for it): any time is slack.
    const bool waiting = g_done && !(g_uncapped && !cadence_on());
    if (g_pre != nullptr) {
        // Paired: its textures' texel hashes next, in a slack of their own (its first present takes them).
        static const bool s_nohash = [] { const char* e = std::getenv("SH_INTERP_PREHASH"); return e != nullptr && *e == '0'; }();
        if (g_pre_hashed || s_nohash ||
            !(waiting || Clock::now() + std::chrono::microseconds(static_cast<long long>(g_cost_prehash * 1250.0 + 200.0)) <= g_next))
            return;
        const Clock::time_point t1 = Clock::now();
        aurora::gfx::gxcore::prehash_begin();
        for (std::size_t i = 0; i < g_pre->n; ++i)
            if (!g_pre->e[i].copy)
                aurora::gfx::gxcore::prehash_plan(g_pre->e[i].plan);
        g_cost_prehash += (ms_between(t1, Clock::now()) - g_cost_prehash) * 0.1;
        g_pre_hashed = true;
        return;
    }
    {
        std::unique_lock lk(g_fmx, std::defer_lock);
        if (g_threaded)
            lk.lock();
        if (g_pend == nullptr)
            return;
    }
    const auto need = std::chrono::microseconds(static_cast<long long>(g_cost_pair * 1250.0 + 200.0));
    if (waiting || Clock::now() + need <= g_next)
        pre_pair();
}

void pump() {
    if (!g_active)
        return;
    try_pre_pair();
    pump_body();
    if (g_active)
        try_pre_pair();
}

void pump_body() {
    const Clock::time_point now0 = Clock::now();
    // Due when its first present (shown one tick later) reaches its time.
    const int k = cadence_k();
    const bool frac = cadence_frac();
    const bool cad = k != 0 || frac;
    bool pend = false;
    Clock::time_point pend_at{};
    {
        std::unique_lock lk(g_fmx, std::defer_lock);
        if (g_threaded)
            lk.lock();
        if (g_pend != nullptr)
            pend = true, pend_at = g_pend->at;
    }
    const std::chrono::microseconds lead = lead_us();
    const bool pre = g_pre != nullptr;
    const Clock::time_point next_at = pre ? g_pre->at : pend_at;
    if ((pre || pend) && (!g_cur->valid || (cad ? g_done : now0 + lead + sub_us() >= next_at))) {
        // Both waiting: the newer one when it is due too (renderer ahead).
        promote(pend && (!pre || !g_cur->valid || cad || now0 + lead + sub_us() >= pend_at));
        const double pm = ms_between(now0, Clock::now());
        g_cost_prom += (pm - g_cost_prom) * 0.1;
        g_prom_ms += pm;
        g_prom_max = std::max(g_prom_max, pm);
        ++g_prom_n;
    }
    if (!g_cur->valid)
        return;
    const Clock::time_point now = now0;
    const Clock::time_point tick = g_next;
    if (now + (g_first_pending ? lead : std::chrono::microseconds{}) < g_next)
        return;
    // The game waits on this thread: its frame first, this in-between frame a moment later (the
    // tick is kept, so it is drawn as soon as the game's work is through).
    // Without vsync (g_uncapped) a frame already shown at alpha 1 is drawn again on the clock while the
    // next one is not due (paused or static picture, late frame): the rate holds instead of dropping to
    // one present per game frame (user 2026-12-08, the counter falling at the pause).
    const bool repeat = g_done && g_uncapped && !cad;
    static const bool s_backlog_first = [] { const char* e = std::getenv("SH_INTERP_BACKLOG"); return e == nullptr || *e != '0'; }();
    // SH_INTERP_HOLD (pruebas): mask of gx_game_blocked_kind that holds an in-between present (7 = all;
    // 0 = none: steadier presents, but the game's frame competes with them on few cores).
    static const int s_hold = [] { const char* e = std::getenv("SH_INTERP_HOLD"); return e != nullptr ? std::atoi(e) : 7; }();
    if (!g_first_pending && (!g_done || repeat)) {
        const int bk = gx_game_blocked_kind() & (s_backlog_first ? 7 : 3) & s_hold;
        if (bk != 0) {
            if (!g_blk_noted)
                ++g_blk_n[bk & 3];
            g_blk_noted = true;
            return;
        }
    }
    // The render worker / GPU still busy with the last present: keep the tick and try again in a
    // moment (skipping it lost about one in-between frame in four).
    g_retry = !g_first_pending && (!g_done || repeat) && !aurora::gfx::frame_slot_free();
    if (g_retry) {
        ++g_skip_slot;
        return;
    }
    // Cadence: ticks a little faster than the display, so FIFO back-pressure (no free frame slot)
    // sets the pace and no refresh goes without a new present.
    const auto step = std::chrono::microseconds(static_cast<long long>(sub_ms() * (cad ? 800.0 : 1000.0)));
    g_next += step;
    if (g_next <= now)
        g_next = now + step;  // idle or late: restart the clock (catching up starves the game thread)
    const Clock::time_point show = std::max(now, tick);  // a first present started early: its tick
    aurora::gfx::g_ptraceShowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(show.time_since_epoch()).count();
    aurora::gfx::g_ptraceKind = g_first_pending ? 1 : (g_done ? 2 : 0);
    g_blk_noted = false;
    if (!g_done || repeat) {
        if (g_last_present != Clock::time_point{}) {
            const double iv = ms_between(g_last_present, show);
            g_iv_sum += iv;
            g_iv_sq += iv * iv;
            g_iv_max = std::max(g_iv_max, iv);
            ++g_iv_n;
            g_iv_long += iv > sub_ms() * 1.5 ? 1 : 0;
            g_iv_long_k[g_last_kind] += iv > sub_ms() * 1.5 ? 1 : 0;
        }
        g_last_present = show;
        g_last_kind = g_first_pending ? 1 : 0;
    }
    if (g_done) {
        if (repeat) {
            draw_again(1.f);
            ++g_repeat_n;
        }
        return;
    }
    float alpha;
    if (k != 0) {
        alpha = static_cast<float>(++g_step) / static_cast<float>(k);
    } else if (frac) {
        g_fstep += 60.0 / static_cast<double>(g_rate);
        if (g_fstep >= 0.999) {
            g_carry = g_fstep - 1.0;  // show this frame fully, carry the overshoot to the next
            if (g_carry < 0.0)
                g_carry = 0.0;
            alpha = 1.f;
        } else {
            alpha = static_cast<float>(g_fstep);
        }
    } else {
        // A first present that could not start early enough (its frame came late) reaches the screen
        // its extra cost after an in-between one would: blended for then, so the motion keeps its
        // timing on the screen.
        Clock::time_point when = show;
        if (g_first_pending && !cad) {
            const Clock::time_point lands = Clock::now() + std::chrono::microseconds(static_cast<long long>(
                                                               std::max(0.0, g_cost_first - g_cost_again) * 1000.0));
            when = std::max(when, lands);
        }
        alpha = static_cast<float>((ms_between(g_cur->at, when) + sub_ms()) / kPeriodMs);
        alpha = std::max(alpha, 0.f);  // its time not reached yet (shown early): where the last one ended
    }
    if (alpha >= 0.97f || g_snap_frame)
        alpha = 1.f;
    if (g_first_pending) {
        g_first_pending = false;
        g_snap_n += g_snap_frame ? 1 : 0;
        const Clock::time_point d0 = Clock::now();
        draw_first(alpha);
        const double ms = ms_between(now, Clock::now());
        g_first_ms += ms;
        g_first_max = std::max(g_first_max, ms);
        ++g_first_n;
    } else {
        static const bool s_wcyc = std::getenv("SH_WCYC") != nullptr;
        const unsigned par = static_cast<unsigned>(g_presents & 1u);
        const unsigned long long c0 = s_wcyc ? aurora_thread_cycles() : 0;
        draw_again(alpha);
        if (s_wcyc) {
            g_acyc[par] += aurora_thread_cycles() - c0;
            ++g_acyc_n[par];
        }
        const double ms = ms_between(now, Clock::now());
        g_cost_again += (ms - g_cost_again) * 0.1;
        ++g_pf_n, g_pf_ms += ms, g_pf_max = std::max(g_pf_max, ms);
        g_again_ms += ms;
        g_again_max = std::max(g_again_max, ms);
        ++g_again_n;
    }
    g_done = alpha >= 1.f;
}

// How long the render thread may sleep waiting for FIFO before the next in-between frame.
Clock::time_point deadline(Clock::time_point fallback) {
    if (!g_active)
        return fallback;
    bool pend = false;
    Clock::time_point pend_at{};
    {
        std::unique_lock lk(g_fmx, std::defer_lock);
        if (g_threaded)
            lk.lock();
        if (g_pend != nullptr)
            pend = true, pend_at = g_pend->at;
    }
    if (g_pre != nullptr)  // paired ahead: due first
        pend = true, pend_at = g_pre->at;
    // A first present starts early by lead_ms (0 with cadence): its promote too.
    const std::chrono::microseconds lead = lead_us();
    const bool first_next = g_first_pending || (pend && pend_at - sub_us() <= g_next);
    if (pend && (g_done || !g_cur->valid)) {
        if (cadence_on())
            return std::min(fallback, g_next);
        const Clock::time_point prom = pend_at - sub_us() - lead;
        return std::min(fallback, g_uncapped && g_cur->valid ? std::min(first_next ? g_next - lead : g_next, prom) : prom);
    }
    if (!g_cur->valid)
        return fallback;
    if (g_done)  // without vsync: the repeat present on the clock
        return g_uncapped && !cadence_on() ? std::min(fallback, g_next) : fallback;
    if (g_retry)  // waiting for a free frame slot: look again shortly
        return std::min(fallback, Clock::now() + std::chrono::microseconds(300));
    return std::min(fallback, first_next ? g_next - lead : g_next);  // includes a pending first present
}

}  // namespace gx_aurora::interp

extern "C" {

// Presents per second (120, 144, 165, 240 ...); 60 or less: one present per game frame (off).
void dol_aurora_set_frame_rate(int hz) {
    gx_aurora::interp::g_req_rate = hz > 60 && hz <= 4000 ? hz : 0;  // > 360 solo con SH_INTERP (pruebas de tope)
    if (gx_aurora::interp::g_req_rate != 0) {  // asked again (level start, option): pace guard measures anew
        gx_aurora::interp::g_starved = false;
        gx_aurora::interp::g_fail_rate = 0;
        gx_aurora::interp::g_cap_rate = 0;
        gx_aurora::interp::g_trips = 0;
        gx_aurora::interp::g_trip_at = {};
    }
    gx_aurora::interp::update_rate();
    if (const char* s = std::getenv("SH_INTERP_SNAP"))
        gx_aurora::interp::g_snap_dist = static_cast<float>(std::atof(s));
}

// The pace guard's latest decision (once), for the game log; nullptr when none.
const char* dol_aurora_interp_note() {
    return gx_aurora::interp::g_note_ready.exchange(0, std::memory_order_acquire) != 0 ? gx_aurora::interp::g_note
                                                                                       : nullptr;
}

void dol_aurora_interp_stats(unsigned long long* frames, unsigned long long* eligible, unsigned long long* paired) {
    *frames = gx_aurora::interp::g_frames;
    *eligible = gx_aurora::interp::g_eligible;
    *paired = gx_aurora::interp::g_paired;
}

}  // extern "C"
