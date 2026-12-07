#pragma once

#include "mpt/memory/guest_memory.hpp"
#include "mpt/runtime/ppc_context.hpp"

#include <cstdint>
#include <span>
#include <unordered_map>
#include <vector>

namespace mpt::rt {

using GuestFn = void (*)(PpcContext& ctx, mpt::mem::GuestMemory& mem);

struct GuestFunctionEntry {
  std::uint32_t guest_address = 0;
  GuestFn fn = nullptr;
};

class RuntimeDispatcher {
public:
  // MEM1 is 24 MiB (0x80000000..0x817FFFFF), 4-byte aligned -> 6M slots (~48 MiB pointer table).
  static constexpr std::uint32_t kMem1Base = 0x80000000u;
  static constexpr std::uint32_t kMem1Slots = mpt::mem::GuestMemory::kMem1Size / 4u;

  RuntimeDispatcher();

  void clear();
  void register_module_table(std::span<const GuestFunctionEntry> entries);
  void register_function(std::uint32_t guest_address, GuestFn fn);
  void register_hle_override(std::uint32_t guest_address, GuestFn fn);

  GuestFn resolve(std::uint32_t guest_address) const noexcept;
  bool call(std::uint32_t guest_address, PpcContext& ctx, mpt::mem::GuestMemory& mem) const;

  std::size_t registered_count() const noexcept { return m_count; }

private:
  std::vector<GuestFn> m_mem1_table;
  std::unordered_map<std::uint32_t, GuestFn> m_ext_table;
  std::unordered_map<std::uint32_t, GuestFn> m_hle_overrides;
  std::size_t m_count = 0;
};

} // namespace mpt::rt
