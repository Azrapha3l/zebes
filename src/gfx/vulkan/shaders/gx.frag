#version 450
// GX texture environment (TEV) evaluated per fragment from the draw's captured register state,
// followed by the alpha test. Mirrors the CPU rasterizer (gx_soft_raster.cpp), which is the
// reference: both color channels arrive lit per vertex (GxFifoProcessor::apply_lighting).

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec4 v_tc[4];
layout(location = 5) in vec4 v_color1;
layout(location = 0) out vec4 o_color;

struct Tev {
  uvec4 hdr;     // x: stage count, y: alpha compare (BP 0xF3), z: mask of maps with a texture
  uvec4 cenv[4]; // color combiners, stage s at [s / 4][s % 4]
  uvec4 aenv[4]; // alpha combiners
  uvec4 order[2];
  uvec4 ksel[2];
  vec4 regs[4];  // PREV, C0, C1, C2
  vec4 konst[4]; // K0..K3
};

layout(std430, set = 0, binding = 0) readonly buffer TevBuffer {
  Tev tevs[];
};
layout(set = 1, binding = 0) uniform sampler2D tex[8];

layout(push_constant) uniform Push {
  mat4 mvp;
  uint tev;
  uint flags;
  uint fog[5]; // BP 0xEE A, 0xEF B magnitude, 0xF0 B shift, 0xF1 C/projection/function, 0xF2 color
  float vp_z_range;
  float vp_far_z;
} pc;

float fog_float(uint v) {
  return uintBitsToFloat(((v >> 19) & 1u) << 31 | ((v >> 11) & 0xFFu) << 23 | (v & 0x7FFu) << 12);
}

// Mirrors gx_fog_amount (gx_fifo.cpp).
vec3 apply_fog(vec3 rgb) {
  uint p3 = pc.fog[3];
  uint fsel = (p3 >> 21) & 7u;
  if (fsel == 0u) {
    return rgb;
  }
  float a = fog_float(pc.fog[0]);
  float c = fog_float(p3);
  float zs_f = clamp(pc.vp_far_z - pc.vp_z_range * (1.0 - gl_FragCoord.z), 0.0, 16777215.0);
  int zs = int(zs_f);
  float ze;
  if (((p3 >> 20) & 1u) == 0u) {
    int den = int(pc.fog[1] & 0xFFFFFFu) - (zs >> int(pc.fog[2] & 31u));
    ze = den != 0 ? a * 16777216.0 / float(den) : 0.0;
  } else {
    ze = a * float(zs) / 16777216.0;
  }
  float d = ze - c;
  if (isnan(d) || isinf(d)) {
    return rgb;
  }
  float f = clamp(d, 0.0, 1.0);
  if (fsel == 4u) {
    f = 1.0 - exp2(-8.0 * f);
  } else if (fsel == 5u) {
    f = 1.0 - exp2(-8.0 * f * f);
  } else if (fsel == 6u) {
    f = exp2(-8.0 * (1.0 - f));
  } else if (fsel == 7u) {
    f = exp2(-8.0 * (1.0 - f) * (1.0 - f));
  }
  f = round(f * 256.0) / 256.0;
  uint fc = pc.fog[4];
  vec3 col = vec3(float((fc >> 16) & 0xFFu), float((fc >> 8) & 0xFFu), float(fc & 0xFFu)) / 255.0;
  return mix(rgb, col, f);
}

uint w16(uvec4 v[4], uint i) { return v[i >> 2][i & 3u]; }

vec2 coord(uint c) {
  vec4 v = v_tc[c >> 1];
  return (c & 1u) == 0u ? v.xy : v.zw;
}

vec4 sample_map(uint m, vec2 uv) {
  switch (m) {
  case 0u: return texture(tex[0], uv);
  case 1u: return texture(tex[1], uv);
  case 2u: return texture(tex[2], uv);
  case 3u: return texture(tex[3], uv);
  case 4u: return texture(tex[4], uv);
  case 5u: return texture(tex[5], uv);
  case 6u: return texture(tex[6], uv);
  default: return texture(tex[7], uv);
  }
}

int to8(float v) { return int(round(clamp(v, 0.0, 1.0) * 255.0)); }

bool compare(uint func, int a, int ref) {
  switch (func & 7u) {
  case 0u: return false;
  case 1u: return a < ref;
  case 2u: return a == ref;
  case 3u: return a <= ref;
  case 4u: return a > ref;
  case 5u: return a != ref;
  case 6u: return a >= ref;
  default: return true;
  }
}

float finish(float v, uint env) {
  return ((env >> 19) & 1u) != 0u ? clamp(v, 0.0, 1.0) : clamp(v, -1024.0 / 255.0, 1023.0 / 255.0);
}

float combine(float a, float b, float c, float d, uint env) {
  const float bias_tab[4] = float[4](0.0, 0.5, -0.5, 0.0);
  const float scale_tab[4] = float[4](1.0, 2.0, 4.0, 0.5);
  float l = (1.0 - c) * a + c * b;
  float v = d + (((env >> 18) & 1u) != 0u ? -l : l) + bias_tab[(env >> 16) & 3u];
  return v * scale_tab[(env >> 20) & 3u];
}

int packed(vec3 v, uint n) {
  int r = 0;
  for (uint k = 0u; k < n; ++k) {
    r |= to8(v[k]) << (8u * k);
  }
  return r;
}

void main() {
  if (pc.tev == 0xFFFFFFFFu) {
    vec4 c = v_color;
    if ((pc.flags & 1u) != 0u) {
      c *= texture(tex[0], v_tc[0].xy);
    }
    c = clamp(c, 0.0, 1.0);
    o_color = vec4(apply_fog(c.rgb), c.a);
    return;
  }

  vec4 reg[4];
  for (int i = 0; i < 4; ++i) {
    reg[i] = tevs[pc.tev].regs[i];
  }
  vec4 konst[4];
  for (int i = 0; i < 4; ++i) {
    konst[i] = tevs[pc.tev].konst[i];
  }
  uvec4 cenv[4] = tevs[pc.tev].cenv;
  uvec4 aenv4[4] = tevs[pc.tev].aenv;
  uvec4 order2[2] = tevs[pc.tev].order;
  uvec4 ksel2[2] = tevs[pc.tev].ksel;
  uvec4 hdr = tevs[pc.tev].hdr;

  vec4 res = reg[0];
  uint stages = clamp(hdr.x, 1u, 16u);
  for (uint s = 0u; s < stages; ++s) {
    uint ord = (order2[(s / 2u) >> 2][(s / 2u) & 3u] >> (((s & 1u) != 0u) ? 12u : 0u)) & 0xFFFu;
    uint map = ord & 7u;
    uint tc = (ord >> 3) & 7u;
    uint chan = (ord >> 7) & 7u;
    uint ce = w16(cenv, s);
    uint ae = w16(aenv4, s);

    vec4 t = vec4(1.0);
    if ((ord & 0x40u) != 0u) {
      if (((hdr.z >> map) & 1u) != 0u) {
        t = sample_map(map, coord(tc));
      }
      uint sw = (ae >> 2) & 3u;
      uint lo = ksel2[(sw * 2u) >> 2][(sw * 2u) & 3u];
      uint hi = ksel2[(sw * 2u + 1u) >> 2][(sw * 2u + 1u) & 3u];
      t = vec4(t[lo & 3u], t[(lo >> 2) & 3u], t[hi & 3u], t[(hi >> 2) & 3u]);
    }
    vec4 ras = vec4(0.0);
    if (chan <= 1u) {
      uint sw = ae & 3u;
      uint lo = ksel2[(sw * 2u) >> 2][(sw * 2u) & 3u];
      uint hi = ksel2[(sw * 2u + 1u) >> 2][(sw * 2u + 1u) & 3u];
      vec4 rc = chan == 0u ? v_color : v_color1;
      ras = vec4(rc[lo & 3u], rc[(lo >> 2) & 3u], rc[hi & 3u], rc[(hi >> 2) & 3u]);
    }

    // Konst selection: stage 2k at bits 4..13 of KSEL k, stage 2k+1 at bits 14..23.
    uint ks = ksel2[(s / 2u) >> 2][(s / 2u) & 3u] >> (((s & 1u) != 0u) ? 14u : 4u);
    uint kcsel = ks & 0x1Fu;
    uint kasel = (ks >> 5) & 0x1Fu;
    vec4 kc;
    if (kcsel >= 0x0Cu && kcsel <= 0x0Fu) {
      kc = konst[kcsel - 0x0Cu];
    } else if (kcsel < 8u) {
      kc = vec4(float(8u - kcsel) / 8.0);
    } else if (kcsel >= 0x10u) {
      kc = vec4(konst[(kcsel - 0x10u) & 3u][(kcsel - 0x10u) >> 2]);
    } else {
      kc = vec4(0.0);
    }
    float ka;
    if (kasel < 8u) {
      ka = float(8u - kasel) / 8.0;
    } else if (kasel >= 0x10u) {
      ka = konst[(kasel - 0x10u) & 3u][(kasel - 0x10u) >> 2];
    } else {
      ka = 0.0;
    }

    vec3 cin[4];
    for (uint k = 0u; k < 4u; ++k) {
      uint sel = (ce >> (12u - 4u * k)) & 15u;
      vec3 v;
      switch (sel) {
      case 0u: v = reg[0].rgb; break;
      case 1u: v = vec3(reg[0].a); break;
      case 2u: v = reg[1].rgb; break;
      case 3u: v = vec3(reg[1].a); break;
      case 4u: v = reg[2].rgb; break;
      case 5u: v = vec3(reg[2].a); break;
      case 6u: v = reg[3].rgb; break;
      case 7u: v = vec3(reg[3].a); break;
      case 8u: v = t.rgb; break;
      case 9u: v = vec3(t.a); break;
      case 10u: v = ras.rgb; break;
      case 11u: v = vec3(ras.a); break;
      case 12u: v = vec3(1.0); break;
      case 13u: v = vec3(0.5); break;
      case 14u: v = kc.rgb; break;
      default: v = vec3(0.0); break;
      }
      cin[k] = v;
    }
    float ain[4];
    for (uint k = 0u; k < 4u; ++k) {
      uint sel = (ae >> (13u - 3u * k)) & 7u;
      float v;
      switch (sel) {
      case 0u: v = reg[0].a; break;
      case 1u: v = reg[1].a; break;
      case 2u: v = reg[2].a; break;
      case 3u: v = reg[3].a; break;
      case 4u: v = t.a; break;
      case 5u: v = ras.a; break;
      case 6u: v = ka; break;
      default: v = 0.0; break;
      }
      ain[k] = v;
    }

    vec4 r;
    if (((ce >> 16) & 3u) == 3u) {
      // Compare mode: d + (a OP b ? c : 0).
      uint mode = (((ce >> 20) & 3u) << 1) | ((ce >> 18) & 1u);
      uint width = mode < 2u ? 1u : (mode < 4u ? 2u : 3u);
      bool eq = (mode & 1u) != 0u;
      for (uint k = 0u; k < 3u; ++k) {
        bool hit;
        if (mode >= 6u) {
          hit = eq ? to8(cin[0][k]) == to8(cin[1][k]) : to8(cin[0][k]) > to8(cin[1][k]);
        } else {
          int pa = packed(cin[0], width);
          int pb = packed(cin[1], width);
          hit = eq ? pa == pb : pa > pb;
        }
        r[k] = finish(cin[3][k] + (hit ? cin[2][k] : 0.0), ce);
      }
    } else {
      for (uint k = 0u; k < 3u; ++k) {
        r[k] = finish(combine(clamp(cin[0][k], 0.0, 1.0), clamp(cin[1][k], 0.0, 1.0), clamp(cin[2][k], 0.0, 1.0),
                              cin[3][k], ce),
                      ce);
      }
    }
    if (((ae >> 16) & 3u) == 3u) {
      uint mode = (((ae >> 20) & 3u) << 1) | ((ae >> 18) & 1u);
      bool eq = (mode & 1u) != 0u;
      bool hit;
      if (mode >= 6u) {
        hit = eq ? to8(ain[0]) == to8(ain[1]) : to8(ain[0]) > to8(ain[1]);
      } else {
        uint width = mode < 2u ? 1u : (mode < 4u ? 2u : 3u);
        int pa = packed(cin[0], width);
        int pb = packed(cin[1], width);
        hit = eq ? pa == pb : pa > pb;
      }
      r.a = finish(ain[3] + (hit ? ain[2] : 0.0), ae);
    } else {
      r.a = finish(combine(clamp(ain[0], 0.0, 1.0), clamp(ain[1], 0.0, 1.0), clamp(ain[2], 0.0, 1.0), ain[3], ae), ae);
    }
    uint cdst = (ce >> 22) & 3u;
    uint adst = (ae >> 22) & 3u;
    reg[cdst].rgb = r.rgb;
    reg[adst].a = r.a;
    res = r;
  }

  // Alpha test (BP 0xF3): two comparisons against 8-bit references, combined by a logic op.
  uint ac = hdr.y;
  int a8 = to8(res.a);
  bool r0 = compare((ac >> 16) & 7u, a8, int(ac & 0xFFu));
  bool r1 = compare((ac >> 19) & 7u, a8, int((ac >> 8) & 0xFFu));
  uint logic = (ac >> 22) & 3u;
  bool pass = logic == 0u ? (r0 && r1) : (logic == 1u ? (r0 || r1) : (logic == 2u ? (r0 != r1) : (r0 == r1)));
  if (!pass) {
    discard;
  }
  res = clamp(res, 0.0, 1.0);
  o_color = vec4(apply_fog(res.rgb), res.a);
}
