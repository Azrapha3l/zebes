#include "mpt/gx/gx_types.hpp"

#include <cstring>

namespace mpt::gx {

std::uint64_t GxShaderKey::hash() const noexcept {
  // FNV-1a 64-bit over raw deterministic fields.
  std::uint64_t h = 0xcbf29ce484222325ULL;
  auto mix = [&h](const void* data, std::size_t size) {
    const auto* bytes = static_cast<const std::uint8_t*>(data);
    for (std::size_t i = 0; i < size; ++i) {
      h ^= bytes[i];
      h *= 0x100000001b3ULL;
    }
  };
  mix(&num_tev_stages, sizeof(num_tev_stages));
  mix(&num_ind_stages, sizeof(num_ind_stages));
  mix(&num_color_chans, sizeof(num_color_chans));
  mix(&num_tex_gens, sizeof(num_tex_gens));
  mix(&alpha_test_enabled, sizeof(alpha_test_enabled));
  mix(&fog_enabled, sizeof(fog_enabled));
  mix(&flags, sizeof(flags));
  const std::size_t stages = num_tev_stages <= kMaxTevStages ? num_tev_stages : kMaxTevStages;
  if (stages > 0) {
    mix(tev_stage_packed.data(), stages * sizeof(std::uint64_t));
  }
  return h;
}

} // namespace mpt::gx
