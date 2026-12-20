#include "mpt/disc/rvz_reader.hpp"
#include "mpt/disc/lfg.hpp"
#include "mpt/memory/endian.hpp"

#include <zstd.h>
#include <algorithm>
#include <cstring>

namespace mpt::disc {
namespace {

constexpr std::uint32_t kWiaMagic = 0x57494101u; // "WIA\x1"
constexpr std::uint32_t kRvzMagic = 0x52565A01u; // "RVZ\x1"
constexpr std::size_t kHeader1Size = 0x48;
constexpr std::size_t kHeader2MinSize = 0xD5;
constexpr std::size_t kHeader2FullSize = 0xDC;
constexpr std::size_t kPartitionEntrySize = 0x30;
constexpr std::size_t kRawDataEntrySize = 0x18;

} // namespace

const char* RvzReader::compression_name(RvzCompression c) noexcept {
  switch (c) {
  case RvzCompression::None: return "None";
  case RvzCompression::Purge: return "Purge";
  case RvzCompression::Bzip2: return "Bzip2";
  case RvzCompression::Lzma: return "LZMA";
  case RvzCompression::Lzma2: return "LZMA2";
  case RvzCompression::Zstd: return "Zstandard";
  default: return "Unknown";
  }
}

void RvzReader::close() {
  m_stream.close();
  m_open = false;
  m_meta = RvzMetadata{};
  m_groups.clear();
  m_part_cache.clear();
  m_part_cache_order.clear();
}

bool RvzReader::open(const std::filesystem::path& path, std::string* error_out) {
  close();

  std::error_code ec;
  const auto actual_size = std::filesystem::file_size(path, ec);
  if (ec) {
    if (error_out) {
      *error_out = "Unable to stat image file: " + ec.message();
    }
    return false;
  }
  if (actual_size < kHeader1Size + kHeader2MinSize) {
    if (error_out) {
      *error_out = "File is smaller than minimum WIA/RVZ header size.";
    }
    return false;
  }

  m_stream.open(path, std::ios::binary);
  if (!m_stream.is_open()) {
    if (error_out) {
      *error_out = "Failed to open image file for reading.";
    }
    return false;
  }

  std::array<std::uint8_t, kHeader1Size> h1{};
  m_stream.read(reinterpret_cast<char*>(h1.data()), static_cast<std::streamsize>(h1.size()));
  if (!m_stream) {
    if (error_out) {
      *error_out = "Failed to read WIA/RVZ Header1.";
    }
    close();
    return false;
  }

  const std::uint32_t magic = mpt::mem::read_be32(h1.data() + 0x00);
  if (magic != kRvzMagic && magic != kWiaMagic) {
    if (error_out) {
      *error_out = "Invalid WIA/RVZ magic header.";
    }
    close();
    return false;
  }

  m_meta.is_rvz = (magic == kRvzMagic);
  m_meta.format_version = mpt::mem::read_be32(h1.data() + 0x04);
  m_meta.compatible_version = mpt::mem::read_be32(h1.data() + 0x08);
  const std::uint32_t h2_size = mpt::mem::read_be32(h1.data() + 0x0C);

  Sha1Digest h2_expected{};
  std::memcpy(h2_expected.data(), h1.data() + 0x10, 20);
  m_meta.iso_size = mpt::mem::read_be64(h1.data() + 0x24);
  m_meta.file_size = mpt::mem::read_be64(h1.data() + 0x2C);

  Sha1Digest h1_expected{};
  std::memcpy(h1_expected.data(), h1.data() + 0x34, 20);
  const auto h1_actual = compute_sha1(std::span<const std::uint8_t>(h1.data(), 0x34));
  m_meta.header1_sha1_valid = (h1_actual == h1_expected);
  if (!m_meta.header1_sha1_valid) {
    if (error_out) {
      *error_out = "Header1 SHA-1 mismatch (corrupt RVZ/WIA header).";
    }
    close();
    return false;
  }

  if (m_meta.file_size != actual_size) {
    if (error_out) {
      *error_out = "RVZ/WIA file size mismatch (truncated or modified file).";
    }
    close();
    return false;
  }

  if (h2_size < kHeader2MinSize || h2_size > 4096 || kHeader1Size + h2_size > actual_size) {
    if (error_out) {
      *error_out = "Invalid Header2 size.";
    }
    close();
    return false;
  }

  std::vector<std::uint8_t> h2(h2_size);
  m_stream.read(reinterpret_cast<char*>(h2.data()), static_cast<std::streamsize>(h2.size()));
  if (!m_stream) {
    if (error_out) {
      *error_out = "Failed to read Header2.";
    }
    close();
    return false;
  }

  m_meta.header2_sha1_valid = (compute_sha1(h2) == h2_expected);
  if (!m_meta.header2_sha1_valid) {
    if (error_out) {
      *error_out = "Header2 SHA-1 mismatch (corrupt RVZ/WIA header).";
    }
    close();
    return false;
  }

  std::array<std::uint8_t, kHeader2FullSize> h2_buf{};
  std::memcpy(h2_buf.data(), h2.data(), std::min<std::size_t>(h2.size(), h2_buf.size()));

  m_meta.disc_type = static_cast<DiscType>(mpt::mem::read_be32(h2_buf.data() + 0x00));
  m_meta.compression = static_cast<RvzCompression>(mpt::mem::read_be32(h2_buf.data() + 0x04));
  m_meta.compression_level = static_cast<std::int32_t>(mpt::mem::read_be32(h2_buf.data() + 0x08));
  m_meta.chunk_size = mpt::mem::read_be32(h2_buf.data() + 0x0C);
  std::memcpy(m_meta.disc_header.data(), h2_buf.data() + 0x10, 0x80);

  const std::uint32_t num_part = mpt::mem::read_be32(h2_buf.data() + 0x90);
  const std::uint32_t part_ent_size = mpt::mem::read_be32(h2_buf.data() + 0x94);
  const std::uint64_t part_off = mpt::mem::read_be64(h2_buf.data() + 0x98);
  Sha1Digest part_expected{};
  std::memcpy(part_expected.data(), h2_buf.data() + 0xA0, 20);

  const std::uint32_t num_raw = mpt::mem::read_be32(h2_buf.data() + 0xB4);
  const std::uint64_t raw_off = mpt::mem::read_be64(h2_buf.data() + 0xB8);
  const std::uint32_t raw_size = mpt::mem::read_be32(h2_buf.data() + 0xC0);

  const std::uint32_t num_grp = mpt::mem::read_be32(h2_buf.data() + 0xC4);
  const std::uint64_t grp_off = mpt::mem::read_be64(h2_buf.data() + 0xC8);
  const std::uint32_t grp_size = mpt::mem::read_be32(h2_buf.data() + 0xD0);

  if (num_part > 0) {
    if (part_ent_size != kPartitionEntrySize ||
        part_off + static_cast<std::uint64_t>(num_part) * part_ent_size > actual_size) {
      if (error_out) {
        *error_out = "Invalid partition table dimensions.";
      }
      close();
      return false;
    }
    std::vector<std::uint8_t> part_bytes(static_cast<std::size_t>(num_part) * part_ent_size);
    m_stream.seekg(static_cast<std::streamoff>(part_off));
    m_stream.read(reinterpret_cast<char*>(part_bytes.data()), static_cast<std::streamsize>(part_bytes.size()));
    if (!m_stream) {
      if (error_out) {
        *error_out = "Failed to read partition table.";
      }
      close();
      return false;
    }
    m_meta.partition_table_sha1_valid = (compute_sha1(part_bytes) == part_expected);
    if (!m_meta.partition_table_sha1_valid) {
      if (error_out) {
        *error_out = "Partition table SHA-1 mismatch.";
      }
      close();
      return false;
    }

    m_meta.partitions.reserve(num_part);
    for (std::uint32_t i = 0; i < num_part; ++i) {
      const std::uint8_t* p = part_bytes.data() + static_cast<std::size_t>(i) * part_ent_size;
      RvzPartitionEntry ent{};
      std::memcpy(ent.encrypted_title_key.data(), p, 16);
      for (int d = 0; d < 2; ++d) {
        const std::uint8_t* dp = p + 16 + d * 16;
        ent.data_entries[d].first_sector = mpt::mem::read_be32(dp + 0x00);
        ent.data_entries[d].sector_count = mpt::mem::read_be32(dp + 0x04);
        ent.data_entries[d].group_index = mpt::mem::read_be32(dp + 0x08);
        ent.data_entries[d].group_count = mpt::mem::read_be32(dp + 0x0C);
      }
      m_meta.partitions.push_back(ent);
    }
  } else {
    m_meta.partition_table_sha1_valid = true;
  }

  if (num_raw > 0) {
    if (raw_size == 0 || raw_off + raw_size > actual_size) {
      if (error_out) {
        *error_out = "Invalid raw data table dimensions.";
      }
      close();
      return false;
    }
    std::vector<std::uint8_t> raw_bytes;
    if (!read_table(raw_off, raw_size, static_cast<std::size_t>(num_raw) * kRawDataEntrySize, raw_bytes,
                    "raw data table", error_out)) {
      close();
      return false;
    }
    m_meta.raw_data_entries.reserve(num_raw);
    for (std::uint32_t i = 0; i < num_raw; ++i) {
      const std::uint8_t* r = raw_bytes.data() + static_cast<std::size_t>(i) * kRawDataEntrySize;
      RvzRawDataEntry ent{};
      ent.data_offset = mpt::mem::read_be64(r + 0x00);
      ent.data_size = mpt::mem::read_be64(r + 0x08);
      ent.group_index = mpt::mem::read_be32(r + 0x10);
      ent.group_count = mpt::mem::read_be32(r + 0x14);
      m_meta.raw_data_entries.push_back(ent);
    }
  }

  const std::size_t group_entry_size = m_meta.is_rvz ? 12u : 8u;
  if (num_grp > 0) {
    if (grp_size == 0 || grp_off + grp_size > actual_size) {
      if (error_out) {
        *error_out = "Invalid group table dimensions.";
      }
      close();
      return false;
    }
    std::vector<std::uint8_t> grp_bytes;
    if (!read_table(grp_off, grp_size, static_cast<std::size_t>(num_grp) * group_entry_size, grp_bytes,
                    "group table", error_out)) {
      close();
      return false;
    }
    m_groups.reserve(num_grp);
    for (std::uint32_t i = 0; i < num_grp; ++i) {
      const std::uint8_t* g = grp_bytes.data() + static_cast<std::size_t>(i) * group_entry_size;
      RvzGroupEntry ent{};
      ent.data_offset = static_cast<std::uint64_t>(mpt::mem::read_be32(g + 0x00)) << 2;
      const std::uint32_t raw_sz = mpt::mem::read_be32(g + 0x04);
      if (m_meta.is_rvz) {
        ent.is_compressed = (raw_sz & 0x80000000u) != 0;
        ent.data_size = raw_sz & 0x7FFFFFFFu;
        ent.rvz_packed_size = mpt::mem::read_be32(g + 0x08);
      } else {
        ent.is_compressed = (m_meta.compression != RvzCompression::None);
        ent.data_size = raw_sz;
      }
      m_groups.push_back(ent);
    }
  }
  m_meta.group_count = num_grp;
  m_open = true;
  return true;
}

// WIA/RVZ store the raw data and group tables compressed with the file's method (Dolphin's
// WIAFileReader::ReadCompressedData); a file without compression stores them as they are.
bool RvzReader::read_table(std::uint64_t offset, std::uint32_t stored_size, std::size_t plain_size,
                           std::vector<std::uint8_t>& out, const char* what, std::string* error_out) {
  std::vector<std::uint8_t> stored(stored_size);
  m_stream.seekg(static_cast<std::streamoff>(offset));
  m_stream.read(reinterpret_cast<char*>(stored.data()), static_cast<std::streamsize>(stored.size()));
  if (!m_stream) {
    if (error_out) {
      *error_out = std::string("Failed to read ") + what + ".";
    }
    return false;
  }
  if (m_meta.compression == RvzCompression::None) {
    out = std::move(stored);
  } else if (m_meta.compression == RvzCompression::Zstd) {
    out.resize(plain_size);
    const std::size_t res = ZSTD_decompress(out.data(), out.size(), stored.data(), stored.size());
    if (ZSTD_isError(res)) {
      if (error_out) {
        *error_out = std::string("Zstd decompression of the ") + what + " failed: " + ZSTD_getErrorName(res);
      }
      return false;
    }
    out.resize(res);
  } else {
    if (error_out) {
      *error_out = std::string("Unsupported RVZ/WIA compression method: ") + compression_name(m_meta.compression) +
                   ". Convert the image to ISO, or to RVZ with Zstandard, in Dolphin.";
    }
    return false;
  }
  if (out.size() < plain_size) {
    if (error_out) {
      *error_out = std::string("Invalid ") + what + " dimensions.";
    }
    return false;
  }
  return true;
}

bool RvzReader::decompress_group_payload(const RvzGroupEntry& grp,
                                         std::uint32_t fallback_output_size,
                                         std::vector<std::uint8_t>& out_data,
                                         std::string* error_out) {
  if (grp.data_size == 0) {
    out_data.assign(fallback_output_size, 0);
    return true;
  }
  if (grp.data_offset + grp.data_size > m_meta.file_size) {
    if (error_out) {
      *error_out = "Group entry extends past end of file.";
    }
    return false;
  }

  std::vector<std::uint8_t> raw(grp.data_size);
  m_stream.seekg(static_cast<std::streamoff>(grp.data_offset));
  m_stream.read(reinterpret_cast<char*>(raw.data()), static_cast<std::streamsize>(raw.size()));
  if (!m_stream) {
    if (error_out) {
      *error_out = "Failed to read group payload.";
    }
    return false;
  }

  if (!grp.is_compressed || m_meta.compression == RvzCompression::None) {
    out_data = std::move(raw);
    return true;
  }

  if (m_meta.compression == RvzCompression::Zstd) {
    const unsigned long long content_size = ZSTD_getFrameContentSize(raw.data(), raw.size());
    const std::size_t target_size =
        (content_size != ZSTD_CONTENTSIZE_UNKNOWN && content_size != ZSTD_CONTENTSIZE_ERROR)
            ? static_cast<std::size_t>(content_size)
            : static_cast<std::size_t>(fallback_output_size) + 65536u;
    out_data.resize(target_size);
    const std::size_t res = ZSTD_decompress(out_data.data(), out_data.size(),
                                            raw.data(), raw.size());
    if (ZSTD_isError(res)) {
      if (error_out) {
        *error_out = std::string("Zstd decompression failed: ") + ZSTD_getErrorName(res);
      }
      return false;
    }
    out_data.resize(res);
    return true;
  }

  if (error_out) {
    *error_out = std::string("Unsupported RVZ/WIA compression method: ") +
                 compression_name(m_meta.compression);
  }
  return false;
}

bool RvzReader::read_group(std::uint32_t group_index,
                           std::vector<std::uint8_t>& out_data,
                           std::string* error_out) {
  if (!m_open || group_index >= m_groups.size()) {
    if (error_out) {
      *error_out = "Group index out of range or reader not open.";
    }
    return false;
  }
  return decompress_group_payload(m_groups[group_index], m_meta.chunk_size, out_data, error_out);
}

bool RvzReader::decode_rvz_pack(const std::vector<std::uint8_t>& packed,
                                std::uint64_t data_offset,
                                std::uint32_t expected_output_size,
                                std::vector<std::uint8_t>& out_data,
                                std::string* error_out) {
  out_data.clear();
  out_data.reserve(expected_output_size);

  std::size_t pos = 0;
  std::uint64_t cur_offset = data_offset;
  while (pos < packed.size()) {
    if (pos + 4 > packed.size()) {
      if (error_out) {
        *error_out = "Truncated RVZ pack block header.";
      }
      return false;
    }
    const std::uint32_t tag = mpt::mem::read_be32(packed.data() + pos);
    pos += 4;
    const std::uint32_t run_size = tag & 0x7FFFFFFFu;
    const bool is_prng = (tag & 0x80000000u) != 0;

    if (!is_prng) {
      if (pos + run_size > packed.size()) {
        if (error_out) {
          *error_out = "Truncated RVZ pack literal run.";
        }
        return false;
      }
      const std::size_t prev_sz = out_data.size();
      out_data.resize(prev_sz + run_size);
      std::memcpy(out_data.data() + prev_sz, packed.data() + pos, run_size);
      pos += run_size;
    } else {
      if (pos + LaggedFibonacci::kSeedBytes > packed.size()) {
        if (error_out) {
          *error_out = "Truncated RVZ pack LFG seed.";
        }
        return false;
      }
      LaggedFibonacci lfg;
      lfg.init(std::span<const std::uint8_t, LaggedFibonacci::kSeedBytes>(
          packed.data() + pos, LaggedFibonacci::kSeedBytes));
      pos += LaggedFibonacci::kSeedBytes;
      lfg.advance(static_cast<std::size_t>(cur_offset % kWiiSectorTotalSize));

      const std::size_t prev_sz = out_data.size();
      out_data.resize(prev_sz + run_size);
      lfg.fill(std::span<std::uint8_t>(out_data.data() + prev_sz, run_size));
    }
    cur_offset += run_size;
  }

  return true;
}

bool RvzReader::read_partition_group_cached(std::size_t partition_index,
                                            std::uint32_t group_index,
                                            std::uint64_t group_data_offset,
                                            std::uint32_t expected_data_bytes,
                                            const std::vector<std::uint8_t>*& out_ptr,
                                            std::string* error_out) {
  (void)partition_index;
  if (auto it = m_part_cache.find(group_index); it != m_part_cache.end()) {
    out_ptr = &it->second;
    return true;
  }

  if (group_index >= m_groups.size()) {
    if (error_out) {
      *error_out = "Partition group index out of bounds.";
    }
    return false;
  }

  const RvzGroupEntry& grp = m_groups[group_index];
  std::vector<std::uint8_t> decoded;
  if (grp.data_size == 0) {
    decoded.assign(expected_data_bytes, 0);
  } else {
    std::vector<std::uint8_t> raw;
    if (!decompress_group_payload(grp, expected_data_bytes + 4096u, raw, error_out)) {
      return false;
    }

    // Strip wia_except_list_t entries: one per 2 MiB (or 1 when chunk_size < 2 MiB).
    const std::uint32_t exc_lists = std::max<std::uint32_t>(1u, m_meta.chunk_size / 0x200000u);
    std::size_t off = 0;
    for (std::uint32_t l = 0; l < exc_lists; ++l) {
      if (off + 2 > raw.size()) {
        if (error_out) {
          *error_out = "Truncated WIA/RVZ exception list header.";
        }
        return false;
      }
      const std::uint16_t n_exc = mpt::mem::read_be16(raw.data() + off);
      off += 2 + static_cast<std::size_t>(n_exc) * 22u;
    }
    if (!grp.is_compressed || m_meta.compression == RvzCompression::None) {
      off = (off + 3u) & ~std::size_t{3};
    }
    if (off > raw.size()) {
      if (error_out) {
        *error_out = "Exception list extends past group payload.";
      }
      return false;
    }

    if (grp.rvz_packed_size > 0) {
      std::vector<std::uint8_t> packed(raw.begin() + static_cast<std::ptrdiff_t>(off), raw.end());
      if (!decode_rvz_pack(packed, group_data_offset, expected_data_bytes, decoded, error_out)) {
        return false;
      }
    } else {
      decoded.assign(raw.begin() + static_cast<std::ptrdiff_t>(off), raw.end());
    }
  }

  if (decoded.size() > expected_data_bytes) {
    decoded.resize(expected_data_bytes);
  }

  if (m_part_cache.size() >= kCacheMaxGroups && !m_part_cache_order.empty()) {
    const std::uint32_t evict = m_part_cache_order.front();
    m_part_cache_order.pop_front();
    m_part_cache.erase(evict);
  }
  auto [ins_it, _] = m_part_cache.emplace(group_index, std::move(decoded));
  m_part_cache_order.push_back(group_index);
  out_ptr = &ins_it->second;
  return true;
}

std::uint64_t RvzReader::partition_data_size(std::size_t partition_index) const noexcept {
  if (!m_open || partition_index >= m_meta.partitions.size()) {
    return 0;
  }
  const auto& p = m_meta.partitions[partition_index];
  const std::uint64_t s0 = p.data_entries[0].first_sector;
  const std::uint64_t end0 = (s0 + p.data_entries[0].sector_count) * kWiiSectorDataSize;
  const std::uint64_t s1 = p.data_entries[1].first_sector;
  const std::uint64_t end1 = (s1 + p.data_entries[1].sector_count) * kWiiSectorDataSize;
  const std::uint64_t base = s0 * kWiiSectorDataSize;
  const std::uint64_t max_end = std::max(end0, end1);
  return max_end > base ? (max_end - base) : 0;
}

bool RvzReader::read_partition_data(std::size_t partition_index,
                                    std::uint64_t offset,
                                    void* dst,
                                    std::size_t size,
                                    std::string* error_out) {
  if (!m_open || partition_index >= m_meta.partitions.size()) {
    if (error_out) {
      *error_out = "Invalid partition index or RVZ not open.";
    }
    return false;
  }
  if (size == 0) {
    return true;
  }
  if (m_meta.chunk_size < kWiiSectorTotalSize || (m_meta.chunk_size % kWiiSectorTotalSize) != 0) {
    if (error_out) {
      *error_out = "Unsupported RVZ chunk size for Wii partition read.";
    }
    return false;
  }

  const auto& part = m_meta.partitions[partition_index];
  const std::uint64_t chunk_data_bytes = (m_meta.chunk_size / kWiiSectorTotalSize) * kWiiSectorDataSize;
  const std::uint64_t part_base_data = static_cast<std::uint64_t>(part.data_entries[0].first_sector) * kWiiSectorDataSize;
  const std::uint64_t d0_end = static_cast<std::uint64_t>(part.data_entries[0].sector_count) * kWiiSectorDataSize;
  const std::uint64_t d1_start_rel =
      (static_cast<std::uint64_t>(part.data_entries[1].first_sector) * kWiiSectorDataSize) - part_base_data;
  const std::uint64_t d1_end_rel =
      d1_start_rel + static_cast<std::uint64_t>(part.data_entries[1].sector_count) * kWiiSectorDataSize;

  auto* out = static_cast<std::uint8_t*>(dst);
  std::uint64_t cur = offset;
  std::size_t rem = size;

  while (rem > 0) {
    const RvzPartitionDataEntry* seg = nullptr;
    std::uint64_t seg_rel = 0;
    std::uint64_t seg_len = 0;

    if (cur < d0_end) {
      seg = &part.data_entries[0];
      seg_rel = cur;
      seg_len = d0_end;
    } else if (cur >= d1_start_rel && cur < d1_end_rel) {
      seg = &part.data_entries[1];
      seg_rel = cur - d1_start_rel;
      seg_len = d1_end_rel - d1_start_rel;
    } else {
      if (error_out) {
        *error_out = "Partition read offset falls in unmapped gap or past partition end.";
      }
      return false;
    }

    const std::uint32_t local_grp = static_cast<std::uint32_t>(seg_rel / chunk_data_bytes);
    if (local_grp >= seg->group_count) {
      if (error_out) {
        *error_out = "Partition group index exceeds segment group count.";
      }
      return false;
    }

    const std::uint64_t grp_start_in_seg = static_cast<std::uint64_t>(local_grp) * chunk_data_bytes;
    const std::uint32_t expected_bytes = static_cast<std::uint32_t>(
        std::min<std::uint64_t>(chunk_data_bytes, seg_len - grp_start_in_seg));
    const std::uint64_t grp_offset_in_part = (seg == &part.data_entries[0] ? 0ULL : d1_start_rel) + grp_start_in_seg;
    const std::uint64_t unhashed_offset_for_lfg =
        (grp_offset_in_part / kWiiSectorDataSize) * kWiiSectorTotalSize;

    const std::vector<std::uint8_t>* grp_data = nullptr;
    if (!read_partition_group_cached(partition_index,
                                     seg->group_index + local_grp,
                                     unhashed_offset_for_lfg,
                                     expected_bytes,
                                     grp_data,
                                     error_out)) {
      return false;
    }

    const std::size_t in_grp = static_cast<std::size_t>(seg_rel % chunk_data_bytes);
    if (in_grp >= grp_data->size()) {
      if (error_out) {
        *error_out = "Decompressed group smaller than expected read offset.";
      }
      return false;
    }

    const std::size_t take = std::min<std::size_t>(rem, grp_data->size() - in_grp);
    std::memcpy(out, grp_data->data() + in_grp, take);
    out += take;
    cur += take;
    rem -= take;
  }

  return true;
}

} // namespace mpt::disc
