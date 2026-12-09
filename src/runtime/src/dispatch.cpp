#include "mpt/runtime/dispatch.hpp"
#include "mpt/diagnostics/log.hpp"

#include <algorithm>
#include <cstdio>

namespace mpt::rt {

namespace {
// Guest call stack of the guest thread running on this host thread (one per GuestThreadSwitcher
// coroutine), used for halt / unmapped-access diagnostics.
thread_local std::vector<std::uint32_t> t_shadow_stack;
} // namespace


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
  std::lock_guard<std::mutex> lock(m_stop_mutex);
  m_stop_requested.store(false, std::memory_order_relaxed);
  m_stop_reason.clear();
  m_halt_pc = 0;
  m_halted = false;
  m_in_irq = false;
  m_dec_value = 0x7FFFFFFFu;
  m_dec_base_tb = 0;
  m_dec_armed = false;
  m_dec_exceptions = 0;
  m_halt_reason.clear();
  m_total_calls = 0;
  m_loop_ticks = 0;
  m_missing_targets.clear();
  m_trace_ring.clear();
  m_trace_cursor = 0;
  m_halt_stack.clear();
}

void RuntimeDispatcher::request_halt(std::string reason) const {
  std::lock_guard<std::mutex> lock(m_stop_mutex);
  if (m_stop_reason.empty()) {
    m_stop_reason = reason;
  }
  if (!m_halted) {
    m_halted = true;
    m_halt_reason = std::move(reason);
  }
  m_stop_requested.store(true, std::memory_order_release);
}

std::vector<std::uint32_t> RuntimeDispatcher::current_call_stack() const {
  return t_shadow_stack;
}

[[noreturn]] void RuntimeDispatcher::halt_now(std::string reason) const {
  if (m_halt_stack.empty()) {
    m_halt_stack = t_shadow_stack;
  }
  request_halt(std::move(reason));
  std::string msg;
  {
    std::lock_guard<std::mutex> lock(m_stop_mutex);
    msg = m_halt_reason;
  }
  throw GuestHaltException(std::move(msg));
}

[[noreturn]] void RuntimeDispatcher::halt_from_watchdog(std::uint32_t pc) const {
  if (m_halt_stack.empty()) {
    m_halt_stack = t_shadow_stack;
  }
  std::string msg;
  {
    std::lock_guard<std::mutex> lock(m_stop_mutex);
    if (m_halt_pc == 0u) {
      m_halt_pc = pc;
    }
    const std::string& base = !m_stop_reason.empty() ? m_stop_reason : m_halt_reason;
    char hexbuf[16];
    std::snprintf(hexbuf, sizeof(hexbuf), "0x%08X", pc);
    msg = (base.empty() ? std::string("Halted") : base) + " at " + hexbuf;
    m_halted = true;
    m_halt_reason = msg;
    m_stop_requested.store(true, std::memory_order_release);
  }
  throw GuestHaltException(std::move(msg));
}

void RuntimeDispatcher::run(std::uint32_t entry_address,
                            PpcContext& ctx,
                            mpt::mem::GuestMemory& mem) const {
  struct ActiveGuard {
    const RuntimeDispatcher* self;
    PpcContext* prev_ctx;
    mpt::mem::GuestMemory* prev_mem;
    ~ActiveGuard() {
      self->m_active_ctx = prev_ctx;
      self->m_active_mem = prev_mem;
    }
  } guard{this, m_active_ctx, m_active_mem};
  m_active_ctx = &ctx;
  m_active_mem = &mem;

  try {
    call(entry_address, ctx, mem);
  } catch (const GuestHaltException&) {
    // Clean unwind when call budget or HLE halt condition triggers.
  }
}

void RuntimeDispatcher::tick_loop_interrupts() const {
  if (!m_active_ctx || !m_active_mem || (m_active_ctx->msr & 0x8000u) == 0u || m_in_irq ||
      m_stop_requested.load(std::memory_order_relaxed)) {
    return;
  }
  if (m_vi_tick_cb) {
    m_vi_tick_cb();
  }
  check_interrupts(*m_active_ctx, *m_active_mem);
}

namespace {
std::uint64_t timebase(const PpcContext& ctx) noexcept {
  return (static_cast<std::uint64_t>(ctx.tbu) << 32) | ctx.tbl;
}
} // namespace

std::uint32_t RuntimeDispatcher::mfdec(const PpcContext& ctx) const noexcept {
  return m_dec_value - static_cast<std::uint32_t>(timebase(ctx) - m_dec_base_tb);
}

void RuntimeDispatcher::mtdec(const PpcContext& ctx, std::uint32_t value) const noexcept {
  m_dec_value = value;
  m_dec_base_tb = timebase(ctx);
  // The exception is raised when bit 0 goes from 0 to 1; a negative value just keeps counting.
  m_dec_armed = (value & 0x80000000u) == 0u;
}

bool RuntimeDispatcher::take_decrementer_exception(const PpcContext& ctx) const noexcept {
  if (!m_dec_armed || timebase(ctx) - m_dec_base_tb <= m_dec_value) {
    return false;
  }
  m_dec_armed = false;
  ++m_dec_exceptions;
  return true;
}

void RuntimeDispatcher::check_interrupts(PpcContext& ctx, mpt::mem::GuestMemory& mem) const {
  if ((ctx.msr & 0x8000u) == 0u || m_stop_requested.load(std::memory_order_acquire) || m_in_irq || !m_irq_cb) {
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

void RuntimeDispatcher::unregister_function(std::uint32_t guest_address) {
  if (m_hle_overrides.contains(guest_address)) {
    return;
  }
  if (guest_address >= kMem1Base && guest_address < kMem1Base + mpt::mem::GuestMemory::kMem1Size &&
      (guest_address & 3u) == 0u) {
    GuestFn& slot = m_mem1_table[(guest_address - kMem1Base) >> 2];
    if (slot != nullptr) {
      slot = nullptr;
      --m_count;
    }
  } else if (m_ext_table.erase(guest_address) != 0u) {
    --m_count;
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

void RuntimeDispatcher::watch_check(mpt::mem::GuestMemory& mem, const PpcContext& ctx, std::uint32_t target,
                                    bool on_return) const {
  const std::uint32_t v = mem.read_u32(m_watch_addr);
  if (m_watch_valid && v != m_watch_last && m_watch_reports < 64u) {
    ++m_watch_reports;
    std::string stack;
    for (const std::uint32_t a : t_shadow_stack) {
      stack += std::format(" 0x{:08X}", a);
    }
    MPT_LOG_WARN(mpt::diag::LogCategory::CPU,
                 "Watch 0x{:08X}: 0x{:08X} -> 0x{:08X} {} 0x{:08X} (call #{}, LR=0x{:08X}, r3=0x{:08X}) stack:{}",
                 m_watch_addr, m_watch_last, v, on_return ? "inside callee" : "in body before calling", target,
                 m_total_calls, ctx.lr, ctx.gpr[3], stack);
  }
  m_watch_last = v;
  m_watch_valid = true;
}

bool RuntimeDispatcher::call(std::uint32_t guest_address,
                             PpcContext& ctx,
                             mpt::mem::GuestMemory& mem) const {
  if (m_watch_addr != 0u) {
    watch_check(mem, ctx, guest_address, false);
  }
  if (m_stop_requested.load(std::memory_order_acquire)) {
    halt_from_watchdog(guest_address);
  }

  ++m_total_calls;
  if (m_call_budget > 0 && m_total_calls > m_call_budget) {
    halt_now("Call budget reached (" + std::to_string(m_call_budget) + ")");
  }

  if (m_trace_ring.size() < kTraceRingSize) {
    m_trace_ring.push_back(guest_address);
  } else {
    m_trace_ring[m_trace_cursor] = guest_address;
    m_trace_cursor = (m_trace_cursor + 1) % kTraceRingSize;
  }

  if (guest_address >= m_profile_lo && guest_address < m_profile_hi) {
    ++m_profile_counts[guest_address];
  }

  if (m_trace_enabled) {
    MPT_LOG_DEBUG(mpt::diag::LogCategory::CPU,
                  "call #{} -> 0x{:08X} (LR=0x{:08X}, r3=0x{:08X}, r4=0x{:08X})",
                  m_total_calls, guest_address, ctx.lr, ctx.gpr[3], ctx.gpr[4]);
  }

  // Interval check without a 64-bit division per call when the interval is a power of two.
  const std::uint64_t vi_iv = m_vi_tick_interval;
  const bool vi_due = vi_iv != 0u && ((vi_iv & (vi_iv - 1u)) == 0u ? (m_total_calls & (vi_iv - 1u)) == 0u
                                                                    : (m_total_calls % vi_iv) == 0u);
  if (vi_due &&
      (ctx.msr & 0x8000u) != 0u && !m_in_irq && !m_halted) {
    if (m_vi_tick_cb) {
      m_vi_tick_cb();
    }
    check_interrupts(ctx, mem);
  }

  if (GuestFn fn = resolve(guest_address)) {
    struct ShadowFrame {
      std::vector<std::uint32_t>& stack;
      ~ShadowFrame() { stack.pop_back(); }
    };
    t_shadow_stack.push_back(guest_address);
    const ShadowFrame frame{t_shadow_stack};
    fn(ctx, mem);
    if (m_watch_addr != 0u) {
      watch_check(mem, ctx, guest_address, true);
    }
    return true;
  }

  if (m_miss_resolver) {
    const std::uint32_t redirect = m_miss_resolver(guest_address, ctx, mem);
    if (redirect == guest_address) {
      if (GuestFn fn = resolve(guest_address)) {
        struct ShadowFrame {
          std::vector<std::uint32_t>& stack;
          ~ShadowFrame() { stack.pop_back(); }
        };
        t_shadow_stack.push_back(guest_address);
        const ShadowFrame frame{t_shadow_stack};
        fn(ctx, mem);
        return true;
      }
    } else if (redirect != 0u) {
      return call(redirect, ctx, mem);
    }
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
