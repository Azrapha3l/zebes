#pragma once
// Controller-matched button prompts: the games' Wii button icons (A, B, 1, 2, +, -, C, Z) are
// replaced, like texture pack textures, by icons of the controller button they are mapped to
// (Xbox, PlayStation or Nintendo style), drawn at startup from a system font and simple shapes.

#include "mpt/texpack/texture_pack.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace mpt::texpack {

// Stick is the Nunchuk's control stick (the left stick of a controller).
enum class WiiGlyph : std::uint8_t { A, B, One, Two, Plus, Minus, C, Z, Stick, Count };
enum class PadButton : std::uint8_t { South, East, West, North, LB, RB, LT, RT, Back, Start, Guide, LStick };
enum class PromptFamily : std::uint8_t { Xbox, PlayStation, Nintendo };
using PromptMap = std::array<PadButton, static_cast<std::size_t>(WiiGlyph::Count)>;

// The controller button each Wii button is on: the standard layout (MP3 and the Trilogy menu),
// and the dual-stick Prime layout of MP1-MP3 in play and in menus (see ControllerSupport.md).
PromptMap standard_prompt_map() noexcept;
PromptMap prime_prompt_map(bool menu) noexcept;

class ButtonPrompts {
public:
  ButtonPrompts();
  ~ButtonPrompts();
  ButtonPrompts(const ButtonPrompts&) = delete;
  ButtonPrompts& operator=(const ButtonPrompts&) = delete;

  // Loads the label font. Without it prompts stay as the game drew them.
  bool init(const std::filesystem::path& font_path);
  bool ready() const noexcept { return !m_font.empty(); }
  void set_enabled(bool enabled);
  // Returns true when the icons change (the caller then refreshes texture replacements).
  bool set_mapping(PromptFamily family, const PromptMap& map);

  // The icon for a game texture, or null when it is not a known Wii button icon (or disabled).
  std::shared_ptr<const ReplacementImage> find(const TextureName& name);

  // Draws one icon (exposed for tests): 128x128 RGBA8 with mip levels, stored upside down like
  // the games' UI textures.
  std::shared_ptr<const ReplacementImage> render(PadButton button, PromptFamily family, bool ring, bool opaque,
                                                 const std::array<std::uint8_t, 4>& box);
  // A wider icon (aspect = width / height of the game texture), optionally with a second button
  // after a "+" (combinations such as MP1's map "Z + stick").
  std::shared_ptr<const ReplacementImage> render(PadButton button, PromptFamily family, bool ring, bool opaque,
                                                 const std::array<std::uint8_t, 4>& box, float aspect,
                                                 PadButton second, const std::array<std::uint8_t, 4>& plus_box,
                                                 const std::array<std::uint8_t, 4>& second_box);

  static std::size_t known_texture_count() noexcept;

private:
  struct Known {
    WiiGlyph glyph;
    bool ring;
    bool opaque;
    std::array<std::uint8_t, 4> box;
    float aspect;
    WiiGlyph glyph2; // Count: a single button
    std::array<std::uint8_t, 4> plus_box;
    std::array<std::uint8_t, 4> box2;
  };
  const Known* lookup(const TextureName& name) const;

  std::vector<std::uint8_t> m_font;
  struct FontState;
  std::unique_ptr<FontState> m_state;
  std::mutex m_mutex;
  bool m_enabled = true;
  PromptFamily m_family = PromptFamily::Xbox;
  PromptMap m_map{};
  std::map<std::tuple<int, int, bool, bool, std::uint32_t, int, std::uint32_t>, std::shared_ptr<const ReplacementImage>>
      m_cache;
};

} // namespace mpt::texpack
