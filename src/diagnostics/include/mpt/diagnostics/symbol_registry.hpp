#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mpt::diag {

struct GuestSymbol {
  std::uint32_t guest_address = 0;
  std::uint32_t size = 0;
  std::string module_name;
  std::string name;
};

class GuestSymbolRegistry {
public:
  void clear();
  void add(GuestSymbol symbol);
  void sort_and_index();

  std::optional<GuestSymbol> lookup(std::uint32_t guest_address) const;
  std::string format_address(std::uint32_t guest_address) const;
  std::size_t size() const noexcept { return m_symbols.size(); }

private:
  std::vector<GuestSymbol> m_symbols;
  bool m_sorted = true;
};

} // namespace mpt::diag
