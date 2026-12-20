#pragma once

#include "mpt/disc/disc_image.hpp"
#include "mpt/disc/sha1.hpp"

#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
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
  std::uint32_t data_size = 0;   // lower 31 bits
  bool is_compressed = false;    // bit 31 in RVZ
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

class RvzReader final : public DiscImage {
public:
  static constexpr std::uint64_t kWiiSectorDataSize = 0x7C00ULL;
  static constexpr std::uint64_t kWiiSectorTotalSize = 0x8000ULL;

  bool open(const std::filesystem::path& path, std::string* error_out = nullptr);
  void close();

  bool is_open() const noexcept { return m_open; }
  const RvzMetadata& metadata() const noexcept { return m_meta; }

  DiscContainer container() const noexcept override { return m_meta.is_rvz ? DiscContainer::Rvz : DiscContainer::Wia; }
  const std::array<std::uint8_t, 0x80>& disc_header() const noexcept override { return m_meta.disc_header; }
  std::size_t partition_count() const noexcept override { return m_meta.partitions.size(); }

  // Reads a single raw group chunk (without stripping partition exception lists).
  bool read_group(std::uint32_t group_index,
                  std::vector<std::uint8_t>& out_data,
                  std::string* error_out = nullptr);

  // Reads decrypted, hash-stripped Wii partition data starting at partition-relative `offset`
  // (0 = boot.bin inside partition data area). Uses an internal chunk cache.
  bool read_partition_data(std::size_t partition_index,
                           std::uint64_t offset,
                           void* dst,
                           std::size_t size,
                           std::string* error_out = nullptr) override;

  std::uint64_t partition_data_size(std::size_t partition_index) const noexcept override;

  static const char* compression_name(RvzCompression c) noexcept;

private:
  bool read_partition_group_cached(std::size_t partition_index,
                                   std::uint32_t group_index,
                                   std::uint64_t group_data_offset,
                                   std::uint32_t expected_data_bytes,
                                   const std::vector<std::uint8_t>*& out_ptr,
                                   std::string* error_out);

  bool read_table(std::uint64_t offset, std::uint32_t stored_size, std::size_t plain_size,
                  std::vector<std::uint8_t>& out, const char* what, std::string* error_out);
  bool decompress_group_payload(const RvzGroupEntry& grp,
                                std::uint32_t fallback_output_size,
                                std::vector<std::uint8_t>& out_data,
                                std::string* error_out);

  static bool decode_rvz_pack(const std::vector<std::uint8_t>& packed,
                              std::uint64_t data_offset,
                              std::uint32_t expected_output_size,
                              std::vector<std::uint8_t>& out_data,
                              std::string* error_out);

  static constexpr std::size_t kCacheMaxGroups = 32;

  bool m_open = false;
  std::ifstream m_stream;
  RvzMetadata m_meta{};
  std::vector<RvzGroupEntry> m_groups;
  std::unordered_map<std::uint32_t, std::vector<std::uint8_t>> m_part_cache;
  std::deque<std::uint32_t> m_part_cache_order;
};

} // namespace mpt::disc
