#pragma once

#include "mpt/config/config.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

struct SDL_Gamepad;
typedef union SDL_Event SDL_Event;

namespace mpt::input {

enum class ControllerFamily {
  Generic = 0,
  Xbox,
  PlayStation,
  Nintendo,
};

struct StickVec2 {
  float x = 0.0f;
  float y = 0.0f;
};

struct ControllerInfo {
  std::uint32_t instance_id = 0;
  std::string name;
  ControllerFamily family = ControllerFamily::Generic;
  bool has_gyro = false;
  bool has_rumble = false;
};

struct GamepadSnapshot {
  bool connected = false;
  StickVec2 left_stick{};
  StickVec2 right_stick{};
  float left_trigger = 0.0f;
  float right_trigger = 0.0f;
  bool a_south = false;
  bool b_east = false;
  bool x_west = false;
  bool y_north = false;
  bool lb = false;
  bool rb = false;
  bool back = false;
  bool start = false;
  bool guide = false;
  bool dpad_up = false;
  bool dpad_down = false;
  bool dpad_left = false;
  bool dpad_right = false;
  bool left_stick_click = false;
  bool right_stick_click = false;
};

// Pure math helpers (unit-testable without SDL initialization)
StickVec2 apply_radial_deadzone(float raw_x, float raw_y, float deadzone) noexcept;
ControllerFamily resolve_prompt_family(mpt::config::ButtonPromptStyle style,
                                       ControllerFamily detected) noexcept;
const char* family_display_name(ControllerFamily family) noexcept;
// Folds one controller's state into `into`, so every connected controller drives player one:
// buttons are or-ed, each stick takes the one pushed furthest, each trigger the one pulled furthest.
void merge_gamepad_snapshot(GamepadSnapshot& into, const GamepadSnapshot& pad) noexcept;

class InputManager {
public:
  InputManager() = default;
  ~InputManager();

  InputManager(const InputManager&) = delete;
  InputManager& operator=(const InputManager&) = delete;

  void init();
  void shutdown();

  // Processes SDL gamepad hotplug & tracks last input modality.
  void handle_event(const SDL_Event& ev);

  // Polls every connected gamepad, applying deadzones from `cfg`, merged into one snapshot.
  void poll(const mpt::config::AppConfig& cfg);

  bool trigger_rumble(float low_freq, float high_freq, std::uint32_t duration_ms,
                      const mpt::config::AppConfig& cfg);

  // The active controller is the one used last (its button prompts and rumble); input comes from all.
  bool has_active_controller() const noexcept { return m_active_gamepad != nullptr; }
  const ControllerInfo& active_controller() const noexcept { return m_active_info; }
  std::vector<ControllerInfo> connected_controllers() const;
  const GamepadSnapshot& snapshot() const noexcept { return m_snapshot; }
  bool last_input_was_gamepad() const noexcept { return m_last_was_gamepad; }

private:
  struct OpenPad {
    std::uint32_t instance_id = 0;
    SDL_Gamepad* handle = nullptr;
    ControllerInfo info{};
  };

  void open_device(std::uint32_t instance_id);
  void close_device(std::uint32_t instance_id);
  void select_primary();
  void make_active(std::uint32_t instance_id);

  std::vector<OpenPad> m_pads;
  SDL_Gamepad* m_active_gamepad = nullptr;
  ControllerInfo m_active_info{};
  GamepadSnapshot m_snapshot{};
  bool m_last_was_gamepad = false;
};

} // namespace mpt::input
