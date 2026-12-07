#include "mpt/runtime/wii_mmio.hpp"
#include "mpt/diagnostics/log.hpp"

#include <cstring>

namespace mpt::rt {
namespace {

std::uint32_t extract_be_lane(std::uint32_t word, std::uint32_t addr, std::uint32_t size) noexcept {
  if (size == 4u) {
    return word;
  }
  if (size == 2u) {
    return (addr & 2u) == 0u ? ((word >> 16) & 0xFFFFu) : (word & 0xFFFFu);
  }
  const std::uint32_t shift = (3u - (addr & 3u)) * 8u;
  return (word >> shift) & 0xFFu;
}

std::uint32_t insert_be_lane(std::uint32_t old_word,
                             std::uint32_t addr,
                             std::uint32_t size,
                             std::uint32_t value) noexcept {
  if (size == 4u) {
    return value;
  }
  if (size == 2u) {
    const std::uint32_t v16 = value & 0xFFFFu;
    if ((addr & 2u) == 0u) {
      return (old_word & 0x0000FFFFu) | (v16 << 16);
    }
    return (old_word & 0xFFFF0000u) | v16;
  }
  const std::uint32_t shift = (3u - (addr & 3u)) * 8u;
  const std::uint32_t mask = 0xFFu << shift;
  return (old_word & ~mask) | ((value & 0xFFu) << shift);
}

} // namespace

void WiiHardwareMmio::reset() {
  m_regs.clear();
  m_reads = 0;
  m_writes = 0;
  m_wgp_bytes = 0;
  m_vi_halfline = 0;
  m_vi_hcount = 0;

  // Retail Wii Hollywood revision & defaults
  m_regs[0xCC00302Cu] = 0x246500B1u; // PI_CHIPID (RVL)
  m_regs[0xCC005008u] = 0x00000800u; // DSP_CSR (idle, bit 11 reset complete / ready)
  m_regs[0xCC006C00u] = 0x00000000u; // AI_CR
  m_regs[0xCD000004u] = 0x00000000u; // IPC_PPCCTRL
  m_regs[0xCD800064u] = 0x00000021u; // HW_VERSION
}

void WiiHardwareMmio::attach(mpt::mem::GuestMemory& mem) {
  reset();
  mem.clear_mmio_handlers();

  auto read_fn = [this](std::uint32_t addr, std::uint32_t size) -> std::uint32_t {
    return read_register(addr, size);
  };
  auto write_fn = [this](std::uint32_t addr, std::uint32_t size, std::uint32_t value) {
    write_register(addr, size, value);
  };

  // Classic Flipper/Hollywood hardware registers (CP, PE, VI, PI, MEM, DSP, DI, SI, EXI, AI, WGP)
  mem.register_mmio(mpt::mem::MmioHandler{
      0xCC000000u,
      0x00010000u,
      read_fn,
      write_fn,
  });

  // Wii IPC + Hollywood registers (0xCD000000..0xCD8FFFFF)
  mem.register_mmio(mpt::mem::MmioHandler{
      0xCD000000u,
      0x00900000u,
      read_fn,
      write_fn,
  });
}

MmioStats WiiHardwareMmio::stats() const noexcept {
  return MmioStats{m_reads, m_writes, m_wgp_bytes, m_regs.size()};
}

std::uint32_t WiiHardwareMmio::compute_word_read(std::uint32_t aligned_addr) {
  switch (aligned_addr) {
  case 0xCC00202Cu: { // VI_VCOUNT (upper 16) + VI_HCOUNT (lower 16)
    m_vi_halfline = (m_vi_halfline + 1u) % 525u;
    m_vi_hcount = (m_vi_hcount + 47u) % 858u;
    return (m_vi_halfline << 16) | m_vi_hcount;
  }
  case 0xCC00302Cu:
    return 0x246500B1u; // PI_CHIPID (Wii Hollywood)
  case 0xCC005000u:
    // Outbound DSP CPU->DSP mailbox: MSB bit 31 = busy -> always return 0 (ready)
    return m_regs[aligned_addr] & 0x7FFFFFFFu;
  case 0xCC005008u:
    // DSP_CSR (0xCC00500A): never stuck in reset/DMA busy (bits 0, 10 clear),
    // and ARINT/DSP-ready bit 5 (0x0020) set when DSP init checks it.
    return (m_regs[aligned_addr] & ~0x00000401u) | 0x00000020u;
  case 0xCC00680Cu:
  case 0xCC006820u:
  case 0xCC006834u:
  case 0xCD00680Cu:
  case 0xCD006820u:
  case 0xCD006834u:
    // EXI channel CR (Flipper 0xCC0068xx or Wii Hollywood 0xCD0068xx): TSTART (bit 0) always complete
    return m_regs[aligned_addr] & ~1u;
  case 0xCD000004u:
    // IPC_PPCCTRL: reflect X1/Y1 idle-ack flags cleanly
    return (m_regs[aligned_addr] & ~0x1u) | 0x00000006u;
  case 0xCD800064u:
    return 0x00000021u;
  default:
    return m_regs[aligned_addr];
  }
}

std::uint32_t WiiHardwareMmio::read_register(std::uint32_t addr, std::uint32_t size) {
  ++m_reads;
  const std::uint32_t aligned = addr & ~3u;
  MPT_LOG_FIRST(mpt::diag::LogCategory::Memory, mpt::diag::LogLevel::Debug,
                "mmio_read", aligned,
                "First MMIO read at 0x{:08X} (size={})", addr, size);
  const std::uint32_t word = compute_word_read(aligned);
  return extract_be_lane(word, addr, size);
}

void WiiHardwareMmio::write_register(std::uint32_t addr, std::uint32_t size, std::uint32_t value) {
  ++m_writes;
  if (addr >= 0xCC008000u && addr <= 0xCC00800Fu) {
    m_wgp_bytes += size;
    MPT_LOG_FIRST(mpt::diag::LogCategory::GX, mpt::diag::LogLevel::Debug,
                  "wgp_write", 0, "First GX Write Gather Pipe write (size={})", size);
    if (m_wgp_cb) {
      m_wgp_cb(size, value);
    }
    return;
  }

  const std::uint32_t aligned = addr & ~3u;
  MPT_LOG_FIRST(mpt::diag::LogCategory::Memory, mpt::diag::LogLevel::Debug,
                "mmio_write", aligned,
                "First MMIO write at 0x{:08X} = 0x{:X} (size={})", addr, value, size);

  std::uint32_t updated = insert_be_lane(m_regs[aligned], addr, size, value);
  if (aligned == 0xCC005020u) {
    // Writing ARDMA length starts DSP boot microcode -> DSP replies in DSP->CPU mailbox (0xCC005004).
    m_regs[0xCC005004u] = 0x8071FEEDu;
  } else if (aligned == 0xCC005000u && size == 2 && (addr & 2u) == 0u) {
    // Clearing CPU->DSP mailbox resets pending DSP->CPU handshake before next init pass.
    m_regs[0xCC005004u] = 0x00000000u;
  }
  if (aligned == 0xCC00680Cu || aligned == 0xCC006820u || aligned == 0xCC006834u ||
      aligned == 0xCD00680Cu || aligned == 0xCD006820u || aligned == 0xCD006834u) {
    updated &= ~1u; // EXI TSTART auto-completes immediately
  }
  m_regs[aligned] = updated;
}

} // namespace mpt::rt
