#include "test_harness.hpp"
#include "mpt/config/config.hpp"

#include <filesystem>
#include <fstream>

MPT_TEST(config_save_and_load_roundtrip) {
  const auto temp_dir = std::filesystem::temp_directory_path() / "mpt_test_cfg";
  std::filesystem::create_directories(temp_dir);
  const auto ini_path = temp_dir / "test_mpt.ini";
  std::filesystem::remove(ini_path);

  mpt::config::AppConfig saved{};
  saved.log_level = 1;
  saved.show_fps_overlay = true;
  saved.show_diagnostics_overlay = true;
  saved.gpu_uuid = "0123456789abcdef0123456789abcdef";
  saved.display_mode = mpt::config::DisplayMode::BorderlessFullscreen;
  saved.window_width = 1920;
  saved.window_height = 1080;
  saved.vsync = false;
  saved.frame_rate_limit = mpt::config::FrameRateLimit::MonitorRefresh;
  saved.smooth_motion = true;
  saved.vulkan_validation = true;
  saved.left_stick_deadzone = 0.22f;
  saved.right_stick_deadzone = 0.18f;
  saved.camera_sensitivity = 1.75f;
  saved.mouse_sensitivity = 22.5f;
  saved.key_bindings[static_cast<std::size_t>(mpt::config::KeyAction::Pause)] = "=";
  saved.key_bindings[static_cast<std::size_t>(mpt::config::KeyAction::Map)] = "";
  saved.invert_y = true;
  saved.invert_x = true;
  saved.dual_stick_controls = false;
  saved.aspect_ratio = mpt::config::AspectRatio::Stretch;
  saved.internal_resolution = 4;
  saved.vibration_enabled = false;
  saved.button_prompt_style = mpt::config::ButtonPromptStyle::PlayStation;
  saved.verbose_logging = true;
  saved.pipeline_cache_enabled = false;

  std::string err;
  MPT_CHECK(mpt::config::save_config(ini_path, saved, &err));

  mpt::config::AppConfig loaded{};
  MPT_CHECK(mpt::config::load_config(ini_path, loaded, &err));

  MPT_CHECK_EQ(loaded.log_level, 1);
  MPT_CHECK_EQ(loaded.show_fps_overlay, true);
  MPT_CHECK_EQ(loaded.show_diagnostics_overlay, true);
  MPT_CHECK_EQ(loaded.gpu_uuid, saved.gpu_uuid);
  MPT_CHECK_EQ(static_cast<int>(loaded.display_mode), 1);
  MPT_CHECK_EQ(loaded.window_width, 1920);
  MPT_CHECK_EQ(loaded.window_height, 1080);
  MPT_CHECK_EQ(loaded.vsync, false);
  MPT_CHECK_EQ(static_cast<int>(loaded.frame_rate_limit), 1);
  MPT_CHECK_EQ(loaded.smooth_motion, true);
  MPT_CHECK_EQ(loaded.vulkan_validation, true);
  MPT_CHECK_NEAR(loaded.left_stick_deadzone, 0.22f, 1e-4f);
  MPT_CHECK_NEAR(loaded.right_stick_deadzone, 0.18f, 1e-4f);
  MPT_CHECK_NEAR(loaded.camera_sensitivity, 1.75f, 1e-4f);
  MPT_CHECK_NEAR(loaded.mouse_sensitivity, 22.5f, 1e-4f);
  MPT_CHECK_EQ(loaded.key_bindings[static_cast<std::size_t>(mpt::config::KeyAction::Pause)], std::string("="));
  MPT_CHECK(loaded.key_bindings[static_cast<std::size_t>(mpt::config::KeyAction::Map)].empty());
  MPT_CHECK_EQ(loaded.key_bindings[static_cast<std::size_t>(mpt::config::KeyAction::Missile)],
               std::string("F | Mouse Middle"));
  MPT_CHECK_EQ(loaded.invert_y, true);
  MPT_CHECK_EQ(loaded.invert_x, true);
  MPT_CHECK_EQ(loaded.dual_stick_controls, false);
  MPT_CHECK_EQ(static_cast<int>(loaded.aspect_ratio), 2);
  MPT_CHECK_EQ(loaded.internal_resolution, 4);
  MPT_CHECK_EQ(loaded.vibration_enabled, false);
  MPT_CHECK_EQ(static_cast<int>(loaded.button_prompt_style), 2);
  MPT_CHECK_EQ(loaded.verbose_logging, true);
  MPT_CHECK_EQ(loaded.pipeline_cache_enabled, false);

  std::filesystem::remove_all(temp_dir);
}

MPT_TEST(config_clamps_invalid_values) {
  const auto temp_dir = std::filesystem::temp_directory_path() / "mpt_test_cfg_bad";
  std::filesystem::create_directories(temp_dir);
  const auto ini_path = temp_dir / "bad.ini";
  {
    std::ofstream out(ini_path);
    out << "[Video]\n"
        << "gpu_uuid=NOT_HEX\n"
        << "display_mode=99\n"
        << "window_width=10\n"
        << "internal_resolution=40\n"
        << "aspect_ratio=-3\n"
        << "[Controls]\n"
        << "left_stick_deadzone=9.0\n";
  }

  mpt::config::AppConfig loaded{};
  MPT_CHECK(mpt::config::load_config(ini_path, loaded));
  MPT_CHECK(loaded.gpu_uuid.empty());
  MPT_CHECK_EQ(static_cast<int>(loaded.display_mode), 2);
  MPT_CHECK_EQ(loaded.window_width, 640);
  MPT_CHECK_EQ(loaded.internal_resolution, 8);
  MPT_CHECK_EQ(static_cast<int>(loaded.aspect_ratio), 0);
  MPT_CHECK_NEAR(loaded.left_stick_deadzone, 0.50f, 1e-5f);

  std::filesystem::remove_all(temp_dir);
}
