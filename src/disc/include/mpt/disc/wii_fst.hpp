#pragma once

#include "mpt/disc/rvz_reader.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace mpt::disc {

struct WiiFstEntry {
  bool is_dir = false;
  std::string name;
  std::string full_path;
  std::uint64_t partition_offset = 0; // Wii byte offset (already << 2)
  std::uint32_t size = 0;             // file byte length (or end index if dir)
};

class WiiFst {
public:
  bool load_from_rvz(RvzReader& rvz, std::size_t partition_index, std::string* error_out = nullptr);
  bool parse(std::span<const std::uint8_t> fst_bytes,
             std::uint64_t main_dol_offset,
             std::string* error_out = nullptr);

  std::uint64_t main_dol_offset() const noexcept { return m_main_dol_offset; }
  std::uint64_t fst_offset() const noexcept { return m_fst_offset; }
  std::uint32_t fst_size() const noexcept { return m_fst_size; }

  const std::vector<WiiFstEntry>& entries() const noexcept { return m_entries; }
  std::optional<WiiFstEntry> find(std::string_view path) const;

  bool extract_file(RvzReader& rvz,
                    std::size_t partition_index,
                    const WiiFstEntry& entry,
                    std::vector<std::uint8_t>& out_bytes,
                    std::string* error_out = nullptr) const;

private:
  std::uint64_t m_main_dol_offset = 0;
  std::uint64_t m_fst_offset = 0;
  std::uint32_t m_fst_size = 0;
  std::vector<WiiFstEntry> m_entries;
};

} // namespace mpt::disc
