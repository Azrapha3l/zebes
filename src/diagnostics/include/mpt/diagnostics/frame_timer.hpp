#pragma once

#include <array>
#include <cstdint>

namespace mpt::diag {

struct FrameStats {
  double current_fps = 0.0;
  double avg_frame_ms = 0.0;
  double min_frame_ms = 0.0;
  double max_frame_ms = 0.0;
  std::uint64_t total_frames = 0;
  double game_fps = -1.0; // frames the guest finished per second (-1: no game running)
};

class FrameTimer {
public:
  void record_frame(std::uint64_t frame_ns) noexcept;
  void reset() noexcept;
  FrameStats stats() const noexcept;

private:
  static constexpr std::size_t kHistorySize = 120;
  std::array<double, kHistorySize> m_history_ms{};
  std::size_t m_cursor = 0;
  std::size_t m_count = 0;
  std::uint64_t m_total_frames = 0;
};

} // namespace mpt::diag
