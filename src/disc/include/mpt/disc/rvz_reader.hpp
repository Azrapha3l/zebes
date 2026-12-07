#pragma once

#include "mpt/disc/sha1.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace mpt::disc {

enum class DiscType : std::uint32_t {
  Unknown = 0,
  GameCube = 1,
  Wii = 2,
};

enum class RvzCompression : std::uint32_t {
  None = 0,
  Purge = 1,
  Bzip2 = 2,
  Lzma = 3,
  Lzma2 = 4,
  Zstd = 5,
};

struct RvzPartitionDataEntry {
  std::uint32_t first_sector = 0;
  std::uint32_t sector_count = 0;
  std::uint32_t group_index = 0;
  std::uint32_t group_count = 0;
};

struct RvzPartitionEntry {
  std::array<std::uint8_t, 16> encrypted_title_key{};
  std::array<RvzPartitionDataEntry, 2> data_entries{};
};

struct RvzRawDataEntry {
  std::uint64_t data_offset = 0;
  std::uint64_t data_size = 0;
  std::uint32_t group_index = 0;
  std::uint32_t group_count = 0;
};

struct RvzGroupEntry {
  std::uint64_t data_offset = 0; // stored >> 2 in file
  std::uint32_t data_size = 0;
  std::uint32_t rvz_packed_size = 0;
};

struct RvzMetadata {
  bool is_rvz = false;
  std::uint32_t format_version = 0;
  std::uint32_t compatible_version = 0;
  std::uint64_t iso_size = 0;
  std::uint64_t file_size = 0;
  DiscType disc_type = DiscType::Unknown;
  RvzCompression compression = RvzCompression::None;
  std::int32_t compression_level = 0;
  std::uint32_t chunk_size = 0;

  bool header1_sha1_valid = false;
  bool header2_sha1_valid = false;
  bool partition_table_sha1_valid = false;

  std::array<std::uint8_t, 0x80> disc_header{};
  std::vector<RvzPartitionEntry> partitions;
  std::vector<RvzRawDataEntry> raw_data_entries;
  std::uint32_t group_count = 0;
};

class RvzReader {
public:
  bool open(const std::filesystem::path& path, std::string* error_out = nullptr);
  void close();

  bool is_open() const noexcept { return m_open; }
  const RvzMetadata& metadata() const noexcept { return m_meta; }

  // Reads a single decompressed group chunk (raw data; Zstd & None supported).
  // Note: Wii Partition 1 data blocks remain AES-encrypted unless decrypted by a partition layer.
  bool read_group(std::uint32_t group_index,
                  std::vector<std::uint8_t>& out_data,
                  std::string* error_out = nullptr);

  static const char* compression_name(RvzCompression c) noexcept;

private:
  bool m_open = false;
  std::ifstream m_stream;
  RvzMetadata m_meta{};
  std::vector<RvzGroupEntry> m_groups;
};

} // namespace mpt::disc
