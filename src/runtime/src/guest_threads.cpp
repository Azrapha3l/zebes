#include "mpt/runtime/guest_threads.hpp"
#include "mpt/diagnostics/log.hpp"
#include "mpt/memory/endian.hpp"

#include <thread>

namespace mpt::rt {

namespace {
// Exception return (OSLoadContext of the interrupted context) while a decrementer exception is
// delivered. Each guest thread runs on its own host thread, so the stack is thread-local.
struct ExceptionReturn {};
thread_local std::vector<std::uint32_t> t_exception_contexts;
} // namespace

namespace {

bool match_masked(const std::uint8_t* p,
                  const std::uint32_t (*pattern)[2],
                  std::size_t count) noexcept {
  for (std::size_t k = 0; k < count; ++k) {
    if ((mpt::mem::read_be32(p + k * 4u) & pattern[k][0]) != pattern[k][1]) {
      return false;
    }
  }
  return true;
}

std::uint32_t find_unique(const std::uint8_t* mem1,
                          const std::uint32_t (*pattern)[2],
                          std::size_t count) noexcept {
  std::uint32_t found = 0;
  for (std::uint32_t off = 0x6000u; off + count * 4u <= 0x00600000u; off += 4u) {
    if (match_masked(mem1 + off, pattern, count)) {
      if (found != 0u) {
        return 0; // ambiguous
      }
      found = 0x80000000u + off;
    }
  }
  return found;
}

void load_guest_context(PpcContext& ctx, const mpt::mem::GuestMemory& mem, std::uint32_t base) {
  for (std::uint32_t i = 0; i < 32u; ++i) {
    ctx.gpr[i] = mem.read_u32(base + os_context::kGpr + i * 4u);
    ctx.fpr[i].set_ps(mem.read_f64(base + os_context::kFpr + i * 8u),
                      mem.read_f64(base + os_context::kPs1 + i * 8u));
  }
  ctx.cr = mem.read_u32(base + os_context::kCr);
  ctx.lr = mem.read_u32(base + os_context::kLr);
  ctx.ctr = mem.read_u32(base + os_context::kCtr);
  ctx.xer = mem.read_u32(base + os_context::kXer);
  ctx.fpscr = mem.read_u32(base + os_context::kFpscr);
  ctx.srr0 = mem.read_u32(base + os_context::kSrr0);
  ctx.srr1 = mem.read_u32(base + os_context::kSrr1);
  ctx.msr = ctx.srr1 != 0u ? ctx.srr1 : 0x00009032u;
  ctx.pc = ctx.srr0;
  for (std::uint32_t i = 0; i < 8u; ++i) {
    ctx.gqr[i] = mem.read_u32(base + os_context::kGqr + i * 4u);
  }
}

GuestThreadSwitcher* g_switcher = nullptr;

} // namespace

GuestThreadSwitcher& GuestThreadSwitcher::instance() {
  // Intentionally leaked: parked host threads may still wait on its condition variables at exit.
  if (!g_switcher) {
    g_switcher = new GuestThreadSwitcher();
  }
  return *g_switcher;
}

void GuestThreadSwitcher::reset() {
  std::lock_guard lock(m_mutex);
  // Coroutines parked on host threads cannot be destroyed safely; keep them alive but unbound.
  m_by_context.clear();
  m_current = nullptr;
  m_main = nullptr;
  m_switches = 0;
  m_threads_started = 0;
}

void GuestThreadSwitcher::attach(RuntimeDispatcher& disp) {
  reset();
  m_disp = &disp;
}

bool GuestThreadSwitcher::install(const std::uint8_t* mem1, RuntimeDispatcher& disp) {
  // OSSaveContext: stmw r13,0x34(r3); mfspr r0,GQR1; stw r0,0x1A8(r3); mfspr r0,GQR2
  static constexpr std::uint32_t kSave[][2] = {
      {0xFFFFFFFFu, 0xBDA30034u}, {0xFFFFFFFFu, 0x7C11E2A6u},
      {0xFFFFFFFFu, 0x900301A8u}, {0xFFFFFFFFu, 0x7C12E2A6u}};
  // OSLoadContext: lis r4,hi; lwz r6,0x198(r3); addi r5,r4,lo; cmplw r6,r5; ble +0x18
  static constexpr std::uint32_t kLoad[][2] = {
      {0xFFFF0000u, 0x3C800000u}, {0xFFFFFFFFu, 0x80C30198u}, {0xFFFF0000u, 0x38A40000u},
      {0xFFFFFFFFu, 0x7C062840u}, {0xFFFFFFFFu, 0x40810018u}};

  attach(disp);
  m_save_fn = find_unique(mem1, kSave, std::size(kSave));
  m_load_fn = find_unique(mem1, kLoad, std::size(kLoad));
  if (m_save_fn == 0u || m_load_fn == 0u) {
    MPT_LOG_WARN(mpt::diag::LogCategory::OS,
                 "OSSaveContext/OSLoadContext not found (save=0x{:08X}, load=0x{:08X}); guest "
                 "thread switching disabled.",
                 m_save_fn, m_load_fn);
    return false;
  }
  m_orig_save = disp.resolve(m_save_fn);
  if (!m_orig_save) {
    return false;
  }

  disp.register_hle_override(m_save_fn, [](PpcContext& ctx, mpt::mem::GuestMemory& mem) {
    GuestThreadSwitcher& self = instance();
    const std::uint32_t context_addr = ctx.gpr[3];
    self.m_orig_save(ctx, mem);
    self.on_context_saved(ctx, context_addr);
  });
  disp.register_hle_override(m_load_fn, [](PpcContext& ctx, mpt::mem::GuestMemory& mem) {
    if (!t_exception_contexts.empty() && t_exception_contexts.back() == ctx.gpr[3]) {
      throw ExceptionReturn{}; // return from the exception being delivered on this guest thread
    }
    instance().on_load_context(ctx, mem, ctx.gpr[3]);
  });
  MPT_LOG_INFO(mpt::diag::LogCategory::OS,
               "  SDK override: OSSaveContext @ 0x{:08X}, OSLoadContext @ 0x{:08X} -> host "
               "coroutine thread switching",
               m_save_fn, m_load_fn);
  return true;
}

GuestThreadSwitcher::Coroutine* GuestThreadSwitcher::ensure_current(PpcContext& ctx) {
  if (!m_current) {
    // First HLE call: the caller is the boot (main) guest thread on the host main thread.
    auto co = std::make_unique<Coroutine>();
    co->id = 0;
    co->ctx = &ctx;
    m_main = co.get();
    m_current = co.get();
    m_coroutines.push_back(std::move(co));
  }
  return m_current;
}

void GuestThreadSwitcher::on_context_saved(PpcContext& ctx, std::uint32_t context_addr) {
  std::lock_guard lock(m_mutex);
  Coroutine* self = ensure_current(ctx);
  if (self->context_addr == context_addr) {
    return;
  }
  if (self->context_addr != 0u) {
    m_by_context.erase(self->context_addr);
  }
  self->context_addr = context_addr;
  m_by_context[context_addr] = self; // replaces any stale coroutine bound to a reused OSThread
}

void GuestThreadSwitcher::on_load_context(PpcContext& ctx,
                                          mpt::mem::GuestMemory& mem,
                                          std::uint32_t context_addr) {
  Coroutine* self = nullptr;
  Coroutine* target = nullptr;
  bool start = false;
  {
    std::lock_guard lock(m_mutex);
    self = ensure_current(ctx);
    if (context_addr == self->context_addr) {
      return; // Resuming ourselves: native registers already match this SelectThread frame.
    }
    if (auto it = m_by_context.find(context_addr); it != m_by_context.end()) {
      Coroutine* bound = it->second;
      if (bound->parked && mem.read_u32(context_addr + os_context::kSrr0) == bound->parked_srr0) {
        target = bound;
      } else {
        m_by_context.erase(it); // OSThread was re-created (srr0 rewritten): start afresh
      }
    }
    if (!target) {
      auto co = std::make_unique<Coroutine>();
      co->id = static_cast<int>(m_coroutines.size());
      co->owned_ctx = std::make_unique<PpcContext>();
      co->ctx = co->owned_ctx.get();
      co->context_addr = context_addr;
      load_guest_context(*co->ctx, mem, context_addr);
      target = co.get();
      m_by_context[context_addr] = target;
      m_coroutines.push_back(std::move(co));
      start = true;
      ++m_threads_started;
      MPT_LOG_INFO(mpt::diag::LogCategory::OS,
                   "Guest thread #{} started: OSThread 0x{:08X} entry=0x{:08X} sp=0x{:08X} "
                   "arg=0x{:08X}",
                   target->id, context_addr, target->ctx->srr0, target->ctx->gpr[1],
                   target->ctx->gpr[3]);
    }
    if (self->context_addr == 0u) {
      MPT_LOG_WARN(mpt::diag::LogCategory::OS,
                   "Guest thread #{} switched away without a saved OSContext; it cannot resume.",
                   self->id);
    }
  }
  switch_to(self, target, mem, start);
}

void GuestThreadSwitcher::switch_to(Coroutine* self,
                                    Coroutine* target,
                                    mpt::mem::GuestMemory& mem,
                                    bool start) {
  std::unique_lock lock(m_mutex);
  self->in_irq = m_disp->in_irq();
  self->parked = true;
  self->parked_srr0 =
      self->context_addr != 0u ? mem.read_u32(self->context_addr + os_context::kSrr0) : 0u;
  target->parked = false;
  m_current = target;
  ++m_switches;
  if (start) {
    std::thread(&GuestThreadSwitcher::coroutine_main, this, target, &mem).detach();
  } else {
    target->cv.notify_one();
  }
  self->cv.wait(lock, [&] { return m_current == self; });
  self->parked = false;
  lock.unlock();

  m_disp->set_active_ctx(self->ctx);
  m_disp->set_in_irq(self->in_irq);
  if (m_disp->is_halted()) {
    throw GuestHaltException(m_disp->halt_reason());
  }
}

void GuestThreadSwitcher::coroutine_main(Coroutine* co, mpt::mem::GuestMemory* mem) {
  {
    std::unique_lock lock(m_mutex);
    co->cv.wait(lock, [&] { return m_current == co; });
  }
  m_disp->set_active_ctx(co->ctx);
  m_disp->set_in_irq(false);

  PpcContext& ctx = *co->ctx;
  const std::uint32_t entry = ctx.srr0;
  const std::uint32_t exit_fn = ctx.lr; // OSCreateThread points LR at OSExitThread
  try {
    m_disp->call(entry, ctx, *mem);
    if (exit_fn != 0u) {
      m_disp->call(exit_fn, ctx, *mem); // OSExitThread(return value in r3)
    }
    m_disp->halt_now("Guest thread #" + std::to_string(co->id) + " returned past OSExitThread");
  } catch (const GuestHaltException&) {
    // Halt raised on this coroutine: hand control back to the boot thread to report it.
  } catch (...) {
    m_disp->request_halt("Unexpected native exception in guest thread #" + std::to_string(co->id));
  }

  std::lock_guard lock(m_mutex);
  co->parked = true;
  if (m_main && m_main != co) {
    m_current = m_main;
    m_main->cv.notify_one();
  }
}

} // namespace mpt::rt

namespace mpt::rt {

bool GuestThreadSwitcher::deliver_decrementer(const RuntimeDispatcher& disp, PpcContext& ctx,
                                              mpt::mem::GuestMemory& mem) {
  if (!disp.take_decrementer_exception(ctx)) {
    return false;
  }
  const std::uint32_t handler = mem.read_u32(0x80003000u + 8u * 4u); // __OS_EXCEPTION_DECREMENTER
  const std::uint32_t context = mem.read_u32(0x800000D4u);           // OSGetCurrentContext()
  if (handler < 0x80000000u || context < 0x80000000u) {
    return false;
  }
  const PpcContext saved = ctx;
  ctx.msr &= ~0x8000u;
  ctx.gpr[1] = (ctx.gpr[1] - 64u) & ~15u;
  ctx.gpr[3] = 8u;
  ctx.gpr[4] = context;
  ctx.lr = 0x80003000u;
  t_exception_contexts.push_back(context);
  try {
    disp.call(handler, ctx, mem);
  } catch (const ExceptionReturn&) {
    // normal exception return
  } catch (...) {
    t_exception_contexts.pop_back();
    ctx = saved;
    throw;
  }
  t_exception_contexts.pop_back();
  ctx = saved;
  return true;
}

} // namespace mpt::rt
