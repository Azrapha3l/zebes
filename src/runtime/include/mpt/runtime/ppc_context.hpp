#pragma once

#include <array>
#include <bit>
#include <cstdint>

namespace mpt::rt {

// Broadway 750CL floating-point register: holds two 64-bit IEEE-754 lanes (ps0/ps1).
// Scalar FP64 instructions access `ps0`; scalar single-precision instructions replicate
// into both `ps0` and `ps1` when HID2.PSE is active.
struct PpcFpr {
  double ps0 = 0.0;
  double ps1 = 0.0;

  double d() const noexcept { return ps0; }
  void set_d(double v) noexcept { ps0 = v; }
  void set_s(float v) noexcept {
    const double dv = static_cast<double>(v);
    ps0 = dv;
    ps1 = dv;
  }
  void set_ps(double a, double b) noexcept {
    ps0 = a;
    ps1 = b;
  }

  std::uint64_t ps0_u64() const noexcept { return std::bit_cast<std::uint64_t>(ps0); }
  std::uint64_t ps1_u64() const noexcept { return std::bit_cast<std::uint64_t>(ps1); }
  void set_ps0_u64(std::uint64_t bits) noexcept { ps0 = std::bit_cast<double>(bits); }
  void set_ps1_u64(std::uint64_t bits) noexcept { ps1 = std::bit_cast<double>(bits); }
};

struct PpcContext {
  std::array<std::uint32_t, 32> gpr{};
  std::array<PpcFpr, 32> fpr{};

  std::uint32_t cr = 0;    // CR0..CR7 packed big-endian (CR0 in bits 31..28)
  std::uint32_t xer = 0;   // SO (bit 31), OV (bit 30), CA (bit 29), byte count (bits 6..0)
  std::uint32_t lr = 0;
  std::uint32_t ctr = 0;
  std::uint32_t fpscr = 0;
  std::array<std::uint32_t, 8> gqr{};
  std::uint32_t hid2 = 0xA0000000u; // LSQE (bit 31) + PSE (bit 29)
  std::uint32_t msr = 0x00002032u;  // FP + IR + DR + RI
  std::uint32_t pc = 0;

  std::array<std::uint32_t, 4> sprg{};
  std::uint32_t srr0 = 0;
  std::uint32_t srr1 = 0;
  std::uint32_t dec = 0x7FFFFFFFu;
  std::uint32_t tbl = 0;
  std::uint32_t tbu = 0;

  // Reservation state for lwarx / stwcx.
  std::uint32_t reserve_addr = 0;
  bool reserve_valid = false;

  // Timebase ticks added per mftb read. 64 keeps deterministic runs moving through busy-waits;
  // the real-time clock sets 1 and raises TB to host time itself (see GuestClock).
  std::uint32_t tb_read_step = 64;

  // Locked-cache DMA registers (SPR 922 DMA_U, 923 DMA_L); see ppc_cache_dma.
  std::uint32_t dma_u = 0;
  std::uint32_t dma_l = 0;
};

} // namespace mpt::rt
