#pragma once

#include "mpt/memory/guest_memory.hpp"
#include "mpt/runtime/dispatch.hpp"
#include "mpt/runtime/ppc_context.hpp"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace mpt::rt {

// Revolution OSContext field offsets (big-endian guest layout).
namespace os_context {
inline constexpr std::uint32_t kGpr = 0x000u;
inline constexpr std::uint32_t kCr = 0x080u;
inline constexpr std::uint32_t kLr = 0x084u;
inline constexpr std::uint32_t kCtr = 0x088u;
inline constexpr std::uint32_t kXer = 0x08Cu;
inline constexpr std::uint32_t kFpr = 0x090u;
inline constexpr std::uint32_t kFpscr = 0x194u;
inline constexpr std::uint32_t kSrr0 = 0x198u;
inline constexpr std::uint32_t kSrr1 = 0x19Cu;
inline constexpr std::uint32_t kGqr = 0x1A4u;
inline constexpr std::uint32_t kPs1 = 0x1C8u;
} // namespace os_context

// Maps guest OSThread context switches onto host threads used as coroutines.
//
// Statically recompiled code keeps each guest call stack on the native stack, so the SDK's
// OSSaveContext/OSLoadContext (setjmp/longjmp + rfi) cannot switch threads by swapping registers.
// Instead every guest thread runs on its own host thread and exactly one of them runs at a time:
//   * OSSaveContext still runs the recompiled body, and binds the context to the running coroutine.
//   * OSLoadContext(ctx) parks the running coroutine and resumes the one bound to `ctx`, or starts
//     a new coroutine from the guest register image (srr0 = entry) for a freshly created thread.
// SelectThread's code after OSLoadContext is just its epilogue, so a parked coroutine that is later
// resumed simply returns from OSLoadContext with its own (untouched) native registers.
class GuestThreadSwitcher {
public:
  static GuestThreadSwitcher& instance();

  // Discovers OSSaveContext/OSLoadContext in MEM1 and installs the HLE overrides.
  bool install(const std::uint8_t* mem1, RuntimeDispatcher& disp);
  // Resets coroutine bookkeeping and binds the dispatcher (install() calls this first).
  void attach(RuntimeDispatcher& disp);
  void reset();

  std::uint32_t save_context_addr() const noexcept { return m_save_fn; }
  std::uint32_t load_context_addr() const noexcept { return m_load_fn; }
  std::uint64_t switches() const noexcept { return m_switches; }
  std::uint64_t threads_started() const noexcept { return m_threads_started; }

  // HLE entry points (also used by unit tests).
  void on_context_saved(PpcContext& ctx, std::uint32_t context_addr);
  void on_load_context(PpcContext& ctx, mpt::mem::GuestMemory& mem, std::uint32_t context_addr);

  // Decrementer exception: when DEC has passed zero, runs the OS handler installed for exception 8
  // (0x80003000 + 8*4; the SDK's alarm dispatcher) with the interrupted context, as the CPU would
  // vector to 0x900. The handler ends with OSLoadContext(interrupted context) - the exception
  // return - which unwinds back here instead of continuing past the call. Returns true if a
  // handler ran.
  static bool deliver_decrementer(const RuntimeDispatcher& disp, PpcContext& ctx, mpt::mem::GuestMemory& mem);

private:
  struct Coroutine {
    int id = 0;
    PpcContext* ctx = nullptr;
    std::unique_ptr<PpcContext> owned_ctx;
    std::uint32_t context_addr = 0;
    std::uint32_t parked_srr0 = 0;
    bool parked = false;
    bool in_irq = false;
    std::condition_variable cv;
  };

  GuestThreadSwitcher() = default;
  Coroutine* ensure_current(PpcContext& ctx);
  void switch_to(Coroutine* self, Coroutine* target, mpt::mem::GuestMemory& mem, bool start);
  void coroutine_main(Coroutine* co, mpt::mem::GuestMemory* mem);

  RuntimeDispatcher* m_disp = nullptr;
  std::uint32_t m_save_fn = 0;
  std::uint32_t m_load_fn = 0;
  GuestFn m_orig_save = nullptr;

  std::mutex m_mutex;
  Coroutine* m_current = nullptr;
  Coroutine* m_main = nullptr;
  std::deque<std::unique_ptr<Coroutine>> m_coroutines;
  std::unordered_map<std::uint32_t, Coroutine*> m_by_context;
  std::uint64_t m_switches = 0;
  std::uint64_t m_threads_started = 0;
};

} // namespace mpt::rt
