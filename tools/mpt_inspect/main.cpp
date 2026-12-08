#include "mpt/disc/dol_image.hpp"
#include "mpt/disc/game_identifier.hpp"
#include "mpt/disc/rso_image.hpp"
#include "mpt/disc/rvz_reader.hpp"
#include "mpt/disc/wii_fst.hpp"
#include "mpt/platform/platform.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

const char* region_name(mpt::disc::TrilogyRegion r) {
  switch (r) {
  case mpt::disc::TrilogyRegion::NtscU: return "NTSC-U (USA)";
  case mpt::disc::TrilogyRegion::Pal: return "PAL (Europe)";
  default: return "Unknown";
  }
}

bool ends_with_ci(std::string_view str, std::string_view suffix) {
  if (str.size() < suffix.size()) {
    return false;
  }
  const std::size_t off = str.size() - suffix.size();
  for (std::size_t i = 0; i < suffix.size(); ++i) {
    if (std::tolower(static_cast<unsigned char>(str[off + i])) !=
        std::tolower(static_cast<unsigned char>(suffix[i]))) {
      return false;
    }
  }
  return true;
}

std::size_t find_game_partition(const mpt::disc::RvzMetadata& m) {
  // Wii discs typically put Update on Partition 0 and Game Data on Partition 1.
  return m.partitions.size() > 1 ? 1u : 0u;
}

} // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr,
                 "Usage: mpt_inspect <path-to-rvz-iso-dol-or-rso> [--list-dols] [--list-rsos] [--list <fst-prefix>] [--extract <fst-path> <out-file>]\n");
    return 2;
  }

  const std::filesystem::path target = argv[1];
  bool list_dols = false;
  bool list_rsos = false;
  std::string list_prefix;
  bool list_files = false;
  std::string extract_src;
  std::filesystem::path extract_dst;

  for (int i = 2; i < argc; ++i) {
    if (std::strcmp(argv[i], "--list-dols") == 0) {
      list_dols = true;
    } else if (std::strcmp(argv[i], "--list-rsos") == 0) {
      list_rsos = true;
    } else if (std::strcmp(argv[i], "--list") == 0 && i + 1 < argc) {
      list_files = true;
      list_prefix = argv[++i];
    } else if (std::strcmp(argv[i], "--extract") == 0 && i + 2 < argc) {
      extract_src = argv[++i];
      extract_dst = argv[++i];
    } else {
      std::fprintf(stderr, "Unknown or incomplete argument: %s\n", argv[i]);
      return 2;
    }
  }

  // Direct RSO inspection support
  if (ends_with_ci(target.string(), ".rso")) {
    std::ifstream f(target, std::ios::binary | std::ios::ate);
    if (!f.is_open()) {
      std::fprintf(stderr, "Cannot open RSO: %s\n", target.string().c_str());
      return 1;
    }
    const auto sz = static_cast<std::size_t>(f.tellg());
    f.seekg(0);
    std::vector<std::uint8_t> bytes(sz);
    f.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(sz));
    mpt::disc::RsoImage rso;
    std::string err;
    if (!rso.parse(bytes, &err)) {
      std::fprintf(stderr, "RSO error: %s\n", err.c_str());
      return 1;
    }
    const auto& h = rso.header();
    std::printf("RSO: %s (%zu bytes)\n", target.filename().string().c_str(), sz);
    std::printf("  Version: %u | Sections: %u | BSS: 0x%X\n", h.version, h.section_count, h.bss_size);
    std::printf("  Exports: %zu | Imports: %zu\n", rso.exports().size(), rso.imports().size());
    for (std::size_t i = 0; i < std::min<std::size_t>(10, rso.exports().size()); ++i) {
      const auto& s = rso.exports()[i];
      std::printf("    export[%zu]: %s (sec=%u, off=0x%X)\n",
                  i, s.name.c_str(), s.section_index, s.offset);
    }
    return 0;
  }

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

    if (list_dols || list_rsos || list_files || !extract_src.empty()) {
      const std::size_t part_idx = find_game_partition(m);
      mpt::disc::WiiFst fst;
      if (!fst.load_from_rvz(reader, part_idx, &err)) {
        std::fprintf(stderr, "FST Error: %s\n", err.c_str());
        return 1;
      }
      std::printf("Partition[%zu] FST loaded: %zu entries (main.dol offset=0x%llX)\n",
                  part_idx, fst.entries().size(),
                  static_cast<unsigned long long>(fst.main_dol_offset()));

      if (list_dols) {
        std::printf("--- DOL Executables ---\n");
        for (const auto& e : fst.entries()) {
          if (!e.is_dir && ends_with_ci(e.name, ".dol")) {
            std::vector<std::uint8_t> hdr_bytes(0x100);
            if (reader.read_partition_data(part_idx, e.partition_offset,
                                           hdr_bytes.data(), hdr_bytes.size(), &err)) {
              std::printf("  %s | off=0x%llX | size=%u (%.2f MiB)\n",
                          e.full_path.c_str(),
                          static_cast<unsigned long long>(e.partition_offset),
                          e.size, static_cast<double>(e.size) / (1024.0 * 1024.0));
            }
          }
        }
      }

      if (list_files) {
        for (const auto& e : fst.entries()) {
          if (!e.is_dir && std::string_view(e.full_path).starts_with(list_prefix)) {
            std::printf("  %s | size=%u bytes\n", e.full_path.c_str(), e.size);
          }
        }
      }

      if (list_rsos) {
        std::printf("--- RSO Modules ---\n");
        std::size_t rso_count = 0;
        for (const auto& e : fst.entries()) {
          if (!e.is_dir && ends_with_ci(e.name, ".rso")) {
            std::printf("  %s | size=%u bytes\n", e.full_path.c_str(), e.size);
            ++rso_count;
          }
        }
        std::printf("Total RSO modules: %zu\n", rso_count);
      }

      if (!extract_src.empty()) {
        const auto found = fst.find(extract_src);
        if (!found || found->is_dir) {
          std::fprintf(stderr, "FST file not found: %s\n", extract_src.c_str());
          return 1;
        }
        std::vector<std::uint8_t> data;
        if (!fst.extract_file(reader, part_idx, *found, data, &err)) {
          std::fprintf(stderr, "Extract failed: %s\n", err.c_str());
          return 1;
        }
        if (!mpt::platform::atomic_write_file(extract_dst, data, &err)) {
          std::fprintf(stderr, "Write failed: %s\n", err.c_str());
          return 1;
        }
        std::printf("Extracted %s -> %s (%zu bytes)\n",
                    found->full_path.c_str(), extract_dst.string().c_str(), data.size());
      }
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
