#pragma once

#include <cstdint>
#include <vector>

namespace mpt::gx {

// GX texture formats (TX_SETIMAGE0 bits 20..23).
enum class GxTexFormat : std::uint32_t {
  I4 = 0,
  I8 = 1,
  IA4 = 2,
  IA8 = 3,
  RGB565 = 4,
  RGB5A3 = 5,
  RGBA8 = 6,
  C4 = 8,
  C8 = 9,
  C14X2 = 10,
  CMPR = 14,
};

// Bytes of a tiled GX texture of the given size (rounded up to whole blocks); 0 for unknown formats.
std::uint32_t gx_texture_size(std::uint32_t format, std::uint32_t width, std::uint32_t height) noexcept;

// Decodes a tiled big-endian GX texture into RGBA8 (row-major, width*height*4). Palette formats
// read big-endian 16-bit entries from `tlut` in TLUT format `tlut_format` (0 IA8, 1 RGB565,
// 2 RGB5A3). Returns false for unsupported formats (the output is then filled opaque magenta).
bool gx_decode_texture(std::uint32_t format, std::uint32_t width, std::uint32_t height, const std::uint8_t* src,
                       const std::uint8_t* tlut, std::uint32_t tlut_entries, std::uint32_t tlut_format,
                       std::vector<std::uint8_t>& rgba);

// The first `count` palette entries as RGBA8 (entries past `tlut_entries` opaque magenta), for
// an EFB copy the game reads as a C4/C8 texture.
void gx_decode_tlut(const std::uint8_t* tlut, std::uint32_t tlut_entries, std::uint32_t tlut_format,
                    std::uint32_t count, std::vector<std::uint8_t>& rgba);

// Encodes the texels of an EFB copy into the tiled big-endian layout the game reads from RAM, as
// the hardware writes it (Dolphin's VideoBackends/Software/TextureEncoder.cpp, GPL-2.0-or-later).
// `rgba` holds width*height texels as the texture decoder would read them back (the GPU copy
// pass's output: single-channel formats replicate their channel, RA/RG/GB formats put the first
// byte in alpha and the second in red). `copy_format` is the copy command's format (0 R4 .. 6
// RGBA8 .. 12 GB8). Writes one entry per row of blocks into `rows` (blocks of a row
// contiguous); `row_bytes` is the size of each. False for an unknown format.
bool gx_encode_efb_copy(std::uint32_t copy_format, std::uint32_t width, std::uint32_t height,
                        const std::uint8_t* rgba, std::vector<std::uint8_t>& rows, std::uint32_t& row_bytes,
                        std::uint32_t& block_rows);

} // namespace mpt::gx
