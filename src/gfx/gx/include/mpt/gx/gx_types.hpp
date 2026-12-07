#pragma once

#include <array>
#include <cstdint>

namespace mpt::gx {

constexpr std::uint32_t kMaxTevStages = 16;
constexpr std::uint32_t kMaxTexMaps = 8;
constexpr std::uint32_t kMaxTexCoords = 8;
constexpr std::uint32_t kMaxLights = 8;

enum class GxTexFormat : std::uint8_t {
  I4 = 0x0,
  I8 = 0x1,
  IA4 = 0x2,
  IA8 = 0x3,
  RGB565 = 0x4,
  RGB5A3 = 0x5,
  RGBA8 = 0x6,
  C4 = 0x8,
  C8 = 0x9,
  C14X2 = 0xA,
  CMPR = 0xE,
};

enum class GxBlendMode : std::uint8_t {
  None = 0,
  Blend = 1,
  Logic = 2,
  Subtract = 3,
};

enum class GxCompare : std::uint8_t {
  Never = 0,
  Less = 1,
  Equal = 2,
  LEqual = 3,
  Greater = 4,
  NEqual = 5,
  GEqual = 6,
  Always = 7,
};

// Compact portable shader key (contains zero proprietary Nintendo code/assets).
struct GxShaderKey {
  std::uint8_t num_tev_stages = 1;
  std::uint8_t num_ind_stages = 0;
  std::uint8_t num_color_chans = 1;
  std::uint8_t num_tex_gens = 0;
  bool alpha_test_enabled = false;
  bool fog_enabled = false;
  std::uint16_t flags = 0;
  std::array<std::uint64_t, kMaxTevStages> tev_stage_packed{};

  std::uint64_t hash() const noexcept;
};

} // namespace mpt::gx
