#pragma once

// HD texture packs in Dolphin's format (PrimeHack / Dolphin "Load Custom Textures"): files named
// tex1_<w>x<h>[_m]_<texture hash>[_<palette hash>]_<format>[_arb].png anywhere below a pack
// folder. The naming and hashing follow Dolphin VideoCommon/TextureInfo.cpp and
// HiresTextures.cpp (GPL-2.0-or-later), so existing Metroid Prime Trilogy packs load unchanged.

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace mpt::texpack {

// Dolphin's name for a guest texture (TextureInfo::CalculateTextureName).
struct TextureName {
  std::string base;      // "tex1_<w>x<h>" plus "_m" with mipmaps enabled
  std::string texture;   // 16 hex digits
  std::string tlut;      // "_<16 hex digits>" for palette formats, else empty
  std::string format;    // decimal GX format
  std::string full() const { return base + "_" + texture + tlut + "_" + format; }
  std::string wildcard_tlut() const { return base + "_" + texture + "_$_" + format; }
  std::string wildcard_texture() const { return base + "_$" + tlut + "_" + format; }
};

// `data` holds at least the base level (gx_texture_size bytes); `tmem_palette` the palette bytes
// from TMEM at the texture's TLUT offset (big-endian entries, `palette_bytes` available).
// Returns false when the data or palette is too short (Dolphin then names nothing).
bool compute_texture_name(std::uint32_t format, std::uint32_t width, std::uint32_t height, bool mipmaps,
                          const std::uint8_t* data, std::size_t data_size, const std::uint8_t* tmem_palette,
                          std::size_t palette_bytes, TextureName& out);

// Pixel data layout (values shared with mpt::gx::GxTexture::pixel_format).
enum class PixelFormat : std::uint8_t { Rgba8 = 0, Bc1 = 1, Bc2 = 2, Bc3 = 3, Bc7 = 7 };
std::size_t pixel_level_size(PixelFormat format, std::uint32_t width, std::uint32_t height) noexcept;

// A loaded replacement: levels back to back, each half the size of the last (RGBA8 rows, or BCn
// blocks as stored in the DDS file).
struct ReplacementImage {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t levels = 1;
  PixelFormat format = PixelFormat::Rgba8;
  std::uint64_t id = 0; // stable per file, for GPU cache keys
  std::vector<std::uint8_t> rgba;
};

bool load_dds(const std::filesystem::path& path, ReplacementImage& img);

bool load_png_rgba(const std::filesystem::path& path, std::uint32_t& width, std::uint32_t& height,
                   std::vector<std::uint8_t>& rgba);
bool write_png_rgba(const std::filesystem::path& path, std::uint32_t width, std::uint32_t height,
                    const std::uint8_t* rgba);
// Appends box-filtered levels to a single-level RGBA8 image until `levels` (or 1x1).
void build_mip_chain(ReplacementImage& img, std::uint32_t levels);

class TexturePackManager {
public:
  TexturePackManager() = default;
  ~TexturePackManager();
  TexturePackManager(const TexturePackManager&) = delete;
  TexturePackManager& operator=(const TexturePackManager&) = delete;

  // Scans `root` recursively (synchronous; call before the game starts). Returns textures found.
  std::size_t scan(const std::filesystem::path& root);
  bool empty() const noexcept { return m_files.empty(); }
  std::size_t size() const noexcept { return m_files.size(); }
  void set_enabled(bool enabled) noexcept { m_enabled = enabled; }
  bool enabled() const noexcept { return m_enabled && !m_files.empty(); }
  // Decoded replacements kept in memory (least recently used ones are dropped past it).
  void set_memory_budget(std::size_t bytes) noexcept { m_budget = bytes; }
  // Whether the GPU samples BC1-BC7 (call before scan). Without it DDS files are skipped.
  void set_bc_supported(bool supported) noexcept { m_bc = supported; }

  // The file key for a texture name (exact name, then Dolphin's two wildcards); empty if none.
  std::string find(const TextureName& name) const;
  // Replacement for a key from find(): ready (decoded, with at least `levels` mip levels when the
  // file has them or they can be built), or null while it loads on the worker thread.
  std::shared_ptr<const ReplacementImage> get(const std::string& key, std::uint32_t levels);

  std::uint64_t loaded() const noexcept { return m_loaded; }
  std::uint64_t failed() const noexcept { return m_failed; }

private:
  struct File {
    std::filesystem::path path;
    std::uint64_t id = 0;
  };
  struct Entry {
    std::shared_ptr<const ReplacementImage> image;
    std::uint64_t last_use = 0;
    bool queued = false;
    bool failed = false;
  };
  void worker();
  void trim_locked();

  std::unordered_map<std::string, File> m_files;
  bool m_enabled = true;
  bool m_bc = true;
  std::size_t m_budget = std::size_t{2} << 30;

  std::mutex m_mutex;
  std::condition_variable m_cv;
  std::unordered_map<std::string, Entry> m_entries;
  std::deque<std::pair<std::string, std::uint32_t>> m_queue;
  std::size_t m_bytes = 0;
  std::uint64_t m_use_counter = 0;
  std::uint64_t m_loaded = 0;
  std::uint64_t m_failed = 0;
  bool m_stop = false;
  std::thread m_thread;
};

} // namespace mpt::texpack
