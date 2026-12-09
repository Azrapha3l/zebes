#pragma once

#include "mpt/memory/guest_memory.hpp"
#include "mpt/runtime/code_patches.hpp"
#include "mpt/runtime/ppc_context.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <exception>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mpt::rt {

using GuestFn = void (*)(PpcContext& ctx, mpt::mem::GuestMemory& mem);

struct GuestFunctionEntry {
  std::uint32_t guest_address = 0;
  GuestFn fn = nullptr;
};

struct GuestHaltException final : std::exception {
  std::string reason;
  explicit GuestHaltException(std::string r) : reason(std::move(r)) {}
  const char* what() const noexcept override { return reason.c_str(); }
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
  void unregister_function(std::uint32_t guest_address);

  // Called when a call target is not registered. Returns the address to call instead (the same
  // address after registering it, e.g. when binding a dynamically linked module), or 0.
  using MissResolver =
      std::function<std::uint32_t(std::uint32_t, PpcContext&, const mpt::mem::GuestMemory&)>;
  void set_miss_resolver(MissResolver resolver) { m_miss_resolver = std::move(resolver); }

  GuestFn resolve(std::uint32_t guest_address) const noexcept;
  bool call(std::uint32_t guest_address, PpcContext& ctx, mpt::mem::GuestMemory& mem) const;
  void run(std::uint32_t entry_address, PpcContext& ctx, mpt::mem::GuestMemory& mem) const;

  void set_call_budget(std::uint64_t max_calls) noexcept { m_call_budget = max_calls; }
  void set_trace_enabled(bool enabled) noexcept { m_trace_enabled = enabled; }
  // Diagnostics: counts calls whose target lies in [lo, hi).
  void set_profile_range(std::uint32_t lo, std::uint32_t hi) {
    m_profile_lo = lo;
    m_profile_hi = hi;
    m_profile_counts.clear();
  }
  // Diagnostics (--watch-u32): checks a guest word at every call entry and return and logs the
  // innermost function (or caller body) that changed it, with the guest call stack.
  void set_watch_u32(std::uint32_t addr) noexcept {
    m_watch_addr = addr;
    m_watch_valid = false;
  }
  const std::unordered_map<std::uint32_t, std::uint64_t>& profile_counts() const noexcept {
    return m_profile_counts;
  }
  using IrqCheckCallback =
      std::function<void(const RuntimeDispatcher&, PpcContext&, mpt::mem::GuestMemory&)>;
  using ViTickCallback = std::function<void()>;
  void set_irq_check_callback(IrqCheckCallback cb) { m_irq_cb = std::move(cb); }
  void set_vi_tick_callback(ViTickCallback cb) { m_vi_tick_cb = std::move(cb); }
  void set_vi_tick_interval(std::uint64_t calls) noexcept { m_vi_tick_interval = calls; }
  void check_interrupts(PpcContext& ctx, mpt::mem::GuestMemory& mem) const;
  void request_halt(std::string reason) const;
  [[noreturn]] void halt_now(std::string reason) const;
  [[noreturn]] void halt_from_watchdog(std::uint32_t pc) const;
  void tick_loop_interrupts() const;
  bool poll_watchdog(std::uint32_t pc) const {
    if (m_stop_requested.load(std::memory_order_relaxed)) {
      halt_from_watchdog(pc);
    }
    if (m_vi_tick_interval > 0u && (++m_loop_ticks % m_vi_tick_interval) == 0u) {
      tick_loop_interrupts();
    }
    return false;
  }
  void reset_run_state() const;

  // Recompile-time code patches (code_patches.hpp): generated code tests the group of a patched
  // instruction on every pass, so a group can be switched while the game runs; hooks run native
  // code in place of a patched guest instruction range.
  using PatchHook = void (*)(PpcContext& ctx, mpt::mem::GuestMemory& mem);
  bool patch_on(unsigned group) const noexcept {
    return group < patch_group::kCount && m_patch_groups[group].load(std::memory_order_relaxed);
  }
  void set_patch_group(unsigned group, bool on) noexcept {
    if (group < patch_group::kCount) {
      m_patch_groups[group].store(on, std::memory_order_relaxed);
    }
  }
  void run_patch_hook(unsigned hook, PpcContext& ctx, mpt::mem::GuestMemory& mem) const {
    if (hook < patch_hook::kCount && m_patch_hooks[hook] != nullptr) {
      m_patch_hooks[hook](ctx, mem);
    }
  }
  void set_patch_hook(unsigned hook, PatchHook fn) noexcept {
    if (hook < patch_hook::kCount) {
      m_patch_hooks[hook] = fn;
    }
  }

  bool is_halted() const noexcept { return m_halted; }
  std::uint32_t halt_pc() const noexcept { return m_halt_pc; }
  const std::string& halt_reason() const noexcept { return m_halt_reason; }
  std::uint64_t total_calls() const noexcept { return m_total_calls; }
  std::size_t missing_target_count() const noexcept { return m_missing_targets.size(); }
  std::vector<std::uint32_t> recent_trace() const;
  // Guest call stack (outermost first) captured at the moment the run halted.
  const std::vector<std::uint32_t>& halt_call_stack() const noexcept { return m_halt_stack; }
  // Live guest call stack (outermost first) for diagnostics.
  std::vector<std::uint32_t> current_call_stack() const;

  // Guest thread switching (GuestThreadSwitcher): the running coroutine's register file and
  // interrupt-handler nesting state.
  void set_active_ctx(PpcContext* ctx) const noexcept { m_active_ctx = ctx; }
  bool in_irq() const noexcept { return m_in_irq; }

  // Decrementer (SPR 22): counts down at the timebase rate and raises the decrementer exception
  // when it passes zero. One register for the whole CPU, so it lives here (shared by every guest
  // thread and by the game module, which reaches it through `disp`), not in a PpcContext.
  std::uint32_t mfdec(const PpcContext& ctx) const noexcept;
  void mtdec(const PpcContext& ctx, std::uint32_t value) const noexcept;
  // True once per expiry of an armed decrementer (a write re-arms it).
  bool take_decrementer_exception(const PpcContext& ctx) const noexcept;
  std::uint64_t decrementer_exceptions() const noexcept { return m_dec_exceptions; }
  void set_in_irq(bool v) const noexcept { m_in_irq = v; }
  std::size_t registered_count() const noexcept { return m_count; }

private:
  std::array<std::atomic<bool>, patch_group::kCount> m_patch_groups{};
  std::array<PatchHook, patch_hook::kCount> m_patch_hooks{};
  std::vector<GuestFn> m_mem1_table;
  std::unordered_map<std::uint32_t, GuestFn> m_ext_table;
  std::unordered_map<std::uint32_t, GuestFn> m_hle_overrides;
  std::size_t m_count = 0;

  std::uint64_t m_call_budget = 0;
  std::uint64_t m_vi_tick_interval = 1024;
  bool m_trace_enabled = false;
  IrqCheckCallback m_irq_cb;
  ViTickCallback m_vi_tick_cb;
  MissResolver m_miss_resolver;
  std::uint32_t m_profile_lo = 0;
  std::uint32_t m_profile_hi = 0;
  mutable std::unordered_map<std::uint32_t, std::uint64_t> m_profile_counts;
  std::uint32_t m_watch_addr = 0;
  mutable std::uint32_t m_watch_last = 0;
  mutable bool m_watch_valid = false;
  mutable std::uint32_t m_watch_reports = 0;
  void watch_check(mpt::mem::GuestMemory& mem, const PpcContext& ctx, std::uint32_t target, bool on_return) const;
  mutable std::atomic<bool> m_stop_requested{false};
  mutable std::mutex m_stop_mutex;
  mutable std::string m_stop_reason;
  mutable std::uint32_t m_halt_pc = 0;
  mutable bool m_halted = false;
  mutable bool m_in_irq = false;
  mutable std::uint32_t m_dec_value = 0x7FFFFFFFu;
  mutable std::uint64_t m_dec_base_tb = 0;
  mutable bool m_dec_armed = false;
  mutable std::uint64_t m_dec_exceptions = 0;
  mutable std::string m_halt_reason;
  mutable std::uint64_t m_total_calls = 0;
  mutable std::uint64_t m_loop_ticks = 0;
  mutable PpcContext* m_active_ctx = nullptr;
  mutable mpt::mem::GuestMemory* m_active_mem = nullptr;
  mutable std::unordered_set<std::uint32_t> m_missing_targets;
  mutable std::vector<std::uint32_t> m_trace_ring;
  mutable std::size_t m_trace_cursor = 0;
  mutable std::vector<std::uint32_t> m_halt_stack;
};

} // namespace mpt::rt
