#include "mpt/runtime/wii_mmio.hpp"
#include "mpt/diagnostics/log.hpp"
#include "mpt/runtime/dispatch.hpp"
#include "mpt/runtime/os_hle.hpp"

#include <bit>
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
  m_ios_fds.clear();
  m_next_ios_fd = 1;
  m_pending_irqs = 0;
  m_reads = 0;
  m_writes = 0;
  m_wgp_bytes = 0;
  m_ipc_requests = 0;
  m_vi_retraces = 0;
  m_vi_halfline = 0;
  m_vi_hcount = 0;
  m_vi_read_div = 0;

  // Retail Wii Hollywood revision & defaults
  m_regs[0xCC00302Cu] = 0x246500B1u; // PI_CHIPID (RVL)
  m_regs[0xCC005008u] = 0x00000800u; // DSP_CSR (idle, bit 11 reset complete / ready)
  m_regs[0xCC006C00u] = 0x00000000u; // AI_CR
  m_regs[0xCD000004u] = 0x00000000u; // IPC_PPCCTRL
  m_regs[0xCD800064u] = 0x00000021u; // HW_VERSION
}

void WiiHardwareMmio::attach(mpt::mem::GuestMemory& mem) {
  m_mem = &mem;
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
  return MmioStats{m_reads, m_writes, m_wgp_bytes, m_ipc_requests, m_vi_retraces, m_regs.size()};
}

void WiiHardwareMmio::trigger_vi_retrace_irq() {
  constexpr std::uint32_t kViDiAddrs[4] = {0xCC002030u, 0xCC002034u, 0xCC002038u, 0xCC00203Cu};
  bool fired = false;
  for (std::uint32_t reg_addr : kViDiAddrs) {
    auto it = m_regs.find(reg_addr);
    if (it != m_regs.end() && (it->second & 0x10000000u) != 0u) {
      it->second |= 0x80000000u; // VI_DI active interrupt bit (15 in big-endian u16)
      fired = true;
    }
  }
  if (fired) {
    ++m_vi_retraces;
    m_pending_irqs |= (1u << 24);
  }
}

void WiiHardwareMmio::dispatch_pending_irqs(const RuntimeDispatcher& disp,
                                            PpcContext& ctx,
                                            mpt::mem::GuestMemory& mem) {
  for (int iter = 0; iter < 16 && m_pending_irqs != 0u && !disp.is_halted(); ++iter) {
    const std::uint32_t irq = static_cast<std::uint32_t>(std::countr_zero(m_pending_irqs));
    m_pending_irqs &= ~(1u << irq);

    const std::uint32_t handler_va = mem.read_u32(0x80003040u + irq * 4u);
    if (handler_va == 0u) {
      continue;
    }

    const PpcContext saved = ctx;
    ctx.msr &= ~0x8000u;
    ctx.gpr[1] = (ctx.gpr[1] - 64u) & ~15u;
    ctx.gpr[3] = irq;
    const std::uint32_t cur_ctx = mem.read_u32(0x800000D4u);
    ctx.gpr[4] = (cur_ctx != 0u) ? cur_ctx : 0x80002800u;
    ctx.lr = 0x80003000u;

    disp.call(handler_va, ctx, mem);
    ctx = saved;
  }
}

void WiiHardwareMmio::handle_ipc_submit(std::uint32_t& ctrl_reg) {
  if (!m_mem) {
    ctrl_reg |= 0x02u;
    return;
  }
  ++m_ipc_requests;
  const std::uint32_t phys = m_regs[0xCD000000u];
  const std::uint32_t va = phys | 0x80000000u;
  const std::uint32_t cmd = m_mem->read_u32(va + 0u);
  const std::int32_t fd = static_cast<std::int32_t>(m_mem->read_u32(va + 8u));
  const std::uint32_t arg0 = m_mem->read_u32(va + 12u);
  const std::uint32_t arg1 = m_mem->read_u32(va + 16u);

  std::int32_t result = 0;
  bool send_reply = true;

  switch (cmd) {
  case 1u: { // IOS_OPEN
    const std::uint32_t path_va = (arg0 != 0u) ? (arg0 | 0x80000000u) : 0u;
    const std::string path =
        (path_va != 0u) ? WiiOsRuntime::read_guest_cstr(*m_mem, path_va, 128) : std::string{};
    const std::int32_t new_fd = m_next_ios_fd++;
    VirtualFile vf{};
    vf.path = path;
    if (path == "/shared2/sys/SYSCONF") {
      vf.data.assign(0x4000u, 0u);
      vf.data[0] = 'S'; vf.data[1] = 'C'; vf.data[2] = 'v'; vf.data[3] = '0';
      vf.data[0x3FFCu] = 'S'; vf.data[0x3FFDu] = 'C'; vf.data[0x3FFEu] = 'v'; vf.data[0x3FFFu] = '0';
    }
    m_ios_fds.emplace(new_fd, std::move(vf));
    result = new_fd;
    MPT_LOG_INFO(mpt::diag::LogCategory::OS, "IPC OPEN '{}' -> fd={}", path, new_fd);
    break;
  }
  case 2u: { // IOS_CLOSE
    m_ios_fds.erase(fd);
    result = 0;
    MPT_LOG_DEBUG(mpt::diag::LogCategory::OS, "IPC CLOSE fd={}", fd);
    break;
  }
  case 3u: { // IOS_READ: arg0=buf_phys, arg1=len
    auto it = m_ios_fds.find(fd);
    if (it == m_ios_fds.end() || it->second.data.empty() || arg0 == 0u) {
      result = 0;
      break;
    }
    auto& vf = it->second;
    const std::uint32_t avail =
        (vf.pos < vf.data.size()) ? static_cast<std::uint32_t>(vf.data.size() - vf.pos) : 0u;
    const std::uint32_t n = (arg1 < avail) ? arg1 : avail;
    if (n > 0u) {
      m_mem->write_bytes(arg0 | 0x80000000u, vf.data.data() + vf.pos, n);
      vf.pos += n;
    }
    result = static_cast<std::int32_t>(n);
    break;
  }
  case 4u: // IOS_WRITE
    result = static_cast<std::int32_t>(arg1);
    break;
  case 5u: { // IOS_SEEK: arg0=offset, arg1=origin
    auto it = m_ios_fds.find(fd);
    if (it == m_ios_fds.end()) {
      result = -4;
      break;
    }
    auto& vf = it->second;
    const std::int64_t off = static_cast<std::int32_t>(arg0);
    std::int64_t next_pos = static_cast<std::int64_t>(vf.pos);
    if (arg1 == 0u) next_pos = off;
    else if (arg1 == 1u) next_pos += off;
    else if (arg1 == 2u) next_pos = static_cast<std::int64_t>(vf.data.size()) + off;
    if (next_pos < 0) next_pos = 0;
    if (next_pos > static_cast<std::int64_t>(vf.data.size())) {
      next_pos = static_cast<std::int64_t>(vf.data.size());
    }
    vf.pos = static_cast<std::uint32_t>(next_pos);
    result = static_cast<std::int32_t>(vf.pos);
    break;
  }
  case 6u:   // IOS_IOCTL
  case 7u: { // IOS_IOCTLV
    const auto it = m_ios_fds.find(fd);
    const std::string dev = (it != m_ios_fds.end()) ? it->second.path : std::string("<unknown>");
    MPT_LOG_INFO(mpt::diag::LogCategory::OS,
                 "IPC {} fd={} ('{}') ioctl=0x{:X}",
                 (cmd == 6u ? "IOCTL" : "IOCTLV"), fd, dev, arg0);
    if (dev == "/dev/stm/eventhook" && arg0 == 0x1000u) {
      // Eventhook blocks until Power/Reset event; only acknowledge X1 submission (Y2), do not reply (Y1).
      send_reply = false;
    } else if (cmd == 6u && arg0 == 11u && it != m_ios_fds.end()) {
      // ISFS_IOCTL_GETFILESTATS: out_buf @ arg3 (min 8 bytes): {u32 size, u32 pos}
      const std::uint32_t out_phys = m_mem->read_u32(va + 24u);
      const std::uint32_t out_len = m_mem->read_u32(va + 28u);
      if (out_phys != 0u && out_len >= 8u) {
        const std::uint32_t out_va = out_phys | 0x80000000u;
        m_mem->write_u32(out_va + 0u, static_cast<std::uint32_t>(it->second.data.size()));
        m_mem->write_u32(out_va + 4u, it->second.pos);
      }
      result = 0;
    } else {
      result = 0;
    }
    break;
  }
  default:
    MPT_LOG_WARN(mpt::diag::LogCategory::OS, "IPC unknown cmd={} fd={}", cmd, fd);
    result = 0;
    break;
  }

  if (send_reply) {
    m_mem->write_u32(va + 0u, 8u); // IPC_REPLY
    m_mem->write_u32(va + 4u, static_cast<std::uint32_t>(result));
    m_mem->write_u32(va + 8u, cmd); // orig_cmd expected by __IpcReplyHandler
    m_regs[0xCD000008u] = phys;     // IPC_ARMMSG
    ctrl_reg |= 0x06u;              // Y1 | Y2
  } else {
    ctrl_reg |= 0x02u;              // Y2 ack only
  }
  m_pending_irqs |= (1u << 27);
}

std::uint32_t WiiHardwareMmio::compute_word_read(std::uint32_t aligned_addr) {
  switch (aligned_addr) {
  case 0xCC00202Cu: { // VI_VCOUNT (upper 16) + VI_HCOUNT (lower 16)
    // Only advance every 16 reads so back-to-back __VIGetCurrentPosition reads agree cleanly.
    ++m_vi_read_div;
    if ((m_vi_read_div & 15u) == 0u) {
      m_vi_halfline = (m_vi_halfline + 1u) % 525u;
      m_vi_hcount = (m_vi_hcount + 47u) % 858u;
    }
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
    return m_regs[aligned_addr];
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
  } else if (aligned == 0xCD000004u) {
    // IPC_PPCCTRL: IY1 (0x10) and IY2 (0x20) are R/W enable bits; Y2 (0x02) and Y1 (0x04) are W1C;
    // writing X1 (0x01) submits the IPC request staged in IPC_PPCMSG (0xCD000000).
    const std::uint32_t prev = m_regs[0xCD000004u];
    const std::uint32_t mask_bits = updated & 0x30u;
    const std::uint32_t remaining_y = prev & 0x06u & ~(updated & 0x06u);
    std::uint32_t next_ctrl = mask_bits | remaining_y;
    if ((updated & 0x01u) != 0u) {
      handle_ipc_submit(next_ctrl);
    }
    updated = next_ctrl;
  }
  m_regs[aligned] = updated;
}

} // namespace mpt::rt
