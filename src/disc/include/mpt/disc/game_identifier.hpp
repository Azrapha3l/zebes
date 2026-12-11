#pragma once

#include "mpt/disc/disc_image.hpp"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

namespace mpt::disc {

enum class ImageFormat {
  Unknown = 0,
  Rvz,
  Wia,
  Iso,
  Dol,
  Wbfs,
  Ciso,
};

enum class TrilogyRegion {
  Unknown = 0,
  NtscU, // R3ME01
  Pal,   // R3MP01
};

struct GameIdentification {
  bool supported = false;
  ImageFormat format = ImageFormat::Unknown;
  TrilogyRegion region = TrilogyRegion::Unknown;
  std::string game_id;
  std::uint8_t disc_number = 0;
  std::uint8_t revision = 0;
  std::string title;
  bool is_wii_disc = false;
  std::string message;
};

GameIdentification identify_disc_header(std::span<const std::uint8_t> header128,
                                        ImageFormat format);

GameIdentification identify_game_file(const std::filesystem::path& path);

} // namespace mpt::disc
