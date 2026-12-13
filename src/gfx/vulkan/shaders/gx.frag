#version 450
// GX texture environment (TEV) evaluated per fragment from the draw's captured register state,
// followed by the alpha test. Mirrors the CPU rasterizer (gx_soft_raster.cpp), which is the
// reference: both color channels arrive lit per vertex (GxFifoProcessor::apply_lighting).

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec4 v_tc[4];
layout(location = 5) in vec4 v_color1;
#ifdef DUAL_SOURCE
// Constant destination alpha (BP 0x42) with blending that reads source alpha: output 0 carries the
// constant alpha for the EFB, output 1 the fragment's alpha for the blend factors (SRC1_ALPHA).
layout(location = 0, index = 0) out vec4 o_color;
layout(location = 0, index = 1) out vec4 o_color1;
#else
layout(location = 0) out vec4 o_color;
#endif

struct Tev {
  uvec4 hdr;     // x: stage count, y: alpha compare (BP 0xF3), z: mask of maps with a texture
  uvec4 cenv[4]; // color combiners, stage s at [s / 4][s % 4]
  uvec4 aenv[4]; // alpha combiners
  uvec4 order[2];
  uvec4 ksel[2];
  vec4 regs[4];  // PREV, C0, C1, C2
  vec4 konst[4]; // K0..K3
  uvec4 icmd[4]; // IND_CMD per stage (BP 0x10 + s)
  uvec4 imtx[3]; // indirect matrices (BP 0x06..0x0E), nine used
  uvec4 iref;    // x, y: RAS1_SS0/SS1, z: RAS1_IREF, w: indirect stage count
  uvec4 dims[2]; // GX size of each map (width | height << 16); 0 = the bound image's size
};

layout(std430, set = 0, binding = 0) readonly buffer TevBuffer {
  Tev tevs[];
};
layout(set = 1, binding = 0) uniform sampler2D tex[8];

// Whether this pipeline's draws can fail the alpha test. Without it the shader has no `discard`
// and the GPU can reject occluded fragments before shading them (early depth test).
layout(constant_id = 0) const bool kAlphaTest = true;

layout(push_constant) uniform Push {
  mat4 mvp;
  uint tev;
  uint flags;
  uint fog[5]; // BP 0xEE A, 0xEF B magnitude, 0xF0 B shift, 0xF1 C/projection/function, 0xF2 color
  uint dst_alpha; // bit 8: write the constant alpha in bits 0-7 instead of the fragment's (BP 0x42)
} pc;

float out_alpha(float a) {
  return (pc.dst_alpha & 0x100u) != 0u ? float(pc.dst_alpha & 0xFFu) / 255.0 : a;
}

void write_out(vec3 rgb, float a) {
  o_color = vec4(rgb, out_alpha(a));
#ifdef DUAL_SOURCE
  o_color1 = vec4(rgb, a);
#endif
}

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
  float zs_f = clamp(gl_FragCoord.z * 16777215.0, 0.0, 16777215.0); // depth = 24-bit screen z / (2^24 - 1)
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

ivec2 image_size(uint m) {
  switch (m) {
  case 0u: return textureSize(tex[0], 0);
  case 1u: return textureSize(tex[1], 0);
  case 2u: return textureSize(tex[2], 0);
  case 3u: return textureSize(tex[3], 0);
  case 4u: return textureSize(tex[4], 0);
  case 5u: return textureSize(tex[5], 0);
  case 6u: return textureSize(tex[6], 0);
  default: return textureSize(tex[7], 0);
  }
}

// GX size of map m (texel units for indirect offsets): an HD replacement keeps the guest's size.
ivec2 map_size(uint m) {
  uint d = tevs[pc.tev].dims[m / 4u][m % 4u];
  return d != 0u ? ivec2(int(d & 0xFFFFu), int(d >> 16)) : image_size(m);
}

int s11(uint v) { return int(v << 21) >> 21; }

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
    write_out(apply_fog(c.rgb), c.a);
    return;
  }

  // The TEV registers live in four named variables, and the draw's state is read from the buffer
  // where it is used: arrays indexed by the stage number at run time would be kept in (slow) local
  // memory instead of registers.
  const uint ti = pc.tev;
  vec4 reg0 = tevs[ti].regs[0], reg1 = tevs[ti].regs[1], reg2 = tevs[ti].regs[2], reg3 = tevs[ti].regs[3];
  uvec4 hdr = tevs[ti].hdr;

  // Indirect texture lookups (s, t, u = alpha, blue, green as 0..255), one per indirect stage.
  uvec4 iref = tevs[ti].iref;
  uint num_ind = min(iref.w, 4u);
  ivec3 iind[4] = ivec3[4](ivec3(0), ivec3(0), ivec3(0), ivec3(0));
  for (uint i = 0u; i < num_ind; ++i) {
    uint imap = (iref.z >> (6u * i)) & 7u;
    uint icoord = (iref.z >> (6u * i + 3u)) & 7u;
    uint sc = (i < 2u ? iref.x : iref.y) >> (8u * (i & 1u));
    vec2 uv = coord(icoord) / vec2(float(1u << (sc & 0xFu)), float(1u << ((sc >> 4) & 0xFu)));
    vec4 c = ((hdr.z >> imap) & 1u) != 0u ? sample_map(imap, uv) : vec4(0.0);
    iind[i] = ivec3(to8(c.a), to8(c.b), to8(c.g));
  }
  ivec2 prev_coord = ivec2(0);
  int alphabump = 0;

  vec4 res = reg0;
  uint stages = clamp(hdr.x, 1u, 16u);
  for (uint s = 0u; s < stages; ++s) {
    uint ord = (tevs[ti].order[(s / 2u) >> 2][(s / 2u) & 3u] >> (((s & 1u) != 0u) ? 12u : 0u)) & 0xFFFu;
    uint map = ord & 7u;
    uint tc = (ord >> 3) & 7u;
    uint chan = (ord >> 7) & 7u;
    uint ce = tevs[ti].cenv[s >> 2][s & 3u];
    uint ae = tevs[ti].aenv[s >> 2][s & 3u];

    // Texture coordinate, with indirect offsets in fixed point (1/128 texel of this stage's map).
    uint ic = tevs[ti].icmd[s >> 2][s & 3u];
    vec2 uv_s = coord(tc);
    if (ic != 0u || num_ind != 0u) {
      vec2 dims = vec2(max(map_size(map), ivec2(1))) * 128.0;
      ivec2 fp = ivec2(floor(uv_s * dims));
      uint bt = ic & 3u;
      uint fmt = (ic >> 2) & 3u;
      bool has_ind = bt < num_ind;
      ivec2 trans = ivec2(0);
      if (has_ind && ((ic >> 7) & 3u) != 0u) {
        uint bs = (ic >> 7) & 3u;
        int ashift = fmt == 0u ? 0 : int(6u - fmt);
        alphabump = (iind[bt][bs - 1u] << ashift) & 248;
      }
      uint midx = (ic >> 9) & 3u;
      if (has_ind && midx != 0u) {
        ivec3 crd = iind[bt] >> (fmt == 0u ? 0 : int(2u + fmt));
        int badd = fmt == 0u ? -128 : 1;
        if (((ic >> 4) & 1u) != 0u) crd.x += badd;
        if (((ic >> 5) & 1u) != 0u) crd.y += badd;
        if (((ic >> 6) & 1u) != 0u) crd.z += badd;
        uint base = (midx - 1u) * 3u;
        uint ra = tevs[ti].imtx[base / 4u][base % 4u];
        uint rb = tevs[ti].imtx[(base + 1u) / 4u][(base + 1u) % 4u];
        uint rc = tevs[ti].imtx[(base + 2u) / 4u][(base + 2u) % 4u];
        int scale = int(((ra >> 22) & 3u) | (((rb >> 22) & 3u) << 2) | (((rc >> 22) & 1u) << 4));
        int wsh = 17 - scale;
        uint mid = (ic >> 11) & 3u;
        if (mid == 0u) {
          trans = ivec2(s11(ra) * crd.x + s11(rb) * crd.y + s11(rc) * crd.z,
                        s11(ra >> 11) * crd.x + s11(rb >> 11) * crd.y + s11(rc >> 11) * crd.z) >> 3;
        } else if (mid == 1u) {
          trans = (fp * crd.xx) >> 8;
        } else {
          trans = (fp * crd.yy) >> 8;
        }
        trans = wsh >= 0 ? (trans >> wsh) : (trans << (-wsh));
      }
      uint sw = (ic >> 13) & 7u;
      uint tw = (ic >> 16) & 7u;
      ivec2 wrapped = fp;
      if (sw >= 6u) wrapped.x = 0; else if (sw != 0u) wrapped.x = fp.x & ((256 >> (sw - 1u)) * 128 - 1);
      if (tw >= 6u) wrapped.y = 0; else if (tw != 0u) wrapped.y = fp.y & ((256 >> (tw - 1u)) * 128 - 1);
      ivec2 tcoord = (((ic >> 20) & 1u) != 0u ? prev_coord : ivec2(0)) + wrapped + trans;
      tcoord = (tcoord << 8) >> 8; // s24
      prev_coord = tcoord;
      uv_s = (vec2(tcoord) + 0.5) / dims;
    }

    vec4 t = vec4(1.0);
    if ((ord & 0x40u) != 0u) {
      if (((hdr.z >> map) & 1u) != 0u) {
        t = sample_map(map, uv_s);
      }
      uint sw = (ae >> 2) & 3u;
      uint lo = tevs[ti].ksel[(sw * 2u) >> 2][(sw * 2u) & 3u];
      uint hi = tevs[ti].ksel[(sw * 2u + 1u) >> 2][(sw * 2u + 1u) & 3u];
      t = vec4(t[lo & 3u], t[(lo >> 2) & 3u], t[hi & 3u], t[(hi >> 2) & 3u]);
    }
    vec4 ras = vec4(0.0);
    if (chan <= 1u) {
      uint sw = ae & 3u;
      uint lo = tevs[ti].ksel[(sw * 2u) >> 2][(sw * 2u) & 3u];
      uint hi = tevs[ti].ksel[(sw * 2u + 1u) >> 2][(sw * 2u + 1u) & 3u];
      vec4 rc = chan == 0u ? v_color : v_color1;
      ras = vec4(rc[lo & 3u], rc[(lo >> 2) & 3u], rc[hi & 3u], rc[(hi >> 2) & 3u]);
    } else if (chan == 5u) { // bump alpha (0..248)
      ras = vec4(float(alphabump) / 255.0);
    } else if (chan == 6u) { // normalized bump alpha (0..255)
      ras = vec4(float(alphabump | (alphabump >> 5)) / 255.0);
    }

    // Konst selection: stage 2k at bits 4..13 of KSEL k, stage 2k+1 at bits 14..23.
    uint ks = tevs[ti].ksel[(s / 2u) >> 2][(s / 2u) & 3u] >> (((s & 1u) != 0u) ? 14u : 4u);
    uint kcsel = ks & 0x1Fu;
    uint kasel = (ks >> 5) & 0x1Fu;
    vec4 kc;
    if (kcsel >= 0x0Cu && kcsel <= 0x0Fu) {
      kc = tevs[ti].konst[kcsel - 0x0Cu];
    } else if (kcsel < 8u) {
      kc = vec4(float(8u - kcsel) / 8.0);
    } else if (kcsel >= 0x10u) {
      kc = vec4(tevs[ti].konst[(kcsel - 0x10u) & 3u][(kcsel - 0x10u) >> 2]);
    } else {
      kc = vec4(0.0);
    }
    float ka;
    if (kasel < 8u) {
      ka = float(8u - kasel) / 8.0;
    } else if (kasel >= 0x10u) {
      ka = tevs[ti].konst[(kasel - 0x10u) & 3u][(kasel - 0x10u) >> 2];
    } else {
      ka = 0.0;
    }

    vec3 cin[4];
    for (uint k = 0u; k < 4u; ++k) {
      uint sel = (ce >> (12u - 4u * k)) & 15u;
      vec3 v;
      switch (sel) {
      case 0u: v = reg0.rgb; break;
      case 1u: v = vec3(reg0.a); break;
      case 2u: v = reg1.rgb; break;
      case 3u: v = vec3(reg1.a); break;
      case 4u: v = reg2.rgb; break;
      case 5u: v = vec3(reg2.a); break;
      case 6u: v = reg3.rgb; break;
      case 7u: v = vec3(reg3.a); break;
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
      case 0u: v = reg0.a; break;
      case 1u: v = reg1.a; break;
      case 2u: v = reg2.a; break;
      case 3u: v = reg3.a; break;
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
    if (cdst == 0u) reg0.rgb = r.rgb; else if (cdst == 1u) reg1.rgb = r.rgb; else if (cdst == 2u) reg2.rgb = r.rgb; else reg3.rgb = r.rgb;
    if (adst == 0u) reg0.a = r.a; else if (adst == 1u) reg1.a = r.a; else if (adst == 2u) reg2.a = r.a; else reg3.a = r.a;
    res = r;
  }

  // Alpha test (BP 0xF3): two comparisons against 8-bit references, combined by a logic op.
  uint ac = hdr.y;
  int a8 = to8(res.a);
  bool r0 = compare((ac >> 16) & 7u, a8, int(ac & 0xFFu));
  bool r1 = compare((ac >> 19) & 7u, a8, int((ac >> 8) & 0xFFu));
  uint logic = (ac >> 22) & 3u;
  bool pass = logic == 0u ? (r0 && r1) : (logic == 1u ? (r0 || r1) : (logic == 2u ? (r0 != r1) : (r0 == r1)));
  if (kAlphaTest && !pass) {
    discard;
  }
  res = clamp(res, 0.0, 1.0);
  write_out(apply_fog(res.rgb), res.a);
}
