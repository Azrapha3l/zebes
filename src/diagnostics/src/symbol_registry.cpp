#include "mpt/diagnostics/symbol_registry.hpp"

#include <algorithm>
#include <cstdio>

namespace mpt::diag {

void GuestSymbolRegistry::clear() {
  m_symbols.clear();
  m_sorted = true;
}

void GuestSymbolRegistry::add(GuestSymbol symbol) {
  m_symbols.push_back(std::move(symbol));
  m_sorted = false;
}

void GuestSymbolRegistry::sort_and_index() {
  std::sort(m_symbols.begin(), m_symbols.end(), [](const GuestSymbol& a, const GuestSymbol& b) {
    return a.guest_address < b.guest_address;
  });
  m_sorted = true;
}

std::optional<GuestSymbol> GuestSymbolRegistry::lookup(std::uint32_t guest_address) const {
  if (m_symbols.empty()) {
    return std::nullopt;
  }
  if (!m_sorted) {
    for (const auto& s : m_symbols) {
      const std::uint64_t end = static_cast<std::uint64_t>(s.guest_address) + s.size;
      if (guest_address >= s.guest_address &&
          (s.size == 0 ? guest_address == s.guest_address : guest_address < end)) {
        return s;
      }
    }
    return std::nullopt;
  }

  auto it = std::upper_bound(m_symbols.begin(), m_symbols.end(), guest_address,
                             [](std::uint32_t addr, const GuestSymbol& sym) {
                               return addr < sym.guest_address;
                             });
  if (it == m_symbols.begin()) {
    return std::nullopt;
  }
  --it;
  const std::uint64_t end = static_cast<std::uint64_t>(it->guest_address) + it->size;
  if (it->size == 0 ? (guest_address == it->guest_address) : (guest_address < end)) {
    return *it;
  }
  return std::nullopt;
}

std::string GuestSymbolRegistry::format_address(std::uint32_t guest_address) const {
  char buf[32]{};
  std::snprintf(buf, sizeof(buf), "0x%08X", guest_address);
  if (const auto sym = lookup(guest_address)) {
    const std::uint32_t offset = guest_address - sym->guest_address;
    if (offset == 0) {
      return std::string(buf) + " (" + sym->module_name + "::" + sym->name + ")";
    }
    char off_buf[32]{};
    std::snprintf(off_buf, sizeof(off_buf), "+0x%X", offset);
    return std::string(buf) + " (" + sym->module_name + "::" + sym->name + off_buf + ")";
  }
  return std::string(buf);
}

} // namespace mpt::diag
