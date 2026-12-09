#pragma once

#include "mpt/memory/guest_memory.hpp"
#include "mpt/runtime/ppc_context.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace mpt::rt {

// ---- Condition Register helpers (CR field 0..7; CR0 is top 4 bits 31..28) ----

inline std::uint32_t cr_get_field(const PpcContext& ctx, std::uint32_t crf) noexcept {
  return (ctx.cr >> ((7u - crf) * 4u)) & 0xFu;
}

inline void cr_set_field(PpcContext& ctx, std::uint32_t crf, std::uint32_t nibble) noexcept {
  const std::uint32_t shift = (7u - crf) * 4u;
  ctx.cr = (ctx.cr & ~(0xFu << shift)) | ((nibble & 0xFu) << shift);
}

inline bool cr_get_bit(const PpcContext& ctx, std::uint32_t bit) noexcept {
  return ((ctx.cr >> (31u - bit)) & 1u) != 0;
}

inline void cr_set_bit(PpcContext& ctx, std::uint32_t bit, bool val) noexcept {
  const std::uint32_t mask = 1u << (31u - bit);
  if (val) {
    ctx.cr |= mask;
  } else {
    ctx.cr &= ~mask;
  }
}

inline bool xer_so(const PpcContext& ctx) noexcept {
  return (ctx.xer & 0x80000000u) != 0;
}

inline bool xer_ca(const PpcContext& ctx) noexcept {
  return (ctx.xer & 0x20000000u) != 0;
}

inline void set_xer_ca(PpcContext& ctx, bool ca) noexcept {
  if (ca) {
    ctx.xer |= 0x20000000u;
  } else {
    ctx.xer &= ~0x20000000u;
  }
}

inline void set_xer_ov(PpcContext& ctx, bool ov) noexcept {
  if (ov) {
    ctx.xer |= 0xC0000000u; // OV + sticky SO
  } else {
    ctx.xer &= ~0x40000000u;
  }
}

inline void cr_update_cr0(PpcContext& ctx, std::uint32_t result) noexcept {
  const std::int32_t s = static_cast<std::int32_t>(result);
  std::uint32_t f = xer_so(ctx) ? 1u : 0u;
  if (s < 0) {
    f |= 8u;
  } else if (s > 0) {
    f |= 4u;
  } else {
    f |= 2u;
  }
  cr_set_field(ctx, 0, f);
}

inline void cr_set_s32(PpcContext& ctx, std::uint32_t crf, std::int32_t a, std::int32_t b) noexcept {
  std::uint32_t f = xer_so(ctx) ? 1u : 0u;
  if (a < b) {
    f |= 8u;
  } else if (a > b) {
    f |= 4u;
  } else {
    f |= 2u;
  }
  cr_set_field(ctx, crf, f);
}

inline void cr_set_u32(PpcContext& ctx, std::uint32_t crf, std::uint32_t a, std::uint32_t b) noexcept {
  std::uint32_t f = xer_so(ctx) ? 1u : 0u;
  if (a < b) {
    f |= 8u;
  } else if (a > b) {
    f |= 4u;
  } else {
    f |= 2u;
  }
  cr_set_field(ctx, crf, f);
}

inline void cr_set_f64(PpcContext& ctx, std::uint32_t crf, double a, double b) noexcept {
  std::uint32_t f = 0;
  if (std::isnan(a) || std::isnan(b)) {
    f = 1u;
  } else if (a < b) {
    f = 8u;
  } else if (a > b) {
    f = 4u;
  } else {
    f = 2u;
  }
  cr_set_field(ctx, crf, f);
}

inline void cr_update_cr1(PpcContext& ctx) noexcept {
  cr_set_field(ctx, 1, (ctx.fpscr >> 28) & 0xFu);
}

// ---- Integer & Rotate helpers ----

inline std::uint32_t ppc_mask(std::uint32_t mb, std::uint32_t me) noexcept {
  const std::uint32_t m_start = 0xFFFFFFFFu >> mb;
  const std::uint32_t m_end = 0xFFFFFFFFu << (31u - me);
  return (mb <= me) ? (m_start & m_end) : (m_start | m_end);
}

inline std::uint32_t rlwinm(std::uint32_t rs, std::uint32_t sh, std::uint32_t mb, std::uint32_t me) noexcept {
  return std::rotl(rs, static_cast<int>(sh)) & ppc_mask(mb, me);
}

inline std::uint32_t rlwimi(std::uint32_t ra, std::uint32_t rs, std::uint32_t sh,
                            std::uint32_t mb, std::uint32_t me) noexcept {
  const std::uint32_t m = ppc_mask(mb, me);
  return (std::rotl(rs, static_cast<int>(sh)) & m) | (ra & ~m);
}

inline std::uint32_t add_carry(PpcContext& ctx, std::uint32_t a, std::uint32_t b, std::uint32_t cin = 0) noexcept {
  const std::uint64_t sum = static_cast<std::uint64_t>(a) + b + cin;
  set_xer_ca(ctx, sum > 0xFFFFFFFFULL);
  return static_cast<std::uint32_t>(sum);
}

inline std::uint32_t subf_carry(PpcContext& ctx, std::uint32_t a, std::uint32_t b, std::uint32_t cin = 1) noexcept {
  // Computes (~a) + b + cin
  const std::uint64_t sum = static_cast<std::uint64_t>(~a) + b + cin;
  set_xer_ca(ctx, sum > 0xFFFFFFFFULL);
  return static_cast<std::uint32_t>(sum);
}

inline std::uint32_t sraw_u32(PpcContext& ctx, std::uint32_t rs, std::uint32_t shift) noexcept {
  if (shift >= 32u) {
    const bool neg = (rs & 0x80000000u) != 0;
    set_xer_ca(ctx, neg && rs != 0);
    return neg ? 0xFFFFFFFFu : 0u;
  }
  if (shift == 0u) {
    set_xer_ca(ctx, false);
    return rs;
  }
  const std::int32_t s = static_cast<std::int32_t>(rs);
  const std::uint32_t res = static_cast<std::uint32_t>(s >> shift);
  const std::uint32_t lost = rs & ((1u << shift) - 1u);
  set_xer_ca(ctx, (s < 0) && (lost != 0u));
  return res;
}

inline std::uint32_t mulhw_u32(std::uint32_t a, std::uint32_t b) noexcept {
  const std::int64_t p = static_cast<std::int64_t>(static_cast<std::int32_t>(a)) *
                         static_cast<std::int64_t>(static_cast<std::int32_t>(b));
  return static_cast<std::uint32_t>(static_cast<std::uint64_t>(p) >> 32);
}

inline std::uint32_t mulhwu_u32(std::uint32_t a, std::uint32_t b) noexcept {
  const std::uint64_t p = static_cast<std::uint64_t>(a) * static_cast<std::uint64_t>(b);
  return static_cast<std::uint32_t>(p >> 32);
}

inline std::uint32_t divw_u32(std::uint32_t a, std::uint32_t b) noexcept {
  const std::int32_t sa = static_cast<std::int32_t>(a);
  const std::int32_t sb = static_cast<std::int32_t>(b);
  if (sb == 0 || (sa == INT32_MIN && sb == -1)) {
    return 0;
  }
  return static_cast<std::uint32_t>(sa / sb);
}

inline std::uint32_t divwu_u32(std::uint32_t a, std::uint32_t b) noexcept {
  return b == 0 ? 0u : (a / b);
}

inline std::uint32_t cntlzw_u32(std::uint32_t v) noexcept {
  return static_cast<std::uint32_t>(std::countl_zero(v));
}

// ---- FPU & Paired-Single Quantization Helpers ----

inline double ppc_fsel(double a, double c, double b) noexcept {
  return (a >= 0.0) ? c : b; // -0.0 >= 0.0 is true in IEEE-754
}

inline double ppc_frsp(double a) noexcept {
  return static_cast<double>(static_cast<float>(a));
}

inline double ppc_fres(double a) noexcept {
  const float fa = static_cast<float>(a);
  return static_cast<double>(1.0f / fa);
}

inline double ppc_frsqrte(double a) noexcept {
  return 1.0 / std::sqrt(a);
}

inline std::uint64_t ppc_fctiw(double a) noexcept {
  if (std::isnan(a)) {
    return 0x80000000ULL;
  }
  if (a >= 2147483647.0) {
    return 0x7FFFFFFFULL;
  }
  if (a <= -2147483648.0) {
    return 0x80000000ULL;
  }
  const std::int32_t iv = static_cast<std::int32_t>(std::llrint(a));
  return static_cast<std::uint64_t>(static_cast<std::uint32_t>(iv));
}

inline std::uint64_t ppc_fctiwz(double a) noexcept {
  if (std::isnan(a)) {
    return 0x80000000ULL;
  }
  if (a >= 2147483647.0) {
    return 0x7FFFFFFFULL;
  }
  if (a <= -2147483648.0) {
    return 0x80000000ULL;
  }
  const std::int32_t iv = static_cast<std::int32_t>(a);
  return static_cast<std::uint64_t>(static_cast<std::uint32_t>(iv));
}

inline float gqr_scale_factor(std::uint32_t scale6) noexcept {
  // 6-bit signed exponent (-32..+31)
  const int exp = (scale6 & 0x20u) ? static_cast<int>(scale6 | ~0x3Fu) : static_cast<int>(scale6 & 0x1Fu);
  // 2^exp for exp in -32..31 is a normal float: build it from the exponent bits.
  return std::bit_cast<float>(static_cast<std::uint32_t>(exp + 127) << 23);
}

inline float gqr_dequantize(const mpt::mem::GuestMemory& mem,
                            std::uint32_t addr,
                            std::uint32_t type,
                            std::uint32_t scale) noexcept {
  const float inv_scale = gqr_scale_factor((64u - scale) & 0x3Fu);
  switch (type & 0x7u) {
  case 0: return mem.read_f32(addr); // F32 (unscaled)
  case 4: return static_cast<float>(mem.read_u8(addr)) * inv_scale;
  case 5: return static_cast<float>(mem.read_u16(addr)) * inv_scale;
  case 6: return static_cast<float>(static_cast<std::int8_t>(mem.read_u8(addr))) * inv_scale;
  case 7: return static_cast<float>(static_cast<std::int16_t>(mem.read_u16(addr))) * inv_scale;
  default: return mem.read_f32(addr);
  }
}

inline std::uint32_t gqr_type_size(std::uint32_t type) noexcept {
  switch (type & 0x7u) {
  case 4:
  case 6: return 1u;
  case 5:
  case 7: return 2u;
  default: return 4u;
  }
}

inline void gqr_quantize(mpt::mem::GuestMemory& mem,
                         std::uint32_t addr,
                         float value,
                         std::uint32_t type,
                         std::uint32_t scale) noexcept {
  const float mul = gqr_scale_factor(scale);
  switch (type & 0x7u) {
  case 0:
    mem.write_f32(addr, value);
    break;
  case 4: {
    const float v = std::clamp(value * mul, 0.0f, 255.0f);
    mem.write_u8(addr, static_cast<std::uint8_t>(v));
    break;
  }
  case 5: {
    const float v = std::clamp(value * mul, 0.0f, 65535.0f);
    mem.write_u16(addr, static_cast<std::uint16_t>(v));
    break;
  }
  case 6: {
    const float v = std::clamp(value * mul, -128.0f, 127.0f);
    mem.write_u8(addr, static_cast<std::uint8_t>(static_cast<std::int8_t>(v)));
    break;
  }
  case 7: {
    const float v = std::clamp(value * mul, -32768.0f, 32767.0f);
    mem.write_u16(addr, static_cast<std::uint16_t>(static_cast<std::int16_t>(v)));
    break;
  }
  default:
    mem.write_f32(addr, value);
    break;
  }
}

inline void psq_load(PpcContext& ctx,
                     const mpt::mem::GuestMemory& mem,
                     std::uint32_t frd,
                     std::uint32_t ea,
                     bool w_single,
                     std::uint32_t gqr_idx) noexcept {
  const std::uint32_t gqr = ctx.gqr[gqr_idx & 7u];
  const std::uint32_t type = (gqr >> 16) & 0x7u;
  const std::uint32_t scale = (gqr >> 24) & 0x3Fu;
  const float v0 = gqr_dequantize(mem, ea, type, scale);
  const float v1 = w_single ? 1.0f : gqr_dequantize(mem, ea + gqr_type_size(type), type, scale);
  ctx.fpr[frd].set_ps(static_cast<double>(v0), static_cast<double>(v1));
}

inline void psq_store(PpcContext& ctx,
                      mpt::mem::GuestMemory& mem,
                      std::uint32_t frs,
                      std::uint32_t ea,
                      bool w_single,
                      std::uint32_t gqr_idx) noexcept {
  const std::uint32_t gqr = ctx.gqr[gqr_idx & 7u];
  const std::uint32_t type = gqr & 0x7u;
  const std::uint32_t scale = (gqr >> 8) & 0x3Fu;
  gqr_quantize(mem, ea, static_cast<float>(ctx.fpr[frs].ps0), type, scale);
  if (!w_single) {
    gqr_quantize(mem, ea + gqr_type_size(type), static_cast<float>(ctx.fpr[frs].ps1), type, scale);
  }
}

inline std::uint32_t ppc_read_tbl(PpcContext& ctx) noexcept {
  const std::uint64_t tb =
      ((static_cast<std::uint64_t>(ctx.tbu) << 32) | static_cast<std::uint64_t>(ctx.tbl)) + ctx.tb_read_step;
  ctx.tbl = static_cast<std::uint32_t>(tb & 0xFFFFFFFFULL);
  ctx.tbu = static_cast<std::uint32_t>(tb >> 32);
  return ctx.tbl;
}

// Locked L1 cache DMA (mtspr DMA_L with the trigger bit, bit 1). DMA_U holds the physical memory
// address (bits 31..5) and the length's upper five bits; DMA_L the locked-cache address (bits 31..5),
// the direction (bit 4: 1 = memory -> cache) and the length's lower two bits, in 32-byte lines
// (0 = 128). The transfer completes at once, so the DMA queue is always empty (HID2 DMAQL = 0).
inline void ppc_cache_dma(PpcContext& ctx, mpt::mem::GuestMemory& mem, std::uint32_t dma_l) {
  ctx.dma_l = dma_l & ~3u; // trigger and flush read back as done
  if ((dma_l & 2u) == 0u) {
    return;
  }
  std::uint32_t lines = ((ctx.dma_u & 0x1Fu) << 2) | ((dma_l >> 2) & 3u);
  if (lines == 0u) {
    lines = 128u;
  }
  const std::uint32_t bytes = lines * 32u;
  const std::uint32_t mem_addr = (ctx.dma_u & 0x1FFFFFE0u) | 0x80000000u;
  const std::uint32_t lc_addr = dma_l & ~31u;
  std::uint8_t buf[128u * 32u];
  if ((dma_l & 0x10u) != 0u) {
    mem.read_bytes(mem_addr, buf, bytes);
    mem.write_bytes(lc_addr, buf, bytes);
  } else {
    mem.read_bytes(lc_addr, buf, bytes);
    mem.write_bytes(mem_addr, buf, bytes);
  }
}

inline std::uint32_t ppc_read_tbu(PpcContext& ctx) noexcept {
  (void)ppc_read_tbl(ctx);
  return ctx.tbu;
}

} // namespace mpt::rt
