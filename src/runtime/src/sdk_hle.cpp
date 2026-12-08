#include "mpt/runtime/sdk_hle.hpp"
#include "mpt/runtime/wpad_hle.hpp"
#include "mpt/runtime/guest_threads.hpp"
#include "mpt/diagnostics/log.hpp"
#include "mpt/memory/endian.hpp"

#include <algorithm>
#include <cstdio>
#include <array>
#include <atomic>
#include <mutex>
#include <cstring>
#include <iterator>

namespace mpt::rt {
namespace {

std::uint32_t find_function_start_backwards(const std::uint8_t* mem1,
                                            std::uint32_t text_offset) noexcept {
  // Walk backwards at most 64 instructions looking for standard EABI prologue `stwu r1, -N(r1)`.
  const std::uint32_t limit = text_offset > 256u ? text_offset - 256u : 0x4000u;
  for (std::uint32_t off = text_offset; off >= limit; off -= 4u) {
    const std::uint32_t w = mpt::mem::read_be32(mem1 + off);
    if ((w & 0xFFFF0000u) == 0x94210000u) {
      return 0x80000000u + off;
    }
    if (w == 0x4E800020u && off < text_offset) {
      return 0x80000000u + off + 4u;
    }
    if (off < 4u) break;
  }
  return 0;
}

// Locates a NUL-terminated string in MEM1 (searching from the start of .data onwards).
std::uint32_t find_cstring(const std::uint8_t* mem1, std::string_view needle) noexcept {
  const std::size_t mem1_sz = mpt::mem::GuestMemory::kMem1Size;
  for (std::size_t off = 0x4000u; off + needle.size() + 1u <= mem1_sz; ++off) {
    if (std::memcmp(mem1 + off, needle.data(), needle.size()) == 0 &&
        mem1[off + needle.size()] == 0u && (off == 0u || mem1[off - 1u] == 0u)) {
      return static_cast<std::uint32_t>(0x80000000u + off);
    }
  }
  return 0;
}

// Returns MEM1 offsets of `addi/ori rX, rY, lo` instructions completing a `lis rY, hi` that
// materialises `target_va` (per-function register tracking reset at each blr).
std::vector<std::uint32_t> find_address_xrefs(const std::uint8_t* mem1, std::uint32_t target_va) {
  std::vector<std::uint32_t> hits;
  std::uint32_t hi_vals[32]{};
  bool hi_valid[32]{};
  for (std::uint32_t off = 0x6000u; off + 4u <= 0x00600000u; off += 4u) {
    const std::uint32_t w = mpt::mem::read_be32(mem1 + off);
    const std::uint32_t op = w >> 26;
    const std::uint32_t rd = (w >> 21) & 31u;
    const std::uint32_t ra = (w >> 16) & 31u;
    if (op == 15u && ra == 0u) {
      hi_vals[rd] = static_cast<std::uint32_t>(static_cast<std::int16_t>(w & 0xFFFFu)) << 16;
      hi_valid[rd] = true;
    } else if ((op == 14u || op == 24u) && hi_valid[ra]) {
      const std::uint32_t ea =
          (op == 14u) ? (hi_vals[ra] + static_cast<std::uint32_t>(static_cast<std::int16_t>(w & 0xFFFFu)))
                      : (hi_vals[ra] | (w & 0xFFFFu));
      if (ea == target_va) {
        hits.push_back(off);
      }
    }
    if (w == 0x4E800020u) {
      std::memset(hi_valid, 0, sizeof(hi_valid));
    }
  }
  return hits;
}

RuntimeDispatcher* g_panic_dispatcher = nullptr;

// WPADProbe(s32 chan, u32* type): channel 0 is a connected core Wii Remote (WpadHle input source);
// the other channels report WPAD_ERR_NO_CONTROLLER.
constexpr std::uint32_t kWpadErrNone = 0u;
constexpr std::uint32_t kWpadErrNoController = 0xFFFFFFFFu; // -1
constexpr std::uint32_t kWpadDevCore = 0u;

// WPAD connection emulation. With the Bluetooth stack bypassed no Wii Remote ever connects, so the
// guest connect callbacks (registered via WPADSetConnectCallback, e.g. by KPAD) are captured and a
// "channel 0 connected" event is delivered later from interrupt context, as the BT stack would.
struct WpadConnState {
  GuestFn original_set_connect_cb = nullptr;
  std::array<std::uint32_t, 4> connect_cbs{};
  bool connect_pending = false;
  bool connected = false;
  std::uint32_t registrations = 0;
  std::uint32_t deliveries = 0;
};
WpadConnState g_wpad;

constexpr std::uint64_t kWpadSampleHz = 100u; // core Wii Remote continuous report rate

struct WpadSamplingState {
  GuestFn original_set_sampling_cb = nullptr;
  GuestFn original_read = nullptr; // WPADRead before the HLE override (presence = discovered)
  std::array<std::uint32_t, 4> sampling_cbs{};
  std::uint64_t last_sample_tb = 0;
  std::uint32_t samples_delivered = 0;
};
WpadSamplingState g_wpad_sampling;

// Input for the emulated Wii Remote, published by the host input thread and read by the guest
// (neutral until published, e.g. headless tests). Copied under a lock: the guest runs on its own
// thread in windowed mode.
std::mutex g_wpad_input_mutex;
WpadHle g_wpad_input{};
std::atomic<std::uint16_t> g_wpad_forced_buttons{0};
std::atomic<bool> g_wpad_forced_pulse{false};
std::atomic<std::uint32_t> g_wpad_reads{0};

// WPADRead(s32 chan, WPADStatus* status): the emulated core Wii Remote state from WpadHle.
void wpad_read_hle(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  WpadHle src;
  {
    const std::lock_guard<std::mutex> lock(g_wpad_input_mutex);
    src = g_wpad_input;
  }
  const std::uint32_t chan = ctx.gpr[3];
  const std::uint32_t status = ctx.gpr[4];
  ++g_wpad_reads;
  src.write_wpad_status(mem, status, static_cast<int>(chan), false);
  std::uint16_t forced = g_wpad_forced_buttons.load(std::memory_order_relaxed);
  // Pulse mode: pressed for 20 of every 100 reads (~0.2 s per second at 100 Hz sampling), so the
  // game sees repeated fresh presses instead of one press held from the first sample.
  if (g_wpad_forced_pulse.load(std::memory_order_relaxed) && (g_wpad_reads.load(std::memory_order_relaxed) % 100u) >= 20u) {
    forced = 0;
  }
  if (chan == 0u && status != 0u && forced != 0u) {
    mem.write_u16(status, static_cast<std::uint16_t>(mem.read_u16(status) | forced));
  }
}

void wpad_set_sampling_callback_hle(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  const std::uint32_t chan = ctx.gpr[3];
  const std::uint32_t cb = ctx.gpr[4];
  if (g_wpad_sampling.original_set_sampling_cb != nullptr) {
    g_wpad_sampling.original_set_sampling_cb(ctx, mem);
  }
  if (chan < g_wpad_sampling.sampling_cbs.size()) {
    if (g_wpad_sampling.sampling_cbs[chan] != cb) {
      MPT_LOG_INFO(mpt::diag::LogCategory::Input, "WPAD: channel {} sampling callback -> 0x{:08X}", chan, cb);
    }
    g_wpad_sampling.sampling_cbs[chan] = cb;
  }
}

void wpad_set_connect_callback_hle(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  const std::uint32_t chan = ctx.gpr[3];
  const std::uint32_t cb = ctx.gpr[4];
  if (g_wpad.original_set_connect_cb != nullptr) {
    g_wpad.original_set_connect_cb(ctx, mem); // keeps WPAD's own bookkeeping; returns the old cb
  }
  if (chan < g_wpad.connect_cbs.size()) {
    g_wpad.connect_cbs[chan] = cb;
    ++g_wpad.registrations;
    if (chan == 0u && cb != 0u && !g_wpad.connected) {
      g_wpad.connect_pending = true;
    }
  }
}

void wpad_probe_hle(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  const std::uint32_t chan = ctx.gpr[3];
  const std::uint32_t type_ptr = ctx.gpr[4];
  if (chan == 0u) {
    if (type_ptr != 0u) {
      mem.write_u32(type_ptr, kWpadDevCore);
    }
    ctx.gpr[3] = kWpadErrNone;
  } else {
    ctx.gpr[3] = kWpadErrNoController;
  }
}

void log_guest_text(std::string_view prefix, std::string text) {
  while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
    text.pop_back();
  }
  if (!text.empty()) {
    MPT_LOG_INFO(mpt::diag::LogCategory::OS, "{}{}", prefix, text);
  }
}

} // namespace

SdkDiscoverySummary SdkHleManager::scan_and_install(const mpt::mem::GuestMemory& mem,
                                                    RuntimeDispatcher& disp,
                                                    WiiOsRuntime& os) {
  (void)disp;
  (void)os;
  m_summary = SdkDiscoverySummary{};
  m_ios_fds.clear();
  m_next_fd = 1;

  // Scan MEM1 (24 MiB) for "<< RVL_SDK - <MOD>" version strings.
  const std::uint8_t* mem1 = mem.translate_ram(0x80000000u, mpt::mem::GuestMemory::kMem1Size);
  if (!mem1) {
    return m_summary;
  }
  const std::size_t mem1_sz = mpt::mem::GuestMemory::kMem1Size;
  constexpr char kNeedle[] = "<< RVL_SDK - ";
  constexpr std::size_t kNeedleLen = sizeof(kNeedle) - 1;

  struct SdkStringHit {
    std::string module_tag;
    std::uint32_t va = 0;
  };
  std::vector<SdkStringHit> sdk_hits;

  for (std::size_t off = 0x4000u; off + kNeedleLen < mem1_sz; ++off) {
    if (std::memcmp(mem1 + off, kNeedle, kNeedleLen) == 0) {
      std::string full;
      for (std::size_t k = 0; k < 128 && off + k < mem1_sz; ++k) {
        const char ch = static_cast<char>(mem1[off + k]);
        if (ch == '\0') break;
        full.push_back(ch);
      }
      m_summary.sdk_version_strings.push_back(full);
      std::string tag;
      for (std::size_t k = kNeedleLen; k < full.size(); ++k) {
        if (full[k] == ' ' || full[k] == '\t') break;
        tag.push_back(full[k]);
      }
      if (!tag.empty()) {
        sdk_hits.push_back({tag, static_cast<std::uint32_t>(0x80000000u + off)});
      }
    }
  }

  // Scan .text region for lis+addi/ori xrefs referencing the discovered RVL_SDK strings.
  std::uint32_t hi_vals[32]{};
  bool hi_valid[32]{};
  for (std::uint32_t off = 0x6000u; off + 4u <= 0x00600000u; off += 4u) {
    const std::uint32_t w = mpt::mem::read_be32(mem1 + off);
    const std::uint32_t op = w >> 26;
    const std::uint32_t rd = (w >> 21) & 31u;
    const std::uint32_t ra = (w >> 16) & 31u;
    if (op == 15u && ra == 0u) {
      const std::int32_t simm = static_cast<std::int16_t>(w & 0xFFFFu);
      hi_vals[rd] = static_cast<std::uint32_t>(simm) << 16;
      hi_valid[rd] = true;
    } else if ((op == 14u || op == 24u) && hi_valid[ra]) {
      const std::uint32_t ea = (op == 14u)
                                   ? (hi_vals[ra] + static_cast<std::uint32_t>(static_cast<std::int16_t>(w & 0xFFFFu)))
                                   : (hi_vals[ra] | (w & 0xFFFFu));
      for (const auto& hit : sdk_hits) {
        if (hit.va == ea) {
          const std::uint32_t fn_addr = find_function_start_backwards(mem1, off);
          if (fn_addr != 0u && !m_summary.symbols.contains(hit.module_tag + "Init")) {
            m_summary.symbols[hit.module_tag + "Init"] = fn_addr;
          }
        }
      }
    }
    if (w == 0x4E800020u) {
      std::memset(hi_valid, 0, sizeof(hi_valid));
    }
  }

  MPT_LOG_INFO(mpt::diag::LogCategory::OS,
               "RVL_SDK scan found {} module strings, {} init symbol candidate(s).",
               m_summary.sdk_version_strings.size(),
               m_summary.symbols.size());
  for (const auto& [name, addr] : m_summary.symbols) {
    MPT_LOG_INFO(mpt::diag::LogCategory::OS, "  SDK candidate: {} @ 0x{:08X}", name, addr);
  }

  if (auto it = m_summary.symbols.find("WPADInit"); it != m_summary.symbols.end()) {
    MPT_LOG_INFO(mpt::diag::LogCategory::Input,
                 "Discovered WPADInit candidate @ 0x{:08X}", it->second);
  }

  // Locate WUDInit and BTE_Init via RVL_SDK wud.a string "BTA_Init() is started\n".
  // WUDInit references that string, calls WUD_DEBUGPrint (1st bl), then calls BTE_Init (2nd bl).
  constexpr char kBtaStartNeedle[] = "BTA_Init() is started\n";
  std::uint32_t bta_str_va = 0;
  for (std::size_t off = 0x4000u; off + sizeof(kBtaStartNeedle) <= mem1_sz; ++off) {
    if (std::memcmp(mem1 + off, kBtaStartNeedle, sizeof(kBtaStartNeedle) - 1u) == 0) {
      bta_str_va = static_cast<std::uint32_t>(0x80000000u + off);
      break;
    }
  }
  if (bta_str_va != 0u) {
    std::memset(hi_valid, 0, sizeof(hi_valid));
    for (std::uint32_t off = 0x6000u; off + 4u <= 0x00600000u; off += 4u) {
      const std::uint32_t w = mpt::mem::read_be32(mem1 + off);
      const std::uint32_t op = w >> 26;
      const std::uint32_t rd = (w >> 21) & 31u;
      const std::uint32_t ra = (w >> 16) & 31u;
      if (op == 15u && ra == 0u) {
        const std::int32_t simm = static_cast<std::int16_t>(w & 0xFFFFu);
        hi_vals[rd] = static_cast<std::uint32_t>(simm) << 16;
        hi_valid[rd] = true;
      } else if ((op == 14u || op == 24u) && hi_valid[ra]) {
        const std::uint32_t ea =
            (op == 14u)
                ? (hi_vals[ra] + static_cast<std::uint32_t>(static_cast<std::int16_t>(w & 0xFFFFu)))
                : (hi_vals[ra] | (w & 0xFFFFu));
        if (ea == bta_str_va) {
          const std::uint32_t wud_init_fn = find_function_start_backwards(mem1, off);
          if (wud_init_fn != 0u) {
            m_summary.symbols["WUDInit"] = wud_init_fn;
          }
          int bl_count = 0;
          for (std::uint32_t scan = off + 4u; scan <= off + 32u && scan + 4u <= 0x00600000u;
               scan += 4u) {
            const std::uint32_t bw = mpt::mem::read_be32(mem1 + scan);
            if (bw == 0x4E800020u) {
              break;
            }
            if ((bw & 0xFC000003u) == 0x48000001u) {
              ++bl_count;
              if (bl_count == 2) {
                std::int32_t li = static_cast<std::int32_t>(bw & 0x03FFFFFCu);
                if (li & 0x02000000) {
                  li |= static_cast<std::int32_t>(0xFC000000u);
                }
                const std::uint32_t bte_init_fn =
                    (0x80000000u + scan) + static_cast<std::uint32_t>(li);
                m_summary.symbols["BTE_Init"] = bte_init_fn;
                disp.register_hle_override(
                    bte_init_fn, [](PpcContext& ctx, mpt::mem::GuestMemory&) {
                      MPT_LOG_INFO(mpt::diag::LogCategory::Input,
                                   "HLE BTE_Init() -> bypassed USB Bluetooth HCI for SDL3 WpadHle");
                      ctx.gpr[3] = 0u;
                    });
                MPT_LOG_INFO(mpt::diag::LogCategory::OS,
                             "  SDK override: BTE_Init @ 0x{:08X} (via WUDInit @ 0x{:08X})",
                             bte_init_fn, wud_init_fn);
                break;
              }
            }
          }
          break;
        }
      }
      if (w == 0x4E800020u) {
        std::memset(hi_valid, 0, sizeof(hi_valid));
      }
    }
  }
  discover_wud_get_status(mem1, disp);
  discover_os_report_panic(mem1, disp);
  install_static_symbol_overrides(disp);
  discover_wpad_sampling(mem1, disp);
  if (GuestThreadSwitcher::instance().install(mem1, disp)) {
    m_summary.symbols["OSSaveContext"] = GuestThreadSwitcher::instance().save_context_addr();
    m_summary.symbols["OSLoadContext"] = GuestThreadSwitcher::instance().load_context_addr();
  }
  return m_summary;
}

void SdkHleManager::set_static_symbols(std::unordered_map<std::string, std::uint32_t> symbols) {
  m_static_symbols = std::move(symbols);
}

std::optional<std::uint32_t> SdkHleManager::static_symbol(std::string_view name) const {
  if (auto it = m_static_symbols.find(std::string(name)); it != m_static_symbols.end()) {
    return it->second;
  }
  return std::nullopt;
}

void SdkHleManager::deliver_deferred_events(const RuntimeDispatcher& disp,
                                            PpcContext& ctx,
                                            mpt::mem::GuestMemory& mem) {
  if (disp.is_halted()) {
    return;
  }
  // Same frame discipline as interrupt delivery: run the callback on a scratch frame below the
  // interrupted stack with external interrupts masked, then restore the interrupted context.
  auto run_callback = [&](std::uint32_t cb, std::uint32_t r3, std::uint32_t r4) {
    const PpcContext saved = ctx;
    ctx.msr &= ~0x8000u;
    ctx.gpr[1] = (ctx.gpr[1] - 64u) & ~15u;
    ctx.gpr[3] = r3;
    ctx.gpr[4] = r4;
    ctx.lr = 0x80003000u;
    try {
      disp.call(cb, ctx, mem);
    } catch (...) {
      ctx = saved;
      throw;
    }
    ctx = saved;
  };

  if (g_wpad.connect_pending) {
    g_wpad.connect_pending = false;
    g_wpad.connected = true;
    if (const std::uint32_t cb = g_wpad.connect_cbs[0]; cb != 0u) {
      ++g_wpad.deliveries;
      MPT_LOG_INFO(mpt::diag::LogCategory::OS, "WPAD: delivering channel 0 connect to callback 0x{:08X}", cb);
      run_callback(cb, 0u, kWpadErrNone);
    }
    return;
  }

  // Wii Remote reports: invoke the channel 0 sampling callback at kWpadSampleHz of guest time.
  const std::uint32_t sample_cb = g_wpad_sampling.sampling_cbs[0];
  if (!g_wpad.connected || sample_cb == 0u || g_wpad_sampling.original_read == nullptr) {
    return;
  }
  const std::uint64_t tb = (static_cast<std::uint64_t>(ctx.tbu) << 32) | ctx.tbl;
  const std::uint32_t bus_hz = mem.read_u32(0x800000F8u);
  const std::uint64_t ticks_per_sample = (bus_hz != 0u ? bus_hz / 4u : 60750000u) / kWpadSampleHz;
  if (g_wpad_sampling.last_sample_tb != 0u && tb - g_wpad_sampling.last_sample_tb < ticks_per_sample) {
    return;
  }
  g_wpad_sampling.last_sample_tb = tb;
  ++g_wpad_sampling.samples_delivered;
  run_callback(sample_cb, 0u, 0u);
}

void SdkHleManager::publish_wpad_input(const WpadHle& input) {
  const std::lock_guard<std::mutex> lock(g_wpad_input_mutex);
  g_wpad_input = input;
}

void SdkHleManager::set_wpad_forced_buttons(std::uint16_t buttons, bool pulse) noexcept {
  g_wpad_forced_buttons.store(buttons, std::memory_order_relaxed);
  g_wpad_forced_pulse.store(pulse, std::memory_order_relaxed);
}

SdkHleManager::WpadEmulationStats SdkHleManager::wpad_stats() noexcept {
  return {g_wpad.registrations, g_wpad.deliveries, g_wpad.connected,
          g_wpad_sampling.samples_delivered, g_wpad_reads.load(std::memory_order_relaxed)};
}

void SdkHleManager::reset_wpad_emulation() noexcept {
  g_wpad = WpadConnState{};
  g_wpad_sampling = WpadSamplingState{};
  g_wpad_reads.store(0, std::memory_order_relaxed);
  const std::lock_guard<std::mutex> lock(g_wpad_input_mutex);
  g_wpad_input = WpadHle{};
}

// WPADSetSamplingCallback is not imported by any RSO (absent from selfile.sel); it is the function
// referencing WPAD's "WPADSetSamplingCallback()\n" debug string.
void SdkHleManager::discover_wpad_sampling(const std::uint8_t* mem1, RuntimeDispatcher& disp) {
  const std::uint32_t str = find_cstring(mem1, "WPADSetSamplingCallback()\n");
  if (str == 0u) {
    return;
  }
  std::uint32_t found = 0;
  for (const std::uint32_t xref : find_address_xrefs(mem1, str)) {
    const std::uint32_t fn = find_function_start_backwards(mem1, xref);
    if (fn == 0u || (found != 0u && fn != found)) {
      return; // ambiguous
    }
    found = fn;
  }
  if (found == 0u) {
    return;
  }
  g_wpad_sampling.original_set_sampling_cb = disp.resolve(found);
  if (g_wpad_sampling.original_set_sampling_cb == nullptr) {
    return;
  }
  disp.register_hle_override(found, &wpad_set_sampling_callback_hle);
  m_summary.symbols["WPADSetSamplingCallback"] = found;
  MPT_LOG_INFO(mpt::diag::LogCategory::OS,
               "  SDK override: WPADSetSamplingCallback @ 0x{:08X} (captures sampling callbacks)", found);

  // WPADRead(chan, status): within WPAD (around WPADSetSamplingCallback) the only function whose
  // first 40 instructions select the channel's double-buffered 96-byte report
  // (`lbz rX,0x8C8(rY)` index, `cntlzw`, `mulli rX,rY,96`, receive buffers at +0xA0) and check the
  // report's error byte (`lbz rX,0xC9(rY)`).
  const std::uint32_t lo = found > 0x80004000u + 0x4000u ? found - 0x4000u : 0x80004000u;
  const std::uint32_t hi = found + 0x4000u;
  std::uint32_t read_fn = 0;
  int matches = 0;
  for (std::uint32_t a = lo; a < hi; a += 4u) {
    const std::uint32_t w0 = mpt::mem::read_be32(mem1 + (a - 0x80000000u));
    if ((w0 & 0xFFFF8000u) != 0x94218000u) { // stwu r1,-N(r1)
      continue;
    }
    bool has_idx = false;
    bool has_clz = false;
    bool has_mul = false;
    bool has_rx = false;
    bool has_err = false;
    for (std::uint32_t k = 1; k < 40u; ++k) {
      const std::uint32_t w = mpt::mem::read_be32(mem1 + (a + k * 4u - 0x80000000u));
      if ((w & 0xFFFF8000u) == 0x94218000u || w == 0x4E800020u) {
        break; // next function / return
      }
      has_idx |= (w & 0xFC00FFFFu) == 0x880008C8u;
      has_clz |= (w & 0xFC00FFFFu) == 0x7C000034u;
      has_mul |= (w & 0xFC00FFFFu) == 0x1C000060u;
      has_rx |= (w & 0xFC00FFFFu) == 0x380000A0u;  // addi rX,rY,0xA0 (receive buffers)
      has_err |= (w & 0xFC00FFFFu) == 0x880000C9u; // lbz rX,0xC9(rY) (status.err)
    }
    if (has_idx && has_clz && has_mul && has_rx && has_err) {
      read_fn = a;
      ++matches;
    }
  }
  if (matches != 1) {
    MPT_LOG_WARN(mpt::diag::LogCategory::OS, "  WPADRead not identified ({} candidates)", matches);
    return;
  }
  g_wpad_sampling.original_read = disp.resolve(read_fn);
  if (g_wpad_sampling.original_read == nullptr) {
    return;
  }
  disp.register_hle_override(read_fn, &wpad_read_hle);
  m_summary.symbols["WPADRead"] = read_fn;
  MPT_LOG_INFO(mpt::diag::LogCategory::OS, "  SDK override: WPADRead @ 0x{:08X} -> WpadHle", read_fn);
}

void SdkHleManager::install_static_symbol_overrides(RuntimeDispatcher& disp) {
  if (const auto set_cb = static_symbol("WPADSetConnectCallback")) {
    g_wpad.original_set_connect_cb = disp.resolve(*set_cb);
    if (g_wpad.original_set_connect_cb != nullptr) {
      disp.register_hle_override(*set_cb, &wpad_set_connect_callback_hle);
      m_summary.symbols["WPADSetConnectCallback"] = *set_cb;
      MPT_LOG_INFO(mpt::diag::LogCategory::OS,
                   "  SDK override: WPADSetConnectCallback @ 0x{:08X} (captures connect callbacks)", *set_cb);
    }
  }
  if (const auto probe = static_symbol("WPADProbe")) {
    disp.register_hle_override(*probe, &wpad_probe_hle);
    m_summary.symbols["WPADProbe"] = *probe;
    MPT_LOG_INFO(mpt::diag::LogCategory::OS,
                 "  SDK override: WPADProbe @ 0x{:08X} (static module symbol) -> channel 0 core",
                 *probe);
  }
}

void SdkHleManager::discover_os_report_panic(const std::uint8_t* mem1, RuntimeDispatcher& disp) {
  g_panic_dispatcher = &disp;

  // PPCHalt: sync; nop; li r3,0; nop; b -12 (spins forever). Halt the dispatcher instead.
  static constexpr std::uint32_t kPpcHalt[] = {0x7C0004ACu, 0x60000000u, 0x38600000u, 0x60000000u,
                                               0x4BFFFFF4u};
  std::uint32_t ppc_halt = 0;
  for (std::uint32_t off = 0x6000u; off + sizeof(kPpcHalt) <= 0x00600000u; off += 4u) {
    bool ok = true;
    for (std::size_t k = 0; k < std::size(kPpcHalt) && ok; ++k) {
      ok = mpt::mem::read_be32(mem1 + off + k * 4u) == kPpcHalt[k];
    }
    if (ok) {
      ppc_halt = 0x80000000u + off;
      break;
    }
  }
  if (ppc_halt == 0u) {
    return;
  }
  m_summary.symbols["PPCHalt"] = ppc_halt;
  disp.register_hle_override(ppc_halt, [](PpcContext&, mpt::mem::GuestMemory&) {
    g_panic_dispatcher->halt_now("Guest PPCHalt");
  });
  MPT_LOG_INFO(mpt::diag::LogCategory::OS, "  SDK override: PPCHalt @ 0x{:08X}", ppc_halt);

  // OSPanic(file, line, fmt, ...) is variadic (its prologue tests CR bit 6 before spilling FPR
  // args), references " in \"%s\" on line %d.\n" and ends in PPCHalt. OSReport is the target it
  // calls most often (location line, back-chain header and one line per frame).
  const std::uint32_t loc_str = find_cstring(mem1, " in \"%s\" on line %d.\n");
  if (loc_str == 0u) {
    return;
  }
  for (const std::uint32_t xref : find_address_xrefs(mem1, loc_str)) {
    const std::uint32_t fn = find_function_start_backwards(mem1, xref);
    if (fn == 0u) {
      continue;
    }
    const std::uint32_t fn_off = fn - 0x80000000u;
    bool variadic = false;
    bool calls_halt = false;
    std::unordered_map<std::uint32_t, int> bl_counts;
    for (std::uint32_t off = fn_off; off + 4u <= 0x00600000u && off < fn_off + 0x400u; off += 4u) {
      const std::uint32_t w = mpt::mem::read_be32(mem1 + off);
      if (w == 0x4E800020u) {
        break;
      }
      if (off < fn_off + 48u && (w & 0xFFFF0000u) == 0x40860000u) {
        variadic = true; // bne cr1, skip_fpr_spill
      }
      if ((w & 0xFC000003u) == 0x48000001u) {
        std::int32_t li = static_cast<std::int32_t>(w & 0x03FFFFFCu);
        if (li & 0x02000000) {
          li |= static_cast<std::int32_t>(0xFC000000u);
        }
        const std::uint32_t target = (0x80000000u + off) + static_cast<std::uint32_t>(li);
        calls_halt = calls_halt || target == ppc_halt;
        ++bl_counts[target];
      }
    }
    if (!variadic || !calls_halt) {
      continue;
    }
    std::uint32_t report_fn = 0;
    int best = 1;
    for (const auto& [target, count] : bl_counts) {
      if (count > best) {
        best = count;
        report_fn = target;
      }
    }
    if (report_fn == 0u) {
      continue;
    }
    m_summary.symbols["OSPanic"] = fn;
    m_summary.symbols["OSReport"] = report_fn;
    disp.register_hle_override(report_fn, [](PpcContext& ctx, mpt::mem::GuestMemory& mem) {
      log_guest_text("[OSReport] ", format_guest_printf(ctx, mem, ctx.gpr[3], 4u));
    });
    disp.register_hle_override(fn, [](PpcContext& ctx, mpt::mem::GuestMemory& mem) {
      const std::string file = WiiOsRuntime::read_guest_cstr(mem, ctx.gpr[3], 256);
      const std::uint32_t line = ctx.gpr[4];
      const std::string msg = format_guest_printf(ctx, mem, ctx.gpr[5], 6u);
      log_guest_text("[OSPanic] ", file + ":" + std::to_string(line) + ": " + msg);
      g_panic_dispatcher->halt_now("Guest OSPanic at " + file + ":" + std::to_string(line) +
                                   ": " + msg);
    });
    MPT_LOG_INFO(mpt::diag::LogCategory::OS,
                 "  SDK override: OSPanic @ 0x{:08X}, OSReport @ 0x{:08X}", fn, report_fn);
    break;
  }
}

void SdkHleManager::discover_wud_get_status(const std::uint8_t* mem1, RuntimeDispatcher& disp) {
  // WUDGetStatus (wud.a) shape, returning the signed status byte of the WUD control block:
  //   stwu r1,-16(r1); mflr r0; stw r0,20(r1); stw r31,12(r1); bl OSDisableInterrupts;
  //   lis r4,hi; addi r4,r4,lo; lbz r31,off(r4); bl OSRestoreInterrupts; extsb r3,r31; lwz r31,12(r1)
  // WPADGetStatus is a tail call (`b WUDGetStatus`). With BTE_Init bypassed the WUD state machine
  // never reaches its "setup" state, so we report WPAD_STATE_SETUP (3) once WUDInit has run.
  struct Masked {
    std::uint32_t mask;
    std::uint32_t value;
  };
  static constexpr Masked kPattern[] = {
      {0xFFFFFFFFu, 0x9421FFF0u}, {0xFFFFFFFFu, 0x7C0802A6u}, {0xFFFFFFFFu, 0x90010014u},
      {0xFFFFFFFFu, 0x93E1000Cu}, {0xFC000003u, 0x48000001u}, {0xFFFF0000u, 0x3C800000u},
      {0xFFFF0000u, 0x38840000u}, {0xFFFF0000u, 0x8BE40000u}, {0xFC000003u, 0x48000001u},
      {0xFFFFFFFFu, 0x7FE30774u}, {0xFFFFFFFFu, 0x83E1000Cu},
  };
  constexpr std::uint32_t kPatternLen = static_cast<std::uint32_t>(std::size(kPattern));

  std::uint32_t lo_bound = 0x6000u;
  std::uint32_t hi_bound = 0x00600000u;
  if (auto it = m_summary.symbols.find("WUDInit"); it != m_summary.symbols.end()) {
    // Restrict the search to the wud.a module neighbourhood around WUDInit.
    const std::uint32_t center = it->second - 0x80000000u;
    lo_bound = center > 0x4000u ? center - 0x4000u : 0x6000u;
    hi_bound = std::min<std::uint32_t>(center + 0x4000u, 0x00600000u);
  } else {
    return;
  }

  std::uint32_t found = 0;
  int matches = 0;
  for (std::uint32_t off = lo_bound; off + kPatternLen * 4u <= hi_bound; off += 4u) {
    bool ok = true;
    for (std::uint32_t k = 0; k < kPatternLen; ++k) {
      if ((mpt::mem::read_be32(mem1 + off + k * 4u) & kPattern[k].mask) != kPattern[k].value) {
        ok = false;
        break;
      }
    }
    if (ok) {
      ++matches;
      if (found == 0u) found = 0x80000000u + off;
    }
  }
  if (matches != 1) {
    MPT_LOG_WARN(mpt::diag::LogCategory::Input,
                 "WUDGetStatus signature matched {} candidate(s) near WUDInit; not overriding.",
                 matches);
    return;
  }

  m_summary.symbols["WUDGetStatus"] = found;
  disp.register_hle_override(found, [](PpcContext& ctx, mpt::mem::GuestMemory&) {
    ctx.gpr[3] = kWpadStateSetup;
  });
  MPT_LOG_INFO(mpt::diag::LogCategory::OS,
               "  SDK override: WUDGetStatus @ 0x{:08X} -> WPAD_STATE_SETUP ({})", found,
               kWpadStateSetup);
}

std::int32_t SdkHleManager::ios_open(std::string_view path) {
  const std::int32_t fd = m_next_fd++;
  m_ios_fds[fd] = std::string(path);
  MPT_LOG_DEBUG(mpt::diag::LogCategory::OS, "IOS_Open('{}') -> fd={}", path, fd);
  return fd;
}

std::int32_t SdkHleManager::ios_close(std::int32_t fd) {
  if (m_ios_fds.erase(fd) == 0) {
    return -4; // IPC_EINVAL
  }
  return 0;
}

std::string_view SdkHleManager::ios_fd_path(std::int32_t fd) const noexcept {
  auto it = m_ios_fds.find(fd);
  return it != m_ios_fds.end() ? std::string_view(it->second) : std::string_view{};
}

std::string SdkHleManager::format_guest_printf(const PpcContext& ctx,
                                               const mpt::mem::GuestMemory& mem,
                                               std::uint32_t fmt_addr,
                                               std::uint32_t first_arg_gpr) {
  const std::string fmt = WiiOsRuntime::read_guest_cstr(mem, fmt_addr, 1024);
  std::string out;
  out.reserve(fmt.size() + 32);

  std::uint32_t next_gpr = first_arg_gpr;
  std::uint32_t next_fpr = 1u;
  std::uint32_t stack_off = 8u; // caller backchain(4) + lr(4) + overflow args

  auto next_u32_arg = [&]() -> std::uint32_t {
    if (next_gpr <= 10u) {
      return ctx.gpr[next_gpr++];
    }
    const std::uint32_t v = mem.read_u32(ctx.gpr[1] + stack_off);
    stack_off += 4u;
    return v;
  };

  for (std::size_t i = 0; i < fmt.size(); ++i) {
    if (fmt[i] != '%' || i + 1 >= fmt.size()) {
      out.push_back(fmt[i]);
      continue;
    }
    std::string spec = "%";
    ++i;
    while (i < fmt.size() &&
           (fmt[i] == '-' || fmt[i] == '+' || fmt[i] == ' ' || fmt[i] == '0' ||
            fmt[i] == '#' || (fmt[i] >= '1' && fmt[i] <= '9') || fmt[i] == '.')) {
      spec.push_back(fmt[i++]);
    }
    bool is_long = false;
    if (i < fmt.size() && fmt[i] == 'l') {
      is_long = true;
      ++i;
      if (i < fmt.size() && fmt[i] == 'l') ++i;
    }
    if (i >= fmt.size()) break;
    const char conv = fmt[i];
    spec.push_back(conv);

    char tmp[256]{};
    if (conv == '%') {
      out.push_back('%');
    } else if (conv == 's') {
      const std::uint32_t s_addr = next_u32_arg();
      out += (s_addr != 0u) ? WiiOsRuntime::read_guest_cstr(mem, s_addr, 512) : "(null)";
    } else if (conv == 'c') {
      out.push_back(static_cast<char>(next_u32_arg() & 0xFFu));
    } else if (conv == 'd' || conv == 'i') {
      std::snprintf(tmp, sizeof(tmp), spec.c_str(), static_cast<int>(next_u32_arg()));
      out += tmp;
    } else if (conv == 'u' || conv == 'x' || conv == 'X' || conv == 'o') {
      std::snprintf(tmp, sizeof(tmp), spec.c_str(), next_u32_arg());
      out += tmp;
    } else if (conv == 'p') {
      std::snprintf(tmp, sizeof(tmp), "0x%08X", next_u32_arg());
      out += tmp;
    } else if (conv == 'f' || conv == 'g' || conv == 'e') {
      const double dv = (next_fpr <= 8u) ? ctx.fpr[next_fpr++].d() : 0.0;
      std::snprintf(tmp, sizeof(tmp), spec.c_str(), dv);
      out += tmp;
    } else {
      (void)is_long;
      out.push_back('%');
      out.push_back(conv);
    }
  }
  return out;
}

} // namespace mpt::rt
