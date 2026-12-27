#include "mpt/input/key_bindings.hpp"

#include <algorithm>
#include <array>
#include <cctype>

namespace mpt::input {
namespace {

constexpr std::array<const char*, 5> kMouseNames{"Mouse Left", "Mouse Middle", "Mouse Right", "Mouse X1",
                                                 "Mouse X2"};

std::string_view trim(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
    s.remove_prefix(1);
  }
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
    s.remove_suffix(1);
  }
  return s;
}

bool same_name(std::string_view a, std::string_view b) {
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
         });
}

} // namespace

int parse_binding_code(std::string_view name) {
  name = trim(name);
  if (name.empty()) {
    return -1;
  }
  for (std::size_t i = 0; i < kMouseNames.size(); ++i) {
    if (same_name(name, kMouseNames[i])) {
      return kMouseCodeBase + static_cast<int>(i) + 1;
    }
  }
  const std::string n(name);
  const SDL_Scancode sc = SDL_GetScancodeFromName(n.c_str());
  return sc == SDL_SCANCODE_UNKNOWN ? -1 : static_cast<int>(sc);
}

std::string binding_code_name(int code) {
  if (code > kMouseCodeBase && code <= kMouseCodeBase + static_cast<int>(kMouseNames.size())) {
    return kMouseNames[static_cast<std::size_t>(code - kMouseCodeBase - 1)];
  }
  if (code > 0 && code < SDL_SCANCODE_COUNT) {
    const char* n = SDL_GetScancodeName(static_cast<SDL_Scancode>(code));
    if (n != nullptr && n[0] != '\0') {
      return n;
    }
  }
  return {};
}

std::vector<int> parse_binding(std::string_view text) {
  std::vector<int> out;
  // " | " separates names; a lone "|" never names a key, so a key named "\\" or "," still parses.
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t bar = text.find(" | ", start);
    const std::string_view part = text.substr(start, bar == std::string_view::npos ? std::string_view::npos : bar - start);
    const int code = parse_binding_code(part);
    if (code >= 0 && std::find(out.begin(), out.end(), code) == out.end()) {
      out.push_back(code);
    }
    if (bar == std::string_view::npos) {
      break;
    }
    start = bar + 3;
  }
  return out;
}

std::string format_binding(const std::vector<int>& codes) {
  std::string out;
  for (const int code : codes) {
    const std::string n = binding_code_name(code);
    if (n.empty()) {
      continue;
    }
    if (!out.empty()) {
      out += " | ";
    }
    out += n;
  }
  return out;
}

int binding_code_from_event(const SDL_Event& ev) {
  if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat && ev.key.scancode != SDL_SCANCODE_UNKNOWN) {
    return static_cast<int>(ev.key.scancode);
  }
  if (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN && ev.button.button >= 1 &&
      ev.button.button <= static_cast<int>(kMouseNames.size())) {
    return kMouseCodeBase + ev.button.button;
  }
  return -1;
}

void KeyBindings::update(const mpt::config::KeyBindingList& list) {
  if (m_loaded && list == m_source) {
    return;
  }
  m_source = list;
  m_loaded = true;
  for (std::size_t i = 0; i < list.size(); ++i) {
    m_codes[i] = parse_binding(list[i]);
  }
}

bool KeyBindings::down(mpt::config::KeyAction action, const bool* keys, SDL_MouseButtonFlags mouse) const {
  const int i = static_cast<int>(action);
  if (i < 0 || i >= mpt::config::kKeyActionCount) {
    return false;
  }
  for (const int code : m_codes[static_cast<std::size_t>(i)]) {
    if (code > kMouseCodeBase) {
      if ((mouse & SDL_BUTTON_MASK(code - kMouseCodeBase)) != 0u) {
        return true;
      }
    } else if (keys != nullptr && code > 0 && code < SDL_SCANCODE_COUNT && keys[code]) {
      return true;
    }
  }
  return false;
}

} // namespace mpt::input
