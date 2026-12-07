#include "mpt/disc/wii_fst.hpp"
#include "mpt/memory/endian.hpp"

#include <algorithm>
#include <cctype>

namespace mpt::disc {
namespace {

bool ascii_iequals(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(a[i])) !=
        std::tolower(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

} // namespace

bool WiiFst::load_from_rvz(RvzReader& rvz, std::size_t partition_index, std::string* error_out) {
  std::array<std::uint8_t, 0x440> boot_hdr{};
  if (!rvz.read_partition_data(partition_index, 0, boot_hdr.data(), boot_hdr.size(), error_out)) {
    return false;
  }

  m_main_dol_offset = static_cast<std::uint64_t>(mpt::mem::read_be32(boot_hdr.data() + 0x420)) << 2;
  m_fst_offset = static_cast<std::uint64_t>(mpt::mem::read_be32(boot_hdr.data() + 0x424)) << 2;
  m_fst_size = mpt::mem::read_be32(boot_hdr.data() + 0x428) << 2;

  if (m_fst_size < 12 || m_fst_size > 16u * 1024u * 1024u) {
    if (error_out) {
      *error_out = "Invalid Wii FST size in boot header.";
    }
    return false;
  }

  std::vector<std::uint8_t> fst_bytes(m_fst_size);
  if (!rvz.read_partition_data(partition_index, m_fst_offset, fst_bytes.data(), fst_bytes.size(), error_out)) {
    return false;
  }

  return parse(fst_bytes, m_main_dol_offset, error_out);
}

bool WiiFst::parse(std::span<const std::uint8_t> fst_bytes,
                   std::uint64_t main_dol_offset,
                   std::string* error_out) {
  m_main_dol_offset = main_dol_offset;
  m_entries.clear();

  if (fst_bytes.size() < 12) {
    if (error_out) {
      *error_out = "FST buffer smaller than root node.";
    }
    return false;
  }

  const std::uint32_t total_entries = mpt::mem::read_be32(fst_bytes.data() + 8);
  const std::uint64_t table_bytes = static_cast<std::uint64_t>(total_entries) * 12ULL;
  if (total_entries == 0 || table_bytes > fst_bytes.size()) {
    if (error_out) {
      *error_out = "FST entry count exceeds FST size.";
    }
    return false;
  }

  const std::size_t str_base = static_cast<std::size_t>(table_bytes);
  struct DirFrame {
    std::string name;
    std::uint32_t end_index = 0;
  };
  std::vector<DirFrame> stack;

  m_entries.reserve(total_entries);
  for (std::uint32_t idx = 1; idx < total_entries; ++idx) {
    while (!stack.empty() && stack.back().end_index <= idx) {
      stack.pop_back();
    }

    const std::uint8_t* node = fst_bytes.data() + static_cast<std::size_t>(idx) * 12;
    const std::uint8_t kind = node[0];
    const std::uint32_t name_off =
        (static_cast<std::uint32_t>(node[1]) << 16) |
        (static_cast<std::uint32_t>(node[2]) << 8) |
        static_cast<std::uint32_t>(node[3]);
    const std::uint32_t off_val = mpt::mem::read_be32(node + 4);
    const std::uint32_t len_val = mpt::mem::read_be32(node + 8);

    const std::size_t str_pos = str_base + name_off;
    if (str_pos >= fst_bytes.size()) {
      if (error_out) {
        *error_out = "FST string offset out of bounds.";
      }
      return false;
    }

    std::size_t str_end = str_pos;
    while (str_end < fst_bytes.size() && fst_bytes[str_end] != 0) {
      ++str_end;
    }
    std::string name(reinterpret_cast<const char*>(fst_bytes.data() + str_pos), str_end - str_pos);

    std::string path;
    for (const auto& df : stack) {
      path.push_back('/');
      path.append(df.name);
    }
    path.push_back('/');
    path.append(name);

    WiiFstEntry ent{};
    ent.is_dir = (kind == 1);
    ent.name = name;
    ent.full_path = std::move(path);
    ent.partition_offset = ent.is_dir ? off_val : (static_cast<std::uint64_t>(off_val) << 2);
    ent.size = len_val;

    if (ent.is_dir) {
      stack.push_back(DirFrame{std::move(name), len_val});
    }
    m_entries.push_back(std::move(ent));
  }

  return true;
}

std::optional<WiiFstEntry> WiiFst::find(std::string_view path) const {
  std::string normalized(path);
  if (!normalized.empty() && normalized.front() != '/') {
    normalized.insert(normalized.begin(), '/');
  }
  for (const auto& e : m_entries) {
    if (ascii_iequals(e.full_path, normalized)) {
      return e;
    }
  }
  return std::nullopt;
}

bool WiiFst::extract_file(RvzReader& rvz,
                          std::size_t partition_index,
                          const WiiFstEntry& entry,
                          std::vector<std::uint8_t>& out_bytes,
                          std::string* error_out) const {
  if (entry.is_dir) {
    if (error_out) {
      *error_out = "Cannot extract a directory entry.";
    }
    return false;
  }
  out_bytes.resize(entry.size);
  if (entry.size == 0) {
    return true;
  }
  return rvz.read_partition_data(partition_index, entry.partition_offset,
                                 out_bytes.data(), out_bytes.size(), error_out);
}

} // namespace mpt::disc
