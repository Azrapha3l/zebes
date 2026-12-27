#pragma once

#include "mpt/config/config.hpp"

#include <SDL3/SDL.h>

#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace mpt::input {

// A key binding's codes: an SDL scancode, or kMouseCodeBase + an SDL mouse button (1 left,
// 2 middle, 3 right, 4 X1, 5 X2).
inline constexpr int kMouseCodeBase = 1000;

// "Space", "Left Ctrl", "Mouse Left"... -> a code, or -1 when the name is not known.
int parse_binding_code(std::string_view name);
std::string binding_code_name(int code);
// "F | Mouse Middle" -> codes (unknown names skipped, repeats once); and back.
std::vector<int> parse_binding(std::string_view text);
std::string format_binding(const std::vector<int>& codes);
// The code an SDL key or mouse button event is bound with; -1 for other events.
int binding_code_from_event(const SDL_Event& ev);

class KeyBindings {
public:
  // Reads the config's bindings again only when they changed.
  void update(const mpt::config::KeyBindingList& list);
  bool down(mpt::config::KeyAction action, const bool* keys, SDL_MouseButtonFlags mouse) const;

private:
  mpt::config::KeyBindingList m_source{};
  bool m_loaded = false;
  std::array<std::vector<int>, mpt::config::kKeyActionCount> m_codes{};
};

} // namespace mpt::input
