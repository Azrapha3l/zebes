#include "test_harness.hpp"
#include "mpt/memory/endian.hpp"
#include "mpt/memory/guest_memory.hpp"

#include <array>

MPT_TEST(endian_roundtrip) {
  std::array<std::uint8_t, 8> buf{};
  mpt::mem::write_be16(buf.data(), 0x1234u);
  MPT_CHECK_EQ(buf[0], 0x12u);
  MPT_CHECK_EQ(buf[1], 0x34u);
  MPT_CHECK_EQ(mpt::mem::read_be16(buf.data()), 0x1234u);

  mpt::mem::write_be32(buf.data(), 0xDEADBEEFu);
  MPT_CHECK_EQ(buf[0], 0xDEu);
  MPT_CHECK_EQ(buf[3], 0xEFu);
  MPT_CHECK_EQ(mpt::mem::read_be32(buf.data()), 0xDEADBEEFu);

  mpt::mem::write_be64(buf.data(), 0x0123456789ABCDEFULL);
  MPT_CHECK_EQ(buf[0], 0x01u);
  MPT_CHECK_EQ(buf[7], 0xEFu);
  MPT_CHECK_EQ(mpt::mem::read_be64(buf.data()), 0x0123456789ABCDEFULL);

  mpt::mem::write_bef32(buf.data(), -12.5f);
  MPT_CHECK_NEAR(mpt::mem::read_bef32(buf.data()), -12.5f, 1e-6f);

  mpt::mem::write_bef64(buf.data(), 3.14159265358979);
  MPT_CHECK(mpt::mem::read_bef64(buf.data()) == 3.14159265358979);
}

MPT_TEST(guest_memory_regions_and_mmio) {
  mpt::mem::GuestMemory mem;

  // MEM1 cached vs uncached aliasing
  mem.write_u32(0x80001000u, 0xCAFEBABEu);
  MPT_CHECK_EQ(mem.read_u32(0xC0001000u), 0xCAFEBABEu);
  MPT_CHECK_EQ(mem.read_u32(0x00001000u), 0xCAFEBABEu);

  // MEM2 cached vs uncached aliasing
  mem.write_f32(0x90002000u, 42.25f);
  MPT_CHECK_NEAR(mem.read_f32(0xD0002000u), 42.25f, 1e-6f);
  MPT_CHECK_NEAR(mem.read_f32(0x10002000u), 42.25f, 1e-6f);

  // Locked cache
  mem.write_u16(0xE0003FFEu, 0xABCDu);
  MPT_CHECK_EQ(mem.read_u16(0xE0003FFEu), 0xABCDu);

  // Out-of-bounds rejection
  MPT_CHECK(mem.translate_ram(0x81800000u, 4) == nullptr);
  MPT_CHECK(mem.translate_ram(0x94000000u, 4) == nullptr);
  MPT_CHECK(mem.translate_ram(0xE0004000u, 4) == nullptr);

  // MMIO dispatch
  std::uint32_t captured_wgp = 0;
  mem.register_mmio(mpt::mem::MmioHandler{
      .range_start = mpt::mem::GuestMemory::kWgpAddress,
      .range_size = 4,
      .read_fn = [](std::uint32_t, std::uint32_t) -> std::uint32_t { return 0x55AA55AAu; },
      .write_fn = [&captured_wgp](std::uint32_t, std::uint32_t, std::uint32_t v) {
        captured_wgp = v;
      },
  });
  mem.write_u32(mpt::mem::GuestMemory::kWgpAddress, 0x11223344u);
  MPT_CHECK_EQ(captured_wgp, 0x11223344u);
  MPT_CHECK_EQ(mem.read_u32(mpt::mem::GuestMemory::kWgpAddress), 0x55AA55AAu);
}
