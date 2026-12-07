#include "mpt/disc/dol_image.hpp"
#include "mpt/memory/endian.hpp"

namespace mpt::disc {

bool DolImage::parse(std::span<const std::uint8_t> bytes, std::string* error_out) {
  m_sections.clear();
  m_bss_address = 0;
  m_bss_size = 0;
  m_entry_point = 0;

  if (bytes.size() < kHeaderSize) {
    if (error_out) {
      *error_out = "DOL image smaller than 256-byte header.";
    }
    return false;
  }

  auto parse_section = [&](bool is_text, std::uint32_t idx, std::size_t slot) -> bool {
    const std::uint32_t offset = mpt::mem::read_be32(bytes.data() + slot * 4);
    const std::uint32_t addr = mpt::mem::read_be32(bytes.data() + 0x48 + slot * 4);
    const std::uint32_t size = mpt::mem::read_be32(bytes.data() + 0x90 + slot * 4);
    if (size == 0) {
      return true;
    }
    const std::uint64_t end = static_cast<std::uint64_t>(offset) + size;
    if (offset < kHeaderSize || end > bytes.size()) {
      if (error_out) {
        *error_out = "DOL section extends outside file bounds.";
      }
      return false;
    }
    m_sections.push_back(DolSection{is_text, idx, offset, addr, size});
    return true;
  };

  for (std::uint32_t i = 0; i < kTextCount; ++i) {
    if (!parse_section(true, i, i)) {
      return false;
    }
  }
  for (std::uint32_t i = 0; i < kDataCount; ++i) {
    if (!parse_section(false, i, kTextCount + i)) {
      return false;
    }
  }

  m_bss_address = mpt::mem::read_be32(bytes.data() + 0xD8);
  m_bss_size = mpt::mem::read_be32(bytes.data() + 0xDC);
  m_entry_point = mpt::mem::read_be32(bytes.data() + 0xE0);

  if (m_sections.empty() || m_entry_point == 0) {
    if (error_out) {
      *error_out = "DOL image has no sections or invalid entry point.";
    }
    return false;
  }
  return true;
}

bool DolImage::load_into(mpt::mem::GuestMemory& mem,
                         std::span<const std::uint8_t> dol_bytes,
                         std::string* error_out) const {
  // Zero BSS before loading sections: Metrowerks/Wii DOLs often pack .bss,
  // .sdata, .sbss, .sdata2, and .sbss2 inside a single contiguous BSS span.
  if (m_bss_size > 0) {
    std::vector<std::uint8_t> zeros(m_bss_size, 0);
    if (!mem.write_bytes(m_bss_address, zeros.data(), zeros.size())) {
      if (error_out) {
        *error_out = "DOL BSS region outside guest RAM.";
      }
      return false;
    }
  }
  for (const auto& sec : m_sections) {
    const std::uint64_t end = static_cast<std::uint64_t>(sec.file_offset) + sec.size;
    if (end > dol_bytes.size()) {
      if (error_out) {
        *error_out = "DOL bytes span too small for parsed section.";
      }
      return false;
    }
    if (!mem.write_bytes(sec.load_address, dol_bytes.data() + sec.file_offset, sec.size)) {
      if (error_out) {
        *error_out = "DOL section target address outside guest RAM.";
      }
      return false;
    }
  }
  return true;
}

} // namespace mpt::disc
