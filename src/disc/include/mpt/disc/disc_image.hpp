#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace mpt::disc {

// Container format of a disc image file.
enum class DiscContainer {
  Unknown = 0,
  Rvz,
  Wia,
  Iso,  // plain disc image (.iso / .gcm), optionally split into parts
  Wbfs, // WBFS (USB loaders), optionally split into .wbfs/.wbf1/.wbf2...
  Ciso, // compact ISO (.ciso, Wii Backup Manager)
};

const char* container_name(DiscContainer c) noexcept;

// A Wii disc image whose partitions can be read decrypted and hash-stripped (0x7C00 data
// bytes per 0x8000 cluster), whatever the container.
class DiscImage {
public:
  virtual ~DiscImage() = default;

  virtual DiscContainer container() const noexcept = 0;
  virtual const std::array<std::uint8_t, 0x80>& disc_header() const noexcept = 0;
  virtual std::size_t partition_count() const noexcept = 0;
  // The game partition (type 0); the update partition comes first on retail discs.
  virtual std::size_t game_partition_index() const noexcept {
    return partition_count() > 1 ? 1u : 0u;
  }
  virtual std::uint64_t partition_data_size(std::size_t partition_index) const noexcept = 0;
  // Reads decrypted, hash-stripped data at partition-relative `offset` (0 = boot.bin).
  virtual bool read_partition_data(std::size_t partition_index,
                                   std::uint64_t offset,
                                   void* dst,
                                   std::size_t size,
                                   std::string* error_out = nullptr) = 0;
};

using WiiCommonKey = std::array<std::uint8_t, 16>;

// Detects the container from the file's first bytes (no key needed).
DiscContainer detect_container(const std::filesystem::path& path);

// True for containers whose Wii partitions are stored encrypted (ISO, WBFS, CISO).
bool container_needs_key(DiscContainer c) noexcept;

// Reads the 0x80-byte disc header (game ID, title, Wii/GC magic) from any supported container
// without decrypting anything.
bool read_disc_header(const std::filesystem::path& path,
                      std::array<std::uint8_t, 0x80>& header_out,
                      DiscContainer* container_out = nullptr,
                      std::string* error_out = nullptr);

// Loads the Wii common key from a user-supplied file: 16 raw bytes, 32 hex digits, or a
// BootMii `keys.bin` dump (0x400 bytes; the common key is at 0x114). The project never
// contains the key.
bool load_wii_common_key(const std::filesystem::path& path, WiiCommonKey& key_out, std::string* error_out = nullptr);

// Looks for a key file (`common-key.bin`, `common_key.bin`, `keys.bin`) in each directory.
std::filesystem::path find_wii_key_file(const std::vector<std::filesystem::path>& dirs);

struct DiscOpenOptions {
  // Key file for encrypted containers. When empty, `key_search_dirs` and the image's own
  // folder are searched with find_wii_key_file.
  std::filesystem::path key_file;
  std::vector<std::filesystem::path> key_search_dirs;
};

// Opens RVZ, WIA, ISO, WBFS or CISO. For encrypted containers the key is checked by
// decrypting the game partition's boot header.
std::unique_ptr<DiscImage> open_disc_image(const std::filesystem::path& path,
                                           const DiscOpenOptions& options,
                                           std::string* error_out = nullptr);

} // namespace mpt::disc
