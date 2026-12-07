#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace mpt::disc {

struct RsoSectionInfo {
  std::uint32_t file_offset = 0;
  std::uint32_t size = 0;
};

struct RsoSymbol {
  std::string name;
  std::uint32_t offset = 0;
  std::uint32_t section_index = 0;
  std::uint32_t hash = 0;
};

struct RsoHeader {
  std::uint32_t next_module = 0;
  std::uint32_t prev_module = 0;
  std::uint32_t section_count = 0;
  std::uint32_t section_info_offset = 0;
  std::uint32_t name_offset = 0;
  std::uint32_t name_size = 0;
  std::uint32_t version = 0;
  std::uint32_t bss_size = 0;
  std::uint8_t prolog_section = 0;
  std::uint8_t epilog_section = 0;
  std::uint8_t unresolved_section = 0;
  std::uint8_t bss_section = 0;
  std::uint32_t prolog_offset = 0;
  std::uint32_t epilog_offset = 0;
  std::uint32_t unresolved_offset = 0;
  std::uint32_t internal_rel_offset = 0;
  std::uint32_t internal_rel_size = 0;
  std::uint32_t external_rel_offset = 0;
  std::uint32_t external_rel_size = 0;
  std::uint32_t export_header_offset = 0;
  std::uint32_t export_header_size = 0;
  std::uint32_t export_names_offset = 0;
  std::uint32_t import_header_offset = 0;
  std::uint32_t import_header_size = 0;
  std::uint32_t import_names_offset = 0;
};

class RsoImage {
public:
  static constexpr std::size_t kHeaderSize = 0x58;

  bool parse(std::span<const std::uint8_t> bytes, std::string* error_out = nullptr);

  const RsoHeader& header() const noexcept { return m_header; }
  const std::vector<RsoSectionInfo>& sections() const noexcept { return m_sections; }
  const std::vector<RsoSymbol>& exports() const noexcept { return m_exports; }
  const std::vector<RsoSymbol>& imports() const noexcept { return m_imports; }

private:
  RsoHeader m_header{};
  std::vector<RsoSectionInfo> m_sections;
  std::vector<RsoSymbol> m_exports;
  std::vector<RsoSymbol> m_imports;
};

} // namespace mpt::disc
