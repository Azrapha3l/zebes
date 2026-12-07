#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace mpt::disc {

// Lagged Fibonacci PRNG (j=32, k=521, XOR) used to reconstruct GameCube/Wii junk padding
// in RVZ-packed blocks as documented in Dolphin's WiaAndRvz specification.
class LaggedFibonacci {
public:
  static constexpr std::size_t kSeedWords = 17;
  static constexpr std::size_t kSeedBytes = kSeedWords * sizeof(std::uint32_t);
  static constexpr std::size_t kBufferWords = 521;

  void init(std::span<const std::uint8_t, kSeedBytes> seed_be) noexcept;
  void advance(std::size_t byte_count) noexcept;
  void fill(std::span<std::uint8_t> out) noexcept;

private:
  void step_buffer() noexcept;

  std::array<std::uint32_t, kBufferWords> m_buf{};
  std::size_t m_pos_bytes = 0;
};

} // namespace mpt::disc
