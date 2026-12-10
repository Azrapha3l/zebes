// DDS reading for texture packs: BC1/BC2/BC3/BC7 (legacy FourCC or DX10 header) and uncompressed
// 32-bit RGBA/BGRA, with the file's mip levels. Metroid Prime Trilogy packs ship as DDS (BC7).

#include "mpt/texpack/texture_pack.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>

namespace mpt::texpack {

namespace {

std::uint32_t rd32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

constexpr std::uint32_t fourcc(char a, char b, char c, char d) {
  return static_cast<std::uint32_t>(a) | (static_cast<std::uint32_t>(b) << 8) | (static_cast<std::uint32_t>(c) << 16) |
         (static_cast<std::uint32_t>(d) << 24);
}

} // namespace

std::size_t pixel_level_size(PixelFormat format, std::uint32_t width, std::uint32_t height) noexcept {
  const std::size_t bw = (width + 3u) / 4u;
  const std::size_t bh = (height + 3u) / 4u;
  switch (format) {
  case PixelFormat::Bc1: return bw * bh * 8u;
  case PixelFormat::Bc2:
  case PixelFormat::Bc3:
  case PixelFormat::Bc7: return bw * bh * 16u;
  case PixelFormat::Rgba8:
  default: return static_cast<std::size_t>(width) * height * 4u;
  }
}

bool load_dds(const std::filesystem::path& path, ReplacementImage& img) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    return false;
  }
  std::vector<std::uint8_t> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (d.size() < 128u || std::memcmp(d.data(), "DDS ", 4) != 0 || rd32(&d[4]) != 124u) {
    return false;
  }
  const std::uint32_t flags = rd32(&d[8]);
  const std::uint32_t height = rd32(&d[12]);
  const std::uint32_t width = rd32(&d[16]);
  const std::uint32_t mips = (flags & 0x20000u) != 0u ? std::max(rd32(&d[28]), 1u) : 1u;
  const std::uint32_t pf_flags = rd32(&d[80]);
  const std::uint32_t cc = rd32(&d[84]);
  const std::uint32_t bits = rd32(&d[88]);
  const std::uint32_t rmask = rd32(&d[92]);
  std::size_t data = 128u;
  bool bgra = false;
  PixelFormat fmt;
  if ((pf_flags & 0x4u) != 0u) { // DDPF_FOURCC
    if (cc == fourcc('D', 'X', 'T', '1')) {
      fmt = PixelFormat::Bc1;
    } else if (cc == fourcc('D', 'X', 'T', '2') || cc == fourcc('D', 'X', 'T', '3')) {
      fmt = PixelFormat::Bc2;
    } else if (cc == fourcc('D', 'X', 'T', '4') || cc == fourcc('D', 'X', 'T', '5')) {
      fmt = PixelFormat::Bc3;
    } else if (cc == fourcc('D', 'X', '1', '0') && d.size() >= 148u) {
      const std::uint32_t dxgi = rd32(&d[128]);
      data = 148u;
      if (dxgi == 70u || dxgi == 71u || dxgi == 72u) {
        fmt = PixelFormat::Bc1;
      } else if (dxgi == 73u || dxgi == 74u || dxgi == 75u) {
        fmt = PixelFormat::Bc2;
      } else if (dxgi == 76u || dxgi == 77u || dxgi == 78u) {
        fmt = PixelFormat::Bc3;
      } else if (dxgi == 97u || dxgi == 98u || dxgi == 99u) {
        fmt = PixelFormat::Bc7;
      } else if (dxgi == 28u || dxgi == 29u) {
        fmt = PixelFormat::Rgba8;
      } else if (dxgi == 87u || dxgi == 91u) {
        fmt = PixelFormat::Rgba8;
        bgra = true;
      } else {
        return false;
      }
    } else {
      return false;
    }
  } else if ((pf_flags & 0x40u) != 0u && bits == 32u) { // DDPF_RGB, 32 bpp
    fmt = PixelFormat::Rgba8;
    bgra = rmask == 0x00FF0000u;
  } else {
    return false;
  }
  if (width == 0u || height == 0u || width > 16384u || height > 16384u) {
    return false;
  }
  img.width = width;
  img.height = height;
  img.format = fmt;
  img.levels = 0u;
  img.rgba.clear();
  std::size_t off = data;
  for (std::uint32_t l = 0; l < mips; ++l) {
    const std::uint32_t lw = std::max(width >> l, 1u);
    const std::uint32_t lh = std::max(height >> l, 1u);
    const std::size_t n = pixel_level_size(fmt, lw, lh);
    if (off + n > d.size()) {
      break;
    }
    img.rgba.insert(img.rgba.end(), d.begin() + static_cast<std::ptrdiff_t>(off),
                    d.begin() + static_cast<std::ptrdiff_t>(off + n));
    off += n;
    ++img.levels;
    if (lw == 1u && lh == 1u) {
      break;
    }
  }
  if (img.levels == 0u) {
    return false;
  }
  if (bgra) {
    for (std::size_t i = 0; i + 3u < img.rgba.size(); i += 4u) {
      std::swap(img.rgba[i], img.rgba[i + 2u]);
    }
  }
  return true;
}

} // namespace mpt::texpack
