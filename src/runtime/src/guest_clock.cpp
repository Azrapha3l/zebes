#include "mpt/runtime/guest_clock.hpp"

namespace mpt::rt {

namespace {
std::uint64_t read_tb(const PpcContext& ctx) noexcept {
  return (static_cast<std::uint64_t>(ctx.tbu) << 32) | ctx.tbl;
}
} // namespace

void GuestClock::start_realtime(PpcContext& ctx, std::uint64_t host_ns, std::uint32_t tb_hz) noexcept {
  m_mode = Mode::RealTime;
  m_host_base_ns = host_ns;
  m_tb_base = read_tb(ctx);
  m_tb_hz = tb_hz != 0u ? tb_hz : 60750000u;
  m_next_field_ns = host_ns + kNtscFieldNs;
  ctx.tb_read_step = 1u;
}

void GuestClock::set_deterministic(PpcContext& ctx) noexcept {
  m_mode = Mode::Deterministic;
  ctx.tb_read_step = 64u;
}

std::uint64_t GuestClock::host_to_tb(std::uint64_t host_ns) const noexcept {
  const std::uint64_t elapsed = host_ns > m_host_base_ns ? host_ns - m_host_base_ns : 0u;
  // Split to avoid overflowing elapsed * tb_hz for long sessions.
  const std::uint64_t secs = elapsed / 1'000'000'000u;
  const std::uint64_t rem = elapsed % 1'000'000'000u;
  return m_tb_base + secs * m_tb_hz + rem * m_tb_hz / 1'000'000'000u;
}

void GuestClock::sync(PpcContext& ctx, std::uint64_t host_ns) const noexcept {
  if (m_mode != Mode::RealTime) {
    return;
  }
  const std::uint64_t target = host_to_tb(host_ns);
  if (target > read_tb(ctx)) {
    ctx.tbl = static_cast<std::uint32_t>(target);
    ctx.tbu = static_cast<std::uint32_t>(target >> 32);
  }
}

bool GuestClock::vi_due(std::uint64_t host_ns) noexcept {
  if (m_mode != Mode::RealTime) {
    ++m_retraces;
    return true;
  }
  if (host_ns < m_next_field_ns) {
    return false;
  }
  m_next_field_ns += kNtscFieldNs;
  if (host_ns > m_next_field_ns + 4u * kNtscFieldNs) {
    m_next_field_ns = host_ns + kNtscFieldNs;
  }
  ++m_retraces;
  return true;
}

} // namespace mpt::rt
