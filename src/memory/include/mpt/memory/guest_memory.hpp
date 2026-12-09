#pragma once

#include "mpt/memory/endian.hpp"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace mpt::mem {

struct MmioHandler {
  std::uint32_t range_start = 0;
  std::uint32_t range_size = 0;
  std::function<std::uint32_t(std::uint32_t addr, std::uint32_t size)> read_fn;
  std::function<void(std::uint32_t addr, std::uint32_t size, std::uint32_t value)> write_fn;
};

class GuestMemory {
public:
  static constexpr std::uint32_t kMem1Size = 24u * 1024u * 1024u; // 24 MiB
  static constexpr std::uint32_t kMem2Size = 64u * 1024u * 1024u; // 64 MiB
  static constexpr std::uint32_t kLockedCacheSize = 16u * 1024u;  // 16 KiB

  static constexpr std::uint32_t kMem1CachedBase   = 0x80000000u;
  static constexpr std::uint32_t kMem1UncachedBase = 0xC0000000u;
  static constexpr std::uint32_t kMem2CachedBase   = 0x90000000u;
  static constexpr std::uint32_t kMem2UncachedBase = 0xD0000000u;
  static constexpr std::uint32_t kMem2PhysBase     = 0x10000000u;
  static constexpr std::uint32_t kLockedCacheBase  = 0xE0000000u;
  static constexpr std::uint32_t kMmioBase         = 0xCC000000u;
  static constexpr std::uint32_t kMmioEnd          = 0xCE000000u;
  static constexpr std::uint32_t kWgpAddress       = 0xCC008000u;

  GuestMemory();
  ~GuestMemory();

  GuestMemory(const GuestMemory&) = delete;
  GuestMemory& operator=(const GuestMemory&) = delete;

  void reset();

  // Translates effective/physical RAM address to host pointer, or nullptr if unmapped / MMIO.
  std::uint8_t* translate_ram(std::uint32_t addr, std::size_t access_size = 1) noexcept;
  const std::uint8_t* translate_ram(std::uint32_t addr, std::size_t access_size = 1) const noexcept;

  static bool is_mmio_address(std::uint32_t addr) noexcept {
    return addr >= kMmioBase && addr < kMmioEnd;
  }

  void register_mmio(MmioHandler handler);
  void clear_mmio_handlers();

  bool read_bytes(std::uint32_t addr, void* dst, std::size_t size) const noexcept;
  bool write_bytes(std::uint32_t addr, const void* src, std::size_t size) noexcept;

  // Cached MEM1/MEM2 (0x80000000 / 0x90000000), where nearly all game accesses go, are handled
  // inline; everything else (other mirrors, the locked cache, MMIO, unmapped) takes the slow path.
  const std::uint8_t* fast_ptr(std::uint32_t addr, std::uint32_t size) const noexcept {
    const std::uint32_t o1 = addr - kMem1CachedBase;
    if (o1 <= kMem1Size - size) {
      return m_mem1_data + o1;
    }
    const std::uint32_t o2 = addr - kMem2CachedBase;
    if (o2 <= kMem2Size - size) {
      return m_mem2_data + o2;
    }
    return nullptr;
  }
  std::uint8_t* fast_ptr(std::uint32_t addr, std::uint32_t size) noexcept {
    return const_cast<std::uint8_t*>(static_cast<const GuestMemory*>(this)->fast_ptr(addr, size));
  }

  std::uint8_t read_u8(std::uint32_t addr) const noexcept {
    const auto* p = fast_ptr(addr, 1);
    return p ? *p : read_u8_slow(addr);
  }
  std::uint16_t read_u16(std::uint32_t addr) const noexcept {
    const auto* p = fast_ptr(addr, 2);
    return p ? read_be16(p) : read_u16_slow(addr);
  }
  std::uint32_t read_u32(std::uint32_t addr) const noexcept {
    const auto* p = fast_ptr(addr, 4);
    return p ? read_be32(p) : read_u32_slow(addr);
  }
  std::uint64_t read_u64(std::uint32_t addr) const noexcept {
    const auto* p = fast_ptr(addr, 8);
    return p ? read_be64(p) : read_u64_slow(addr);
  }
  float read_f32(std::uint32_t addr) const noexcept { return std::bit_cast<float>(read_u32(addr)); }
  double read_f64(std::uint32_t addr) const noexcept { return std::bit_cast<double>(read_u64(addr)); }

  void write_u8(std::uint32_t addr, std::uint8_t value) noexcept {
    if (auto* p = fast_ptr(addr, 1)) {
      *p = value;
    } else {
      write_u8_slow(addr, value);
    }
  }
  void write_u16(std::uint32_t addr, std::uint16_t value) noexcept {
    if (auto* p = fast_ptr(addr, 2)) {
      write_be16(p, value);
    } else {
      write_u16_slow(addr, value);
    }
  }
  void write_u32(std::uint32_t addr, std::uint32_t value) noexcept {
    if (auto* p = fast_ptr(addr, 4)) {
      write_be32(p, value);
    } else {
      write_u32_slow(addr, value);
    }
  }
  void write_u64(std::uint32_t addr, std::uint64_t value) noexcept {
    if (auto* p = fast_ptr(addr, 8)) {
      write_be64(p, value);
    } else {
      write_u64_slow(addr, value);
    }
  }
  void write_f32(std::uint32_t addr, float value) noexcept { write_u32(addr, std::bit_cast<std::uint32_t>(value)); }
  void write_f64(std::uint32_t addr, double value) noexcept { write_u64(addr, std::bit_cast<std::uint64_t>(value)); }

  std::uint8_t read_u8_slow(std::uint32_t addr) const noexcept;
  std::uint16_t read_u16_slow(std::uint32_t addr) const noexcept;
  std::uint32_t read_u32_slow(std::uint32_t addr) const noexcept;
  std::uint64_t read_u64_slow(std::uint32_t addr) const noexcept;
  void write_u8_slow(std::uint32_t addr, std::uint8_t value) noexcept;
  void write_u16_slow(std::uint32_t addr, std::uint16_t value) noexcept;
  void write_u32_slow(std::uint32_t addr, std::uint32_t value) noexcept;
  void write_u64_slow(std::uint32_t addr, std::uint64_t value) noexcept;

  // Diagnostic hook invoked on every unmapped (non-RAM, non-MMIO) guest access.
  using UnmappedAccessHook = std::function<void(std::uint32_t addr, bool is_write)>;
  void set_unmapped_access_hook(UnmappedAccessHook hook) { m_unmapped_hook = std::move(hook); }

  std::span<std::uint8_t> mem1() noexcept { return m_mem1; }
  std::span<std::uint8_t> mem2() noexcept { return m_mem2; }
  std::span<std::uint8_t> locked_cache() noexcept { return m_locked_cache; }

private:
  const MmioHandler* find_mmio(std::uint32_t addr) const noexcept;
  void notify_unmapped(std::uint32_t addr, bool is_write) const noexcept {
    if (m_unmapped_hook) {
      m_unmapped_hook(addr, is_write);
    }
  }

  std::vector<std::uint8_t> m_mem1;
  std::vector<std::uint8_t> m_mem2;
  std::vector<std::uint8_t> m_locked_cache;
  std::vector<MmioHandler> m_mmio_handlers;
  UnmappedAccessHook m_unmapped_hook;
  // Stable data pointers of m_mem1/m_mem2 (never resized) for the inline fast path.
  std::uint8_t* m_mem1_data = nullptr;
  std::uint8_t* m_mem2_data = nullptr;
};

} // namespace mpt::mem
