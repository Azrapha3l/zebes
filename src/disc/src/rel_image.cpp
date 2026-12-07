#include "mpt/disc/rel_image.hpp"
#include "mpt/memory/endian.hpp"

namespace mpt::disc {

bool RelImage::parse(std::span<const std::uint8_t> bytes, std::string* error_out) {
  m_header = RelHeader{};
  m_sections.clear();

  if (bytes.size() < kMinHeaderSize) {
    if (error_out) {
      *error_out = "REL image smaller than minimum 64-byte header.";
    }
    return false;
  }

  m_header.module_id = mpt::mem::read_be32(bytes.data() + 0x00);
  m_header.next_module = mpt::mem::read_be32(bytes.data() + 0x04);
  m_header.prev_module = mpt::mem::read_be32(bytes.data() + 0x08);
  m_header.section_count = mpt::mem::read_be32(bytes.data() + 0x0C);
  m_header.section_info_offset = mpt::mem::read_be32(bytes.data() + 0x10);
  m_header.name_offset = mpt::mem::read_be32(bytes.data() + 0x14);
  m_header.name_size = mpt::mem::read_be32(bytes.data() + 0x18);
  m_header.version = mpt::mem::read_be32(bytes.data() + 0x1C);
  m_header.bss_size = mpt::mem::read_be32(bytes.data() + 0x20);
  m_header.rel_offset = mpt::mem::read_be32(bytes.data() + 0x24);
  m_header.imp_offset = mpt::mem::read_be32(bytes.data() + 0x28);
  m_header.imp_size = mpt::mem::read_be32(bytes.data() + 0x2C);
  m_header.prolog_section = bytes[0x30];
  m_header.epilog_section = bytes[0x31];
  m_header.unresolved_section = bytes[0x32];
  m_header.bss_section = bytes[0x33];
  m_header.prolog_offset = mpt::mem::read_be32(bytes.data() + 0x34);
  m_header.epilog_offset = mpt::mem::read_be32(bytes.data() + 0x38);
  m_header.unresolved_offset = mpt::mem::read_be32(bytes.data() + 0x3C);

  if (m_header.version >= 2 && bytes.size() >= 0x48) {
    m_header.align = mpt::mem::read_be32(bytes.data() + 0x40);
    m_header.bss_align = mpt::mem::read_be32(bytes.data() + 0x44);
  }
  if (m_header.version >= 3 && bytes.size() >= 0x4C) {
    m_header.fix_size = mpt::mem::read_be32(bytes.data() + 0x48);
  }

  const std::uint64_t sec_end =
      static_cast<std::uint64_t>(m_header.section_info_offset) +
      static_cast<std::uint64_t>(m_header.section_count) * 8ULL;
  if (m_header.section_count == 0 || sec_end > bytes.size()) {
    if (error_out) {
      *error_out = "REL section info table invalid or out of bounds.";
    }
    return false;
  }

  m_sections.reserve(m_header.section_count);
  for (std::uint32_t i = 0; i < m_header.section_count; ++i) {
    const std::size_t off = static_cast<std::size_t>(m_header.section_info_offset) + i * 8;
    RelSectionInfo sec{};
    sec.offset = mpt::mem::read_be32(bytes.data() + off);
    sec.size = mpt::mem::read_be32(bytes.data() + off + 4);
    m_sections.push_back(sec);
  }
  return true;
}

} // namespace mpt::disc
