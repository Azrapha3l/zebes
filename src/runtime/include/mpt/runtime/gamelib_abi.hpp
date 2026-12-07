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

inline constexpr std::uint32_t kGameLibAbiVersion = 1u;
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

} // namespace mpt::rt
