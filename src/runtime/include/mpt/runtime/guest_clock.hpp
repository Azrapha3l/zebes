#pragma once

#include "mpt/runtime/ppc_context.hpp"

#include <cstdint>

namespace mpt::rt {

// Paces guest time sources (timebase, VI retrace interrupts) either deterministically from the
// dispatcher call count (boot tests: reproducible, faster than real time) or from the host clock
// (windowed play: 60.75 MHz timebase and ~59.94 Hz retraces follow wall-clock time, so OS timed
// waits, audio DMA and Wii Remote sampling run at real speed).
class GuestClock {
public:
  enum class Mode { Deterministic, RealTime };

  static constexpr std::uint64_t kNtscFieldNs = 16'683'333u; // 1 / 59.94 Hz

  // Switches to host pacing: guest TB continues from its current value at `host_ns`, and each
  // mftb read only adds one tick (TB is raised to host time by sync()).
  void start_realtime(PpcContext& ctx, std::uint64_t host_ns, std::uint32_t tb_hz) noexcept;
  void set_deterministic(PpcContext& ctx) noexcept;
  Mode mode() const noexcept { return m_mode; }

  // Real-time mode: raises the guest timebase to the host-derived value (never moves it back).
  void sync(PpcContext& ctx, std::uint64_t host_ns) const noexcept;
  std::uint64_t host_to_tb(std::uint64_t host_ns) const noexcept;

  // Whether a VI retrace interrupt is due at this dispatcher tick. Deterministic mode: every tick.
  // Real-time mode: at most one per elapsed field period; a backlog of more than 4 fields (guest
  // fell behind) is dropped instead of replayed.
  bool vi_due(std::uint64_t host_ns) noexcept;

  std::uint64_t retraces() const noexcept { return m_retraces; }

private:
  Mode m_mode = Mode::Deterministic;
  std::uint64_t m_host_base_ns = 0;
  std::uint64_t m_tb_base = 0;
  std::uint32_t m_tb_hz = 60750000u;
  std::uint64_t m_next_field_ns = 0;
  std::uint64_t m_retraces = 0;
};

} // namespace mpt::rt
