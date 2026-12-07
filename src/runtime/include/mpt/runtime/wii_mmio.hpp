#pragma once

#include "mpt/memory/guest_memory.hpp"
#include "mpt/runtime/ppc_context.hpp"

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace mpt::rt {

class RuntimeDispatcher;

struct MmioStats {
  std::uint64_t reads = 0;
  std::uint64_t writes = 0;
  std::uint64_t wgp_bytes = 0;
  std::uint64_t ipc_requests = 0;
  std::uint64_t vi_retraces = 0;
  std::size_t unique_registers = 0;
};

using WgpWriteCallback = std::function<void(std::uint32_t size, std::uint32_t value)>;

class WiiHardwareMmio {
public:
  void attach(mpt::mem::GuestMemory& mem);
  void reset();

  void set_wgp_callback(WgpWriteCallback cb) { m_wgp_cb = std::move(cb); }
  MmioStats stats() const noexcept;

  void dispatch_pending_irqs(const RuntimeDispatcher& disp,
                             PpcContext& ctx,
                             mpt::mem::GuestMemory& mem);
  void trigger_vi_retrace_irq();

  std::uint32_t read_register(std::uint32_t addr, std::uint32_t size);
  void write_register(std::uint32_t addr, std::uint32_t size, std::uint32_t value);

private:
  struct VirtualFile {
    std::string path;
    std::vector<std::uint8_t> data;
    std::uint32_t pos = 0;
  };

  std::uint32_t compute_word_read(std::uint32_t aligned_addr);
  void handle_ipc_submit(std::uint32_t& ctrl_reg);

  mpt::mem::GuestMemory* m_mem = nullptr;
  std::unordered_map<std::uint32_t, std::uint32_t> m_regs;
  std::unordered_map<std::int32_t, VirtualFile> m_ios_fds;
  std::int32_t m_next_ios_fd = 1;
  std::uint32_t m_pending_irqs = 0;
  WgpWriteCallback m_wgp_cb;
  std::uint64_t m_reads = 0;
  std::uint64_t m_writes = 0;
  std::uint64_t m_wgp_bytes = 0;
  std::uint64_t m_ipc_requests = 0;
  std::uint64_t m_vi_retraces = 0;
  std::uint32_t m_vi_halfline = 0;
  std::uint32_t m_vi_hcount = 0;
  std::uint32_t m_vi_read_div = 0;
};

} // namespace mpt::rt
