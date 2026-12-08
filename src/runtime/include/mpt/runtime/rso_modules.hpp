#pragma once

#include "mpt/memory/guest_memory.hpp"
#include "mpt/runtime/dispatch.hpp"
#include "mpt/runtime/gamelib_abi.hpp"

#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace mpt::rt {

// Binds ahead-of-time recompiled `.rso` modules (MptRsoModule) to the address the guest RSO
// linker placed them at, and resolves the linker's far-call veneers.
//
// Binding is lazy: the first call into an unregistered address makes the dispatcher ask the binder,
// which walks back from the target looking for a linked RSO header (`+0x08` section count,
// `+0x10` = header + name offset, name string equal to the module's). The module bias
// (`link_base - fake_base`) is then published to the generated code and every function is
// registered at its linked address.
class RsoModuleBinder {
public:
  struct Binding {
    const MptRsoModule* module = nullptr;
    std::uint32_t link_base = 0;
  };

  static RsoModuleBinder& instance();

  // Adds recompiled modules (from a game module DLL's `mpt_gamelib_rso_modules`).
  void add_modules(std::span<const MptRsoModule* const> modules);
  // Installs the dispatcher miss resolver.
  void install(RuntimeDispatcher& disp);
  void reset();

  // Dispatcher miss handler: returns the address to call (the same address once a module has been
  // bound, a veneer's destination with CTR set), or 0 when the target stays unresolved.
  std::uint32_t resolve_miss(RuntimeDispatcher& disp,
                             std::uint32_t addr,
                             PpcContext& ctx,
                             const mpt::mem::GuestMemory& mem);

  // Recognizes the RSO linker far-call veneer:
  //   stw r12,4(r1); lis r12,hi; addi r12,r12,lo; mtctr r12; lwz r12,4(r1); bctr
  // (or without the r12 save/restore) and returns its destination.
  static std::optional<std::uint32_t> decode_veneer(const mpt::mem::GuestMemory& mem,
                                                    std::uint32_t addr);
  // Finds a linked header of `module` whose image covers `addr`.
  static std::optional<std::uint32_t> find_link_base(const mpt::mem::GuestMemory& mem,
                                                     const MptRsoModule& module,
                                                     std::uint32_t addr);

  std::size_t module_count() const;
  std::size_t bound_count() const;
  std::size_t veneer_count() const;
  std::vector<Binding> bindings() const;

private:
  RsoModuleBinder() = default;
  void bind(RuntimeDispatcher& disp, const MptRsoModule& module, std::uint32_t link_base);
  void unbind(RuntimeDispatcher& disp, std::size_t index);

  mutable std::mutex m_mutex;
  std::vector<const MptRsoModule*> m_modules;
  std::vector<Binding> m_bindings; // parallel to m_modules (link_base 0 = unbound)
  std::unordered_map<std::uint32_t, std::uint32_t> m_veneers;
  std::size_t m_bound_total = 0;
};

} // namespace mpt::rt
