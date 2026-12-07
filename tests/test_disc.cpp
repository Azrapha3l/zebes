#include "test_harness.hpp"
#include "mpt/disc/dol_image.hpp"
#include "mpt/disc/game_identifier.hpp"
#include "mpt/disc/lfg.hpp"
#include "mpt/disc/rel_image.hpp"
#include "mpt/disc/rso_image.hpp"
#include "mpt/disc/rvz_reader.hpp"
#include "mpt/disc/sha1.hpp"
#include "mpt/disc/wii_fst.hpp"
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

MPT_TEST(lfg_determinism_and_advance) {
  std::array<std::uint8_t, mpt::disc::LaggedFibonacci::kSeedBytes> seed{};
  for (std::size_t i = 0; i < seed.size(); ++i) {
    seed[i] = static_cast<std::uint8_t>((i * 37u + 11u) & 0xFFu);
  }

  mpt::disc::LaggedFibonacci lfg1;
  lfg1.init(seed);
  std::array<std::uint8_t, 512> seq1{};
  lfg1.fill(seq1);

  mpt::disc::LaggedFibonacci lfg2;
  lfg2.init(seed);
  lfg2.advance(256);
  std::array<std::uint8_t, 256> seq2{};
  lfg2.fill(seq2);

  for (std::size_t i = 0; i < 256; ++i) {
    MPT_CHECK_EQ(seq1[256 + i], seq2[i]);
  }
}

MPT_TEST(wii_fst_synthetic_tree) {
  // 4 entries: root(0), dir "fe"(1), file "fe/test.dol"(2), file "boot.txt"(3)
  std::vector<std::uint8_t> fst_buf;
  constexpr std::string_view strs("fe\0test.dol\0boot.txt\0", 21);
  fst_buf.resize(4 * 12 + strs.size(), 0);
  // root
  fst_buf[0] = 1;
  mpt::mem::write_be32(fst_buf.data() + 8, 4u);
  // dir "fe" -> end_idx = 3
  fst_buf[12] = 1;
  mpt::mem::write_be32(fst_buf.data() + 20, 3u);
  // file "test.dol" -> name_off = 3, off = 0x100 (0x400), size = 0x80
  fst_buf[24] = 0;
  fst_buf[27] = 3;
  mpt::mem::write_be32(fst_buf.data() + 28, 0x100u);
  mpt::mem::write_be32(fst_buf.data() + 32, 0x80u);
  // file "boot.txt" -> name_off = 12, off = 0x200 (0x800), size = 0x10
  fst_buf[36] = 0;
  fst_buf[39] = 12;
  mpt::mem::write_be32(fst_buf.data() + 40, 0x200u);
  mpt::mem::write_be32(fst_buf.data() + 44, 0x10u);
  std::memcpy(fst_buf.data() + 48, strs.data(), strs.size());

  mpt::disc::WiiFst fst;
  std::string err;
  MPT_CHECK(fst.parse(fst_buf, 0x3dd00ULL, &err));
  MPT_CHECK_EQ(fst.entries().size(), 3u);
  const auto f1 = fst.find("/FE/TEST.DOL");
  MPT_CHECK(f1.has_value());
  MPT_CHECK(!f1->is_dir);
  MPT_CHECK_EQ(f1->partition_offset, 0x400ULL);
  MPT_CHECK_EQ(f1->size, 0x80u);
}

MPT_TEST(rso_parse_synthetic_header) {
  std::vector<std::uint8_t> rso(0x90, 0);
  mpt::mem::write_be32(rso.data() + 0x08, 1u);    // section_count
  mpt::mem::write_be32(rso.data() + 0x0C, 0x58u); // section_info_offset
  mpt::mem::write_be32(rso.data() + 0x18, 6404u); // version
  mpt::mem::write_be32(rso.data() + 0x40, 0x60u); // export_header_offset
  mpt::mem::write_be32(rso.data() + 0x44, 16u);   // export_header_size
  mpt::mem::write_be32(rso.data() + 0x48, 0x70u); // export_names_offset
  mpt::mem::write_be32(rso.data() + 0x58, 0x80u); // sec0 off
  mpt::mem::write_be32(rso.data() + 0x5C, 0x10u); // sec0 size
  mpt::mem::write_be32(rso.data() + 0x60, 0u);    // export name rel
  mpt::mem::write_be32(rso.data() + 0x64, 0x4u);  // export off
  mpt::mem::write_be32(rso.data() + 0x68, 0u);    // sec idx
  std::memcpy(rso.data() + 0x70, "CreateObj\0", 10);

  mpt::disc::RsoImage img;
  MPT_CHECK(img.parse(rso));
  MPT_CHECK_EQ(img.header().version, 6404u);
  MPT_CHECK_EQ(img.exports().size(), 1u);
  MPT_CHECK_EQ(img.exports()[0].name, std::string("CreateObj"));
}

MPT_TEST(dol_bss_overlapping_sdata_preservation) {
  std::vector<std::uint8_t> dol_bytes(0x110, 0);
  // text0 at 0x80003100
  mpt::mem::write_be32(dol_bytes.data() + 0x00, 0x100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x48, 0x80003100u);
  mpt::mem::write_be32(dol_bytes.data() + 0x90, 0x4u);
  // data0 (.sdata) at 0x80005010 inside bss [0x80005000..0x80005040)
  mpt::mem::write_be32(dol_bytes.data() + 0x1C, 0x104u);
  mpt::mem::write_be32(dol_bytes.data() + 0x64, 0x80005010u);
  mpt::mem::write_be32(dol_bytes.data() + 0xAC, 0x4u);
  mpt::mem::write_be32(dol_bytes.data() + 0xD8, 0x80005000u);
  mpt::mem::write_be32(dol_bytes.data() + 0xDC, 0x40u);
  mpt::mem::write_be32(dol_bytes.data() + 0xE0, 0x80003100u);

  mpt::mem::write_be32(dol_bytes.data() + 0x100, 0x4E800020u);
  mpt::mem::write_be32(dol_bytes.data() + 0x104, 0x3F800000u); // 1.0f

  mpt::disc::DolImage dol;
  std::string err;
  MPT_CHECK(dol.parse(dol_bytes, &err));

  mpt::mem::GuestMemory mem;
  mem.write_u32(0x80005000u, 0xDEADBEEFu);
  mem.write_u32(0x80005020u, 0xCAFEBABEu);
  MPT_CHECK(dol.load_into(mem, dol_bytes, &err));
  MPT_CHECK_EQ(mem.read_u32(0x80005000u), 0x0u);
  MPT_CHECK_EQ(mem.read_u32(0x80005010u), 0x3F800000u);
  MPT_CHECK_EQ(mem.read_u32(0x80005020u), 0x0u);
}
