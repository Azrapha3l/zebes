#include "test_harness.hpp"
#include "mpt/disc/dol_image.hpp"
#include "mpt/disc/game_identifier.hpp"
#include "mpt/disc/rel_image.hpp"
#include "mpt/disc/rvz_reader.hpp"
#include "mpt/disc/sha1.hpp"
#include "mpt/memory/endian.hpp"

#include <array>
#include <filesystem>
#include <fstream>
#include <vector>

MPT_TEST(sha1_known_vector) {
  const std::string input = "abc";
  const auto digest = mpt::disc::compute_sha1(
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(input.data()), input.size()));
  const std::array<std::uint8_t, 20> expected = {
      0xA9, 0x99, 0x3E, 0x36, 0x47, 0x06, 0x81, 0x6A, 0xBA, 0x3E,
      0x25, 0x71, 0x78, 0x50, 0xC2, 0x6C, 0x9C, 0xD0, 0xD8, 0x9D};
  MPT_CHECK(digest == expected);
}

MPT_TEST(dol_parse_and_load) {
  std::vector<std::uint8_t> dol_bytes(0x120, 0);
  // text0: offset=0x100, addr=0x80003100, size=0x10
  mpt::mem::write_be32(dol_bytes.data() + 0x00, 0x100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x48, 0x80003100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x90, 0x10u);
  // data0: offset=0x110, addr=0x80004000, size=0x10
  mpt::mem::write_be32(dol_bytes.data() + 0x1C, 0x110u);
  mpt::mem::write_be32(dol_bytes.data() + 0x64, 0x80004000u);
  mpt::mem::write_be32(dol_bytes.data() + 0xAC, 0x10u);
  // bss + entry
  mpt::mem::write_be32(dol_bytes.data() + 0xD8, 0x80005000u);
  mpt::mem::write_be32(dol_bytes.data() + 0xDC, 0x20u);
  mpt::mem::write_be32(dol_bytes.data() + 0xE0, 0x80003100u);

  mpt::mem::write_be32(dol_bytes.data() + 0x100, 0x4E800020u); // blr
  mpt::mem::write_be32(dol_bytes.data() + 0x110, 0x12345678u);

  mpt::disc::DolImage dol;
  std::string err;
  MPT_CHECK(dol.parse(dol_bytes, &err));
  MPT_CHECK_EQ(dol.sections().size(), 2u);
  MPT_CHECK_EQ(dol.entry_point(), 0x80003100u);

  mpt::mem::GuestMemory mem;
  mem.write_u32(0x80005000u, 0xFFFFFFFFu);
  MPT_CHECK(dol.load_into(mem, dol_bytes, &err));
  MPT_CHECK_EQ(mem.read_u32(0x80003100u), 0x4E800020u);
  MPT_CHECK_EQ(mem.read_u32(0x80004000u), 0x12345678u);
  MPT_CHECK_EQ(mem.read_u32(0x80005000u), 0x0u);
}

MPT_TEST(rel_parse_header) {
  std::vector<std::uint8_t> rel_bytes(0x60, 0);
  mpt::mem::write_be32(rel_bytes.data() + 0x00, 7u);    // module_id
  mpt::mem::write_be32(rel_bytes.data() + 0x0C, 2u);    // section_count
  mpt::mem::write_be32(rel_bytes.data() + 0x10, 0x4Cu); // section_info_offset
  mpt::mem::write_be32(rel_bytes.data() + 0x1C, 3u);    // version
  mpt::mem::write_be32(rel_bytes.data() + 0x4C, 0x101u);// sec0 executable
  mpt::mem::write_be32(rel_bytes.data() + 0x50, 0x20u);
  mpt::mem::write_be32(rel_bytes.data() + 0x54, 0x200u);// sec1 data
  mpt::mem::write_be32(rel_bytes.data() + 0x58, 0x40u);

  mpt::disc::RelImage rel;
  MPT_CHECK(rel.parse(rel_bytes));
  MPT_CHECK_EQ(rel.header().module_id, 7u);
  MPT_CHECK_EQ(rel.sections().size(), 2u);
  MPT_CHECK(rel.sections()[0].is_executable());
  MPT_CHECK(!rel.sections()[1].is_executable());
}

MPT_TEST(disc_header_identification_and_invalid_rvz) {
  std::array<std::uint8_t, 0x80> hdr{};
  std::memcpy(hdr.data(), "R3ME01", 6);
  mpt::mem::write_be32(hdr.data() + 0x18, 0x5D1C9EA3u);
  std::memcpy(hdr.data() + 0x20, "Metroid Prime Trilogy", 21);

  const auto id = mpt::disc::identify_disc_header(hdr, mpt::disc::ImageFormat::Rvz);
  MPT_CHECK(id.supported);
  MPT_CHECK_EQ(id.game_id, std::string("R3ME01"));
  MPT_CHECK_EQ(static_cast<int>(id.region), static_cast<int>(mpt::disc::TrilogyRegion::NtscU));

  const auto tmp = std::filesystem::temp_directory_path() / "mpt_corrupt.rvz";
  {
    std::ofstream out(tmp, std::ios::binary);
    out << "BAD!";
  }
  mpt::disc::RvzReader reader;
  std::string err;
  MPT_CHECK(!reader.open(tmp, &err));
  MPT_CHECK(!err.empty());
  std::filesystem::remove(tmp);
}
