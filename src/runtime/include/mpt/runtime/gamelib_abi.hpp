#pragma once

#include "mpt/runtime/dispatch.hpp"

#include <cstddef>
#include <cstdint>

#if defined(_WIN32)
#define MPT_GAMELIB_EXPORT __declspec(dllexport)
#else
#define MPT_GAMELIB_EXPORT __attribute__((visibility("default")))
#endif

namespace mpt::rt {

inline constexpr std::uint32_t kGameLibAbiVersion = 2u; // 2: PpcContext::tb_read_step
inline constexpr const char* kGameLibTablesSymbol = "mpt_gamelib_tables";

// Exported table descriptor at the root of each recompiled game module DLL (.dll/.so/.dylib).
struct MptGameLibTables {
  std::uint32_t abi_version = kGameLibAbiVersion;
  const char* gamelib_id = nullptr;
  const char* module_name = nullptr;
  std::uint32_t dol_entry_point = 0;
  const GuestFunctionEntry* entries = nullptr;
  std::size_t entry_count = 0;
  void (*set_dispatcher)(RuntimeDispatcher*) = nullptr;
};

using MptGameLibTablesFn = const MptGameLibTables* (*)();

// A dynamically linked `.rso` module recompiled ahead of time as position-independent code.
// Function addresses in `entries` are `fake_base + file_offset`; once the guest RSO linker has placed
// the module (header at `link_base`), the runtime writes `*bias = link_base - fake_base` and
// registers every entry at `guest_address + bias`.
struct MptRsoModule {
  const char* name = nullptr;        // module name stored in the image (e.g. the linker's .plf path)
  const char* prefix = nullptr;      // generated namespace / symbol prefix
  std::uint32_t fake_base = 0;
  std::uint32_t image_size = 0;      // file size (header + in-place sections + tables)
  std::uint32_t section_count = 0;
  std::uint32_t name_offset = 0;     // file offset of the name string (header word +0x10 when linked)
  const GuestFunctionEntry* entries = nullptr;
  std::size_t entry_count = 0;
  std::uint32_t* bias = nullptr;
  void (*set_dispatcher)(RuntimeDispatcher*) = nullptr;
};

struct MptRsoModuleList {
  std::uint32_t abi_version = kGameLibAbiVersion;
  const MptRsoModule* const* modules = nullptr;
  std::size_t count = 0;
};

// Optional export of a game module DLL listing its recompiled RSO modules.
inline constexpr const char* kGameLibRsoSymbol = "mpt_gamelib_rso_modules";
using MptGameLibRsoFn = const MptRsoModuleList* (*)();

} // namespace mpt::rt
