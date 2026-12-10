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
  Canvas() : m_px(static_cast<std::size_t>(kSize) * kSize, Rgba{0, 0, 0, 0}) {}

  void fill(const Rgba& c) { std::fill(m_px.begin(), m_px.end(), c); }

  void shape(const std::function<bool(float, float)>& inside, const Rgba& c) {
    for (int y = 0; y < kSize; ++y) {
      for (int x = 0; x < kSize; ++x) {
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
    Rgba& d = m_px[static_cast<std::size_t>(y) * kSize + static_cast<std::size_t>(x)];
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
    std::vector<std::uint8_t> out(static_cast<std::size_t>(kSize) * kSize * 4u);
    for (int y = 0; y < kSize; ++y) {
      for (int x = 0; x < kSize; ++x) {
        const Rgba& p = m_px[static_cast<std::size_t>(y) * kSize + static_cast<std::size_t>(x)];
        std::uint8_t* o = &out[(static_cast<std::size_t>(kSize - 1 - y) * kSize + static_cast<std::size_t>(x)) * 4u];
        o[0] = static_cast<std::uint8_t>(std::lround(std::clamp(p.r, 0.0f, 1.0f) * 255.0f));
        o[1] = static_cast<std::uint8_t>(std::lround(std::clamp(p.g, 0.0f, 1.0f) * 255.0f));
        o[2] = static_cast<std::uint8_t>(std::lround(std::clamp(p.b, 0.0f, 1.0f) * 255.0f));
        o[3] = static_cast<std::uint8_t>(std::lround(std::clamp(p.a, 0.0f, 1.0f) * 255.0f));
      }
    }
    return out;
  }

private:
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
          PadButton::Start, PadButton::Back, PadButton::LB,   PadButton::RB};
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
          PadButton::LT};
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
      t.emplace(e.name, Known{e.glyph, e.ring, e.opaque, e.box});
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
  PromptFamily family;
  {
    std::lock_guard lk(m_mutex);
    if (!m_enabled || m_font.empty()) {
      return nullptr;
    }
    button = m_map[static_cast<std::size_t>(k->glyph)];
    family = m_family;
  }
  return render(button, family, k->ring, k->opaque, k->box);
}

std::shared_ptr<const ReplacementImage> ButtonPrompts::render(PadButton button, PromptFamily family, bool ring,
                                                              bool opaque, const std::array<std::uint8_t, 4>& box) {
  const std::uint32_t box_key = static_cast<std::uint32_t>(box[0]) | (static_cast<std::uint32_t>(box[1]) << 8) |
                                (static_cast<std::uint32_t>(box[2]) << 16) | (static_cast<std::uint32_t>(box[3]) << 24);
  const auto key = std::make_tuple(static_cast<int>(button), static_cast<int>(family), ring, opaque, box_key);
  std::lock_guard lk(m_mutex);
  if (auto it = m_cache.find(key); it != m_cache.end()) {
    return it->second;
  }
  if (m_font.empty()) {
    return nullptr;
  }

  // Icon area: the original icon's extent, as a square centred on it.
  const float s = static_cast<float>(kSize) / 255.0f;
  const float bx0 = box[0] * s, by0 = box[1] * s, bx1 = box[2] * s, by1 = box[3] * s;
  const float cx = (bx0 + bx1) * 0.5f;
  const float cy = (by0 + by1) * 0.5f;
  const float half = std::max(std::min(bx1 - bx0, by1 - by0) * 0.5f, 8.0f);

  Canvas cv;
  if (opaque) {
    cv.fill(Rgba{0, 0, 0, 1});
  }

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
          if (v != 0 && px >= 0 && py >= 0 && px < kSize && py < kSize) {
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
    } else {
      text(family == PromptFamily::PlayStation ? "PS" : family == PromptFamily::Nintendo ? "H" : "X", r, white);
    }
  }

  auto img = std::make_shared<ReplacementImage>();
  img->width = kSize;
  img->height = kSize;
  img->rgba = cv.bytes_flipped();
  img->levels = 1;
  build_mip_chain(*img, 8u);
  img->id = 0xB7770000ull ^ (static_cast<std::uint64_t>(box_key) << 20) ^
            (static_cast<std::uint64_t>(button) << 8) ^ (static_cast<std::uint64_t>(family) << 4) ^
            (ring ? 2u : 0u) ^ (opaque ? 1u : 0u);
  m_cache.emplace(key, img);
  return img;
}

} // namespace mpt::texpack
