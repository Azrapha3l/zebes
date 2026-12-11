#include "mpt/disc/aes128.hpp"

#include <cstring>

#if defined(__x86_64__) || defined(_M_X64)
#define MPT_AES_X86 1
#include <immintrin.h>
#if defined(_MSC_VER) && !defined(__clang__)
#include <intrin.h>
#define MPT_AES_TARGET
#else
#include <cpuid.h>
#define MPT_AES_TARGET __attribute__((target("aes,sse2")))
#endif
#endif

namespace mpt::disc {
namespace {

struct Tables {
  std::uint8_t sbox[256];
  std::uint8_t inv_sbox[256];
  Tables() noexcept {
    // S-box from the multiplicative inverse in GF(2^8) and the affine transform (FIPS-197 5.1.1).
    std::uint8_t p = 1, q = 1;
    do {
      p = static_cast<std::uint8_t>(p ^ (p << 1) ^ ((p & 0x80u) ? 0x1Bu : 0u));
      q = static_cast<std::uint8_t>(q ^ (q << 1));
      q = static_cast<std::uint8_t>(q ^ (q << 2));
      q = static_cast<std::uint8_t>(q ^ (q << 4));
      if (q & 0x80u) q = static_cast<std::uint8_t>(q ^ 0x09u);
      auto rotl = [](std::uint8_t x, int s) { return static_cast<std::uint8_t>((x << s) | (x >> (8 - s))); };
      sbox[p] = static_cast<std::uint8_t>(q ^ rotl(q, 1) ^ rotl(q, 2) ^ rotl(q, 3) ^ rotl(q, 4) ^ 0x63u);
    } while (p != 1);
    sbox[0] = 0x63;
    for (int i = 0; i < 256; ++i) inv_sbox[sbox[i]] = static_cast<std::uint8_t>(i);
  }
};

const Tables& tables() noexcept {
  static const Tables t;
  return t;
}

std::uint8_t xtime(std::uint8_t x) noexcept {
  return static_cast<std::uint8_t>((x << 1) ^ ((x & 0x80u) ? 0x1Bu : 0u));
}

std::uint8_t gmul(std::uint8_t a, std::uint8_t b) noexcept {
  std::uint8_t r = 0;
  while (b) {
    if (b & 1u) r ^= a;
    a = xtime(a);
    b >>= 1;
  }
  return r;
}

void encrypt_block_soft(const std::uint8_t* rk, std::uint8_t s[16]) noexcept {
  const auto& t = tables();
  for (int i = 0; i < 16; ++i) s[i] ^= rk[i];
  for (int round = 1; round <= 10; ++round) {
    std::uint8_t u[16];
    for (int i = 0; i < 16; ++i) u[i] = t.sbox[s[i]];
    // ShiftRows: state is column-major (byte i = row i%4, column i/4).
    for (int c = 0; c < 4; ++c)
      for (int r = 0; r < 4; ++r) s[c * 4 + r] = u[((c + r) % 4) * 4 + r];
    if (round != 10) {
      for (int c = 0; c < 4; ++c) {
        std::uint8_t* col = s + c * 4;
        const std::uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
        col[0] = static_cast<std::uint8_t>(xtime(a0) ^ xtime(a1) ^ a1 ^ a2 ^ a3);
        col[1] = static_cast<std::uint8_t>(a0 ^ xtime(a1) ^ xtime(a2) ^ a2 ^ a3);
        col[2] = static_cast<std::uint8_t>(a0 ^ a1 ^ xtime(a2) ^ xtime(a3) ^ a3);
        col[3] = static_cast<std::uint8_t>(xtime(a0) ^ a0 ^ a1 ^ a2 ^ xtime(a3));
      }
    }
    for (int i = 0; i < 16; ++i) s[i] ^= rk[round * 16 + i];
  }
}

void decrypt_block_soft(const std::uint8_t* rk, std::uint8_t s[16]) noexcept {
  const auto& t = tables();
  for (int i = 0; i < 16; ++i) s[i] ^= rk[160 + i];
  for (int round = 9; round >= 0; --round) {
    std::uint8_t u[16];
    // InvShiftRows then InvSubBytes.
    for (int c = 0; c < 4; ++c)
      for (int r = 0; r < 4; ++r) u[((c + r) % 4) * 4 + r] = s[c * 4 + r];
    for (int i = 0; i < 16; ++i) s[i] = static_cast<std::uint8_t>(t.inv_sbox[u[i]] ^ rk[round * 16 + i]);
    if (round != 0) {
      for (int c = 0; c < 4; ++c) {
        std::uint8_t* col = s + c * 4;
        const std::uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
        col[0] = static_cast<std::uint8_t>(gmul(a0, 14) ^ gmul(a1, 11) ^ gmul(a2, 13) ^ gmul(a3, 9));
        col[1] = static_cast<std::uint8_t>(gmul(a0, 9) ^ gmul(a1, 14) ^ gmul(a2, 11) ^ gmul(a3, 13));
        col[2] = static_cast<std::uint8_t>(gmul(a0, 13) ^ gmul(a1, 9) ^ gmul(a2, 14) ^ gmul(a3, 11));
        col[3] = static_cast<std::uint8_t>(gmul(a0, 11) ^ gmul(a1, 13) ^ gmul(a2, 9) ^ gmul(a3, 14));
      }
    }
  }
}

#if defined(MPT_AES_X86)
bool cpu_has_aes() noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
  int info[4] = {};
  __cpuid(info, 1);
  return (info[2] & (1 << 25)) != 0;
#else
  unsigned a = 0, b = 0, c = 0, d = 0;
  if (!__get_cpuid(1, &a, &b, &c, &d)) return false;
  return (c & (1u << 25)) != 0;
#endif
}

MPT_AES_TARGET void cbc_decrypt_aesni(const std::uint8_t* rk, const std::uint8_t* iv, const std::uint8_t* in,
                                      std::uint8_t* out, std::size_t size) noexcept {
  __m128i dk[11];
  dk[0] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rk + 160));
  for (int i = 1; i < 10; ++i) {
    dk[i] = _mm_aesimc_si128(_mm_loadu_si128(reinterpret_cast<const __m128i*>(rk + (10 - i) * 16)));
  }
  dk[10] = _mm_loadu_si128(reinterpret_cast<const __m128i*>(rk));
  __m128i prev = _mm_loadu_si128(reinterpret_cast<const __m128i*>(iv));
  std::size_t off = 0;
  // Four blocks at a time: CBC decryption has no dependency between blocks.
  for (; off + 64 <= size; off += 64) {
    const __m128i c0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + off));
    const __m128i c1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + off + 16));
    const __m128i c2 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + off + 32));
    const __m128i c3 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + off + 48));
    __m128i x0 = _mm_xor_si128(c0, dk[0]), x1 = _mm_xor_si128(c1, dk[0]);
    __m128i x2 = _mm_xor_si128(c2, dk[0]), x3 = _mm_xor_si128(c3, dk[0]);
    for (int i = 1; i < 10; ++i) {
      x0 = _mm_aesdec_si128(x0, dk[i]);
      x1 = _mm_aesdec_si128(x1, dk[i]);
      x2 = _mm_aesdec_si128(x2, dk[i]);
      x3 = _mm_aesdec_si128(x3, dk[i]);
    }
    x0 = _mm_xor_si128(_mm_aesdeclast_si128(x0, dk[10]), prev);
    x1 = _mm_xor_si128(_mm_aesdeclast_si128(x1, dk[10]), c0);
    x2 = _mm_xor_si128(_mm_aesdeclast_si128(x2, dk[10]), c1);
    x3 = _mm_xor_si128(_mm_aesdeclast_si128(x3, dk[10]), c2);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + off), x0);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + off + 16), x1);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + off + 32), x2);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + off + 48), x3);
    prev = c3;
  }
  for (; off < size; off += 16) {
    const __m128i c = _mm_loadu_si128(reinterpret_cast<const __m128i*>(in + off));
    __m128i x = _mm_xor_si128(c, dk[0]);
    for (int i = 1; i < 10; ++i) x = _mm_aesdec_si128(x, dk[i]);
    x = _mm_xor_si128(_mm_aesdeclast_si128(x, dk[10]), prev);
    _mm_storeu_si128(reinterpret_cast<__m128i*>(out + off), x);
    prev = c;
  }
}
#endif

bool g_force_software = false;

} // namespace

Aes128::Aes128(const Key& key) noexcept {
  const auto& t = tables();
  std::memcpy(m_round_keys.data(), key.data(), 16);
  std::uint8_t rcon = 1;
  for (int i = 16; i < 176; i += 4) {
    std::uint8_t w[4] = {m_round_keys[i - 4], m_round_keys[i - 3], m_round_keys[i - 2], m_round_keys[i - 1]};
    if (i % 16 == 0) {
      const std::uint8_t first = w[0];
      w[0] = static_cast<std::uint8_t>(t.sbox[w[1]] ^ rcon);
      w[1] = t.sbox[w[2]];
      w[2] = t.sbox[w[3]];
      w[3] = t.sbox[first];
      rcon = xtime(rcon);
    }
    for (int j = 0; j < 4; ++j) m_round_keys[i + j] = static_cast<std::uint8_t>(m_round_keys[i - 16 + j] ^ w[j]);
  }
}

void Aes128::force_software(bool on) noexcept { g_force_software = on; }

bool Aes128::hardware_accelerated() noexcept {
#if defined(MPT_AES_X86)
  static const bool has = cpu_has_aes();
  return has && !g_force_software;
#else
  return false;
#endif
}

void Aes128::cbc_decrypt(const Block& iv, const std::uint8_t* in, std::uint8_t* out, std::size_t size) const noexcept {
#if defined(MPT_AES_X86)
  if (hardware_accelerated()) {
    cbc_decrypt_aesni(m_round_keys.data(), iv.data(), in, out, size);
    return;
  }
#endif
  std::uint8_t prev[16];
  std::memcpy(prev, iv.data(), 16);
  for (std::size_t off = 0; off + 16 <= size; off += 16) {
    std::uint8_t c[16], s[16];
    std::memcpy(c, in + off, 16);
    std::memcpy(s, c, 16);
    decrypt_block_soft(m_round_keys.data(), s);
    for (int i = 0; i < 16; ++i) out[off + i] = static_cast<std::uint8_t>(s[i] ^ prev[i]);
    std::memcpy(prev, c, 16);
  }
}

void Aes128::cbc_encrypt(const Block& iv, const std::uint8_t* in, std::uint8_t* out, std::size_t size) const noexcept {
  std::uint8_t prev[16];
  std::memcpy(prev, iv.data(), 16);
  for (std::size_t off = 0; off + 16 <= size; off += 16) {
    std::uint8_t s[16];
    for (int i = 0; i < 16; ++i) s[i] = static_cast<std::uint8_t>(in[off + i] ^ prev[i]);
    encrypt_block_soft(m_round_keys.data(), s);
    std::memcpy(out + off, s, 16);
    std::memcpy(prev, s, 16);
  }
}

} // namespace mpt::disc
