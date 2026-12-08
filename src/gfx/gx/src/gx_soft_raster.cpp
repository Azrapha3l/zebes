#include "mpt/gx/gx_soft_raster.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace mpt::gx {
namespace {

struct ClipVtx {
  float x, y, z, w;
  float r, g, b, a;
  float u, v;
};

ClipVtx to_clip(const GxVertex& v, const std::array<float, 16>& m) {
  ClipVtx c{};
  const float px = v.pos[0], py = v.pos[1], pz = v.pos[2];
  c.x = m[0] * px + m[4] * py + m[8] * pz + m[12];
  c.y = m[1] * px + m[5] * py + m[9] * pz + m[13];
  c.z = m[2] * px + m[6] * py + m[10] * pz + m[14];
  c.w = m[3] * px + m[7] * py + m[11] * pz + m[15];
  c.r = v.color[0];
  c.g = v.color[1];
  c.b = v.color[2];
  c.a = v.color[3];
  c.u = v.uv[0];
  c.v = v.uv[1];
  return c;
}

ClipVtx lerp(const ClipVtx& a, const ClipVtx& b, float t) {
  return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t,
          a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t,
          a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t};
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

class Raster {
public:
  Raster(std::uint32_t w, std::uint32_t h, const std::array<float, 4>& clear)
      : m_w(w), m_h(h), m_color(static_cast<std::size_t>(w) * h * 3u), m_depth(static_cast<std::size_t>(w) * h, 1.0f) {
    for (std::size_t i = 0; i < static_cast<std::size_t>(w) * h; ++i) {
      m_color[i * 3u + 0u] = clear[0];
      m_color[i * 3u + 1u] = clear[1];
      m_color[i * 3u + 2u] = clear[2];
    }
  }

  void set_texture(const GxTexture* tex) { m_tex = tex; }

  void triangle(const ClipVtx& a, const ClipVtx& b, const ClipVtx& c, const GxDrawBatch& batch) {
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
      fill(poly[0], poly[i], poly[i + 1], batch);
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
    float x, y, z;
    const ClipVtx* v;
  };

  Screen project(const ClipVtx& c) const {
    const float iw = c.w > 1e-6f ? 1.0f / c.w : 1e6f;
    return {(c.x * iw * 0.5f + 0.5f) * static_cast<float>(m_w), (c.y * iw * 0.5f + 0.5f) * static_cast<float>(m_h),
            c.z * iw, &c};
  }

  void fill(const ClipVtx& c0, const ClipVtx& c1, const ClipVtx& c2, const GxDrawBatch& batch) {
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
        if (batch.z_enable) {
          if (!depth_pass(batch.z_func, z, m_depth[idx])) {
            continue;
          }
          if (batch.z_update) {
            m_depth[idx] = z;
          }
        }
        float a = std::clamp(w0 * c0.a + w1 * c1.a + w2 * c2.a, 0.0f, 1.0f);
        float src[3] = {w0 * c0.r + w1 * c1.r + w2 * c2.r, w0 * c0.g + w1 * c1.g + w2 * c2.g,
                        w0 * c0.b + w1 * c1.b + w2 * c2.b};
        if (m_tex != nullptr && m_tex->width != 0u && m_tex->height != 0u) {
          const float u = w0 * c0.u + w1 * c1.u + w2 * c2.u;
          const float v = w0 * c0.v + w1 * c1.v + w2 * c2.v;
          const std::uint32_t tx = wrap_coord(u, m_tex->width, batch.wrap_s);
          const std::uint32_t ty = wrap_coord(v, m_tex->height, batch.wrap_t);
          const std::uint8_t* t = &m_tex->rgba[(static_cast<std::size_t>(ty) * m_tex->width + tx) * 4u];
          for (int k = 0; k < 3; ++k) {
            src[k] *= static_cast<float>(t[k]) / 255.0f;
          }
          a *= static_cast<float>(t[3]) / 255.0f;
        }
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
          case 2: return is_src ? dst[k] : src[k];               // DSTCLR / SRCCLR
          case 3: return 1.0f - (is_src ? dst[k] : src[k]);      // INVDSTCLR / INVSRCCLR
          case 4: return a;
          case 5: return 1.0f - a;
          case 6: return 1.0f;
          default: return 0.0f;
          }
        };
        for (int k = 0; k < 3; ++k) {
          const float fs = factor(batch.blend_src, k, true);
          const float fd = factor(batch.blend_dst, k, false);
          dst[k] = std::clamp(src[k] * fs + dst[k] * fd, 0.0f, 1.0f);
        }
      }
    }
  }

  std::uint32_t m_w, m_h;
  const GxTexture* m_tex = nullptr;
  std::vector<float> m_color;
  std::vector<float> m_depth;
};

} // namespace

GxRasterImage rasterize_snapshot(const GxFrameSnapshot& snap, std::uint32_t width, std::uint32_t height) {
  return rasterize_batches(snap.clear_color, snap.vertices, snap.batches, snap.textures,
                           width != 0u ? width : std::max<std::uint32_t>(snap.width, 1u),
                           height != 0u ? height : std::max<std::uint32_t>(snap.height, 1u));
}

GxRasterImage rasterize_batches(const std::array<float, 4>& clear, const std::vector<GxVertex>& vertices,
                                const std::vector<GxDrawBatch>& batches, const std::vector<GxTexture>& textures,
                                std::uint32_t width, std::uint32_t height) {
  GxRasterImage img;
  img.width = std::max<std::uint32_t>(width, 1u);
  img.height = std::max<std::uint32_t>(height, 1u);
  Raster r(img.width, img.height, clear);
  for (const auto& b : batches) {
    if (b.first_vertex + b.vertex_count > vertices.size()) {
      continue;
    }
    const GxVertex* v = &vertices[b.first_vertex];
    r.set_texture(b.texture >= 0 && static_cast<std::size_t>(b.texture) < textures.size()
                      ? &textures[static_cast<std::size_t>(b.texture)]
                      : nullptr);
    auto clip = [&](std::uint32_t i) { return to_clip(v[i], b.mvp); };
    const std::uint32_t n = b.vertex_count;
    switch (b.primitive) {
    case 0x80u: // QUADS
    case 0x88u: // QUADS_2
      for (std::uint32_t i = 0; i + 3 < n; i += 4) {
        const ClipVtx q0 = clip(i), q1 = clip(i + 1), q2 = clip(i + 2), q3 = clip(i + 3);
        r.triangle(q0, q1, q2, b);
        r.triangle(q0, q2, q3, b);
      }
      break;
    case 0x90u: // TRIANGLES
      for (std::uint32_t i = 0; i + 2 < n; i += 3) {
        r.triangle(clip(i), clip(i + 1), clip(i + 2), b);
      }
      break;
    case 0x98u: // TRIANGLESTRIP
      for (std::uint32_t i = 0; i + 2 < n; ++i) {
        r.triangle(clip(i), clip(i + 1), clip(i + 2), b);
      }
      break;
    case 0xA0u: // TRIANGLEFAN
      for (std::uint32_t i = 1; i + 1 < n; ++i) {
        r.triangle(clip(0), clip(i), clip(i + 1), b);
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
