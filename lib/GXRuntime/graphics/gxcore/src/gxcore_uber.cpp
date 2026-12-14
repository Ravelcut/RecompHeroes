// SPDX-License-Identifier: GPL-3.0-or-later
// Ubershader (hybrid mode): generate_wgsl() with every `if (key...)` turned into a runtime branch
// over the ShaderKey, uploaded bit-packed (UberConfig) in UberPixelConstants. Keep it 1:1 with
// gxcore_shader.cpp: any change to the specific generator's math must be mirrored here
// (SH_PIPE_FORCE_UBER=1 draws everything with this module, to compare against the specific ones).
//
// GPU cost notes: no dynamically indexed private arrays (the TEV registers and texcoords go
// through switch helpers instead of scratch memory), vector components picked with select, and
// the alpha test only exists in the variant that can discard (early depth test otherwise).
#include "gxruntime/gxcore/shader.hpp"

#include <algorithm>
#include <cstdio>

namespace gxruntime::gxcore {

namespace {
std::uint32_t put(std::uint32_t value, std::uint32_t mask, std::uint32_t shift) { return (value & mask) << shift; }
} // namespace

// Layout (mirrored by the WGSL accessors below):
// common.x: 0-3 num_tex_gens | 4-7 num_tev_stages | 8-10 num_ind_stages | 11 tev_valid | 12 textured |
//           13 has_pos_mtx_idx | 14 has_tex_mtx_idx | 15 has_color0 | 16 has_color1 | 17-20 uv_mask |
//           21 lit_valid | 22-23 num_color_chans | 24 has_vertex_normal | 25 binormal | 26 tangent |
//           27 multi_texmap | 28 chan0_lit | 29 chan1_lit | 30 any_ind
// common.y: 0-2 alpha_comp0 | 3-5 alpha_comp1 | 6-7 alpha_logic | 8-10 fog_fsel | 11 fog_proj |
//           12 fog_range | 16-23 tex_mtx_idx_mask
// common.z: ind_texmap[j]&7 at 3j | ind_texcoord[j]&7 at 12+3j      common.w: ind_scale[j] at 8j
// litchan[j]: 0 enable | 1 matsource | 2 ambsource | 3-4 diffusefunc | 5-6 attnfunc | 8-15 light_mask
// texgen[i]: 0-2 texgentype | 3-10 sourcerow | 11 inputform | 12 projection | 13-15 emboss source |
//            16-18 emboss light
// stage[n].x: cc_a 0-3, cc_b 4-7, cc_c 8-11, cc_d 12-15, bias 16-17, op 18, clamp 19, scale 20-21,
//             dest 22-23
// stage[n].y: ac_a 0-2, ac_b 3-5, ac_c 6-8, ac_d 9-11, bias 12-13, op 14, clamp 15, scale 16-17,
//             dest 18-19, ksel_kc 20-24, ksel_ka 25-29
// stage[n].z: ras_swap 0-7, tex_swap 8-15 (2 bits each), texcoord 16-18, texmap 19-21,
//             colorchan 22-24, enable 25
// stage[n].w: indirect command bits 0-23
UberConfig pack_uber_config(const ShaderKey& key) {
  UberConfig c;
  const bool tev = key.tev_valid != 0;
  const std::uint32_t ntg = std::min<std::uint32_t>(key.num_tex_gens, kMaxTexGens);
  const std::uint32_t nst = std::min<std::uint32_t>(key.num_tev_stages, kMaxTevStages);
  bool needs_color1 = false;
  for (std::uint32_t i = 0; i < ntg; ++i)
    if (static_cast<TexGenType>(key.tex_gens[i].texgentype) == TexGenType::Color1)
      needs_color1 = true;
  const bool emit_color1 = tev || needs_color1;
  bool any_ind = key.num_ind_stages != 0u;
  for (std::uint32_t n = 0; n < nst; ++n) {
    const std::uint8_t* ind = key.tev_stages[n].ind;
    if (ind[0] | ind[1] | ind[2])
      any_ind = true;
  }
  any_ind = any_ind && key.textured != 0 && key.num_tex_gens > 0;

  c.common[0] = put(ntg, 0xF, 0) | put(nst, 0xF, 4) | put(std::min<std::uint32_t>(key.num_ind_stages, 4u), 7, 8) |
                put(tev, 1, 11) | put(key.textured != 0, 1, 12) | put(key.has_pos_mtx_idx != 0, 1, 13) |
                put(key.has_tex_mtx_idx != 0, 1, 14) | put(key.has_color0 != 0, 1, 15) |
                put(key.has_color1 != 0, 1, 16) | put(key.uv_mask, 0xF, 17) | put(key.lit_valid != 0, 1, 21) |
                put(std::min<std::uint32_t>(key.num_color_chans, 3u), 3, 22) |
                put(key.has_vertex_normal != 0, 1, 24) | put(key.has_vertex_binormal != 0, 1, 25) |
                put(key.has_vertex_tangent != 0, 1, 26) |
                put(texmap_popcount(used_texmap_mask(key)) > 1u, 1, 27) | put(channel_lit_path(key, 0u), 1, 28) |
                put(emit_color1 && channel_lit_path(key, 1u), 1, 29) | put(any_ind, 1, 30);
  c.common[1] = put(key.alpha_comp0, 7, 0) | put(key.alpha_comp1, 7, 3) | put(key.alpha_logic, 3, 6) |
                put(key.fog_fsel, 7, 8) | put(key.fog_proj, 1, 11) | put(key.fog_range != 0, 1, 12) |
                put(key.tex_mtx_idx_mask, 0xFF, 16);
  for (std::uint32_t j = 0; j < 4; ++j) {
    c.common[2] |= put(key.ind_texmap[j], 7, 3 * j) | put(key.ind_texcoord[j], 7, 12 + 3 * j);
    c.common[3] |= put(key.ind_scale[j], 0xFF, 8 * j);
    const LightChanKey& l = key.litchan[j];
    c.litchan[j] = put(l.enablelighting != 0, 1, 0) | put(l.matsource, 1, 1) | put(l.ambsource, 1, 2) |
                   put(l.diffusefunc, 3, 3) | put(l.attnfunc, 3, 5) | put(l.light_mask, 0xFF, 8);
  }
  for (std::uint32_t i = 0; i < kMaxTexGens; ++i) {
    const TexGenKey& t = key.tex_gens[i];
    c.texgen[i] = put(t.texgentype, 7, 0) | put(t.sourcerow, 0xFF, 3) | put(t.inputform, 1, 11) |
                  put(t.projection != 0, 1, 12) | put(t.embosssourceshift, 7, 13) | put(t.embosslightshift, 7, 16);
  }
  for (std::uint32_t n = 0; n < kMaxTevStages; ++n) {
    const TevStageKey& s = key.tev_stages[n];
    c.stage[n][0] = put(s.cc_a, 0xF, 0) | put(s.cc_b, 0xF, 4) | put(s.cc_c, 0xF, 8) | put(s.cc_d, 0xF, 12) |
                    put(s.cc_bias, 3, 16) | put(s.cc_op, 1, 18) | put(s.cc_clamp != 0, 1, 19) |
                    put(s.cc_scale, 3, 20) | put(s.cc_dest, 3, 22);
    c.stage[n][1] = put(s.ac_a, 7, 0) | put(s.ac_b, 7, 3) | put(s.ac_c, 7, 6) | put(s.ac_d, 7, 9) |
                    put(s.ac_bias, 3, 12) | put(s.ac_op, 1, 14) | put(s.ac_clamp != 0, 1, 15) |
                    put(s.ac_scale, 3, 16) | put(s.ac_dest, 3, 18) | put(s.ksel_kc, 0x1F, 20) |
                    put(s.ksel_ka, 0x1F, 25);
    c.stage[n][2] = put(s.ras_swap[0], 3, 0) | put(s.ras_swap[1], 3, 2) | put(s.ras_swap[2], 3, 4) |
                    put(s.ras_swap[3], 3, 6) | put(s.tex_swap[0], 3, 8) | put(s.tex_swap[1], 3, 10) |
                    put(s.tex_swap[2], 3, 12) | put(s.tex_swap[3], 3, 14) | put(s.tevorders_texcoord, 7, 16) |
                    put(s.tevorders_texmap, 7, 19) | put(s.tevorders_colorchan, 7, 22) |
                    put(s.tevorders_enable != 0, 1, 25);
    c.stage[n][3] = static_cast<std::uint32_t>(s.ind[0]) | (static_cast<std::uint32_t>(s.ind[1]) << 8) |
                    (static_cast<std::uint32_t>(s.ind[2]) << 16);
  }
  return c;
}

bool uber_alpha_test(const ShaderKey& key) {
  if (key.tev_valid == 0)
    return false;
  // Possible outcomes of each comparison: Never -> {false}, Always -> {true}, else both.
  auto outcomes = [](std::uint8_t comp, bool out[2]) {
    out[0] = comp != 7; // can be false
    out[1] = comp != 0; // can be true
  };
  bool c0[2], c1[2];
  outcomes(key.alpha_comp0, c0);
  outcomes(key.alpha_comp1, c1);
  for (int a = 0; a < 2; ++a) {
    for (int b = 0; b < 2; ++b) {
      if (!c0[a] || !c1[b])
        continue;
      const bool va = a != 0, vb = b != 0;
      bool pass;
      switch (key.alpha_logic & 3u) {
      case 0: pass = va && vb; break;
      case 1: pass = va || vb; break;
      case 2: pass = va != vb; break;
      default: pass = va == vb; break;
      }
      if (!pass)
        return true;
    }
  }
  return false;
}

namespace {

// Bindings, structs and config accessors.
const char* const kHeader = R"WGSL(
struct Light {
    color: vec4i,
    cosatt: vec4f,
    distatt: vec4f,
    pos: vec4f,
    dir: vec4f,
};
struct VertexShaderConstants {
    posnormalmatrix: array<vec4f, 6>,
    projection: array<vec4f, 4>,
    texmatrices: array<vec4f, 24>,
    transformmatrices: array<vec4f, 64>,
    lights: array<Light, 8>,
    materials: array<vec4i, 4>,
    cached_normal: vec4f,
    cached_tangent: vec4f,
    cached_binormal: vec4f,
};
@group(1) @binding(0) var<uniform> vsc: VertexShaderConstants;
struct UberConfig {
    gen: vec4u,
    litchan: vec4u,
    texgen: array<vec4u, 2>,
    stage: array<vec4u, 8>,
};
struct PixelShaderConstants {
    colors: array<vec4i, 4>,
    kcolors: array<vec4i, 4>,
    alpha_ref: vec4i,
    fogcolor: vec4i,
    fogi: vec4i,
    fogf: vec4f,
    fogrange: array<vec4f, 3>,
    indmtx: array<vec4i, 6>,
    tcdims: array<vec4f, 8>,
    cfg: UberConfig,
};
@group(2) @binding(0) var<uniform> psc: PixelShaderConstants;
@group(3) @binding(0) var tex0: texture_2d<f32>;
@group(3) @binding(1) var samp0: sampler;
@group(3) @binding(2) var tex1: texture_2d<f32>;
@group(3) @binding(3) var samp1: sampler;
@group(3) @binding(4) var tex2: texture_2d<f32>;
@group(3) @binding(5) var samp2: sampler;
@group(3) @binding(6) var tex3: texture_2d<f32>;
@group(3) @binding(7) var samp3: sampler;
@group(3) @binding(8) var tex4: texture_2d<f32>;
@group(3) @binding(9) var samp4: sampler;
@group(3) @binding(10) var tex5: texture_2d<f32>;
@group(3) @binding(11) var samp5: sampler;
@group(3) @binding(12) var tex6: texture_2d<f32>;
@group(3) @binding(13) var samp6: sampler;
@group(3) @binding(14) var tex7: texture_2d<f32>;
@group(3) @binding(15) var samp7: sampler;

fn cbit(word: u32, off: u32) -> bool { return extractBits(word, off, 1u) != 0u; }
// texel size of a texmap for indirect lookups (tcdims .zw, issue #31); texcoord scale if unknown
fn tmdims(texmap: u32, texcoord: u32) -> vec2f {
    let d = psc.tcdims[texmap].zw;
    return select(max(psc.tcdims[texcoord].xy, vec2f(1.0)), d, d.x > 0.0 && d.y > 0.0);
}
fn texgen_word(i: u32) -> u32 { return psc.cfg.texgen[i >> 2u][i & 3u]; }
fn litchan_word(j: u32) -> u32 { return psc.cfg.litchan[j]; }
// v[i] without dynamic vector indexing.
fn comp4i(v: vec4i, i: u32) -> i32 { return select(select(v.x, v.y, i == 1u), select(v.z, v.w, i == 3u), i >= 2u); }

// Texcoords: 8 private vectors behind switch accessors (no indexable scratch array).
var<private> t0: vec3f;
var<private> t1: vec3f;
var<private> t2: vec3f;
var<private> t3: vec3f;
var<private> t4: vec3f;
var<private> t5: vec3f;
var<private> t6: vec3f;
var<private> t7: vec3f;
fn uv_get(i: u32) -> vec3f {
    switch (i) {
        case 0u: { return t0; }
        case 1u: { return t1; }
        case 2u: { return t2; }
        case 3u: { return t3; }
        case 4u: { return t4; }
        case 5u: { return t5; }
        case 6u: { return t6; }
        default: { return t7; }
    }
}
fn uv_set(i: u32, v: vec3f) {
    switch (i) {
        case 0u: { t0 = v; }
        case 1u: { t1 = v; }
        case 2u: { t2 = v; }
        case 3u: { t3 = v; }
        case 4u: { t4 = v; }
        case 5u: { t5 = v; }
        case 6u: { t6 = v; }
        default: { t7 = v; }
    }
}

struct VertexIn {
    @location(0) rawpos: vec3f,
    @location(1) posmtx: u32,
    @location(2) rawcolor0: vec4f,
    @location(3) rawcolor1: vec4f,
    @location(4) rawtex0: vec2f,
    @location(5) rawtex1: vec2f,
    @location(6) rawtex2: vec2f,
    @location(7) rawtex3: vec2f,
    @location(8) rawnormal: vec3f,
    @location(9) texmtxidx: u32,
    @location(10) rawbinormal: vec3f,
    @location(11) rawtangent: vec3f,
};
struct VertexOut {
    @builtin(position) pos: vec4f,
    @location(0) color0: vec4f,
    @location(1) color1: vec4f,
    @location(2) uv0: vec3f,
    @location(3) uv1: vec3f,
    @location(4) uv2: vec3f,
    @location(5) uv3: vec3f,
    @location(6) uv4: vec3f,
    @location(7) uv5: vec3f,
    @location(8) uv6: vec3f,
    @location(9) uv7: vec3f,
};
)WGSL";

// emit_light / emit_lighting_chan.
const char* const kLighting = R"WGSL(
// attn * diffuse term of light i for litchan word w (emit_light).
fn light_scale(w: u32, i: u32, pos: vec3f, _normal: vec3f) -> f32 {
    let diff = extractBits(w, 3u, 2u);
    let attnf = extractBits(w, 5u, 2u);
    let L = vsc.lights[i];
    var ldir: vec3f;
    var attn: f32;
    if (attnf == 1u) {
        ldir = normalize(L.pos.xyz - pos);
        attn = select(0.0, max(0.0, dot(_normal, L.dir.xyz)), dot(_normal, ldir) >= 0.0);
        let cosAttn = L.cosatt.xyz;
        var distAttn = L.distatt.xyz;
        if (diff != 0u) { distAttn = normalize(L.distatt.xyz); }
        attn = max(0.0, dot(cosAttn, vec3f(1.0, attn, attn*attn))) / dot(distAttn, vec3f(1.0, attn, attn*attn));
    } else if (attnf == 3u) {
        ldir = L.pos.xyz - pos;
        let dist2 = dot(ldir, ldir);
        let dist = sqrt(dist2);
        ldir = ldir / dist;
        attn = max(0.0, dot(ldir, L.dir.xyz));
        attn = max(0.0, L.cosatt.x + L.cosatt.y*attn + L.cosatt.z*attn*attn) / dot(L.distatt.xyz, vec3f(1.0, dist, dist2));
    } else {
        ldir = normalize(L.pos.xyz - pos);
        attn = 1.0;
        if (length(ldir) == 0.0) { ldir = _normal; }
    }
    if (diff == 1u) { return attn * (dot(ldir, _normal)); }
    if (diff == 2u) { return attn * max(0.0, dot(ldir, _normal)); }
    return attn;
}

fn calc_lighting(j: u32, base_color: vec4f, pos: vec3f, _normal: vec3f) -> vec4f {
    let cw = litchan_word(j);
    let aw = litchan_word(j + 2u);
    let col_en = cbit(cw, 0u);
    let col_mat = extractBits(cw, 1u, 1u);
    let alp_en = cbit(aw, 0u);
    let alp_mat = extractBits(aw, 1u, 1u);
    var mat: vec4i;
    var lacc: vec4i;
    if (col_mat == 1u) { mat = vec4i(round(base_color * 255.0)); } else { mat = vsc.materials[j + 2u]; }
    if (col_en) {
        if (cbit(cw, 2u)) { lacc = vec4i(round(base_color * 255.0)); } else { lacc = vsc.materials[j]; }
    } else {
        lacc = vec4i(255, 255, 255, 255);
    }
    if (alp_mat != col_mat) {
        if (alp_mat == 1u) { mat.w = i32(round(base_color.w * 255.0)); } else { mat.w = vsc.materials[j + 2u].w; }
    }
    if (alp_en) {
        if (cbit(aw, 2u)) { lacc.w = i32(round(base_color.w * 255.0)); } else { lacc.w = vsc.materials[j].w; }
    } else {
        lacc.w = 255;
    }
    if (col_en) {
        let mask = extractBits(cw, 8u, 8u);
        for (var i = 0u; i < 8u; i++) {
            if ((mask & (1u << i)) != 0u) {
                let s = light_scale(cw, i, pos, _normal);
                lacc = lacc + vec4i(vec3i(round(s * vec3f(vsc.lights[i].color.rgb))), 0);
            }
        }
    }
    if (alp_en) {
        let mask = extractBits(aw, 8u, 8u);
        for (var i = 0u; i < 8u; i++) {
            if ((mask & (1u << i)) != 0u) {
                let s = light_scale(aw, i, pos, _normal);
                lacc.a = lacc.a + i32(round(s * f32(vsc.lights[i].color.a)));
            }
        }
    }
    lacc = clamp(lacc, vec4i(0), vec4i(255));
    return vec4f((mat * (lacc + (lacc >> vec4u(7)))) >> vec4u(8)) / 255.0;
}
)WGSL";

// generate_wgsl vertex body.
const char* const kVertex = R"WGSL(
@vertex
fn vs_main(in: VertexIn) -> VertexOut {
    var o: VertexOut;
    let cx = psc.cfg.gen.x;
    var p0 = vsc.posnormalmatrix[0];
    var p1 = vsc.posnormalmatrix[1];
    var p2 = vsc.posnormalmatrix[2];
    if (cbit(cx, 13u)) {
        let posidx = i32(in.posmtx);
        p0 = vsc.transformmatrices[posidx];
        p1 = vsc.transformmatrices[posidx + 1];
        p2 = vsc.transformmatrices[posidx + 2];
    }
    let pos4 = vec4f(in.rawpos, 1.0);
    let viewpos = vec4f(dot(p0, pos4), dot(p1, pos4), dot(p2, pos4), 1.0);
    var clip = vec4f(dot(vsc.projection[0], viewpos), dot(vsc.projection[1], viewpos), dot(vsc.projection[2], viewpos), dot(vsc.projection[3], viewpos));
    clip.z = -clip.z;
    o.pos = clip;

    let has_c0 = cbit(cx, 15u);
    let has_c1 = cbit(cx, 16u);
    var vc0 = vec4f(1.0);
    if (has_c0) { vc0 = in.rawcolor0; } else if (has_c1) { vc0 = in.rawcolor1; }
    var vc1 = vec4f(1.0);
    if (has_c0 && has_c1) { vc1 = in.rawcolor1; }
    let chan0_lit = cbit(cx, 28u);
    let chan1_lit = cbit(cx, 29u);
    let has_normal = cbit(cx, 24u);
    let has_binormal = cbit(cx, 25u);
    let has_tangent = cbit(cx, 26u);
    var normal_in = vsc.cached_normal.xyz;
    if (has_normal) { normal_in = in.rawnormal; }
    var tangent_in = vsc.cached_tangent.xyz;
    if (has_tangent) { tangent_in = in.rawtangent; }
    var binormal_in = vsc.cached_binormal.xyz;
    if (has_binormal) { binormal_in = in.rawbinormal; }
    var _normal = vec3f(0.0, 0.0, 1.0);
    if ((chan0_lit || chan1_lit) && cbit(cx, 21u)) {
        _normal = normalize(vec3f(dot(vsc.posnormalmatrix[3].xyz, normal_in), dot(vsc.posnormalmatrix[4].xyz, normal_in), dot(vsc.posnormalmatrix[5].xyz, normal_in)));
    }
    o.color0 = vc0;
    if (chan0_lit) { o.color0 = calc_lighting(0u, vc0, viewpos.xyz, _normal); }
    o.color1 = vc1;
    if (chan1_lit) { o.color1 = calc_lighting(1u, vc1, viewpos.xyz, _normal); }
    let ncc = extractBits(cx, 22u, 2u);
    if (ncc == 0u) { o.color0 = vec4f(0.0); }
    if (ncc <= 1u) { o.color1 = vec4f(0.0); }

    let ntg = extractBits(cx, 0u, 4u);
    let uv_mask = extractBits(cx, 17u, 4u);
    let has_tmi = cbit(cx, 14u);
    let tmi_mask = extractBits(psc.cfg.gen.y, 16u, 8u);
    for (var i = 0u; i < ntg; i++) {
        let tw = texgen_word(i);
        var coord = vec4f(0.0, 0.0, 1.0, 1.0);
        let row = extractBits(tw, 3u, 8u);
        if (row == 0u) {
            coord = vec4f(in.rawpos, 1.0);
        } else if (row == 5u) {
            if ((uv_mask & 1u) != 0u) { coord = vec4f(in.rawtex0.x, in.rawtex0.y, 1.0, 1.0); }
        } else if (row == 6u) {
            if ((uv_mask & 2u) != 0u) { coord = vec4f(in.rawtex1.x, in.rawtex1.y, 1.0, 1.0); }
        } else if (row == 7u) {
            if ((uv_mask & 4u) != 0u) { coord = vec4f(in.rawtex2.x, in.rawtex2.y, 1.0, 1.0); }
        } else if (row == 8u) {
            if ((uv_mask & 8u) != 0u) { coord = vec4f(in.rawtex3.x, in.rawtex3.y, 1.0, 1.0); }
        }
        if (row == 1u && has_normal) { coord = vec4f(in.rawnormal, 1.0); }
        else if (row == 3u && has_tangent) { coord = vec4f(in.rawtangent, 1.0); }
        else if (row == 4u && has_binormal) { coord = vec4f(in.rawbinormal, 1.0); }
        else if (row == 2u) { coord = in.rawcolor0; }
        if (!cbit(tw, 11u)) { coord.z = 1.0; }
        let t = extractBits(tw, 0u, 3u);
        let proj = cbit(tw, 12u);
        if (t == 0u) {
            var uv: vec3f;
            if (has_tmi && (tmi_mask & (1u << i)) != 0u) {
                let ti = (in.texmtxidx >> (8u * i)) & 0xFFu;
                let m0 = vsc.transformmatrices[ti];
                let m1 = vsc.transformmatrices[ti + 1u];
                let m2 = vsc.transformmatrices[ti + 2u];
                if (proj) { uv = vec3f(dot(coord, m0), dot(coord, m1), dot(coord, m2)); }
                else { uv = vec3f(dot(coord, m0), dot(coord, m1), 1.0); }
            } else if (proj) {
                uv = vec3f(dot(coord, vsc.texmatrices[3u * i]), dot(coord, vsc.texmatrices[3u * i + 1u]), dot(coord, vsc.texmatrices[3u * i + 2u]));
            } else {
                uv = vec3f(dot(coord, vsc.texmatrices[3u * i]), dot(coord, vsc.texmatrices[3u * i + 1u]), 1.0);
            }
            if (uv.z == 0.0) { uv = vec3f(clamp(uv.xy * 0.5, vec2f(-1.0), vec2f(1.0)), uv.z); }
            uv_set(i, uv);
        } else if (t == 2u) {
            uv_set(i, vec3f(o.color0.x, o.color0.y, 1.0));
        } else if (t == 3u) {
            uv_set(i, vec3f(o.color1.x, o.color1.y, 1.0));
        } else {
            let tn = vec3f(dot(vsc.posnormalmatrix[3].xyz, tangent_in), dot(vsc.posnormalmatrix[4].xyz, tangent_in), dot(vsc.posnormalmatrix[5].xyz, tangent_in));
            let bn = vec3f(dot(vsc.posnormalmatrix[3].xyz, binormal_in), dot(vsc.posnormalmatrix[4].xyz, binormal_in), dot(vsc.posnormalmatrix[5].xyz, binormal_in));
            let ld = normalize(vsc.lights[extractBits(tw, 16u, 3u)].pos.xyz - viewpos.xyz);
            uv_set(i, uv_get(extractBits(tw, 13u, 3u)) + vec3f(dot(ld, tn), dot(ld, bn), 0.0));
        }
    }
    o.uv0 = t0;
    o.uv1 = t1;
    o.uv2 = t2;
    o.uv3 = t3;
    o.uv4 = t4;
    o.uv5 = t5;
    o.uv6 = t6;
    o.uv7 = t7;
    return o;
}
)WGSL";

// emit_tev_fragment helpers (tables, tev_regular, tev_compare, alpha_cond).
const char* const kFragmentHelpers = R"WGSL(
// TEV registers prev/c0/c1/c2 as separate private vectors behind switch accessors.
var<private> r0: vec4i;
var<private> r1: vec4i;
var<private> r2: vec4i;
var<private> r3: vec4i;
var<private> textemp: vec4i;
var<private> rastemp: vec4i;
var<private> konsttemp: vec4i;

fn reg(i: u32) -> vec4i {
    switch (i) {
        case 0u: { return r0; }
        case 1u: { return r1; }
        case 2u: { return r2; }
        default: { return r3; }
    }
}
fn set_reg_rgb(i: u32, v: vec3i) {
    switch (i) {
        case 0u: { r0 = vec4i(v, r0.a); }
        case 1u: { r1 = vec4i(v, r1.a); }
        case 2u: { r2 = vec4i(v, r2.a); }
        default: { r3 = vec4i(v, r3.a); }
    }
}
fn set_reg_a(i: u32, v: i32) {
    switch (i) {
        case 0u: { r0.a = v; }
        case 1u: { r1.a = v; }
        case 2u: { r2.a = v; }
        default: { r3.a = v; }
    }
}

fn sample_tex(unit: u32, uv: vec2f) -> vec4f {
    switch (unit) {
        case 0u: { return textureSample(tex0, samp0, uv); }
        case 1u: { return textureSample(tex1, samp1, uv); }
        case 2u: { return textureSample(tex2, samp2, uv); }
        case 3u: { return textureSample(tex3, samp3, uv); }
        case 4u: { return textureSample(tex4, samp4, uv); }
        case 5u: { return textureSample(tex5, samp5, uv); }
        case 6u: { return textureSample(tex6, samp6, uv); }
        default: { return textureSample(tex7, samp7, uv); }
    }
}
// Single-texmap draws always sample slot 0 (generator: texunit 0 unless >1 texmap).
fn sample_unit(multi: bool, unit: u32, uv: vec2f) -> vec4f {
    if (!multi) { return textureSample(tex0, samp0, uv); }
    return sample_tex(unit, uv);
}

// Swizzle by the four 2-bit table entries at bit `off` of w (ras_swap / tex_swap).
fn swz(v: vec4i, w: u32, off: u32) -> vec4i {
    return vec4i(comp4i(v, extractBits(w, off, 2u)), comp4i(v, extractBits(w, off + 2u, 2u)),
                 comp4i(v, extractBits(w, off + 4u, 2u)), comp4i(v, extractBits(w, off + 6u, 2u)));
}

// kKselC / kKselA.
fn konst_c(k: u32) -> vec3i {
    if (k < 4u) { return vec3i(255 - 32 * i32(k)); }
    if (k < 8u) { return vec3i(256 - 32 * i32(k)); }
    if (k < 12u) { return vec3i(0); }
    if (k < 16u) { return psc.kcolors[k - 12u].rgb; }
    return vec3i(comp4i(psc.kcolors[(k - 16u) & 3u], (k - 16u) >> 2u));
}
fn konst_a(k: u32) -> i32 {
    if (k < 4u) { return 255 - 32 * i32(k); }
    if (k < 8u) { return 256 - 32 * i32(k); }
    if (k < 16u) { return 0; }
    return comp4i(psc.kcolors[(k - 16u) & 3u], (k - 16u) >> 2u);
}

// kTevCInput / kTevAInput.
fn cin(k: u32) -> vec3i {
    if (k < 8u) {
        let r = reg(k >> 1u);
        if ((k & 1u) != 0u) { return r.aaa; }
        return r.rgb;
    }
    switch (k) {
        case 8u: { return textemp.rgb; }
        case 9u: { return textemp.aaa; }
        case 10u: { return rastemp.rgb; }
        case 11u: { return rastemp.aaa; }
        case 12u: { return vec3i(255, 255, 255); }
        case 13u: { return vec3i(128, 128, 128); }
        case 14u: { return konsttemp.rgb; }
        default: { return vec3i(0, 0, 0); }
    }
}
fn ain(k: u32) -> i32 {
    if (k < 4u) { return reg(k).a; }
    switch (k) {
        case 4u: { return textemp.a; }
        case 5u: { return rastemp.a; }
        case 6u: { return konsttemp.a; }
        default: { return 0; }
    }
}

// tev_regular, rgb and alpha.
fn tev_reg3(a: vec3i, b: vec3i, c: vec3i, d: vec3i, bias: u32, op: u32, scale: u32) -> vec3i {
    var lerp = (a << vec3u(8u)) + (b - a) * (c + (c >> vec3u(7u)));
    var dterm = d;
    if (bias == 1u) { dterm = dterm + 128; } else if (bias == 2u) { dterm = dterm - 128; }
    if (scale == 3u) {
        lerp = lerp >> vec3u(8u);
        return select(dterm + lerp, dterm - lerp, op == 1u) >> vec3u(1u);
    }
    let sh = select(select(0u, 2u, scale == 2u), 1u, scale == 1u);
    lerp = ((lerp << vec3u(sh)) + select(128, 127, op == 1u)) >> vec3u(8u);
    dterm = dterm << vec3u(sh);
    return select(dterm + lerp, dterm - lerp, op == 1u);
}
fn tev_reg1(a: i32, b: i32, c: i32, d: i32, bias: u32, op: u32, scale: u32) -> i32 {
    var lerp = (a << 8u) + (b - a) * (c + (c >> 7u));
    var dterm = d;
    if (bias == 1u) { dterm = dterm + 128; } else if (bias == 2u) { dterm = dterm - 128; }
    if (scale == 3u) {
        lerp = lerp >> 8u;
        return select(dterm + lerp, dterm - lerp, op == 1u) >> 1u;
    }
    let sh = select(select(0u, 2u, scale == 2u), 1u, scale == 1u);
    lerp = ((lerp << sh) + select(128, 127, op == 1u)) >> 8u;
    dterm = dterm << sh;
    return select(dterm + lerp, dterm - lerp, op == 1u);
}

// tev_compare: R8 / GR16 / BGR24 condition, RGB8 componentwise, A8 on alpha.
fn tev_cmp_cond(a: vec4i, b: vec4i, op: u32, mode: u32) -> bool {
    var va: i32;
    var vb: i32;
    if (mode == 0u) { va = a.r; vb = b.r; }
    else if (mode == 1u) { va = a.r + a.g * 256; vb = b.r + b.g * 256; }
    else { va = a.r + a.g * 256 + a.b * 65536; vb = b.r + b.g * 256 + b.b * 65536; }
    if (op == 1u) { return va == vb; }
    return va > vb;
}
fn tev_cmp3(a: vec4i, b: vec4i, c: vec4i, d: vec4i, op: u32, mode: u32) -> vec3i {
    if (mode == 3u) {
        if (op == 1u) { return d.rgb + (vec3i(1, 1, 1) - sign(abs(a.rgb - b.rgb))) * c.rgb; }
        return d.rgb + max(sign(a.rgb - b.rgb), vec3i(0, 0, 0)) * c.rgb;
    }
    return d.rgb + select(vec3i(0, 0, 0), c.rgb, tev_cmp_cond(a, b, op, mode));
}
fn tev_cmp1(a: vec4i, b: vec4i, c: vec4i, d: vec4i, op: u32, mode: u32) -> i32 {
    if (mode == 3u) {
        return d.a + select(0, c.a, select(a.a > b.a, a.a == b.a, op == 1u));
    }
    return d.a + select(0, c.a, tev_cmp_cond(a, b, op, mode));
}

fn alpha_cond(comp: u32, a: i32, r: i32) -> bool {
    switch (comp) {
        case 0u: { return false; }
        case 1u: { return a < r; }
        case 2u: { return a == r; }
        case 3u: { return a <= r; }
        case 4u: { return a > r; }
        case 5u: { return a != r; }
        case 6u: { return a >= r; }
        default: { return true; }
    }
}
)WGSL";

// generate_wgsl fragment: non-TEV passthrough, emit_tev_fragment up to the alpha test.
const char* const kFragment = R"WGSL(
@fragment
fn fs_main(in: VertexOut) -> @location(0) vec4f {
    let cx = psc.cfg.gen.x;
    let cy = psc.cfg.gen.y;
    let ntg = extractBits(cx, 0u, 4u);
    let textured = cbit(cx, 12u);
    if (!cbit(cx, 11u)) {
        var prev = in.color0;
        if (textured) {
            var uv = in.uv0.xy;
            if (ntg > 0u && cbit(texgen_word(0u), 12u)) { uv = in.uv0.xy / max(in.uv0.z, 1e-6); }
            prev = textureSample(tex0, samp0, uv);
        }
        return prev;
    }
    t0 = in.uv0;
    t1 = in.uv1;
    t2 = in.uv2;
    t3 = in.uv3;
    t4 = in.uv4;
    t5 = in.uv5;
    t6 = in.uv6;
    t7 = in.uv7;
    r0 = psc.colors[0];
    r1 = psc.colors[1];
    r2 = psc.colors[2];
    r3 = psc.colors[3];
    let col0i = vec4i(round(in.color0 * 255.0));
    let col1i = vec4i(round(in.color1 * 255.0));
    let multi = cbit(cx, 27u);
    let any_ind = cbit(cx, 30u);
    let nind = extractBits(cx, 8u, 3u);
    var fpuv: array<vec2i, 8>;
    var iindtex: array<vec3i, 4>;
    var tevcoord = vec2i(0, 0);
    if (any_ind) {
        for (var i = 0u; i < ntg; i++) {
            let tci = uv_get(i);
            var uv = tci.xy;
            if (cbit(texgen_word(i), 12u)) { uv = tci.xy / max(tci.z, 1e-6); }
            fpuv[i] = vec2i(trunc(uv * max(psc.tcdims[i].xy, vec2f(1.0)) * 128.0));
        }
        let cz = psc.cfg.gen.z;
        let cw = psc.cfg.gen.w;
        for (var j = 0u; j < min(nind, 4u); j++) {
            let bc = extractBits(cz, 12u + 3u * j, 3u);
            let unit = extractBits(cz, 3u * j, 3u);
            let sc = extractBits(cw, 8u * j, 8u);
            if (bc < ntg) {
                let tc = vec2i(fpuv[bc].x >> (sc & 0xFu), fpuv[bc].y >> (sc >> 4u));
                let s = vec4i(round(sample_unit(multi, unit, (vec2f(tc) + 0.5) / (tmdims(unit, bc) * 128.0)) * 255.0));
                iindtex[j] = vec3i(s.a, s.b, s.g);
            }
        }
    }

    let nst = extractBits(cx, 4u, 4u);
    for (var n = 0u; n < nst; n++) {
        let sv = psc.cfg.stage[n];
        let cs = extractBits(sv.z, 22u, 3u);
        var rsrc = vec4i(0, 0, 0, 0);
        if (cs == 0u) { rsrc = col0i; } else if (cs == 1u) { rsrc = col1i; }
        rastemp = swz(rsrc, sv.z, 0u);

        var texcoord = extractBits(sv.z, 16u, 3u);
        if (texcoord >= ntg) { texcoord = 0u; }
        let texunit = extractBits(sv.z, 19u, 3u);
        let ind = sv.w;
        let tex_en = cbit(sv.z, 25u);
        if (any_ind && ind != 0u) {
            let bt = ind & 3u;
            let fmt = (ind >> 2u) & 3u;
            let bias = (ind >> 4u) & 7u;
            let mid = (ind >> 9u) & 15u;
            let sw = (ind >> 13u) & 7u;
            let tw = (ind >> 16u) & 7u;
            let addprev = ((ind >> 20u) & 1u) != 0u;
            var crd = vec3i(0, 0, 0);
            if (bt < nind) { crd = iindtex[bt]; }
            if (fmt != 0u) {
                let mask = select(select(7, 15, fmt == 2u), 31, fmt == 1u);
                crd = crd & vec3i(mask, mask, mask);
            }
            if (bias != 0u) {
                let bv = select(1, -128, fmt == 0u);
                crd = crd + vec3i(select(0, bv, (bias & 1u) != 0u), select(0, bv, (bias & 2u) != 0u), select(0, bv, (bias & 4u) != 0u));
            }
            var trans = vec2i(0, 0);
            if ((mid & 3u) != 0u) {
                let m = (mid & 3u) - 1u;
                if (mid <= 3u) {
                    trans = vec2i(dot(psc.indmtx[2u * m].xyz, crd), dot(psc.indmtx[2u * m + 1u].xyz, crd)) >> vec2u(3u);
                } else if (mid <= 7u) {
                    trans = (fpuv[texcoord] * crd.xx) >> vec2u(8u);
                } else {
                    trans = (fpuv[texcoord] * crd.yy) >> vec2u(8u);
                }
                let sh = psc.indmtx[2u * m].w;
                trans = select(trans << vec2u(u32(-sh)), trans >> vec2u(u32(sh)), sh >= 0);
            }
            var wc = fpuv[texcoord];
            if (sw != 0u) { if (sw >= 6u) { wc.x = 0; } else { wc.x = wc.x & ((256 >> (sw - 1u)) * 128 - 1); } }
            if (tw != 0u) { if (tw >= 6u) { wc.y = 0; } else { wc.y = wc.y & ((256 >> (tw - 1u)) * 128 - 1); } }
            if (addprev) { tevcoord = tevcoord + wc + trans; } else { tevcoord = wc + trans; }
            if (tex_en) {
                let uv = vec2f(tevcoord) / (tmdims(texunit, texcoord) * 128.0);
                textemp = swz(vec4i(round(sample_unit(multi, texunit, uv) * 255.0)), sv.z, 8u);
            } else {
                textemp = vec4i(255, 255, 255, 255);
            }
        } else if (tex_en && ntg > 0u && textured) {
            let tci = uv_get(texcoord);
            var uv = tci.xy;
            if (cbit(texgen_word(texcoord), 12u)) { uv = tci.xy / max(tci.z, 1e-6); }
            textemp = swz(vec4i(round(sample_unit(multi, texunit, uv) * 255.0)), sv.z, 8u);
        } else if (ntg == 0u) {
            textemp = vec4i(0, 0, 0, 0);
        } else {
            textemp = vec4i(255, 255, 255, 255);
        }

        konsttemp = vec4i(konst_c(extractBits(sv.y, 20u, 5u)), konst_a(extractBits(sv.y, 25u, 5u)));
        let ta = vec4i(cin(extractBits(sv.x, 0u, 4u)), ain(extractBits(sv.y, 0u, 3u))) & vec4i(255, 255, 255, 255);
        let tb = vec4i(cin(extractBits(sv.x, 4u, 4u)), ain(extractBits(sv.y, 3u, 3u))) & vec4i(255, 255, 255, 255);
        let tc = vec4i(cin(extractBits(sv.x, 8u, 4u)), ain(extractBits(sv.y, 6u, 3u))) & vec4i(255, 255, 255, 255);
        let td = vec4i(cin(extractBits(sv.x, 12u, 4u)), ain(extractBits(sv.y, 9u, 3u)));

        let cbias = extractBits(sv.x, 16u, 2u);
        let cop = extractBits(sv.x, 18u, 1u);
        let cscale = extractBits(sv.x, 20u, 2u);
        var crgb: vec3i;
        if (cbias == 3u) { crgb = tev_cmp3(ta, tb, tc, td, cop, cscale); }
        else { crgb = tev_reg3(ta.rgb, tb.rgb, tc.rgb, td.rgb, cbias, cop, cscale); }
        if (cbit(sv.x, 19u)) { crgb = clamp(crgb, vec3i(0, 0, 0), vec3i(255, 255, 255)); }
        else { crgb = clamp(crgb, vec3i(-1024, -1024, -1024), vec3i(1023, 1023, 1023)); }
        set_reg_rgb(extractBits(sv.x, 22u, 2u), crgb);

        let abias = extractBits(sv.y, 12u, 2u);
        let aop = extractBits(sv.y, 14u, 1u);
        let ascale = extractBits(sv.y, 16u, 2u);
        var aval: i32;
        if (abias == 3u) { aval = tev_cmp1(ta, tb, tc, td, aop, ascale); }
        else { aval = tev_reg1(ta.a, tb.a, tc.a, td.a, abias, aop, ascale); }
        if (cbit(sv.y, 15u)) { aval = clamp(aval, 0, 255); } else { aval = clamp(aval, -1024, 1023); }
        set_reg_a(extractBits(sv.y, 18u, 2u), aval);
    }
    if (nst > 0u) {
        let lv = psc.cfg.stage[nst - 1u];
        let lcd = extractBits(lv.x, 22u, 2u);
        if (lcd != 0u) { r0 = vec4i(reg(lcd).rgb, r0.a); }
        let lad = extractBits(lv.y, 18u, 2u);
        if (lad != 0u) { r0 = vec4i(r0.rgb, reg(lad).a); }
    }
    var prev = r0;
)WGSL";

const char* const kAlphaTest = R"WGSL(
    let ac0 = alpha_cond(extractBits(cy, 0u, 3u), prev.a, psc.alpha_ref.x);
    let ac1 = alpha_cond(extractBits(cy, 3u, 3u), prev.a, psc.alpha_ref.y);
    var alpha_ok: bool;
    switch (extractBits(cy, 6u, 2u)) {
        case 0u: { alpha_ok = ac0 && ac1; }
        case 1u: { alpha_ok = ac0 || ac1; }
        case 2u: { alpha_ok = ac0 != ac1; }
        default: { alpha_ok = ac0 == ac1; }
    }
    if (!alpha_ok) { discard; }
)WGSL";

// emit_fog, then the output.
const char* const kFog = R"WGSL(
    let fsel = extractBits(cy, 8u, 3u);
    if (fsel != 0u) {
        var zCoord = i32((1.0 - in.pos.z) * 16777216.0);
        zCoord = clamp(zCoord, 0, 16777215);
        var ze: f32;
        if (!cbit(cy, 11u)) {
            ze = (psc.fogf.x * 16777216.0) / f32(psc.fogi.y - (zCoord >> u32(psc.fogi.w)));
        } else {
            ze = psc.fogf.x * f32(zCoord) / 16777216.0;
        }
        if (cbit(cy, 12u)) {
            let offset = (2.0 * (in.pos.x / psc.fogf.w)) - 1.0 - psc.fogf.z;
            let floatindex = clamp(9.0 - abs(offset) * 9.0, 0.0, 9.0);
            let indexlower = u32(floatindex);
            let indexupper = indexlower + 1u;
            let klower = psc.fogrange[indexlower >> 2u][indexlower & 3u];
            let kupper = psc.fogrange[indexupper >> 2u][indexupper & 3u];
            let k = mix(klower, kupper, fract(floatindex));
            let x_adjust = sqrt(offset * offset + k * k) / k;
            ze = ze * x_adjust;
        }
        var fogv = clamp(ze - psc.fogf.y, 0.0, 1.0);
        if (fsel == 4u) { fogv = 1.0 - exp2(-8.0 * fogv); }
        else if (fsel == 5u) { fogv = 1.0 - exp2(-8.0 * fogv * fogv); }
        else if (fsel == 6u) { fogv = exp2(-8.0 * (1.0 - fogv)); }
        else if (fsel == 7u) { fogv = 1.0 - fogv; fogv = exp2(-8.0 * fogv * fogv); }
        let ifog = i32(round(fogv * 256.0));
        prev = vec4i((prev.rgb * (256 - ifog) + psc.fogcolor.rgb * ifog) >> vec3u(8u), prev.a);
    }
    return vec4f(prev) / 255.0;
}
)WGSL";

} // namespace

std::string generate_uber_wgsl(bool alpha_test) {
  std::string out;
  out.reserve(40000);
  out += alpha_test ? "// gxcore ubershader (hybrid mode), alpha-test variant: ShaderKey read from the uniform.\n"
                    : "// gxcore ubershader (hybrid mode), no-discard variant: ShaderKey read from the uniform.\n";
  // Control flow only depends on per-draw uniform values, so it is uniform in practice; Tint
  // cannot prove it through the helper functions.
  out += "diagnostic(off, derivative_uniformity);\n";
  out += kHeader;
  out += kLighting;
  out += kVertex;
  out += kFragmentHelpers;
  out += kFragment;
  if (alpha_test)
    out += kAlphaTest;
  out += kFog;
  return out;
}

} // namespace gxruntime::gxcore
