#include "mpt/runtime/sdk_hle.hpp"
#include "mpt/runtime/wpad_hle.hpp"
#include "mpt/runtime/guest_threads.hpp"
#include "mpt/diagnostics/log.hpp"
#include "mpt/runtime/prime_controls.hpp"
#include "mpt/memory/endian.hpp"

#include <algorithm>
#include <cstdio>
#include <array>
#include <atomic>
#include <mutex>
#include <cstring>
#include <fstream>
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
RuntimeDispatcher* g_exec_dispatcher = nullptr;
SdkHleManager::ExecRequest g_exec_request;

// Name of the file whose FST offset field (disc offset >> 2) is `offset_field`, from the FST the
// apploader published at [0x80000038].
std::string fst_file_at(mpt::mem::GuestMemory& mem, std::uint32_t offset_field) {
  const std::uint32_t fst = mem.read_u32(0x80000038u);
  if (fst < 0x80000000u || fst >= 0x81800000u) {
    return {};
  }
  const std::uint32_t count = mem.read_u32(fst + 8u); // root entry: number of entries
  if (count > 0x100000u) {
    return {};
  }
  for (std::uint32_t i = 1; i < count; ++i) {
    const std::uint32_t type_name = mem.read_u32(fst + i * 12u);
    if ((type_name >> 24) == 0u && mem.read_u32(fst + i * 12u + 4u) == offset_field) {
      return WiiOsRuntime::read_guest_cstr(mem, fst + count * 12u + (type_name & 0x00FFFFFFu), 256);
    }
  }
  return {};
}

// The SDK's DOL boot routine behind OSExec:
//   boot(s32 offset = -1, u32 restart_code, void* save_start, void* save_end, BOOL, s32 argc, char** argv)
// argv[0] is the DOL's FST offset field (disc offset >> 2) as text. Records the request and stops the guest.
void os_exec_boot_hle(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  auto& req = g_exec_request;
  req = {};
  req.requested = true;
  const std::uint32_t argc = ctx.gpr[8];
  const std::uint32_t argv = ctx.gpr[9];
  for (std::uint32_t i = 0; i < argc && i < 16u && argv >= 0x80000000u; ++i) {
    const std::uint32_t s = mem.read_u32(argv + i * 4u);
    req.argv.push_back(s >= 0x80000000u ? WiiOsRuntime::read_guest_cstr(mem, s, 256) : std::string{});
  }
  if (!req.argv.empty() && !req.argv[0].empty() &&
      req.argv[0].find_first_not_of("0123456789") == std::string::npos) {
    req.dol_name = fst_file_at(mem, static_cast<std::uint32_t>(std::stoul(req.argv[0])));
  }
  req.boot_offset = ctx.gpr[3];
  req.restart_code = ctx.gpr[4];
  req.save_start = ctx.gpr[5];
  req.save_end = ctx.gpr[6];
  req.args_use_default = ctx.gpr[7];
  if (req.save_start >= 0x80000000u && req.save_end > req.save_start && req.save_end - req.save_start <= 0x100000u) {
    req.save_region.resize(req.save_end - req.save_start);
    mem.read_bytes(req.save_start, req.save_region.data(), req.save_region.size());
  }
  MPT_LOG_INFO(mpt::diag::LogCategory::OS,
               "OSExec: boot '{}' (argv[0]='{}', argc={}, save region 0x{:08X}-0x{:08X})", req.dol_name,
               req.argv.empty() ? std::string{} : req.argv[0], argc, req.save_start, req.save_end);
  if (g_exec_dispatcher != nullptr) {
    g_exec_dispatcher->halt_now("Guest OSExec: " + (req.dol_name.empty() ? std::string("?") : req.dol_name));
  }
  ctx.gpr[3] = 0u;
}

// WPADProbe(s32 chan, u32* type): channel 0 is a connected Wii Remote with a Nunchuk (WpadHle input source);
// the other channels report WPAD_ERR_NO_CONTROLLER.
constexpr std::uint32_t kWpadErrNone = 0u;
constexpr std::uint32_t kWpadErrNoController = 0xFFFFFFFFu; // -1
constexpr std::uint32_t kWpadDevFreestyle = 1u; // core Wii Remote + Nunchuk (the Trilogy requires one)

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
  // Extension (Nunchuk) attach: WPADSetExtensionCallback callbacks, told once the remote is connected.
  GuestFn original_set_extension_cb = nullptr;
  std::array<std::uint32_t, 4> extension_cbs{};
  bool extension_pending = false;
  std::uint32_t extension_deliveries = 0;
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

// IR pointer (DPD) and report format. Turning the Wii Remote camera on and choosing a report mode
// are Bluetooth transactions (output reports acknowledged by the remote); with the BT stack bypassed
// they never complete, so WPAD's control block keeps "camera off / buttons only" and KPAD never
// computes a pointer. These HLEs apply the requested mode at once for the emulated remote (channel
// 0), mirror it into the guest control block (`table[chan]`, DPD mode at +0x838, data format at
// +0x8B8) and deliver the WPADControlDpd completion callback from the deferred-event pump.
struct WpadDpdState {
  std::uint32_t control_block_table = 0; // WPAD's per-channel control block pointers
  std::array<std::uint32_t, 4> dpd_mode{};
  std::array<std::uint32_t, 4> data_format{};
  std::uint32_t pending_cb = 0;
  std::uint32_t pending_chan = 0;
  bool cb_pending = false;
  std::uint32_t dpd_requests = 0;
  std::uint32_t format_requests = 0;
};
WpadDpdState g_wpad_dpd;

// Accelerometer calibration. A real Wii Remote's 0 g / 1 g readings are read from its EEPROM over
// Bluetooth during the connect handshake; with the BT stack bypassed WPAD's control block keeps zeros, so
// WPADGetAccGravityUnit (1 g minus 0 g) returns 0 and KPAD divides by it: every acceleration, and the
// tilt and twist angles derived from it, becomes NaN (the MP3 "twist the Wii Remote" handles then
// never move). WpadHle reports zero-centred readings with 1 g = 106 (remote) / 204 (Nunchuk), the
// units Aurora's WPADGetAccGravityUnit returns, so 0 g is 0 and 1 g is that unit on each axis.
// Control block layout from MP3's WPADGetAccGravityUnit (0x804F8570): remote 0 g at +0x874, 1 g at
// +0x87A; Nunchuk 0 g at +0x88E, 1 g at +0x894 (three s16 each).
void wpad_write_acc_calibration(mpt::mem::GuestMemory& mem) {
  if (g_wpad_dpd.control_block_table == 0u) {
    return;
  }
  const std::uint32_t cb = mem.read_u32(g_wpad_dpd.control_block_table);
  if (cb < 0x80000000u || cb >= 0x81800000u) {
    return;
  }
  for (std::uint32_t axis = 0; axis < 3u; ++axis) {
    mem.write_u16(cb + 0x874u + axis * 2u, 0u);
    mem.write_u16(cb + 0x87Au + axis * 2u, WpadHle::kAccOneG);
    mem.write_u16(cb + 0x88Eu + axis * 2u, 0u);
    mem.write_u16(cb + 0x894u + axis * 2u, WpadHle::kNunchukAccOneG);
  }
}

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
  // Data formats 3..5 (WPAD_FMT_FREESTYLE*) carry the Nunchuk (WPADFSStatus).
  const std::uint32_t format = chan < 4u ? g_wpad_dpd.data_format[chan] : 0u;
  if (chan == 0u) {
    PrimeControls::instance().on_wpad_read(ctx, mem);
    wpad_write_acc_calibration(mem);
  }
  src.write_wpad_status(mem, status, static_cast<int>(chan), format >= 3u && format <= 5u);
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


void wpad_mirror_field(mpt::mem::GuestMemory& mem, std::uint32_t chan, std::uint32_t offset, std::uint32_t value) {
  if (g_wpad_dpd.control_block_table == 0u || chan >= 4u) {
    return;
  }
  const std::uint32_t cb = mem.read_u32(g_wpad_dpd.control_block_table + chan * 4u);
  if (cb >= 0x80000000u && cb < 0x81800000u) {
    mem.write_u32(cb + offset, value);
  }
}

// WPADControlDpd(s32 chan, u32 mode, WPADCallback cb)
void wpad_control_dpd_hle(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  const std::uint32_t chan = ctx.gpr[3];
  if (chan != 0u) {
    ctx.gpr[3] = kWpadErrNoController;
    return;
  }
  const std::uint32_t mode = ctx.gpr[4];
  ++g_wpad_dpd.dpd_requests;
  if (g_wpad_dpd.dpd_mode[chan] != mode) {
    MPT_LOG_INFO(mpt::diag::LogCategory::Input, "WPAD: channel {} DPD mode {} -> {}", chan, g_wpad_dpd.dpd_mode[chan],
                 mode);
  }
  g_wpad_dpd.dpd_mode[chan] = mode;
  wpad_mirror_field(mem, chan, 0x838u, mode);
  if (ctx.gpr[5] != 0u) {
    g_wpad_dpd.pending_cb = ctx.gpr[5];
    g_wpad_dpd.pending_chan = chan;
    g_wpad_dpd.cb_pending = true;
  }
  ctx.gpr[3] = kWpadErrNone;
}

// WPADIsDpdEnabled(s32 chan) -> current DPD mode (0 = off)
void wpad_is_dpd_enabled_hle(PpcContext& ctx, mpt::mem::GuestMemory&) {
  const std::uint32_t chan = ctx.gpr[3];
  ctx.gpr[3] = chan < 4u ? g_wpad_dpd.dpd_mode[chan] : 0u;
}

// WPADSetDataFormat(s32 chan, u32 format)
void wpad_set_data_format_hle(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  const std::uint32_t chan = ctx.gpr[3];
  if (chan != 0u) {
    ctx.gpr[3] = kWpadErrNoController;
    return;
  }
  const std::uint32_t format = ctx.gpr[4];
  ++g_wpad_dpd.format_requests;
  if (g_wpad_dpd.data_format[chan] != format) {
    MPT_LOG_INFO(mpt::diag::LogCategory::Input, "WPAD: channel {} data format {} -> {}", chan,
                 g_wpad_dpd.data_format[chan], format);
  }
  g_wpad_dpd.data_format[chan] = format;
  wpad_mirror_field(mem, chan, 0x8B8u, format);
  ctx.gpr[3] = kWpadErrNone;
}

// WPADGetDataFormat(s32 chan)
void wpad_get_data_format_hle(PpcContext& ctx, mpt::mem::GuestMemory&) {
  const std::uint32_t chan = ctx.gpr[3];
  ctx.gpr[3] = chan < 4u ? g_wpad_dpd.data_format[chan] : 0u;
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

// WPADSetExtensionCallback(s32 chan, WPADExtensionCallback cb): the BT stack calls it when an
// extension is plugged in and identified. Channel 0 always has the Nunchuk, so once the remote is
// connected the callback is told (chan 0, WPAD_DEV_FREESTYLE) from the deferred-event pump.
void wpad_set_extension_callback_hle(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  const std::uint32_t chan = ctx.gpr[3];
  const std::uint32_t cb = ctx.gpr[4];
  if (g_wpad.original_set_extension_cb != nullptr) {
    g_wpad.original_set_extension_cb(ctx, mem); // stores it in the control block; returns the old cb
  }
  if (chan < g_wpad.extension_cbs.size()) {
    g_wpad.extension_cbs[chan] = cb;
    if (chan == 0u && cb != 0u && g_wpad.connected) {
      g_wpad.extension_pending = true;
    }
  }
}

void wpad_probe_hle(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  const std::uint32_t chan = ctx.gpr[3];
  const std::uint32_t type_ptr = ctx.gpr[4];
  if (chan == 0u) {
    if (type_ptr != 0u) {
      mem.write_u32(type_ptr, kWpadDevFreestyle);
    }
    ctx.gpr[3] = kWpadErrNone;
  } else {
    ctx.gpr[3] = kWpadErrNoController;
  }
}

// WPADGetInfo(s32 chan, WPADInfo* info) / WPADGetInfoAsync(chan, info, WPADCallback cb): with the
// Bluetooth stack bypassed nothing fills the cached status report, so the guest read an empty
// battery (MP2: "Warning: Wii Remote Batteries Are Low"). Channel 0 reports a full battery (level 4
// of 4); WPADInfo is dpd, speaker, attach, lowBat, nearempty (BOOLs), then battery, led, protocol,
// firmware (u8). The async completion runs from the deferred-event pump.
struct WpadInfoState {
  std::uint32_t pending_cb = 0;
  std::uint32_t pending_chan = 0;
  bool cb_pending = false;
  std::uint32_t requests = 0;
};
WpadInfoState g_wpad_info;

std::uint32_t fill_wpad_info(std::uint32_t chan, std::uint32_t info, mpt::mem::GuestMemory& mem) {
  ++g_wpad_info.requests;
  if (chan != 0u) {
    return kWpadErrNoController;
  }
  if (info != 0u) {
    mem.write_u32(info + 0x00u, g_wpad_dpd.dpd_mode[0] != 0u ? 1u : 0u);
    mem.write_u32(info + 0x04u, 0u);
    mem.write_u32(info + 0x08u, 1u);
    mem.write_u32(info + 0x0Cu, 0u);
    mem.write_u32(info + 0x10u, 0u);
    mem.write_u8(info + 0x14u, 4u);
    mem.write_u8(info + 0x15u, 1u); // player 1 LED
    mem.write_u8(info + 0x16u, 0u);
    mem.write_u8(info + 0x17u, 0u);
  }
  return kWpadErrNone;
}

void wpad_get_info_hle(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  ctx.gpr[3] = fill_wpad_info(ctx.gpr[3], ctx.gpr[4], mem);
}

void wpad_get_info_async_hle(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  const std::uint32_t chan = ctx.gpr[3];
  const std::uint32_t cb = ctx.gpr[5];
  const std::uint32_t result = fill_wpad_info(chan, ctx.gpr[4], mem);
  if (result == kWpadErrNone && cb != 0u) {
    g_wpad_info.pending_cb = cb;
    g_wpad_info.pending_chan = chan;
    g_wpad_info.cb_pending = true;
  }
  ctx.gpr[3] = result;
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
  discover_os_exec_boot(mem1, disp);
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
    // What the BT stack's attach handshake leaves in the channel's control block: the device type
    // (+0x8BC; -1 = nothing connected, 0 = bare Wii Remote). Games that check for the Nunchuk read
    // it directly (Metroid Prime: "Please connect a Nunchuk") rather than through WPADProbe.
    wpad_mirror_field(mem, 0u, 0x8BCu, kWpadDevFreestyle);
    // KPAD reads the accelerometer's 1 g unit when the remote connects, so it must be in place now.
    wpad_write_acc_calibration(mem);
    if (const std::uint32_t cb = g_wpad.connect_cbs[0]; cb != 0u) {
      ++g_wpad.deliveries;
      MPT_LOG_INFO(mpt::diag::LogCategory::OS, "WPAD: delivering channel 0 connect to callback 0x{:08X}", cb);
      run_callback(cb, 0u, kWpadErrNone);
    }
    g_wpad.extension_pending = g_wpad.extension_cbs[0] != 0u;
    return;
  }

  if (g_wpad.extension_pending) {
    g_wpad.extension_pending = false;
    if (const std::uint32_t cb = g_wpad.extension_cbs[0]; cb != 0u) {
      ++g_wpad.extension_deliveries;
      MPT_LOG_INFO(mpt::diag::LogCategory::OS, "WPAD: channel 0 Nunchuk attached -> extension callback 0x{:08X}", cb);
      run_callback(cb, 0u, kWpadDevFreestyle);
    }
    return;
  }

  if (g_wpad_info.cb_pending) {
    g_wpad_info.cb_pending = false;
    run_callback(g_wpad_info.pending_cb, g_wpad_info.pending_chan, kWpadErrNone);
    return;
  }

  if (g_wpad_dpd.cb_pending) {
    g_wpad_dpd.cb_pending = false;
    run_callback(g_wpad_dpd.pending_cb, g_wpad_dpd.pending_chan, kWpadErrNone);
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

std::uint64_t SdkHleManager::wpad_pulse_presses() noexcept {
  return g_wpad_forced_pulse.load(std::memory_order_relaxed)
             ? (g_wpad_reads.load(std::memory_order_relaxed) + 80u) / 100u
             : 0u;
}

void SdkHleManager::set_wpad_forced_buttons(std::uint16_t buttons, bool pulse) noexcept {
  g_wpad_forced_buttons.store(buttons, std::memory_order_relaxed);
  g_wpad_forced_pulse.store(pulse, std::memory_order_relaxed);
}

SdkHleManager::WpadEmulationStats SdkHleManager::wpad_stats() noexcept {
  return {g_wpad.registrations, g_wpad.deliveries, g_wpad.connected,
          g_wpad_sampling.samples_delivered, g_wpad_reads.load(std::memory_order_relaxed),
          g_wpad.extension_deliveries};
}

void SdkHleManager::reset_wpad_emulation() noexcept {
  g_wpad = WpadConnState{};
  g_wpad_sampling = WpadSamplingState{};
  g_wpad_reads.store(0, std::memory_order_relaxed);
  const std::lock_guard<std::mutex> lock(g_wpad_input_mutex);
  g_wpad_input = WpadHle{};
  g_wpad_dpd = WpadDpdState{};
  g_wpad_info = WpadInfoState{};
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
  discover_wpad_dpd(mem1, disp, found);
}

// WPADControlDpd / WPADIsDpdEnabled / WPADSetDataFormat / WPADGetDataFormat: identified inside WPAD
// by how they use the channel control block (each loads `table[chan]` via lis/addi + lwzx):
//  - WPADGetDataFormat: short accessor loading +0x8B8, no stores;
//  - WPADIsDpdEnabled:  short accessor loading +0x838, no stores;
//  - WPADSetDataFormat: loads +0x8DC/+0x8BC (remote state) and stores +0x8B8;
//  - WPADControlDpd:    large frame (>= 0x400 bytes of command buffers), loads +0x838 and +0x8CC.
// Every role must match exactly one function or nothing is overridden.
void SdkHleManager::discover_wpad_dpd(const std::uint8_t* mem1, RuntimeDispatcher& disp, std::uint32_t anchor) {
  const std::uint32_t lo = anchor > 0x80004000u + 0x8000u ? anchor - 0x8000u : 0x80004000u;
  const std::uint32_t hi = std::min<std::uint32_t>(anchor + 0x8000u, 0x81800000u - 0x200u);
  auto word = [&](std::uint32_t a) { return mpt::mem::read_be32(mem1 + (a - 0x80000000u)); };
  auto field = [](std::uint32_t w, std::uint32_t op, std::uint32_t off) {
    return (w & 0xFC00FFFFu) == ((op << 26) | off);
  };
  std::array<std::vector<std::uint32_t>, 4> hits; // get_fmt, is_dpd, set_fmt, control_dpd
  std::array<std::uint32_t, 4> tables{};
  for (std::uint32_t a = lo; a < hi; a += 4u) {
    const std::uint32_t w0 = word(a);
    if ((w0 & 0xFFFF8000u) != 0x94218000u) { // stwu r1,-N(r1)
      continue;
    }
    const auto frame = static_cast<std::int32_t>(static_cast<std::int16_t>(w0 & 0xFFFFu));
    std::uint32_t len = 0;
    bool lwzx = false, ld8b8 = false, st8b8 = false, ld838 = false, st838 = false, ld8dc = false, ld8bc = false,
         ld8cc = false;
    std::uint32_t lis_hi = 0, table = 0;
    for (std::uint32_t k = 1; k < 48u; ++k) {
      const std::uint32_t w = word(a + k * 4u);
      if ((w & 0xFFFF8000u) == 0x94218000u) {
        break;
      }
      len = k;
      if ((w & 0xFC1F0000u) == 0x3C000000u) { // lis rX,hi
        lis_hi = w & 0xFFFFu;
      } else if ((w & 0xFC000000u) == 0x38000000u && lis_hi != 0u && table == 0u) { // addi rX,rX,lo
        table = (lis_hi << 16) + static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(w & 0xFFFFu)));
      }
      lwzx |= (w & 0xFC0007FEu) == 0x7C00002Eu;
      ld8b8 |= field(w, 32u, 0x8B8u);
      st8b8 |= field(w, 36u, 0x8B8u);
      ld838 |= field(w, 32u, 0x838u);
      st838 |= field(w, 36u, 0x838u);
      ld8dc |= field(w, 32u, 0x8DCu);
      ld8bc |= field(w, 32u, 0x8BCu);
      ld8cc |= field(w, 34u, 0x8CCu);
      if (w == 0x4E800020u) {
        break;
      }
    }
    if (!lwzx) {
      continue;
    }
    if (len <= 20u && ld8b8 && !st8b8 && !ld838) {
      hits[0].push_back(a);
      tables[0] = table;
    } else if (len <= 20u && ld838 && !st838 && !ld8b8) {
      hits[1].push_back(a);
      tables[1] = table;
    } else if (st8b8 && ld8dc && ld8bc) {
      hits[2].push_back(a);
      tables[2] = table;
    } else if (frame <= -0x400 && ld838 && ld8cc) {
      hits[3].push_back(a);
      tables[3] = table;
    }
  }
  static constexpr const char* kNames[4] = {"WPADGetDataFormat", "WPADIsDpdEnabled", "WPADSetDataFormat",
                                            "WPADControlDpd"};
  for (int i = 0; i < 4; ++i) {
    if (hits[i].size() != 1u || tables[i] == 0u || tables[i] != tables[0]) {
      MPT_LOG_WARN(mpt::diag::LogCategory::OS, "  {} not identified ({} candidates); IR pointer stays off", kNames[i],
                   hits[i].size());
      return;
    }
  }
  g_wpad_dpd.control_block_table = tables[0];
  static constexpr GuestFn kHle[4] = {&wpad_get_data_format_hle, &wpad_is_dpd_enabled_hle, &wpad_set_data_format_hle,
                                      &wpad_control_dpd_hle};
  for (int i = 0; i < 4; ++i) {
    disp.register_hle_override(hits[i][0], kHle[i]);
    m_summary.symbols[kNames[i]] = hits[i][0];
  }
  MPT_LOG_INFO(mpt::diag::LogCategory::OS,
               "  SDK override: WPADGetDataFormat @ 0x{:08X}, WPADIsDpdEnabled @ 0x{:08X}, WPADSetDataFormat @ "
               "0x{:08X}, WPADControlDpd @ 0x{:08X} (control blocks @ 0x{:08X})",
               hits[0][0], hits[1][0], hits[2][0], hits[3][0], tables[0]);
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
  if (const auto set_ext = static_symbol("WPADSetExtensionCallback")) {
    g_wpad.original_set_extension_cb = disp.resolve(*set_ext);
    if (g_wpad.original_set_extension_cb != nullptr) {
      disp.register_hle_override(*set_ext, &wpad_set_extension_callback_hle);
      m_summary.symbols["WPADSetExtensionCallback"] = *set_ext;
      MPT_LOG_INFO(mpt::diag::LogCategory::OS,
                   "  SDK override: WPADSetExtensionCallback @ 0x{:08X} (Nunchuk attach on connect)", *set_ext);
    }
  }
  if (const auto probe = static_symbol("WPADProbe")) {
    disp.register_hle_override(*probe, &wpad_probe_hle);
    m_summary.symbols["WPADProbe"] = *probe;
    MPT_LOG_INFO(mpt::diag::LogCategory::OS,
                 "  SDK override: WPADProbe @ 0x{:08X} (static module symbol) -> channel 0 Wii Remote + Nunchuk",
                 *probe);
  }
  if (const auto info = static_symbol("WPADGetInfo")) {
    disp.register_hle_override(*info, &wpad_get_info_hle);
    m_summary.symbols["WPADGetInfo"] = *info;
  }
  if (const auto info_async = static_symbol("WPADGetInfoAsync")) {
    disp.register_hle_override(*info_async, &wpad_get_info_async_hle);
    m_summary.symbols["WPADGetInfoAsync"] = *info_async;
    MPT_LOG_INFO(mpt::diag::LogCategory::OS, "  SDK override: WPADGetInfo/WPADGetInfoAsync -> full battery");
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

  // The WUD control block WUDGetStatus reads (lis/addi base; its status byte sits further in).
  const std::uint32_t wud_cb =
      (mpt::mem::read_be32(mem1 + (found - 0x80000000u) + 5u * 4u) << 16) +
      static_cast<std::uint32_t>(static_cast<std::int32_t>(
          static_cast<std::int16_t>(mpt::mem::read_be32(mem1 + (found - 0x80000000u) + 6u * 4u) & 0xFFFFu)));
  discover_wud_is_busy(mem1, disp, lo_bound, hi_bound, wud_cb);
}

void SdkHleManager::discover_wud_is_busy(const std::uint8_t* mem1, RuntimeDispatcher& disp, std::uint32_t lo_bound,
                                         std::uint32_t hi_bound, std::uint32_t wud_cb) {
  // WUD "busy" query used by WPAD's OS shutdown function: idle only when the WUD sub-state machines
  // (bytes +0xC/+0xD of the control block are 0, +0xF is 4 and +0x10 is 5) have settled:
  //   stwu r1,-16(r1); mflr r0; stw r0,20(r1); stw r31,12(r1); lis r31,hi; addi r31,r31,lo;
  //   bl OSDisableInterrupts; lbz r0,0xC(r31); cmpwi r0,0; bne; lbz r0,0xD(r31); cmpwi r0,0; bne;
  //   lbz r0,0xF(r31); cmplwi r0,4; bne; lbz r0,0x10(r31); cmplwi r0,5
  // Those machines are driven by Bluetooth events; with BTE_Init bypassed they never run, so the
  // query would report "busy" forever and WPAD would block OS shutdown (and every title hand-off).
  // The emulated remote has no link to tear down: report idle.
  struct Masked {
    std::uint32_t mask;
    std::uint32_t value;
  };
  static constexpr Masked kPattern[] = {
      {0xFFFFFFFFu, 0x9421FFF0u}, {0xFFFFFFFFu, 0x7C0802A6u}, {0xFFFFFFFFu, 0x90010014u},
      {0xFFFFFFFFu, 0x93E1000Cu}, {0xFFFF0000u, 0x3FE00000u}, {0xFFFF0000u, 0x3BFF0000u},
      {0xFC000003u, 0x48000001u}, {0xFFFFFFFFu, 0x881F000Cu}, {0xFFFFFFFFu, 0x2C000000u},
      {0xFFFF0003u, 0x40820000u}, {0xFFFFFFFFu, 0x881F000Du}, {0xFFFFFFFFu, 0x2C000000u},
      {0xFFFF0003u, 0x40820000u}, {0xFFFFFFFFu, 0x881F000Fu}, {0xFFFFFFFFu, 0x28000004u},
      {0xFFFF0003u, 0x40820000u}, {0xFFFFFFFFu, 0x881F0010u}, {0xFFFFFFFFu, 0x28000005u},
  };
  constexpr std::uint32_t kPatternLen = static_cast<std::uint32_t>(std::size(kPattern));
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
    if (!ok) {
      continue;
    }
    const std::uint32_t base = (mpt::mem::read_be32(mem1 + off + 4u * 4u) << 16) +
                               static_cast<std::uint32_t>(static_cast<std::int32_t>(
                                   static_cast<std::int16_t>(mpt::mem::read_be32(mem1 + off + 5u * 4u) & 0xFFFFu)));
    if (base == wud_cb) {
      ++matches;
      found = 0x80000000u + off;
    }
  }
  if (matches != 1) {
    MPT_LOG_WARN(mpt::diag::LogCategory::Input,
                 "WUD busy query matched {} candidate(s) for control block 0x{:08X}; not overriding.", matches,
                 wud_cb);
    return;
  }
  m_summary.symbols["WUDIsBusy"] = found;
  disp.register_hle_override(found, [](PpcContext& ctx, mpt::mem::GuestMemory&) { ctx.gpr[3] = 0u; });
  MPT_LOG_INFO(mpt::diag::LogCategory::OS, "  SDK override: WUD busy query @ 0x{:08X} -> idle (control block 0x{:08X})",
               found, wud_cb);
  discover_wpad_shutdown(mem1, disp, m_summary.symbols["WUDGetStatus"], found);
}

void SdkHleManager::discover_wpad_shutdown(const std::uint8_t* mem1, RuntimeDispatcher& disp,
                                           std::uint32_t wud_get_status, std::uint32_t wud_is_busy) {
  // WPAD's OS shutdown function (registered by WPADInit with OSRegisterShutdownFunction) reports
  // done only once WUD's status falls to 0, i.e. after Bluetooth has disconnected the remotes and
  // closed the stack; until then it returns FALSE and OS shutdown (and with it every hand-off from
  // the launcher to a game) keeps waiting. With BTE_Init bypassed there is no link to close and
  // WUDGetStatus is pinned at SETUP, so the emulated remote shuts down at once: the function
  // returns TRUE. Identified as the function whose first two calls are WUDGetStatus and then the
  // WUD busy query.
  auto word = [&](std::uint32_t va) { return mpt::mem::read_be32(mem1 + (va - 0x80000000u)); };
  auto bl_target = [](std::uint32_t va, std::uint32_t w) {
    const std::int32_t disp24 = static_cast<std::int32_t>((w & 0x03FFFFFCu) << 6) >> 6;
    return va + static_cast<std::uint32_t>(disp24);
  };
  std::uint32_t found = 0;
  int matches = 0;
  for (std::uint32_t va = 0x80004000u; va < 0x80600000u; va += 4u) {
    if ((word(va) & 0xFFFF8000u) != 0x94218000u) { // stwu r1,-N(r1)
      continue;
    }
    std::uint32_t calls[2] = {};
    int n = 0;
    bool keeps_final = false, keeps_event = false; // mr r31,r3 / mr r30,r4 before the first call
    for (std::uint32_t k = 1; k < 16u && n < 2; ++k) {
      const std::uint32_t a = va + k * 4u;
      const std::uint32_t w = word(a);
      if ((w & 0xFFFF8000u) == 0x94218000u || w == 0x4E800020u) {
        break;
      }
      if ((w & 0xFC000003u) == 0x48000001u) {
        calls[n++] = bl_target(a, w);
      } else if (n == 0 && w == 0x7C7F1B78u) {
        keeps_final = true;
      } else if (n == 0 && w == 0x7C9E2378u) {
        keeps_event = true;
      }
    }
    if (n == 2 && calls[0] == wud_get_status && calls[1] == wud_is_busy && keeps_final && keeps_event) {
      ++matches;
      found = va;
    }
  }
  if (matches != 1) {
    MPT_LOG_WARN(mpt::diag::LogCategory::Input, "WPAD shutdown function matched {} candidate(s); not overriding.",
                 matches);
    return;
  }
  m_summary.symbols["WPADShutdown"] = found;
  disp.register_hle_override(found, [](PpcContext& ctx, mpt::mem::GuestMemory&) { ctx.gpr[3] = 1u; });
  MPT_LOG_INFO(mpt::diag::LogCategory::OS, "  SDK override: WPAD shutdown function @ 0x{:08X} -> done (no BT link)",
               found);
}

void SdkHleManager::discover_os_exec_boot(const std::uint8_t* mem1, RuntimeDispatcher& disp) {
  // OSExec's last step hands the argv it built to the SDK DOL boot routine:
  //   lwz r5,12(r1); mr r9,r3; lwz r6,8(r1); mr r4,r29; addi r8,r31,1; li r3,-1; li r7,0; bl boot
  // (save region start/end from the stack, argc = n+1, offset -1 = "look the DOL up by argv[0]").
  // The boot routine re-reads the disc's partition table and reloads IOS; in a recompilation the
  // next DOL is another recompiled module, so the request is captured there instead.
  static constexpr std::uint32_t kCallSite[] = {0x80A1000Cu, 0x7C691B78u, 0x80C10008u, 0x7FA4EB78u,
                                                0x391F0001u, 0x3860FFFFu, 0x38E00000u};
  constexpr std::uint32_t kLen = static_cast<std::uint32_t>(std::size(kCallSite));
  std::uint32_t found = 0;
  int matches = 0;
  for (std::uint32_t off = 0x4000u; off + (kLen + 1u) * 4u <= 0x00600000u; off += 4u) {
    bool ok = true;
    for (std::uint32_t k = 0; k < kLen && ok; ++k) {
      ok = mpt::mem::read_be32(mem1 + off + k * 4u) == kCallSite[k];
    }
    const std::uint32_t bl = mpt::mem::read_be32(mem1 + off + kLen * 4u);
    if (!ok || (bl & 0xFC000003u) != 0x48000001u) {
      continue;
    }
    const std::int32_t rel = static_cast<std::int32_t>((bl & 0x03FFFFFCu) << 6) >> 6;
    found = 0x80000000u + off + kLen * 4u + static_cast<std::uint32_t>(rel);
    ++matches;
  }
  if (matches != 1) {
    MPT_LOG_WARN(mpt::diag::LogCategory::OS, "OSExec boot routine matched {} call site(s); OSExec not captured.",
                 matches);
    return;
  }
  g_exec_dispatcher = &disp;
  m_summary.symbols["OSExecBoot"] = found;
  disp.register_hle_override(found, &os_exec_boot_hle);
  MPT_LOG_INFO(mpt::diag::LogCategory::OS, "  SDK override: OSExec boot routine @ 0x{:08X} -> hand-off request",
               found);
}

const SdkHleManager::ExecRequest& SdkHleManager::exec_request() noexcept {
  return g_exec_request;
}

void SdkHleManager::reset_exec_request() noexcept {
  g_exec_request = {};
}

namespace {

constexpr std::uint32_t kExecFileMagic = 0x4D505458u; // "MPTX"
constexpr std::uint32_t kExecFileVersion = 1u;

void put_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  for (int s = 24; s >= 0; s -= 8) {
    out.push_back(static_cast<std::uint8_t>(v >> s));
  }
}

void put_str(std::vector<std::uint8_t>& out, std::string_view str) {
  put_u32(out, static_cast<std::uint32_t>(str.size()));
  out.insert(out.end(), str.begin(), str.end());
}

struct ByteReader {
  const std::vector<std::uint8_t>& in;
  std::size_t pos = 0;
  bool ok = true;
  std::uint32_t u32() {
    if (pos + 4u > in.size()) {
      ok = false;
      return 0;
    }
    const std::uint32_t v = mpt::mem::read_be32(in.data() + pos);
    pos += 4u;
    return v;
  }
  std::vector<std::uint8_t> bytes(std::uint32_t n) {
    if (n > in.size() - std::min(pos, in.size())) {
      ok = false;
      return {};
    }
    std::vector<std::uint8_t> v(in.begin() + static_cast<std::ptrdiff_t>(pos),
                                in.begin() + static_cast<std::ptrdiff_t>(pos + n));
    pos += n;
    return v;
  }
  std::string str() {
    const auto b = bytes(u32());
    return std::string(b.begin(), b.end());
  }
};

} // namespace

bool SdkHleManager::save_exec_request(const ExecRequest& req, const std::filesystem::path& path,
                                      std::string* error_out) {
  std::vector<std::uint8_t> out;
  put_u32(out, kExecFileMagic);
  put_u32(out, kExecFileVersion);
  put_str(out, req.dol_name);
  put_u32(out, static_cast<std::uint32_t>(req.argv.size()));
  for (const auto& a : req.argv) {
    put_str(out, a);
  }
  put_u32(out, req.boot_offset);
  put_u32(out, req.restart_code);
  put_u32(out, req.args_use_default);
  put_u32(out, req.save_start);
  put_u32(out, req.save_end);
  put_u32(out, static_cast<std::uint32_t>(req.save_region.size()));
  out.insert(out.end(), req.save_region.begin(), req.save_region.end());

  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f.write(reinterpret_cast<const char*>(out.data()), static_cast<std::streamsize>(out.size()))) {
    if (error_out) *error_out = "cannot write " + path.string();
    return false;
  }
  return true;
}

bool SdkHleManager::load_exec_request(const std::filesystem::path& path, ExecRequest& out, std::string* error_out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    if (error_out) *error_out = "cannot open " + path.string();
    return false;
  }
  const std::vector<std::uint8_t> in((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  ByteReader r{in};
  if (r.u32() != kExecFileMagic || r.u32() != kExecFileVersion) {
    if (error_out) *error_out = "not an exec hand-off file: " + path.string();
    return false;
  }
  ExecRequest req;
  req.requested = true;
  req.dol_name = r.str();
  const std::uint32_t argc = r.u32();
  for (std::uint32_t i = 0; i < argc && i < 64u && r.ok; ++i) {
    req.argv.push_back(r.str());
  }
  req.boot_offset = r.u32();
  req.restart_code = r.u32();
  req.args_use_default = r.u32();
  req.save_start = r.u32();
  req.save_end = r.u32();
  req.save_region = r.bytes(r.u32());
  if (!r.ok || argc >= 64u) {
    if (error_out) *error_out = "truncated exec hand-off file: " + path.string();
    return false;
  }
  out = std::move(req);
  return true;
}

std::string SdkHleManager::module_for_dol(std::string_view dol_name) {
  for (const char* id : {"fe", "mp1", "mp2", "mp3"}) {
    if (dol_name == "rs5" + std::string(id) + "_p.dol") {
      return id;
    }
  }
  return {};
}

std::uint32_t SdkHleManager::install_exec_params(mpt::mem::GuestMemory& mem, const ExecRequest& req) {
  // Save region: preserved by the reboot (OSSetSaveRegion).
  if (!req.save_region.empty() && req.save_start >= 0x80000000u) {
    mem.write_bytes(req.save_start, req.save_region.data(), req.save_region.size());
  }

  // Argument block, as the SDK packs it for the next DOL: strings from the top of the block down,
  // then {argc, argv offsets..., 0} 8-byte aligned below them; block+8 holds that table's offset.
  // Offsets are relative to the block.
  const std::uint32_t arena_hi = mem.read_u32(0x80000034u);
  const std::uint32_t args = (arena_hi - kExecArgsBytes) & ~31u;
  const std::uint32_t params = (args - 0x20u) & ~31u;
  std::vector<std::uint8_t> zero(kExecArgsBytes, 0u);
  mem.write_bytes(args, zero.data(), zero.size());
  std::uint32_t top = args + kExecArgsBytes;
  std::vector<std::uint32_t> offsets;
  for (auto it = req.argv.rbegin(); it != req.argv.rend(); ++it) {
    top -= static_cast<std::uint32_t>(it->size() + 1u);
    mem.write_bytes(top, reinterpret_cast<const std::uint8_t*>(it->data()), it->size());
    offsets.insert(offsets.begin(), top - args);
  }
  if (!req.argv.empty()) {
    std::uint32_t table = args + ((top - args) & ~7u) - 4u * static_cast<std::uint32_t>(offsets.size() + 1u);
    for (std::size_t i = 0; i < offsets.size(); ++i) {
      mem.write_u32(table + static_cast<std::uint32_t>(i) * 4u, offsets[i]);
    }
    mem.write_u32(table + static_cast<std::uint32_t>(offsets.size()) * 4u, 0u);
    mem.write_u32(table - 4u, static_cast<std::uint32_t>(offsets.size()));
    mem.write_u32(args + 8u, table - 4u - args);
  }

  // OSExecParams {valid, restartCode, bootDol, regionStart, regionEnd, argsUseDefault, argsAddr}.
  mem.write_u32(params + 0x00u, 1u);
  mem.write_u32(params + 0x04u, req.restart_code);
  mem.write_u32(params + 0x08u, 0u);
  mem.write_u32(params + 0x0Cu, req.save_start);
  mem.write_u32(params + 0x10u, req.save_end);
  mem.write_u32(params + 0x14u, req.args_use_default);
  mem.write_u32(params + 0x18u, args);
  mem.write_u32(0x800030F0u, params);
  mem.write_u32(0x80000034u, params);
  mem.write_u32(0x80003110u, params);
  MPT_LOG_INFO(mpt::diag::LogCategory::OS,
               "OSExec hand-off: '{}' argc={} params=0x{:08X} args=0x{:08X} save region 0x{:08X}-0x{:08X} ({} bytes)",
               req.dol_name, req.argv.size(), params, args, req.save_start, req.save_end, req.save_region.size());
  return params;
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
