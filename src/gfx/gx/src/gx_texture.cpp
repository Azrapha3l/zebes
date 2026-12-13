#include "mpt/gx/gx_texture.hpp"

#include <array>

namespace mpt::gx {
namespace {

struct Block {
  std::uint32_t w, h, bits;
};

bool block_info(std::uint32_t format, Block& b) noexcept {
  switch (static_cast<GxTexFormat>(format)) {
  case GxTexFormat::I4:
  case GxTexFormat::C4:
  case GxTexFormat::CMPR:
    b = {8, 8, 4};
    return true;
  case GxTexFormat::I8:
  case GxTexFormat::IA4:
  case GxTexFormat::C8:
    b = {8, 4, 8};
    return true;
  case GxTexFormat::IA8:
  case GxTexFormat::RGB565:
  case GxTexFormat::RGB5A3:
  case GxTexFormat::C14X2:
    b = {4, 4, 16};
    return true;
  case GxTexFormat::RGBA8:
    b = {4, 4, 32};
    return true;
  }
  return false;
}

std::uint16_t be16(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}

std::uint8_t ext4(std::uint32_t v) noexcept {
  return static_cast<std::uint8_t>((v << 4) | v);
}
std::uint8_t ext5(std::uint32_t v) noexcept {
  return static_cast<std::uint8_t>((v << 3) | (v >> 2));
}
std::uint8_t ext6(std::uint32_t v) noexcept {
  return static_cast<std::uint8_t>((v << 2) | (v >> 4));
}
std::uint8_t ext3(std::uint32_t v) noexcept {
  return static_cast<std::uint8_t>((v << 5) | (v << 2) | (v >> 1));
}

using Rgba = std::array<std::uint8_t, 4>;

Rgba rgb565(std::uint16_t v) noexcept {
  return {ext5((v >> 11) & 0x1Fu), ext6((v >> 5) & 0x3Fu), ext5(v & 0x1Fu), 255};
}

Rgba rgb5a3(std::uint16_t v) noexcept {
  if (v & 0x8000u) {
    return {ext5((v >> 10) & 0x1Fu), ext5((v >> 5) & 0x1Fu), ext5(v & 0x1Fu), 255};
  }
  return {ext4((v >> 8) & 0xFu), ext4((v >> 4) & 0xFu), ext4(v & 0xFu), ext3((v >> 12) & 7u)};
}

Rgba tlut_color(const std::uint8_t* tlut, std::uint32_t entries, std::uint32_t fmt, std::uint32_t idx) noexcept {
  if (tlut == nullptr || idx >= entries) {
    return {255, 0, 255, 255};
  }
  const std::uint16_t v = be16(tlut + idx * 2u);
  switch (fmt) {
  case 0: { // IA8: alpha high byte, intensity low byte
    const auto i = static_cast<std::uint8_t>(v & 0xFFu);
    return {i, i, i, static_cast<std::uint8_t>(v >> 8)};
  }
  case 1:
    return rgb565(v);
  default:
    return rgb5a3(v);
  }
}

} // namespace

void gx_decode_tlut(const std::uint8_t* tlut, std::uint32_t tlut_entries, std::uint32_t tlut_format,
                    std::uint32_t count, std::vector<std::uint8_t>& rgba) {
  rgba.resize(static_cast<std::size_t>(count) * 4u);
  for (std::uint32_t i = 0; i < count; ++i) {
    const Rgba c = tlut_color(tlut, tlut_entries, tlut_format, i);
    rgba[i * 4u + 0u] = c[0];
    rgba[i * 4u + 1u] = c[1];
    rgba[i * 4u + 2u] = c[2];
    rgba[i * 4u + 3u] = c[3];
  }
}

std::uint32_t gx_texture_size(std::uint32_t format, std::uint32_t width, std::uint32_t height) noexcept {
  Block b{};
  if (!block_info(format, b) || width == 0u || height == 0u) {
    return 0u;
  }
  const std::uint32_t bw = (width + b.w - 1u) / b.w;
  const std::uint32_t bh = (height + b.h - 1u) / b.h;
  return bw * bh * (b.w * b.h * b.bits / 8u);
}

bool gx_decode_texture(std::uint32_t format, std::uint32_t width, std::uint32_t height, const std::uint8_t* src,
                       const std::uint8_t* tlut, std::uint32_t tlut_entries, std::uint32_t tlut_format,
                       std::vector<std::uint8_t>& rgba) {
  rgba.assign(static_cast<std::size_t>(width) * height * 4u, 0u);
  Block b{};
  if (!block_info(format, b) || src == nullptr) {
    for (std::size_t i = 0; i < rgba.size(); i += 4u) {
      rgba[i + 0u] = 255;
      rgba[i + 2u] = 255;
      rgba[i + 3u] = 255;
    }
    return false;
  }
  auto put = [&](std::uint32_t x, std::uint32_t y, const Rgba& c) {
    if (x < width && y < height) {
      std::uint8_t* d = &rgba[(static_cast<std::size_t>(y) * width + x) * 4u];
      d[0] = c[0];
      d[1] = c[1];
      d[2] = c[2];
      d[3] = c[3];
    }
  };

  const std::uint32_t bw = (width + b.w - 1u) / b.w;
  const std::uint32_t bh = (height + b.h - 1u) / b.h;
  const std::uint32_t block_bytes = b.w * b.h * b.bits / 8u;
  const auto fmt = static_cast<GxTexFormat>(format);
  for (std::uint32_t by = 0; by < bh; ++by) {
    for (std::uint32_t bx = 0; bx < bw; ++bx) {
      const std::uint8_t* blk = src + (static_cast<std::size_t>(by) * bw + bx) * block_bytes;
      const std::uint32_t x0 = bx * b.w, y0 = by * b.h;
      if (fmt == GxTexFormat::CMPR) {
        // Four 4x4 DXT1-style sub-blocks (big-endian RGB565 endpoints, 2-bit indices MSB first).
        for (std::uint32_t sb = 0; sb < 4u; ++sb) {
          const std::uint8_t* s = blk + sb * 8u;
          const std::uint16_t c0 = be16(s), c1 = be16(s + 2);
          Rgba pal[4];
          pal[0] = rgb565(c0);
          pal[1] = rgb565(c1);
          if (c0 > c1) {
            for (int k = 0; k < 3; ++k) {
              pal[2][static_cast<std::size_t>(k)] = static_cast<std::uint8_t>((2 * pal[0][k] + pal[1][k]) / 3);
              pal[3][static_cast<std::size_t>(k)] = static_cast<std::uint8_t>((pal[0][k] + 2 * pal[1][k]) / 3);
            }
            pal[2][3] = 255;
            pal[3][3] = 255;
          } else {
            for (int k = 0; k < 3; ++k) {
              pal[2][static_cast<std::size_t>(k)] = static_cast<std::uint8_t>((pal[0][k] + pal[1][k]) / 2);
            }
            pal[2][3] = 255;
            pal[3] = {0, 0, 0, 0};
          }
          const std::uint32_t sx = x0 + (sb & 1u) * 4u, sy = y0 + (sb >> 1) * 4u;
          for (std::uint32_t y = 0; y < 4u; ++y) {
            const std::uint8_t row = s[4u + y];
            for (std::uint32_t x = 0; x < 4u; ++x) {
              put(sx + x, sy + y, pal[(row >> (6u - x * 2u)) & 3u]);
            }
          }
        }
        continue;
      }
      if (fmt == GxTexFormat::RGBA8) {
        // 32 bytes of AR pairs followed by 32 bytes of GB pairs.
        for (std::uint32_t i = 0; i < 16u; ++i) {
          const std::uint8_t a = blk[i * 2u], r = blk[i * 2u + 1u];
          const std::uint8_t g = blk[32u + i * 2u], bl = blk[32u + i * 2u + 1u];
          put(x0 + (i & 3u), y0 + (i >> 2), {r, g, bl, a});
        }
        continue;
      }
      for (std::uint32_t y = 0; y < b.h; ++y) {
        for (std::uint32_t x = 0; x < b.w; ++x) {
          const std::uint32_t i = y * b.w + x;
          Rgba c{};
          switch (fmt) {
          case GxTexFormat::I4: {
            const std::uint8_t v = ext4((blk[i / 2u] >> ((i & 1u) ? 0u : 4u)) & 0xFu);
            c = {v, v, v, v};
            break;
          }
          case GxTexFormat::I8:
            c = {blk[i], blk[i], blk[i], blk[i]};
            break;
          case GxTexFormat::IA4: {
            const std::uint8_t iv = ext4(blk[i] & 0xFu);
            c = {iv, iv, iv, ext4(blk[i] >> 4)};
            break;
          }
          case GxTexFormat::IA8:
            c = {blk[i * 2u + 1u], blk[i * 2u + 1u], blk[i * 2u + 1u], blk[i * 2u]};
            break;
          case GxTexFormat::RGB565:
            c = rgb565(be16(blk + i * 2u));
            break;
          case GxTexFormat::RGB5A3:
            c = rgb5a3(be16(blk + i * 2u));
            break;
          case GxTexFormat::C4:
            c = tlut_color(tlut, tlut_entries, tlut_format, (blk[i / 2u] >> ((i & 1u) ? 0u : 4u)) & 0xFu);
            break;
          case GxTexFormat::C8:
            c = tlut_color(tlut, tlut_entries, tlut_format, blk[i]);
            break;
          case GxTexFormat::C14X2:
            c = tlut_color(tlut, tlut_entries, tlut_format, be16(blk + i * 2u) & 0x3FFFu);
            break;
          default:
            break;
          }
          put(x0 + x, y0 + y, c);
        }
      }
    }
  }
  return true;
}

bool gx_encode_efb_copy(std::uint32_t copy_format, std::uint32_t width, std::uint32_t height,
                        const std::uint8_t* rgba, std::vector<std::uint8_t>& rows, std::uint32_t& row_bytes,
                        std::uint32_t& block_rows) {
  // Block size and bits per texel of the copy formats (Dolphin: SetBlockDimensions per format).
  std::uint32_t bw = 0, bh = 0, bits = 0;
  switch (copy_format) {
  case 0u: bw = 8; bh = 8; bits = 4; break;                                         // R4 / Z4
  case 1u: case 2u: case 7u: case 8u: case 9u: case 10u: bw = 8; bh = 4; bits = 8; break; // R8, RA4, A8, G8, B8
  case 3u: case 4u: case 5u: case 11u: case 12u: bw = 4; bh = 4; bits = 16; break;  // RA8, RGB565, RGB5A3, RG8, GB8
  case 6u: bw = 4; bh = 4; bits = 32; break;                                        // RGBA8 / Z24X8
  default: return false;
  }
  if (width == 0u || height == 0u || rgba == nullptr) {
    return false;
  }
  const std::uint32_t bx_count = (width + bw - 1u) / bw;
  block_rows = (height + bh - 1u) / bh;
  const std::uint32_t block_bytes = bw * bh * bits / 8u;
  row_bytes = bx_count * block_bytes;
  rows.assign(static_cast<std::size_t>(row_bytes) * block_rows, 0u);
  // Texels past the copy rectangle (a partial last block) repeat the nearest edge texel.
  const auto texel = [&](std::uint32_t x, std::uint32_t y) {
    x = x < width ? x : width - 1u;
    y = y < height ? y : height - 1u;
    return rgba + (static_cast<std::size_t>(y) * width + x) * 4u;
  };
  // Quantizes an 8-bit channel to `n` bits (the copy pass stored the n-bit value scaled to 0..255).
  const auto q = [](std::uint8_t v, std::uint32_t n) {
    const std::uint32_t max = (1u << n) - 1u;
    return (static_cast<std::uint32_t>(v) * max + 127u) / 255u;
  };
  for (std::uint32_t by = 0; by < block_rows; ++by) {
    for (std::uint32_t bx = 0; bx < bx_count; ++bx) {
      std::uint8_t* blk = rows.data() + static_cast<std::size_t>(by) * row_bytes + bx * block_bytes;
      for (std::uint32_t ty = 0; ty < bh; ++ty) {
        for (std::uint32_t tx = 0; tx < bw; ++tx) {
          const std::uint8_t* t = texel(bx * bw + tx, by * bh + ty);
          const std::uint32_t i = ty * bw + tx;
          switch (copy_format) {
          case 0u: // two texels per byte, the first in the high nibble
            blk[i / 2u] = static_cast<std::uint8_t>(blk[i / 2u] | (q(t[0], 4) << ((i & 1u) != 0u ? 0u : 4u)));
            break;
          case 2u: // RA4: alpha in the high nibble
            blk[i] = static_cast<std::uint8_t>((q(t[3], 4) << 4) | q(t[0], 4));
            break;
          case 3u: case 11u: case 12u: // RA8 / RG8 / GB8: [alpha slot, red slot]
            blk[i * 2u] = t[3];
            blk[i * 2u + 1u] = t[0];
            break;
          case 4u: {
            const std::uint32_t v = (q(t[0], 5) << 11) | (q(t[1], 6) << 5) | q(t[2], 5);
            blk[i * 2u] = static_cast<std::uint8_t>(v >> 8);
            blk[i * 2u + 1u] = static_cast<std::uint8_t>(v);
            break;
          }
          case 5u: {
            const std::uint32_t a = q(t[3], 3);
            const std::uint32_t v = a == 7u ? 0x8000u | (q(t[0], 5) << 10) | (q(t[1], 5) << 5) | q(t[2], 5)
                                            : (a << 12) | (q(t[0], 4) << 8) | (q(t[1], 4) << 4) | q(t[2], 4);
            blk[i * 2u] = static_cast<std::uint8_t>(v >> 8);
            blk[i * 2u + 1u] = static_cast<std::uint8_t>(v);
            break;
          }
          case 6u: // AR pairs in the first 32 bytes, GB pairs in the next 32
            blk[i * 2u] = t[3];
            blk[i * 2u + 1u] = t[0];
            blk[32u + i * 2u] = t[1];
            blk[32u + i * 2u + 1u] = t[2];
            break;
          default: // 8-bit single channel (R8, A8, G8, B8; Z8, Z8M, Z8L for depth copies)
            blk[i] = t[0];
            break;
          }
        }
      }
    }
  }
  return true;
}

} // namespace mpt::gx
