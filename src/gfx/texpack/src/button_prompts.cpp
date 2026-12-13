#include "mpt/texpack/button_prompts.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <functional>
#include <string_view>

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include "imstb_truetype.h" // stb_truetype (public domain / MIT), as bundled with Dear ImGui
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

namespace mpt::texpack {

namespace {

// Wii button icon textures of the Trilogy (Dolphin texture names). Found by their HD versions in
// Venomalia's CC0 texture packs (MP1/MP2 shared "Trilogy" UI and MP3 "Gui"); `box` is the icon's
// extent in the upright image (0-255), `ring` marks the highlighted (orange ring) versions and
// `opaque` the ones drawn on black without alpha.
struct KnownEntry {
  const char* name;
  WiiGlyph glyph;
  bool ring;
  bool opaque;
  std::array<std::uint8_t, 4> box;
  float aspect = 1.0f;                 // texture width / height
  WiiGlyph glyph2 = WiiGlyph::Count;   // a second button after a "+", or none
  std::array<std::uint8_t, 4> plus_box{};
  std::array<std::uint8_t, 4> box2{};
};
constexpr KnownEntry kKnown[] = {
    {"tex1_32x32_47002754133e4ff5_6", WiiGlyph::A, false, false, {46, 42, 223, 215}},
    {"tex1_32x32_4eb90bb511d2b10e_4", WiiGlyph::A, false, true, {32, 22, 231, 227}},
    {"tex1_32x32_b0c321687c7a410b_5", WiiGlyph::A, false, false, {30, 24, 235, 233}},
    {"tex1_32x32_1f29787a1a001978_5", WiiGlyph::A, false, true, {32, 54, 231, 255}},
    {"tex1_32x32_2a304e0fc49a883c_5", WiiGlyph::A, false, false, {42, 42, 205, 205}},
    {"tex1_32x32_54e294522955b32e_5", WiiGlyph::A, false, false, {28, 28, 223, 225}},
    {"tex1_32x32_10ca6dca25531ce9_4", WiiGlyph::B, false, true, {56, 28, 207, 229}},
    {"tex1_32x32_43be3d9c0c2e2dbd_6", WiiGlyph::B, false, false, {56, 28, 205, 227}},
    {"tex1_32x32_ce9f9d8116478553_6", WiiGlyph::B, false, false, {68, 44, 191, 211}},
    {"tex1_32x32_5945fd1a085a2aeb_5", WiiGlyph::B, false, false, {56, 26, 207, 229}},
    {"tex1_32x32_f0599000a4f68a36_5", WiiGlyph::B, false, false, {56, 32, 195, 215}},
    {"tex1_32x32_3d2b2996203499a5_5", WiiGlyph::One, false, false, {30, 26, 235, 231}},
    {"tex1_32x32_824a1ec262daadec_5", WiiGlyph::One, false, false, {36, 36, 219, 219}},
    {"tex1_32x32_86475f276fb14e06_5", WiiGlyph::One, false, false, {44, 42, 211, 209}},
    {"tex1_32x32_cb44bdce7a961a9d_5", WiiGlyph::Two, false, false, {46, 42, 211, 207}},
    {"tex1_32x32_f26190a488d42e7c_5", WiiGlyph::Two, false, false, {36, 36, 219, 219}},
    {"tex1_32x32_96342171475066ab_6", WiiGlyph::Plus, false, false, {30, 24, 237, 233}},
    {"tex1_32x32_c3af34349deab463_6", WiiGlyph::Plus, false, false, {46, 42, 223, 215}},
    {"tex1_32x32_412e6e651c582f01_5", WiiGlyph::Plus, false, false, {30, 24, 235, 233}},
    {"tex1_32x32_6e38ea93318baff1_5", WiiGlyph::Plus, false, false, {40, 38, 225, 221}},
    {"tex1_32x32_7e31a38b70ecbddd_5", WiiGlyph::Plus, false, false, {44, 40, 211, 209}},
    {"tex1_32x32_b4f4fb242799c981_5", WiiGlyph::Plus, false, false, {44, 40, 211, 209}},
    {"tex1_32x32_6823994860dd5ce3_5", WiiGlyph::Plus, true, false, {22, 16, 243, 237}},
    {"tex1_32x32_bb3467a83b7dad05_5", WiiGlyph::Plus, true, false, {28, 22, 227, 223}},
    {"tex1_32x32_889e80824c922249_6", WiiGlyph::Minus, false, false, {46, 42, 223, 215}},
    {"tex1_32x32_9af2d52683113ecc_6", WiiGlyph::Minus, false, false, {30, 24, 237, 233}},
    {"tex1_32x32_a28e2885c4fe7e1c_5", WiiGlyph::Minus, false, false, {44, 40, 211, 209}},
    {"tex1_32x32_b9bdb82fd50dfff1_5", WiiGlyph::Minus, false, false, {40, 38, 225, 221}},
    {"tex1_32x32_701e7c156583abfc_5", WiiGlyph::Minus, true, false, {28, 22, 227, 223}},
    {"tex1_32x32_76e73d4217861987_5", WiiGlyph::Minus, true, false, {22, 16, 243, 237}},
    {"tex1_32x32_e74dc87e7b4eef8d_5", WiiGlyph::Z, false, false, {36, 52, 217, 191}},
    {"tex1_32x32_78a0ae3d1bb0f88a_5", WiiGlyph::Z, true, false, {26, 44, 229, 203}},
    {"tex1_32x32_a7ef87b56d6b4bdf_5", WiiGlyph::C, false, false, {26, 52, 225, 197}},
    {"tex1_32x32_m_bcd62dba32ff2fb1_14", WiiGlyph::A, false, false, {24, 16, 249, 239}},
    {"tex1_32x32_380a4ed102753a91_6", WiiGlyph::A, true, false, {12, 4, 255, 251}},
    {"tex1_32x32_877ac67dc3c23f97_6", WiiGlyph::One, false, false, {30, 24, 237, 233}},
    {"tex1_32x32_2d9b5d2d0a406a63_6", WiiGlyph::Two, false, false, {30, 24, 237, 233}},
    {"tex1_32x32_52bc65cd8d4b0905_6", WiiGlyph::C, false, false, {22, 48, 229, 201}},
    {"tex1_32x32_8a3e8ec9d97c84f7_6", WiiGlyph::Z, false, false, {34, 48, 219, 195}},
    // MP1 map legend (found in a texture dump of the map screen): the Nunchuk stick (Rotate) and
    // "Z + stick" (Move).
    {"tex1_64x32_bf152ef2b7f5c2fd_5", WiiGlyph::Stick, false, false, {73, 25, 178, 230}, 2.0f},
    {"tex1_76x32_23cf53ad89c9fd1b_5", WiiGlyph::Z, false, false, {7, 49, 78, 197}, 2.375f, WiiGlyph::Stick,
     {88, 82, 126, 173}, {146, 16, 238, 239}},
    // The other stick and "Z + stick" frames of the shared Trilogy UI (stick tilted each way), and
    // the highlighted C, from Venomalia's MP1 pack (RS5-pak; its images are stored upside down,
    // so the boxes are flipped).
    {"tex1_32x32_311aa1700898351c_5", WiiGlyph::Stick, false, false, {6, 22, 249, 229}},
    {"tex1_32x32_7b69bb3e4374981e_5", WiiGlyph::Stick, false, false, {6, 20, 249, 229}},
    {"tex1_64x32_127305a0e18697a4_5", WiiGlyph::Stick, false, false, {70, 22, 180, 233}, 2.0f},
    {"tex1_64x32_1606dfde024ac097_5", WiiGlyph::Stick, false, false, {84, 40, 189, 211}, 2.0f},
    {"tex1_64x32_16a58a4eea792bbe_5", WiiGlyph::Stick, false, false, {84, 40, 183, 211}, 2.0f},
    {"tex1_64x32_175a89d65955dc3b_5", WiiGlyph::Stick, false, false, {83, 40, 172, 211}, 2.0f},
    {"tex1_64x32_27dedcf777de34c0_5", WiiGlyph::Stick, false, false, {73, 26, 189, 227}, 2.0f},
    {"tex1_64x32_3ee19d4f14128a9b_5", WiiGlyph::Stick, false, false, {73, 26, 188, 235}, 2.0f},
    {"tex1_64x32_41703e382ee91ba1_5", WiiGlyph::Stick, false, false, {73, 24, 183, 227}, 2.0f},
    {"tex1_64x32_42ca5ae71fc5a4dd_5", WiiGlyph::Stick, false, false, {68, 40, 171, 211}, 2.0f},
    {"tex1_64x32_54905731a04b6c37_5", WiiGlyph::Stick, false, false, {72, 22, 179, 229}, 2.0f},
    {"tex1_64x32_569c97647cd0e0c9_5", WiiGlyph::Stick, false, false, {73, 24, 179, 227}, 2.0f},
    {"tex1_64x32_7500eac8a6381a8b_5", WiiGlyph::Stick, false, false, {72, 22, 197, 229}, 2.0f},
    {"tex1_64x32_92a58bc7eb71f53d_5", WiiGlyph::Stick, false, false, {73, 14, 178, 227}, 2.0f},
    {"tex1_64x32_9fb461fb5a0c4962_5", WiiGlyph::Stick, false, false, {68, 22, 179, 233}, 2.0f},
    {"tex1_64x32_a77dca3e506142a9_5", WiiGlyph::Stick, false, false, {72, 22, 179, 229}, 2.0f},
    {"tex1_64x32_cf4f74a2ee89bdbe_5", WiiGlyph::Stick, false, false, {56, 22, 180, 229}, 2.0f},
    {"tex1_64x32_f09993aa62c3a11b_5", WiiGlyph::Stick, false, false, {70, 22, 179, 245}, 2.0f},
    {"tex1_64x32_f3f27c5e92f56472_5", WiiGlyph::Stick, false, false, {73, 24, 179, 245}, 2.0f},
    {"tex1_64x32_ffeb4d8af2d792d8_5", WiiGlyph::Stick, false, false, {80, 40, 172, 217}, 2.0f},
    {"tex1_32x32_0303707251c07954_5", WiiGlyph::C, true, false, {14, 40, 235, 207}},
    {"tex1_76x32_12f78a150fc87fe1_5", WiiGlyph::Z, false, false, {7, 56, 80, 191}, 2.375f, WiiGlyph::Stick, {88, 80, 127, 175}, {145, 16, 238, 239}},
    {"tex1_76x32_2cda54a433a9c18c_5", WiiGlyph::Z, false, false, {7, 48, 80, 199}, 2.375f, WiiGlyph::Stick, {88, 80, 127, 175}, {141, 16, 238, 237}},
    {"tex1_76x32_59808344c616ced7_5", WiiGlyph::Z, false, false, {7, 48, 80, 199}, 2.375f, WiiGlyph::Stick, {88, 80, 127, 175}, {145, 16, 252, 237}},
    {"tex1_76x32_6ac1c1da82026c89_5", WiiGlyph::Z, false, false, {7, 48, 80, 199}, 2.375f, WiiGlyph::Stick, {88, 80, 127, 175}, {145, 16, 249, 245}},
    {"tex1_76x32_70ff98b99f564308_5", WiiGlyph::Z, false, false, {7, 48, 80, 199}, 2.375f, WiiGlyph::Stick, {88, 80, 127, 175}, {145, 8, 238, 233}},
    {"tex1_76x32_75914a5d05565cd7_5", WiiGlyph::Z, false, false, {7, 48, 80, 199}, 2.375f, WiiGlyph::Stick, {88, 80, 127, 175}, {145, 16, 243, 237}},
    {"tex1_76x32_7fbc4a84faef18ee_5", WiiGlyph::Z, false, false, {7, 48, 80, 199}, 2.375f, WiiGlyph::Stick, {88, 80, 127, 175}, {145, 16, 238, 255}},
    {"tex1_76x32_86d6d4197093f397_5", WiiGlyph::Z, false, false, {7, 48, 80, 199}, 2.375f, WiiGlyph::Stick, {88, 80, 127, 175}, {141, 16, 238, 241}},
    {"tex1_76x32_93dd5118ba11a908_5", WiiGlyph::Z, false, false, {7, 48, 80, 199}, 2.375f, WiiGlyph::Stick, {88, 80, 127, 175}, {131, 16, 238, 237}},
    {"tex1_76x32_a05f9156a9b8da71_5", WiiGlyph::Z, false, false, {7, 48, 80, 199}, 2.375f, WiiGlyph::Stick, {88, 80, 127, 175}, {145, 8, 239, 237}},
    {"tex1_76x32_c4efe41535587adf_5", WiiGlyph::Z, false, false, {7, 48, 80, 199}, 2.375f, WiiGlyph::Stick, {88, 80, 127, 175}, {145, 16, 248, 237}},
    // MP3 (Venomalia's MP3 pack, Gui; boxes flipped as above): B, A and the stick.
    {"tex1_32x32_798b6462d3732f66_6", WiiGlyph::B, false, false, {56, 48, 203, 207}},
    {"tex1_32x32_f00e0e837140250a_6", WiiGlyph::A, false, false, {28, 20, 239, 235}},
    {"tex1_64x32_54e47b41b25b4651_5", WiiGlyph::Stick, false, false, {73, 8, 182, 231}, 2.0f},
    // MP2 (computed from the guest memory of player reports 20261213_102527_1 and _102557_5): the
    // Scan visor hint's Z, the Data Network's C, highlighted B, stick, and the large highlighted A.
    {"tex1_32x32_5fa30f82f962b236_5", WiiGlyph::Z, false, false, {33, 49, 222, 197}},
    {"tex1_32x32_dbcb14f0171b30d3_5", WiiGlyph::C, false, false, {16, 49, 230, 197}},
    {"tex1_32x32_f2e2eeb12e0e82c0_5", WiiGlyph::B, true, false, {33, 33, 222, 222}},
    {"tex1_64x32_c5fa21384e2e25f7_5", WiiGlyph::Stick, false, false, {73, 16, 182, 230}, 2.0f},
    {"tex1_64x64_db014c47357a98a2_5", WiiGlyph::A, true, false, {49, 49, 198, 198}},
};

struct Rgba {
  float r, g, b, a;
};

constexpr Rgba rgb(std::uint32_t hex, float a = 1.0f) {
  return {static_cast<float>((hex >> 16) & 0xFFu) / 255.0f, static_cast<float>((hex >> 8) & 0xFFu) / 255.0f,
          static_cast<float>(hex & 0xFFu) / 255.0f, a};
}

constexpr int kSize = 128;

// A float canvas with "over" compositing of anti-aliased (4x4 supersampled) shapes.
class Canvas {
public:
  explicit Canvas(int w = kSize, int h = kSize)
      : m_w(w), m_h(h), m_px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), Rgba{0, 0, 0, 0}) {}
  int width() const noexcept { return m_w; }
  int height() const noexcept { return m_h; }

  void fill(const Rgba& c) { std::fill(m_px.begin(), m_px.end(), c); }

  void shape(const std::function<bool(float, float)>& inside, const Rgba& c) {
    for (int y = 0; y < m_h; ++y) {
      for (int x = 0; x < m_w; ++x) {
        int hits = 0;
        for (int sy = 0; sy < 4; ++sy) {
          for (int sx = 0; sx < 4; ++sx) {
            hits += inside(static_cast<float>(x) + (static_cast<float>(sx) + 0.5f) / 4.0f,
                           static_cast<float>(y) + (static_cast<float>(sy) + 0.5f) / 4.0f)
                        ? 1
                        : 0;
          }
        }
        if (hits != 0) {
          blend(x, y, c, static_cast<float>(hits) / 16.0f);
        }
      }
    }
  }

  void blend(int x, int y, const Rgba& c, float cover) {
    Rgba& d = m_px[static_cast<std::size_t>(y) * static_cast<std::size_t>(m_w) + static_cast<std::size_t>(x)];
    const float a = c.a * cover;
    const float out_a = a + d.a * (1.0f - a);
    if (out_a <= 0.0f) {
      return;
    }
    d.r = (c.r * a + d.r * d.a * (1.0f - a)) / out_a;
    d.g = (c.g * a + d.g * d.a * (1.0f - a)) / out_a;
    d.b = (c.b * a + d.b * d.a * (1.0f - a)) / out_a;
    d.a = out_a;
  }

  // RGBA8, rows bottom-up (the games' UI textures are stored upside down).
  std::vector<std::uint8_t> bytes_flipped() const {
    const auto w = static_cast<std::size_t>(m_w);
    std::vector<std::uint8_t> out(w * static_cast<std::size_t>(m_h) * 4u);
    for (int y = 0; y < m_h; ++y) {
      for (int x = 0; x < m_w; ++x) {
        const Rgba& p = m_px[static_cast<std::size_t>(y) * w + static_cast<std::size_t>(x)];
        std::uint8_t* o = &out[(static_cast<std::size_t>(m_h - 1 - y) * w + static_cast<std::size_t>(x)) * 4u];
        o[0] = static_cast<std::uint8_t>(std::lround(std::clamp(p.r, 0.0f, 1.0f) * 255.0f));
        o[1] = static_cast<std::uint8_t>(std::lround(std::clamp(p.g, 0.0f, 1.0f) * 255.0f));
        o[2] = static_cast<std::uint8_t>(std::lround(std::clamp(p.b, 0.0f, 1.0f) * 255.0f));
        o[3] = static_cast<std::uint8_t>(std::lround(std::clamp(p.a, 0.0f, 1.0f) * 255.0f));
      }
    }
    return out;
  }

private:
  int m_w;
  int m_h;
  std::vector<Rgba> m_px;
};

float seg_dist(float px, float py, float ax, float ay, float bx, float by) {
  const float vx = bx - ax;
  const float vy = by - ay;
  const float t = std::clamp(((px - ax) * vx + (py - ay) * vy) / std::max(vx * vx + vy * vy, 1e-6f), 0.0f, 1.0f);
  const float dx = px - (ax + vx * t);
  const float dy = py - (ay + vy * t);
  return std::sqrt(dx * dx + dy * dy);
}

bool in_round_rect(float x, float y, float x0, float y0, float x1, float y1, float r) {
  const float cx = std::clamp(x, x0 + r, x1 - r);
  const float cy = std::clamp(y, y0 + r, y1 - r);
  return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r && x >= x0 && x <= x1 && y >= y0 && y <= y1;
}

} // namespace

struct ButtonPrompts::FontState {
  stbtt_fontinfo info{};
};

PromptMap standard_prompt_map() noexcept {
  // WpadHle::update_from_gamepad: South A, East B, West 1, North 2, Start +, Back -, LB/LT C, RB/RT Z.
  return {PadButton::South, PadButton::East, PadButton::West, PadButton::North,
          PadButton::Start, PadButton::Back, PadButton::LB,   PadButton::RB, PadButton::LStick};
}

PromptMap prime_prompt_map(bool menu) noexcept {
  // WpadHle::update_from_gamepad_prime: RT A (South in menus), South B (East in menus), Back 1,
  // Start 2, LB+Start + (RB in menus), LB+Back - (LB in menus), West C, LT Z.
  return {menu ? PadButton::South : PadButton::RT,
          menu ? PadButton::East : PadButton::South,
          PadButton::Back,
          PadButton::Start,
          menu ? PadButton::RB : PadButton::Start,
          menu ? PadButton::LB : PadButton::Back,
          PadButton::West,
          PadButton::LT,
          PadButton::LStick};
}

ButtonPrompts::ButtonPrompts() : m_state(std::make_unique<FontState>()), m_map(standard_prompt_map()) {}
ButtonPrompts::~ButtonPrompts() = default;

std::size_t ButtonPrompts::known_texture_count() noexcept { return std::size(kKnown); }

bool ButtonPrompts::init(const std::filesystem::path& font_path) {
  std::lock_guard lk(m_mutex);
  m_font.clear();
  if (font_path.empty()) {
    return false;
  }
  std::ifstream f(font_path, std::ios::binary);
  std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (data.size() < 64u) {
    return false;
  }
  const int offset = stbtt_GetFontOffsetForIndex(data.data(), 0);
  if (offset < 0 || !stbtt_InitFont(&m_state->info, data.data(), offset)) {
    return false;
  }
  m_font = std::move(data);
  // stbtt keeps pointers into the buffer; re-init on the moved storage.
  stbtt_InitFont(&m_state->info, m_font.data(), offset);
  return true;
}

void ButtonPrompts::set_enabled(bool enabled) {
  std::lock_guard lk(m_mutex);
  m_enabled = enabled;
}

bool ButtonPrompts::set_mapping(PromptFamily family, const PromptMap& map) {
  std::lock_guard lk(m_mutex);
  if (family == m_family && map == m_map) {
    return false;
  }
  m_family = family;
  m_map = map;
  return true;
}

const ButtonPrompts::Known* ButtonPrompts::lookup(const TextureName& name) const {
  static const std::unordered_map<std::string_view, Known> table = [] {
    std::unordered_map<std::string_view, Known> t;
    for (const KnownEntry& e : kKnown) {
      t.emplace(e.name, Known{e.glyph, e.ring, e.opaque, e.box, e.aspect, e.glyph2, e.plus_box, e.box2});
    }
    return t;
  }();
  const auto it = table.find(name.full());
  return it == table.end() ? nullptr : &it->second;
}

std::shared_ptr<const ReplacementImage> ButtonPrompts::find(const TextureName& name) {
  const Known* k = lookup(name);
  if (k == nullptr) {
    return nullptr;
  }
  PadButton button;
  PadButton second;
  PromptFamily family;
  {
    std::lock_guard lk(m_mutex);
    if (!m_enabled || m_font.empty()) {
      return nullptr;
    }
    button = m_map[static_cast<std::size_t>(k->glyph)];
    second = k->glyph2 == WiiGlyph::Count ? button : m_map[static_cast<std::size_t>(k->glyph2)];
    family = m_family;
  }
  if (k->glyph2 == WiiGlyph::Count && k->aspect == 1.0f) {
    return render(button, family, k->ring, k->opaque, k->box);
  }
  return render(button, family, k->ring, k->opaque, k->box, k->aspect, second,
                k->glyph2 == WiiGlyph::Count ? std::array<std::uint8_t, 4>{} : k->plus_box,
                k->glyph2 == WiiGlyph::Count ? std::array<std::uint8_t, 4>{} : k->box2);
}

std::shared_ptr<const ReplacementImage> ButtonPrompts::render(PadButton button, PromptFamily family, bool ring,
                                                              bool opaque, const std::array<std::uint8_t, 4>& box) {
  return render(button, family, ring, opaque, box, 1.0f, button, {}, {});
}

std::shared_ptr<const ReplacementImage> ButtonPrompts::render(PadButton first, PromptFamily family, bool ring,
                                                              bool opaque, const std::array<std::uint8_t, 4>& box,
                                                              float aspect, PadButton second,
                                                              const std::array<std::uint8_t, 4>& plus_box,
                                                              const std::array<std::uint8_t, 4>& second_box) {
  const auto pack = [](const std::array<std::uint8_t, 4>& b) {
    return static_cast<std::uint32_t>(b[0]) | (static_cast<std::uint32_t>(b[1]) << 8) |
           (static_cast<std::uint32_t>(b[2]) << 16) | (static_cast<std::uint32_t>(b[3]) << 24);
  };
  const bool combo = second_box[2] > second_box[0];
  const std::uint32_t box_key = pack(box);
  const std::uint32_t box2_key =
      (combo ? pack(second_box) ^ (pack(plus_box) * 0x9E3779B1u) : 0u) ^ static_cast<std::uint32_t>(aspect * 1000.0f);
  const auto key = std::make_tuple(static_cast<int>(first), static_cast<int>(family), ring, opaque, box_key,
                                   static_cast<int>(combo ? second : first), box2_key);
  std::lock_guard lk(m_mutex);
  if (auto it = m_cache.find(key); it != m_cache.end()) {
    return it->second;
  }
  if (m_font.empty()) {
    return nullptr;
  }

  const int canvas_w = std::clamp(static_cast<int>(std::lround(static_cast<float>(kSize) * aspect)), 16, kSize * 4);
  Canvas cv(canvas_w, kSize);
  if (opaque) {
    cv.fill(Rgba{0, 0, 0, 1});
  }
  const float sx = static_cast<float>(canvas_w) / 255.0f;
  const float sy = static_cast<float>(kSize) / 255.0f;
  // Icon area: the original icon's extent, as a square centred on it.
  float cx = 0.0f, cy = 0.0f, half = 8.0f;
  const auto place = [&](const std::array<std::uint8_t, 4>& b) {
    const float bx0 = b[0] * sx, by0 = b[1] * sy, bx1 = b[2] * sx, by1 = b[3] * sy;
    cx = (bx0 + bx1) * 0.5f;
    cy = (by0 + by1) * 0.5f;
    half = std::max(std::min(bx1 - bx0, by1 - by0) * 0.5f, 8.0f);
  };
  place(box);

  auto circle = [&](float r, const Rgba& c) {
    cv.shape([&](float x, float y) { return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r; }, c);
  };
  auto ring_shape = [&](float r0, float r1, const Rgba& c) {
    cv.shape(
        [&](float x, float y) {
          const float d = (x - cx) * (x - cx) + (y - cy) * (y - cy);
          return d <= r1 * r1 && d >= r0 * r0;
        },
        c);
  };
  auto text = [&](const char* str, float height, const Rgba& c) {
    const float scale = stbtt_ScaleForPixelHeight(&m_state->info, height);
    int ascent = 0, descent = 0, gap = 0;
    stbtt_GetFontVMetrics(&m_state->info, &ascent, &descent, &gap);
    // Measure the ink box of the string to centre it.
    float pen = 0.0f;
    int ix0 = 1 << 20, iy0 = 1 << 20, ix1 = -(1 << 20), iy1 = -(1 << 20);
    struct G {
      std::vector<unsigned char> bmp;
      int w, h, x, y;
    };
    std::vector<G> glyphs;
    for (const char* p = str; *p != '\0'; ++p) {
      int adv = 0, lsb = 0;
      stbtt_GetCodepointHMetrics(&m_state->info, *p, &adv, &lsb);
      int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
      stbtt_GetCodepointBitmapBox(&m_state->info, *p, scale, scale, &x0, &y0, &x1, &y1);
      G g;
      g.w = x1 - x0;
      g.h = y1 - y0;
      g.x = static_cast<int>(std::lround(pen)) + x0;
      g.y = y0;
      if (g.w > 0 && g.h > 0) {
        g.bmp.assign(static_cast<std::size_t>(g.w) * static_cast<std::size_t>(g.h), 0);
        stbtt_MakeCodepointBitmap(&m_state->info, g.bmp.data(), g.w, g.h, g.w, scale, scale, *p);
        ix0 = std::min(ix0, g.x);
        iy0 = std::min(iy0, g.y);
        ix1 = std::max(ix1, g.x + g.w);
        iy1 = std::max(iy1, g.y + g.h);
      }
      pen += static_cast<float>(adv) * scale;
      if (p[1] != '\0') {
        pen += static_cast<float>(stbtt_GetCodepointKernAdvance(&m_state->info, p[0], p[1])) * scale;
      }
      glyphs.push_back(std::move(g));
    }
    if (ix1 <= ix0) {
      return;
    }
    const int ox = static_cast<int>(std::lround(cx - static_cast<float>(ix0 + ix1) * 0.5f));
    const int oy = static_cast<int>(std::lround(cy - static_cast<float>(iy0 + iy1) * 0.5f));
    for (const G& g : glyphs) {
      for (int y = 0; y < g.h; ++y) {
        for (int x = 0; x < g.w; ++x) {
          const int px = ox + g.x + x;
          const int py = oy + g.y + y;
          const unsigned char v = g.bmp[static_cast<std::size_t>(y) * static_cast<std::size_t>(g.w) + static_cast<std::size_t>(x)];
          if (v != 0 && px >= 0 && py >= 0 && px < cv.width() && py < cv.height()) {
            cv.blend(px, py, c, static_cast<float>(v) / 255.0f);
          }
        }
      }
    }
  };
  auto lines = [&](float w, float gap, int n, const Rgba& c) { // stacked horizontal bars (menu icon)
    const float t = half * 0.12f;
    cv.shape(
        [&](float x, float y) {
          for (int i = 0; i < n; ++i) {
            const float ly = cy + (static_cast<float>(i) - static_cast<float>(n - 1) * 0.5f) * gap;
            if (std::fabs(y - ly) <= t && std::fabs(x - cx) <= w) return true;
          }
          return false;
        },
        c);
  };

  const Rgba white = rgb(0xF2F2F2);
  const Rgba dark = rgb(0x202326);
  const Rgba edge = rgb(0x5A5F66);
  const auto draw = [&](PadButton button) {
  const bool face = button == PadButton::South || button == PadButton::East || button == PadButton::West ||
                    button == PadButton::North;
  const bool shoulder = button == PadButton::LB || button == PadButton::RB || button == PadButton::LT ||
                        button == PadButton::RT;
  const float r = half * (ring ? 0.80f : 0.96f);

  if (ring) {
    ring_shape(half * 0.84f, half * 1.0f, rgb(0xF08A1C)); // the games' highlight
  }
  if (shoulder) {
    // Triggers taller, bumpers wide and flat.
    const bool trigger = button == PadButton::LT || button == PadButton::RT;
    const float hw = r * 1.0f;
    const float hh = trigger ? r * 0.80f : r * 0.56f;
    cv.shape([&](float x, float y) { return in_round_rect(x, y, cx - hw, cy - hh, cx + hw, cy + hh, hh * 0.55f); },
             edge);
    cv.shape(
        [&](float x, float y) {
          const float b = r * 0.08f;
          return in_round_rect(x, y, cx - hw + b, cy - hh + b, cx + hw - b, cy + hh - b, hh * 0.5f);
        },
        dark);
    const char* label = nullptr;
    switch (family) {
    case PromptFamily::PlayStation:
      label = button == PadButton::LB ? "L1" : button == PadButton::RB ? "R1" : button == PadButton::LT ? "L2" : "R2";
      break;
    case PromptFamily::Nintendo:
      label = button == PadButton::LB ? "L" : button == PadButton::RB ? "R" : button == PadButton::LT ? "ZL" : "ZR";
      break;
    default:
      label = button == PadButton::LB ? "LB" : button == PadButton::RB ? "RB" : button == PadButton::LT ? "LT" : "RT";
      break;
    }
    text(label, hh * 1.25f, white);
  } else {
    circle(r, edge);
    circle(r * 0.90f, dark);
    if (face && family == PromptFamily::PlayStation) {
      // Cross, Circle, Square, Triangle in their colours.
      const float k = r * 0.42f;
      const float t = r * 0.085f;
      if (button == PadButton::South) {
        cv.shape([&](float x, float y) {
          return seg_dist(x, y, cx - k, cy - k, cx + k, cy + k) <= t || seg_dist(x, y, cx - k, cy + k, cx + k, cy - k) <= t;
        }, rgb(0x8DB3F0));
      } else if (button == PadButton::East) {
        ring_shape(k - t, k + t, rgb(0xF07A80));
      } else if (button == PadButton::West) {
        cv.shape([&](float x, float y) {
          const float dx = std::fabs(x - cx), dy = std::fabs(y - cy);
          return std::max(dx, dy) <= k * 0.9f + t && std::max(dx, dy) >= k * 0.9f - t;
        }, rgb(0xEC9BD0));
      } else {
        const float ax = cx, ay = cy - k * 1.05f, bx = cx - k * 1.1f, by = cy + k * 0.75f, qx = cx + k * 1.1f;
        cv.shape([&](float x, float y) {
          return seg_dist(x, y, ax, ay, bx, by) <= t || seg_dist(x, y, bx, by, qx, by) <= t ||
                 seg_dist(x, y, qx, by, ax, ay) <= t;
        }, rgb(0x4FD1AE));
      }
    } else if (face) {
      const char* label = nullptr;
      Rgba col = white;
      if (family == PromptFamily::Nintendo) {
        // Labels by position on Nintendo pads: B south, A east, Y west, X north.
        label = button == PadButton::South ? "B" : button == PadButton::East ? "A" : button == PadButton::West ? "Y" : "X";
      } else {
        label = button == PadButton::South ? "A" : button == PadButton::East ? "B" : button == PadButton::West ? "X" : "Y";
        col = button == PadButton::South ? rgb(0x6CC24A)
              : button == PadButton::East ? rgb(0xE5533D)
              : button == PadButton::West ? rgb(0x3E8EDE)
                                          : rgb(0xF2C230);
      }
      text(label, r * 1.45f, col);
    } else if (button == PadButton::Start) {
      if (family == PromptFamily::Nintendo) {
        text("+", r * 1.5f, white);
      } else {
        lines(r * 0.48f, r * 0.30f, 3, white); // Menu / Options
      }
    } else if (button == PadButton::Back) {
      if (family == PromptFamily::Nintendo) {
        text("-", r * 1.6f, white);
      } else if (family == PromptFamily::PlayStation) {
        // Create: three short vertical bars.
        const float t = r * 0.07f;
        cv.shape([&](float x, float y) {
          for (int i = -1; i <= 1; ++i) {
            if (seg_dist(x, y, cx + static_cast<float>(i) * r * 0.26f, cy - r * 0.38f,
                         cx + static_cast<float>(i) * r * 0.26f, cy + r * 0.38f) <= t) return true;
          }
          return false;
        }, white);
      } else {
        // View: two overlapping squares.
        const float k = r * 0.30f;
        const float t = r * 0.07f;
        auto sq_outline = [&](float x, float y, float ox, float oy) {
          const float dx = std::fabs(x - (cx + ox)), dy = std::fabs(y - (cy + oy));
          return std::max(dx, dy) <= k + t && std::max(dx, dy) >= k - t;
        };
        cv.shape([&](float x, float y) { return sq_outline(x, y, -k * 0.45f, -k * 0.45f); }, white);
        cv.shape([&](float x, float y) {
          const float dx = std::fabs(x - (cx + k * 0.45f)), dy = std::fabs(y - (cy + k * 0.45f));
          return std::max(dx, dy) <= k + t;
        }, white);
      }
    } else if (button == PadButton::LStick) {
      // A stick cap: a concave top in a ring, marked L.
      ring_shape(r * 0.62f, r * 0.70f, edge);
      text(family == PromptFamily::Xbox ? "LS" : "L", r * (family == PromptFamily::Xbox ? 0.80f : 0.95f), white);
    } else {
      text(family == PromptFamily::PlayStation ? "PS" : family == PromptFamily::Nintendo ? "H" : "X", r, white);
    }
  }
  };
  draw(first);
  if (combo) {
    place(plus_box);
    text("+", half * 2.6f, rgb(0x73CEFF)); // the legend's own "+" colour
    place(second_box);
    draw(second);
  }

  auto img = std::make_shared<ReplacementImage>();
  img->width = static_cast<std::uint32_t>(canvas_w);
  img->height = kSize;
  img->rgba = cv.bytes_flipped();
  img->levels = 1;
  build_mip_chain(*img, 8u);
  img->id = 0xB7770000ull ^ (static_cast<std::uint64_t>(box_key) << 20) ^
            (static_cast<std::uint64_t>(box2_key) << 32) ^ (static_cast<std::uint64_t>(combo ? second : first) << 12) ^
            (static_cast<std::uint64_t>(first) << 8) ^ (static_cast<std::uint64_t>(family) << 4) ^
            (ring ? 2u : 0u) ^ (opaque ? 1u : 0u);
  m_cache.emplace(key, img);
  return img;
}

} // namespace mpt::texpack
