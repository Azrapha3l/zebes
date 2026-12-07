#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace mpt::disc {

struct RelSectionInfo {
  std::uint32_t offset = 0; // bit 0 indicates executable (.text)
  std::uint32_t size = 0;

  bool is_executable() const noexcept { return (offset & 1u) != 0u; }
  std::uint32_t file_offset() const noexcept { return offset & ~1u; }
};

struct RelHeader {
  std::uint32_t module_id = 0;
  std::uint32_t next_module = 0;
  std::uint32_t prev_module = 0;
  std::uint32_t section_count = 0;
  std::uint32_t section_info_offset = 0;
  std::uint32_t name_offset = 0;
  std::uint32_t name_size = 0;
  std::uint32_t version = 0;
  std::uint32_t bss_size = 0;
  std::uint32_t rel_offset = 0;
  std::uint32_t imp_offset = 0;
  std::uint32_t imp_size = 0;
  std::uint8_t prolog_section = 0;
  std::uint8_t epilog_section = 0;
  std::uint8_t unresolved_section = 0;
  std::uint8_t bss_section = 0;
  std::uint32_t prolog_offset = 0;
  std::uint32_t epilog_offset = 0;
  std::uint32_t unresolved_offset = 0;
  std::uint32_t align = 0;
  std::uint32_t bss_align = 0;
  std::uint32_t fix_size = 0;
};

class RelImage {
public:
  static constexpr std::size_t kMinHeaderSize = 0x40;

  bool parse(std::span<const std::uint8_t> bytes, std::string* error_out = nullptr);

  const RelHeader& header() const noexcept { return m_header; }
  const std::vector<RelSectionInfo>& sections() const noexcept { return m_sections; }

private:
  RelHeader m_header{};
  std::vector<RelSectionInfo> m_sections;
};

} // namespace mpt::disc
