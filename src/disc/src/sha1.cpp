#include "mpt/disc/sha1.hpp"

#include <bit>
#include <cstring>

namespace mpt::disc {

Sha1Digest compute_sha1(std::span<const std::uint8_t> data) noexcept {
  std::uint32_t h0 = 0x67452301u;
  std::uint32_t h1 = 0xEFCDAB89u;
  std::uint32_t h2 = 0x98BADCFEu;
  std::uint32_t h3 = 0x10325476u;
  std::uint32_t h4 = 0xC3D2E1F0u;

  auto process_block = [&](const std::uint8_t* block) {
    std::uint32_t w[80]{};
    for (int i = 0; i < 16; ++i) {
      const int idx = i * 4;
      w[i] = (static_cast<std::uint32_t>(block[idx]) << 24) |
             (static_cast<std::uint32_t>(block[idx + 1]) << 16) |
             (static_cast<std::uint32_t>(block[idx + 2]) << 8) |
             static_cast<std::uint32_t>(block[idx + 3]);
    }
    for (int i = 16; i < 80; ++i) {
      w[i] = std::rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    std::uint32_t a = h0, b = h1, c = h2, d = h3, e = h4;
    for (int i = 0; i < 80; ++i) {
      std::uint32_t f = 0, k = 0;
      if (i < 20) {
        f = (b & c) | ((~b) & d);
        k = 0x5A827999u;
      } else if (i < 40) {
        f = b ^ c ^ d;
        k = 0x6ED9EBA1u;
      } else if (i < 60) {
        f = (b & c) | (b & d) | (c & d);
        k = 0x8F1BBCDCu;
      } else {
        f = b ^ c ^ d;
        k = 0xCA62C1D6u;
      }
      const std::uint32_t temp = std::rotl(a, 5) + f + e + k + w[i];
      e = d;
      d = c;
      c = std::rotl(b, 30);
      b = a;
      a = temp;
    }

    h0 += a;
    h1 += b;
    h2 += c;
    h3 += d;
    h4 += e;
  };

  std::size_t offset = 0;
  while (offset + 64 <= data.size()) {
    process_block(data.data() + offset);
    offset += 64;
  }

  std::uint8_t tail[128]{};
  const std::size_t rem = data.size() - offset;
  if (rem > 0) {
    std::memcpy(tail, data.data() + offset, rem);
  }
  tail[rem] = 0x80u;
  const std::size_t total_blocks = (rem + 1 + 8 > 64) ? 2 : 1;
  const std::uint64_t bit_len = static_cast<std::uint64_t>(data.size()) * 8ULL;
  const std::size_t len_off = total_blocks * 64 - 8;
  for (int i = 0; i < 8; ++i) {
    tail[len_off + i] = static_cast<std::uint8_t>((bit_len >> ((7 - i) * 8)) & 0xFFu);
  }
  for (std::size_t b = 0; b < total_blocks; ++b) {
    process_block(tail + b * 64);
  }

  Sha1Digest out{};
  const std::uint32_t hs[5] = {h0, h1, h2, h3, h4};
  for (int i = 0; i < 5; ++i) {
    out[i * 4 + 0] = static_cast<std::uint8_t>((hs[i] >> 24) & 0xFFu);
    out[i * 4 + 1] = static_cast<std::uint8_t>((hs[i] >> 16) & 0xFFu);
    out[i * 4 + 2] = static_cast<std::uint8_t>((hs[i] >> 8) & 0xFFu);
    out[i * 4 + 3] = static_cast<std::uint8_t>(hs[i] & 0xFFu);
  }
  return out;
}

} // namespace mpt::disc
