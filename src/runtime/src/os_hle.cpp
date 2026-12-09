#include "mpt/runtime/os_hle.hpp"
#include "mpt/diagnostics/log.hpp"
#include "mpt/platform/platform.hpp"

#include <algorithm>
#include <cstring>
#include <vector>

namespace mpt::rt {

void WiiOsRuntime::init_boot_memory(mpt::mem::GuestMemory& mem,
                                    std::string_view game_id,
                                    std::uint32_t mem1_arena_lo,
                                    std::uint32_t mem2_arena_lo) {
  m_boot_time_ns = mpt::platform::now_ns();
  m_mem1_arena_lo = mem1_arena_lo;
  m_mem1_arena_hi = 0x817FE000u;

  // Disc ID / Boot info at 0x80000000
  const std::size_t id_len = std::min<std::size_t>(game_id.size(), 6);
  if (id_len > 0) {
    mem.write_bytes(0x80000000u, game_id.data(), id_len);
  }
  // Wii Disc Magic at 0x80000018, Console Type at 0x8000002C (Retail Wii)
  mem.write_u32(0x80000018u, 0x5D1C9EA3u);
  mem.write_u32(0x80000020u, 0x0D15EA5Eu); // Boot magic
  mem.write_u32(0x80000028u, mpt::mem::GuestMemory::kMem1Size); // Physical memory size
  mem.write_u32(0x8000002Cu, 0x00000023u); // Console type: Retail Wii (RVL)
  mem.write_u32(0x80000030u, m_mem1_arena_lo);
  mem.write_u32(0x80000034u, m_mem1_arena_hi);
  mem.write_u32(0x800000CCu, 0x00000000u); // VI TV mode: NTSC
  mem.write_u32(0x800000F0u, mpt::mem::GuestMemory::kMem1Size); // Simulated memory size
  mem.write_u32(0x800000F8u, kBusClockHz);
  mem.write_u32(0x800000FCu, kCpuClockHz);

  // Wii-specific globals (0x80003100..0x80003188)
  mem.write_u32(0x80003100u, mpt::mem::GuestMemory::kMem1Size); // MEM1 physical size
  mem.write_u32(0x80003104u, mpt::mem::GuestMemory::kMem1Size); // MEM1 simulated size
  mem.write_u32(0x80003108u, 0x81800000u); // MEM1 end
  mem.write_u32(0x8000310Cu, m_mem1_arena_lo);
  mem.write_u32(0x80003110u, m_mem1_arena_hi);

  mem.write_u32(0x80003118u, mpt::mem::GuestMemory::kMem2Size); // MEM2 physical size
  mem.write_u32(0x8000311Cu, mpt::mem::GuestMemory::kMem2Size); // MEM2 simulated size
  mem.write_u32(0x80003120u, 0x93400000u); // MEM2 end (usable before IOS reserved)
  mem.write_u32(0x80003124u, mem2_arena_lo);
  mem.write_u32(0x80003128u, 0x933E0000u);
  mem.write_u32(0x80003130u, 0x933E0000u); // IPCBufferLo (128 KiB DDR IPC heap)
  mem.write_u32(0x80003134u, 0x93400000u); // IPCBufferHi
  mem.write_u32(0x80003138u, 0x00000011u); // HollywoodVersion
  mem.write_u32(0x80003140u, 0x0038161Eu); // IOSVersion (IOS56 v5662, major in bits 23..16)
  mem.write_u32(0x80003144u, 0x00062507u); // IOSBuildDate
  const std::size_t legacy_id_len = std::min<std::size_t>(game_id.size(), 4);
  if (legacy_id_len > 0) {
    mem.write_bytes(0x80003180u, game_id.data(), legacy_id_len);
  }
  mem.write_u32(0x80003184u, 0x80000000u); // Disc application type

  MPT_LOG_INFO(mpt::diag::LogCategory::OS,
               "Initialized Wii boot globals for '{}' (MEM1 arena 0x{:08X}..0x{:08X})",
               game_id, m_mem1_arena_lo, m_mem1_arena_hi);
}

void WiiOsRuntime::init_context_defaults(PpcContext& ctx,
                                         std::uint32_t entry_pc,
                                         std::uint32_t stack_top) {
  ctx = PpcContext{};
  ctx.pc = entry_pc;
  ctx.gpr[1] = stack_top;
  ctx.msr = 0x00002032u;
  ctx.hid2 = 0xA0000000u;
}

std::uint64_t WiiOsRuntime::host_ns_to_wii_ticks(std::uint64_t ns) noexcept {
  const unsigned __int128 num = static_cast<unsigned __int128>(ns) * kTimeBaseHz;
  return static_cast<std::uint64_t>(num / 1'000'000'000ULL);
}

std::uint32_t WiiOsRuntime::alloc_mem1_bump(std::uint32_t size, std::uint32_t align) {
  if (align == 0) {
    align = 4;
  }
  const std::uint32_t aligned = (m_mem1_arena_lo + (align - 1u)) & ~(align - 1u);
  if (aligned + size > m_mem1_arena_hi) {
    MPT_LOG_ERROR(mpt::diag::LogCategory::OS,
                  "MEM1 bump allocator exhausted (req={} B)", size);
    return 0;
  }
  m_mem1_arena_lo = aligned + size;
  return aligned;
}

std::uint32_t WiiOsRuntime::find_dol_stack_top(const mpt::mem::GuestMemory& mem, std::uint32_t entry) {
  // Scans `count` instructions from `start` for r1 = (hi << 16) op lo; collects `bl` targets.
  auto scan = [&](std::uint32_t start, std::uint32_t count, std::vector<std::uint32_t>* calls) -> std::uint32_t {
    std::int64_t hi = -1;
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::uint32_t pc = start + i * 4u;
      const std::uint32_t ins = mem.read_u32(pc);
      const std::uint32_t op = ins >> 26;
      const std::uint32_t rd = (ins >> 21) & 31u;
      const std::uint32_t ra = (ins >> 16) & 31u;
      if (op == 15u && rd == 1u && ra == 0u) { // lis r1, hi
        hi = static_cast<std::int64_t>(ins & 0xFFFFu) << 16;
      } else if (hi >= 0 && op == 24u && rd == 1u && ra == 1u) { // ori r1, r1, lo
        return static_cast<std::uint32_t>(hi) | (ins & 0xFFFFu);
      } else if (hi >= 0 && op == 14u && rd == 1u && ra == 1u) { // addi r1, r1, simm
        return static_cast<std::uint32_t>(hi) + static_cast<std::uint32_t>(static_cast<std::int16_t>(ins & 0xFFFFu));
      } else if (op == 18u && (ins & 3u) == 1u && calls != nullptr) { // bl
        std::int32_t li = static_cast<std::int32_t>(ins & 0x03FFFFFCu);
        if ((li & 0x02000000) != 0) {
          li -= 0x04000000;
        }
        calls->push_back(pc + static_cast<std::uint32_t>(li));
      } else if (ins == 0x4E800020u) { // blr
        break;
      }
    }
    return 0u;
  };
  if (entry < 0x80000000u || entry >= 0x81800000u) {
    return 0u;
  }
  std::vector<std::uint32_t> calls;
  if (const std::uint32_t top = scan(entry, 256u, &calls); top != 0u) {
    return top;
  }
  for (std::size_t i = 0; i < calls.size() && i < 8u; ++i) {
    if (calls[i] >= 0x80000000u && calls[i] < 0x81800000u) {
      if (const std::uint32_t top = scan(calls[i], 64u, nullptr); top != 0u) {
        return top;
      }
    }
  }
  return 0u;
}

std::string WiiOsRuntime::read_guest_cstr(const mpt::mem::GuestMemory& mem,
                                          std::uint32_t addr,
                                          std::size_t max_len) {
  std::string out;
  for (std::size_t i = 0; i < max_len; ++i) {
    const std::uint8_t ch = mem.read_u8(addr + static_cast<std::uint32_t>(i));
    if (ch == 0) {
      break;
    }
    out.push_back(static_cast<char>(ch));
  }
  return out;
}

} // namespace mpt::rt
