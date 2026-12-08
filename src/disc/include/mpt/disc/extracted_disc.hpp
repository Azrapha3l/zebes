#pragma once

#include "mpt/disc/rvz_reader.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace mpt::disc {

// A Wii game partition extracted to plain files next to the game executable:
//   <root>/sys/boot.bin, bi2.bin, apploader.img, main.dol, fst.bin
//   <root>/files/<FST path>
// `ExtractedDisc` maps partition-data offsets (the offsets the game's /dev/di reads use) back onto
// those files, so the recompiled game runs without the original disc image.
class ExtractedDisc {
public:
  static constexpr std::uint64_t kBootOffset = 0x0;
  static constexpr std::uint64_t kBi2Offset = 0x440;
  static constexpr std::uint64_t kApploaderOffset = 0x2440;

  // True when `root` holds a complete extraction (sys/ files and the completion marker).
  static bool is_extracted(const std::filesystem::path& root);

  bool open(const std::filesystem::path& root, std::string* error_out = nullptr);

  // Reads partition data at `offset`; bytes not covered by any file read as zero. Returns false on
  // I/O errors or when the read starts past the end of the partition data.
  bool read(std::uint64_t offset, std::uint8_t* dst, std::uint32_t size);

  // First 0x80 bytes of boot.bin (game ID, disc number, Wii magic, title).
  std::span<const std::uint8_t> disc_header() const noexcept { return m_header; }
  std::size_t file_count() const noexcept { return m_regions.size(); }
  std::uint64_t end_offset() const noexcept { return m_end; }
  const std::filesystem::path& root() const noexcept { return m_root; }

private:
  struct Region {
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    std::filesystem::path path;
  };

  std::filesystem::path m_root;
  std::vector<Region> m_regions; // sorted by offset, non-overlapping
  std::vector<std::uint8_t> m_header;
  std::uint64_t m_end = 0;
  std::mutex m_mutex;
  std::ifstream m_file;
  std::size_t m_open_region = static_cast<std::size_t>(-1);
};

struct ExtractProgress {
  std::uint64_t bytes_done = 0;
  std::uint64_t bytes_total = 0;
  std::size_t files_done = 0;
  std::size_t files_total = 0;
  std::string current;
};

// Extracts partition `partition_index` of `rvz` into `root` in the ExtractedDisc layout. Files that
// already exist with the right size are kept (an interrupted extraction resumes). The completion
// marker is written last.
bool extract_disc_partition(RvzReader& rvz, std::size_t partition_index, const std::filesystem::path& root,
                            const std::function<void(const ExtractProgress&)>& progress,
                            std::string* error_out = nullptr);

// Host path of FST `full_path` ("/fe/RSO/x.rso") under `root`/files; empty if the path is unsafe.
std::filesystem::path extracted_file_path(const std::filesystem::path& root, std::string_view full_path);

} // namespace mpt::disc
