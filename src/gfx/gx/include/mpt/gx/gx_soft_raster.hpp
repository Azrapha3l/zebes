#pragma once

#include "mpt/gx/gx_fifo.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace mpt::gx {

// CPU rasterization of a GX frame snapshot, for frame dumps and tests: vertex colors modulated by
// the TEV stage 0 texture (when decoded; nearest sampling) with alpha blending and the PE z mode,
// near-plane clipping, triangles/quads/strips/fans only (no further TEV stages, lines or points).
struct GxRasterImage {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint8_t> rgb; // width * height * 3
};

GxRasterImage rasterize_snapshot(const GxFrameSnapshot& snap, std::uint32_t width = 0, std::uint32_t height = 0);

// Rasterizes loose draw state (used for EFB -> texture copies before a frame is snapshotted).
GxRasterImage rasterize_batches(const std::array<float, 4>& clear, const std::vector<GxVertex>& vertices,
                                const std::vector<GxDrawBatch>& batches, const std::vector<GxTexture>& textures,
                                std::uint32_t width, std::uint32_t height);

// Writes a binary PPM (P6). Returns false on I/O failure.
bool write_ppm(const std::string& path, const GxRasterImage& image);

} // namespace mpt::gx
