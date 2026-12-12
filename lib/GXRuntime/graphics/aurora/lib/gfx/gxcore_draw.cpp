#include <atomic>
#include <cstdio>
#include <cstdlib>
#include "gxcore_draw.hpp"
#include "pipeline_cache.hpp"
#include "texture_replacement.hpp"

#include "../webgpu/gpu.hpp"
#include "../gx/gx.hpp" // UseReversedZ + set_logical_viewport (substrate glue)
#include "texture.hpp"
#include "tex_copy_conv.hpp" // EFB-copy format conversion (63/S16)

#include <gxruntime/gxcore/gxcore.hpp> // EfbCopyCommand
#include <gxruntime/gxcore/texture_decode.hpp>

#include <absl/container/flat_hash_map.h>
#include <absl/container/flat_hash_set.h>

#include <algorithm>
#include <cstring>
#include <array>
#include <chrono>
#include <mutex>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace aurora::gfx {
extern uint64_t g_frameCounter;
extern uint64_t g_texHashFrame;
}
namespace aurora::gfx::gxcore {

namespace gxc = gxruntime::gxcore;

using webgpu::g_device;
using webgpu::g_graphicsConfig;

static Module Log("aurora::gfx::gxcore");

// Bytes of one GX texture level (tiled, padded to whole tiles).
static uint32_t gx_level_size(uint32_t format, uint32_t w, uint32_t h) {
  uint32_t bw = 4, bh = 4, tile = 32;
  switch (format) {
  case 0x0: case 0x8: case 0xE: bw = 8; bh = 8; break;  // I4, C4, CMPR
  case 0x1: case 0x2: case 0x9: bw = 8; bh = 4; break;  // I8, IA4, C8
  case 0x6: tile = 64; break;                            // RGBA8
  default: break;                                        // IA8, 565, 5A3, C14X2
  }
  return ((w + bw - 1) / bw) * ((h + bh - 1) / bh) * tile;
}

namespace {

wgpu::CompareFunction to_compare(gxc::CompareMode func) {
  // GC compare flipped for the substrate's reversed-Z (gx/gx.cpp:526 shape).
  switch (func) {
  case gxc::CompareMode::Never:
    return wgpu::CompareFunction::Never;
  case gxc::CompareMode::Less:
    return gx::UseReversedZ ? wgpu::CompareFunction::Greater
                            : wgpu::CompareFunction::Less;
  case gxc::CompareMode::Equal:
    return wgpu::CompareFunction::Equal;
  case gxc::CompareMode::LEqual:
    return gx::UseReversedZ ? wgpu::CompareFunction::GreaterEqual
                            : wgpu::CompareFunction::LessEqual;
  case gxc::CompareMode::Greater:
    return gx::UseReversedZ ? wgpu::CompareFunction::Less
                            : wgpu::CompareFunction::Greater;
  case gxc::CompareMode::NEqual:
    return wgpu::CompareFunction::NotEqual;
  case gxc::CompareMode::GEqual:
    return gx::UseReversedZ ? wgpu::CompareFunction::LessEqual
                            : wgpu::CompareFunction::GreaterEqual;
  case gxc::CompareMode::Always:
  default:
    return wgpu::CompareFunction::Always;
  }
}

wgpu::BlendFactor to_blend_factor_src(gxc::SrcBlendFactor factor) {
  switch (factor) {
  case gxc::SrcBlendFactor::Zero:
    return wgpu::BlendFactor::Zero;
  case gxc::SrcBlendFactor::One:
    return wgpu::BlendFactor::One;
  case gxc::SrcBlendFactor::DstClr:
    return wgpu::BlendFactor::Dst;
  case gxc::SrcBlendFactor::InvDstClr:
    return wgpu::BlendFactor::OneMinusDst;
  case gxc::SrcBlendFactor::SrcAlpha:
    return wgpu::BlendFactor::SrcAlpha;
  case gxc::SrcBlendFactor::InvSrcAlpha:
    return wgpu::BlendFactor::OneMinusSrcAlpha;
  case gxc::SrcBlendFactor::DstAlpha:
    return wgpu::BlendFactor::DstAlpha;
  case gxc::SrcBlendFactor::InvDstAlpha:
  default:
    return wgpu::BlendFactor::OneMinusDstAlpha;
  }
}

wgpu::BlendFactor to_blend_factor_dst(gxc::DstBlendFactor factor) {
  switch (factor) {
  case gxc::DstBlendFactor::Zero:
    return wgpu::BlendFactor::Zero;
  case gxc::DstBlendFactor::One:
    return wgpu::BlendFactor::One;
  case gxc::DstBlendFactor::SrcClr:
    return wgpu::BlendFactor::Src;
  case gxc::DstBlendFactor::InvSrcClr:
    return wgpu::BlendFactor::OneMinusSrc;
  case gxc::DstBlendFactor::SrcAlpha:
    return wgpu::BlendFactor::SrcAlpha;
  case gxc::DstBlendFactor::InvSrcAlpha:
    return wgpu::BlendFactor::OneMinusSrcAlpha;
  case gxc::DstBlendFactor::DstAlpha:
    return wgpu::BlendFactor::DstAlpha;
  case gxc::DstBlendFactor::InvDstAlpha:
  default:
    return wgpu::BlendFactor::OneMinusDstAlpha;
  }
}

// Texture bind group layout for a used-texmap set (63/Mfin multi-texmap): texmap
// t occupies binding 2t (texture) + 2t+1 (sampler), matching the WGSL. Cached per
// mask; used_mask=1 (texmap 0 only) reproduces the pre-Mfin single-texmap layout.
const wgpu::BindGroupLayout& texture_bind_group_layout(uint32_t used_mask = 1u) {
  // Called from the render thread (bind groups, every textured draw) and the pipeline thread
  // (layouts). Layouts are created once per mask and never released: after the first call a mask is
  // read without lock or refcount (the ready flag publishes the slot).
  static std::array<wgpu::BindGroupLayout, 256> s_layouts;
  static std::array<std::atomic<bool>, 256> s_ready{};
  used_mask &= 0xFFu;  // 8 texmaps
  if (s_ready[used_mask].load(std::memory_order_acquire))
    return s_layouts[used_mask];
  static std::mutex s_mutex;
  std::lock_guard lock{s_mutex};
  if (s_ready[used_mask].load(std::memory_order_relaxed))
    return s_layouts[used_mask];
  std::vector<wgpu::BindGroupLayoutEntry> entries;
  for (uint32_t t = 0; t < 8u; ++t) {
    if ((used_mask & (1u << t)) == 0u)
      continue;
    entries.push_back(wgpu::BindGroupLayoutEntry{
        .binding = 2u * t,
        .visibility = wgpu::ShaderStage::Fragment,
        .texture =
            wgpu::TextureBindingLayout{
                .sampleType = wgpu::TextureSampleType::Float,
                .viewDimension = wgpu::TextureViewDimension::e2D,
            },
    });
    entries.push_back(wgpu::BindGroupLayoutEntry{
        .binding = 2u * t + 1u,
        .visibility = wgpu::ShaderStage::Fragment,
        .sampler =
            wgpu::SamplerBindingLayout{
                .type = wgpu::SamplerBindingType::Filtering,
            },
    });
  }
  const wgpu::BindGroupLayoutDescriptor descriptor{
      .label = "GXCore Texture Bind Group Layout",
      .entryCount = entries.size(),
      .entries = entries.data(),
  };
  s_layouts[used_mask] = g_device.CreateBindGroupLayout(&descriptor);
  s_ready[used_mask].store(true, std::memory_order_release);
  return s_layouts[used_mask];
}

// Guest-identity texture cache (S13 A3). Keyed by the texture's guest identity
// AND the TLUT identity it indexes: the same CI image bytes re-palettized to a
// different TLUT decode to different pixels, so the palette address/format/
// entries are part of the key. 63/Mfin adds `content_hash` (xxh3 of the actual
// source texels + TLUT): the live game reuses one guest texture-buffer address
// for different images across screens (stadium select overwrites the captain
// art) and streams movie frames through a single buffer, so identity alone would
// bind the stale decode. Hashing the content makes a content change under an
// unchanged identity a distinct entry (Dolphin/Aurora texel-hash model). Static
// replay fixtures never rewrite an address, so the no-reconvert property holds.
struct TextureKey {
  uint32_t address;
  uint32_t size;
  uint32_t format;
  uint32_t width;
  uint32_t height;
  uint32_t tlut_address;
  uint32_t tlut_format;
  uint32_t tlut_entries;
  uint64_t content_hash;
  bool operator==(const TextureKey&) const = default;
  template <typename H>
  friend H AbslHashValue(H h, const TextureKey& key) {
    return H::combine(std::move(h), key.address, key.size, key.format,
                      key.width, key.height, key.tlut_address, key.tlut_format,
                      key.tlut_entries, key.content_hash);
  }
};

absl::flat_hash_map<TextureKey, TextureHandle> g_textureCache;
// perf.log breakdown of new-texture cost (render thread): decode, replacement/upscale, GPU upload.
double g_texPerfMs[3] = {};
uint32_t g_texPerfCount = 0;
// Generated mips (AF extras): textures and total ms since start (SH_TEX_COST, SH_TEX_MODES).
double g_texGenMs = 0.0;
uint32_t g_texGenCount = 0;
uint64_t g_texGenBytes = 0;  // their extra levels, RGBA8
// address -> the keys cached at that guest address (newest last). When new content arrives at an
// address (movie streaming, screen transitions), the oldest entry for that address is evicted so
// the content-hashed cache stays bounded to a few live entries per buffer instead of accumulating
// every historical frame. A few, not one: animated textures cycle a handful of contents through
// one buffer, and a single slot made them decode again every frame (stage water, 2x per frame).
// Small textures (16 KB or less: animated water/shadow frames) keep a longer history.
// Retired decoded textures, reused for new content of the same size. Some textures get new texels
// (or a new palette) every frame (Ocean Palace: a 64x64 I8 water map and an 8x8 C8 HUD element):
// each new content used to create a texture, a view and a bind group, Dawn calls that take the
// device lock, which the render worker holds while it submits and presents (2+ ms of waiting per
// game frame with interpolation on). A reused texture keeps its view, so its bind group is found in
// the cache. Reuse only once no draw of the current or the previous game frame binds it (interp
// in-between presents replay the current game frame's draws); the new texels are uploaded in this
// frame's packet, ordered after every earlier frame's draws. SH_TEX_RECYCLE=0 turns it off.
uint64_t g_texSeq = 0;  // game frames (interpolation's in-between presents do not count)
constexpr uint64_t kTexRecycleAge = 3;
const bool g_texRecycleOn = [] {
  const char* e = std::getenv("SH_TEX_RECYCLE");
  return e == nullptr || std::atoi(e) != 0;
}();
absl::flat_hash_map<uint64_t, std::vector<TextureHandle>> g_texPool;
uint64_t g_texRecycled = 0;
uint64_t tex_pool_key(uint32_t w, uint32_t h, uint32_t mips) {
  return uint64_t(w) | uint64_t(h) << 24 | uint64_t(mips) << 48;
}
void retire_texture(TextureHandle h) {
  if (!g_texRecycleOn || !h || !h->recyclable || h.use_count() != 1)
    return;
  auto& v = g_texPool[tex_pool_key(h->size.width, h->size.height, h->mipCount)];
  if (v.size() < 8u)
    v.push_back(std::move(h));
}
TextureHandle take_recycled(uint32_t w, uint32_t h, uint32_t mips) {
  if (!g_texRecycleOn)
    return {};
  const auto it = g_texPool.find(tex_pool_key(w, h, mips));
  if (it == g_texPool.end())
    return {};
  auto& v = it->second;
  for (size_t i = 0; i < v.size(); ++i) {
    if (v[i]->lastUse + kTexRecycleAge <= g_texSeq && v[i].use_count() == 1) {
      TextureHandle r = std::move(v[i]);
      v.erase(v.begin() + static_cast<std::ptrdiff_t>(i));
      return r;
    }
  }
  return {};
}

// HD font atlas (2048x2048, 16 MB): a few textures kept for it, each with the signature of the
// cells it holds; a new text rewrites only the cells that differ in one the GPU is done with
// (a whole upload was ~2 ms per text change). Never recycled into the general pool.
constexpr uint32_t kHdAtlasW = 2048, kHdAtlasCell = 96, kHdAtlasGrid = 22;
struct HdAtlasSlot {
  TextureHandle tex;
  std::vector<uint64_t> sig;  // empty = contents unknown
  TextureKey key{};
  bool keyed = false;
};
HdAtlasSlot g_hdAtlas[3];
bool hd_atlas_upload(const std::vector<uint8_t>& rgba, const uint64_t* sig, const TextureKey& key,
                     TextureHandle& out) {
  static const bool s_off = std::getenv("SH_HD_ATLAS_FULL") != nullptr;  // debug: whole uploads
  if (s_off || rgba.size() < size_t(kHdAtlasW) * kHdAtlasW * 4u)
    return false;
  // Debug: SH_HD_ATLAS_SLOTS=1..3 textures kept (1 makes every text rewrite the same one).
  static const int s_slots = [] {
    const char* e = std::getenv("SH_HD_ATLAS_SLOTS");
    return e != nullptr ? std::clamp(std::atoi(e), 1, 3) : 3;
  }();
  HdAtlasSlot* best = nullptr;
  for (HdAtlasSlot& s : std::span(g_hdAtlas, size_t(s_slots))) {
    if (!s.tex) {
      if (best == nullptr || best->tex)
        best = &s;
      continue;
    }
    const auto it = s.keyed ? g_textureCache.find(s.key) : g_textureCache.end();
    const bool cached = it != g_textureCache.end() && it->second == s.tex;
    if (s.tex.use_count() != (cached ? 2 : 1) || s.tex->lastUse + kTexRecycleAge > g_texSeq)
      continue;  // still drawn (this frame, in-betweens, frames in flight)
    if (best == nullptr || (best->tex && s.tex->lastUse < best->tex->lastUse))
      best = &s;
  }
  if (best == nullptr)
    return false;
  HdAtlasSlot& s = *best;
  if (!s.tex) {
    s.tex = new_static_texture_2d(kHdAtlasW, kHdAtlasW, 1, GX_TF_RGBA8_PC, ArrayRef<uint8_t>{rgba.data(), rgba.size()},
                                  false, "HD Font Atlas");
    if (!s.tex)
      return false;
    s.tex->recyclable = false;
  } else {
    if (s.keyed)
      if (const auto it = g_textureCache.find(s.key); it != g_textureCache.end() && it->second == s.tex)
        g_textureCache.erase(it);  // that older text must not be drawn with the new cells
    static std::vector<uint8_t> s_run;
    for (uint32_t cy = 0; cy < kHdAtlasGrid; ++cy)
      for (uint32_t cx = 0; cx < kHdAtlasGrid;) {
        const auto dirty = [&](uint32_t x) {
          const size_t i = size_t(cy) * kHdAtlasGrid + x;
          return s.sig.empty() || s.sig[i] != sig[i];
        };
        if (!dirty(cx)) {
          ++cx;
          continue;
        }
        uint32_t cx1 = cx + 1;
        while (cx1 < kHdAtlasGrid && dirty(cx1))
          ++cx1;
        const uint32_t x = cx * kHdAtlasCell, y = cy * kHdAtlasCell;
        const uint32_t w = std::min(cx1 * kHdAtlasCell, kHdAtlasW) - x, h = std::min(kHdAtlasCell, kHdAtlasW - y);
        s_run.resize(size_t(w) * h * 4u);
        for (uint32_t r = 0; r < h; ++r)
          std::memcpy(&s_run[size_t(r) * w * 4u], &rgba[(size_t(y + r) * kHdAtlasW + x) * 4u], size_t(w) * 4u);
        queue_texture_upload_data(s_run.data(), w * 4u, h,
                                  wgpu::TexelCopyTextureInfo{.texture = s.tex->texture, .mipLevel = 0,
                                                             .origin = {x, y, 0}},
                                  wgpu::Extent3D{w, h, 1});
        cx = cx1;
      }
  }
  s.sig.assign(sig, sig + size_t(kHdAtlasGrid) * kHdAtlasGrid);
  s.key = key;
  s.keyed = true;
  out = s.tex;
  return true;
}

struct AddrSlot {
  std::vector<TextureKey> keys;  // oldest first
  static size_t keep(uint32_t bytes) { return bytes <= 16384u ? 24u : 4u; }
  void push(const TextureKey& k) {
    if (keys.size() >= keep(k.size)) {
      if (const auto it = g_textureCache.find(keys.front()); it != g_textureCache.end()) {
        TextureHandle old = std::move(it->second);
        g_textureCache.erase(it);
        retire_texture(std::move(old));
      }
      keys.erase(keys.begin());
    }
    keys.push_back(k);
  }
};
absl::flat_hash_map<uint32_t, AddrSlot> g_textureAddrKey;
TextureCacheStats g_textureCacheStats;

// EFB copy-to-texture destinations (63/S16): dest guest address -> resolved EFB
// texture. A draw binding a texture at one of these addresses samples the copied
// EFB content instead of the (stale, never-written-by-us) guest memory there.
// Mirrors aurora lib/gx GXState::copyTextures. Copies key by dest address only
// (a re-copy to the same address updates in place, matching the live path).
absl::flat_hash_map<uint32_t, TextureHandle> g_efbCopyTextures;

} // namespace

namespace {
// Pops the two error scopes pushed before CreateShaderModule; true when the shader module, layout
// or (sync path) pipeline was rejected.
bool pop_pipeline_scopes() {
  bool failed = false;
  for (int scope = 0; scope < 2; ++scope) {
    const wgpu::Future future = g_device.PopErrorScope(
        wgpu::CallbackMode::WaitAnyOnly,
        [&](wgpu::PopErrorScopeStatus status, wgpu::ErrorType type, wgpu::StringView message) {
          if (status == wgpu::PopErrorScopeStatus::Success && type != wgpu::ErrorType::NoError) {
            failed = true;
            Log.error("pipeline rejected (draws using it are skipped): {}", message);
          }
        });
    webgpu::g_instance.WaitAny(future, 1000000000ull);
  }
  return failed;
}

void dump_rejected_pipeline(const std::string& wgsl) {
  static std::atomic<int> s_dumped{0};
  const int n = s_dumped.fetch_add(1) + 1;
  if (n <= 4) {  // keep the first few rejected shaders for diagnosis
    char name[64];
    std::snprintf(name, sizeof name, "rejected_pipeline_%d.wgsl", n);
    if (FILE* f = std::fopen(name, "wb")) {
      std::fwrite(wgsl.data(), 1, wgsl.size(), f);
      std::fclose(f);
    }
  }
}

// Builds the shader module, layout and descriptor of a GXCore pipeline, then hands the
// descriptor to finish (sync CreateRenderPipeline or Dawn's parallel async compile).
template <typename Finish>
auto build_pipeline(const PipelineConfig& config, Finish&& finish) {
  const gxc::PipelineKey& key = config.key;
  // Constantes VS en storage: todos los pipelines con el modo 1; con el 2, los marcados.
  const bool vsStorage =
      g_vsStorageMode == 1 || (g_vsStorageMode == 2 && (config.version & GXCoreVsStorageVersionBit) != 0);
  // Ubershader (hybrid mode): one module for every key; the key arrives in the uniform.
  const bool uber = (config.version & ~GXCoreVsStorageVersionBit) == GXCoreUberConfigVersion;
  // Two uber modules: without `discard` (alpha test always passes: keeps early depth) and with;
  // cada uno con las constantes VS como uniforme [0] o storage [1].
  static const std::string s_uberWgsl[2][2] = {
      {gxc::generate_uber_wgsl(false), gxc::wgsl_vs_constants_from_storage(gxc::generate_uber_wgsl(false))},
      {gxc::generate_uber_wgsl(true), gxc::wgsl_vs_constants_from_storage(gxc::generate_uber_wgsl(true))}};
  std::string wgsl;
  if (uber) {
    wgsl = s_uberWgsl[key.shader.pad3 != 0 ? 1 : 0][vsStorage ? 1 : 0];
  } else {
    wgsl = gxc::generate_wgsl(key.shader);
    if (vsStorage)
      wgsl = gxc::wgsl_vs_constants_from_storage(wgsl);
  }
  if (wgsl.empty())  // la reescritura a storage no reconoció el módulo: CreateShaderModule lo rechaza
    Log.error("gxcore: VS constants storage rewrite failed (uber={})", uber);
  // Debug: SH_PIPE_DUMP=1 keeps the WGSL of the pipeline being created in last_pipeline.wgsl, so
  // the one a backend rejects (fatal WebGPU error, abort) is left on disk.
  static const bool s_pipe_dump = std::getenv("SH_PIPE_DUMP") != nullptr;
  if (s_pipe_dump) {
    if (FILE* f = std::fopen("last_pipeline.wgsl", "wb")) {
      std::fprintf(f, "// blend=%u sub=%u src=%u dst=%u color=%u alpha=%u cull=%u msaa=%u\n",
                   unsigned(key.blend_enable), unsigned(key.blend_subtract), unsigned(key.src_factor),
                   unsigned(key.dst_factor), unsigned(key.color_update), unsigned(key.alpha_update),
                   unsigned(key.cull_mode), unsigned(config.msaaSamples));
      std::fwrite(wgsl.data(), 1, wgsl.size(), f);
      std::fclose(f);
    }
  }
  wgpu::ShaderSourceWGSL sourceDescriptor{};
  sourceDescriptor.code = wgsl.c_str();
  const wgpu::ShaderModuleDescriptor moduleDescriptor{
      .nextInChain = &sourceDescriptor,
      .label = "GXCore Shader Module",
  };
  // Errors while building this pipeline (a backend rejecting it, e.g. D3D12 E_INVALIDARG) are
  // caught here: the pipeline is dropped (its draws are skipped) instead of the device error
  // callback aborting the game. Popped after CreateRenderPipeline below.
  g_device.PushErrorScope(wgpu::ErrorFilter::Validation);
  g_device.PushErrorScope(wgpu::ErrorFilter::Internal);
  const auto module = g_device.CreateShaderModule(&moduleDescriptor);

  // Group 0 keeps the pass preamble's static bind group compatible (the shader
  // never references it); 1 = shared dynamic VS uniform. On the TEV path (S14)
  // 2 = shared dynamic PS uniform and 3 = texture; else 2 = texture. Putting
  // the PS uniform before the texture keeps an untextured TEV draw gap-free.
  // Uber: always the TEV layout (group 2 = UberPixelConstants) with all 8 texmaps in group 3.
  const bool tev = uber || key.shader.tev_valid != 0;
  const bool textured = uber || key.shader.textured != 0;
  // Multi-texmap: the texture group's layout matches the set of texmaps the WGSL
  // declares (derived identically from the shader key), so pipeline and bind
  // group agree. Untextured draws never use the texture group (layoutCount below).
  const uint32_t tex_mask = uber ? 0xFFu : textured ? gxc::used_texmap_mask(key.shader) : 1u;
  std::array<wgpu::BindGroupLayout, 4> bindGroupLayouts{
      g_staticBindGroupLayout,
      vsStorage ? g_vsStorageBindGroupLayout : g_uniformBindGroupLayout,
      tev ? g_uniformBindGroupLayout : texture_bind_group_layout(tex_mask),
      texture_bind_group_layout(tex_mask),
  };
  const size_t layoutCount = tev ? (textured ? 4 : 3) : (textured ? 3 : 2);
  const wgpu::PipelineLayoutDescriptor layoutDescriptor{
      .label = "GXCore Pipeline Layout",
      .bindGroupLayoutCount = layoutCount,
      .bindGroupLayouts = bindGroupLayouts.data(),
  };
  const auto pipelineLayout = g_device.CreatePipelineLayout(&layoutDescriptor);

  // Fixed decoded-vertex layout (gxruntime/gxcore/shader.hpp). The normal
  // (location 8) is only declared by the lit shader, so add it to the pipeline
  // only when the key is lit — WGSL requires the vertex layout to satisfy every
  // shader input.
  std::vector<wgpu::VertexAttribute> attributes{
      wgpu::VertexAttribute{
          .format = wgpu::VertexFormat::Float32x3,
          .offset = gxc::kVertexPosOffset,
          .shaderLocation = 0,
      },
      wgpu::VertexAttribute{
          .format = wgpu::VertexFormat::Uint32,
          .offset = gxc::kVertexPosMtxOffset,
          .shaderLocation = 1,
      },
      wgpu::VertexAttribute{
          .format = wgpu::VertexFormat::Unorm8x4,
          .offset = gxc::kVertexColor0Offset,
          .shaderLocation = 2,
      },
      wgpu::VertexAttribute{
          .format = wgpu::VertexFormat::Unorm8x4,
          .offset = gxc::kVertexColor1Offset,
          .shaderLocation = 3,
      },
      wgpu::VertexAttribute{
          .format = wgpu::VertexFormat::Float32x2,
          .offset = gxc::kVertexUvOffset,
          .shaderLocation = 4,
      },
      wgpu::VertexAttribute{
          .format = wgpu::VertexFormat::Float32x2,
          .offset = gxc::kVertexUvOffset + 8,
          .shaderLocation = 5,
      },
      wgpu::VertexAttribute{
          .format = wgpu::VertexFormat::Float32x2,
          .offset = gxc::kVertexUvOffset + 16,
          .shaderLocation = 6,
      },
      wgpu::VertexAttribute{
          .format = wgpu::VertexFormat::Float32x2,
          .offset = gxc::kVertexUvOffset + 24,
          .shaderLocation = 7,
      },
  };
  // Item-5 texgen inputs must mirror the generator's VertexIn: emboss needs the
  // NBT normal/binormal/tangent + light dir; a Color1/emboss key that is unlit
  // still declares the normal (location 8). Detect emboss demand from the key.
  bool has_emboss = false;
  for (std::uint32_t i = 0; i < key.shader.num_tex_gens; ++i) {
    if (static_cast<gxc::TexGenType>(key.shader.tex_gens[i].texgentype) ==
        gxc::TexGenType::EmbossMap)
      has_emboss = true;
  }
  // Mirror the generator exactly: locations 8/10/11 are declared only when the
  // vertex FORMAT carries that attribute. A lit/emboss draw whose format omits
  // it reads the cached fallback from the uniform instead (I_CACHED_NORMAL), so
  // the shader does not declare the input and the layout must not provide it.
  // The ubershader declares every input (the fixed layout always carries them).
  if (uber || ((key.shader.lit_valid != 0 || has_emboss || gxc::shader_texgen_uses_row(key.shader, 1u)) &&
               key.shader.has_vertex_normal != 0)) {
    attributes.push_back(wgpu::VertexAttribute{
        .format = wgpu::VertexFormat::Float32x3,
        .offset = gxc::kVertexNormalOffset,
        .shaderLocation = 8,
    });
  }
  if (uber || key.shader.has_tex_mtx_idx != 0) {
    attributes.push_back(wgpu::VertexAttribute{
        .format = wgpu::VertexFormat::Uint32,
        .offset = gxc::kVertexTexMtxIdxOffset,
        .shaderLocation = 9,
    });
  }
  if (uber || ((has_emboss || gxc::shader_texgen_uses_row(key.shader, 4u)) && key.shader.has_vertex_binormal != 0)) {
    attributes.push_back(wgpu::VertexAttribute{
        .format = wgpu::VertexFormat::Float16x4,
        .offset = gxc::kVertexBinormalOffset,
        .shaderLocation = 10,
    });
  }
  if (uber || ((has_emboss || gxc::shader_texgen_uses_row(key.shader, 3u)) && key.shader.has_vertex_tangent != 0)) {
    attributes.push_back(wgpu::VertexAttribute{
        .format = wgpu::VertexFormat::Float16x4,
        .offset = gxc::kVertexTangentOffset,
        .shaderLocation = 11,
    });
  }
  const wgpu::VertexBufferLayout vertexLayout{
      .stepMode = wgpu::VertexStepMode::Vertex,
      .arrayStride = gxc::kVertexStrideBytes,
      .attributeCount = attributes.size(),
      .attributes = attributes.data(),
  };

  const bool depthCompare = key.depth_test != 0;
  const wgpu::DepthStencilState depthStencil{
      .format = g_graphicsConfig.depthFormat,
      .depthWriteEnabled = depthCompare && key.depth_update != 0,
      .depthCompare =
          depthCompare ? to_compare(static_cast<gxc::CompareMode>(
                             key.depth_func))
                       : wgpu::CompareFunction::Always,
  };

  // GC subtract mode forces ONE/ONE with dst - src (Dolphin RenderState).
  wgpu::BlendState blendState{};
  if (key.blend_subtract != 0) {
    blendState.color = {
        .operation = wgpu::BlendOperation::ReverseSubtract,
        .srcFactor = wgpu::BlendFactor::One,
        .dstFactor = wgpu::BlendFactor::One,
    };
    blendState.alpha = blendState.color;
  } else {
    blendState.color = {
        .operation = wgpu::BlendOperation::Add,
        .srcFactor = to_blend_factor_src(
            static_cast<gxc::SrcBlendFactor>(key.src_factor)),
        .dstFactor = to_blend_factor_dst(
            static_cast<gxc::DstBlendFactor>(key.dst_factor)),
    };
    blendState.alpha = blendState.color;
  }
  auto writeMask = wgpu::ColorWriteMask::None;
  if (key.color_update != 0) {
    writeMask |= wgpu::ColorWriteMask::Red | wgpu::ColorWriteMask::Green |
                 wgpu::ColorWriteMask::Blue;
  }
  if (key.alpha_update != 0)
    writeMask |= wgpu::ColorWriteMask::Alpha;
  const bool blending =
      key.blend_enable != 0 || key.blend_subtract != 0;
  const wgpu::ColorTargetState colorTarget{
      .format = g_graphicsConfig.surfaceConfiguration.format,
      .blend = blending ? &blendState : nullptr,
      .writeMask = writeMask,
  };
  const wgpu::FragmentState fragmentState{
      .module = module,
      .entryPoint = "fs_main",
      .targetCount = 1,
      .targets = &colorTarget,
  };

  auto cullMode = wgpu::CullMode::None;
  switch (static_cast<gxc::CullMode>(key.cull_mode)) {
  case gxc::CullMode::Back:
    cullMode = wgpu::CullMode::Back;
    break;
  case gxc::CullMode::Front:
    cullMode = wgpu::CullMode::Front;
    break;
  default:
    break; // None here; All was skipped at plan time
  }

  const wgpu::RenderPipelineDescriptor descriptor{
      .label = "GXCore Pipeline",
      .layout = pipelineLayout,
      .vertex =
          wgpu::VertexState{
              .module = module,
              .entryPoint = "vs_main",
              .bufferCount = 1,
              .buffers = &vertexLayout,
          },
      .primitive =
          wgpu::PrimitiveState{
              .topology = wgpu::PrimitiveTopology::TriangleList,
              // Substrate winding convention (gx/gx.cpp to_primitive_state).
              .frontFace = wgpu::FrontFace::CW,
              .cullMode = cullMode,
          },
      .depthStencil = &depthStencil,
      .multisample =
          wgpu::MultisampleState{
              .count = config.msaaSamples,
          },
      .fragment = &fragmentState,
  };
  return finish(descriptor, wgsl);
}
} // namespace

namespace {
// Ubershader pipeline of config's fixed state. State a pipeline ignores is zeroed so equivalent
// states share one uber pipeline (blend factors without blending, depth func without the test).
PipelineConfig uber_config(const PipelineConfig& c) {
  PipelineConfig u{};
  u.version = GXCoreUberConfigVersion | (c.version & GXCoreVsStorageVersionBit);
  gxc::PipelineKey& k = u.key;
  k.cull_mode = c.key.cull_mode;
  k.depth_test = c.key.depth_test;
  k.depth_func = c.key.depth_test != 0 ? c.key.depth_func : 0;
  k.depth_update = c.key.depth_test != 0 ? c.key.depth_update : 0;
  k.blend_subtract = c.key.blend_subtract;
  k.blend_enable = c.key.blend_subtract != 0 ? 0 : c.key.blend_enable;
  if (k.blend_enable != 0) {
    k.src_factor = c.key.src_factor;
    k.dst_factor = c.key.dst_factor;
  }
  k.color_update = c.key.color_update;
  k.alpha_update = c.key.alpha_update;
  k.shader.pad3 = gxc::uber_alpha_test(c.key.shader) ? 1 : 0;  // module variant (build_pipeline)
  u.msaaSamples = c.msaaSamples;
  return u;
}

// Requests the uber pipeline (front of the compile queue) once per state; returns its ref.
PipelineRef uber_pipeline_ref(const PipelineConfig& c) {
  const PipelineConfig u = uber_config(c);
  const PipelineRef ref = xxh3_hash(u, static_cast<HashType>(ShaderType::GXCore));
  static std::mutex s_mutex;
  static absl::flat_hash_set<PipelineRef> s_requested;
  {
    std::lock_guard lock{s_mutex};
    if (!s_requested.insert(ref).second)
      return ref;
  }
  request_pipeline_first(ShaderType::GXCore, u, [u] { return create_pipeline(u); },
                         [u](std::function<void(wgpu::RenderPipeline)> done) {
                           create_pipeline_async(u, std::move(done));
                         });
  return ref;
}

// Texture + sampler for the uber bind group's unused texmap slots (never sampled).
struct UberDummy {
  wgpu::Texture texture;
  wgpu::TextureView view;
  wgpu::Sampler sampler;
};
const UberDummy& uber_dummy() {
  static const UberDummy s_dummy = [] {
    UberDummy d;
    const wgpu::TextureDescriptor td{
        .label = "GXCore uber dummy texture",
        .usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst,
        .dimension = wgpu::TextureDimension::e2D,
        .size = {1, 1, 1},
        .format = wgpu::TextureFormat::RGBA8Unorm,
        .mipLevelCount = 1,
        .sampleCount = 1,
    };
    d.texture = g_device.CreateTexture(&td);
    d.view = d.texture.CreateView();
    const wgpu::SamplerDescriptor sd{.label = "GXCore uber dummy sampler"};
    d.sampler = g_device.CreateSampler(&sd);
    return d;
  }();
  return s_dummy;
}

std::atomic<uint32_t> g_uberDraws{0};
} // namespace

void prepare_uber_pipeline(const PipelineConfig& config) {
  static const bool s_off = std::getenv("SH_NO_UBER") != nullptr;
  if (!s_off)
    uber_pipeline_ref(config);
}

wgpu::RenderPipeline create_pipeline(const PipelineConfig& config) {
  return build_pipeline(config, [](const wgpu::RenderPipelineDescriptor& descriptor, const std::string& wgsl) {
    wgpu::RenderPipeline pipeline = g_device.CreateRenderPipeline(&descriptor);
    if (pop_pipeline_scopes()) {
      dump_rejected_pipeline(wgsl);
      return wgpu::RenderPipeline{};
    }
    return pipeline;
  });
}

// Parallel compile: Dawn runs the HLSL/DXC compile and PSO creation of each async pipeline on its
// worker pool, so the pipeline thread can keep several in flight instead of one at a time. done
// runs on whichever thread completes it (AllowSpontaneous), possibly before this returns.
void create_pipeline_async(const PipelineConfig& config, std::function<void(wgpu::RenderPipeline)> done) {
  build_pipeline(config, [&](const wgpu::RenderPipelineDescriptor& descriptor, const std::string& wgsl) {
    if (pop_pipeline_scopes()) {
      dump_rejected_pipeline(wgsl);
      done({});
      return 0;
    }
    g_device.CreateRenderPipelineAsync(
        &descriptor, wgpu::CallbackMode::AllowSpontaneous,
        [done = std::move(done), wgsl](wgpu::CreatePipelineAsyncStatus status, wgpu::RenderPipeline pipeline,
                                       wgpu::StringView message) {
          if (status != wgpu::CreatePipelineAsyncStatus::Success) {
            Log.error("pipeline rejected (draws using it are skipped): {}", message);
            dump_rejected_pipeline(wgsl);
            done({});
            return;
          }
          done(std::move(pipeline));
        });
    return 0;
  });
}

// Encoder state of the current render pass (render worker thread), so that render() skips the
// calls that would set what is already set: Dawn validates and records every call, and a frame
// re-encodes ~400-2000 draws per present (each in-between present of interpolation too). The
// geometry buffers are bound once per pass and the draw's place in them is given as first index /
// base vertex (same vertices fetched; the shaders do not read vertex_index). reset_render_state()
// at each pass start and after any draw of another renderer (they set their own state).
// SH_ENCODE_DEDUP=0: one call per binding as before (comparison).
namespace {
struct EncState {
  const void* vbuf = nullptr;
  uint32_t vphase = UINT32_MAX;
  const void* ibuf = nullptr;
  uint64_t group[4] = {};   // 0 = unknown; bind group id (texture) or uniform tag
  uint32_t goff[4] = {};
  uint32_t bgGen[4] = {};   // bind group cache generation when a texture group was looked up
};
thread_local EncState t_enc;
// SH_ENCODE_DEDUP=2 (verification): on and off on alternate frames (the images must not differ).
const int g_encMode = [] {
  const char* e = std::getenv("SH_ENCODE_DEDUP");
  return e == nullptr ? 1 : std::atoi(e);
}();
thread_local bool g_encDedup = g_encMode != 0;
constexpr uint64_t kUniformTag = 0x8000000000000000ull;  // group holding g_uniformBindGroup
constexpr uint64_t kVsStorageTag = kUniformTag | 1u;       // group 1 con g_vsStorageBindGroup
constexpr uint32_t kVsStride = sizeof(gxc::VertexShaderConstants);
}  // namespace

void reset_render_state() {
  t_enc = EncState{};
  if (g_encMode == 2)
    g_encDedup = (g_frameCounter & 1u) != 0;
}

static void set_uniform_group(const wgpu::RenderPassEncoder& pass, uint32_t slot, uint32_t offset) {
  if (g_encDedup && t_enc.group[slot] == kUniformTag && t_enc.goff[slot] == offset)
    return;
  const std::array offsets{offset};
  ++g_enc.bg[slot];
  pass.SetBindGroup(slot, g_uniformBindGroup, offsets.size(), offsets.data());
  t_enc.group[slot] = kUniformTag;
  t_enc.goff[slot] = offset;
}

// Group 1 = constantes VS: el bind group storage (una vez por pass) o el uniforme en el offset del
// draw.
static void set_vs_group(const wgpu::RenderPassEncoder& pass, const DrawData& data) {
  if (!data.vsStorage) {
    set_uniform_group(pass, 1, data.uniformRange.offset);
    return;
  }
  if (g_encDedup && t_enc.group[1] == kVsStorageTag)
    return;
  ++g_enc.bg[1];
  pass.SetBindGroup(1, g_vsStorageBindGroup);
  t_enc.group[1] = kVsStorageTag;
  t_enc.goff[1] = 0;
}

static void set_texture_group(const wgpu::RenderPassEncoder& pass, uint32_t slot, BindGroupRef id,
                              const wgpu::BindGroup& bg, uint32_t gen) {
  const uint64_t key = static_cast<uint64_t>(id) & ~kUniformTag;
  if (g_encDedup && key != 0 && t_enc.group[slot] == key)
    return;

  ++g_enc.bg[slot];
  pass.SetBindGroup(slot, bg);
  t_enc.group[slot] = key;
  t_enc.goff[slot] = 0;
  t_enc.bgGen[slot] = gen;
}

// The texture group of this id is already bound in this pass, found in the cache under the current
// generation: set_texture_group would skip it, so the cache lookup (mutex + refcount) is not needed.
static bool texture_group_bound(uint32_t slot, BindGroupRef id) {
  const uint64_t key = static_cast<uint64_t>(id) & ~kUniformTag;
  return g_encDedup && key != 0 && t_enc.group[slot] == key && t_enc.bgGen[slot] == bind_group_generation();
}

static void draw_geometry(const DrawData& data, const wgpu::RenderPassEncoder& pass) {
  const wgpu::Buffer& vb = data.vCached ? g_geomVertexBuffer : g_vertexBuffer;
  const wgpu::Buffer& ib = data.iCached ? g_geomIndexBuffer : g_indexBuffer;
  // Constantes VS en storage: el shader las indexa con instance_index (1 instancia).
  const uint32_t firstInstance = data.vsStorage ? data.uniformRange.offset / kVsStride : 0u;
  if (!g_encDedup) {
    pass.SetVertexBuffer(0, vb, data.vertRange.offset, data.vertRange.size);
    pass.SetIndexBuffer(ib, wgpu::IndexFormat::Uint16, data.idxRange.offset, data.idxRange.size);
    pass.DrawIndexed(data.indexCount, 1, 0, 0, firstInstance);
    return;
  }
  // The vertex buffer is bound at the draw's offset modulo the stride (4-byte aligned pushes: at
  // most 22 phases), the rest of the offset becomes the base vertex.
  constexpr uint32_t kStride = gxc::kVertexStrideBytes;
  const uint32_t phase = data.vertRange.offset % kStride;
  const int32_t baseVertex = static_cast<int32_t>((data.vertRange.offset - phase) / kStride);
  ++g_enc.draws;
  if (t_enc.vbuf != vb.Get() || t_enc.vphase != phase) {
    ++g_enc.vb;
    pass.SetVertexBuffer(0, vb, phase, wgpu::kWholeSize);
    t_enc.vbuf = vb.Get();
    t_enc.vphase = phase;
  }
  if (t_enc.ibuf != ib.Get()) {
    ++g_enc.ib;
    pass.SetIndexBuffer(ib, wgpu::IndexFormat::Uint16, 0, wgpu::kWholeSize);

    t_enc.ibuf = ib.Get();
  }
  pass.DrawIndexed(data.indexCount, 1, data.idxRange.offset / 2u, baseVertex, firstInstance);
}

void render(const DrawData& data, const wgpu::RenderPassEncoder& pass) {
  // Hybrid mode: the specific pipeline wasn't ready at submit; if it still isn't, draw with the
  // ubershader of this fixed state instead of skipping the draw.
  if (data.uberPipeline != 0 && (data.forceUber || !try_bind_pipeline(data.pipeline, pass))) {
    if (!try_bind_pipeline(data.uberPipeline, pass)) {
      count_skipped_draw();
      return;
    }
    const uint32_t uberGen = bind_group_generation();
    wgpu::BindGroup tex = find_bind_group(data.uberTextureBindGroup);
    if (!tex)
      return;
    g_uberDraws.fetch_add(1, std::memory_order_relaxed);
    set_vs_group(pass, data);
    set_uniform_group(pass, 2, data.uberUniformRange.offset);
    set_texture_group(pass, 3, data.uberTextureBindGroup, tex, uberGen);
    draw_geometry(data, pass);
    return;
  }
  // group 2 = texture; with TEV, group 2 = PS uniform (same dynamic-uniform bind group, its own
  // offset) and group 3 = texture.
  const uint32_t texSlot = data.tev ? 3u : 2u;
  wgpu::BindGroup tex;
  uint32_t texGen = 0;
  if (data.textureBindGroup != 0 && !texture_group_bound(texSlot, data.textureBindGroup)) {
    texGen = bind_group_generation();
    tex = find_bind_group(data.textureBindGroup);
    if (!tex)
      return;
  }
  if (!bind_pipeline(data.pipeline, pass)) {
    return;
  }
  set_vs_group(pass, data);
  if (data.tev)
    set_uniform_group(pass, 2, data.pixelUniformRange.offset);
  if (tex)
    set_texture_group(pass, texSlot, data.textureBindGroup, tex, texGen);
  draw_geometry(data, pass);
}

void reset_texture_cache() {
  for (HdAtlasSlot& s : g_hdAtlas)
    s = {};
  g_texPool.clear();
  g_textureCache.clear();
  g_textureAddrKey.clear();
  g_efbCopyTextures.clear();
  g_textureCacheStats = {};
}

const TextureCacheStats& texture_cache_stats() { return g_textureCacheStats; }

// Resolve the current EFB region into a texture the guest-identity path can bind
// later, keyed by the copy's destination address (63/S16). Mirrors aurora
// lib/dolphin/gx/GXFrameBuffer.cpp copy_tex on the same substrate: map the EFB
// source rect through the logical->render scaling, allocate (or reuse) a resolve
// target, then gfx::resolve_pass — which converts per format (tex_copy_conv,
// incl. depth targets) and optionally clears the EFB to the game's copy-clear
// color/Z afterwards. The bound draw's geometry is already in the pass (the
// sink flushed the pending draw before firing this).
void copy_efb_to_texture(const gxc::EfbCopyCommand& cmd) {
  // Mirror the copy-clear color/Z (BP 0x4F-0x51 at this copy) into the gx
  // state GXSetCopyClear would have written: begin_frame's pass-0 EFB clear
  // reads g_gxState.clearColor/clearDepth, and in gxcore mode the live gx
  // layer that normally maintains them is bypassed. Without this every frame
  // cleared to the default alpha=1 and e.g. the Strikers shadow-grab alpha
  // background inverted (glxSwap display-copy clears to {0,0,0,0}).
  gx::g_gxState.clearColor = {
      static_cast<float>(cmd.clear_r) / 255.f,
      static_cast<float>(cmd.clear_g) / 255.f,
      static_cast<float>(cmd.clear_b) / 255.f,
      static_cast<float>(cmd.clear_a) / 255.f,
  };
  gx::g_gxState.clearDepth = cmd.clear_z;
  static const bool s_dispLog = std::getenv("SH_TEV_DUMP") != nullptr;
  if (s_dispLog && cmd.format == 0xFu) {
    static uint32_t s_last = 0xFFFFFFFFu;
    const uint32_t rgba = cmd.clear_r << 24 | cmd.clear_g << 16 | cmd.clear_b << 8 | cmd.clear_a;
    if (rgba != s_last) {
      s_last = rgba;
      if (FILE* f = std::fopen("displog.txt", "a")) {
        std::fprintf(f, "dispcopy clear%d rgba %08X z%06X\n", cmd.clear, rgba, cmd.clear_z);
        std::fclose(f);
      }
    }
  }
  if (cmd.format == 0xFu) {
    // Display copy (GXCopyDisp): no texture destination; its requested clear
    // becomes the next frame's EFB clear via the state mirrored above.
    return;
  }
  // No frame being recorded (begin_frame failed, or the game is quitting): nothing to copy into.
  if (!gfx::frame_open())
    return;
  const auto fmt = static_cast<GXTexFmt>(cmd.format);
  static const bool s_efbLog = std::getenv("SH_TEV_DUMP") != nullptr;
  if (s_efbLog) {
    static int s_logged = 0;
    if (s_logged < 400) {
      ++s_logged;
      static FILE* s_f = std::fopen("efblog.txt", "w");
      if (s_f) std::fprintf(s_f, "efbcopy dst%08X fmt%02X src %u,%u %ux%u clear%d rgba %u %u %u %u z%06X upd%d%d%d\n",
                   cmd.dest_address, cmd.format, cmd.src_x, cmd.src_y, cmd.width, cmd.height, cmd.clear,
                   cmd.clear_r, cmd.clear_g, cmd.clear_b, cmd.clear_a, cmd.clear_z, cmd.color_update,
                   cmd.alpha_update, cmd.depth_update);
      if (s_f) std::fflush(s_f);
    }
  }
  const gfx::ClipRect srcRect = gx::map_logical_scissor(gfx::ClipRect{
      .x = static_cast<int32_t>(cmd.src_x),
      .y = static_cast<int32_t>(cmd.src_y),
      .width = static_cast<int32_t>(cmd.width),
      .height = static_cast<int32_t>(cmd.height),
  });
  const uint32_t dstWidth = static_cast<uint32_t>(std::max(srcRect.width, 1));
  const uint32_t dstHeight = static_cast<uint32_t>(std::max(srcRect.height, 1));

  auto it = g_efbCopyTextures.find(cmd.dest_address);
  if (it == g_efbCopyTextures.end() || !it->second) {
    TextureHandle handle;
    if (gfx::tex_copy_conv::needs_conversion(fmt)) {
      handle = gfx::new_conv_texture(dstWidth, dstHeight, fmt, "GXCore Copy Conv");
    } else {
      handle = gfx::new_render_texture(dstWidth, dstHeight, GX_TF_RGBA8,
                                       "GXCore Copy");
    }
    it = g_efbCopyTextures.insert_or_assign(cmd.dest_address, handle).first;
  }
  if (!it->second) {
    return;
  }
  float clearDepthValue = static_cast<float>(cmd.clear_z) / 16777215.f;
  if (gx::UseReversedZ) {
    clearDepthValue = 1.f - clearDepthValue;
  }
  gfx::resolve_pass(it->second, srcRect, cmd.clear && cmd.color_update,
                    cmd.clear && cmd.alpha_update,
                    cmd.clear && cmd.depth_update,
                    Vec4<float>{static_cast<float>(cmd.clear_r) / 255.f,
                                static_cast<float>(cmd.clear_g) / 255.f,
                                static_cast<float>(cmd.clear_b) / 255.f,
                                static_cast<float>(cmd.clear_a) / 255.f},
                    clearDepthValue, fmt);
}

struct CapturedDraw {
  DrawData data;
  Viewport viewport;
  ClipRect scissor;
};
struct Capture {
  std::vector<CapturedDraw> draws;
};
static Capture* g_capture = nullptr;

// SH_DRAW_TOP=1 (debug): every 120 frames, the frame's biggest draws by vertex count to drawtop.txt
// (what fills the vertex staging buffer).
static void draw_top_note(const gxc::DrawPlan& plan) {
  struct Item { std::uint32_t verts, idx, tex, tw, th, fmt; bool ui; };
  static std::vector<Item> s_items;
  static std::uint64_t s_frame = 0;
  static std::uint64_t s_n = 0;
  if (gfx::g_frameCounter != s_frame) {
    if (s_frame != 0 && ++s_n % 120 == 0 && !s_items.empty()) {
      static FILE* f = std::fopen("drawtop.txt", "w");
      std::sort(s_items.begin(), s_items.end(), [](const Item& a, const Item& b) { return a.verts > b.verts; });
      std::uint64_t tv = 0, ti = 0;
      for (const Item& it : s_items)
        tv += it.verts, ti += it.idx;
      if (f) {
        std::fprintf(f, "frame %llu: %zu draws, %llu verts (%.1f MB), %llu idx\n", (unsigned long long)s_frame,
                     s_items.size(), (unsigned long long)tv, tv * gxc::kVertexStrideBytes / 1048576.0,
                     (unsigned long long)ti);
        for (std::size_t i = 0; i < s_items.size() && i < 12; ++i)
          std::fprintf(f, "  %6u verts %6u idx tex %08X %ux%u fmt %u%s\n", s_items[i].verts, s_items[i].idx,
                       s_items[i].tex, s_items[i].tw, s_items[i].th, s_items[i].fmt, s_items[i].ui ? " ui" : "");
        std::fflush(f);
      }
    }
    s_items.clear();
    s_frame = gfx::g_frameCounter;
  }
  s_items.push_back({plan.vertex_count, static_cast<std::uint32_t>(plan.indices.size()),
                     plan.has_texture ? plan.tex_address : 0u, plan.tex_width, plan.tex_height, plan.tex_format,
                     plan.ui_2d});
}

// Persistent geometry cache. ~90% of a frame's draws carry the same final vertex/index bytes as a
// draw of the previous frame (static level geometry: only the matrices, separate uniforms, move).
// Such a draw is uploaded once and then drawn from g_geomVertexBuffer/g_geomIndexBuffer: the
// per-frame staging traffic drops to the bytes that really changed. Keyed by the exact bytes, so a
// hit draws precisely what an upload would have. Entries go in only on their second consecutive
// frame (one-off and CPU-skinned geometry stays out). The buffers are two halves used as
// generations: entries of the current and the previous generation are valid; when the current
// half fills, the next frame starts a new generation over the oldest half (its entries die; live
// previous-generation hits are copied forward). Cache copies are encoded at frame end, after the
// frame's passes, so a region is never rewritten under a draw of the frame that reads it.
// SH_GEOM_CACHE=0 turns it off.
namespace {
struct GeomEntry {
  uint32_t v, i;          // absolute offsets in the cache buffers
  uint32_t vsize, isize;  // exact byte sizes
  uint32_t gen;
  uint64_t frame;  // frame that queued its copy: not drawable before that frame ends
};
struct GeomCacheState {
  absl::flat_hash_map<uint64_t, GeomEntry> map;
  absl::flat_hash_set<uint64_t> seenPrev, seenCur;
  uint64_t frame = ~0ull;
  uint32_t epoch = ~0u;
  uint32_t gen = 2;
  uint32_t vtop = 0, itop = 0;  // bump offsets inside the current half
  bool full = false;
};
GeomCacheState g_geom;
uint64_t g_geomHits = 0, g_geomInserts = 0, g_geomMisses = 0, g_geomHitBytes = 0, g_geomMissBytes = 0;

const bool g_geomOn = [] {
  const char* e = std::getenv("SH_GEOM_CACHE");
  return e == nullptr || std::atoi(e) != 0;
}();

void geom_new_frame() {
  auto& g = g_geom;
  if (g.epoch != g_geomCacheEpoch) {  // cache buffers (re)created: nothing in them is ours
    g.epoch = g_geomCacheEpoch;
    g.map.clear();
    g.seenPrev.clear();
    g.seenCur.clear();
    g.gen += 2;
    g.vtop = g.itop = 0;
    g.full = false;
  }
  g.frame = g_frameCounter;
  std::swap(g.seenPrev, g.seenCur);
  g.seenCur.clear();
  if (g.full) {
    ++g.gen;
    g.vtop = g.itop = 0;
    g.full = false;
    for (auto it = g.map.begin(); it != g.map.end();) {
      if (it->second.gen + 1u < g.gen)
        g.map.erase(it++);
      else
        ++it;
    }
  }
}

// vertRange/idxRange from the cache (cached = true) or from this frame's staging push (which may
// also be copied into the cache). False: staging full, the draw is dropped.
bool geom_place(const gxc::DrawPlan& plan, Range& vertRange, Range& idxRange, bool& cached) {
  cached = false;
  const uint32_t vBytes = static_cast<uint32_t>(plan.vertices.size() * sizeof(float));
  const uint32_t iBytes = static_cast<uint32_t>(plan.indices.size() * sizeof(uint16_t));
  if (!g_geomOn) {
    if (!frame_has_room(vBytes, iBytes, 64 * 1024))
      return false;
    vertRange = push_verts(reinterpret_cast<const uint8_t*>(plan.vertices.data()), vBytes, 4);
    idxRange = push_indices(reinterpret_cast<const uint8_t*>(plan.indices.data()), iBytes, 4);
    return true;
  }
  auto& g = g_geom;
  if (g.frame != g_frameCounter || g.epoch != g_geomCacheEpoch)
    geom_new_frame();
  const uint64_t h = XXH3_64bits_withSeed(plan.indices.data(), iBytes,
                                          XXH3_64bits(plan.vertices.data(), vBytes) ^
                                              (uint64_t(vBytes) << 32 | iBytes));
  constexpr uint32_t kHalfV = static_cast<uint32_t>(GeomCacheVertexSize / 2);
  constexpr uint32_t kHalfI = static_cast<uint32_t>(GeomCacheIndexSize / 2);
  // SH_GEOM_CACHE_MB=<n>: debug cap on the vertex bytes a generation uses (exercises switches).
  static const uint32_t s_capV = [] {
    const char* e = std::getenv("SH_GEOM_CACHE_MB");
    const uint64_t mb = e != nullptr ? std::strtoull(e, nullptr, 10) : 0;
    return mb != 0 && (mb << 20) < kHalfV ? static_cast<uint32_t>(mb << 20) : kHalfV;
  }();
  auto it = g.map.find(h);
  bool promote = false;
  if (it != g.map.end() && it->second.vsize == vBytes && it->second.isize == iBytes &&
      it->second.frame != g.frame && (it->second.gen == g.gen || it->second.gen + 1u == g.gen)) {
    vertRange = {it->second.v, vBytes};
    idxRange = {it->second.i, iBytes};
    cached = true;
    ++g_geomHits;
    g_geomHitBytes += vBytes + iBytes;
    g.seenCur.insert(h);
    // Previous generation: its half is rewritten at the next switch; copy it forward.
    promote = it->second.gen != g.gen;
    if (!promote || g.full)
      return true;
  }
  // Not twice in one frame (a second identical draw this frame finds the entry just queued).
  const bool insert = (promote || g.seenPrev.contains(h)) &&
                      (it == g.map.end() || it->second.frame != g.frame);
  g.seenCur.insert(h);
  if (!frame_has_room(vBytes, iBytes, 64 * 1024))
    return cached;  // a cached hit still draws; a miss is dropped
  const Range sv = push_verts(reinterpret_cast<const uint8_t*>(plan.vertices.data()), vBytes, 4);
  const Range si = push_indices(reinterpret_cast<const uint8_t*>(plan.indices.data()), iBytes, 4);
  if (!cached) {
    vertRange = sv;
    idxRange = si;
    ++g_geomMisses;
    g_geomMissBytes += vBytes + iBytes;
  }
  if (!insert || g.full)
    return true;
  const uint32_t va = AURORA_ALIGN(vBytes, 4), ia = AURORA_ALIGN(iBytes, 4);
  if (g.vtop + va > s_capV || g.itop + ia > kHalfI) {
    g.full = true;  // new generation from the next frame
    return true;
  }
  const uint32_t half = g.gen & 1u;
  const uint32_t vdst = half * kHalfV + g.vtop, idst = half * kHalfI + g.itop;
  if (!queue_geom_cache_copy(sv, vdst, si, idst))
    return true;
  g.vtop += va;
  g.itop += ia;
  g.map[h] = GeomEntry{vdst, idst, vBytes, iBytes, g.gen, g.frame};
  ++g_geomInserts;
  return true;
}
} // namespace

static bool submit_draw_plan_impl(const gxc::DrawPlan& plan);

// Frame interpolation: the texel hashes of the next game frame's textures, worked out ahead on the
// present thread (in the slack between two presents, prehash_plan) and taken by that frame's first
// present (prehash_use) instead of hashing there: on 4 slow cores about a third of its submit time.
namespace {
struct PreHash {
  uint64_t token;
  uint64_t hash;
};
absl::flat_hash_map<uint64_t, PreHash> g_preHash;  // texel memo key -> hash
uint64_t g_preToken = 0;  // the frame being hashed ahead
uint64_t g_preUse = 0;    // the frame whose hashes the current submits may take (0: none)

uint32_t mip_levels_of(uint32_t mode0, uint32_t mode1) {
  const uint32_t minf = (mode0 >> 5) & 7u;
  if (!(minf == 1u || minf == 2u || minf == 5u || minf == 6u))
    return 1u;
  return std::min(((mode1 >> 8) & 0xFFu) / 16u + 1u, 11u);
}

// Anisotropic filtering extras (smooth filter, anisotropy > 1, 3D draws): a single-level texture gets a
// mip chain of its own at its first decode, so distant and grazing surfaces filter instead of shimmering
// (half the stage textures of Rail Canyon, Frog Forest, Lost Jungle and the special stages have none),
// and the sampler uses mips and AF under any GX min filter. Original (anisotropy 1): the game's own
// filtering (its 4x on the stage floors); No (0): no AF at all, not even the game's.
// SH_AF_OLD=1 (A/B tests): the filtering before these extras and before the game's own 4x.
const bool g_afOld = std::getenv("SH_AF_OLD") != nullptr;
bool af_world(const gxc::DrawPlan& plan) {
  return gxc::g_texture_smooth && gxc::g_texture_anisotropy > 1u && !plan.ui_2d && !g_afOld;
}

inline uint32_t px_load(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return v;
}

// Fully opaque RGBA8 (an alpha-tested fence or leaf would thin out in a box-filtered mip).
bool all_opaque(const uint8_t* px, size_t count) {
  uint8_t a = 255;
  for (size_t i = 0; i < count; ++i)
    a &= px[i * 4u + 3u];
  return a == 255;
}

// Appends the box-filtered (2x2 average) mip chain of a w x h RGBA8 level 0, down to 1x1, as
// new_static_texture_2d reads it. Returns the level count.
uint32_t append_box_mips(std::vector<uint8_t>& px, uint32_t w, uint32_t h) {
  size_t total = 0;
  for (uint32_t lw = w, lh = h;; lw = std::max(lw >> 1, 1u), lh = std::max(lh >> 1, 1u)) {
    total += size_t(lw) * lh * 4u;
    if (lw == 1u && lh == 1u)
      break;
  }
  px.resize(total);
  uint32_t levels = 1;
  size_t src = 0, dst = size_t(w) * h * 4u;
  while (w > 1u || h > 1u) {
    const uint32_t nw = std::max(w >> 1, 1u), nh = std::max(h >> 1, 1u);
    const size_t dx = w > 1u ? 4u : 0u, dy = h > 1u ? size_t(w) * 4u : 0u;  // a 1-wide side repeats
    for (uint32_t y = 0; y < nh; ++y) {
      const uint8_t* r0 = px.data() + src + size_t(2u * y) * w * 4u;
      uint8_t* out = px.data() + dst + size_t(y) * nw * 4u;
      for (uint32_t x = 0; x < nw; ++x, r0 += 8, out += 4) {
        const uint32_t a = px_load(r0), b = px_load(r0 + dx), c = px_load(r0 + dy), d = px_load(r0 + dy + dx);
        const uint32_t lo = (a & 0x00FF00FFu) + (b & 0x00FF00FFu) + (c & 0x00FF00FFu) + (d & 0x00FF00FFu) + 0x00020002u;
        const uint32_t hi = (a >> 8 & 0x00FF00FFu) + (b >> 8 & 0x00FF00FFu) + (c >> 8 & 0x00FF00FFu) +
                            (d >> 8 & 0x00FF00FFu) + 0x00020002u;
        const uint32_t v = (lo >> 2 & 0x00FF00FFu) | (hi >> 2 & 0x00FF00FFu) << 8;
        std::memcpy(out, &v, 4);
      }
    }
    src = dst;
    dst += size_t(nw) * nh * 4u;
    w = nw;
    h = nh;
    ++levels;
  }
  return levels;
}

// Guest addresses decoded again within ~2 s (animated or rewritten textures): no generated mips for a
// while (a rebuild per change, and a texture flipping between mipped and not would pop).
struct GenSeen {
  uint64_t last = 0, quiet_from = 0;
};
absl::flat_hash_map<uint32_t, GenSeen> g_genSeen;

// The bytes resolve_texture_handle hashes: level 0 and the readable mip levels after it.
uint32_t texel_span(uint32_t tsize, uint32_t format, uint32_t width, uint32_t height, uint32_t available,
                    uint32_t levels) {
  uint32_t level_count = 1;
  uint32_t total = gx_level_size(format, width, height);
  for (uint32_t l = 1; l < levels && l < 11u; ++l) {
    const uint32_t lw = std::max(width >> l, 1u), lh = std::max(height >> l, 1u);
    if (lw == 1u && lh == 1u && (width >> l) == 0u && (height >> l) == 0u)
      break;
    const uint32_t ls = gx_level_size(format, lw, lh);
    if (total + ls > available)
      break;
    total += ls;
    level_count = l + 1u;
  }
  if (level_count > 1u)
    tsize = total;
  return std::min(tsize, available);
}

uint64_t texel_memo_key(uint32_t address, uint32_t size, uint32_t format) {
  return (uint64_t)address << 32 ^ (uint64_t)size << 4 ^ (uint64_t)format;
}

void prehash_one(uint32_t address, uint32_t tsize, uint32_t format, uint32_t width, uint32_t height,
                 const void* data, uint32_t available, uint32_t levels) {
  if (data == nullptr || g_efbCopyTextures.contains(address))
    return;
  const uint32_t size = texel_span(tsize, format, width, height, available, levels);
  PreHash& p = g_preHash[texel_memo_key(address, size, format)];
  if (p.token == g_preToken)
    return;
  p = {g_preToken, XXH3_64bits(data, size)};
}
} // namespace

void prehash_begin() {
  ++g_preToken;
  if (g_preHash.size() > 65536)
    g_preHash.clear();
}

void prehash_plan(const gxc::DrawPlan& plan) {
  if (!plan.ok)
    return;
  if (plan.texmap_mask == 0u) {
    if (plan.has_texture)
      prehash_one(plan.tex_address, plan.tex_size, plan.tex_format, plan.tex_width, plan.tex_height,
                  plan.tex_data, plan.tex_available, mip_levels_of(plan.tex_mode0, plan.tex_mode1));
    return;
  }
  for (uint32_t t = 0; t < 8u; ++t) {
    const gxc::PlanTexture& pt = plan.textures[t];
    if ((plan.texmap_mask & (1u << t)) != 0u && pt.valid)
      prehash_one(pt.address, pt.size, pt.format, pt.width, pt.height, pt.data, pt.available,
                  mip_levels_of(pt.mode0, pt.mode1));
  }
}

void prehash_use(bool on) { g_preUse = on ? g_preToken : 0; }

// Constantes VS de un draw: en el búfer de uniformes con la alineación de uniformes (offset
// dinámico) o, en modo storage, en un múltiplo de su tamaño (índice = offset / tamaño).
static Range push_vs_constants(const gxc::VertexShaderConstants* vs, bool storage) {
  const auto* bytes = reinterpret_cast<const uint8_t*>(vs);
  return storage ? push_uniform_strided(bytes, sizeof(*vs), kVsStride) : push_uniform(bytes, sizeof(*vs));
}

// submit_draw_plan_vs: the plan's VS constants replaced by these for that submit.
static const gxc::VertexShaderConstants* g_vsOverride = nullptr;

bool submit_draw_plan_vs(const gxc::DrawPlan& plan, const gxc::VertexShaderConstants& vs) {
  g_vsOverride = &vs;
  const bool ok = submit_draw_plan(plan);
  g_vsOverride = nullptr;
  return ok;
}

bool submit_draw_plan(const gxc::DrawPlan& plan) {
  if (!gxc::g_prof_on)
    return submit_draw_plan_impl(plan);
  const std::uint64_t t0 = gxc::prof_now();
  {
    // Repeat rate: draws whose final vertices+indices equal a draw of the previous frame.
    static absl::flat_hash_set<uint64_t> s_prev, s_cur;
    static uint64_t s_frame = 0, s_frames = 0, s_n = 0, s_hit = 0, s_bytes = 0, s_hitBytes = 0, s_hashNs = 0;
    if (s_frame != g_frameCounter) {
      s_frame = g_frameCounter;
      std::swap(s_prev, s_cur);
      s_cur.clear();
      if (++s_frames == 120) {
        if (FILE* f = std::fopen("cacheprof.txt", "a")) {
          std::fprintf(f, "repetidos %.1f%% draws %.1f%% bytes | %.2f MB/frame | hash %.2f ms/frame\n",
                       s_n ? 100.0 * s_hit / s_n : 0.0, s_bytes ? 100.0 * s_hitBytes / s_bytes : 0.0,
                       s_bytes / 120.0 / 1048576.0, s_hashNs / 120.0 / 1e6);
          std::fprintf(f, "  cache: aciertos %.0f fallos %.0f nuevas %.0f por frame | subido %.2f MB evitado %.2f MB por frame | gen %u lleno v%u%% i%u%%%c",
                       g_geomHits / 120.0, g_geomMisses / 120.0, g_geomInserts / 120.0,
                       g_geomMissBytes / 120.0 / 1048576.0, g_geomHitBytes / 120.0 / 1048576.0, g_geom.gen,
                       unsigned(g_geom.vtop * 200ull / GeomCacheVertexSize), unsigned(g_geom.itop * 200ull / GeomCacheIndexSize), 10);
          g_geomHits = g_geomMisses = g_geomInserts = g_geomHitBytes = g_geomMissBytes = 0;
          std::fclose(f);
        }
        s_frames = s_n = s_hit = s_bytes = s_hitBytes = s_hashNs = 0;
      }
    }
    const uint64_t h0 = gxc::prof_now();
    const size_t vb = plan.vertices.size() * sizeof(float), ib = plan.indices.size() * sizeof(uint16_t);
    const uint64_t h = XXH3_64bits_withSeed(plan.indices.data(), ib, XXH3_64bits(plan.vertices.data(), vb));
    s_hashNs += gxc::prof_now() - h0;
    ++s_n;
    s_bytes += vb + ib;
    if (s_prev.contains(h)) {
      ++s_hit;
      s_hitBytes += vb + ib;
    }
    s_cur.insert(h);
  }
  const bool ok = submit_draw_plan_impl(plan);
  gxc::prof_add(2, gxc::prof_now() - t0);
  return ok;
}

static bool submit_draw_plan_impl(const gxc::DrawPlan& plan) {
  if (!plan.ok || plan.vertex_count == 0 || plan.indices.empty() || !gfx::frame_open()) {
    return false;
  }
  static const bool s_drawTop = std::getenv("SH_DRAW_TOP") != nullptr;
  if (s_drawTop)
    draw_top_note(plan);
  // Debug: SH_HIDE_TEX=<hex addr>[,<hex addr>...] skips the draws whose main texture is one of these.
  static const std::vector<uint32_t> s_hideTex = [] {
    std::vector<uint32_t> v;
    for (const char* p = std::getenv("SH_HIDE_TEX"); p != nullptr && *p != '\0';) {
      char* end = nullptr;
      v.push_back((uint32_t)std::strtoul(p, &end, 16));
      p = (end != nullptr && *end == ',') ? end + 1 : nullptr;
    }
    return v;
  }();
  if (!s_hideTex.empty() && plan.has_texture &&
      std::find(s_hideTex.begin(), s_hideTex.end(), plan.tex_address) != s_hideTex.end())
    return true;
  static const bool s_hideSub = std::getenv("SH_HIDE_SUB") != nullptr;  // debug: skip subtract-blend draws
  if (s_hideSub && plan.pipeline.blend_subtract != 0)
    return true;

  if (plan.viewport_valid) {
    // Raw XF viewport -> logical viewport, the raw path's own formula
    // (gx/command_processor.cpp XF 0x1A case).
    const float sx = plan.viewport[0];
    const float sy = plan.viewport[1];
    const float sz = plan.viewport[2];
    const float ox = plan.viewport[3];
    const float oy = plan.viewport[4];
    const float oz = plan.viewport[5];
    const float width = sx * 2.0f;
    const float height = -sy * 2.0f;
    // Upscaled rendering samples sub-pixels the console never does: the game's
    // 2D starts half a pixel in (RenderWare style), which at 1x still covers
    // pixel 0 but leaves the first upscaled row/column empty. Shift by
    // 0.5 - 0.5/scale so the first render pixel center lands on that edge
    // (zero at native 640x480). Each axis on its own: 16:9 at 1x is 853x480,
    // wider only (the left render column stayed empty: white line).
    float shiftX = 0.f, shiftY = 0.f;
    {
      const auto [lw, lh] = gx::logical_fb_size();
      const auto [tw, th] = gfx::get_render_target_size();
      if (lw != 0 && tw > lw)
        shiftX = 0.5f - 0.5f * static_cast<float>(lw) / static_cast<float>(tw);
      if (lh != 0 && th > lh)
        shiftY = 0.5f - 0.5f * static_cast<float>(lh) / static_cast<float>(th);
    }
    // Stretch (not shift) only viewports flush with the framebuffer's top/left
    // edge: the right/bottom edges stay put, so nothing opens on the far side.
    float vl = ox - 342.0f - width / 2.0f;
    float vt = oy - 342.0f - height / 2.0f;
    float vw = width, vh = height;
    if (std::fabs(vl) < 1.0f) { vl -= shiftX; vw += shiftX; }
    if (std::fabs(vt) < 1.0f) { vt -= shiftY; vh += shiftY; }
    gx::set_logical_viewport({
        .left = vl,
        .top = vt,
        .width = vw,
        .height = vh,
        .znear = (oz - sz) / 1.6777215e7f,
        .zfar = oz / 1.6777215e7f,
    });
  }

  if (plan.scissor_valid) {
    const gfx::ClipRect sc{.x = plan.scissor[0], .y = plan.scissor[1], .width = plan.scissor[2],
                           .height = plan.scissor[3]};
    static const bool s_log = std::getenv("SH_TEV_DUMP") != nullptr;
    if (s_log && !(sc == gx::g_gxState.logicalScissor)) {
      static FILE* s_f = std::fopen("scissorlog.txt", "w");
      static int s_n = 0;
      if (s_f && s_n++ < 400) {
        std::fprintf(s_f, "scissor %d,%d %dx%d vp %.1f %.1f %.1f %.1f\n", sc.x, sc.y, sc.width, sc.height,
                     plan.viewport[0], plan.viewport[1], plan.viewport[3], plan.viewport[4]);
        std::fflush(s_f);
      }
    }
    gx::set_logical_scissor(sc);
  }

  // Resolve one texmap's texture to a GPU handle: EFB-copy shadow first, else the
  // guest-identity + content-hash decode cache. Shared by the single-texmap fast
  // path and the multi-texmap path (63/Mfin, e.g. THP YUV Y/U/V on texmap 0/1/2).
  // Mip levels the game stores: only when the min filter uses mipmaps.
  auto mip_levels = [](uint32_t mode0, uint32_t mode1) -> uint32_t { return mip_levels_of(mode0, mode1); };
  const bool world_af = af_world(plan);
  auto resolve_texture_handle =
      [&](uint32_t address, uint32_t tsize, uint32_t format, uint32_t width,
          uint32_t height, const void* data, uint32_t available, bool has_tlut,
          uint32_t tlut_address, uint32_t tlut_format, uint32_t tlut_entries,
          const void* tlut_data, uint32_t tlut_available,
          uint32_t levels) -> TextureHandle {
    auto efbIt = g_efbCopyTextures.find(address);
    if (efbIt != g_efbCopyTextures.end() && efbIt->second) {
      ++g_textureCacheStats.hits;
      return efbIt->second;
    }
    if (data == nullptr)
      return TextureHandle{};
    const auto* bytes = static_cast<const uint8_t*>(data);
    // Mip chain: levels stored back to back after level 0; keep only the
    // levels that are fully readable.
    uint32_t level_count = 1;
    uint32_t level_bytes[11]{};
    level_bytes[0] = std::min(tsize, available);
    {
      uint32_t total = gx_level_size(format, width, height);
      for (uint32_t l = 1; l < levels && l < 11u; ++l) {
        const uint32_t lw = std::max(width >> l, 1u), lh = std::max(height >> l, 1u);
        if (lw == 1u && lh == 1u && (width >> l) == 0u && (height >> l) == 0u)
          break;
        const uint32_t ls = gx_level_size(format, lw, lh);
        if (total + ls > available)
          break;
        level_bytes[l] = ls;
        total += ls;
        level_count = l + 1u;
      }
      if (level_count > 1u)
        tsize = total;
    }
    const uint32_t size = std::min(tsize, available);
    // Replacement set changed (e.g. button style): drop every cached decode.
    static unsigned s_replace_gen = 0;
    if (s_replace_gen != gxc::g_texture_replace_generation) {
      s_replace_gen = gxc::g_texture_replace_generation;
      for (HdAtlasSlot& s : g_hdAtlas)
        s = {};
      g_texPool.clear();
      g_textureCache.clear();
      g_textureAddrKey.clear();
    }
    // Hash the actual source texels (+ TLUT for CI) so a content change under an
    // unchanged guest identity is a distinct cache entry — see TextureKey.
    // Texels are hashed once per frame per (address, size, format): a texture is typically
    // bound by many draws in the same frame.
    struct HashMemo {
      uint64_t frame;
      uint64_t hash;
    };
    static absl::flat_hash_map<uint64_t, HashMemo> s_hashMemo;
    const uint64_t memoKey =
        (uint64_t)address << 32 ^ (uint64_t)size << 4 ^ (uint64_t)format;
    static uint64_t s_seqFrame = 0;
    if (g_texHashFrame != s_seqFrame) {
      s_seqFrame = g_texHashFrame;
      ++g_texSeq;
    }
    uint64_t content_hash;
    bool from_prehash = false;  // hashed ahead on the present thread: the texels may have changed since
    // Bound the memo before taking a reference into it (memo is written again further down).
    if (s_hashMemo.size() >= 65536)
      s_hashMemo.clear();
    auto& memo = s_hashMemo[memoKey];
    if (memo.frame == g_texHashFrame && g_texHashFrame != 0) {
      content_hash = memo.hash;
    } else {
      const auto pre = g_preUse != 0 ? g_preHash.find(memoKey) : g_preHash.end();
      from_prehash = pre != g_preHash.end() && pre->second.token == g_preUse;
      content_hash = from_prehash ? pre->second.hash : XXH3_64bits(bytes, size);
      memo = {g_texHashFrame, content_hash};
    }
    const uint64_t texel_hash = content_hash;  // texels only (palette excluded)
    for (unsigned i = 0; i < gxc::g_watch_count; ++i)
      if (gxc::g_watch_hash[i] == texel_hash)
        gxc::g_watch_seen[i] = gxc::g_hud_frame;
    // Debug: SH_TEX_LOG=<from_s>,<to_s> lists the texel hashes of 2D/HUD draws (tex_log.txt).
    static const char* s_tl = std::getenv("SH_TEX_LOG");
    if (s_tl != nullptr && plan.ui_2d) {
      static const auto t0 = std::chrono::steady_clock::now();
      static const double from = std::atof(s_tl),
                          to = std::strchr(s_tl, ',') ? std::atof(std::strchr(s_tl, ',') + 1) : 1e9;
      static std::unordered_set<uint64_t> s_logged;
      static FILE* tf = std::fopen("tex_log.txt", "w");
      const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      if (tf != nullptr && t >= from && t <= to && s_logged.insert(texel_hash).second) {
        std::fprintf(tf, "t=%.2f hash=%016llx %ux%u f%u addr=%08X\n", t, (unsigned long long)texel_hash, width,
                     height, format, address);
        std::fflush(tf);
      }
    }
    // Small single-level colour textures of 2D/HUD draws get the 4x smoothing upscale:
    // a separate cache identity (the same texels may also be used by 3D draws).
    const bool smooth = gxc::g_ui_smooth && plan.ui_2d && levels <= 1u && width >= 16u &&
                        height >= 16u && width <= 256u && height <= 256u &&
                        width * height <= 32768u && format != 0u && format != 1u &&
                        format != 2u;
    // Bilinear HUD filter: colour bled into cut-out texels (no dark stair-stepped fringe).
    const bool bleed = !smooth && gxc::g_ui_filter == 1 && plan.ui_2d && levels <= 1u &&
                       width * height <= 262144u;
    // AF extras: a single-level power-of-two texture of a 3D draw may get mips of its own (af_world):
    // its own cache identity (the same texels in a 2D draw, or with AF off, keep one level).
    auto pow2 = [](uint32_t v) { return v != 0u && (v & (v - 1u)) == 0u; };
    const bool gen_mips = world_af && levels <= 1u && width >= 8u && height >= 8u && pow2(width) && pow2(height);
    const uint64_t salt = smooth     ? 0x5a17e0d5c0ffee11ull
                          : bleed    ? 0x0b1eed0b1eed5a17ull
                          : gen_mips ? 0x6d1b5eed0a150f16ull
                                     : 0ull;
    content_hash ^= salt;
    // Only the palette entries the format can index: the menus load 256-entry TLUTs for C4
    // textures, and the 480 bytes past their 16 colours hold game data rewritten every frame
    // (OPTIONS / CHALLENGE screens re-decoded ~11 textures per frame, ~30 fps on slower PCs).
    if (gxc::is_ci_format(format) && has_tlut && tlut_data != nullptr) {
      const uint32_t max_entries = format == 8u ? 16u : format == 9u ? 256u : 16384u;
      content_hash = XXH3_64bits_withSeed(
          tlut_data, std::min<uint32_t>(tlut_available, std::min(tlut_entries, max_entries) * 2u),
          content_hash);
    }
    // The TLUT fields only identify colour-indexed textures: a direct-colour one (CMPR, RGB5A3 ...)
    // is bound with whatever TLUT state was left over, and keying on it made two draws of the same
    // texture evict each other every frame.
    const bool ci = gxc::is_ci_format(format);
    TextureKey key{address, tsize, format, width, height, ci ? tlut_address : 0u, ci ? tlut_format : 0u,
                   ci ? tlut_entries : 0u, content_hash};
    auto it = g_textureCache.find(key);
    if (it == g_textureCache.end() && from_prehash) {
      // A miss decodes the bytes there now: key it by their own hash, never the one worked out ahead
      // (the game may have rewritten the texture in between; a stale key would keep the new texels
      // under the old content for good).
      const uint64_t now_hash = XXH3_64bits(bytes, size);
      if (now_hash != texel_hash) {
        memo.hash = now_hash;
        uint64_t h = now_hash ^ salt;
        if (ci && has_tlut && tlut_data != nullptr) {
          const uint32_t max_entries = format == 8u ? 16u : format == 9u ? 256u : 16384u;
          h = XXH3_64bits_withSeed(
              tlut_data, std::min<uint32_t>(tlut_available, std::min(tlut_entries, max_entries) * 2u), h);
        }
        content_hash = key.content_hash = h;
        it = g_textureCache.find(key);
      }
    }
    if (it != g_textureCache.end()) {
      ++g_textureCacheStats.hits;
      if (it->second)
        it->second->lastUse = g_texSeq;
      return it->second;
    }
    // New content for this identity: evict any prior entry cached at the same
    // guest address (its buffer was overwritten) to keep the cache bounded.
    const uint32_t addr_slot = address | (smooth ? 1u : bleed ? 2u : gen_mips ? 4u : 0u);  // addresses are aligned
    auto addrIt = g_textureAddrKey.find(addr_slot);
    // Debug: SH_TEX_MISS=<from_s>,<to_s> lists every texture decode (tex_miss.txt).
    static const char* s_tm = std::getenv("SH_TEX_MISS");
    if (s_tm != nullptr) {
      static const auto t0 = std::chrono::steady_clock::now();
      static const double from = std::atof(s_tm),
                          to = std::strchr(s_tm, ',') ? std::atof(std::strchr(s_tm, ',') + 1) : 1e9;
      static FILE* mf = std::fopen("tex_miss.txt", "w");
      const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      if (mf != nullptr && t >= from && t <= to)
        std::fprintf(mf, "t=%.3f addr=%08X %ux%u f%u lv%u hash=%016llx tlut=%08X prev=%d smooth=%d bleed=%d gen=%d\n",
                     t, address, width, height, format, level_count, (unsigned long long)content_hash, tlut_address,
                     addrIt != g_textureAddrKey.end() ? 1 : 0, smooth ? 1 : 0, bleed ? 1 : 0, gen_mips ? 1 : 0);
    }
    // gxcore owns the decode for every format: produce tightly-packed RGBA8 and
    // upload it as a pre-decoded PC texture (no substrate re-conversion).
    using PerfClock = std::chrono::steady_clock;
    const auto perf_t0 = PerfClock::now();
    ++g_texPerfCount;
    std::vector<uint8_t> decoded;
    uint32_t level_offset = 0;
    for (uint32_t l = 0; l < level_count; ++l) {
      const uint32_t lw = std::max(width >> l, 1u), lh = std::max(height >> l, 1u);
      const uint32_t lsize = l == 0 ? std::min(gx_level_size(format, width, height), size)
                                    : level_bytes[l];
      std::vector<uint8_t> level;
      if (gxc::is_ci_format(format)) {
        if (has_tlut && tlut_data != nullptr)
          level = gxc::decode_ci(format, lw, lh, bytes + level_offset, lsize,
                                 tlut_format, tlut_entries,
                                 static_cast<const uint8_t*>(tlut_data),
                                 tlut_available);
      } else {
        level = gxc::decode_texture(format, lw, lh, bytes + level_offset, lsize);
      }
      if (level.empty()) {
        if (l == 0)
          decoded.clear();
        level_count = l;
        break;
      }
      decoded.insert(decoded.end(), level.begin(), level.end());
      level_offset += lsize;
    }
    const auto perf_t1 = PerfClock::now();
    g_texPerfMs[0] += std::chrono::duration<double, std::milli>(perf_t1 - perf_t0).count();
    auto perf_t2 = perf_t1;
    bool gen_done = false;  // mips of our own (AF extras)
    TextureHandle handle;
    if (!decoded.empty()) {
      if ((width == 512u || width == 1024u) && height == 512u && format == 6u)  // FMV frame
        ++gxc::g_movie_draw_count;
      // Debug: SH_TEX_DUMP=<dir> writes every distinct decoded texture (level 0) as TGA.
      static const char* s_dump_dir = std::getenv("SH_TEX_DUMP");
      if (s_dump_dir != nullptr) {
        static absl::flat_hash_map<uint64_t, bool> s_dumped;
        if (s_dumped.emplace(content_hash ^ (uint64_t(address) * 0x9E3779B97F4A7C15ull), true).second) {
          char path[512];
          std::snprintf(path, sizeof path, "%s/%016llx_%ux%u_f%u_t%016llx_a%08X.tga", s_dump_dir,
                        (unsigned long long)content_hash, width, height, format,
                        (unsigned long long)texel_hash, address);
          if (FILE* f = std::fopen(path, "wb")) {
            const uint8_t hdr[18] = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0,
                                     (uint8_t)width, (uint8_t)(width >> 8),
                                     (uint8_t)height, (uint8_t)(height >> 8), 32, 0x28};
            std::fwrite(hdr, 1, sizeof hdr, f);
            std::vector<uint8_t> bgra(size_t(width) * height * 4);
            for (size_t i = 0; i < size_t(width) * height; ++i) {
              bgra[i * 4 + 0] = decoded[i * 4 + 2];
              bgra[i * 4 + 1] = decoded[i * 4 + 1];
              bgra[i * 4 + 2] = decoded[i * 4 + 0];
              bgra[i * 4 + 3] = decoded[i * 4 + 3];
            }
            std::fwrite(bgra.data(), 1, bgra.size(), f);
            std::fclose(f);
          }
          if (level_count > 1u) {  // every level, raw RGBA8 back to back (<name>.lv<N>.rgba)
            char mpath[560];
            std::snprintf(mpath, sizeof mpath, "%s.lv%u.rgba", path, level_count);
            if (FILE* f = std::fopen(mpath, "wb")) {
              std::fwrite(decoded.data(), 1, decoded.size(), f);
              std::fclose(f);
            }
          }
        }
      }
      uint32_t up_w = width, up_h = height;
      bool own_replacement = false;  // our button art wins over texture packs
      std::vector<uint8_t>* hd_font_buf = nullptr;  // swapped back after the upload
      if (gxc::g_texture_draw_scale != nullptr)
      {
        float shift_x = 0.f;
        const float scale = gxc::g_texture_draw_scale(texel_hash, &shift_x);
        gxc::set_ui_draw_scale(address, scale, shift_x);
      }
      // HD font: the game's text atlas redrawn at 4x with our font (wins over texture packs). Any
      // level count: the subtitle shadow samples the same sheet with a mipmapped filter (the sheet
      // itself has one level), and must get the HD letters too.
      if (gxc::g_hd_font_atlas != nullptr && width == height && (width == 512u || width == 256u) && format == 9u &&
          decoded.size() >= size_t(width) * height * 4u &&
          gxc::g_hd_font_atlas(decoded.data(), width, height, nullptr)) {
        // The 4x buffer (16 MB for 512x512) is kept between texts: a fresh one per text change cost
        // ~5 ms of allocation, zeroing and page faults, and the hook only redraws what changed in it.
        static std::vector<uint8_t> s_hd_font[2];  // 512 atlas / 256 subtitle sheet
        std::vector<uint8_t>& hd = s_hd_font[width == 512u ? 0 : 1];
        hd.resize(size_t(width) * height * 64u);
        gxc::g_hd_font_atlas(decoded.data(), width, height, hd.data());
        decoded.swap(hd);
        hd_font_buf = &hd;
        own_replacement = true;
        up_w = width * 4u;
        up_h = height * 4u;
        level_count = 1;
      } else if (gxc::g_texture_replace != nullptr) {
        std::vector<uint8_t> repl;
        uint32_t rw = 0, rh = 0;
        if (gxc::g_texture_replace(texel_hash, width, height, decoded.data(), repl, rw, rh) &&
            rw != 0u && rh != 0u && repl.size() == size_t(rw) * rh * 4u) {
          decoded = std::move(repl);
          own_replacement = true;
          up_w = rw;
          up_h = rh;
          level_count = 1;  // UI art: single level
        } else if (smooth && level_count == 1u) {
          decoded = gxc::upscale_ui_4x(decoded.data(), width, height);
          up_w = width * 4u;
          up_h = height * 4u;
        } else if (bleed && level_count == 1u) {
          gxc::bleed_transparent(decoded, width, height, 2);
        }
      } else if (smooth && level_count == 1u) {
        decoded = gxc::upscale_ui_4x(decoded.data(), width, height);
        up_w = width * 4u;
        up_h = height * 4u;
      } else if (bleed && level_count == 1u) {
        gxc::bleed_transparent(decoded, width, height, 2);
      }
      perf_t2 = PerfClock::now();
      g_texPerfMs[1] += std::chrono::duration<double, std::milli>(perf_t2 - perf_t1).count();
      // Texture packs (mods/, Dolphin "tex1_" names): keyed by the guest texels as Dolphin does.
      std::optional<TextureHandle> pack;
      bool pack_family_miss = false;
      if (!own_replacement && texture_replacement::has_source_replacements())
        pack = texture_replacement::find_replacement_raw(
            width, height, format, bytes, std::min(gx_level_size(format, width, height), size),
            tlut_data, has_tlut ? std::min<uint32_t>(tlut_available, tlut_entries * 2u) : 0u,
            &pack_family_miss);
      if (pack.has_value() && *pack) {
        handle = *pack;
        ++gxc::g_pack_texture_hits;
        // Debug: SH_PACK_LOG=1 lists the guest textures a texture pack replaced (pack_hits.txt), with
        // the Dolphin hash of the pack file name.
        static FILE* s_pack_log = std::getenv("SH_PACK_LOG") ? std::fopen("pack_hits.txt", "w") : nullptr;
        if (s_pack_log != nullptr)
          std::fprintf(s_pack_log, "%llu addr%08X %ux%u f%u lv%u dolphin %016llx -> %ux%u lv%u\n",
                       (unsigned long long)g_frameCounter, address, width, height, format, level_count,
                       (unsigned long long)XXH64(bytes, std::min(gx_level_size(format, width, height), size), 0),
                       handle->size.width, handle->size.height, handle->mipCount),
              std::fflush(s_pack_log);
      } else {
        if (pack_family_miss && up_w == width && up_h == height &&
            decoded.size() >= size_t(width) * height * 4u) {
          // The pack has this texture's siblings but not it (dialog texts baked in the pack's
          // language; ours is another one): smooth 4x (level 0) with the pack's HD letters.
          const std::vector<uint8_t> lo(decoded.begin(), decoded.begin() + size_t(width) * height * 4u);
          decoded = gxc::upscale_ui_4x(lo.data(), width, height);
          if (gxc::g_hd_text_cells != nullptr)
            gxc::g_hd_text_cells(lo.data(), width, height, decoded.data());
          level_count = 1;
          up_w = width * 4u;
          up_h = height * 4u;
        }
        if (gen_mips && level_count == 1u && !own_replacement && up_w == width && up_h == height &&
            decoded.size() == size_t(width) * height * 4u) {
          if (g_genSeen.size() > 65536u)
            g_genSeen.clear();
          GenSeen& seen = g_genSeen[address];
          const uint64_t frame = g_frameCounter;
          if (seen.last != 0u && frame - seen.last < 120u)
            seen.quiet_from = frame + 600u;  // rewritten texture: none for the next ~10 s
          seen.last = frame;
          if (frame >= seen.quiet_from && all_opaque(decoded.data(), size_t(width) * height)) {
            const auto g0 = PerfClock::now();
            level_count = append_box_mips(decoded, width, height);
            gen_done = true;
            ++g_texGenCount;
            g_texGenBytes += decoded.size() - size_t(width) * height * 4u;
            const double ms = std::chrono::duration<double, std::milli>(PerfClock::now() - g0).count();
            g_texGenMs += ms;
            g_texPerfMs[1] += ms;  // counted with the processing, not the upload
            perf_t2 += std::chrono::duration_cast<PerfClock::duration>(PerfClock::now() - g0);
          }
        }
        const uint32_t mips = std::max(level_count, 1u);
        uint32_t ncells = 0;
        const uint64_t* cells = hd_font_buf != nullptr && width == 512u && mips == 1u && up_w == kHdAtlasW &&
                                        gxc::g_hd_font_cells != nullptr
                                    ? gxc::g_hd_font_cells(&ncells)
                                    : nullptr;
        if (cells != nullptr && ncells == kHdAtlasGrid * kHdAtlasGrid && hd_atlas_upload(decoded, cells, key, handle))
          ;  // kept atlas texture, changed cells only
        else if ((handle = take_recycled(up_w, up_h, mips))) {
          write_texture(*handle, ArrayRef<uint8_t>{decoded.data(), decoded.size()});
          ++g_texRecycled;
        } else {
          handle = new_static_texture_2d(up_w, up_h, mips, GX_TF_RGBA8_PC,
                                         ArrayRef<uint8_t>{decoded.data(), decoded.size()}, false,
                                         "GXCore Texture");
          if (handle)
            handle->recyclable = true;
        }
      }
      if (hd_font_buf != nullptr)
        hd_font_buf->swap(decoded);  // the uploads copy: the buffer keeps this atlas for the next one
      ++g_textureCacheStats.uploads;
      if (gxc::is_ci_format(format))
        ++g_textureCacheStats.ci_uploads;
    } else {
      // CI without a resolved palette, or a format gxcore does not decode: upload
      // the raw GX bytes under the original format (old behavior).
      handle = new_static_texture_2d(width, height, 1, format,
                                     ArrayRef<uint8_t>{bytes, level_bytes[0]}, false,
                                     "GXCore Texture");
      ++g_textureCacheStats.uploads;
      ++g_textureCacheStats.raw_fallback;
    }
    g_texPerfMs[2] += std::chrono::duration<double, std::milli>(PerfClock::now() - perf_t2).count();
    // Debug: SH_TEX_COST=1 logs every new texture costing over 0.5 ms (tex_cost.txt): size, format,
    // HD/replace/upscale path and decode / process / upload split.
    {
      static FILE* s_cost = std::getenv("SH_TEX_COST") != nullptr ? std::fopen("tex_cost.txt", "w") : nullptr;
      if (s_cost != nullptr) {
        const auto perf_t3 = PerfClock::now();
        const double d0 = std::chrono::duration<double, std::milli>(perf_t1 - perf_t0).count();
        const double d1 = std::chrono::duration<double, std::milli>(perf_t2 - perf_t1).count();
        const double d2 = std::chrono::duration<double, std::milli>(perf_t3 - perf_t2).count();
        if (d0 + d1 + d2 > 0.5 || gen_done)
          std::fprintf(s_cost, "%ux%u f%u lv%u hash %016llx | decode %.2f proc %.2f upload %.2f ms | mips propios %u, %.1f ms, %llu KB\n",
                       width, height, format, level_count, (unsigned long long)texel_hash, d0, d1, d2, g_texGenCount,
                       g_texGenMs, (unsigned long long)(g_texGenBytes >> 10)), std::fflush(s_cost);
      }
    }
    // Debug: SH_TEX_CHURN=1 logs every texture decode+upload (tex_churn.txt): which guest textures
    // are rebuilt and how often (same address, new content every frame = churn).
    static FILE* s_churn = std::getenv("SH_TEX_CHURN") ? std::fopen("tex_churn.txt", "w") : nullptr;
    if (s_churn != nullptr) {
      std::fprintf(s_churn, "%llu %08X %ux%u f%u lv%u tex %016llx key %016llx tlut %08X/%u ui%d %.2f ms\n",
                   (unsigned long long)g_frameCounter, address, width, height, format, level_count,
                   (unsigned long long)texel_hash, (unsigned long long)content_hash, tlut_address, tlut_entries,
                   plan.ui_2d ? 1 : 0, std::chrono::duration<double, std::milli>(PerfClock::now() - perf_t0).count());
      std::fflush(s_churn);
    }
    if (handle)
      handle->lastUse = g_texSeq;
    g_textureCache.emplace(key, handle);
    g_textureAddrKey[addr_slot].push(key);  // evicts that address's oldest content past its limit
    return handle;
  };

  // Hybrid mode: when the specific pipeline isn't built yet, also prepare the ubershader's data
  // (render() picks whichever is ready). SH_PIPE_FORCE_UBER=1 draws everything with the uber
  // (validation: captures must match the specific pipelines); SH_NO_UBER=1 turns hybrid off.
  static const bool s_forceUber = std::getenv("SH_PIPE_FORCE_UBER") != nullptr;
  static const bool s_noUber = std::getenv("SH_NO_UBER") != nullptr;
  // SH_VS_STORAGE=2: storage en los frames impares, uniforme en los pares (pipelines marcados con el bit).
  const bool vsStorage = g_vsStorageMode == 1 || (g_vsStorageMode == 2 && (g_frameCounter & 1u) != 0);
  const PipelineConfig pipeConfig{
      .version = GXCorePipelineConfigVersion | (g_vsStorageMode == 2 && vsStorage ? GXCoreVsStorageVersionBit : 0u),
      .key = plan.pipeline,
      .msaaSamples = get_sample_count(),
  };
  const PipelineRef specificRef = pipeline_ref(pipeConfig);
  bool wantUber = false;
  if (!s_noUber) {
    static absl::flat_hash_set<PipelineRef> s_readyRefs;  // render thread only; refs never un-ready
    if (s_forceUber) {
      wantUber = true;
    } else if (!s_readyRefs.contains(specificRef)) {
      if (pipeline_ready(specificRef))
        s_readyRefs.insert(specificRef);
      else
        wantUber = true;
    }
  }
  PipelineRef uberRef = 0;
  if (wantUber) {
    uberRef = uber_pipeline_ref(pipeConfig);
    wantUber = s_forceUber || pipeline_ready(uberRef);
  }
  std::array<TextureHandle, 8> uberTex;
  std::array<wgpu::Sampler, 8> uberSamp;

  BindGroupRef textureBindGroup = 0;
  if (plan.pipeline.shader.textured != 0) {
    // GX TX_SETMODE0 -> WebGPU sampler (wrap 0 clamp / 1 repeat / 2 mirror;
    // mag bit 4 linear; min 0-2 nearest, 4-6 linear).
    // world_af: AF extras for this draw (af_world); has_mips: the bound texture has more than one level.
    auto make_sampler_uncached = [](uint32_t mode0, uint32_t mode1, uint32_t width, uint32_t height,
                                    bool linear, bool world_af, bool has_mips) {
      // GX only repeats/mirrors power-of-two sizes; other sizes always clamp.
      auto pow2 = [](uint32_t v) { return v != 0u && (v & (v - 1u)) == 0u; };
      if (!pow2(width))
        mode0 &= ~3u;
      if (!pow2(height))
        mode0 &= ~0xCu;
      static const bool s_force_clamp = std::getenv("SH_FORCE_CLAMP") != nullptr;
      if (s_force_clamp)
        mode0 &= ~0xFu;
      auto wrap = [](uint32_t w) {
        return w == 0u ? wgpu::AddressMode::ClampToEdge
               : w == 2u ? wgpu::AddressMode::MirrorRepeat
                         : wgpu::AddressMode::Repeat;
      };
      const uint32_t minf = (mode0 >> 5) & 7u;
      const bool mipped = !(minf == 0u || minf == 4u);
      const float max_lod = float((mode1 >> 8) & 0xFFu) / 16.f;
      // TX_SETMODE0 max_aniso (bits 19-20: 1x/2x/4x). The game asks 4x for its mipmapped stage
      // textures (fn_8004A81C); the GameCube applied it, so it is the floor in both filter modes.
      const uint16_t gx_aniso =
          mipped && has_mips && !g_afOld && gxc::g_texture_anisotropy != 0u
              ? uint16_t(1u << std::min((mode0 >> 19) & 3u, 2u))
              : uint16_t(1);
      if (linear) {
        // Smooth: bilinear/trilinear (+ anisotropic) regardless of the game's
        // point-sampling, which turns blocky when rendered above 640x480. With the AF extras the
        // mips (ours under a non-mip filter, or a texture pack's) serve any filter of a 3D draw.
        const bool use_mips = has_mips && (mipped || world_af);
        const uint16_t aniso =
            use_mips ? (gxc::g_texture_anisotropy <= 1u ? gx_aniso  // No (gx_aniso 1) / Original
                                                        : (uint16_t)std::min(gxc::g_texture_anisotropy, 16u))
                     : (uint16_t)1;
        const wgpu::SamplerDescriptor smooth{
            .label = "GXCore Sampler",
            .addressModeU = wrap(mode0 & 3u),
            .addressModeV = wrap((mode0 >> 2) & 3u),
            .magFilter = wgpu::FilterMode::Linear,
            .minFilter = wgpu::FilterMode::Linear,
            .mipmapFilter = wgpu::MipmapFilterMode::Linear,
            .lodMinClamp = float(mode1 & 0xFFu) / 16.f,
            .lodMaxClamp = !use_mips                                 ? 0.f
                           : mipped && (max_lod > 0.f || !world_af) ? max_lod
                                                                    : 16.f,  // the game's, or all of ours
            .maxAnisotropy = aniso,
        };
        return sampler_ref(smooth);
      }
      // Original: the game's filters; WebGPU only takes anisotropy with every filter linear, which is
      // the case the game asks it for (LIN_MIP_LIN, linear mag).
      const bool all_linear = (mode0 & 0x10u) != 0u && minf == 6u;
      const wgpu::SamplerDescriptor samplerDescriptor{
          .label = "GXCore Sampler",
          .addressModeU = wrap(mode0 & 3u),
          .addressModeV = wrap((mode0 >> 2) & 3u),
          .magFilter = (mode0 & 0x10u) ? wgpu::FilterMode::Linear
                                       : wgpu::FilterMode::Nearest,
          .minFilter = minf >= 4u ? wgpu::FilterMode::Linear
                                  : wgpu::FilterMode::Nearest,
          .mipmapFilter = (minf == 2u || minf == 6u) ? wgpu::MipmapFilterMode::Linear
                                                     : wgpu::MipmapFilterMode::Nearest,
          .lodMinClamp = float(mode1 & 0xFFu) / 16.f,
          .lodMaxClamp = (minf == 0u || minf == 4u) ? 0.f : max_lod,
          .maxAnisotropy = all_linear ? gx_aniso : (uint16_t)1,
      };
      return sampler_ref(samplerDescriptor);
    };
    // Per-thread memo in front of sampler_ref (which hashes the descriptor and
    // takes a lock): a frame binds thousands of textures with a handful of modes.
    // HUD/menu draws follow the HUD filter option; everything else texture_filter.
    const bool lin = plan.ui_2d && gxc::g_ui_filter != 0 ? true
                     : plan.ui_2d                       ? false
                                                        : gxc::g_texture_smooth;
    auto make_sampler = [&](uint32_t mode0, uint32_t mode1, uint32_t width, uint32_t height, bool has_mips) {
      thread_local std::unordered_map<uint64_t, wgpu::Sampler> t_memo;
      auto pow2 = [](uint32_t v) { return v != 0u && (v & (v - 1u)) == 0u; };
      const uint64_t key = uint64_t(mode0 & 0xFFu) | uint64_t(mode1 & 0xFFFFu) << 8 |
                           uint64_t(pow2(width)) << 24 | uint64_t(pow2(height)) << 25 |
                           uint64_t(lin) << 26 |
                           uint64_t(std::min(gxc::g_texture_anisotropy, 255u)) << 27 |
                           uint64_t((mode0 >> 19) & 3u) << 35 | uint64_t(world_af) << 37 | uint64_t(has_mips) << 38;
      if (const auto it = t_memo.find(key); it != t_memo.end())
        return it->second;
      wgpu::Sampler made = make_sampler_uncached(mode0, mode1, width, height, lin, world_af, has_mips);
      t_memo.emplace(key, made);
      return made;
    };
    // Debug: SH_TEX_MODES=1 lists each texture of a draw once per sampler setup (tex_modes.txt): GX
    // mode0/mode1, levels bound, 2D or 3D.
    static FILE* s_modes = std::getenv("SH_TEX_MODES") != nullptr ? std::fopen("tex_modes.txt", "w") : nullptr;
    auto log_modes = [&](uint32_t address, uint32_t w, uint32_t h, uint32_t fmt, uint32_t mode0, uint32_t mode1,
                         const TextureHandle& bound) {
      static absl::flat_hash_set<uint64_t> s_seen;
      const uint64_t k = XXH3_64bits_withSeed(&mode0, 4, uint64_t(address) << 32 ^ mode1 ^ uint64_t(plan.ui_2d) << 31 ^
                                                             uint64_t(bound ? bound->mipCount : 0u) << 24);
      if (s_seen.insert(k).second)
        std::fprintf(s_modes, "%llu addr=%08X %ux%u f%u mode0=%08X (min %u mag %u edge %u aniso %u) max_lod %u lv %u ui %d\n",
                     (unsigned long long)g_frameCounter, address, w, h, fmt, mode0, (mode0 >> 5) & 7u, (mode0 >> 4) & 1u,
                     ((mode0 >> 8) & 1u) ^ 1u, (mode0 >> 19) & 3u, (mode1 >> 8) & 0xFFu, bound ? bound->mipCount : 0u,
                     plan.ui_2d ? 1 : 0),
            std::fflush(s_modes);
    };
    if (plan.texmap_mask == 0u) {
      // Single-texmap fast path: primary texture at binding 0/1 (unchanged).
      if (plan.has_texture) {
        TextureHandle bound = resolve_texture_handle(
            plan.tex_address, plan.tex_size, plan.tex_format, plan.tex_width,
            plan.tex_height, plan.tex_data, plan.tex_available, plan.has_tlut,
            plan.tlut_address, plan.tlut_format, plan.tlut_entries,
            plan.tlut_data, plan.tlut_available, mip_levels(plan.tex_mode0, plan.tex_mode1));
        if (s_modes != nullptr)
          log_modes(plan.tex_address, plan.tex_width, plan.tex_height, plan.tex_format, plan.tex_mode0,
                    plan.tex_mode1, bound);
        if (bound) {
          const auto sampler = make_sampler(
              plan.tex_uv_unit && lin ? plan.tex_mode0 & ~0xFu : plan.tex_mode0, plan.tex_mode1,
              plan.tex_width, plan.tex_height, bound->mipCount > 1u);
          const std::array entries{
              WGPUBindGroupEntry{.binding = 0,
                                 .textureView =
                                     bound->sampleTextureView.Get()},
              WGPUBindGroupEntry{.binding = 1, .sampler = sampler.Get()},
          };
          const WGPUBindGroupDescriptor descriptor{
              .label = {"GXCore Texture Bind Group", WGPU_STRLEN},
              .layout = texture_bind_group_layout(1u).Get(),
              .entryCount = entries.size(),
              .entries = entries.data(),
          };
          textureBindGroup = bind_group_ref(descriptor);
          if (wantUber) {
            uberTex[0] = bound;
            uberSamp[0] = sampler;
          }
        }
      }
    } else {
      // Multi-texmap: bind each used texmap at 2t (texture) / 2t+1 (sampler),
      // matching the WGSL declarations. If any referenced texmap fails to
      // resolve the draw is not drawable (avoids a missing-bind-group error).
      std::array<TextureHandle, 8> held;
      std::array<wgpu::Sampler, 8> heldSamplers;
      std::array<WGPUBindGroupEntry, 16> entries{};
      uint32_t heldCount = 0, entryCount = 0;
      bool complete = true;
      for (uint32_t t = 0; t < 8u; ++t) {
        if ((plan.texmap_mask & (1u << t)) == 0u)
          continue;
        const gxc::PlanTexture& pt = plan.textures[t];
        TextureHandle bound;
        if (pt.valid)
          bound = resolve_texture_handle(
              pt.address, pt.size, pt.format, pt.width, pt.height, pt.data,
              pt.available, pt.has_tlut, pt.tlut_address, pt.tlut_format,
              pt.tlut_entries, pt.tlut_data, pt.tlut_available,
              mip_levels(pt.mode0, pt.mode1));
        if (!bound) {
          complete = false;
          break;
        }
        if (s_modes != nullptr)
          log_modes(pt.address, pt.width, pt.height, pt.format, pt.mode0, pt.mode1, bound);
        held[heldCount] = bound;
        heldSamplers[heldCount] = make_sampler(pt.mode0, pt.mode1, pt.width, pt.height, bound->mipCount > 1u);
        entries[entryCount++] = WGPUBindGroupEntry{
            .binding = 2u * t, .textureView = bound->sampleTextureView.Get()};
        entries[entryCount++] = WGPUBindGroupEntry{.binding = 2u * t + 1u,
                                                   .sampler = heldSamplers[heldCount].Get()};
        if (wantUber) {
          uberTex[t] = bound;
          uberSamp[t] = heldSamplers[heldCount];
        }
        ++heldCount;
      }
      if (!complete)
        return false;
      const WGPUBindGroupDescriptor descriptor{
          .label = {"GXCore Texture Bind Group", WGPU_STRLEN},
          .layout = texture_bind_group_layout(plan.texmap_mask).Get(),
          .entryCount = entryCount,
          .entries = entries.data(),
      };
      textureBindGroup = bind_group_ref(descriptor);
    }
  }

  Range vertRange{}, idxRange{};
  bool geomCached = false;
  if (!geom_place(plan, vertRange, idxRange, geomCached))
    return false;
  // Consecutive draws of one model mostly share their constants: reuse the last
  // uploaded range when the bytes match (per frame; ranges are frame-local).
  // Consecutive draws of one model mostly share their constants: reuse the last
  // uploaded range when the bytes match (per frame; ranges are frame-local). The
  // uniform buffer is GPU-mapped (write-combined), so compare against a CPU copy.
  static uint64_t s_constFrame = ~0ull;
  static gxc::VertexShaderConstants s_lastVs;
  static gxc::PixelShaderConstants s_lastPs;
  static Range s_lastVsRange{}, s_lastPsRange{};
  static bool s_haveVs = false, s_havePs = false, s_lastVsStorage = false;
  if (s_constFrame != g_frameCounter) {
    s_constFrame = g_frameCounter;
    s_haveVs = s_havePs = false;
  }
  Range uniformRange;
  const gxc::VertexShaderConstants& vsc = g_vsOverride != nullptr ? *g_vsOverride : plan.constants;
  if (s_haveVs && s_lastVsStorage == vsStorage && std::memcmp(&s_lastVs, &vsc, sizeof(vsc)) == 0) {
    uniformRange = s_lastVsRange;
  } else {
    uniformRange = push_vs_constants(&vsc, vsStorage);
    s_lastVsStorage = vsStorage;
    std::memcpy(&s_lastVs, &vsc, sizeof(vsc));
    s_lastVsRange = uniformRange;
    s_haveVs = true;
  }
  const bool tev = plan.pipeline.shader.tev_valid != 0;
  Range pixelUniformRange{};
  if (tev) {
    if (s_havePs && std::memcmp(&s_lastPs, &plan.pixel_constants, sizeof(plan.pixel_constants)) == 0) {
      pixelUniformRange = s_lastPsRange;
    } else {
      pixelUniformRange = push_uniform(reinterpret_cast<const uint8_t*>(&plan.pixel_constants),
                                       sizeof(plan.pixel_constants));
      std::memcpy(&s_lastPs, &plan.pixel_constants, sizeof(plan.pixel_constants));
      s_lastPsRange = pixelUniformRange;
      s_havePs = true;
    }
  }

  Range uberUniformRange{};
  BindGroupRef uberTextureBindGroup = 0;
  if (wantUber) {
    gxc::UberPixelConstants upc;
    upc.psc = plan.pixel_constants;
    upc.cfg = gxc::pack_uber_config(plan.pipeline.shader);
    uberUniformRange = push_uniform(reinterpret_cast<const uint8_t*>(&upc), sizeof(upc));
    const UberDummy& dummy = uber_dummy();
    std::array<WGPUBindGroupEntry, 16> entries{};
    for (uint32_t t = 0; t < 8u; ++t) {
      entries[2u * t] = WGPUBindGroupEntry{
          .binding = 2u * t, .textureView = uberTex[t] ? uberTex[t]->sampleTextureView.Get() : dummy.view.Get()};
      entries[2u * t + 1u] = WGPUBindGroupEntry{
          .binding = 2u * t + 1u, .sampler = uberSamp[t] ? uberSamp[t].Get() : dummy.sampler.Get()};
    }
    const WGPUBindGroupDescriptor descriptor{
        .label = {"GXCore Uber Texture Bind Group", WGPU_STRLEN},
        .layout = texture_bind_group_layout(0xFFu).Get(),
        .entryCount = entries.size(),
        .entries = entries.data(),
    };
    uberTextureBindGroup = bind_group_ref(descriptor);
  }

  const DrawData drawData{
      .pipeline = specificRef,
      .vertRange = vertRange,
      .idxRange = idxRange,
      .uniformRange = uniformRange,
      .pixelUniformRange = pixelUniformRange,
      .indexCount = static_cast<uint32_t>(plan.indices.size()),
      .textureBindGroup = textureBindGroup,
      .tev = tev,
      .forceUber = s_forceUber,
      .uberPipeline = wantUber ? uberRef : 0,
      .uberUniformRange = uberUniformRange,
      .uberTextureBindGroup = uberTextureBindGroup,
      .vCached = geomCached,
      .iCached = geomCached,
      .vsStorage = vsStorage,
  };
  push_draw_command(drawData);
  if (g_capture != nullptr)
    g_capture->draws.push_back({drawData, current_viewport(), current_scissor()});
  return true;
}

// Frame interpolation: the draw commands of one submit, presented again later in the same game
// frame. Their vertex/index/uniform bytes stay on the GPU (keep_geometry); only the vertex
// constants of a moving draw are uploaded again.
Capture* capture_new() { return new Capture(); }
void capture_free(Capture* c) { delete c; }
void capture_begin(Capture* c) {
  c->draws.clear();
  g_capture = c;
}
void capture_end() { g_capture = nullptr; }
bool capture_empty(const Capture* c) { return c->draws.empty(); }
// Offset de las constantes VS del primer draw de la captura (UINT32_MAX sin draws).
uint32_t capture_vs_offset(const Capture* c) {
  return c->draws.empty() ? UINT32_MAX : c->draws.front().data.uniformRange.offset;
}
// Últimas constantes VS subidas por una repetición (capture_replay*): capture_replay_reuse las vuelve a
// usar en el mismo present (los rangos son de cada present).
static Range s_replayVs{};
static uint64_t s_replayVsFrame = ~0ull;
static bool s_replayVsStorage = false;
static void note_replay_vs(Range r, bool storage) {
  s_replayVs = r;
  s_replayVsStorage = storage;
  s_replayVsFrame = g_frameCounter;
}
static void replay_span(const CapturedDraw* p, size_t n, const gxc::VertexShaderConstants* vs) {
  Range vsRange{};
  if (vs != nullptr && n != 0) {  // draws de un mismo submit: todos grabados en el mismo modo
    vsRange = push_vs_constants(vs, p->data.vsStorage);
    note_replay_vs(vsRange, p->data.vsStorage);
  }
  for (const CapturedDraw* d = p; d != p + n; ++d) {
    set_viewport(d->viewport);
    set_scissor(d->scissor);
    DrawData data = d->data;
    if (vs != nullptr)
      data.uniformRange = vsRange;
    push_draw_command(data);
  }
}
static void replay_reuse_span(const CapturedDraw* p, size_t n, const gxc::VertexShaderConstants* vs) {
  if (n == 0 || s_replayVsFrame != g_frameCounter || s_replayVsStorage != p->data.vsStorage) {
    replay_span(p, n, vs);
    return;
  }
  for (const CapturedDraw* d = p; d != p + n; ++d) {
    set_viewport(d->viewport);
    set_scissor(d->scissor);
    DrawData data = d->data;
    data.uniformRange = s_replayVs;
    push_draw_command(data);
  }
}
void capture_replay(const Capture* c, const gxc::VertexShaderConstants* vs) {
  replay_span(c->draws.data(), c->draws.size(), vs);
}
// Los mismos draws con las constantes VS que subió la repetición anterior de este present (iguales a
// *vs: lo comprueba quien llama). Sin ellas en este present, sube *vs como capture_replay.
void capture_replay_reuse(const Capture* c, const gxc::VertexShaderConstants* vs) {
  replay_reuse_span(c->draws.data(), c->draws.size(), vs);
}
// Copia seguida de las capturas de un frame de juego (SH_INTERP_FLAT): los presents intermedios leen
// los draws en orden, sin ir de la entrada a la captura y de ahí a su vector.
struct CaptureFlat {
  std::vector<CapturedDraw> draws;
};
CaptureFlat* capture_flat_new() { return new CaptureFlat(); }
void capture_flat_clear(CaptureFlat* f) { f->draws.clear(); }
uint32_t capture_flat_append(CaptureFlat* f, const Capture* c) {
  f->draws.insert(f->draws.end(), c->draws.begin(), c->draws.end());
  return static_cast<uint32_t>(f->draws.size());
}
void capture_flat_replay(const CaptureFlat* f, uint32_t b, uint32_t e, const gxc::VertexShaderConstants* vs) {
  replay_span(f->draws.data() + b, e - b, vs);
}
void capture_flat_replay_reuse(const CaptureFlat* f, uint32_t b, uint32_t e, const gxc::VertexShaderConstants* vs) {
  replay_reuse_span(f->draws.data() + b, e - b, vs);
}
void capture_replay_verts(const Capture* c, const gxc::VertexShaderConstants* vs, const float* verts, size_t floats) {
  if (c->draws.size() != 1u) {
    capture_replay(c, vs);
    return;
  }
  const CapturedDraw& d = c->draws.front();
  DrawData data = d.data;
  if (vs != nullptr) {
    data.uniformRange = push_vs_constants(vs, data.vsStorage);
    note_replay_vs(data.uniformRange, data.vsStorage);
  }
  data.vertRange = push_verts(reinterpret_cast<const uint8_t*>(verts), floats * sizeof(float), 4);
  data.vCached = false;
  set_viewport(d.viewport);
  set_scissor(d.scissor);
  push_draw_command(data);
}

} // namespace aurora::gfx::gxcore

// perf.log: draws drawn with the ubershader (hybrid mode) since the last call.
extern "C" unsigned sh_uber_draws_take() {
  return aurora::gfx::gxcore::g_uberDraws.exchange(0, std::memory_order_relaxed);
}

// perf.log: new textures since last call and their cost (ms) split decode / replace+upscale / upload.
extern "C" void sh_texture_perf_take(unsigned* count, double ms[3]) {
  *count = aurora::gfx::gxcore::g_texPerfCount;
  for (int i = 0; i < 3; ++i) {
    ms[i] = aurora::gfx::gxcore::g_texPerfMs[i];
    aurora::gfx::gxcore::g_texPerfMs[i] = 0.0;
  }
  aurora::gfx::gxcore::g_texPerfCount = 0;
}
