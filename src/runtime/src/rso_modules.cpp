#include "mpt/runtime/rso_modules.hpp"

#include "mpt/diagnostics/log.hpp"
#include "mpt/memory/endian.hpp"

#include <cstring>
#include <string_view>

namespace mpt::rt {
namespace {

// Reads guest RAM without going through the unmapped-access hook (scans probe arbitrary words).
std::optional<std::uint32_t> peek_u32(const mpt::mem::GuestMemory& mem, std::uint32_t addr) {
  const std::uint8_t* p = mem.translate_ram(addr, 4);
  if (p == nullptr) {
    return std::nullopt;
  }
  return mpt::mem::read_be32(p);
}

constexpr std::uint32_t kRsoHeaderSize = 0x58u;

} // namespace

RsoModuleBinder& RsoModuleBinder::instance() {
  static RsoModuleBinder* s = new RsoModuleBinder(); // leaked: outlives guest threads
  return *s;
}

void RsoModuleBinder::add_modules(std::span<const MptRsoModule* const> modules) {
  std::lock_guard lock(m_mutex);
  for (const MptRsoModule* m : modules) {
    if (m == nullptr || m->entries == nullptr || m->bias == nullptr) {
      continue;
    }
    m_modules.push_back(m);
    m_bindings.push_back(Binding{m, 0u});
  }
}

void RsoModuleBinder::install(RuntimeDispatcher& disp) {
  disp.set_miss_resolver(
      [this, &disp](std::uint32_t addr, PpcContext& ctx, const mpt::mem::GuestMemory& mem) {
        return resolve_miss(disp, addr, ctx, mem);
      });
}

void RsoModuleBinder::reset() {
  std::lock_guard lock(m_mutex);
  m_modules.clear();
  m_bindings.clear();
  m_veneers.clear();
  m_bound_total = 0;
}

std::optional<std::uint32_t> RsoModuleBinder::decode_veneer(const mpt::mem::GuestMemory& mem,
                                                            std::uint32_t addr) {
  std::uint32_t w[6]{};
  for (std::uint32_t i = 0; i < 6; ++i) {
    const auto v = peek_u32(mem, addr + i * 4u);
    if (!v) {
      return std::nullopt;
    }
    w[i] = *v;
  }
  const std::uint32_t* body = w;
  if (w[0] == 0x91810004u) { // stw r12,4(r1)
    if (w[4] != 0x81810004u || w[5] != 0x4E800420u) { // lwz r12,4(r1); bctr
      return std::nullopt;
    }
    body = w + 1;
  } else if (w[3] != 0x4E800420u) {
    return std::nullopt;
  }
  // lis r12,hi; addi r12,r12,lo (or ori); mtctr r12
  if ((body[0] & 0xFFFF0000u) != 0x3D800000u || body[2] != 0x7D8903A6u) {
    return std::nullopt;
  }
  const std::uint32_t hi = (body[0] & 0xFFFFu) << 16;
  if ((body[1] & 0xFFFF0000u) == 0x398C0000u) {
    return hi + static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(body[1] & 0xFFFFu)));
  }
  if ((body[1] & 0xFFFF0000u) == 0x618C0000u) {
    return hi | (body[1] & 0xFFFFu);
  }
  return std::nullopt;
}

std::optional<std::uint32_t> RsoModuleBinder::find_link_base(const mpt::mem::GuestMemory& mem,
                                                             const MptRsoModule& module,
                                                             std::uint32_t addr) {
  if (module.image_size < kRsoHeaderSize || module.name == nullptr) {
    return std::nullopt;
  }
  const std::string_view name(module.name);
  const std::uint32_t lowest = addr >= module.image_size ? addr - module.image_size + 1u : 0u;
  for (std::uint32_t h = addr & ~3u;; h -= 4u) {
    // Linked header: +0x08 section count, +0x10 absolute name pointer (= header + name offset).
    const auto name_ptr = peek_u32(mem, h + 0x10u);
    if (name_ptr && *name_ptr == h + module.name_offset) {
      const auto nsec = peek_u32(mem, h + 0x08u);
      const std::uint8_t* s = mem.translate_ram(*name_ptr, name.size());
      if (nsec && *nsec == module.section_count && s != nullptr &&
          std::memcmp(s, name.data(), name.size()) == 0) {
        return h;
      }
    }
    if (h < lowest + 4u || h < 4u) {
      break;
    }
  }
  return std::nullopt;
}

void RsoModuleBinder::unbind(RuntimeDispatcher& disp, std::size_t index) {
  Binding& b = m_bindings[index];
  if (b.link_base == 0u) {
    return;
  }
  const std::uint32_t bias = *b.module->bias;
  for (std::size_t i = 0; i < b.module->entry_count; ++i) {
    disp.unregister_function(b.module->entries[i].guest_address + bias);
  }
  b.link_base = 0u;
}

void RsoModuleBinder::bind(RuntimeDispatcher& disp, const MptRsoModule& module, std::uint32_t link_base) {
  // Unbind this module's previous placement and any module whose image overlaps the new one.
  for (std::size_t i = 0; i < m_bindings.size(); ++i) {
    const Binding& b = m_bindings[i];
    if (b.link_base == 0u) {
      continue;
    }
    const bool same = b.module == &module;
    const bool overlap = link_base < b.link_base + b.module->image_size &&
                         b.link_base < link_base + module.image_size;
    if (same || overlap) {
      unbind(disp, i);
    }
  }

  m_veneers.clear(); // a new placement may reuse memory that held another module's veneers
  const std::uint32_t bias = link_base - module.fake_base;
  *module.bias = bias;
  for (std::size_t i = 0; i < module.entry_count; ++i) {
    disp.register_function(module.entries[i].guest_address + bias, module.entries[i].fn);
  }
  if (module.set_dispatcher != nullptr) {
    module.set_dispatcher(&disp);
  }
  for (Binding& b : m_bindings) {
    if (b.module == &module) {
      b.link_base = link_base;
    }
  }
  ++m_bound_total;
  MPT_LOG_INFO(mpt::diag::LogCategory::CPU,
               "Bound RSO module {} at 0x{:08X} (bias 0x{:08X}, {} functions)",
               module.prefix ? module.prefix : "<rso>", link_base, bias, module.entry_count);
}

std::uint32_t RsoModuleBinder::resolve_miss(RuntimeDispatcher& disp,
                                            std::uint32_t addr,
                                            PpcContext& ctx,
                                            const mpt::mem::GuestMemory& mem) {
  std::lock_guard lock(m_mutex);
  if (auto it = m_veneers.find(addr); it != m_veneers.end()) {
    ctx.ctr = it->second;
    return it->second;
  }
  if (const auto target = decode_veneer(mem, addr)) {
    m_veneers.emplace(addr, *target);
    ctx.ctr = *target;
    return *target;
  }
  for (const MptRsoModule* m : m_modules) {
    const auto base = find_link_base(mem, *m, addr);
    if (!base) {
      continue;
    }
    const std::uint32_t bias = *base - m->fake_base;
    bool covers = false;
    for (std::size_t i = 0; i < m->entry_count; ++i) {
      if (m->entries[i].guest_address + bias == addr) {
        covers = true;
        break;
      }
    }
    if (!covers) {
      continue;
    }
    bind(disp, *m, *base);
    return addr;
  }
  return 0u;
}

std::size_t RsoModuleBinder::module_count() const {
  std::lock_guard lock(m_mutex);
  return m_modules.size();
}

std::size_t RsoModuleBinder::bound_count() const {
  std::lock_guard lock(m_mutex);
  std::size_t n = 0;
  for (const Binding& b : m_bindings) {
    n += b.link_base != 0u ? 1u : 0u;
  }
  return n;
}

std::size_t RsoModuleBinder::veneer_count() const {
  std::lock_guard lock(m_mutex);
  return m_veneers.size();
}

std::vector<RsoModuleBinder::Binding> RsoModuleBinder::bindings() const {
  std::lock_guard lock(m_mutex);
  return m_bindings;
}

} // namespace mpt::rt
