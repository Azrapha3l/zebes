#include "mpt/disc/dol_image.hpp"
#include "mpt/disc/game_identifier.hpp"
#include "mpt/disc/rvz_reader.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <vector>

namespace {

const char* region_name(mpt::disc::TrilogyRegion r) {
  switch (r) {
  case mpt::disc::TrilogyRegion::NtscU: return "NTSC-U (USA)";
  case mpt::disc::TrilogyRegion::Pal: return "PAL (Europe)";
  default: return "Unknown";
  }
}

} // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "Usage: mpt_inspect <path-to-rvz-iso-or-dol>\n");
    return 2;
  }

  const std::filesystem::path target = argv[1];
  const auto id = mpt::disc::identify_game_file(target);

  std::printf("File: %s\n", target.string().c_str());
  std::printf("Supported: %s\n", id.supported ? "YES" : "NO");
  std::printf("Status: %s\n", id.message.c_str());

  if (id.format == mpt::disc::ImageFormat::Rvz || id.format == mpt::disc::ImageFormat::Wia) {
    mpt::disc::RvzReader reader;
    std::string err;
    if (!reader.open(target, &err)) {
      std::fprintf(stderr, "Error: %s\n", err.c_str());
      return 1;
    }
    const auto& m = reader.metadata();
    std::printf("Format: %s (version 0x%08X, compat 0x%08X)\n",
                m.is_rvz ? "RVZ" : "WIA", m.format_version, m.compatible_version);
    std::printf("Game ID: %s | Region: %s | Disc: %u | Revision: %u\n",
                id.game_id.c_str(), region_name(id.region), id.disc_number, id.revision);
    std::printf("Title: %s\n", id.title.c_str());
    std::printf("Compression: %s (level %d) | Chunk Size: %u bytes\n",
                mpt::disc::RvzReader::compression_name(m.compression), m.compression_level, m.chunk_size);
    std::printf("ISO Size: %llu bytes (%.3f GiB) | Image Size: %llu bytes (%.3f GiB)\n",
                static_cast<unsigned long long>(m.iso_size),
                static_cast<double>(m.iso_size) / (1024.0 * 1024.0 * 1024.0),
                static_cast<unsigned long long>(m.file_size),
                static_cast<double>(m.file_size) / (1024.0 * 1024.0 * 1024.0));
    std::printf("SHA-1 Integrity: Header1=%s Header2=%s Partitions=%s\n",
                m.header1_sha1_valid ? "OK" : "FAIL",
                m.header2_sha1_valid ? "OK" : "FAIL",
                m.partition_table_sha1_valid ? "OK" : "FAIL");
    std::printf("Partitions: %zu | RawData Entries: %zu | Group Entries: %u\n",
                m.partitions.size(), m.raw_data_entries.size(), m.group_count);
    for (std::size_t i = 0; i < m.partitions.size(); ++i) {
      const auto& p = m.partitions[i];
      std::printf("  Partition[%zu]: d0(first_sec=%u, sectors=%u, grp=%u+%u) d1(first_sec=%u, sectors=%u, grp=%u+%u)\n",
                  i,
                  p.data_entries[0].first_sector, p.data_entries[0].sector_count,
                  p.data_entries[0].group_index, p.data_entries[0].group_count,
                  p.data_entries[1].first_sector, p.data_entries[1].sector_count,
                  p.data_entries[1].group_index, p.data_entries[1].group_count);
    }
    return id.supported ? 0 : 1;
  }

  if (id.format == mpt::disc::ImageFormat::Dol) {
    std::ifstream f(target, std::ios::binary | std::ios::ate);
    const auto sz = static_cast<std::size_t>(f.tellg());
    f.seekg(0);
    std::vector<std::uint8_t> bytes(sz);
    f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(sz));
    mpt::disc::DolImage dol;
    std::string err;
    if (!dol.parse(bytes, &err)) {
      std::fprintf(stderr, "DOL error: %s\n", err.c_str());
      return 1;
    }
    std::printf("DOL Entry Point: 0x%08X | BSS: 0x%08X (%u bytes)\n",
                dol.entry_point(), dol.bss_address(), dol.bss_size());
    for (const auto& s : dol.sections()) {
      std::printf("  %s%u: offset=0x%06X addr=0x%08X size=0x%06X (%u bytes)\n",
                  s.is_text ? ".text" : ".data", s.index, s.file_offset, s.load_address, s.size, s.size);
    }
    return 0;
  }

  return id.supported ? 0 : 1;
}
