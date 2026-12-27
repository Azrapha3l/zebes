#include "mpt/config/config.hpp"
#include "mpt/platform/platform.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <fstream>
#include <sstream>
#include <string_view>

namespace mpt::config {
namespace {

std::string_view trim(std::string_view sv) {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
    sv.remove_suffix(1);
  }
  return sv;
}

bool parse_bool(std::string_view sv, bool fallback) {
  if (sv == "1" || sv == "true" || sv == "TRUE" || sv == "on") {
    return true;
  }
  if (sv == "0" || sv == "false" || sv == "FALSE" || sv == "off") {
    return false;
  }
  return fallback;
}

int parse_int(std::string_view sv, int fallback) {
  int val = fallback;
  const auto res = std::from_chars(sv.data(), sv.data() + sv.size(), val);
  return res.ec == std::errc{} ? val : fallback;
}

float parse_float(std::string_view sv, float fallback) {
  try {
    std::size_t idx = 0;
    const float v = std::stof(std::string(sv), &idx);
    return idx == sv.size() ? v : fallback;
  } catch (...) {
    return fallback;
  }
}

std::string sanitize_uuid(std::string_view sv) {
  std::string out;
  out.reserve(32);
  for (char c : sv) {
    if (std::isxdigit(static_cast<unsigned char>(c))) {
      out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
  }
  return out.size() == 32 ? out : std::string{};
}

} // namespace

namespace {

struct KeyActionInfo {
  const char* id;
  const char* label;
  const char* binding;
};

// PrimeHack's default keyboard/mouse layout (WiimoteEmu.cpp / Nunchuk.cpp LoadDefaults).
constexpr std::array<KeyActionInfo, kKeyActionCount> kKeyActions{{
    {"move_forward", "Move Forward", "W"},
    {"move_back", "Move Back", "S"},
    {"move_left", "Strafe Left", "A"},
    {"move_right", "Strafe Right", "D"},
    {"fire", "Fire", "Mouse Left"},
    {"lock_on", "Lock On", "Mouse Right"},
    {"missile", "Missile", "F | Mouse Middle"},
    {"jump", "Jump", "Space"},
    {"morph_ball", "Morph Ball", "Left Ctrl | Right Ctrl"},
    {"map", "Map", "Tab"},
    {"pause", "Pause", "`"},
    {"beam_1", "Beam 1 / Visor 1", "1"},
    {"beam_2", "Beam 2 / Visor 2", "2"},
    {"beam_3", "Beam 3 / Visor 3", "3"},
    {"beam_4", "Beam 4 / Visor 4", "4"},
    {"visor", "Visor (hold)", "E"},
    {"grapple", "Grapple Lasso (Corruption)", "Left Shift | Right Shift"},
}};

const KeyActionInfo& key_info(KeyAction action) noexcept {
  const int i = std::clamp(static_cast<int>(action), 0, kKeyActionCount - 1);
  return kKeyActions[static_cast<std::size_t>(i)];
}

} // namespace

const char* key_action_id(KeyAction action) noexcept {
  return key_info(action).id;
}

const char* key_action_label(KeyAction action) noexcept {
  return key_info(action).label;
}

const char* default_key_binding(KeyAction action) noexcept {
  return key_info(action).binding;
}

KeyBindingList default_key_bindings() {
  KeyBindingList out;
  for (int i = 0; i < kKeyActionCount; ++i) {
    out[static_cast<std::size_t>(i)] = kKeyActions[static_cast<std::size_t>(i)].binding;
  }
  return out;
}

bool load_config(const std::filesystem::path& path, AppConfig& out_config, std::string* error_out) {
  out_config = AppConfig{};
  std::ifstream in(path, std::ios::binary);
  if (!in.is_open()) {
    if (error_out) {
      *error_out = "Configuration file not found; using defaults.";
    }
    return false;
  }

  std::string section;
  std::string line;
  while (std::getline(in, line)) {
    std::string_view sv = trim(line);
    if (sv.empty() || sv.front() == ';' || sv.front() == '#') {
      continue;
    }
    if (sv.front() == '[' && sv.back() == ']') {
      section = std::string(trim(sv.substr(1, sv.size() - 2)));
      continue;
    }
    const auto eq = sv.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }
    const auto key = trim(sv.substr(0, eq));
    const auto val = trim(sv.substr(eq + 1));

    if (section == "General") {
      if (key == "log_level") {
        out_config.log_level = std::clamp(parse_int(val, out_config.log_level), 0, 5);
      } else if (key == "show_fps_overlay") {
        out_config.show_fps_overlay = parse_bool(val, out_config.show_fps_overlay);
      } else if (key == "show_diagnostics_overlay") {
        out_config.show_diagnostics_overlay = parse_bool(val, out_config.show_diagnostics_overlay);
      }
    } else if (section == "Video") {
      if (key == "gpu_uuid") {
        out_config.gpu_uuid = sanitize_uuid(val);
      } else if (key == "display_mode") {
        const int dm = std::clamp(parse_int(val, static_cast<int>(out_config.display_mode)), 0, 2);
        out_config.display_mode = static_cast<DisplayMode>(dm);
      } else if (key == "window_width") {
        out_config.window_width = std::clamp(parse_int(val, out_config.window_width), 640, 7680);
      } else if (key == "window_height") {
        out_config.window_height = std::clamp(parse_int(val, out_config.window_height), 480, 4320);
      } else if (key == "vsync") {
        out_config.vsync = parse_bool(val, out_config.vsync);
      } else if (key == "smooth_motion") {
        out_config.smooth_motion = parse_bool(val, out_config.smooth_motion);
      } else if (key == "frame_rate_limit") {
        const int fr = std::clamp(parse_int(val, static_cast<int>(out_config.frame_rate_limit)), 0, 2);
        out_config.frame_rate_limit = static_cast<FrameRateLimit>(fr);
      } else if (key == "vulkan_validation") {
        out_config.vulkan_validation = parse_bool(val, out_config.vulkan_validation);
      } else if (key == "aspect_ratio") {
        out_config.aspect_ratio =
            static_cast<AspectRatio>(std::clamp(parse_int(val, static_cast<int>(out_config.aspect_ratio)), 0, 2));
      } else if (key == "internal_resolution") {
        out_config.internal_resolution = std::clamp(parse_int(val, out_config.internal_resolution), 1, 8);
      } else if (key == "texture_packs") {
        out_config.texture_packs = parse_bool(val, out_config.texture_packs);
      }
    } else if (section == "Controls") {
      if (key == "left_stick_deadzone") {
        out_config.left_stick_deadzone = std::clamp(parse_float(val, out_config.left_stick_deadzone), 0.0f, 0.50f);
      } else if (key == "right_stick_deadzone") {
        out_config.right_stick_deadzone = std::clamp(parse_float(val, out_config.right_stick_deadzone), 0.0f, 0.50f);
      } else if (key == "camera_sensitivity") {
        out_config.camera_sensitivity = std::clamp(parse_float(val, out_config.camera_sensitivity), 0.1f, 5.0f);
      } else if (key == "mouse_sensitivity") {
        out_config.mouse_sensitivity = std::clamp(parse_float(val, out_config.mouse_sensitivity), 1.0f, 100.0f);
      } else if (key == "cursor_speed") {
        out_config.cursor_speed = std::clamp(parse_float(val, out_config.cursor_speed), 0.25f, 3.0f);
      } else if (key == "invert_y") {
        out_config.invert_y = parse_bool(val, out_config.invert_y);
      } else if (key == "invert_x") {
        out_config.invert_x = parse_bool(val, out_config.invert_x);
      } else if (key == "dual_stick_controls") {
        out_config.dual_stick_controls = parse_bool(val, out_config.dual_stick_controls);
      } else if (key == "vibration_enabled") {
        out_config.vibration_enabled = parse_bool(val, out_config.vibration_enabled);
      } else if (key == "button_prompt_style") {
        const int ps = std::clamp(parse_int(val, static_cast<int>(out_config.button_prompt_style)), 0, 4);
        out_config.button_prompt_style = static_cast<ButtonPromptStyle>(ps);
      }
    } else if (section == "Keyboard") {
      for (int i = 0; i < kKeyActionCount; ++i) {
        if (key == kKeyActions[static_cast<std::size_t>(i)].id) {
          out_config.key_bindings[static_cast<std::size_t>(i)] = std::string(val);
        }
      }
    } else if (section == "Advanced") {
      if (key == "verbose_logging") {
        out_config.verbose_logging = parse_bool(val, out_config.verbose_logging);
      } else if (key == "pipeline_cache_enabled") {
        out_config.pipeline_cache_enabled = parse_bool(val, out_config.pipeline_cache_enabled);
      }
    }
  }
  return true;
}

bool save_config(const std::filesystem::path& path, const AppConfig& config, std::string* error_out) {
  std::ostringstream out;
  out << "; Zebes Configuration\n";
  out << "schema_version=" << AppConfig::kSchemaVersion << "\n\n";

  out << "[General]\n";
  out << "log_level=" << config.log_level << "\n";
  out << "show_fps_overlay=" << (config.show_fps_overlay ? 1 : 0) << "\n";
  out << "show_diagnostics_overlay=" << (config.show_diagnostics_overlay ? 1 : 0) << "\n\n";

  out << "[Video]\n";
  out << "gpu_uuid=" << config.gpu_uuid << "\n";
  out << "display_mode=" << static_cast<int>(config.display_mode) << "\n";
  out << "window_width=" << config.window_width << "\n";
  out << "window_height=" << config.window_height << "\n";
  out << "vsync=" << (config.vsync ? 1 : 0) << "\n";
  out << "frame_rate_limit=" << static_cast<int>(config.frame_rate_limit) << "\n";
  out << "smooth_motion=" << (config.smooth_motion ? 1 : 0) << "\n";
  out << "vulkan_validation=" << (config.vulkan_validation ? 1 : 0) << "\n";
  out << "aspect_ratio=" << static_cast<int>(config.aspect_ratio) << "\n";
  out << "internal_resolution=" << config.internal_resolution << "\n";
  out << "texture_packs=" << (config.texture_packs ? 1 : 0) << "\n\n";

  out << "[Controls]\n";
  out << "left_stick_deadzone=" << config.left_stick_deadzone << "\n";
  out << "right_stick_deadzone=" << config.right_stick_deadzone << "\n";
  out << "camera_sensitivity=" << config.camera_sensitivity << "\n";
  out << "cursor_speed=" << config.cursor_speed << "\n";
  out << "mouse_sensitivity=" << config.mouse_sensitivity << "\n";
  out << "invert_y=" << (config.invert_y ? 1 : 0) << "\n";
  out << "invert_x=" << (config.invert_x ? 1 : 0) << "\n";
  out << "dual_stick_controls=" << (config.dual_stick_controls ? 1 : 0) << "\n";
  out << "vibration_enabled=" << (config.vibration_enabled ? 1 : 0) << "\n";
  out << "button_prompt_style=" << static_cast<int>(config.button_prompt_style) << "\n\n";

  out << "[Keyboard]\n";
  out << "; Keys and mouse buttons in first-person play: SDL key names or Mouse Left/Right/Middle/X1/X2,\n";
  out << "; several joined by \" | \". Change them in F1 > Controls.\n";
  for (int i = 0; i < kKeyActionCount; ++i) {
    out << kKeyActions[static_cast<std::size_t>(i)].id << "=" << config.key_bindings[static_cast<std::size_t>(i)]
        << "\n";
  }
  out << "\n";

  out << "[Advanced]\n";
  out << "verbose_logging=" << (config.verbose_logging ? 1 : 0) << "\n";
  out << "pipeline_cache_enabled=" << (config.pipeline_cache_enabled ? 1 : 0) << "\n";

  const std::string text = out.str();
  return mpt::platform::atomic_write_file(
      path,
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()),
      error_out);
}

} // namespace mpt::config
