#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

namespace mpt::config {

enum class DisplayMode : int {
  Windowed = 0,
  BorderlessFullscreen = 1,
  Fullscreen = 2,
};

enum class FrameRateLimit : int {
  Fps60 = 0,
  MonitorRefresh = 1,
  Uncapped = 2,
};

enum class AspectRatio : int {
  Widescreen = 0, // the games render 16:9 (Wii TV setting), shown at 16:9 with side bars
  Standard = 1,   // the games render 4:3 (Wii TV setting), shown at 4:3
  Stretch = 2,    // 16:9 games stretched over the whole window
};

enum class ButtonPromptStyle : int {
  Auto = 0,
  Xbox = 1,
  PlayStation = 2,
  Nintendo = 3,
  Wii = 4, // the games' own Wii button icons
};

// Keyboard and mouse actions in first-person play (Dual-Stick Controls), each bound to one or more
// keys or mouse buttons. A binding is SDL key names and "Mouse Left/Right/Middle/X1/X2" joined by
// " | " (src/input key_bindings.hpp reads them), e.g. "F | Mouse Middle"; empty leaves it unbound.
enum class KeyAction : int {
  MoveForward,
  MoveBack,
  MoveLeft,
  MoveRight,
  Fire,
  LockOn,
  Missile,
  Jump,
  MorphBall,
  Map,
  Pause,
  Beam1,
  Beam2,
  Beam3,
  Beam4,
  Visor, // held with Beam 1-4 (or the mouse wheel) picks a visor; alone, the Combat visor
  Grapple,
  Count,
};
inline constexpr int kKeyActionCount = static_cast<int>(KeyAction::Count);
using KeyBindingList = std::array<std::string, kKeyActionCount>;

const char* key_action_id(KeyAction action) noexcept;    // the ini key, e.g. "move_forward"
const char* key_action_label(KeyAction action) noexcept; // e.g. "Move Forward"
const char* default_key_binding(KeyAction action) noexcept;
KeyBindingList default_key_bindings();

struct AppConfig {
  static constexpr int kSchemaVersion = 1;

  // General
  int log_level = 2; // Info (0=Trace .. 5=Fatal)
  bool show_fps_overlay = false;
  bool show_diagnostics_overlay = false;

  // Video
  std::string gpu_uuid; // 32 lowercase hex chars; empty = Auto discrete GPU preference
  DisplayMode display_mode = DisplayMode::Windowed;
  int window_width = 1280;
  int window_height = 720;
  bool vsync = true;
  FrameRateLimit frame_rate_limit = FrameRateLimit::Fps60;
  // In-between frames on displays faster than 60 Hz (gx_smooth_motion.hpp).
  bool smooth_motion = false;
  bool vulkan_validation = false;
  AspectRatio aspect_ratio = AspectRatio::Widescreen;
  int internal_resolution = 2; // EFB scale: 1 = native Wii (640x528), up to 8
  bool texture_packs = true;   // load HD texture packs from <game folder>/texture-pack

  // Controls
  float left_stick_deadzone = 0.15f;
  float right_stick_deadzone = 0.12f;
  float camera_sensitivity = 1.0f;
  // Menu cursor speed (right stick moves the pointer in the Trilogy menu and in-game menus).
  float cursor_speed = 1.0f;
  // Mouse look in first-person play (PrimeHack's camera sensitivity; its default is 15).
  float mouse_sensitivity = 15.0f;
  // Keyboard and mouse bindings in play ([Keyboard] in zebes.ini), PrimeHack's layout by default.
  KeyBindingList key_bindings = default_key_bindings();
  bool invert_y = false;
  bool invert_x = false;
  // PrimeHack-style first-person controls: the right stick turns the camera and buttons pick
  // beams and visors directly (games with support: Metroid Prime). Off = Wii Remote pointer.
  bool dual_stick_controls = true;
  bool vibration_enabled = true;
  ButtonPromptStyle button_prompt_style = ButtonPromptStyle::Auto;

  // Advanced
  bool verbose_logging = false;
  bool pipeline_cache_enabled = true;
};

bool load_config(const std::filesystem::path& path, AppConfig& out_config, std::string* error_out = nullptr);
bool save_config(const std::filesystem::path& path, const AppConfig& config, std::string* error_out = nullptr);

} // namespace mpt::config
