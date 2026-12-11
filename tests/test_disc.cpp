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

#include <algorithm>
#include <array>
#include <cstring>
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

// ---- Encrypted Wii disc images (ISO / WBFS / CISO) ----------------------------------------
// The images below are made with a made-up common key: the project never contains the real one.
#include "mpt/disc/aes128.hpp"
#include "mpt/disc/disc_image.hpp"

namespace {

using mpt::disc::Aes128;

std::vector<std::uint8_t> hex_bytes(const char* hex) {
  std::vector<std::uint8_t> out;
  for (std::size_t i = 0; hex[i] && hex[i + 1]; i += 2) {
    out.push_back(static_cast<std::uint8_t>(std::stoi(std::string(hex + i, 2), nullptr, 16)));
  }
  return out;
}

constexpr std::uint64_t kPartOffset = 0x50000;
constexpr std::uint64_t kPartDataOffset = 0x20000;
constexpr std::uint64_t kClusters = 3;

const Aes128::Key kFakeCommonKey = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                                    0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xF0, 0x01};

// Decrypted partition data: a boot header with the Wii magic, then a counting pattern.
std::vector<std::uint8_t> plain_partition_data() {
  std::vector<std::uint8_t> p(kClusters * 0x7C00);
  for (std::size_t i = 0; i < p.size(); ++i) p[i] = static_cast<std::uint8_t>(i * 7u + (i >> 9));
  std::memcpy(p.data(), "R3ME01", 6);
  mpt::mem::write_be32(p.data() + 0x18, 0x5D1C9EA3u);
  return p;
}

// A raw encrypted Wii disc with one game partition, as an ISO would store it.
std::vector<std::uint8_t> make_encrypted_iso(const Aes128::Key& common_key) {
  std::vector<std::uint8_t> iso(kPartOffset + kPartDataOffset + kClusters * 0x8000, 0);
  std::memcpy(iso.data(), "R3ME01", 6);
  std::memcpy(iso.data() + 0x20, "METROID PRIME TRILOGY", 21);
  mpt::mem::write_be32(iso.data() + 0x18, 0x5D1C9EA3u);
  mpt::mem::write_be32(iso.data() + 0x40000, 1u);                // group 0: one partition
  mpt::mem::write_be32(iso.data() + 0x40004, 0x40020u >> 2);     // table offset
  mpt::mem::write_be32(iso.data() + 0x40020, static_cast<std::uint32_t>(kPartOffset >> 2));
  mpt::mem::write_be32(iso.data() + 0x40024, 0u);                // type 0: game

  std::uint8_t* part = iso.data() + kPartOffset;
  const std::uint8_t title_id[8] = {0x00, 0x01, 0x00, 0x00, 'R', '3', 'M', 'E'};
  std::memcpy(part + 0x1DC, title_id, 8);
  part[0x1F1] = 0; // common key index
  const Aes128::Key title_key = {0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7,
                                 0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF};
  Aes128::Block iv{};
  std::memcpy(iv.data(), title_id, 8);
  Aes128(common_key).cbc_encrypt(iv, title_key.data(), part + 0x1BF, 16);
  mpt::mem::write_be32(part + 0x2B8, static_cast<std::uint32_t>(kPartDataOffset >> 2));
  mpt::mem::write_be32(part + 0x2BC, static_cast<std::uint32_t>((kClusters * 0x8000) >> 2));

  const auto plain = plain_partition_data();
  const Aes128 aes(title_key);
  for (std::uint64_t c = 0; c < kClusters; ++c) {
    std::uint8_t* cluster = part + kPartDataOffset + c * 0x8000;
    for (int i = 0; i < 0x400; ++i) cluster[i] = static_cast<std::uint8_t>(i * 13 + c); // hash block
    Aes128::Block civ{};
    std::memcpy(civ.data(), cluster + 0x3D0, 16);
    aes.cbc_encrypt(civ, plain.data() + c * 0x7C00, cluster + 0x400, 0x7C00);
  }
  return iso;
}

void write_file(const std::filesystem::path& p, const std::uint8_t* data, std::size_t n) {
  std::ofstream f(p, std::ios::binary | std::ios::trunc);
  f.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(n));
}

void write_file(const std::filesystem::path& p, const std::vector<std::uint8_t>& v) {
  write_file(p, v.data(), v.size());
}

std::filesystem::path fresh_dir(const char* name) {
  const auto d = std::filesystem::temp_directory_path() / name;
  std::error_code ec;
  std::filesystem::remove_all(d, ec);
  std::filesystem::create_directories(d);
  return d;
}

bool image_reads_back(mpt::disc::DiscImage& img) {
  const auto plain = plain_partition_data();
  if (img.partition_data_size(img.game_partition_index()) != plain.size()) return false;
  std::vector<std::uint8_t> got(0x200);
  // Across the first cluster boundary.
  if (!img.read_partition_data(img.game_partition_index(), 0x7B00, got.data(), got.size())) return false;
  if (std::memcmp(got.data(), plain.data() + 0x7B00, got.size()) != 0) return false;
  std::vector<std::uint8_t> all(plain.size());
  if (!img.read_partition_data(img.game_partition_index(), 0, all.data(), all.size())) return false;
  return all == plain;
}

} // namespace

MPT_TEST(aes128_fips197_vector_and_cbc) {
  const auto key = hex_bytes("000102030405060708090a0b0c0d0e0f");
  const auto pt = hex_bytes("00112233445566778899aabbccddeeff");
  const auto ct = hex_bytes("69c4e0d86a7b0430d8cdb78070b4c55a");
  Aes128::Key k{};
  std::copy(key.begin(), key.end(), k.begin());
  const Aes128 aes(k);
  std::uint8_t out[16];
  aes.cbc_encrypt(Aes128::Block{}, pt.data(), out, 16);
  MPT_CHECK(std::memcmp(out, ct.data(), 16) == 0);
  aes.cbc_decrypt(Aes128::Block{}, ct.data(), out, 16);
  MPT_CHECK(std::memcmp(out, pt.data(), 16) == 0);
  // Multi-block CBC round trip (exercises the 4-block path and the tail).
  std::vector<std::uint8_t> data(16 * 7), enc(data.size()), dec(data.size());
  for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<std::uint8_t>(i * 31u);
  Aes128::Block iv{};
  iv[3] = 0x5A;
  aes.cbc_encrypt(iv, data.data(), enc.data(), enc.size());
  aes.cbc_decrypt(iv, enc.data(), dec.data(), dec.size());
  MPT_CHECK(dec == data);
  // The portable decryption gives the same result as the AES instructions.
  Aes128::force_software(true);
  aes.cbc_decrypt(Aes128::Block{}, ct.data(), out, 16);
  MPT_CHECK(std::memcmp(out, pt.data(), 16) == 0);
  std::vector<std::uint8_t> soft(data.size());
  aes.cbc_decrypt(iv, enc.data(), soft.data(), soft.size());
  MPT_CHECK(soft == data);
  Aes128::force_software(false);
}

MPT_TEST(wii_key_file_formats) {
  const auto dir = fresh_dir("zebes_key_test");
  mpt::disc::WiiCommonKey key{};
  write_file(dir / "raw.bin", kFakeCommonKey.data(), 16);
  MPT_CHECK(mpt::disc::load_wii_common_key(dir / "raw.bin", key));
  MPT_CHECK(key == kFakeCommonKey);
  std::vector<std::uint8_t> keys_bin(0x400, 0xEE);
  std::copy(kFakeCommonKey.begin(), kFakeCommonKey.end(), keys_bin.begin() + 0x114);
  write_file(dir / "keys.bin", keys_bin);
  key = {};
  MPT_CHECK(mpt::disc::load_wii_common_key(dir / "keys.bin", key));
  MPT_CHECK(key == kFakeCommonKey);
  const std::string hex = "112233445566778899aabbccddeef001\n";
  write_file(dir / "key.txt", reinterpret_cast<const std::uint8_t*>(hex.data()), hex.size());
  key = {};
  MPT_CHECK(mpt::disc::load_wii_common_key(dir / "key.txt", key));
  MPT_CHECK(key == kFakeCommonKey);
  const std::uint8_t junk[5] = {1, 2, 3, 4, 5};
  write_file(dir / "junk.bin", junk, 5);
  std::string err;
  MPT_CHECK(!mpt::disc::load_wii_common_key(dir / "junk.bin", key, &err));
  MPT_CHECK(!err.empty());
  MPT_CHECK(mpt::disc::find_wii_key_file({dir}) == dir / "keys.bin");
}

MPT_TEST(encrypted_iso_reads_with_user_key) {
  const auto dir = fresh_dir("zebes_iso_test");
  write_file(dir / "game.iso", make_encrypted_iso(kFakeCommonKey));
  MPT_CHECK(mpt::disc::detect_container(dir / "game.iso") == mpt::disc::DiscContainer::Iso);
  const auto id = mpt::disc::identify_game_file(dir / "game.iso");
  MPT_CHECK(id.supported);
  MPT_CHECK(id.game_id == "R3ME01");

  std::string err;
  // No key anywhere: a clear message instead of garbage.
  MPT_CHECK(mpt::disc::open_disc_image(dir / "game.iso", {}, &err) == nullptr);
  MPT_CHECK(err.find("common key") != std::string::npos);

  // Wrong key: rejected by the boot header check.
  Aes128::Key wrong = kFakeCommonKey;
  wrong[0] ^= 0xFF;
  write_file(dir / "wrong.bin", wrong.data(), 16);
  mpt::disc::DiscOpenOptions bad;
  bad.key_file = dir / "wrong.bin";
  MPT_CHECK(mpt::disc::open_disc_image(dir / "game.iso", bad, &err) == nullptr);
  MPT_CHECK(err.find("does not decrypt") != std::string::npos);

  // Key file next to the image is found automatically.
  write_file(dir / "common-key.bin", kFakeCommonKey.data(), 16);
  auto img = mpt::disc::open_disc_image(dir / "game.iso", {}, &err);
  MPT_CHECK(img != nullptr);
  if (img) {
    MPT_CHECK(img->container() == mpt::disc::DiscContainer::Iso);
    MPT_CHECK(img->game_partition_index() == 0u);
    MPT_CHECK(image_reads_back(*img));
  }
}

MPT_TEST(encrypted_wbfs_split_and_ciso_read_back) {
  const auto dir = fresh_dir("zebes_wbfs_test");
  const auto iso = make_encrypted_iso(kFakeCommonKey);
  write_file(dir / "common-key.bin", kFakeCommonKey.data(), 16);

  // WBFS: 512-byte HD sectors, 2 MiB WBFS sectors; the whole disc fits WBFS block 0, stored at
  // WBFS sector 1. Split into .wbfs + .wbf1 as USB loaders do on FAT32.
  constexpr std::uint64_t kWbfsSector = 1ull << 21;
  std::vector<std::uint8_t> wbfs(2 * kWbfsSector, 0);
  std::memcpy(wbfs.data(), "WBFS", 4);
  mpt::mem::write_be32(wbfs.data() + 4, static_cast<std::uint32_t>(wbfs.size() / 512u));
  wbfs[8] = 9;   // hd sector shift
  wbfs[9] = 21;  // wbfs sector shift
  wbfs[12] = 1;  // disc slot 0 used
  std::memcpy(wbfs.data() + 512, iso.data(), 0x100); // disc header copy
  mpt::mem::write_be16(wbfs.data() + 512 + 0x100, 1u); // block 0 -> WBFS sector 1
  std::memcpy(wbfs.data() + kWbfsSector, iso.data(), iso.size());
  const std::size_t split = 3u << 20;
  write_file(dir / "game.wbfs", wbfs.data(), split);
  write_file(dir / "game.wbf1", wbfs.data() + split, wbfs.size() - split);
  MPT_CHECK(mpt::disc::detect_container(dir / "game.wbfs") == mpt::disc::DiscContainer::Wbfs);
  const auto id = mpt::disc::identify_game_file(dir / "game.wbfs");
  MPT_CHECK(id.supported);
  MPT_CHECK(id.format == mpt::disc::ImageFormat::Wbfs);
  std::string err;
  auto wimg = mpt::disc::open_disc_image(dir / "game.wbfs", {}, &err);
  MPT_CHECK(wimg != nullptr);
  if (wimg) MPT_CHECK(image_reads_back(*wimg));

  // CISO: 0x8000-byte blocks, only blocks with data stored.
  constexpr std::size_t kBlock = 0x8000;
  const std::size_t blocks = iso.size() / kBlock;
  std::vector<std::uint8_t> ciso(0x8000, 0);
  std::memcpy(ciso.data(), "CISO", 4);
  ciso[4] = 0x00;
  ciso[5] = 0x80; // block size 0x8000, little-endian
  std::size_t stored = 0;
  for (std::size_t b = 0; b < blocks; ++b) {
    const auto* blk = iso.data() + b * kBlock;
    if (std::all_of(blk, blk + kBlock, [](std::uint8_t v) { return v == 0; })) continue;
    ciso[8 + b] = 1;
    ciso.insert(ciso.end(), blk, blk + kBlock);
    ++stored;
  }
  MPT_CHECK(stored < blocks); // the zero gap before the partition table is left out
  write_file(dir / "game.ciso", ciso);
  auto cimg = mpt::disc::open_disc_image(dir / "game.ciso", {}, &err);
  MPT_CHECK(cimg != nullptr);
  if (cimg) MPT_CHECK(image_reads_back(*cimg));
}
