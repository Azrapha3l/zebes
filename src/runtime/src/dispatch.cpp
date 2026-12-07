#include "mpt/runtime/dispatch.hpp"
#include "mpt/diagnostics/log.hpp"

#include <algorithm>

namespace mpt::rt {

RuntimeDispatcher::RuntimeDispatcher()
    : m_mem1_table(kMem1Slots, nullptr) {}

void RuntimeDispatcher::clear() {
  std::fill(m_mem1_table.begin(), m_mem1_table.end(), nullptr);
  m_ext_table.clear();
  m_hle_overrides.clear();
  m_count = 0;
}

void RuntimeDispatcher::register_module_table(std::span<const GuestFunctionEntry> entries) {
  for (const auto& e : entries) {
    register_function(e.guest_address, e.fn);
  }
}

void RuntimeDispatcher::register_function(std::uint32_t guest_address, GuestFn fn) {
  if (!fn) {
    return;
  }
  if (m_hle_overrides.contains(guest_address)) {
    return;
  }
  if (guest_address >= kMem1Base && guest_address < kMem1Base + mpt::mem::GuestMemory::kMem1Size &&
      (guest_address & 3u) == 0u) {
    const std::size_t idx = (guest_address - kMem1Base) >> 2;
    if (m_mem1_table[idx] == nullptr) {
      ++m_count;
    }
    m_mem1_table[idx] = fn;
  } else {
    if (!m_ext_table.contains(guest_address)) {
      ++m_count;
    }
    m_ext_table[guest_address] = fn;
  }
}

void RuntimeDispatcher::register_hle_override(std::uint32_t guest_address, GuestFn fn) {
  if (!fn) {
    return;
  }
  m_hle_overrides[guest_address] = fn;
  if (guest_address >= kMem1Base && guest_address < kMem1Base + mpt::mem::GuestMemory::kMem1Size &&
      (guest_address & 3u) == 0u) {
    const std::size_t idx = (guest_address - kMem1Base) >> 2;
    if (m_mem1_table[idx] == nullptr) {
      ++m_count;
    }
    m_mem1_table[idx] = fn;
  } else {
    if (!m_ext_table.contains(guest_address)) {
      ++m_count;
    }
    m_ext_table[guest_address] = fn;
  }
}

GuestFn RuntimeDispatcher::resolve(std::uint32_t guest_address) const noexcept {
  if (auto hle_it = m_hle_overrides.find(guest_address); hle_it != m_hle_overrides.end()) {
    return hle_it->second;
  }
  if (guest_address >= kMem1Base && guest_address < kMem1Base + mpt::mem::GuestMemory::kMem1Size &&
      (guest_address & 3u) == 0u) {
    return m_mem1_table[(guest_address - kMem1Base) >> 2];
  }
  if (auto it = m_ext_table.find(guest_address); it != m_ext_table.end()) {
    return it->second;
  }
  return nullptr;
}

bool RuntimeDispatcher::call(std::uint32_t guest_address,
                             PpcContext& ctx,
                             mpt::mem::GuestMemory& mem) const {
  if (GuestFn fn = resolve(guest_address)) {
    fn(ctx, mem);
    return true;
  }
  MPT_LOG_FIRST(mpt::diag::LogCategory::CPU,
                mpt::diag::LogLevel::Error,
                "unregistered_indirect_call",
                guest_address,
                "Missing guest function target at 0x{:08X} (LR=0x{:08X})",
                guest_address, ctx.lr);
  return false;
}

} // namespace mpt::rt
