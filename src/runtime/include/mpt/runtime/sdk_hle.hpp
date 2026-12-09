#pragma once

#include "mpt/memory/guest_memory.hpp"
#include "mpt/runtime/dispatch.hpp"
#include "mpt/runtime/os_hle.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mpt::rt {

class WpadHle;

struct SdkDiscoverySummary {
  std::vector<std::string> sdk_version_strings;
  std::unordered_map<std::string, std::uint32_t> symbols;
};

class SdkHleManager {
public:
  SdkDiscoverySummary scan_and_install(const mpt::mem::GuestMemory& mem,
                                       RuntimeDispatcher& disp,
                                       WiiOsRuntime& os);

  const SdkDiscoverySummary& summary() const noexcept { return m_summary; }

  // Static module symbols (name -> DOL address) from the game's `selfile.sel`: the SDK functions
  // dynamically linked modules import. Used to place HLE overrides by name (e.g. WPADProbe).
  void set_static_symbols(std::unordered_map<std::string, std::uint32_t> symbols);
  std::optional<std::uint32_t> static_symbol(std::string_view name) const;

  // Deferred guest events raised by HLE (currently the emulated Wii Remote connection on channel 0),
  // delivered from the interrupt check path.
  static void deliver_deferred_events(const RuntimeDispatcher& disp,
                                      PpcContext& ctx,
                                      mpt::mem::GuestMemory& mem);
  struct WpadEmulationStats {
    std::uint32_t connect_registrations = 0;
    std::uint32_t connect_deliveries = 0;
    bool connected = false;
    std::uint32_t samples_delivered = 0;
    std::uint32_t reads = 0;
    std::uint32_t extension_deliveries = 0; // Nunchuk attach callbacks delivered
  };
  static WpadEmulationStats wpad_stats() noexcept;
  static void reset_wpad_emulation() noexcept;
  // Emulated Wii Remote input for WPADRead: a snapshot copied under a lock, so the host input
  // thread may publish while the guest thread reads. Neutral until first published.
  static void publish_wpad_input(const WpadHle& input);
  // Diagnostics: buttons (WPAD_BUTTON_* bits) OR-ed into every channel 0 report.
  // `pulse`: pressed ~0.2 s of every second instead of held.
  static void set_wpad_forced_buttons(std::uint16_t buttons, bool pulse = false) noexcept;
  // Pulse mode: number of presses released so far (one press per 100 WPAD reads, held for 20).
  static std::uint64_t wpad_pulse_presses() noexcept;

  // OSExec hand-off: the guest asked the OS to boot another DOL from the disc (the trilogy launcher
  // starting Metroid Prime 1/2/3). Captured where the SDK boots it, after the OS shutdown
  // functions have run; the dispatcher halts and the host decides what to load next.
  struct ExecRequest {
    bool requested = false;
    std::vector<std::string> argv; // argv[0] as the guest passed it (the DOL's FST offset field, as text)
    std::string dol_name;          // FST name of argv[0] (e.g. "rs5mp1_p.dol"), if it resolves
    std::uint32_t save_start = 0;  // reset save region (OSSetSaveRegion), kept across the reboot
    std::uint32_t save_end = 0;
    std::vector<std::uint8_t> save_region;
    std::uint32_t boot_offset = 0xFFFFFFFFu; // first boot argument (-1: boot the DOL named by argv[0])
    std::uint32_t restart_code = 0;          // OSExecParams.restartCode
    std::uint32_t args_use_default = 0;      // OSExecParams.argsUseDefault
  };
  static const ExecRequest& exec_request() noexcept;
  static void reset_exec_request() noexcept;
  // The hand-off survives the reboot (a new process) in a small file next to the game data.
  static bool save_exec_request(const ExecRequest& req, const std::filesystem::path& path, std::string* error_out);
  static bool load_exec_request(const std::filesystem::path& path, ExecRequest& out, std::string* error_out);
  // Game module id of an exec'd DOL ("rs5mp1_p.dol" -> "mp1"); empty if it is not one of the trilogy's.
  static std::string module_for_dol(std::string_view dol_name);
  // Leaves what the SDK's OSExec boot leaves for the next DOL: the save region restored, the packed
  // argument block and OSExecParams below the MEM1 arena top, and __OSExecParams [0x800030F0] set.
  // Lowers arena hi ([0x80000034], [0x80003110]) below them. Returns the OSExecParams address.
  static std::uint32_t install_exec_params(mpt::mem::GuestMemory& mem, const ExecRequest& req);
  static constexpr std::uint32_t kExecArgsBytes = 0x2000u;

  // Virtual IOS descriptor table for /dev/fs, /dev/es, /dev/di, /dev/stm/*, /dev/usb/*
  std::int32_t ios_open(std::string_view path);
  std::int32_t ios_close(std::int32_t fd);
  std::string_view ios_fd_path(std::int32_t fd) const noexcept;

  // Formats PowerPC SysV varargs printf string from guest registers + optional stack slots.
  static std::string format_guest_printf(const PpcContext& ctx,
                                         const mpt::mem::GuestMemory& mem,
                                         std::uint32_t fmt_addr,
                                         std::uint32_t first_arg_gpr = 4u);

  static constexpr std::uint32_t kWpadStateSetup = 3u;

private:
  void discover_wud_get_status(const std::uint8_t* mem1, RuntimeDispatcher& disp);
  void discover_wud_is_busy(const std::uint8_t* mem1, RuntimeDispatcher& disp, std::uint32_t lo_bound,
                            std::uint32_t hi_bound, std::uint32_t wud_cb);
  void discover_wpad_shutdown(const std::uint8_t* mem1, RuntimeDispatcher& disp, std::uint32_t wud_get_status,
                              std::uint32_t wud_is_busy);
  void discover_os_report_panic(const std::uint8_t* mem1, RuntimeDispatcher& disp);
  void discover_os_exec_boot(const std::uint8_t* mem1, RuntimeDispatcher& disp);
  void install_static_symbol_overrides(RuntimeDispatcher& disp);
  void discover_wpad_sampling(const std::uint8_t* mem1, RuntimeDispatcher& disp);
  void discover_wpad_dpd(const std::uint8_t* mem1, RuntimeDispatcher& disp, std::uint32_t anchor);

  SdkDiscoverySummary m_summary;
  std::unordered_map<std::string, std::uint32_t> m_static_symbols;
  std::unordered_map<std::int32_t, std::string> m_ios_fds;
  std::int32_t m_next_fd = 1;
};

} // namespace mpt::rt
