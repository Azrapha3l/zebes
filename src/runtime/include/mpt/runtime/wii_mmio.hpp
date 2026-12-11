#pragma once

#include "mpt/memory/guest_memory.hpp"
#include "mpt/runtime/ax_hle.hpp"
#include "mpt/runtime/ppc_context.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <map>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mpt::rt {

class RuntimeDispatcher;

struct MmioStats {
  std::uint64_t reads = 0;
  std::uint64_t writes = 0;
  std::uint64_t wgp_bytes = 0;
  std::uint64_t ipc_requests = 0;
  std::uint64_t vi_retraces = 0;
  std::uint64_t di_reads = 0;
  std::uint64_t di_bytes_read = 0;
  std::size_t unique_registers = 0;
};

using WgpWriteCallback = std::function<void(std::uint32_t size, std::uint32_t value)>;
using DiscReadCallback = std::function<bool(std::uint64_t offset, std::uint8_t* dst, std::uint32_t size)>;
using AiDmaCallback = std::function<void(std::uint32_t addr, std::uint32_t bytes)>;

class WiiHardwareMmio {
public:
  void attach(mpt::mem::GuestMemory& mem);
  void reset();

  void set_wgp_callback(WgpWriteCallback cb) { m_wgp_cb = std::move(cb); }
  void set_disc_backend(std::span<const std::uint8_t> disc_header, DiscReadCallback read_cb);
  void set_ai_dma_callback(AiDmaCallback cb) { m_ai_dma_cb = std::move(cb); }
  MmioStats stats() const noexcept;

  void dispatch_pending_irqs(const RuntimeDispatcher& disp,
                             PpcContext& ctx,
                             mpt::mem::GuestMemory& mem);
  void trigger_vi_retrace_irq();
  void set_ipc_clock(std::function<std::uint64_t()> now_ns) { m_ipc_clock = std::move(now_ns); }
  // IPC replies: IOS answers a request some time after it is submitted, never inside the submitting
  // call. A reply (IPC_ARMMSG + Y1 + IRQ 27) becomes visible once kIpcReplyRounds interrupt-check
  // rounds have passed since submission, one at a time (the next waits until the guest clears Y1).
  // DI reads additionally wait for the drive's command and transfer time.
  // Call once per interrupt-check round, before dispatch_pending_irqs.
  void advance_ipc();
  std::size_t ipc_replies_queued() const noexcept { return m_ipc_replies.size(); }
  static constexpr std::uint64_t kIpcReplyRounds = 2;
  // Guests that poll IPC_PPCCTRL with interrupts off still see the reply after this many reads.
  static constexpr std::uint32_t kIpcReplyPollReads = 64;
  void trigger_pe_finish_irq();
  void trigger_pe_token_irq(std::uint16_t token, bool raise_irq);

  // DSP mailbox model: queue a DSP->CPU mail (bit 31 = valid) and optionally raise DSPINT.
  void push_dsp_mail(std::uint32_t mail, bool raise_dspint);
  std::uint64_t dsp_tasks_booted() const noexcept { return m_dsp_tasks_booted; }

  // Paces AI DMA on guest time: while DMA is enabled, starts one programmed block per
  // block-duration of timebase ticks (pushing it to the AI DMA callback) and raises AIDINT.
  void advance_audio(std::uint64_t tb, std::uint32_t tb_hz);
  std::uint64_t ai_dma_blocks() const noexcept { return m_ai_dma_blocks; }
  // GX command-processor FIFO breakpoints reached (GXEnableBreakPt; raises __OS_INTERRUPT_PI_CP).
  std::uint64_t cp_breakpoints() const noexcept { return m_cp_breakpoints; }
  // Gather-pipe bytes written while the CPU FIFO was not linked to the GP (display lists being
  // recorded): stored in guest RAM at the CPU FIFO write pointer, not executed.
  std::uint64_t wgp_unlinked_bytes() const noexcept { return m_wgp_unlinked_bytes; }
  // Interrupt causes raised but not yet delivered to the guest (bit n = __OS_INTERRUPT n).
  std::uint32_t pending_irqs() const noexcept { return m_pending_irqs; }
  // In-memory NAND (ISFS) files created or written by the guest.
  std::size_t nand_file_count() const noexcept { return m_nand.size(); }
  std::uint64_t nand_writes() const noexcept { return m_nand_writes; }
  const std::vector<std::uint8_t>* nand_file(const std::string& path) const {
    const auto it = m_nand.find(path);
    return it != m_nand.end() ? &it->second : nullptr;
  }
  bool nand_dir_exists(const std::string& path) const { return m_nand_dirs.count(path) != 0u; }
  // Persistent NAND: the guest's files and directories live under `root` (e.g. `<data>/nand`), one
  // host file per NAND file. Loads what is there (over the seeded system files) and from then on
  // mirrors every change to disk, so saves survive restarts and OSExec reboots. /tmp is emptied, as
  // IOS does at boot. Returns files loaded.
  std::size_t set_nand_root(const std::filesystem::path& root);
  // Sets the console's TV aspect ratio (SYSCONF IPL.AR: 0 = 4:3, 1 = 16:9) in the loaded SYSCONF.
  // Games read it at boot; in 16:9 they render anamorphic widescreen into the same 640-wide frame.
  // Returns false when there is no SYSCONF item to change.
  bool set_widescreen(bool widescreen);
  // Host path of a NAND path under the root (characters Windows forbids are escaped as %XX).
  static std::filesystem::path nand_host_path(const std::filesystem::path& root, const std::string& nand_path);
  // Title id of the running game (0x00010000 << 32 | disc game id) and its NAND data directory.
  std::uint64_t title_id() const;
  std::string title_data_dir() const;
  const AxHleStats& ax_stats() const noexcept { return m_ax.stats(); }

  std::uint32_t read_register(std::uint32_t addr, std::uint32_t size);
  void write_register(std::uint32_t addr, std::uint32_t size, std::uint32_t value);

private:
  struct VirtualFile {
    std::string path;
    std::vector<std::uint8_t> data;
    std::uint32_t pos = 0;
    bool dirty = false;
  };

  std::uint32_t compute_word_read(std::uint32_t aligned_addr);
  void handle_ipc_submit(std::uint32_t& ctrl_reg);
  void raise_dsp_mail_int(bool raise_dspint);
  void advance_cpu_fifo(std::uint32_t bytes);
  void check_cp_breakpoint();
  std::int32_t handle_fs_ioctlv(std::uint32_t ioctl, std::uint32_t va, std::uint32_t num_in);
  std::int32_t handle_es_ioctlv(std::uint32_t ioctl, std::uint32_t va, std::uint32_t num_in);

  mpt::mem::GuestMemory* m_mem = nullptr;
  // Register file: flat arrays for the hardware blocks at 0xCC00xxxx and 0xCD00xxxx (hit on every
  // gather-pipe write and register poll), a map for anything else. Unwritten registers read 0.
  class RegFile {
  public:
    std::uint32_t& operator[](std::uint32_t addr) {
      if ((addr & 3u) == 0u) {
        const std::uint32_t blk = addr >> 16;
        const std::uint32_t idx = (addr & 0xFFFFu) >> 2;
        if (blk == 0xCC00u || blk == 0xCD00u) {
          const std::uint32_t slot = (blk == 0xCD00u ? 0x4000u : 0u) + idx;
          if (m_touched[slot] == 0u) {
            m_touched[slot] = 1u;
            ++m_count;
          }
          return m_words[slot];
        }
      }
      auto [it, inserted] = m_other.try_emplace(addr, 0u);
      if (inserted) {
        ++m_count;
      }
      return it->second;
    }
    void clear() {
      std::fill(m_words.begin(), m_words.end(), 0u);
      std::fill(m_touched.begin(), m_touched.end(), std::uint8_t{0});
      m_other.clear();
      m_count = 0;
    }
    std::size_t size() const noexcept { return m_count; }

  private:
    std::vector<std::uint32_t> m_words = std::vector<std::uint32_t>(0x8000u, 0u);
    std::vector<std::uint8_t> m_touched = std::vector<std::uint8_t>(0x8000u, 0u);
    std::unordered_map<std::uint32_t, std::uint32_t> m_other;
    std::size_t m_count = 0;
  };
  RegFile m_regs;
  std::unordered_map<std::int32_t, VirtualFile> m_ios_fds;
  // In-memory NAND: files written or created by the guest during this session (path -> contents).
  std::map<std::string, std::vector<std::uint8_t>> m_nand;
  std::set<std::string> m_nand_dirs;
  std::uint64_t m_nand_writes = 0;
  std::filesystem::path m_nand_root; // empty: NAND kept in memory only
  void seed_nand_dirs();
  void nand_sync_file(const std::string& path);
  void nand_sync_dir(const std::string& path);
  void nand_sync_remove(const std::string& path);
  std::int32_t m_next_ios_fd = 1;
  std::uint32_t m_pending_irqs = 0;
  WgpWriteCallback m_wgp_cb;
  std::vector<std::uint8_t> m_disc_header;
  DiscReadCallback m_disc_read_cb;
  AiDmaCallback m_ai_dma_cb;
  std::uint64_t m_reads = 0;
  std::uint64_t m_writes = 0;
  std::uint64_t m_wgp_bytes = 0;
  std::uint64_t m_ipc_requests = 0;
  struct DiscTransfer {
    std::uint64_t offset = 0;
    std::uint32_t address = 0;
    std::uint32_t length = 0;
    std::uint32_t ioctl = 0;
  };
  struct IpcReply {
    std::uint32_t phys = 0;
    std::uint64_t round = 0;
    std::uint64_t ready_ns = 0;
    std::uint32_t command = 0;
    DiscTransfer disc{};
  };
  std::deque<IpcReply> m_ipc_replies;
  std::uint64_t m_ipc_round = 0;
  std::uint32_t m_ipc_poll_reads = 0;
  std::function<std::uint64_t()> m_ipc_clock;
  std::uint64_t m_ipc_simulated_ns = 0;
  std::uint64_t ipc_now_ns() const { return m_ipc_clock ? m_ipc_clock() : m_ipc_simulated_ns; }
  void finish_disc_transfer(const DiscTransfer& transfer);
  void deliver_ipc_reply();
  std::uint64_t m_vi_retraces = 0;
  std::uint64_t m_di_reads = 0;
  std::uint64_t m_di_bytes_read = 0;
  std::uint32_t m_vi_halfline = 0;
  std::uint32_t m_vi_hcount = 0;
  std::uint32_t m_vi_read_div = 0;
  std::uint32_t m_di_last_error = 0;
  std::deque<std::pair<std::uint32_t, bool>> m_dsp_out_mail; // mail, raises DSPINT
  std::uint32_t m_dsp_last_cpu_mail = 0;
  std::uint64_t m_dsp_tasks_booted = 0;
  std::uint64_t m_dsp_cpu_mails = 0;
  AxDspHle m_ax;
  std::vector<std::uint32_t> m_ax_replies;
  bool m_ai_dma_active = false;
  std::uint64_t m_ai_next_tb = 0;
  std::uint64_t m_ai_dma_blocks = 0;
  std::uint32_t m_wgp_burst = 0;
  std::array<std::uint8_t, 32> m_wgp_buf{}; // current 32-byte gather-pipe burst
  bool m_gp_link_seen = false;               // the game has linked the CPU and GP FIFOs at least once
  std::uint64_t m_wgp_unlinked_bytes = 0;    // bytes stored to RAM only (display-list recording)
  std::uint64_t m_cp_breakpoints = 0;
};

} // namespace mpt::rt
