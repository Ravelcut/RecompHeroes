#pragma once

#include "../internal.hpp"
#include "../webgpu/gpu.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <type_traits>
#include <utility>

#include <aurora/gfx.h>
#include <aurora/math.hpp>
#include <dolphin/gx/GXEnum.h>
#include <webgpu/webgpu_cpp.h>
#define XXH_STATIC_LINKING_ONLY
#include <xxhash.h>

namespace aurora {
#if INTPTR_MAX == INT32_MAX
using HashType = XXH32_hash_t;
#else
using HashType = XXH64_hash_t;
#endif
static inline HashType xxh3_hash_s(const void* input, size_t len, HashType seed = 0) {
  return static_cast<HashType>(XXH3_64bits_withSeed(input, len, seed));
}
template <typename T>
static inline HashType xxh3_hash(const T& input, HashType seed = 0) {
  // Validate that the type has no padding bytes, which can easily cause
  // hash mismatches. This also disallows floats, but that's okay for us.
  static_assert(std::has_unique_object_representations_v<T>);
  return xxh3_hash_s(&input, sizeof(T), seed);
}

class Hasher {
public:
  explicit Hasher(const XXH64_hash_t seed = 0) {
    XXH3_INITSTATE(&state);
    XXH3_64bits_reset_withSeed(&state, seed);
  }

  void update(const void* data, const size_t size) { XXH3_64bits_update(&state, data, size); }

  template <typename T>
  void update(const T& data) {
    static_assert(std::has_unique_object_representations_v<T>);
    update(&data, sizeof(T));
  }

  [[nodiscard]] XXH64_hash_t digest() const { return XXH3_64bits_digest(&state); }

private:
  XXH3_state_t state;
};

class ByteBuffer {
public:
  ByteBuffer() noexcept = default;
  explicit ByteBuffer(size_t size) noexcept
  : m_data(static_cast<uint8_t*>(calloc(1, size))), m_length(size), m_capacity(size) {}
  explicit ByteBuffer(uint8_t* data, size_t size) noexcept : m_data(data), m_capacity(size), m_owned(false) {}
  ~ByteBuffer() noexcept {
    if (m_data != nullptr && m_owned) {
      free(m_data);
    }
  }
  ByteBuffer(ByteBuffer&& rhs) noexcept
  : m_data(rhs.m_data), m_length(rhs.m_length), m_capacity(rhs.m_capacity), m_owned(rhs.m_owned) {
    rhs.m_data = nullptr;
    rhs.m_length = 0;
    rhs.m_capacity = 0;
    rhs.m_owned = true;
  }
  ByteBuffer& operator=(ByteBuffer&& rhs) noexcept {
    if (m_data != nullptr && m_owned) {
      free(m_data);
    }
    m_data = rhs.m_data;
    m_length = rhs.m_length;
    m_capacity = rhs.m_capacity;
    m_owned = rhs.m_owned;
    rhs.m_data = nullptr;
    rhs.m_length = 0;
    rhs.m_capacity = 0;
    rhs.m_owned = true;
    return *this;
  }
  ByteBuffer(ByteBuffer const&) = delete;
  ByteBuffer& operator=(ByteBuffer const&) = delete;
  operator ArrayRef<uint8_t>() const noexcept { return {m_data, m_length}; }

  [[nodiscard]] uint8_t* data() noexcept { return m_data; }
  [[nodiscard]] const uint8_t* data() const noexcept { return m_data; }
  [[nodiscard]] size_t size() const noexcept { return m_length; }
  [[nodiscard]] size_t capacity() const noexcept { return m_capacity; }
  [[nodiscard]] bool owned() const noexcept { return m_owned; }
  [[nodiscard]] bool empty() const noexcept { return m_length == 0; }

  void append(const void* data, size_t size) {
    resize(m_length + size, false);
    memcpy(m_data + m_length, data, size);
    m_length += size;
  }

  template <typename T>
  void append(const T& obj) {
    append(&obj, sizeof(T));
  }

  void append_zeroes(size_t size) {
    resize(m_length + size, true);
    m_length += size;
  }

  void release() {
    if (m_data != nullptr && m_owned) {
      free(m_data);
    }
    m_data = nullptr;
    m_length = 0;
    m_capacity = 0;
    m_owned = true;
  }

  void clear() {
    m_length = 0;
  }

  void reserve_extra(size_t size) { resize(m_length + size, true); }

  // Advances without writing (bytes already on the GPU, see keep_geometry).
  void skip(size_t size) {
    resize(m_length + size, false);
    m_length += size;
  }

  ByteBuffer clone() const {
    ByteBuffer clone{m_length};
    std::memcpy(clone.data(), m_data, m_length);
    return clone;
  }

private:
  uint8_t* m_data = nullptr;
  size_t m_length = 0;
  size_t m_capacity = 0;
  bool m_owned = true;

  void resize(size_t size, bool zeroed) {
    if (size == 0) {
      clear();
    } else if (m_data == nullptr) {
      if (zeroed) {
        m_data = static_cast<uint8_t*>(calloc(1, size));
      } else {
        m_data = static_cast<uint8_t*>(malloc(size));
      }
      m_owned = true;
    } else if (size > m_capacity) {
      if (!m_owned) {
        abort();
      }
      // Exponential expansion to avoid O(n^2) time complexity.
      if (size < m_capacity * 2) {
        size = m_capacity * 2;
      }
      m_data = static_cast<uint8_t*>(realloc(m_data, size));
      if (zeroed) {
        memset(m_data + m_capacity, 0, size - m_capacity);
      }
    } else {
      return;
    }
    m_capacity = size;
  }
};
} // namespace aurora

namespace aurora::gfx {
inline constexpr bool UseTextureBuffer = true;
// Uniforms 24 -> 12 MB, vertices 12 -> 24 MB (same staging RAM): measured peaks per frame were
// uniforms <= 4 % of 24 MB in every stage, vertices 41-66 % of 12 MB in action stages and 100 % in
// special stages (~100k vertices, draws dropped; with frame interpolation 0.9.0 aborted, #1).
inline constexpr uint64_t UniformBufferSize = 12582912;  // 12mb
// Vertex/index raised from 3mb/1mb: a full gameplay scene through gxcore --core
// (Dolphin-ported core, triangle-list expansion) exceeds the menu-scale sizes
// the live SDK path used. Per-frame staging; costs ~staging_count * delta RAM.
inline constexpr uint64_t VertexBufferSize = 25165824;   // 24mb
inline constexpr uint64_t IndexBufferSize = 8388608;     // 8mb
inline constexpr uint64_t StorageBufferSize = 8388608;   // 8mb
inline constexpr uint64_t TextureUploadSize = 25165824;  // 24mb

extern AuroraStats g_stats;
// SH_ENC_STATS=1 (medición): llamadas de codificación por present en el render worker, media cada
// 2000 presents en el log. Solo las cuenta el worker.
struct EncStats {
  uint64_t presents, passes, draws, pipelines, bg[4], vb, ib, vp, sc, bufCopies, texCopies, convs;
};
extern EncStats g_enc;
extern const bool g_encStatsOn;
extern uint32_t g_drawCallCount;
extern uint64_t g_frameCounter;  // begin_frame count
extern uint32_t g_mergedDrawCallCount;
extern wgpu::Buffer g_vertexBuffer;
extern wgpu::Buffer g_uniformBuffer;
extern wgpu::Buffer g_indexBuffer;
extern wgpu::Buffer g_storageBuffer;
// Persistent geometry cache (gxcore draws whose final vertex/index bytes repeat frame after frame:
// decoded and pushed to staging once, then drawn from here). Two halves used as generations.
inline constexpr uint64_t GeomCacheVertexSize = 50331648;  // 48mb (2 x 24)
inline constexpr uint64_t GeomCacheIndexSize = 12582912;   // 12mb (2 x 6)
extern wgpu::Buffer g_geomVertexBuffer;
extern wgpu::Buffer g_geomIndexBuffer;
extern uint32_t g_geomCacheEpoch;  // bumped when the cache buffers are (re)created
extern wgpu::BindGroupLayout g_staticBindGroupLayout;
extern wgpu::BindGroup g_staticBindGroup;
extern wgpu::BindGroupLayout g_uniformBindGroupLayout;
extern wgpu::BindGroup g_uniformBindGroup;
// Constantes VS de gxcore (SH_VS_STORAGE): 0 = uniforme con offset dinámico por draw; 1 = el mismo
// búfer de uniformes leído como storage en group(1), fijado una vez por pass, y el draw elige sus
// constantes con firstInstance; 2 = alterna 0 y 1 frame a frame (verificación). 0 si el dispositivo
// no lo admite (modo compatibilidad / GL). Fijo tras initialize().
extern int g_vsStorageMode;
extern wgpu::BindGroupLayout g_vsStorageBindGroupLayout;
extern wgpu::BindGroup g_vsStorageBindGroup;

using BindGroupRef = HashType;
using PipelineRef = HashType;
using SamplerRef = HashType;
using ShaderRef = HashType;
struct Range {
  uint32_t offset = 0;
  uint32_t size = 0;

  bool operator==(const Range& rhs) const { return memcmp(this, &rhs, sizeof(*this)) == 0; }
  bool operator!=(const Range& rhs) const { return !(*this == rhs); }
};

struct ClipRect {
  int32_t x;
  int32_t y;
  int32_t width;
  int32_t height;

  bool operator==(const ClipRect& rhs) const { return memcmp(this, &rhs, sizeof(*this)) == 0; }
  bool operator!=(const ClipRect& rhs) const { return !(*this == rhs); }
};

using webgpu::Viewport;

struct TextureRef;
using TextureHandle = std::shared_ptr<TextureRef>;
using EndFrameCallback = std::function<void(wgpu::CommandEncoder&)>;

enum class ShaderType : uint8_t {
  Clear = 0,
  GX = 1,
  Rml = 2,
  GXCore = 3,
};

void initialize();
void shutdown();

bool begin_frame();
void finish();
void end_frame(EndFrameCallback callback);
uint32_t current_frame() noexcept;
Viewport current_viewport() noexcept;
bool frame_slot_free() noexcept;
// Intervals between presents to the screen (submit thread) since the last take, for interp.log:
// count, mean, deviation, max, and how many were longer than long_ms.
void take_screen_stats(double long_ms, uint64_t* n, uint64_t* longer, double* mean, double* dev, double* max) noexcept;
// SH_PTRACE=1 (diagnostics): per present, the time of each step from its tick to the screen (ptrace.log).
bool ptrace_on() noexcept;
void ptrace_mark(uint64_t frameId, int step) noexcept;
extern thread_local int64_t g_ptraceShowNs;  // present thread: tick of the present being drawn
extern thread_local int g_ptraceKind;
ClipRect current_scissor() noexcept;
// Frame interpolation (presents that re-draw the previous present's geometry).
struct GeometryMark {
  uint32_t verts = 0, uniforms = 0, indices = 0, storage = 0;
};
GeometryMark geometry_mark();
void keep_geometry(const GeometryMark& mark);
void render_pass(const wgpu::RenderPassEncoder& pass, uint32_t idx);
void after_submit() noexcept;
// El present que codifica ahora el worker va al hilo de envío (SH_SUBMIT_THREAD, render_worker).
bool submit_async() noexcept;
// SH_GPU_TIME=1 (medición): tiempo de GPU por present en el log.
void gpu_time_begin(const wgpu::CommandEncoder& enc);
int gpu_time_end(const wgpu::CommandEncoder& enc);  // slot for gpu_time_after_submit
void gpu_time_after_submit(int slot);
double gpu_time_last_ms();
const wgpu::PassTimestampWrites* gpu_time_pass_writes();  // each render pass (no Tracy)  // last GPU frame time read back, -1 when not measured
void gpu_synchronize();
void after_present() noexcept;
float calculate_fps() noexcept;
void resolve_pass(TextureHandle texture, ClipRect rect, bool clearColor, bool clearAlpha, bool clearDepth,
                  Vec4<float> clearColorValue, float clearDepthValue, GXTexFmt resolveFormat = GX_TF_RGBA8);

struct ColorPassDescriptor {
  const char* label = nullptr;
  wgpu::TextureView colorView;
  wgpu::TextureView resolveView;
  wgpu::TextureView depthStencilView;
  wgpu::Extent3D targetSize;
  uint32_t sampleCount = 1;
  wgpu::LoadOp colorLoadOp = wgpu::LoadOp::Clear;
  wgpu::StoreOp colorStoreOp = wgpu::StoreOp::Store;
  wgpu::Color clearColor{0.f, 0.f, 0.f, 0.f};
  bool hasDepth = false;
  wgpu::LoadOp depthLoadOp = wgpu::LoadOp::Undefined;
  wgpu::StoreOp depthStoreOp = wgpu::StoreOp::Undefined;
  float depthClearValue = 0.f;
  bool hasStencil = false;
  wgpu::LoadOp stencilLoadOp = wgpu::LoadOp::Undefined;
  wgpu::StoreOp stencilStoreOp = wgpu::StoreOp::Undefined;
  uint32_t stencilClearValue = 0;
  bool observable = true;
};

void begin_color_pass(const ColorPassDescriptor& desc);
void end_color_pass();
void queue_texture_copy(wgpu::TexelCopyTextureInfo src, wgpu::TexelCopyTextureInfo dst, wgpu::Extent3D size);

void begin_offscreen(uint32_t width, uint32_t height);
void end_offscreen();
bool is_offscreen() noexcept;
// A frame is being recorded (begin_frame succeeded and end_frame not reached yet).
bool frame_open() noexcept;
// Copy this frame's just-pushed staging bytes (vert / idx ranges) into the geometry cache at
// vertDst / idxDst when the frame ends. False when the push overflowed (nothing is copied).
bool queue_geom_cache_copy(const Range& vert, uint32_t vertDst, const Range& idx, uint32_t idxDst) noexcept;
uint32_t get_sample_count() noexcept;
void clear_caches() noexcept;
// Bumped by clear_caches(): bind group ids from before are invalid (frame interpolation captures).
uint32_t bind_group_generation() noexcept;

namespace tex_palette_conv {
struct ConvRequest;
} // namespace tex_palette_conv
void queue_palette_conv(tex_palette_conv::ConvRequest req);

// Room left in this frame's (fixed, mapped) staging buffers for one more draw: a frame that would
// overflow them skips the draw (logged once) instead of aborting the game.
bool frame_has_room(size_t vertBytes, size_t indexBytes, size_t uniformBytes);
Range push_verts(const uint8_t* data, size_t length, size_t alignment);
template <typename T>
static Range push_verts(ArrayRef<T> data, size_t alignment) {
  return push_verts(reinterpret_cast<const uint8_t*>(data.data()), data.size() * sizeof(T), alignment);
}
Range push_indices(const uint8_t* data, size_t length, size_t alignment);
template <typename T>
static Range push_indices(ArrayRef<T> data, size_t alignment) {
  return push_indices(reinterpret_cast<const uint8_t*>(data.data()), data.size() * sizeof(T), alignment);
}
Range push_uniform(const uint8_t* data, size_t length);
// En el búfer de uniformes, en un offset múltiplo de stride (no hace falta potencia de 2).
Range push_uniform_strided(const uint8_t* data, size_t length, size_t stride);
template <typename T>
static Range push_uniform(const T& data) {
  return push_uniform(reinterpret_cast<const uint8_t*>(&data), sizeof(T));
}
Range push_storage(const uint8_t* data, size_t length);
template <typename T>
static Range push_storage(ArrayRef<T> data) {
  return push_storage(reinterpret_cast<const uint8_t*>(data.data()), data.size() * sizeof(T));
}
template <typename T>
static Range push_storage(const T& data) {
  return push_storage(reinterpret_cast<const uint8_t*>(&data), sizeof(T));
}
Range push_texture_data(const uint8_t* data, uint32_t bytesPerRow, uint32_t rowsPerImage);

template <typename State>
const State& get_state();
template <typename DrawData>
void push_draw_command(DrawData data);
template <typename DrawData>
DrawData* get_last_draw_command();

template <typename PipelineConfig>
PipelineRef pipeline_ref(const PipelineConfig& config);
bool bind_pipeline(PipelineRef ref, const wgpu::RenderPassEncoder& pass);
// Draws skipped since the last call because their pipeline was still compiling (render worker).
uint32_t take_skipped_draws() noexcept;
// bind_pipeline without counting a skipped draw (callers with a fallback pipeline count it).
bool try_bind_pipeline(PipelineRef ref, const wgpu::RenderPassEncoder& pass);
void count_skipped_draw() noexcept;

BindGroupRef bind_group_ref(const WGPUBindGroupDescriptor& descriptor);
wgpu::BindGroup find_bind_group(BindGroupRef id);

wgpu::Sampler sampler_ref(const wgpu::SamplerDescriptor& descriptor);

uint32_t align_uniform(uint32_t value);

Vec2<uint32_t> get_render_target_size() noexcept;
void set_viewport(const Viewport& viewport) noexcept;
void set_scissor(const ClipRect& scissor) noexcept;

void push_debug_group(std::string label);
void insert_debug_marker(std::string label);
} // namespace aurora::gfx
