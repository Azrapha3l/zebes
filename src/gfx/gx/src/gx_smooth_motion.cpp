#include "mpt/gx/gx_smooth_motion.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace mpt::gx::smooth {
namespace {

std::uint64_t mix(std::uint64_t h, std::uint64_t v) noexcept {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  return h;
}

std::uint32_t bits(float f) noexcept {
  std::uint32_t u;
  std::memcpy(&u, &f, 4u);
  return u;
}

double translation_length(const float* m) noexcept {
  return std::sqrt(double(m[3]) * m[3] + double(m[7]) * m[7] + double(m[11]) * m[11]);
}

} // namespace

std::uint64_t draw_key(std::uint8_t primitive, const GxRawVertex* vertices, std::uint32_t count,
                       const std::uint32_t* table) noexcept {
  std::uint64_t h = 0xCBF29CE484222325ull;
  h = mix(h, primitive);
  h = mix(h, count);
  h = mix(h, table[0]);
  h = mix(h, table[1]);
  h = mix(h, table[2]);
  const std::uint32_t samples = std::min<std::uint32_t>(count, 8u);
  for (std::uint32_t s = 0; s < samples; ++s) {
    const GxRawVertex& v = vertices[count <= 8u ? s : (static_cast<std::uint64_t>(s) * (count - 1u)) / 7u];
    h = mix(h, bits(v.pos[0]) | (std::uint64_t{bits(v.pos[1])} << 32));
    h = mix(h, bits(v.pos[2]) | (std::uint64_t{bits(v.tex[0])} << 32));
    h = mix(h, v.slots[0]);
  }
  return h == 0u ? 1u : h;
}

// Based on BlueWake frame_interp.cpp plausible_matrix (RecompCore GXRuntime).
bool plausible_matrix(const float* current, const float* previous, double turn_limit) noexcept {
  if (std::memcmp(current, previous, sizeof(float) * 12u) == 0) {
    return true;
  }
  double current_scale = 0.0, previous_scale = 0.0, difference = 0.0;
  for (int r = 0; r < 3; ++r) {
    for (int c = 0; c < 3; ++c) {
      const double a = current[r * 4 + c];
      const double b = previous[r * 4 + c];
      current_scale += a * a;
      previous_scale += b * b;
      difference += (a - b) * (a - b);
    }
  }
  if (current_scale < 1e-12 || previous_scale < 1e-12) {
    return false; // a collapsed matrix hides the object; do not grow it halfway
  }
  const double ratio = current_scale / previous_scale;
  if (ratio > 2.25 || ratio < 1.0 / 2.25) {
    return false;
  }
  const double axis_scale = std::max(current_scale, previous_scale) / 3.0;
  if (difference / axis_scale > turn_limit) {
    return false;
  }
  double moved = 0.0;
  for (int r = 0; r < 3; ++r) {
    const double d = double(current[r * 4 + 3]) - previous[r * 4 + 3];
    moved += d * d;
  }
  const double distance = std::max(translation_length(current), translation_length(previous));
  return std::sqrt(moved) <= 0.2 * distance + 100.0;
}

// Based on BlueWake frame_interp.cpp plausible_projection (RecompCore GXRuntime).
bool plausible_projection(const std::array<float, 16>& current, const std::array<float, 16>& previous) noexcept {
  if (current == previous) {
    return true;
  }
  // Column-major: element (row 3, column 2) is index 11; non-zero for a perspective projection.
  if ((current[11] != 0.0f) != (previous[11] != 0.0f)) {
    return false;
  }
  for (const int i : {0, 5}) {
    const float a = current[static_cast<std::size_t>(i)];
    const float b = previous[static_cast<std::size_t>(i)];
    if (a == 0.0f || b == 0.0f) {
      return a == b;
    }
    const float ratio = a / b;
    if (ratio > 1.25f || ratio < 0.8f) {
      return false;
    }
  }
  return true;
}

MatchResult match_frames(const std::vector<DrawRef>& prev, const std::vector<std::uint32_t>& prev_xf,
                         const std::vector<DrawRef>& cur, const std::vector<std::uint32_t>& cur_xf) {
  MatchResult out;
  out.prev_table.assign(cur.size(), 0u);
  out.prev_index.assign(cur.size(), -1);
  // Previous frame: the draws of each key, in order.
  struct Bucket {
    std::uint32_t first = 0, count = 0, next = 0;
  };
  std::unordered_map<std::uint64_t, Bucket> buckets;
  buckets.reserve(prev.size());
  std::vector<std::uint32_t> order;
  order.reserve(prev.size());
  for (const DrawRef& d : prev) {
    if (d.key != 0u) {
      ++buckets[d.key].count;
    }
  }
  std::uint32_t at = 0;
  for (auto& [key, b] : buckets) {
    b.first = at;
    at += b.count;
    b.count = 0;
  }
  order.resize(at);
  for (std::uint32_t i = 0; i < prev.size(); ++i) {
    if (prev[i].key != 0u) {
      Bucket& b = buckets[prev[i].key];
      order[b.first + b.count++] = i;
    }
  }
  std::unordered_map<std::uint64_t, std::uint32_t> cur_counts;
  cur_counts.reserve(cur.size());
  for (const DrawRef& d : cur) {
    if (d.key != 0u) {
      ++cur_counts[d.key];
    }
  }
  const auto table_ok = [](const std::vector<std::uint32_t>& xf, std::uint32_t table) {
    return table != 0u && table + gx_xf::kTableHeader <= xf.size() &&
           table + gx_xf::kTableHeader + static_cast<std::size_t>(xf[table + 1u]) * gx_xf::kSlotWords <= xf.size();
  };
  for (std::uint32_t i = 0; i < cur.size(); ++i) {
    const DrawRef& d = cur[i];
    if (d.key == 0u) {
      continue;
    }
    const auto it = buckets.find(d.key);
    if (it == buckets.end() || it->second.next >= it->second.count) {
      continue;
    }
    Bucket& b = it->second;
    const std::uint32_t pi = order[b.first + b.next++];
    const DrawRef& p = prev[pi];
    if (!table_ok(cur_xf, d.table) || !table_ok(prev_xf, p.table)) {
      continue;
    }
    const std::uint32_t nslots = cur_xf[d.table + 1u];
    if (nslots != prev_xf[p.table + 1u] || cur_xf[d.table + 2u] != prev_xf[p.table + 2u]) {
      continue;
    }
    ++out.matched;
    const double limit = (b.count == 1u && cur_counts[d.key] == 1u) ? kOwnTurnLimit : kCopyTurnLimit;
    bool ok = plausible_projection(d.mvp, p.mvp);
    const std::uint32_t mask = cur_xf[d.table + 2u];
    for (std::uint32_t s = 0; ok && s < std::min<std::uint32_t>(nslots, 32u); ++s) {
      if ((mask & (1u << s)) == 0u) {
        continue;
      }
      const std::size_t cs = d.table + gx_xf::kTableHeader + static_cast<std::size_t>(s) * gx_xf::kSlotWords;
      const std::size_t ps = p.table + gx_xf::kTableHeader + static_cast<std::size_t>(s) * gx_xf::kSlotWords;
      float cm[12], pm[12];
      std::memcpy(cm, &cur_xf[cs], sizeof(cm));
      std::memcpy(pm, &prev_xf[ps], sizeof(pm));
      ok = plausible_matrix(cm, pm, limit);
    }
    if (!ok) {
      ++out.rejected;
      continue;
    }
    out.prev_table[i] = p.table;
    out.prev_index[i] = static_cast<std::int32_t>(pi);
  }
  out.cut = out.matched >= 8u && out.rejected * 2u > out.matched;
  if (out.cut) {
    std::fill(out.prev_table.begin(), out.prev_table.end(), 0u);
    std::fill(out.prev_index.begin(), out.prev_index.end(), -1);
  }
  return out;
}

float blend_weight(double since_arrival_ns, double host_period_ns, double guest_period_ns) noexcept {
  if (!(guest_period_ns > 0.0)) {
    return 1.0f;
  }
  const double t = (since_arrival_ns + host_period_ns) / guest_period_ns;
  return t >= 0.97 ? 1.0f : static_cast<float>(std::max(t, 0.0));
}

} // namespace mpt::gx::smooth
