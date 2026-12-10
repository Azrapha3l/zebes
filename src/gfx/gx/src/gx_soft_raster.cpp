#include "mpt/gx/gx_soft_raster.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace mpt::gx {
namespace {

using Vec4 = std::array<float, 4>;

struct ClipVtx {
  float x, y, z, w;
  Vec4 color;
  Vec4 color1;
  GxTexCoords tc;
};

ClipVtx to_clip(const GxVertex& v, const GxTexCoords* tc, const std::array<float, 16>& m) {
  ClipVtx c{};
  const float px = v.pos[0], py = v.pos[1], pz = v.pos[2];
  c.x = m[0] * px + m[4] * py + m[8] * pz + m[12];
  c.y = m[1] * px + m[5] * py + m[9] * pz + m[13];
  c.z = m[2] * px + m[6] * py + m[10] * pz + m[14];
  c.w = m[3] * px + m[7] * py + m[11] * pz + m[15];
  c.color = {v.color[0], v.color[1], v.color[2], v.color[3]};
  c.color1 = {v.color1[0], v.color1[1], v.color1[2], v.color1[3]};
  if (tc != nullptr) {
    c.tc = *tc;
  } else {
    c.tc[0] = v.uv[0];
    c.tc[1] = v.uv[1];
  }
  return c;
}

ClipVtx lerp(const ClipVtx& a, const ClipVtx& b, float t) {
  ClipVtx r{};
  r.x = a.x + (b.x - a.x) * t;
  r.y = a.y + (b.y - a.y) * t;
  r.z = a.z + (b.z - a.z) * t;
  r.w = a.w + (b.w - a.w) * t;
  for (int k = 0; k < 4; ++k) {
    r.color[k] = a.color[k] + (b.color[k] - a.color[k]) * t;
    r.color1[k] = a.color1[k] + (b.color1[k] - a.color1[k]) * t;
  }
  for (std::size_t k = 0; k < r.tc.size(); ++k) {
    r.tc[k] = a.tc[k] + (b.tc[k] - a.tc[k]) * t;
  }
  return r;
}

bool depth_pass(std::uint8_t func, float z, float stored) {
  switch (func) {
  case 0:
    return false;
  case 1:
    return z < stored;
  case 2:
    return z == stored;
  case 3:
    return z <= stored;
  case 4:
    return z > stored;
  case 5:
    return z != stored;
  case 6:
    return z >= stored;
  default:
    return true;
  }
}

// GX compare function (alpha test): 0 NEVER, 1 LESS, 2 EQUAL, 3 LEQUAL, 4 GREATER, 5 NEQUAL,
// 6 GEQUAL, 7 ALWAYS.
bool compare(std::uint32_t func, std::int32_t a, std::int32_t ref) {
  switch (func & 7u) {
  case 0:
    return false;
  case 1:
    return a < ref;
  case 2:
    return a == ref;
  case 3:
    return a <= ref;
  case 4:
    return a > ref;
  case 5:
    return a != ref;
  case 6:
    return a >= ref;
  default:
    return true;
  }
}

std::uint32_t wrap_coord(float c, std::uint32_t size, std::uint8_t mode) {
  const float fs = static_cast<float>(size);
  float t = std::floor(c * fs);
  if (!std::isfinite(t)) {
    return 0u;
  }
  t = std::clamp(t, -1.0e7f, 1.0e7f);
  auto i = static_cast<std::int64_t>(t);
  const auto n = static_cast<std::int64_t>(size);
  if (mode == 1u) { // repeat
    i %= n;
    if (i < 0) i += n;
  } else if (mode == 2u) { // mirror
    std::int64_t m = i % (2 * n);
    if (m < 0) m += 2 * n;
    i = m < n ? m : 2 * n - 1 - m;
  } else {
    i = std::clamp<std::int64_t>(i, 0, n - 1);
  }
  return static_cast<std::uint32_t>(i);
}

Vec4 sample(const GxTexture& tex, float u, float v, std::uint8_t wrap_s, std::uint8_t wrap_t) {
  // RGBA8 only (BCn replacements from texture packs draw untextured in the CPU reference).
  const std::uint32_t w = tex.data_width();
  const std::uint32_t h = tex.data_height();
  if (w == 0u || h == 0u || tex.pixel_format != 0u || tex.rgba_size() < static_cast<std::size_t>(w) * h * 4u) {
    return {1.0f, 1.0f, 1.0f, 1.0f};
  }
  const std::uint32_t tx = wrap_coord(u, w, wrap_s);
  const std::uint32_t ty = wrap_coord(v, h, wrap_t);
  const std::uint8_t* t = tex.rgba() + (static_cast<std::size_t>(ty) * tex.data_width() + tx) * 4u;
  return {t[0] / 255.0f, t[1] / 255.0f, t[2] / 255.0f, t[3] / 255.0f};
}

float clamp01(float v) {
  return std::clamp(v, 0.0f, 1.0f);
}

std::int32_t to8(float v) {
  return static_cast<std::int32_t>(std::lround(clamp01(v) * 255.0f));
}

// Swap table `t` (KSEL pairs 2t / 2t+1): which input component feeds R, G, B and A.
Vec4 swizzle(const GxTevState& st, std::uint32_t t, const Vec4& in) {
  const std::uint32_t lo = st.ksel[t * 2u];
  const std::uint32_t hi = st.ksel[t * 2u + 1u];
  return {in[lo & 3u], in[(lo >> 2) & 3u], in[hi & 3u], in[(hi >> 2) & 3u]};
}

// Evaluates all TEV stages for one pixel; returns the final color (output of the last stage).
Vec4 run_tev(const GxTevState& st, const std::vector<GxTexture>& textures, const Vec4& ras_color,
             const Vec4& ras_color1, const GxTexCoords& tc) {
  std::array<Vec4, 4> reg = st.regs; // PREV, C0, C1, C2
  Vec4 out = reg[0];
  const std::uint32_t stages = std::clamp<std::uint32_t>(st.num_stages, 1u, 16u);
  for (std::uint32_t s = 0; s < stages; ++s) {
    const std::uint32_t order = (st.order[s / 2u] >> ((s & 1u) ? 12u : 0u)) & 0xFFFu;
    const std::uint32_t map = order & 7u;
    const std::uint32_t coord = (order >> 3) & 7u;
    const std::uint32_t chan = (order >> 7) & 7u;
    const std::uint32_t cenv = st.color_env[s];
    const std::uint32_t aenv = st.alpha_env[s];

    Vec4 tex{1.0f, 1.0f, 1.0f, 1.0f};
    if ((order & 0x40u) != 0u) {
      const std::int32_t ti = st.texture[map];
      if (ti >= 0 && static_cast<std::size_t>(ti) < textures.size()) {
        tex = sample(textures[static_cast<std::size_t>(ti)], tc[coord * 2u], tc[coord * 2u + 1u], st.wrap_s[map],
                     st.wrap_t[map]);
      }
      tex = swizzle(st, (aenv >> 2) & 3u, tex);
    }
    Vec4 ras{0.0f, 0.0f, 0.0f, 0.0f};
    if (chan <= 1u) { // COLOR0A0 / COLOR1A1
      ras = swizzle(st, aenv & 3u, chan == 0u ? ras_color : ras_color1);
    }

    // Konst selection (KSEL register s/2: stage 2k at bits 4..13, stage 2k+1 at bits 14..23).
    const std::uint32_t ks = st.ksel[s / 2u] >> ((s & 1u) ? 14u : 4u);
    const std::uint32_t kcsel = ks & 0x1Fu;
    const std::uint32_t kasel = (ks >> 5) & 0x1Fu;
    auto konst_value = [&](std::uint32_t sel) -> float {
      if (sel < 8u) {
        return static_cast<float>(8u - sel) / 8.0f;
      }
      if (sel >= 0x10u) {
        return st.konst[(sel - 0x10u) & 3u][(sel - 0x10u) >> 2];
      }
      return 0.0f;
    };
    Vec4 kc{};
    if (kcsel >= 0x0Cu && kcsel <= 0x0Fu) {
      kc = st.konst[kcsel - 0x0Cu];
    } else {
      const float k = konst_value(kcsel);
      kc = {k, k, k, k};
    }
    const float ka = konst_value(kasel);

    auto color_in = [&](std::uint32_t sel) -> std::array<float, 3> {
      switch (sel & 15u) {
      case 0: return {reg[0][0], reg[0][1], reg[0][2]};
      case 1: return {reg[0][3], reg[0][3], reg[0][3]};
      case 2: return {reg[1][0], reg[1][1], reg[1][2]};
      case 3: return {reg[1][3], reg[1][3], reg[1][3]};
      case 4: return {reg[2][0], reg[2][1], reg[2][2]};
      case 5: return {reg[2][3], reg[2][3], reg[2][3]};
      case 6: return {reg[3][0], reg[3][1], reg[3][2]};
      case 7: return {reg[3][3], reg[3][3], reg[3][3]};
      case 8: return {tex[0], tex[1], tex[2]};
      case 9: return {tex[3], tex[3], tex[3]};
      case 10: return {ras[0], ras[1], ras[2]};
      case 11: return {ras[3], ras[3], ras[3]};
      case 12: return {1.0f, 1.0f, 1.0f};
      case 13: return {0.5f, 0.5f, 0.5f};
      case 14: return {kc[0], kc[1], kc[2]};
      default: return {0.0f, 0.0f, 0.0f};
      }
    };
    auto alpha_in = [&](std::uint32_t sel) -> float {
      switch (sel & 7u) {
      case 0: return reg[0][3];
      case 1: return reg[1][3];
      case 2: return reg[2][3];
      case 3: return reg[3][3];
      case 4: return tex[3];
      case 5: return ras[3];
      case 6: return ka;
      default: return 0.0f;
      }
    };
    auto finish = [](float v, std::uint32_t env) {
      return ((env >> 19) & 1u) != 0u ? clamp01(v) : std::clamp(v, -1024.0f / 255.0f, 1023.0f / 255.0f);
    };
    auto combine = [](float a, float b, float c, float d, std::uint32_t env) {
      const float bias_tab[3] = {0.0f, 0.5f, -0.5f};
      const float scale_tab[4] = {1.0f, 2.0f, 4.0f, 0.5f};
      const float l = (1.0f - c) * a + c * b;
      const float v = d + (((env >> 18) & 1u) != 0u ? -l : l) + bias_tab[(env >> 16) & 3u];
      return v * scale_tab[(env >> 20) & 3u];
    };
    // Compare modes (bias == 3): d + (a OP b ? c : 0), OP from (scale << 1 | op).
    auto packed = [](const std::array<float, 3>& v, std::uint32_t n) {
      std::int32_t r = 0;
      for (std::uint32_t k = 0; k < n; ++k) {
        r |= to8(v[k]) << (8u * k);
      }
      return r;
    };

    const auto ca = color_in((cenv >> 12) & 15u), cb = color_in((cenv >> 8) & 15u);
    const auto cc = color_in((cenv >> 4) & 15u), cd = color_in(cenv & 15u);
    Vec4 res{};
    if (((cenv >> 16) & 3u) == 3u) {
      const std::uint32_t mode = (((cenv >> 20) & 3u) << 1) | ((cenv >> 18) & 1u);
      const std::uint32_t width = mode < 2u ? 1u : (mode < 4u ? 2u : 3u);
      const bool eq = (mode & 1u) != 0u;
      for (int k = 0; k < 3; ++k) {
        bool hit;
        if (mode >= 6u) {
          hit = eq ? to8(ca[k]) == to8(cb[k]) : to8(ca[k]) > to8(cb[k]);
        } else {
          const std::int32_t pa = packed(ca, width), pb = packed(cb, width);
          hit = eq ? pa == pb : pa > pb;
        }
        res[k] = finish(cd[k] + (hit ? cc[k] : 0.0f), cenv);
      }
    } else {
      for (int k = 0; k < 3; ++k) {
        res[k] = finish(combine(clamp01(ca[k]), clamp01(cb[k]), clamp01(cc[k]), cd[k], cenv), cenv);
      }
    }
    const float aa = alpha_in((aenv >> 13) & 7u), ab = alpha_in((aenv >> 10) & 7u);
    const float ac = alpha_in((aenv >> 7) & 7u), ad = alpha_in((aenv >> 4) & 7u);
    if (((aenv >> 16) & 3u) == 3u) {
      const std::uint32_t mode = (((aenv >> 20) & 3u) << 1) | ((aenv >> 18) & 1u);
      const bool eq = (mode & 1u) != 0u;
      bool hit;
      if (mode >= 6u) {
        hit = eq ? to8(aa) == to8(ab) : to8(aa) > to8(ab);
      } else {
        const std::uint32_t width = mode < 2u ? 1u : (mode < 4u ? 2u : 3u);
        const std::int32_t pa = packed(ca, width), pb = packed(cb, width);
        hit = eq ? pa == pb : pa > pb;
      }
      res[3] = finish(ad + (hit ? ac : 0.0f), aenv);
    } else {
      res[3] = finish(combine(clamp01(aa), clamp01(ab), clamp01(ac), ad, aenv), aenv);
    }
    const std::uint32_t cdst = (cenv >> 22) & 3u;
    const std::uint32_t adst = (aenv >> 22) & 3u;
    reg[cdst][0] = res[0];
    reg[cdst][1] = res[1];
    reg[cdst][2] = res[2];
    reg[adst][3] = res[3];
    out = res;
  }
  return out;
}

bool alpha_test(std::uint32_t ac, float alpha) {
  const std::int32_t a = to8(alpha);
  const bool r0 = compare((ac >> 16) & 7u, a, static_cast<std::int32_t>(ac & 0xFFu));
  const bool r1 = compare((ac >> 19) & 7u, a, static_cast<std::int32_t>((ac >> 8) & 0xFFu));
  switch ((ac >> 22) & 3u) {
  case 0: return r0 && r1;
  case 1: return r0 || r1;
  case 2: return r0 != r1;
  default: return r0 == r1;
  }
}

class Raster {
public:
  Raster(std::uint32_t w, std::uint32_t h, const std::array<float, 4>& clear,
         const std::vector<GxTexture>& textures)
      : m_w(w), m_h(h), m_textures(textures), m_color(static_cast<std::size_t>(w) * h * 3u),
        m_depth(static_cast<std::size_t>(w) * h, 1.0f) {
    for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i) {
      m_color[i * 3u + 0u] = clear[0];
      m_color[i * 3u + 1u] = clear[1];
      m_color[i * 3u + 2u] = clear[2];
    }
  }

  void set_state(const GxDrawBatch& batch, const GxTevState* tev) {
    m_batch = &batch;
    m_tev = tev;
    m_tex = batch.texture >= 0 && static_cast<std::size_t>(batch.texture) < m_textures.size()
                ? &m_textures[static_cast<std::size_t>(batch.texture)]
                : nullptr;
  }

  void triangle(const ClipVtx& a, const ClipVtx& b, const ClipVtx& c) {
    // Clip against the near plane (z >= 0) and w > 0.
    ClipVtx in[3] = {a, b, c};
    ClipVtx poly[8];
    int n = 0;
    for (int i = 0; i < 3; ++i) {
      const ClipVtx& cur = in[i];
      const ClipVtx& nxt = in[(i + 1) % 3];
      const float dc = std::min(cur.z, cur.w - 1e-6f);
      const float dn = std::min(nxt.z, nxt.w - 1e-6f);
      if (dc >= 0.0f) {
        poly[n++] = cur;
      }
      if ((dc >= 0.0f) != (dn >= 0.0f)) {
        const float t = cur.z / (cur.z - nxt.z);
        poly[n++] = lerp(cur, nxt, std::clamp(t, 0.0f, 1.0f));
      }
    }
    for (int i = 1; i + 1 < n; ++i) {
      fill(poly[0], poly[i], poly[i + 1]);
    }
  }

  std::vector<std::uint8_t> rgb8() const {
    std::vector<std::uint8_t> out(m_color.size());
    for (std::size_t i = 0; i < m_color.size(); ++i) {
      out[i] = static_cast<std::uint8_t>(std::lround(std::clamp(m_color[i], 0.0f, 1.0f) * 255.0f));
    }
    return out;
  }

private:
  struct Screen {
    float x, y, z, iw;
  };

  Screen project(const ClipVtx& c) const {
    const float iw = c.w > 1e-6f ? 1.0f / c.w : 1e6f;
    return {(c.x * iw * 0.5f + 0.5f) * static_cast<float>(m_w), (c.y * iw * 0.5f + 0.5f) * static_cast<float>(m_h),
            c.z * iw, iw};
  }

  void fill(const ClipVtx& c0, const ClipVtx& c1, const ClipVtx& c2) {
    const GxDrawBatch& batch = *m_batch;
    const Screen s0 = project(c0), s1 = project(c1), s2 = project(c2);
    const float area = (s1.x - s0.x) * (s2.y - s0.y) - (s2.x - s0.x) * (s1.y - s0.y);
    if (!(std::fabs(area) > 1e-8f) || !std::isfinite(area)) {
      return;
    }
    const float fw = static_cast<float>(m_w), fh = static_cast<float>(m_h);
    const int x0 = static_cast<int>(std::floor(std::clamp(std::min({s0.x, s1.x, s2.x}), 0.0f, fw)));
    const int x1 = static_cast<int>(std::ceil(std::clamp(std::max({s0.x, s1.x, s2.x}), 0.0f, fw)));
    const int y0 = static_cast<int>(std::floor(std::clamp(std::min({s0.y, s1.y, s2.y}), 0.0f, fh)));
    const int y1 = static_cast<int>(std::ceil(std::clamp(std::max({s0.y, s1.y, s2.y}), 0.0f, fh)));
    const float inv_area = 1.0f / area;
    // Texcoords used by the TEV stages (all eight when unknown).
    std::uint32_t coord_mask = 1u;
    if (m_tev != nullptr) {
      coord_mask = 0u;
      for (std::uint32_t s = 0; s < std::min<std::uint32_t>(m_tev->num_stages, 16u); ++s) {
        coord_mask |= 1u << ((m_tev->order[s / 2u] >> ((s & 1u) ? 15u : 3u)) & 7u);
      }
    }
    for (int y = y0; y < y1; ++y) {
      const float py = static_cast<float>(y) + 0.5f;
      for (int x = x0; x < x1; ++x) {
        const float px = static_cast<float>(x) + 0.5f;
        const float w0 = ((s1.x - px) * (s2.y - py) - (s2.x - px) * (s1.y - py)) * inv_area;
        const float w1 = ((s2.x - px) * (s0.y - py) - (s0.x - px) * (s2.y - py)) * inv_area;
        const float w2 = 1.0f - w0 - w1;
        if (w0 < 0.0f || w1 < 0.0f || w2 < 0.0f) {
          continue;
        }
        const std::size_t idx = static_cast<std::size_t>(y) * m_w + static_cast<std::size_t>(x);
        const float z = w0 * s0.z + w1 * s1.z + w2 * s2.z;
        if (batch.z_enable && !depth_pass(batch.z_func, z, m_depth[idx])) {
          continue;
        }
        // Perspective-correct attribute weights.
        float p0 = w0 * s0.iw, p1 = w1 * s1.iw, p2 = w2 * s2.iw;
        const float psum = p0 + p1 + p2;
        if (psum > 0.0f && std::isfinite(psum)) {
          p0 /= psum;
          p1 /= psum;
          p2 /= psum;
        } else {
          p0 = w0;
          p1 = w1;
          p2 = w2;
        }
        Vec4 ras{};
        Vec4 ras1{};
        for (int k = 0; k < 4; ++k) {
          ras[k] = clamp01(p0 * c0.color[k] + p1 * c1.color[k] + p2 * c2.color[k]);
          ras1[k] = clamp01(p0 * c0.color1[k] + p1 * c1.color1[k] + p2 * c2.color1[k]);
        }
        GxTexCoords tc{};
        for (std::uint32_t g = 0; g < 8u; ++g) {
          if ((coord_mask >> g) & 1u) {
            tc[g * 2u] = p0 * c0.tc[g * 2u] + p1 * c1.tc[g * 2u] + p2 * c2.tc[g * 2u];
            tc[g * 2u + 1u] = p0 * c0.tc[g * 2u + 1u] + p1 * c1.tc[g * 2u + 1u] + p2 * c2.tc[g * 2u + 1u];
          }
        }

        Vec4 src;
        if (m_tev != nullptr) {
          src = run_tev(*m_tev, m_textures, ras, ras1, tc);
          if (!alpha_test(m_tev->alpha_compare, src[3])) {
            continue;
          }
          for (float& v : src) {
            v = clamp01(v);
          }
        } else {
          src = ras;
          if (m_tex != nullptr) {
            const Vec4 t = sample(*m_tex, tc[0], tc[1], batch.wrap_s, batch.wrap_t);
            for (int k = 0; k < 4; ++k) {
              src[k] *= t[k];
            }
          }
        }
        if (batch.z_enable && batch.z_update) {
          m_depth[idx] = z;
        }
        if (const float fog = gx_fog_amount(batch, z); fog > 0.0f) {
          const std::uint32_t fc = batch.fog[4];
          const float fcol[3] = {static_cast<float>((fc >> 16) & 0xFFu) / 255.0f,
                                 static_cast<float>((fc >> 8) & 0xFFu) / 255.0f, static_cast<float>(fc & 0xFFu) / 255.0f};
          for (int k = 0; k < 3; ++k) {
            src[k] = src[k] * (1.0f - fog) + fcol[k] * fog;
          }
        }
        const float a = src[3];
        float* dst = &m_color[idx * 3u];
        if (!batch.blend) {
          dst[0] = src[0];
          dst[1] = src[1];
          dst[2] = src[2];
          continue;
        }
        // Destination alpha is not tracked (treated as 1).
        auto factor = [&](std::uint8_t f, int k, bool is_src) -> float {
          switch (f) {
          case 0: return 0.0f;
          case 1: return 1.0f;
          case 2: return is_src ? dst[k] : src[k];          // DSTCLR / SRCCLR
          case 3: return 1.0f - (is_src ? dst[k] : src[k]); // INVDSTCLR / INVSRCCLR
          case 4: return a;
          case 5: return 1.0f - a;
          case 6: return 1.0f;
          default: return 0.0f;
          }
        };
        float out[3];
        for (int k = 0; k < 3; ++k) {
          out[k] = std::clamp(src[k] * factor(batch.blend_src, k, true) + dst[k] * factor(batch.blend_dst, k, false),
                              0.0f, 1.0f);
        }
        dst[0] = out[0];
        dst[1] = out[1];
        dst[2] = out[2];
      }
    }
  }

  std::uint32_t m_w, m_h;
  const std::vector<GxTexture>& m_textures;
  const GxDrawBatch* m_batch = nullptr;
  const GxTevState* m_tev = nullptr;
  const GxTexture* m_tex = nullptr;
  std::vector<float> m_color;
  std::vector<float> m_depth;
};

} // namespace

void gx_remap_to_rect(std::vector<GxDrawBatch>& batches, float left, float top, float width, float height) {
  const float ax = GxFifoProcessor::kEfbWidth / width;
  const float bx = (GxFifoProcessor::kEfbWidth - 2.0f * left) / width - 1.0f;
  const float ay = GxFifoProcessor::kEfbHeight / height;
  const float by = (GxFifoProcessor::kEfbHeight - 2.0f * top) / height - 1.0f;
  for (auto& b : batches) {
    for (int c = 0; c < 4; ++c) {
      float* col = &b.mvp[static_cast<std::size_t>(c * 4)];
      col[0] = ax * col[0] + bx * col[3];
      col[1] = ay * col[1] + by * col[3];
    }
  }
}

GxRasterImage rasterize_snapshot(const GxFrameSnapshot& snap, std::uint32_t width, std::uint32_t height) {
  if (snap.efb_space) {
    // Only what is left in the EFB after the last clearing copy, mapped onto the XFB rectangle.
    const std::size_t first = std::min<std::size_t>(snap.present_first_batch, snap.batches.size());
    std::vector<GxDrawBatch> batches(snap.batches.begin() + static_cast<std::ptrdiff_t>(first), snap.batches.end());
    gx_remap_to_rect(batches, snap.xfb_rect[0], snap.xfb_rect[1], std::max(snap.xfb_rect[2], 1.0f),
                     std::max(snap.xfb_rect[3], 1.0f));
    return rasterize_batches(snap.clear_color, snap.vertices, batches, snap.textures,
                             width != 0u ? width : std::max<std::uint32_t>(snap.width, 1u),
                             height != 0u ? height : std::max<std::uint32_t>(snap.height, 1u), &snap.tev_states,
                             &snap.texcoords);
  }
  return rasterize_batches(snap.clear_color, snap.vertices, snap.batches, snap.textures,
                           width != 0u ? width : std::max<std::uint32_t>(snap.width, 1u),
                           height != 0u ? height : std::max<std::uint32_t>(snap.height, 1u), &snap.tev_states,
                           &snap.texcoords);
}

GxRasterImage rasterize_batches(const std::array<float, 4>& clear, const std::vector<GxVertex>& vertices,
                                const std::vector<GxDrawBatch>& batches, const std::vector<GxTexture>& textures,
                                std::uint32_t width, std::uint32_t height,
                                const std::vector<GxTevState>* tev_states,
                                const std::vector<GxTexCoords>* texcoords) {
  GxRasterImage img;
  img.width = std::max<std::uint32_t>(width, 1u);
  img.height = std::max<std::uint32_t>(height, 1u);
  Raster r(img.width, img.height, clear, textures);
  const bool have_tc = texcoords != nullptr && texcoords->size() == vertices.size();
  for (const auto& b : batches) {
    if (b.first_vertex + b.vertex_count > vertices.size()) {
      continue;
    }
    const GxVertex* v = &vertices[b.first_vertex];
    const GxTexCoords* tcs = have_tc ? &(*texcoords)[b.first_vertex] : nullptr;
    const GxTevState* tev = tev_states != nullptr && have_tc && b.tev >= 0 &&
                                    static_cast<std::size_t>(b.tev) < tev_states->size()
                                ? &(*tev_states)[static_cast<std::size_t>(b.tev)]
                                : nullptr;
    r.set_state(b, tev);
    auto clip = [&](std::uint32_t i) { return to_clip(v[i], tcs != nullptr ? &tcs[i] : nullptr, b.mvp); };
    const std::uint32_t n = b.vertex_count;
    switch (b.primitive) {
    case 0x80u: // QUADS
    case 0x88u: // QUADS_2
      for (std::uint32_t i = 0; i + 3 < n; i += 4) {
        const ClipVtx q0 = clip(i), q1 = clip(i + 1), q2 = clip(i + 2), q3 = clip(i + 3);
        r.triangle(q0, q1, q2);
        r.triangle(q0, q2, q3);
      }
      break;
    case 0x90u: // TRIANGLES
      for (std::uint32_t i = 0; i + 2 < n; i += 3) {
        r.triangle(clip(i), clip(i + 1), clip(i + 2));
      }
      break;
    case 0x98u: // TRIANGLESTRIP
      for (std::uint32_t i = 0; i + 2 < n; ++i) {
        r.triangle(clip(i), clip(i + 1), clip(i + 2));
      }
      break;
    case 0xA0u: // TRIANGLEFAN
      for (std::uint32_t i = 1; i + 1 < n; ++i) {
        r.triangle(clip(0), clip(i), clip(i + 1));
      }
      break;
    default: // lines / points are not rasterized
      break;
    }
  }
  img.rgb = r.rgb8();
  return img;
}

bool write_ppm(const std::string& path, const GxRasterImage& image) {
  std::FILE* f = std::fopen(path.c_str(), "wb");
  if (f == nullptr) {
    return false;
  }
  std::fprintf(f, "P6\n%u %u\n255\n", image.width, image.height);
  const bool ok = std::fwrite(image.rgb.data(), 1, image.rgb.size(), f) == image.rgb.size();
  return std::fclose(f) == 0 && ok;
}

} // namespace mpt::gx
