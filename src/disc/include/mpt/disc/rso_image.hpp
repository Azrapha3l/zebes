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

// Relocation entry (12 bytes): r_offset is a module file offset; internal relocations name a
// target section in `symbol`, external ones an import index. `addend` is the section / symbol offset.
struct RsoRelocation {
  std::uint32_t offset = 0;
  std::uint32_t symbol = 0;
  std::uint8_t type = 0;
  std::uint32_t addend = 0;
};

// PowerPC ELF relocation types used by RSO modules.
inline constexpr std::uint8_t kRsoRelAddr32 = 1;
inline constexpr std::uint8_t kRsoRelAddr16Lo = 4;
inline constexpr std::uint8_t kRsoRelAddr16Hi = 5;
inline constexpr std::uint8_t kRsoRelAddr16Ha = 6;
inline constexpr std::uint8_t kRsoRelRel24 = 10;
inline constexpr std::uint8_t kRsoRelRel14 = 11;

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
  const std::vector<RsoRelocation>& internal_relocations() const noexcept { return m_internal_relocs; }
  const std::vector<RsoRelocation>& external_relocations() const noexcept { return m_external_relocs; }
  // Module name stored in the image (name_offset / name_size), e.g. the linker's `.plf` path.
  const std::string& name() const noexcept { return m_name; }

private:
  RsoHeader m_header{};
  std::vector<RsoSectionInfo> m_sections;
  std::vector<RsoSymbol> m_exports;
  std::vector<RsoSymbol> m_imports;
  std::vector<RsoRelocation> m_internal_relocs;
  std::vector<RsoRelocation> m_external_relocs;
  std::string m_name;
};

} // namespace mpt::disc
