#include "mpt/disc/lfg.hpp"
#include "mpt/memory/endian.hpp"

#include <algorithm>

namespace mpt::disc {

void LaggedFibonacci::step_buffer() noexcept {
  for (std::size_t i = 0; i < 32; ++i) {
    m_buf[i] ^= m_buf[i + kBufferWords - 32];
  }
  for (std::size_t i = 32; i < kBufferWords; ++i) {
    m_buf[i] ^= m_buf[i - 32];
  }
}

void LaggedFibonacci::init(std::span<const std::uint8_t, kSeedBytes> seed_be) noexcept {
  for (std::size_t i = 0; i < kSeedWords; ++i) {
    m_buf[i] = mpt::mem::read_be32(seed_be.data() + i * 4);
  }
  for (std::size_t i = kSeedWords; i < kBufferWords; ++i) {
    m_buf[i] = (m_buf[i - 17] << 23) ^ (m_buf[i - 16] >> 9) ^ m_buf[i - 1];
  }
  for (int r = 0; r < 4; ++r) {
    step_buffer();
  }
  m_pos_bytes = 0;
}

void LaggedFibonacci::advance(std::size_t byte_count) noexcept {
  constexpr std::size_t kBufBytes = kBufferWords * 4;
  m_pos_bytes += byte_count;
  while (m_pos_bytes >= kBufBytes) {
    step_buffer();
    m_pos_bytes -= kBufBytes;
  }
}

void LaggedFibonacci::fill(std::span<std::uint8_t> out) noexcept {
  constexpr std::size_t kBufBytes = kBufferWords * 4;
  std::size_t written = 0;
  while (written < out.size()) {
    if (m_pos_bytes >= kBufBytes) {
      step_buffer();
      m_pos_bytes = 0;
    }
    const std::size_t word_idx = m_pos_bytes / 4;
    const std::size_t byte_in_word = m_pos_bytes % 4;
    const std::uint32_t w = m_buf[word_idx];
    // Per WiaAndRvz.md: MSB-first with (w >> 18) for byte 1 on hardware LFG output.
    const std::uint8_t bytes[4] = {
        static_cast<std::uint8_t>((w >> 24) & 0xFFu),
        static_cast<std::uint8_t>((w >> 18) & 0xFFu),
        static_cast<std::uint8_t>((w >> 8) & 0xFFu),
        static_cast<std::uint8_t>(w & 0xFFu),
    };
    const std::size_t take = std::min(4 - byte_in_word, out.size() - written);
    for (std::size_t i = 0; i < take; ++i) {
      out[written + i] = bytes[byte_in_word + i];
    }
    written += take;
    m_pos_bytes += take;
  }
}

} // namespace mpt::disc
