#include "mpt/disc/game_identifier.hpp"
#include "mpt/disc/dol_image.hpp"
#include "mpt/memory/endian.hpp"

#include <cctype>
#include <fstream>
#include <vector>

namespace mpt::disc {
namespace {

constexpr std::uint32_t kWiiDiscMagic = 0x5D1C9EA3u;
constexpr std::uint32_t kGcDiscMagic = 0xC2339F3Du;

std::string clean_ascii(std::span<const std::uint8_t> bytes) {
  std::string out;
  for (std::uint8_t b : bytes) {
    if (b == 0) {
      break;
    }
    if (std::isprint(b)) {
      out.push_back(static_cast<char>(b));
    }
  }
  return out;
}

} // namespace

GameIdentification identify_disc_header(std::span<const std::uint8_t> header128,
                                        ImageFormat format) {
  GameIdentification id{};
  id.format = format;

  if (header128.size() < 0x60) {
    id.message = "Disc header smaller than 96 bytes.";
    return id;
  }

  id.game_id = clean_ascii(header128.subspan(0, 6));
  id.disc_number = header128[6];
  id.revision = header128[7];
  id.title = clean_ascii(header128.subspan(0x20, 0x40));

  const std::uint32_t wii_magic = mpt::mem::read_be32(header128.data() + 0x18);
  const std::uint32_t gc_magic = mpt::mem::read_be32(header128.data() + 0x1C);
  id.is_wii_disc = (wii_magic == kWiiDiscMagic);

  if (wii_magic != kWiiDiscMagic && gc_magic != kGcDiscMagic) {
    id.message = "Missing Wii/GameCube disc magic word.";
    return id;
  }

  if (!id.is_wii_disc) {
    id.message = "GameCube image detected (" + id.game_id +
                 "); Wii Metroid Prime Trilogy image is required.";
    return id;
  }

  if (id.game_id == "R3ME01") {
    id.supported = true;
    id.region = TrilogyRegion::NtscU;
    id.message = "Supported: Metroid Prime Trilogy (USA / NTSC-U).";
  } else if (id.game_id == "R3MP01") {
    id.supported = true;
    id.region = TrilogyRegion::Pal;
    id.message = "Identified: Metroid Prime Trilogy (EUR / PAL - secondary support target).";
  } else {
    id.supported = false;
    id.message = "Unsupported Wii title ID: " + id.game_id + " (" + id.title + ").";
  }
  return id;
}

GameIdentification identify_game_file(const std::filesystem::path& path) {
  GameIdentification id{};
  std::ifstream f(path, std::ios::binary);
  if (!f.is_open()) {
    id.message = "Could not open file: " + path.string();
    return id;
  }

  std::array<std::uint8_t, 0x80> head{};
  f.read(reinterpret_cast<char*>(head.data()), static_cast<std::streamsize>(head.size()));
  const auto bytes_read = static_cast<std::size_t>(f.gcount());
  if (bytes_read < 4) {
    id.message = "File is too small to identify.";
    return id;
  }

  const std::uint32_t magic = mpt::mem::read_be32(head.data());
  if (magic == 0x52565A01u || magic == 0x57494101u) {
    f.close();
    RvzReader reader;
    std::string err;
    if (!reader.open(path, &err)) {
      id.format = (magic == 0x52565A01u) ? ImageFormat::Rvz : ImageFormat::Wia;
      id.message = err;
      return id;
    }
    return identify_disc_header(reader.metadata().disc_header,
                                reader.metadata().is_rvz ? ImageFormat::Rvz : ImageFormat::Wia);
  }

  if (bytes_read >= 0x60) {
    const std::uint32_t wii_magic = mpt::mem::read_be32(head.data() + 0x18);
    const std::uint32_t gc_magic = mpt::mem::read_be32(head.data() + 0x1C);
    if (wii_magic == kWiiDiscMagic || gc_magic == kGcDiscMagic) {
      return identify_disc_header(head, ImageFormat::Iso);
    }
  }

  // Fallback check: DOL executable
  f.seekg(0, std::ios::end);
  const auto file_size = static_cast<std::size_t>(f.tellg());
  if (file_size >= DolImage::kHeaderSize && file_size <= 32u * 1024u * 1024u) {
    f.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> dol_bytes(file_size);
    f.read(reinterpret_cast<char*>(dol_bytes.data()), static_cast<std::streamsize>(file_size));
    DolImage dol;
    std::string err;
    if (dol.parse(dol_bytes, &err)) {
      id.supported = true;
      id.format = ImageFormat::Dol;
      id.title = path.filename().string();
      id.message = "Valid Wii/GC DOL executable.";
      return id;
    }
  }

  id.message = "Unrecognized disc image or executable format.";
  return id;
}

} // namespace mpt::disc
