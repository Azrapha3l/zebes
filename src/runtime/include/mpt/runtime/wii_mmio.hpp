#pragma once

#include "mpt/memory/guest_memory.hpp"

#include <cstdint>
#include <functional>
#include <unordered_map>

namespace mpt::rt {

struct MmioStats {
  std::uint64_t reads = 0;
  std::uint64_t writes = 0;
  std::uint64_t wgp_bytes = 0;
  std::size_t unique_registers = 0;
};

using WgpWriteCallback = std::function<void(std::uint32_t size, std::uint32_t value)>;

class WiiHardwareMmio {
public:
  void attach(mpt::mem::GuestMemory& mem);
  void reset();

  void set_wgp_callback(WgpWriteCallback cb) { m_wgp_cb = std::move(cb); }
  MmioStats stats() const noexcept;

  std::uint32_t read_register(std::uint32_t addr, std::uint32_t size);
  void write_register(std::uint32_t addr, std::uint32_t size, std::uint32_t value);

private:
  std::uint32_t compute_word_read(std::uint32_t aligned_addr);

  std::unordered_map<std::uint32_t, std::uint32_t> m_regs;
  WgpWriteCallback m_wgp_cb;
  std::uint64_t m_reads = 0;
  std::uint64_t m_writes = 0;
  std::uint64_t m_wgp_bytes = 0;
  std::uint32_t m_vi_halfline = 0;
  std::uint32_t m_vi_hcount = 0;
};

} // namespace mpt::rt
