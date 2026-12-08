#pragma once

#include "mpt/memory/guest_memory.hpp"
#include "mpt/runtime/dispatch.hpp"
#include "mpt/runtime/os_hle.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace mpt::rt {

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
  void discover_os_report_panic(const std::uint8_t* mem1, RuntimeDispatcher& disp);
  void install_static_symbol_overrides(RuntimeDispatcher& disp);

  SdkDiscoverySummary m_summary;
  std::unordered_map<std::string, std::uint32_t> m_static_symbols;
  std::unordered_map<std::int32_t, std::string> m_ios_fds;
  std::int32_t m_next_fd = 1;
};

} // namespace mpt::rt
