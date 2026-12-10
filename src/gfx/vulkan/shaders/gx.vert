#version 450
// GX geometry. The vertex arrives untransformed (mpt::gx::GxRawVertex) with the slots of its draw's
// matrix table; this shader does what GX's transform unit does: position and normal matrices,
// lighting of both color channels and the texgens, from the draw's records in the Xf buffer (layout
// in gx_fifo.hpp, namespace gx_xf). It mirrors mpt::gx::gx_transform_vertex, the CPU version used
// for frame reports and tests. Pass-through vertices (EFB clears, CPU-transformed frames) already
// hold the view-space position, final colors and texture coordinates. The view-space position is
// then multiplied by the batch's projection + viewport matrix.
// Lighting and texgens based on Dolphin Source/Core/VideoCommon/LightingShaderGen.cpp and
// VertexShaderGen.cpp (GPL-2.0-or-later).

layout(location = 0) in vec3 in_pos;
layout(location = 1) in vec3 in_nrm;
layout(location = 2) in vec4 in_clr0;
layout(location = 3) in vec4 in_clr1;
layout(location = 4) in vec4 in_tex01; // s0 t0 s1 t1
layout(location = 5) in vec4 in_tex23;
layout(location = 6) in vec4 in_tex45;
layout(location = 7) in vec4 in_tex67;
layout(location = 8) in uvec3 in_slots; // 8 bits each: position matrix, then texgen 0..7

layout(push_constant) uniform Push {
  mat4 mvp;
  uint tev;   // index into the TEV state buffer, 0xFFFFFFFF = none
  uint flags; // bit 0: map 0 has a texture (used without TEV state)
  uint fog[5];
  uint dst_alpha;
  vec4 clip_z; // projection row giving GX clip z
  uint xf_state;  // word offset of the draw's state record in xf
  uint mtx_table; // word offset of the draw's matrix table in xf
  uint prev_table; // Smooth Motion: the draw's matrix table in the previous frame (0 = none)
  float blend;     // and the weight toward this frame
} pc;

layout(std430, set = 0, binding = 1) readonly buffer Xf {
  uint xf[];
};

out float gl_ClipDistance[2];

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec4 v_tc[4];
layout(location = 5) out vec4 v_color1;

const uint kStatePostMtx = 32u;
const uint kStateLights = 128u;
const uint kTableHeader = 4u;
const uint kSlotWords = 24u;

float F(uint i) {
  return uintBitsToFloat(xf[i]);
}

vec4 unpack_color(uint c) {
  return vec4(float((c >> 24) & 0xFFu), float((c >> 16) & 0xFFu), float((c >> 8) & 0xFFu), float(c & 0xFFu)) /
         255.0;
}

// Smooth Motion: a matrix word blended with the same word of the draw's table in the previous frame
// (an in-between frame; gx_smooth_motion.hpp).
float FB(uint i) {
  float c = F(i);
  return pc.prev_table == 0u ? c : mix(F(i - pc.mtx_table + pc.prev_table), c, pc.blend);
}

uint slot_base(uint slot) {
  return pc.mtx_table + kTableHeader + slot * kSlotWords;
}

vec2 tex_in(uint t) {
  switch (t) {
  case 0u: return in_tex01.xy;
  case 1u: return in_tex01.zw;
  case 2u: return in_tex23.xy;
  case 3u: return in_tex23.zw;
  case 4u: return in_tex45.xy;
  case 5u: return in_tex45.zw;
  case 6u: return in_tex67.xy;
  default: return in_tex67.zw;
  }
}

// One part (color or alpha) of a color channel: material, ambient and the enabled lights.
// ctrl: bit 0 material from vertex, 1 lighting, 2-5 lights 0-3, 6 ambient from vertex, 7-8 diffuse
// (0 none, 1 sign, 2 clamp), 9-10 attenuation (0 none, 1 specular, 2 directional, 3 spot),
// 11-14 lights 4-7.
vec4 light_part(uint S, uint ctrl, vec4 vtx, vec4 mat_reg, vec4 amb_reg, vec3 p, vec3 n, bool have_n) {
  vec4 mat = (ctrl & 1u) != 0u ? vtx : mat_reg;
  if ((ctrl & 2u) == 0u) {
    return mat;
  }
  vec4 sum = (ctrl & 0x40u) != 0u ? vtx : amb_reg;
  uint mask = ((ctrl >> 2) & 0xFu) | (((ctrl >> 11) & 0xFu) << 4);
  uint diffuse_fn = (ctrl >> 7) & 3u;
  uint attn_fn = (ctrl >> 9) & 3u;
  for (uint i = 0u; i < 8u; ++i) {
    if ((mask & (1u << i)) == 0u) {
      continue;
    }
    uint L = S + kStateLights + i * 16u;
    vec4 col = unpack_color(xf[L + 3u]);
    float a0 = F(L + 4u), a1 = F(L + 5u), a2 = F(L + 6u);
    float k0 = F(L + 7u), k1 = F(L + 8u), k2 = F(L + 9u);
    vec3 lpos = vec3(F(L + 10u), F(L + 11u), F(L + 12u));
    vec3 ldir = vec3(F(L + 13u), F(L + 14u), F(L + 15u));
    vec3 l = lpos - p;
    float attn = 1.0;
    if (attn_fn == 1u) {
      // Specular: the light direction is taken from the vertex, the half-angle vector is in ldir,
      // and the distance coefficients are normalized when a diffuse function is set.
      float len = sqrt(dot(l, l));
      if (len > 1e-20) {
        l /= len;
      }
      float cosv = (have_n && dot(n, l) >= 0.0) ? max(0.0, dot(n, ldir)) : 0.0;
      vec3 k = vec3(k0, k1, k2);
      if (diffuse_fn != 0u) {
        float klen = sqrt(dot(k, k));
        if (klen > 0.0) {
          k /= klen;
        }
      }
      float num = max(0.0, a0 + a1 * cosv + a2 * cosv * cosv);
      float den = k.x + k.y * cosv + k.z * cosv * cosv;
      attn = den != 0.0 ? num / den : 0.0;
    } else {
      float dist2 = dot(l, l);
      float dist = sqrt(dist2);
      if (dist > 1e-20) {
        l /= dist;
      }
      if (attn_fn == 3u) { // spot: angular (A) and distance (K) attenuation
        float cosv = max(0.0, dot(l, ldir));
        float num = max(0.0, a0 + a1 * cosv + a2 * cosv * cosv);
        float den = k0 + k1 * dist + k2 * dist2;
        attn = den != 0.0 ? num / den : 0.0;
      }
    }
    float diffuse = 1.0;
    if (diffuse_fn != 0u) {
      diffuse = have_n ? dot(n, l) : 1.0;
      if (diffuse_fn == 2u) {
        diffuse = max(0.0, diffuse);
      }
    }
    sum += col * attn * diffuse;
  }
  return mat * clamp(sum, 0.0, 1.0);
}

vec4 light_channel(uint S, uint ch, vec4 vtx, vec3 p, vec3 n, bool have_n) {
  vec4 mat_reg = unpack_color(xf[S + 21u + ch]);
  vec4 amb_reg = unpack_color(xf[S + 23u + ch]);
  vec4 c = light_part(S, xf[S + 17u + ch * 2u], vtx, mat_reg, amb_reg, p, n, have_n);
  vec4 a = light_part(S, xf[S + 18u + ch * 2u], vtx, mat_reg, amb_reg, p, n, have_n);
  return vec4(c.rgb, a.a);
}

void main() {
  vec3 vpos;
  vec4 col0, col1;
  float tc[16];
  for (uint i = 0u; i < 16u; ++i) {
    tc[i] = 0.0;
  }
  uint S = pc.xf_state;
  if ((xf[S] & 1u) != 0u) { // pass-through
    vpos = in_pos;
    col0 = in_clr0;
    col1 = in_clr1;
    v_tc[0] = in_tex01;
    v_tc[1] = in_tex23;
    v_tc[2] = in_tex45;
    v_tc[3] = in_tex67;
  } else {
    uint tflags = xf[pc.mtx_table];
    bool have_n = (tflags & 1u) != 0u;
    bool have_c0 = (tflags & 2u) != 0u;
    bool have_c1 = (tflags & 4u) != 0u;
    uint M = slot_base(in_slots.x & 0xFFu);
    vec4 pm[3];
    for (uint r = 0u; r < 3u; ++r) {
      pm[r] = vec4(FB(M + r * 4u), FB(M + r * 4u + 1u), FB(M + r * 4u + 2u), FB(M + r * 4u + 3u));
    }
    if (pc.prev_table != 0u) {
      // A blended rotation is shorter than either end: give each axis its blended length back.
      uint P = M - pc.mtx_table + pc.prev_table;
      for (uint c = 0u; c < 3u; ++c) {
        float lc = length(vec3(F(M + c), F(M + 4u + c), F(M + 8u + c)));
        float lp = length(vec3(F(P + c), F(P + 4u + c), F(P + 8u + c)));
        float lb = length(vec3(pm[0][c], pm[1][c], pm[2][c]));
        if (lb > 1e-20) {
          float k = mix(lp, lc, pc.blend) / lb;
          pm[0][c] *= k;
          pm[1][c] *= k;
          pm[2][c] *= k;
        }
      }
    }
    for (uint r = 0u; r < 3u; ++r) {
      vpos[r] = dot(pm[r], vec4(in_pos, 1.0));
    }
    vec3 n = vec3(0.0);
    if (have_n) {
      for (uint r = 0u; r < 3u; ++r) {
        n[r] = FB(M + 12u + r * 3u) * in_nrm.x + FB(M + 13u + r * 3u) * in_nrm.y + FB(M + 14u + r * 3u) * in_nrm.z;
      }
      float len = sqrt(dot(n, n));
      if (len > 1e-20) {
        n /= len;
      }
    }
    // A channel whose vertex color is absent uses the other one (or white when there is none).
    vec4 white = vec4(1.0);
    vec4 vc0 = have_c0 ? in_clr0 : white;
    vec4 vc1 = have_c1 ? in_clr1 : white;
    vec4 vtx0 = have_c0 ? vc0 : (have_c1 ? vc1 : white);
    vec4 vtx1 = have_c1 ? vc1 : (have_c0 ? vc0 : white);
    col0 = light_channel(S, 0u, vtx0, vpos, n, have_n);
    col1 = light_channel(S, 1u, vtx1, vpos, n, have_n);

    // Texgens. Config: bit 1 projection (STQ), bit 2 AB11, bits 4-6 type (0 regular, 1 emboss,
    // 2/3 color 0/1), bits 7-11 source row (0 position, 1 normal, 5-12 TEXn), 12-14 emboss source.
    uint gen_count = (xf[S] >> 8) & 0xFu;
    bool dual_tex = (xf[S] & 0x10u) != 0u;
    vec3 gen_out[8];
    for (uint g = 0u; g < 8u; ++g) {
      gen_out[g] = vec3(0.0);
    }
    for (uint g = 0u; g < gen_count; ++g) {
      uint cfg = xf[S + 1u + g];
      uint type = (cfg >> 4) & 7u;
      uint row = (cfg >> 7) & 0x1Fu;
      bool proj = (cfg & 2u) != 0u;
      vec4 inp = vec4(0.0, 0.0, 1.0, 1.0);
      if (row == 0u) {
        inp.xyz = in_pos;
      } else if (row == 1u) {
        if (have_n) {
          inp.xyz = in_nrm;
        }
      } else if (row >= 5u && row <= 12u) {
        inp.xy = tex_in(row - 5u);
      }
      if ((cfg & 4u) != 0u) {
        inp.z = 1.0; // AB11
      }
      for (uint k = 0u; k < 4u; ++k) {
        if (isnan(inp[k])) {
          inp[k] = 1.0;
        }
      }
      vec3 o = vec3(inp.xy, 1.0);
      if (type == 2u || type == 3u) {
        vec4 c = type == 2u ? col0 : col1;
        o = vec3(c.xy, 1.0);
      } else if (type == 1u) {
        // Emboss: binormals are not decoded, so the source coordinates pass through.
        uint src_gen = (cfg >> 12) & 7u;
        o = src_gen < g ? gen_out[src_gen] : vec3(inp.xy, 1.0);
      } else {
        uint si = g + 1u;
        uint slot = (in_slots[si / 4u] >> ((si % 4u) * 8u)) & 0xFFu;
        uint B = slot_base(slot);
        uint rows = proj ? 3u : 2u;
        bool any_nz = false;
        for (uint k = 0u; k < rows * 4u; ++k) {
          any_nz = any_nz || F(B + k) != 0.0;
        }
        if (any_nz) {
          // A scrolling texture whose offset wrapped (0.98 to 0.02) keeps this frame's matrix:
          // blending would run it back across the whole texture.
          bool wrapped = pc.prev_table == 0u;
          for (uint r = 0u; !wrapped && r < rows; ++r) {
            wrapped = abs(F(B + r * 4u + 3u) - F(B - pc.mtx_table + pc.prev_table + r * 4u + 3u)) > 0.5;
          }
          for (uint r = 0u; r < rows; ++r) {
            vec4 m = wrapped ? vec4(F(B + r * 4u), F(B + r * 4u + 1u), F(B + r * 4u + 2u), F(B + r * 4u + 3u))
                             : vec4(FB(B + r * 4u), FB(B + r * 4u + 1u), FB(B + r * 4u + 2u), FB(B + r * 4u + 3u));
            o[r] = dot(m, inp);
          }
        }
        if (dual_tex) {
          if ((xf[S + 9u + g] & 0x100u) != 0u) {
            float len = sqrt(dot(o, o));
            if (len > 1e-20) {
              o /= len;
            }
          }
          uint P = S + kStatePostMtx + g * 12u;
          vec3 pr;
          for (uint k = 0u; k < 3u; ++k) {
            pr[k] = F(P + k * 4u) * o.x + F(P + k * 4u + 1u) * o.y + F(P + k * 4u + 2u) * o.z + F(P + k * 4u + 3u);
          }
          o = pr;
        }
        if (o.z == 0.0) {
          // GX special case for q = 0 (Dolphin: needed by Rogue Squadron 3 and The Last Story).
          o.x = clamp(o.x / 2.0, -1.0, 1.0);
          o.y = clamp(o.y / 2.0, -1.0, 1.0);
          o.z = 1.0;
        }
      }
      gen_out[g] = o;
      float q = o.z; // divided per vertex, as the CPU version does
      tc[g * 2u] = q != 0.0 ? o.x / q : o.x;
      tc[g * 2u + 1u] = q != 0.0 ? o.y / q : o.y;
    }
    v_tc[0] = vec4(tc[0], tc[1], tc[2], tc[3]);
    v_tc[1] = vec4(tc[4], tc[5], tc[6], tc[7]);
    v_tc[2] = vec4(tc[8], tc[9], tc[10], tc[11]);
    v_tc[3] = vec4(tc[12], tc[13], tc[14], tc[15]);
  }

  gl_Position = pc.mvp * vec4(vpos, 1.0);
  // GX clips to -w <= z <= 0 and clamps screen depth to 24 bits; the depth buffer value comes from
  // the viewport depth range (efb_mvp) and is clamped by depth clamping, so clip here.
  // Based on Dolphin Source/Core/VideoCommon/VertexShaderGen.cpp (GPL-2.0-or-later).
  float clip_depth = dot(pc.clip_z, vec4(vpos, 1.0)) * (1.0 - 1e-7);
  gl_ClipDistance[0] = clip_depth + gl_Position.w; // near
  gl_ClipDistance[1] = -clip_depth;                // far
  gl_PointSize = 2.0; // points draw at the EFB scale; ignored for other topologies
  v_color = col0;
  v_color1 = col1;
}
