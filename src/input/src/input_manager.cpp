#include "mpt/input/input_manager.hpp"
#include "mpt/diagnostics/log.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>

namespace mpt::input {
namespace {

ControllerFamily classify_sdl_type(SDL_GamepadType t) noexcept {
  switch (t) {
  case SDL_GAMEPAD_TYPE_XBOX360:
  case SDL_GAMEPAD_TYPE_XBOXONE:
    return ControllerFamily::Xbox;
  case SDL_GAMEPAD_TYPE_PS3:
  case SDL_GAMEPAD_TYPE_PS4:
  case SDL_GAMEPAD_TYPE_PS5:
    return ControllerFamily::PlayStation;
  case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO:
  case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
  case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
  case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
    return ControllerFamily::Nintendo;
  default:
    return ControllerFamily::Generic;
  }
}

float norm_axis(Sint16 raw) noexcept {
  return raw >= 0 ? static_cast<float>(raw) / 32767.0f
                  : static_cast<float>(raw) / 32768.0f;
}

} // namespace

StickVec2 apply_radial_deadzone(float raw_x, float raw_y, float deadzone) noexcept {
  const float dz = std::clamp(deadzone, 0.0f, 0.95f);
  const float mag = std::sqrt(raw_x * raw_x + raw_y * raw_y);
  if (mag <= dz || mag < 1e-6f) {
    return {0.0f, 0.0f};
  }
  const float clamped_mag = std::min(mag, 1.0f);
  const float scaled = (clamped_mag - dz) / (1.0f - dz);
  const float nx = (raw_x / mag) * scaled;
  const float ny = (raw_y / mag) * scaled;
  return {std::clamp(nx, -1.0f, 1.0f), std::clamp(ny, -1.0f, 1.0f)};
}

ControllerFamily resolve_prompt_family(mpt::config::ButtonPromptStyle style,
                                       ControllerFamily detected) noexcept {
  switch (style) {
  case mpt::config::ButtonPromptStyle::Xbox:
    return ControllerFamily::Xbox;
  case mpt::config::ButtonPromptStyle::PlayStation:
    return ControllerFamily::PlayStation;
  case mpt::config::ButtonPromptStyle::Nintendo:
    return ControllerFamily::Nintendo;
  case mpt::config::ButtonPromptStyle::Wii:
  case mpt::config::ButtonPromptStyle::Auto:
  default:
    return detected == ControllerFamily::Generic ? ControllerFamily::Xbox : detected;
  }
}

const char* family_display_name(ControllerFamily family) noexcept {
  switch (family) {
  case ControllerFamily::Xbox: return "Xbox";
  case ControllerFamily::PlayStation: return "PlayStation";
  case ControllerFamily::Nintendo: return "Nintendo";
  case ControllerFamily::Generic:
  default: return "Generic";
  }
}

void merge_gamepad_snapshot(GamepadSnapshot& into, const GamepadSnapshot& pad) noexcept {
  if (!pad.connected) {
    return;
  }
  into.connected = true;
  const auto mag2 = [](const StickVec2& v) { return v.x * v.x + v.y * v.y; };
  if (mag2(pad.left_stick) > mag2(into.left_stick)) {
    into.left_stick = pad.left_stick;
  }
  if (mag2(pad.right_stick) > mag2(into.right_stick)) {
    into.right_stick = pad.right_stick;
  }
  into.left_trigger = std::max(into.left_trigger, pad.left_trigger);
  into.right_trigger = std::max(into.right_trigger, pad.right_trigger);
  into.a_south |= pad.a_south;
  into.b_east |= pad.b_east;
  into.x_west |= pad.x_west;
  into.y_north |= pad.y_north;
  into.lb |= pad.lb;
  into.rb |= pad.rb;
  into.back |= pad.back;
  into.start |= pad.start;
  into.guide |= pad.guide;
  into.dpad_up |= pad.dpad_up;
  into.dpad_down |= pad.dpad_down;
  into.dpad_left |= pad.dpad_left;
  into.dpad_right |= pad.dpad_right;
  into.left_stick_click |= pad.left_stick_click;
  into.right_stick_click |= pad.right_stick_click;
}

InputManager::~InputManager() {
  shutdown();
}

void InputManager::init() {
  shutdown();
  int count = 0;
  SDL_JoystickID* ids = SDL_GetGamepads(&count);
  if (ids) {
    for (int i = 0; i < count; ++i) {
      open_device(static_cast<std::uint32_t>(ids[i]));
    }
    SDL_free(ids);
  }
  select_primary();
}

void InputManager::shutdown() {
  for (auto& p : m_pads) {
    if (p.handle) {
      SDL_CloseGamepad(p.handle);
    }
  }
  m_pads.clear();
  m_active_gamepad = nullptr;
  m_active_info = ControllerInfo{};
  m_snapshot = GamepadSnapshot{};
}

void InputManager::open_device(std::uint32_t instance_id) {
  for (const auto& p : m_pads) {
    if (p.instance_id == instance_id) {
      return;
    }
  }
  SDL_Gamepad* pad = SDL_OpenGamepad(static_cast<SDL_JoystickID>(instance_id));
  if (!pad) {
    MPT_LOG_WARN(mpt::diag::LogCategory::Input,
                 "Failed to open gamepad id {}: {}", instance_id, SDL_GetError());
    return;
  }
  OpenPad entry{};
  entry.instance_id = instance_id;
  entry.handle = pad;
  entry.info.instance_id = instance_id;
  const char* name = SDL_GetGamepadName(pad);
  entry.info.name = name ? name : "Unknown Controller";
  entry.info.family = classify_sdl_type(SDL_GetGamepadType(pad));
  entry.info.has_gyro = SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO);
  const SDL_PropertiesID props = SDL_GetGamepadProperties(pad);
  entry.info.has_rumble = SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false);

  MPT_LOG_INFO(mpt::diag::LogCategory::Input,
               "Controller connected: {} [{}] (gyro={}, rumble={})",
               entry.info.name,
               family_display_name(entry.info.family),
               entry.info.has_gyro ? "yes" : "no",
               entry.info.has_rumble ? "yes" : "no");
  m_pads.push_back(std::move(entry));
}

void InputManager::close_device(std::uint32_t instance_id) {
  auto it = std::find_if(m_pads.begin(), m_pads.end(), [instance_id](const OpenPad& p) {
    return p.instance_id == instance_id;
  });
  if (it != m_pads.end()) {
    MPT_LOG_INFO(mpt::diag::LogCategory::Input,
                 "Controller disconnected: {}", it->info.name);
    if (it->handle) {
      SDL_CloseGamepad(it->handle);
    }
    m_pads.erase(it);
  }
  select_primary();
}

void InputManager::select_primary() {
  if (m_pads.empty()) {
    m_active_gamepad = nullptr;
    m_active_info = ControllerInfo{};
    m_snapshot = GamepadSnapshot{};
    return;
  }
  // Keep the controller used last while it stays connected; otherwise the first one.
  for (const auto& p : m_pads) {
    if (p.handle == m_active_gamepad) {
      m_active_info = p.info;
      return;
    }
  }
  m_active_gamepad = m_pads.front().handle;
  m_active_info = m_pads.front().info;
}

void InputManager::make_active(std::uint32_t instance_id) {
  if (m_active_info.instance_id == instance_id && m_active_gamepad != nullptr) {
    return;
  }
  for (const auto& p : m_pads) {
    if (p.instance_id == instance_id) {
      m_active_gamepad = p.handle;
      m_active_info = p.info;
      MPT_LOG_INFO(mpt::diag::LogCategory::Input, "Active controller: {} [{}]", p.info.name,
                   family_display_name(p.info.family));
      return;
    }
  }
}

void InputManager::handle_event(const SDL_Event& ev) {
  switch (ev.type) {
  case SDL_EVENT_GAMEPAD_ADDED:
    open_device(static_cast<std::uint32_t>(ev.gdevice.which));
    select_primary();
    break;
  case SDL_EVENT_GAMEPAD_REMOVED:
    close_device(static_cast<std::uint32_t>(ev.gdevice.which));
    break;
  case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    m_last_was_gamepad = true;
    make_active(static_cast<std::uint32_t>(ev.gbutton.which));
    break;
  case SDL_EVENT_GAMEPAD_AXIS_MOTION:
    m_last_was_gamepad = true;
    // A clear push, not stick drift or a resting trigger, makes this controller the active one.
    if (std::abs(static_cast<int>(ev.gaxis.value)) > 16000) {
      make_active(static_cast<std::uint32_t>(ev.gaxis.which));
    }
    break;
  case SDL_EVENT_KEY_DOWN:
  case SDL_EVENT_MOUSE_BUTTON_DOWN:
    m_last_was_gamepad = false;
    break;
  default:
    break;
  }
}

namespace {

GamepadSnapshot read_pad(SDL_Gamepad* pad, const mpt::config::AppConfig& cfg) {
  GamepadSnapshot out{};
  out.connected = true;

  const float lx = norm_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX));
  const float ly = norm_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY));
  const float rx = norm_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX));
  const float ry = norm_axis(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTY));

  out.left_stick = apply_radial_deadzone(lx, ly, cfg.left_stick_deadzone);
  out.right_stick = apply_radial_deadzone(rx, ry, cfg.right_stick_deadzone);

  out.left_trigger = std::clamp(
      static_cast<float>(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER)) / 32767.0f,
      0.0f, 1.0f);
  out.right_trigger = std::clamp(
      static_cast<float>(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)) / 32767.0f,
      0.0f, 1.0f);

  out.a_south = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH);
  out.b_east = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_EAST);
  out.x_west = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_WEST);
  out.y_north = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_NORTH);
  out.lb = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
  out.rb = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER);
  out.back = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_BACK);
  out.start = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_START);
  out.guide = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_GUIDE);
  out.dpad_up = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_UP);
  out.dpad_down = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_DOWN);
  out.dpad_left = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_LEFT);
  out.dpad_right = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
  out.left_stick_click = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_LEFT_STICK);
  out.right_stick_click = SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_RIGHT_STICK);
  return out;
}

} // namespace

void InputManager::poll(const mpt::config::AppConfig& cfg) {
  m_snapshot = GamepadSnapshot{};
  for (const auto& p : m_pads) {
    if (p.handle != nullptr) {
      merge_gamepad_snapshot(m_snapshot, read_pad(p.handle, cfg));
    }
  }
}

bool InputManager::trigger_rumble(float low_freq,
                                  float high_freq,
                                  std::uint32_t duration_ms,
                                  const mpt::config::AppConfig& cfg) {
  if (!cfg.vibration_enabled || !m_active_gamepad) {
    return false;
  }
  const Uint16 low = static_cast<Uint16>(std::clamp(low_freq, 0.0f, 1.0f) * 65535.0f);
  const Uint16 high = static_cast<Uint16>(std::clamp(high_freq, 0.0f, 1.0f) * 65535.0f);
  return SDL_RumbleGamepad(m_active_gamepad, low, high, duration_ms);
}

std::vector<ControllerInfo> InputManager::connected_controllers() const {
  std::vector<ControllerInfo> out;
  out.reserve(m_pads.size());
  for (const auto& p : m_pads) {
    out.push_back(p.info);
  }
  return out;
}

} // namespace mpt::input
