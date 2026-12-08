#include "mpt/memory/guest_memory.hpp"
#include "mpt/diagnostics/log.hpp"

#include <algorithm>
#include <cstring>

namespace mpt::mem {

GuestMemory::GuestMemory()
    : m_mem1(kMem1Size, 0),
      m_mem2(kMem2Size, 0),
      m_locked_cache(kLockedCacheSize, 0) {}

GuestMemory::~GuestMemory() = default;

void GuestMemory::reset() {
  std::fill(m_mem1.begin(), m_mem1.end(), std::uint8_t{0});
  std::fill(m_mem2.begin(), m_mem2.end(), std::uint8_t{0});
  std::fill(m_locked_cache.begin(), m_locked_cache.end(), std::uint8_t{0});
}

std::uint8_t* GuestMemory::translate_ram(std::uint32_t addr, std::size_t access_size) noexcept {
  return const_cast<std::uint8_t*>(
      static_cast<const GuestMemory*>(this)->translate_ram(addr, access_size));
}

const std::uint8_t* GuestMemory::translate_ram(std::uint32_t addr, std::size_t access_size) const noexcept {
  if (access_size == 0) {
    return nullptr;
  }

  auto check_span = [access_size](const std::vector<std::uint8_t>& buf, std::uint32_t offset) -> const std::uint8_t* {
    const std::uint64_t end = static_cast<std::uint64_t>(offset) + access_size;
    if (end <= buf.size()) {
      return buf.data() + offset;
    }
    return nullptr;
  };

  if (addr < kMem1Size) {
    return check_span(m_mem1, addr);
  }
  if (addr >= kMem1CachedBase && addr < kMem1CachedBase + kMem1Size) {
    return check_span(m_mem1, addr - kMem1CachedBase);
  }
  if (addr >= kMem1UncachedBase && addr < kMem1UncachedBase + kMem1Size) {
    return check_span(m_mem1, addr - kMem1UncachedBase);
  }

  if (addr >= kMem2PhysBase && addr < kMem2PhysBase + kMem2Size) {
    return check_span(m_mem2, addr - kMem2PhysBase);
  }
  if (addr >= kMem2CachedBase && addr < kMem2CachedBase + kMem2Size) {
    return check_span(m_mem2, addr - kMem2CachedBase);
  }
  if (addr >= kMem2UncachedBase && addr < kMem2UncachedBase + kMem2Size) {
    return check_span(m_mem2, addr - kMem2UncachedBase);
  }

  if (addr >= kLockedCacheBase && addr < kLockedCacheBase + kLockedCacheSize) {
    return check_span(m_locked_cache, addr - kLockedCacheBase);
  }

  return nullptr;
}

void GuestMemory::register_mmio(MmioHandler handler) {
  m_mmio_handlers.push_back(std::move(handler));
}

void GuestMemory::clear_mmio_handlers() {
  m_mmio_handlers.clear();
}

const MmioHandler* GuestMemory::find_mmio(std::uint32_t addr) const noexcept {
  for (const auto& h : m_mmio_handlers) {
    const std::uint64_t end = static_cast<std::uint64_t>(h.range_start) + h.range_size;
    if (addr >= h.range_start && addr < end) {
      return &h;
    }
  }
  return nullptr;
}

bool GuestMemory::read_bytes(std::uint32_t addr, void* dst, std::size_t size) const noexcept {
  if (size == 0) {
    return true;
  }
  const std::uint8_t* ptr = translate_ram(addr, size);
  if (!ptr) {
    return false;
  }
  std::memcpy(dst, ptr, size);
  return true;
}

bool GuestMemory::write_bytes(std::uint32_t addr, const void* src, std::size_t size) noexcept {
  if (size == 0) {
    return true;
  }
  std::uint8_t* ptr = translate_ram(addr, size);
  if (!ptr) {
    return false;
  }
  std::memcpy(ptr, src, size);
  return true;
}

std::uint8_t GuestMemory::read_u8(std::uint32_t addr) const noexcept {
  if (const auto* p = translate_ram(addr, 1)) {
    return *p;
  }
  if (is_mmio_address(addr)) {
    if (const auto* h = find_mmio(addr); h && h->read_fn) {
      return static_cast<std::uint8_t>(h->read_fn(addr, 1));
    }
  }
  notify_unmapped(addr, false);
  MPT_LOG_FIRST(mpt::diag::LogCategory::Memory, mpt::diag::LogLevel::Warn,
                "read_u8_unmapped", addr, "Unmapped read_u8 at 0x{:08X}", addr);
  return 0;
}

std::uint16_t GuestMemory::read_u16(std::uint32_t addr) const noexcept {
  if (const auto* p = translate_ram(addr, 2)) {
    return read_be16(p);
  }
  if (is_mmio_address(addr)) {
    if (const auto* h = find_mmio(addr); h && h->read_fn) {
      return static_cast<std::uint16_t>(h->read_fn(addr, 2));
    }
  }
  notify_unmapped(addr, false);
  MPT_LOG_FIRST(mpt::diag::LogCategory::Memory, mpt::diag::LogLevel::Warn,
                "read_u16_unmapped", addr, "Unmapped read_u16 at 0x{:08X}", addr);
  return 0;
}

std::uint32_t GuestMemory::read_u32(std::uint32_t addr) const noexcept {
  if (const auto* p = translate_ram(addr, 4)) {
    return read_be32(p);
  }
  if (is_mmio_address(addr)) {
    if (const auto* h = find_mmio(addr); h && h->read_fn) {
      return h->read_fn(addr, 4);
    }
  }
  notify_unmapped(addr, false);
  MPT_LOG_FIRST(mpt::diag::LogCategory::Memory, mpt::diag::LogLevel::Warn,
                "read_u32_unmapped", addr, "Unmapped read_u32 at 0x{:08X}", addr);
  return 0;
}

std::uint64_t GuestMemory::read_u64(std::uint32_t addr) const noexcept {
  if (const auto* p = translate_ram(addr, 8)) {
    return read_be64(p);
  }
  notify_unmapped(addr, false);
  MPT_LOG_FIRST(mpt::diag::LogCategory::Memory, mpt::diag::LogLevel::Warn,
                "read_u64_unmapped", addr, "Unmapped read_u64 at 0x{:08X}", addr);
  return 0;
}

float GuestMemory::read_f32(std::uint32_t addr) const noexcept {
  return std::bit_cast<float>(read_u32(addr));
}

double GuestMemory::read_f64(std::uint32_t addr) const noexcept {
  return std::bit_cast<double>(read_u64(addr));
}

void GuestMemory::write_u8(std::uint32_t addr, std::uint8_t value) noexcept {
  if (auto* p = translate_ram(addr, 1)) {
    *p = value;
    return;
  }
  if (is_mmio_address(addr)) {
    if (const auto* h = find_mmio(addr); h && h->write_fn) {
      h->write_fn(addr, 1, value);
      return;
    }
  }
  notify_unmapped(addr, true);
  MPT_LOG_FIRST(mpt::diag::LogCategory::Memory, mpt::diag::LogLevel::Warn,
                "write_u8_unmapped", addr, "Unmapped write_u8 at 0x{:08X} = 0x{:02X}", addr, value);
}

void GuestMemory::write_u16(std::uint32_t addr, std::uint16_t value) noexcept {
  if (auto* p = translate_ram(addr, 2)) {
    write_be16(p, value);
    return;
  }
  if (is_mmio_address(addr)) {
    if (const auto* h = find_mmio(addr); h && h->write_fn) {
      h->write_fn(addr, 2, value);
      return;
    }
  }
  notify_unmapped(addr, true);
  MPT_LOG_FIRST(mpt::diag::LogCategory::Memory, mpt::diag::LogLevel::Warn,
                "write_u16_unmapped", addr, "Unmapped write_u16 at 0x{:08X} = 0x{:04X}", addr, value);
}

void GuestMemory::write_u32(std::uint32_t addr, std::uint32_t value) noexcept {
  if (auto* p = translate_ram(addr, 4)) {
    write_be32(p, value);
    return;
  }
  if (is_mmio_address(addr)) {
    if (const auto* h = find_mmio(addr); h && h->write_fn) {
      h->write_fn(addr, 4, value);
      return;
    }
  }
  notify_unmapped(addr, true);
  MPT_LOG_FIRST(mpt::diag::LogCategory::Memory, mpt::diag::LogLevel::Warn,
                "write_u32_unmapped", addr, "Unmapped write_u32 at 0x{:08X} = 0x{:08X}", addr, value);
}

void GuestMemory::write_u64(std::uint32_t addr, std::uint64_t value) noexcept {
  if (auto* p = translate_ram(addr, 8)) {
    write_be64(p, value);
    return;
  }
  if (is_mmio_address(addr)) {
    if (const auto* h = find_mmio(addr); h && h->write_fn) {
      h->write_fn(addr, 4, static_cast<std::uint32_t>(value >> 32));
      h->write_fn(addr + 4u, 4, static_cast<std::uint32_t>(value & 0xFFFFFFFFULL));
      return;
    }
  }
  notify_unmapped(addr, true);
  MPT_LOG_FIRST(mpt::diag::LogCategory::Memory, mpt::diag::LogLevel::Warn,
                "write_u64_unmapped", addr, "Unmapped write_u64 at 0x{:08X}", addr);
}

void GuestMemory::write_f32(std::uint32_t addr, float value) noexcept {
  write_u32(addr, std::bit_cast<std::uint32_t>(value));
}

void GuestMemory::write_f64(std::uint32_t addr, double value) noexcept {
  write_u64(addr, std::bit_cast<std::uint64_t>(value));
}

} // namespace mpt::mem
