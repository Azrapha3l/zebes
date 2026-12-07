#pragma once

#include "mpt/memory/guest_memory.hpp"
#include "mpt/runtime/dispatch.hpp"
#include "mpt/runtime/ppc_context.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace mpt::rt {

class WiiOsRuntime {
public:
  static constexpr std::uint32_t kBusClockHz = 243'000'000u;
  static constexpr std::uint32_t kCpuClockHz = 729'000'000u;
  static constexpr std::uint32_t kTimeBaseHz = kBusClockHz / 4u; // 60.75 MHz

  void init_boot_memory(mpt::mem::GuestMemory& mem,
                        std::string_view game_id = "R3ME01",
                        std::uint32_t mem1_arena_lo = 0x80800000u,
                        std::uint32_t mem2_arena_lo = 0x90000800u);

  void init_context_defaults(PpcContext& ctx,
                             std::uint32_t entry_pc,
                             std::uint32_t stack_top = 0x817FFF00u);

  // Utility HLE primitives callable from OS hook functions.
  static std::uint64_t host_ns_to_wii_ticks(std::uint64_t ns) noexcept;
  std::uint32_t alloc_mem1_bump(std::uint32_t size, std::uint32_t align = 32);

  // Read null-terminated guest string safely.
  static std::string read_guest_cstr(const mpt::mem::GuestMemory& mem,
                                     std::uint32_t addr,
                                     std::size_t max_len = 512);

private:
  std::uint32_t m_mem1_arena_lo = 0x80800000u;
  std::uint32_t m_mem1_arena_hi = 0x817FE000u;
  std::uint64_t m_boot_time_ns = 0;
};

} // namespace mpt::rt
