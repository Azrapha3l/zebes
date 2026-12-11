#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace mpt::disc {

// AES-128 in CBC mode (FIPS-197), used to read encrypted Wii partitions. Decryption uses
// the CPU's AES instructions when present. `size` must be a multiple of 16; `in` and `out`
// may be the same buffer.
class Aes128 {
public:
  using Key = std::array<std::uint8_t, 16>;
  using Block = std::array<std::uint8_t, 16>;

  explicit Aes128(const Key& key) noexcept;

  void cbc_decrypt(const Block& iv, const std::uint8_t* in, std::uint8_t* out, std::size_t size) const noexcept;
  void cbc_encrypt(const Block& iv, const std::uint8_t* in, std::uint8_t* out, std::size_t size) const noexcept;

  static bool hardware_accelerated() noexcept;
  // Tests: run the portable code even on CPUs with AES instructions.
  static void force_software(bool on) noexcept;

private:
  std::array<std::uint8_t, 176> m_round_keys{}; // 11 round keys, encryption order
};

} // namespace mpt::disc
