#pragma once

#include "mpt/gx/gx_fifo.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace mpt::gx {

// CPU rasterization of a GX frame snapshot, for frame dumps and tests. With captured TEV state
// (texture decoding enabled) every TEV stage is evaluated per pixel (texture lookups with nearest
// sampling, konst colors, swap tables, compare modes) followed by the alpha test; otherwise the
// vertex color is modulated by the stage 0 texture. Then the PE z mode and blending. Perspective-
// correct interpolation, near-plane clipping; triangles/quads/strips/fans only (no lines or points).
// Lighting is not evaluated (the rasterized color is the material/vertex color).
struct GxRasterImage {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint8_t> rgb; // width * height * 3
};

GxRasterImage rasterize_snapshot(const GxFrameSnapshot& snap, std::uint32_t width = 0, std::uint32_t height = 0);

// Rasterizes loose draw state (used for EFB -> texture copies before a frame is snapshotted).
GxRasterImage rasterize_batches(const std::array<float, 4>& clear, const std::vector<GxVertex>& vertices,
                                const std::vector<GxDrawBatch>& batches, const std::vector<GxTexture>& textures,
                                std::uint32_t width, std::uint32_t height,
                                const std::vector<GxTevState>* tev_states = nullptr,
                                const std::vector<GxTexCoords>* texcoords = nullptr);

// Maps batches whose mvp covers the whole 640x528 EFB onto the EFB rectangle (left, top, w, h).
void gx_remap_to_rect(std::vector<GxDrawBatch>& batches, float left, float top, float width, float height);

// Writes a binary PPM (P6). Returns false on I/O failure.
bool write_ppm(const std::string& path, const GxRasterImage& image);

} // namespace mpt::gx
