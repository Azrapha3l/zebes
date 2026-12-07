#include "mpt/diagnostics/frame_timer.hpp"

#include <algorithm>
#include <limits>

namespace mpt::diag {

void FrameTimer::record_frame(std::uint64_t frame_ns) noexcept {
  const double ms = static_cast<double>(frame_ns) / 1'000'000.0;
  m_history_ms[m_cursor] = ms;
  m_cursor = (m_cursor + 1) % kHistorySize;
  if (m_count < kHistorySize) {
    ++m_count;
  }
  ++m_total_frames;
}

void FrameTimer::reset() noexcept {
  m_history_ms.fill(0.0);
  m_cursor = 0;
  m_count = 0;
  m_total_frames = 0;
}

FrameStats FrameTimer::stats() const noexcept {
  FrameStats out{};
  out.total_frames = m_total_frames;
  if (m_count == 0) {
    return out;
  }

  double sum = 0.0;
  double min_v = std::numeric_limits<double>::max();
  double max_v = 0.0;
  for (std::size_t i = 0; i < m_count; ++i) {
    const double v = m_history_ms[i];
    sum += v;
    min_v = std::min(min_v, v);
    max_v = std::max(max_v, v);
  }
  out.avg_frame_ms = sum / static_cast<double>(m_count);
  out.min_frame_ms = min_v;
  out.max_frame_ms = max_v;
  out.current_fps = out.avg_frame_ms > 0.0001 ? (1000.0 / out.avg_frame_ms) : 0.0;
  return out;
}

} // namespace mpt::diag
