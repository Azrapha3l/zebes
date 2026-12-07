#pragma once

#include "mpt/memory/guest_memory.hpp"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace mpt::disc {

struct DolSection {
  bool is_text = false;
  std::uint32_t index = 0;
  std::uint32_t file_offset = 0;
  std::uint32_t load_address = 0;
  std::uint32_t size = 0;
};

class DolImage {
public:
  static constexpr std::size_t kHeaderSize = 0x100;
  static constexpr std::size_t kTextCount = 7;
  static constexpr std::size_t kDataCount = 11;

  bool parse(std::span<const std::uint8_t> bytes, std::string* error_out = nullptr);
  bool load_into(mpt::mem::GuestMemory& mem,
                 std::span<const std::uint8_t> dol_bytes,
                 std::string* error_out = nullptr) const;

  const std::vector<DolSection>& sections() const noexcept { return m_sections; }
  std::uint32_t bss_address() const noexcept { return m_bss_address; }
  std::uint32_t bss_size() const noexcept { return m_bss_size; }
  std::uint32_t entry_point() const noexcept { return m_entry_point; }

private:
  std::vector<DolSection> m_sections;
  std::uint32_t m_bss_address = 0;
  std::uint32_t m_bss_size = 0;
  std::uint32_t m_entry_point = 0;
};

} // namespace mpt::disc
