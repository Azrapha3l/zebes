#pragma once

#include <bit>
#include <cstdint>
#include <cstring>

namespace mpt::mem {

inline std::uint16_t read_be16(const void* ptr) noexcept {
  std::uint16_t raw = 0;
  std::memcpy(&raw, ptr, sizeof(raw));
  if constexpr (std::endian::native == std::endian::little) {
    return std::byteswap(raw);
  }
  return raw;
}

inline std::uint32_t read_be32(const void* ptr) noexcept {
  std::uint32_t raw = 0;
  std::memcpy(&raw, ptr, sizeof(raw));
  if constexpr (std::endian::native == std::endian::little) {
    return std::byteswap(raw);
  }
  return raw;
}

inline std::uint64_t read_be64(const void* ptr) noexcept {
  std::uint64_t raw = 0;
  std::memcpy(&raw, ptr, sizeof(raw));
  if constexpr (std::endian::native == std::endian::little) {
    return std::byteswap(raw);
  }
  return raw;
}

inline void write_be16(void* ptr, std::uint16_t value) noexcept {
  const std::uint16_t raw = (std::endian::native == std::endian::little) ? std::byteswap(value) : value;
  std::memcpy(ptr, &raw, sizeof(raw));
}

inline void write_be32(void* ptr, std::uint32_t value) noexcept {
  const std::uint32_t raw = (std::endian::native == std::endian::little) ? std::byteswap(value) : value;
  std::memcpy(ptr, &raw, sizeof(raw));
}

inline void write_be64(void* ptr, std::uint64_t value) noexcept {
  const std::uint64_t raw = (std::endian::native == std::endian::little) ? std::byteswap(value) : value;
  std::memcpy(ptr, &raw, sizeof(raw));
}

inline float read_bef32(const void* ptr) noexcept {
  return std::bit_cast<float>(read_be32(ptr));
}

inline double read_bef64(const void* ptr) noexcept {
  return std::bit_cast<double>(read_be64(ptr));
}

inline void write_bef32(void* ptr, float value) noexcept {
  write_be32(ptr, std::bit_cast<std::uint32_t>(value));
}

inline void write_bef64(void* ptr, double value) noexcept {
  write_be64(ptr, std::bit_cast<std::uint64_t>(value));
}

} // namespace mpt::mem
