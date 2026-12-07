#include "mpt/disc/rvz_reader.hpp"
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
    if (raw_size < static_cast<std::uint64_t>(num_raw) * kRawDataEntrySize ||
        raw_off + raw_size > actual_size) {
      if (error_out) {
        *error_out = "Invalid raw data table dimensions.";
      }
      close();
      return false;
    }
    std::vector<std::uint8_t> raw_bytes(raw_size);
    m_stream.seekg(static_cast<std::streamoff>(raw_off));
    m_stream.read(reinterpret_cast<char*>(raw_bytes.data()), static_cast<std::streamsize>(raw_bytes.size()));
    if (!m_stream) {
      if (error_out) {
        *error_out = "Failed to read raw data table.";
      }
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
    if (grp_size < static_cast<std::uint64_t>(num_grp) * group_entry_size ||
        grp_off + grp_size > actual_size) {
      if (error_out) {
        *error_out = "Invalid group table dimensions.";
      }
      close();
      return false;
    }
    std::vector<std::uint8_t> grp_bytes(grp_size);
    m_stream.seekg(static_cast<std::streamoff>(grp_off));
    m_stream.read(reinterpret_cast<char*>(grp_bytes.data()), static_cast<std::streamsize>(grp_bytes.size()));
    if (!m_stream) {
      if (error_out) {
        *error_out = "Failed to read group table.";
      }
      close();
      return false;
    }
    m_groups.reserve(num_grp);
    for (std::uint32_t i = 0; i < num_grp; ++i) {
      const std::uint8_t* g = grp_bytes.data() + static_cast<std::size_t>(i) * group_entry_size;
      RvzGroupEntry ent{};
      ent.data_offset = static_cast<std::uint64_t>(mpt::mem::read_be32(g + 0x00)) << 2;
      ent.data_size = mpt::mem::read_be32(g + 0x04);
      if (m_meta.is_rvz) {
        ent.rvz_packed_size = mpt::mem::read_be32(g + 0x08);
      }
      m_groups.push_back(ent);
    }
  }
  m_meta.group_count = num_grp;
  m_open = true;
  return true;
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

  const RvzGroupEntry& grp = m_groups[group_index];
  if (grp.data_size == 0) {
    out_data.assign(m_meta.chunk_size, 0);
    return true;
  }
  if (grp.data_offset + grp.data_size > m_meta.file_size) {
    if (error_out) {
      *error_out = "Group entry extends past end of file.";
    }
    return false;
  }

  std::vector<std::uint8_t> compressed(grp.data_size);
  m_stream.seekg(static_cast<std::streamoff>(grp.data_offset));
  m_stream.read(reinterpret_cast<char*>(compressed.data()), static_cast<std::streamsize>(compressed.size()));
  if (!m_stream) {
    if (error_out) {
      *error_out = "Failed to read group payload.";
    }
    return false;
  }

  if (m_meta.compression == RvzCompression::None) {
    out_data = std::move(compressed);
    return true;
  }

  if (m_meta.compression == RvzCompression::Zstd) {
    const unsigned long long content_size = ZSTD_getFrameContentSize(compressed.data(), compressed.size());
    const std::size_t target_size =
        (content_size != ZSTD_CONTENTSIZE_UNKNOWN && content_size != ZSTD_CONTENTSIZE_ERROR)
            ? static_cast<std::size_t>(content_size)
            : m_meta.chunk_size;
    out_data.resize(target_size);
    const std::size_t res = ZSTD_decompress(out_data.data(), out_data.size(),
                                            compressed.data(), compressed.size());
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

} // namespace mpt::disc
