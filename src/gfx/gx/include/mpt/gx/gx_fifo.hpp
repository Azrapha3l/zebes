#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace mpt::gx {

struct GxFifoStats {
  std::uint64_t bytes_received = 0;
  std::uint64_t nop_cmds = 0;
  std::uint64_t cp_writes = 0;
  std::uint64_t xf_writes = 0;
  std::uint64_t bp_writes = 0;
  std::uint64_t draw_calls = 0;
  std::uint64_t vertices_submitted = 0;
  std::uint64_t xfb_copies = 0;
  std::uint64_t unknown_opcodes = 0;
};

class GxFifoProcessor {
public:
  GxFifoProcessor();

  void reset();
  void push_write(std::uint32_t size, std::uint32_t value);

  const GxFifoStats& stats() const noexcept { return m_stats; }
  std::uint32_t cp_reg(std::uint8_t reg) const noexcept { return m_cp_regs[reg]; }
  std::uint32_t bp_reg(std::uint8_t reg) const noexcept { return m_bp_regs[reg]; }
  std::uint32_t xf_reg(std::uint16_t addr) const noexcept;

private:
  void try_consume();
  std::uint32_t compute_vertex_size(std::uint8_t vat_idx) const noexcept;

  std::vector<std::uint8_t> m_buffer;
  std::array<std::uint32_t, 256> m_cp_regs{};
  std::array<std::uint32_t, 256> m_bp_regs{};
  std::array<std::uint32_t, 0x1058> m_xf_regs{};
  GxFifoStats m_stats{};
};

} // namespace mpt::gx
