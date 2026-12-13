#include "test_harness.hpp"
#include "mpt/platform/platform.hpp"
#include "mpt/texpack/button_prompts.hpp"
#include "mpt/texpack/texture_pack.hpp"

#define XXH_INLINE_ALL
#include <xxhash.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

namespace {
std::string hex16(std::uint64_t v) {
  char buf[17];
  std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(v));
  return buf;
}
} // namespace

MPT_TEST(texpack_names_match_dolphin_rules) {
  // RGBA8 4x4 (one 64-byte block): hash of the whole block, no palette part.
  std::vector<std::uint8_t> rgba8(64);
  for (std::size_t i = 0; i < rgba8.size(); ++i) {
    rgba8[i] = static_cast<std::uint8_t>(i * 7u);
  }
  mpt::texpack::TextureName n;
  MPT_CHECK(mpt::texpack::compute_texture_name(6u, 4u, 4u, false, rgba8.data(), rgba8.size(), nullptr, 0u, n));
  MPT_CHECK_EQ(n.full(), "tex1_4x4_" + hex16(XXH64(rgba8.data(), 64u, 0)) + "_6");
  MPT_CHECK(!mpt::texpack::compute_texture_name(6u, 4u, 4u, false, rgba8.data(), 63u, nullptr, 0u, n));

  // C4 6x5 with mipmaps: expanded to one 8x8 block (32 bytes); texels use palette entries 3..9,
  // so the palette hash covers bytes 6..19 of the TLUT.
  std::vector<std::uint8_t> c4(32, 0x33u);
  c4[5] = 0x93u;
  c4[9] = 0x45u;
  std::vector<std::uint8_t> tlut(32);
  for (std::size_t i = 0; i < tlut.size(); ++i) {
    tlut[i] = static_cast<std::uint8_t>(0xA0u + i);
  }
  MPT_CHECK(mpt::texpack::compute_texture_name(8u, 6u, 5u, true, c4.data(), c4.size(), tlut.data(), tlut.size(), n));
  MPT_CHECK_EQ(n.base, "tex1_6x5_m");
  MPT_CHECK_EQ(n.texture, hex16(XXH64(c4.data(), 32u, 0)));
  MPT_CHECK_EQ(n.tlut, "_" + hex16(XXH64(tlut.data() + 6, 14u, 0)));
  MPT_CHECK_EQ(n.wildcard_tlut(), "tex1_6x5_m_" + n.texture + "_$_8");
  MPT_CHECK_EQ(n.wildcard_texture(), "tex1_6x5_m_$" + n.tlut + "_8");
  MPT_CHECK(!mpt::texpack::compute_texture_name(8u, 6u, 5u, true, c4.data(), c4.size(), tlut.data(), 31u, n));
}

MPT_TEST(texpack_scans_loads_and_builds_mips) {
  const auto dir = std::filesystem::temp_directory_path() / "mpt_test_texpack";
  std::filesystem::remove_all(dir);
  std::filesystem::create_directories(dir / "R3ME01" / "mp1");
  // An 8x4 replacement for a "4x4" RGBA8 texture, found through the palette wildcard name.
  std::vector<std::uint8_t> img(8u * 4u * 4u);
  for (std::size_t i = 0; i < img.size(); ++i) {
    img[i] = static_cast<std::uint8_t>(i % 4u == 3u ? 255u : (i * 5u) & 0xFFu);
  }
  MPT_CHECK(mpt::texpack::write_png_rgba(dir / "R3ME01" / "mp1" / "tex1_4x4_00000000deadbeef_6_arb.png", 8u, 4u,
                                         img.data()));
  MPT_CHECK(mpt::texpack::write_png_rgba(dir / "notes.png", 8u, 4u, img.data())); // not a texture name

  mpt::texpack::TexturePackManager packs;
  MPT_CHECK_EQ(packs.scan(dir), 1u);
  mpt::texpack::TextureName n{"tex1_4x4", "00000000deadbeef", "", "6"};
  const std::string key = packs.find(n);
  MPT_CHECK_EQ(key, "tex1_4x4_00000000deadbeef_6");
  n.texture = "0000000000000001";
  MPT_CHECK(packs.find(n).empty());

  std::shared_ptr<const mpt::texpack::ReplacementImage> r;
  for (int i = 0; i < 400 && !r; ++i) {
    r = packs.get(key, 3u);
    if (!r) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  MPT_CHECK(r != nullptr);
  MPT_CHECK_EQ(r->width, 8u);
  MPT_CHECK_EQ(r->height, 4u);
  MPT_CHECK_EQ(r->levels, 3u); // 8x4, 4x2, 2x1
  MPT_CHECK_EQ(r->rgba.size(), static_cast<std::size_t>((32u + 8u + 2u) * 4u));
  MPT_CHECK_EQ(r->rgba[0], img[0]); // PNG round trip
  MPT_CHECK_EQ(r->rgba[32u * 4u + 3u], 255u); // box-filtered alpha stays opaque
  std::filesystem::remove_all(dir);
}

MPT_TEST(texpack_reads_dds_levels_and_formats) {
  const auto dir = std::filesystem::temp_directory_path() / "mpt_test_dds";
  std::filesystem::create_directories(dir);
  // DX10 BC7 8x8 with 3 levels (2x2, 1x1 and 1x1 blocks: 4 + 1 + 1 blocks of 16 bytes) and a
  // legacy DXT1 4x4 without a mip count.
  auto header = [](std::uint32_t w, std::uint32_t h, std::uint32_t mips, const char* cc) {
    std::vector<std::uint8_t> d(128, 0);
    auto put = [&](std::size_t o, std::uint32_t v) {
      for (int i = 0; i < 4; ++i) d[o + i] = static_cast<std::uint8_t>(v >> (8 * i));
    };
    std::memcpy(d.data(), "DDS ", 4);
    put(4, 124u);
    put(8, 0x1007u | (mips > 1u ? 0x20000u : 0u));
    put(12, h);
    put(16, w);
    put(28, mips);
    put(76, 32u);
    put(80, 0x4u);
    std::memcpy(&d[84], cc, 4);
    return d;
  };
  auto bc7 = header(8u, 8u, 3u, "DX10");
  const std::uint8_t dx10[20] = {98, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
  bc7.insert(bc7.end(), dx10, dx10 + 20);
  for (int i = 0; i < 6 * 16; ++i) bc7.push_back(static_cast<std::uint8_t>(i));
  std::ofstream(dir / "a.dds", std::ios::binary).write(reinterpret_cast<const char*>(bc7.data()),
                                                      static_cast<std::streamsize>(bc7.size()));
  auto dxt1 = header(4u, 4u, 0u, "DXT1");
  dxt1.resize(dxt1.size() + 8u, 0x5Au);
  std::ofstream(dir / "b.dds", std::ios::binary).write(reinterpret_cast<const char*>(dxt1.data()),
                                                       static_cast<std::streamsize>(dxt1.size()));

  mpt::texpack::ReplacementImage img;
  MPT_CHECK(mpt::texpack::load_dds(dir / "a.dds", img));
  MPT_CHECK(img.format == mpt::texpack::PixelFormat::Bc7);
  MPT_CHECK_EQ(img.levels, 3u);
  MPT_CHECK_EQ(img.rgba.size(), 96u);
  MPT_CHECK_EQ(img.rgba[95], 95u);
  MPT_CHECK(mpt::texpack::load_dds(dir / "b.dds", img));
  MPT_CHECK(img.format == mpt::texpack::PixelFormat::Bc1);
  MPT_CHECK_EQ(img.levels, 1u);
  MPT_CHECK_EQ(img.rgba.size(), 8u);
  std::filesystem::remove_all(dir);
}

MPT_TEST(button_prompts_map_and_draw_icons) {
  using mpt::texpack::PadButton;
  using mpt::texpack::WiiGlyph;
  const auto std_map = mpt::texpack::standard_prompt_map();
  MPT_CHECK(std_map[static_cast<int>(WiiGlyph::A)] == PadButton::South);
  MPT_CHECK(std_map[static_cast<int>(WiiGlyph::One)] == PadButton::West);
  const auto play = mpt::texpack::prime_prompt_map(false);
  const auto menu = mpt::texpack::prime_prompt_map(true);
  MPT_CHECK(play[static_cast<int>(WiiGlyph::A)] == PadButton::RT);
  MPT_CHECK(play[static_cast<int>(WiiGlyph::B)] == PadButton::South);
  MPT_CHECK(menu[static_cast<int>(WiiGlyph::A)] == PadButton::South);
  MPT_CHECK(menu[static_cast<int>(WiiGlyph::B)] == PadButton::East);
  MPT_CHECK(menu[static_cast<int>(WiiGlyph::Plus)] == PadButton::RB);
  MPT_CHECK(menu[static_cast<int>(WiiGlyph::Minus)] == PadButton::LB);
  MPT_CHECK(play[static_cast<int>(WiiGlyph::Minus)] == PadButton::Back);
  // The Nunchuk stick is the left stick; MP1's map "Z + stick" pans with LT + left stick.
  MPT_CHECK(menu[static_cast<int>(WiiGlyph::Stick)] == PadButton::LStick);
  MPT_CHECK(menu[static_cast<int>(WiiGlyph::Z)] == PadButton::LT);
  MPT_CHECK(std_map[static_cast<int>(WiiGlyph::Stick)] == PadButton::LStick);
  MPT_CHECK(mpt::texpack::ButtonPrompts::known_texture_count() >= 30u);

  mpt::texpack::ButtonPrompts prompts;
  // Shapes need no font; labels do (skipped when the machine has none).
  const auto font = mpt::platform::get_system_bold_font();
  if (!prompts.init(font)) {
    return;
  }
  const auto icon = prompts.render(PadButton::South, mpt::texpack::PromptFamily::Xbox, false, false, {32, 32, 223, 223});
  MPT_CHECK(icon != nullptr);
  MPT_CHECK_EQ(icon->width, 128u);
  MPT_CHECK_EQ(icon->levels, 8u);
  // Corner transparent, centre opaque, and some green (Xbox A) ink.
  MPT_CHECK_EQ(icon->rgba[3], 0u);
  const std::size_t c = (64u * 128u + 64u) * 4u;
  MPT_CHECK_EQ(icon->rgba[c + 3u], 255u);
  bool green = false;
  for (std::size_t i = 0; i < 128u * 128u * 4u; i += 4u) {
    green = green || (icon->rgba[i + 1] > 150u && icon->rgba[i] < 150u && icon->rgba[i + 2] < 120u);
  }
  MPT_CHECK(green);
  // Cached per button/style; another style draws another image.
  MPT_CHECK(prompts.render(PadButton::South, mpt::texpack::PromptFamily::Xbox, false, false, {32, 32, 223, 223}) == icon);
  const auto ps = prompts.render(PadButton::South, mpt::texpack::PromptFamily::PlayStation, false, false, {32, 32, 223, 223});
  // Wide textures get wide icons; a combination draws both buttons.
  prompts.set_enabled(true);
  prompts.set_mapping(mpt::texpack::PromptFamily::PlayStation, menu);
  const auto combo = prompts.find(mpt::texpack::TextureName{"tex1_76x32", "23cf53ad89c9fd1b", "", "5"});
  MPT_CHECK(combo != nullptr);
  if (combo) {
    MPT_CHECK_EQ(combo->width, 304u);
    MPT_CHECK_EQ(combo->height, 128u);
  }
  const auto stick = prompts.find(mpt::texpack::TextureName{"tex1_64x32", "bf152ef2b7f5c2fd", "", "5"});
  MPT_CHECK(stick != nullptr && stick->width == 256u);
  MPT_CHECK(ps != icon && ps->id != icon->id);
}
