#pragma once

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

enum class ButtonPromptStyle : int {
  Auto = 0,
  Xbox = 1,
  PlayStation = 2,
  Nintendo = 3,
};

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
  bool vulkan_validation = false;

  // Controls
  float left_stick_deadzone = 0.15f;
  float right_stick_deadzone = 0.12f;
  float camera_sensitivity = 1.0f;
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
