#pragma once

// Smooth Motion: in-between frames for displays faster than the games' 60 frames a second.
//
// The games keep their own 60 steps a second; only the renderer changes. With the GPU transform
// every draw carries its complete transform (its matrix table in the frame's Xf records: position,
// normal and texture matrices, the camera folded into the position matrix) and its vertices stay
// in object space. An in-between frame is the newest frame drawn again with each draw's matrices
// (and its projection) blended toward the same draw in the frame before.
//
// A draw is matched to the frame before by its key (its primitive, vertex count, sampled object
// space vertices and table layout, which a model sends identically every frame) and its occurrence
// of that key in the frame. A pair that cannot be one object a frame apart is rejected and drawn
// as it is now; a frame with too many rejections is a camera cut and is not blended at all.
//
// The approach and the plausibility bounds follow BlueWake's frame interpolation
// (RecompCore GXRuntime/graphics/aurora/lib/gfx/frame_interp.cpp).

#include <array>
#include <cstdint>
#include <vector>

#include "mpt/gx/gx_fifo.hpp"

namespace mpt::gx::smooth {

// Key of a draw: primitive, vertex count, up to eight object-space vertices and its matrix table's
// slot layout. `table` points at the draw's matrix table.
std::uint64_t draw_key(std::uint8_t primitive, const GxRawVertex* vertices, std::uint32_t count,
                       const std::uint32_t* table) noexcept;

// Whether two 3x4 matrices (three rows of four floats) can be one object's transform a frame apart:
// scale within 1.5x, the linear part turned less than the limit (|A - B|^2 / k^2, 1.0 is about 41
// degrees) and the translation within a fifth of its distance from the camera plus 100 units.
inline constexpr double kCopyTurnLimit = 1.0; // draws whose key repeats (copies of one model)
inline constexpr double kOwnTurnLimit = 7.46; // draws with a key of their own (150 degrees)
bool plausible_matrix(const float* current, const float* previous, double turn_limit) noexcept;

// Projection + viewport (column-major, GxDrawBatch::mvp): the same kind (perspective or
// orthographic) and scale terms within 25 percent.
bool plausible_projection(const std::array<float, 16>& current, const std::array<float, 16>& previous) noexcept;

struct DrawRef {
  std::uint64_t key = 0;   // 0: never matched (pass-through draws)
  std::uint32_t table = 0; // matrix table word offset in its frame's Xf records
  std::array<float, 16> mvp{};
};

struct MatchResult {
  // Per current draw: its counterpart's matrix table in the previous frame's Xf records, or 0.
  std::vector<std::uint32_t> prev_table;
  // Per current draw: the counterpart's index in the previous frame, or -1.
  std::vector<std::int32_t> prev_index;
  std::uint32_t matched = 0;
  std::uint32_t rejected = 0;
  bool cut = false; // too many pairs rejected: a camera cut, no in-between frames
};

MatchResult match_frames(const std::vector<DrawRef>& prev, const std::vector<std::uint32_t>& prev_xf,
                         const std::vector<DrawRef>& cur, const std::vector<std::uint32_t>& cur_xf);

// Blend weight toward the newest frame for a presentation `host_period_ns` after `since_arrival_ns`
// of it, with guest frames `guest_period_ns` apart: 1 once the newest frame is due.
float blend_weight(double since_arrival_ns, double host_period_ns, double guest_period_ns) noexcept;

} // namespace mpt::gx::smooth
