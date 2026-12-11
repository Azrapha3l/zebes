// Disc image containers and Wii partition decryption.
//
// The WBFS, CISO and Wii partition layouts follow Dolphin (GPL-2.0-or-later):
// Source/Core/DiscIO/WbfsBlob.cpp, CISOBlob.cpp and VolumeWii.cpp, and the ticket layout
// in Source/Core/Core/IOS/ES/Formats.h. See docs/ThirdParty.md.

#include "mpt/disc/disc_image.hpp"

#include "mpt/disc/aes128.hpp"
#include "mpt/disc/rvz_reader.hpp"
#include "mpt/memory/endian.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <list>

namespace mpt::disc {
namespace {

constexpr std::uint32_t kRvzMagic = 0x52565A01u;
constexpr std::uint32_t kWiaMagic = 0x57494101u;
constexpr std::uint32_t kWiiDiscMagic = 0x5D1C9EA3u;
constexpr std::uint32_t kGcDiscMagic = 0xC2339F3Du;

constexpr std::uint64_t kClusterSize = 0x8000;
constexpr std::uint64_t kClusterHeader = 0x400;
constexpr std::uint64_t kClusterData = 0x7C00;

void set_error(std::string* e, std::string msg) {
  if (e) *e = std::move(msg);
}

// One or more files read as a single byte range.
class FileParts {
public:
  bool add(const std::filesystem::path& p) {
    std::error_code ec;
    const auto sz = std::filesystem::file_size(p, ec);
    if (ec) return false;
    Part part;
    part.stream.open(p, std::ios::binary);
    if (!part.stream.is_open()) return false;
    part.base = m_size;
    part.size = sz;
    m_size += sz;
    m_parts.push_back(std::move(part));
    return true;
  }
  std::uint64_t size() const noexcept { return m_size; }
  // Bytes past the end read as zero (trimmed images).
  bool read(std::uint64_t off, std::uint8_t* dst, std::size_t n) {
    while (n > 0) {
      auto it = std::find_if(m_parts.begin(), m_parts.end(),
                             [&](const Part& p) { return off < p.base + p.size; });
      if (it == m_parts.end()) {
        std::memset(dst, 0, n);
        return true;
      }
      const std::uint64_t in_part = off - it->base;
      const std::size_t chunk = static_cast<std::size_t>(std::min<std::uint64_t>(n, it->size - in_part));
      it->stream.clear();
      it->stream.seekg(static_cast<std::streamoff>(in_part));
      it->stream.read(reinterpret_cast<char*>(dst), static_cast<std::streamsize>(chunk));
      if (static_cast<std::size_t>(it->stream.gcount()) != chunk) return false;
      dst += chunk;
      off += chunk;
      n -= chunk;
    }
    return true;
  }

private:
  struct Part {
    std::ifstream stream;
    std::uint64_t base = 0;
    std::uint64_t size = 0;
  };
  std::vector<Part> m_parts;
  std::uint64_t m_size = 0;
};

// The raw (still encrypted) Wii disc, whatever the container.
class RawDisc {
public:
  virtual ~RawDisc() = default;
  virtual bool read(std::uint64_t off, std::uint8_t* dst, std::size_t n) = 0;
};

class IsoDisc final : public RawDisc {
public:
  bool open(const std::filesystem::path& p, std::string* err) {
    if (!m_files.add(p)) {
      set_error(err, "Cannot open " + p.string());
      return false;
    }
    return true;
  }
  bool read(std::uint64_t off, std::uint8_t* dst, std::size_t n) override { return m_files.read(off, dst, n); }

private:
  FileParts m_files;
};

// WBFS: Dolphin WbfsBlob.cpp. The disc is stored in WBFS sectors listed by a big-endian
// u16 table after the disc header copy; a file may be split into .wbfs, .wbf1, .wbf2...
class WbfsDisc final : public RawDisc {
public:
  bool open(const std::filesystem::path& p, std::string* err) {
    if (!m_files.add(p)) {
      set_error(err, "Cannot open " + p.string());
      return false;
    }
    const std::string base = p.string();
    for (char i = '1'; i <= '9'; ++i) {
      std::string next = base;
      next.back() = i; // name.wbfs -> name.wbf1
      std::error_code ec;
      if (!std::filesystem::is_regular_file(next, ec) || !m_files.add(next)) break;
    }
    std::uint8_t hdr[16]{};
    if (!m_files.read(0, hdr, sizeof(hdr)) || std::memcmp(hdr, "WBFS", 4) != 0) {
      set_error(err, "Not a WBFS file.");
      return false;
    }
    const std::uint64_t hd_sector_count = mpt::mem::read_be32(hdr + 4);
    m_hd_sector_size = 1ull << hdr[8];
    m_wbfs_shift = hdr[9];
    m_wbfs_sector_size = 1ull << m_wbfs_shift;
    if (m_files.size() != hd_sector_count * m_hd_sector_size) {
      set_error(err, "WBFS size does not match its header (is a .wbf1 part missing?).");
      return false;
    }
    if (m_wbfs_sector_size < kClusterSize || hdr[12] == 0) {
      set_error(err, "WBFS file has no disc.");
      return false;
    }
    constexpr std::uint64_t kWiiSectorCount = 143432ull * 2u;
    const std::uint64_t blocks = (kWiiSectorCount * kClusterSize + m_wbfs_sector_size - 1) / m_wbfs_sector_size;
    std::vector<std::uint8_t> table(blocks * 2u);
    if (!m_files.read(m_hd_sector_size + 0x100u, table.data(), table.size())) {
      set_error(err, "WBFS block table unreadable.");
      return false;
    }
    m_wlba.resize(blocks);
    for (std::size_t i = 0; i < blocks; ++i) m_wlba[i] = mpt::mem::read_be16(table.data() + i * 2u);
    return true;
  }

  bool read(std::uint64_t off, std::uint8_t* dst, std::size_t n) override {
    while (n > 0) {
      const std::uint64_t block = off >> m_wbfs_shift;
      const std::uint64_t within = off & (m_wbfs_sector_size - 1u);
      const std::size_t chunk = static_cast<std::size_t>(std::min<std::uint64_t>(n, m_wbfs_sector_size - within));
      if (block >= m_wlba.size()) return false;
      if (m_wlba[block] == 0) {
        std::memset(dst, 0, chunk); // block not stored (unused disc area)
      } else if (!m_files.read(m_wlba[block] * m_wbfs_sector_size + within, dst, chunk)) {
        return false;
      }
      dst += chunk;
      off += chunk;
      n -= chunk;
    }
    return true;
  }

private:
  FileParts m_files;
  std::uint64_t m_hd_sector_size = 0;
  std::uint64_t m_wbfs_sector_size = 0;
  unsigned m_wbfs_shift = 0;
  std::vector<std::uint16_t> m_wlba;
};

// CISO: Dolphin CISOBlob.cpp. A 0x8000-byte header ("CISO", little-endian block size, one
// byte per block saying whether it is stored); stored blocks follow in order.
class CisoDisc final : public RawDisc {
public:
  bool open(const std::filesystem::path& p, std::string* err) {
    if (!m_files.add(p)) {
      set_error(err, "Cannot open " + p.string());
      return false;
    }
    std::vector<std::uint8_t> hdr(kHeaderSize);
    if (!m_files.read(0, hdr.data(), hdr.size()) || std::memcmp(hdr.data(), "CISO", 4) != 0) {
      set_error(err, "Not a CISO file.");
      return false;
    }
    m_block_size = static_cast<std::uint64_t>(hdr[4]) | (static_cast<std::uint64_t>(hdr[5]) << 8) |
                   (static_cast<std::uint64_t>(hdr[6]) << 16) | (static_cast<std::uint64_t>(hdr[7]) << 24);
    if (m_block_size == 0) {
      set_error(err, "CISO block size is zero.");
      return false;
    }
    m_map.resize(kHeaderSize - 8u);
    std::uint32_t used = 0;
    for (std::size_t i = 0; i < m_map.size(); ++i) m_map[i] = (hdr[8u + i] == 1u) ? used++ : kUnused;
    return true;
  }

  bool read(std::uint64_t off, std::uint8_t* dst, std::size_t n) override {
    while (n > 0) {
      const std::uint64_t block = off / m_block_size;
      const std::uint64_t within = off % m_block_size;
      const std::size_t chunk = static_cast<std::size_t>(std::min<std::uint64_t>(n, m_block_size - within));
      if (block >= m_map.size() || m_map[block] == kUnused) {
        std::memset(dst, 0, chunk);
      } else if (!m_files.read(kHeaderSize + m_map[block] * m_block_size + within, dst, chunk)) {
        return false;
      }
      dst += chunk;
      off += chunk;
      n -= chunk;
    }
    return true;
  }

private:
  static constexpr std::uint64_t kHeaderSize = 0x8000;
  static constexpr std::uint32_t kUnused = 0xFFFFFFFFu;
  FileParts m_files;
  std::uint64_t m_block_size = 0;
  std::vector<std::uint32_t> m_map;
};

std::unique_ptr<RawDisc> open_raw(const std::filesystem::path& p, DiscContainer c, std::string* err) {
  switch (c) {
  case DiscContainer::Iso: {
    auto d = std::make_unique<IsoDisc>();
    if (d->open(p, err)) return d;
    return nullptr;
  }
  case DiscContainer::Wbfs: {
    auto d = std::make_unique<WbfsDisc>();
    if (d->open(p, err)) return d;
    return nullptr;
  }
  case DiscContainer::Ciso: {
    auto d = std::make_unique<CisoDisc>();
    if (d->open(p, err)) return d;
    return nullptr;
  }
  default:
    set_error(err, "Not a raw disc container.");
    return nullptr;
  }
}

// A Wii disc read from a raw container: partition table, tickets and cluster decryption as
// in Dolphin VolumeWii.cpp.
class WiiRawImage final : public DiscImage {
public:
  WiiRawImage(std::unique_ptr<RawDisc> raw, DiscContainer c) : m_raw(std::move(raw)), m_container(c) {}

  // Reads the header and partition table; returns false with a message for non-Wii discs.
  bool load_layout(std::string* err) {
    if (!m_raw->read(0, m_header.data(), m_header.size())) {
      set_error(err, "Disc header unreadable.");
      return false;
    }
    if (mpt::mem::read_be32(m_header.data() + 0x18) != kWiiDiscMagic) {
      set_error(err, mpt::mem::read_be32(m_header.data() + 0x1C) == kGcDiscMagic
                         ? "This is a GameCube disc, not Metroid Prime Trilogy (Wii)."
                         : "Not a Wii disc image.");
      return false;
    }
    m_encrypted = m_header[0x61] == 0u;
    for (std::uint32_t group = 0; group < 4; ++group) {
      std::uint8_t entry[8];
      if (!m_raw->read(0x40000u + group * 8u, entry, 8)) continue;
      const std::uint32_t count = mpt::mem::read_be32(entry);
      const std::uint64_t table = static_cast<std::uint64_t>(mpt::mem::read_be32(entry + 4)) << 2;
      for (std::uint32_t i = 0; i < count && i < 64u; ++i) {
        std::uint8_t pe[8];
        if (!m_raw->read(table + i * 8u, pe, 8)) break;
        Partition part;
        part.offset = static_cast<std::uint64_t>(mpt::mem::read_be32(pe)) << 2;
        part.type = mpt::mem::read_be32(pe + 4);
        std::uint8_t sizes[8];
        if (!m_raw->read(part.offset + 0x2B8u, sizes, 8)) continue;
        part.data_offset = static_cast<std::uint64_t>(mpt::mem::read_be32(sizes)) << 2;
        part.data_size = static_cast<std::uint64_t>(mpt::mem::read_be32(sizes + 4)) << 2;
        m_parts.push_back(std::move(part));
      }
    }
    std::sort(m_parts.begin(), m_parts.end(), [](const Partition& a, const Partition& b) { return a.offset < b.offset; });
    m_game = m_parts.size();
    for (std::size_t i = 0; i < m_parts.size(); ++i) {
      if (m_parts[i].type == 0u) {
        m_game = i;
        break;
      }
    }
    if (m_game == m_parts.size()) {
      set_error(err, "The disc has no game partition.");
      return false;
    }
    return true;
  }

  bool encrypted() const noexcept { return m_encrypted; }

  // Decrypts each partition's title key with the common key and checks the game partition.
  bool apply_key(const WiiCommonKey& common, std::string* err) {
    const Aes128 common_aes(common);
    for (auto& part : m_parts) {
      std::vector<std::uint8_t> ticket(0x2A4);
      if (!m_raw->read(part.offset, ticket.data(), ticket.size())) continue;
      part.key_index = ticket[0x1F1];
      if (part.key_index != 0u) continue; // Korean / vWii common keys are not supported
      Aes128::Block iv{};
      std::memcpy(iv.data(), ticket.data() + 0x1DC, 8); // title ID, then zeros
      Aes128::Key title_key{};
      common_aes.cbc_decrypt(iv, ticket.data() + 0x1BF, title_key.data(), 16);
      part.aes.emplace(title_key);
    }
    const Partition& game = m_parts[m_game];
    if (!game.aes) {
      set_error(err, "This disc's game partition uses a different Wii common key (index " +
                         std::to_string(game.key_index) + "), which is not supported.");
      return false;
    }
    std::uint8_t boot[0x20];
    if (!read_partition_data(m_game, 0, boot, sizeof(boot), err)) return false;
    if (mpt::mem::read_be32(boot + 0x18) != kWiiDiscMagic) {
      set_error(err, "The key file does not decrypt this disc. It must hold the Wii common key.");
      return false;
    }
    return true;
  }

  DiscContainer container() const noexcept override { return m_container; }
  const std::array<std::uint8_t, 0x80>& disc_header() const noexcept override { return m_header; }
  std::size_t partition_count() const noexcept override { return m_parts.size(); }
  std::size_t game_partition_index() const noexcept override { return m_game; }

  std::uint64_t partition_data_size(std::size_t i) const noexcept override {
    return i < m_parts.size() ? m_parts[i].data_size / kClusterSize * kClusterData : 0;
  }

  bool read_partition_data(std::size_t i, std::uint64_t offset, void* dst, std::size_t size,
                           std::string* err) override {
    if (i >= m_parts.size()) {
      set_error(err, "Invalid partition index.");
      return false;
    }
    Partition& part = m_parts[i];
    if (m_encrypted && !part.aes) {
      set_error(err, "Partition key unavailable.");
      return false;
    }
    if (offset + size > partition_data_size(i)) {
      set_error(err, "Read past the end of the partition.");
      return false;
    }
    auto* out = static_cast<std::uint8_t*>(dst);
    constexpr std::uint64_t kChunkData = kChunkClusters * kClusterData;
    while (size > 0) {
      const std::uint64_t chunk = offset / kChunkData;
      const std::vector<std::uint8_t>* data = chunk_data(i, chunk, err);
      if (!data) return false;
      const std::uint64_t within = offset % kChunkData;
      const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(size, data->size() - within));
      std::memcpy(out, data->data() + within, n);
      out += n;
      offset += n;
      size -= n;
    }
    return true;
  }

private:
  static constexpr std::uint64_t kChunkClusters = 64; // 2 MiB raw per read
  static constexpr std::size_t kCacheChunks = 4;

  struct Partition {
    std::uint64_t offset = 0;
    std::uint64_t data_offset = 0;
    std::uint64_t data_size = 0;
    std::uint32_t type = 0;
    std::uint8_t key_index = 0;
    std::optional<Aes128> aes;
  };

  struct CachedChunk {
    std::size_t partition = 0;
    std::uint64_t chunk = 0;
    std::vector<std::uint8_t> data;
  };

  const std::vector<std::uint8_t>* chunk_data(std::size_t pi, std::uint64_t chunk, std::string* err) {
    for (auto it = m_cache.begin(); it != m_cache.end(); ++it) {
      if (it->partition == pi && it->chunk == chunk) {
        m_cache.splice(m_cache.begin(), m_cache, it);
        return &m_cache.front().data;
      }
    }
    const Partition& part = m_parts[pi];
    const std::uint64_t total_clusters = part.data_size / kClusterSize;
    const std::uint64_t first = chunk * kChunkClusters;
    const std::uint64_t count = std::min<std::uint64_t>(kChunkClusters, total_clusters - first);
    m_raw_buf.resize(static_cast<std::size_t>(count * kClusterSize));
    if (!m_raw->read(part.offset + part.data_offset + first * kClusterSize, m_raw_buf.data(), m_raw_buf.size())) {
      set_error(err, "Disc read failed.");
      return nullptr;
    }
    CachedChunk entry;
    if (m_cache.size() >= kCacheChunks) {
      entry = std::move(m_cache.back());
      m_cache.pop_back();
    }
    entry.partition = pi;
    entry.chunk = chunk;
    entry.data.resize(static_cast<std::size_t>(count * kClusterData));
    for (std::uint64_t c = 0; c < count; ++c) {
      const std::uint8_t* cluster = m_raw_buf.data() + c * kClusterSize;
      std::uint8_t* dst = entry.data.data() + c * kClusterData;
      if (m_encrypted) {
        Aes128::Block iv{};
        std::memcpy(iv.data(), cluster + 0x3D0, 16);
        part.aes->cbc_decrypt(iv, cluster + kClusterHeader, dst, kClusterData);
      } else {
        std::memcpy(dst, cluster + kClusterHeader, kClusterData);
      }
    }
    m_cache.push_front(std::move(entry));
    return &m_cache.front().data;
  }

  std::unique_ptr<RawDisc> m_raw;
  DiscContainer m_container;
  std::array<std::uint8_t, 0x80> m_header{};
  bool m_encrypted = true;
  std::vector<Partition> m_parts;
  std::size_t m_game = 0;
  std::list<CachedChunk> m_cache;
  std::vector<std::uint8_t> m_raw_buf;
};

int hex_value(char c) noexcept {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

} // namespace

const char* container_name(DiscContainer c) noexcept {
  switch (c) {
  case DiscContainer::Rvz: return "RVZ";
  case DiscContainer::Wia: return "WIA";
  case DiscContainer::Iso: return "ISO";
  case DiscContainer::Wbfs: return "WBFS";
  case DiscContainer::Ciso: return "CISO";
  default: return "unknown";
  }
}

bool container_needs_key(DiscContainer c) noexcept {
  return c == DiscContainer::Iso || c == DiscContainer::Wbfs || c == DiscContainer::Ciso;
}

DiscContainer detect_container(const std::filesystem::path& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f.is_open()) return DiscContainer::Unknown;
  std::uint8_t head[0x20]{};
  f.read(reinterpret_cast<char*>(head), sizeof(head));
  if (f.gcount() < 8) return DiscContainer::Unknown;
  const std::uint32_t magic = mpt::mem::read_be32(head);
  if (magic == kRvzMagic) return DiscContainer::Rvz;
  if (magic == kWiaMagic) return DiscContainer::Wia;
  if (std::memcmp(head, "WBFS", 4) == 0) return DiscContainer::Wbfs;
  if (std::memcmp(head, "CISO", 4) == 0) return DiscContainer::Ciso;
  if (f.gcount() == sizeof(head) &&
      (mpt::mem::read_be32(head + 0x18) == kWiiDiscMagic || mpt::mem::read_be32(head + 0x1C) == kGcDiscMagic)) {
    return DiscContainer::Iso;
  }
  return DiscContainer::Unknown;
}

bool read_disc_header(const std::filesystem::path& path,
                      std::array<std::uint8_t, 0x80>& header_out,
                      DiscContainer* container_out,
                      std::string* error_out) {
  const DiscContainer c = detect_container(path);
  if (container_out) *container_out = c;
  if (c == DiscContainer::Unknown) {
    set_error(error_out, "Unrecognized disc image format.");
    return false;
  }
  if (c == DiscContainer::Rvz || c == DiscContainer::Wia) {
    RvzReader reader;
    if (!reader.open(path, error_out)) return false;
    header_out = reader.metadata().disc_header;
    return true;
  }
  auto raw = open_raw(path, c, error_out);
  if (!raw) return false;
  if (!raw->read(0, header_out.data(), header_out.size())) {
    set_error(error_out, "Disc header unreadable.");
    return false;
  }
  return true;
}

bool load_wii_common_key(const std::filesystem::path& path, WiiCommonKey& key_out, std::string* error_out) {
  std::ifstream f(path, std::ios::binary);
  if (!f.is_open()) {
    set_error(error_out, "Cannot open key file " + path.string());
    return false;
  }
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  bool ok = false;
  if (bytes.size() == 16u) {
    std::copy_n(bytes.begin(), 16, key_out.begin());
    ok = true;
  } else if (bytes.size() == 0x400u) {
    std::copy_n(bytes.begin() + 0x114, 16, key_out.begin()); // BootMii keys.bin: OTP at 0x100, common key at +0x14
    ok = true;
  } else if (bytes.size() <= 64u) {
    std::string hex;
    for (const std::uint8_t b : bytes) {
      if (!std::isspace(b)) hex.push_back(static_cast<char>(b));
    }
    if (hex.size() == 34u && (hex.rfind("0x", 0) == 0 || hex.rfind("0X", 0) == 0)) hex.erase(0, 2);
    if (hex.size() == 32u) {
      ok = true;
      for (std::size_t i = 0; i < 16u && ok; ++i) {
        const int hi = hex_value(hex[i * 2]), lo = hex_value(hex[i * 2 + 1]);
        ok = hi >= 0 && lo >= 0;
        key_out[i] = static_cast<std::uint8_t>((hi << 4) | (lo & 0xF));
      }
    }
  }
  if (!ok) {
    set_error(error_out, "Not a Wii key file (expected 16 bytes, 32 hex digits, or a BootMii keys.bin).");
    return false;
  }
  if (std::all_of(key_out.begin(), key_out.end(), [](std::uint8_t b) { return b == 0; })) {
    set_error(error_out, "The key file is empty (all zeros).");
    return false;
  }
  return true;
}

std::filesystem::path find_wii_key_file(const std::vector<std::filesystem::path>& dirs) {
  for (const auto& d : dirs) {
    if (d.empty()) continue;
    for (const char* name : {"common-key.bin", "common_key.bin", "keys.bin"}) {
      std::error_code ec;
      const auto p = d / name;
      if (std::filesystem::is_regular_file(p, ec)) return p;
    }
  }
  return {};
}

std::unique_ptr<DiscImage> open_disc_image(const std::filesystem::path& path,
                                           const DiscOpenOptions& options,
                                           std::string* error_out) {
  const DiscContainer c = detect_container(path);
  if (c == DiscContainer::Unknown) {
    set_error(error_out, "Unrecognized disc image format (supported: RVZ, WIA, ISO, WBFS, CISO).");
    return nullptr;
  }
  if (c == DiscContainer::Rvz || c == DiscContainer::Wia) {
    auto reader = std::make_unique<RvzReader>();
    if (!reader->open(path, error_out)) return nullptr;
    return reader;
  }
  auto raw = open_raw(path, c, error_out);
  if (!raw) return nullptr;
  auto image = std::make_unique<WiiRawImage>(std::move(raw), c);
  if (!image->load_layout(error_out)) return nullptr;
  if (image->encrypted()) {
    std::filesystem::path key_path = options.key_file;
    if (key_path.empty()) {
      auto dirs = options.key_search_dirs;
      dirs.push_back(path.parent_path());
      key_path = find_wii_key_file(dirs);
    }
    if (key_path.empty()) {
      set_error(error_out, std::string(container_name(c)) +
                               " images are encrypted and need your Wii common key: choose a key file "
                               "(common-key.bin, or BootMii keys.bin from your Wii), or convert the disc to "
                               "RVZ in Dolphin.");
      return nullptr;
    }
    WiiCommonKey key{};
    if (!load_wii_common_key(key_path, key, error_out)) return nullptr;
    if (!image->apply_key(key, error_out)) return nullptr;
  }
  return image;
}

} // namespace mpt::disc
