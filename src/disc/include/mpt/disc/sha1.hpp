#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace mpt::disc {

using Sha1Digest = std::array<std::uint8_t, 20>;

Sha1Digest compute_sha1(std::span<const std::uint8_t> data) noexcept;

} // namespace mpt::disc
