#include "mpt/runtime/dispatch.hpp"
#include "mpt/diagnostics/log.hpp"

#include <algorithm>

namespace mpt::rt {

namespace {
constexpr std::size_t kTraceRingSize = 32;
}

RuntimeDispatcher::RuntimeDispatcher()
    : m_mem1_table(kMem1Slots, nullptr) {}

void RuntimeDispatcher::clear() {
  std::fill(m_mem1_table.begin(), m_mem1_table.end(), nullptr);
  m_ext_table.clear();
  m_hle_overrides.clear();
  m_count = 0;
  reset_run_state();
}

void RuntimeDispatcher::reset_run_state() const {
  m_halted = false;
  m_in_irq = false;
  m_halt_reason.clear();
  m_total_calls = 0;
  m_missing_targets.clear();
  m_trace_ring.clear();
  m_trace_cursor = 0;
}

void RuntimeDispatcher::request_halt(std::string reason) const {
  if (!m_halted) {
    m_halted = true;
    m_halt_reason = std::move(reason);
  }
}

[[noreturn]] void RuntimeDispatcher::halt_now(std::string reason) const {
  request_halt(std::move(reason));
  throw GuestHaltException(m_halt_reason);
}

void RuntimeDispatcher::run(std::uint32_t entry_address,
                            PpcContext& ctx,
                            mpt::mem::GuestMemory& mem) const {
  try {
    call(entry_address, ctx, mem);
  } catch (const GuestHaltException&) {
    // Clean unwind when call budget or HLE halt condition triggers.
  }
}

void RuntimeDispatcher::check_interrupts(PpcContext& ctx, mpt::mem::GuestMemory& mem) const {
  if ((ctx.msr & 0x8000u) == 0u || m_halted || m_in_irq || !m_irq_cb) {
    return;
  }
  m_in_irq = true;
  try {
    m_irq_cb(*this, ctx, mem);
  } catch (...) {
    m_in_irq = false;
    throw;
  }
  m_in_irq = false;
}

std::vector<std::uint32_t> RuntimeDispatcher::recent_trace() const {
  if (m_trace_ring.size() < kTraceRingSize) {
    return m_trace_ring;
  }
  std::vector<std::uint32_t> ordered;
  ordered.reserve(kTraceRingSize);
  for (std::size_t i = 0; i < kTraceRingSize; ++i) {
    ordered.push_back(m_trace_ring[(m_trace_cursor + i) % kTraceRingSize]);
  }
  return ordered;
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
  // Fast O(1) path for MEM1 (m_mem1_table already stores HLE overrides directly)
  if (guest_address >= kMem1Base && guest_address < kMem1Base + mpt::mem::GuestMemory::kMem1Size &&
      (guest_address & 3u) == 0u) {
    return m_mem1_table[(guest_address - kMem1Base) >> 2];
  }
  if (auto hle_it = m_hle_overrides.find(guest_address); hle_it != m_hle_overrides.end()) {
    return hle_it->second;
  }
  if (auto it = m_ext_table.find(guest_address); it != m_ext_table.end()) {
    return it->second;
  }
  return nullptr;
}

bool RuntimeDispatcher::call(std::uint32_t guest_address,
                             PpcContext& ctx,
                             mpt::mem::GuestMemory& mem) const {
  if (m_halted) {
    throw GuestHaltException(m_halt_reason);
  }

  ++m_total_calls;
  if (m_call_budget > 0 && m_total_calls > m_call_budget) {
    request_halt("Call budget reached (" + std::to_string(m_call_budget) + ")");
    throw GuestHaltException(m_halt_reason);
  }

  if (m_trace_ring.size() < kTraceRingSize) {
    m_trace_ring.push_back(guest_address);
  } else {
    m_trace_ring[m_trace_cursor] = guest_address;
    m_trace_cursor = (m_trace_cursor + 1) % kTraceRingSize;
  }

  if (m_trace_enabled) {
    MPT_LOG_DEBUG(mpt::diag::LogCategory::CPU,
                  "call #{} -> 0x{:08X} (LR=0x{:08X}, r3=0x{:08X}, r4=0x{:08X})",
                  m_total_calls, guest_address, ctx.lr, ctx.gpr[3], ctx.gpr[4]);
  }

  if (m_vi_tick_interval > 0u && (m_total_calls % m_vi_tick_interval) == 0u &&
      (ctx.msr & 0x8000u) != 0u && !m_in_irq && !m_halted) {
    if (m_vi_tick_cb) {
      m_vi_tick_cb();
    }
    check_interrupts(ctx, mem);
  }

  if (GuestFn fn = resolve(guest_address)) {
    fn(ctx, mem);
    return true;
  }

  m_missing_targets.insert(guest_address);
  MPT_LOG_FIRST(mpt::diag::LogCategory::CPU,
                mpt::diag::LogLevel::Error,
                "unregistered_indirect_call",
                guest_address,
                "Missing guest function target at 0x{:08X} (LR=0x{:08X})",
                guest_address, ctx.lr);
  return false;
}

} // namespace mpt::rt
