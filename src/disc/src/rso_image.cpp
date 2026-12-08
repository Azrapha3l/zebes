#include "mpt/disc/rso_image.hpp"
#include "mpt/memory/endian.hpp"

namespace mpt::disc {
namespace {

std::string read_cstr(std::span<const std::uint8_t> bytes, std::uint32_t offset) {
  if (offset >= bytes.size()) {
    return {};
  }
  std::size_t end = offset;
  while (end < bytes.size() && bytes[end] != 0) {
    ++end;
  }
  return std::string(reinterpret_cast<const char*>(bytes.data() + offset), end - offset);
}

} // namespace

bool RsoImage::parse(std::span<const std::uint8_t> bytes, std::string* error_out) {
  m_header = RsoHeader{};
  m_sections.clear();
  m_exports.clear();
  m_imports.clear();
  m_internal_relocs.clear();
  m_external_relocs.clear();
  m_name.clear();

  if (bytes.size() < kHeaderSize) {
    if (error_out) {
      *error_out = "RSO image smaller than 0x58-byte header.";
    }
    return false;
  }

  m_header.next_module = mpt::mem::read_be32(bytes.data() + 0x00);
  m_header.prev_module = mpt::mem::read_be32(bytes.data() + 0x04);
  m_header.section_count = mpt::mem::read_be32(bytes.data() + 0x08);
  m_header.section_info_offset = mpt::mem::read_be32(bytes.data() + 0x0C);
  m_header.name_offset = mpt::mem::read_be32(bytes.data() + 0x10);
  m_header.name_size = mpt::mem::read_be32(bytes.data() + 0x14);
  m_header.version = mpt::mem::read_be32(bytes.data() + 0x18);
  m_header.bss_size = mpt::mem::read_be32(bytes.data() + 0x1C);
  m_header.prolog_section = bytes[0x20];
  m_header.epilog_section = bytes[0x21];
  m_header.unresolved_section = bytes[0x22];
  m_header.bss_section = bytes[0x23];
  m_header.prolog_offset = mpt::mem::read_be32(bytes.data() + 0x24);
  m_header.epilog_offset = mpt::mem::read_be32(bytes.data() + 0x28);
  m_header.unresolved_offset = mpt::mem::read_be32(bytes.data() + 0x2C);
  m_header.internal_rel_offset = mpt::mem::read_be32(bytes.data() + 0x30);
  m_header.internal_rel_size = mpt::mem::read_be32(bytes.data() + 0x34);
  m_header.external_rel_offset = mpt::mem::read_be32(bytes.data() + 0x38);
  m_header.external_rel_size = mpt::mem::read_be32(bytes.data() + 0x3C);
  m_header.export_header_offset = mpt::mem::read_be32(bytes.data() + 0x40);
  m_header.export_header_size = mpt::mem::read_be32(bytes.data() + 0x44);
  m_header.export_names_offset = mpt::mem::read_be32(bytes.data() + 0x48);
  m_header.import_header_offset = mpt::mem::read_be32(bytes.data() + 0x4C);
  m_header.import_header_size = mpt::mem::read_be32(bytes.data() + 0x50);
  m_header.import_names_offset = mpt::mem::read_be32(bytes.data() + 0x54);

  const std::uint64_t sec_end =
      static_cast<std::uint64_t>(m_header.section_info_offset) +
      static_cast<std::uint64_t>(m_header.section_count) * 8ULL;
  if (m_header.section_count == 0 || sec_end > bytes.size()) {
    if (error_out) {
      *error_out = "RSO section info table invalid or out of bounds.";
    }
    return false;
  }

  m_sections.reserve(m_header.section_count);
  for (std::uint32_t i = 0; i < m_header.section_count; ++i) {
    const std::size_t off = static_cast<std::size_t>(m_header.section_info_offset) + i * 8;
    RsoSectionInfo s{};
    s.file_offset = mpt::mem::read_be32(bytes.data() + off);
    s.size = mpt::mem::read_be32(bytes.data() + off + 4);
    m_sections.push_back(s);
  }

  // Export table: 16 bytes per symbol (name_off, value_off, section_idx, elf_hash)
  if (m_header.export_header_size > 0 &&
      static_cast<std::uint64_t>(m_header.export_header_offset) + m_header.export_header_size <= bytes.size()) {
    const std::uint32_t count = m_header.export_header_size / 16u;
    m_exports.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::size_t off = static_cast<std::size_t>(m_header.export_header_offset) + i * 16;
      const std::uint32_t name_rel = mpt::mem::read_be32(bytes.data() + off);
      RsoSymbol sym{};
      sym.name = read_cstr(bytes, m_header.export_names_offset + name_rel);
      sym.offset = mpt::mem::read_be32(bytes.data() + off + 4);
      sym.section_index = mpt::mem::read_be32(bytes.data() + off + 8);
      sym.hash = mpt::mem::read_be32(bytes.data() + off + 12);
      m_exports.push_back(std::move(sym));
    }
  }

  // Import table: 12 bytes per symbol (name_off, value_off, reloc_off)
  if (m_header.import_header_size > 0 &&
      static_cast<std::uint64_t>(m_header.import_header_offset) + m_header.import_header_size <= bytes.size()) {
    const std::uint32_t count = m_header.import_header_size / 12u;
    m_imports.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::size_t off = static_cast<std::size_t>(m_header.import_header_offset) + i * 12;
      const std::uint32_t name_rel = mpt::mem::read_be32(bytes.data() + off);
      RsoSymbol sym{};
      sym.name = read_cstr(bytes, m_header.import_names_offset + name_rel);
      sym.offset = mpt::mem::read_be32(bytes.data() + off + 4);
      sym.section_index = mpt::mem::read_be32(bytes.data() + off + 8);
      m_imports.push_back(std::move(sym));
    }
  }

  auto read_relocs = [&](std::uint32_t offset, std::uint32_t size, std::vector<RsoRelocation>& out) {
    if (size == 0 || static_cast<std::uint64_t>(offset) + size > bytes.size()) {
      return;
    }
    const std::uint32_t count = size / 12u;
    out.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
      const std::size_t off = static_cast<std::size_t>(offset) + i * 12u;
      const std::uint32_t info = mpt::mem::read_be32(bytes.data() + off + 4);
      RsoRelocation r{};
      r.offset = mpt::mem::read_be32(bytes.data() + off);
      r.symbol = info >> 8;
      r.type = static_cast<std::uint8_t>(info & 0xFFu);
      r.addend = mpt::mem::read_be32(bytes.data() + off + 8);
      out.push_back(r);
    }
  };
  read_relocs(m_header.internal_rel_offset, m_header.internal_rel_size, m_internal_relocs);
  read_relocs(m_header.external_rel_offset, m_header.external_rel_size, m_external_relocs);

  if (m_header.name_size > 0 &&
      static_cast<std::uint64_t>(m_header.name_offset) + m_header.name_size <= bytes.size()) {
    m_name.assign(reinterpret_cast<const char*>(bytes.data() + m_header.name_offset), m_header.name_size);
    while (!m_name.empty() && m_name.back() == '\0') {
      m_name.pop_back();
    }
  }

  return true;
}

} // namespace mpt::disc
