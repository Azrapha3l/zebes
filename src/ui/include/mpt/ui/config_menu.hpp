#pragma once

#include "mpt/achievements/achievements.hpp"
#include "mpt/config/config.hpp"
#include "mpt/ui/achievements_ui.hpp"
#include "mpt/diagnostics/frame_timer.hpp"
#include "mpt/input/input_manager.hpp"
#include "mpt/gfx/vulkan/vk_context.hpp"

#include <filesystem>
#include <string>

struct SDL_Window;
struct ImFont;
typedef union SDL_Event SDL_Event;

namespace mpt::ui {

class ConfigMenu {
public:
  bool init(SDL_Window* window, mpt::vk::VkContext& vk);
  void shutdown();

  // Returns true if the event was consumed by the menu/toggle shortcut.
  bool handle_event(const SDL_Event& ev,
                    mpt::config::AppConfig& cfg,
                    const std::filesystem::path& config_path);

  void apply_window_requests(SDL_Window* window,
                             mpt::config::AppConfig& cfg,
                             mpt::vk::VkContext& vk);

  void render(VkCommandBuffer cmd,
              VkExtent2D extent,
              mpt::config::AppConfig& cfg,
              const std::filesystem::path& config_path,
              mpt::vk::VkContext& vk,
              mpt::input::InputManager& input,
              const mpt::diag::FrameStats& frame_stats);

  bool is_open() const noexcept { return m_open; }
  // "Quit Game" was confirmed in the menu: the application should close.
  bool quit_requested() const noexcept { return m_quit_requested; }
  // "Trilogy Menu" was confirmed: the runtime should go back to the Trilogy menu (offered while
  // one of the games runs, see set_trilogy_menu_available).
  bool trilogy_menu_requested() const noexcept { return m_trilogy_menu_requested; }
  void set_trilogy_menu_available(bool available) noexcept { m_trilogy_menu_available = available; }
  void request_trilogy_menu() noexcept { m_trilogy_menu_requested = true; }
  // Shows a page of the menu the next time it draws (0 General .. 4 Advanced; 3 Achievements).
  void request_tab(int tab) noexcept { m_requested_tab = tab; }
  // While a game runs the welcome card is replaced by a short corner hint.
  void set_guest_running(bool running) noexcept { m_guest_running = running; }
  // A short message in the top-left corner for about four seconds.
  void show_toast(std::string text) {
    m_toast = std::move(text);
    m_toast_frames = 240;
  }
  void set_open(bool open, mpt::config::AppConfig& cfg, const std::filesystem::path& config_path);
  // Achievements for the F1 page and the unlock popups (may be null).
  void set_achievements(mpt::ach::Tracker* tracker) noexcept {
    m_achievements = tracker;
    if (tracker && tracker->active()) {
      m_ach_game_tab = static_cast<int>(tracker->game());
    }
  }

private:
  void draw_welcome_shell(float scale,
                          const mpt::config::AppConfig& cfg,
                          const mpt::vk::VkContext& vk,
                          const mpt::input::InputManager& input,
                          const mpt::diag::FrameStats& frame_stats);
  void draw_menu_overlay(float scale,
                         mpt::config::AppConfig& cfg,
                         const std::filesystem::path& config_path,
                         mpt::vk::VkContext& vk,
                         mpt::input::InputManager& input);
  void draw_tab_general(mpt::config::AppConfig& cfg, const std::filesystem::path& config_path);
  void draw_tab_video(mpt::config::AppConfig& cfg, mpt::vk::VkContext& vk);
  void draw_tab_controls(mpt::config::AppConfig& cfg, mpt::input::InputManager& input);
  void draw_tab_advanced(mpt::config::AppConfig& cfg, mpt::vk::VkContext& vk);
  void draw_fps_overlay(float scale, const mpt::diag::FrameStats& stats);
  void draw_diagnostics_overlay(float scale,
                                const mpt::vk::VkContext& vk,
                                const mpt::diag::FrameStats& stats);

  mpt::ach::Tracker* m_achievements = nullptr;
  AchievementPopups m_ach_popups;
  int m_ach_game_tab = 0;
  bool m_initialized = false;
  bool m_open = false;
  bool m_quit_requested = false;
  bool m_trilogy_menu_requested = false;
  bool m_trilogy_menu_available = false;
  bool m_guest_running = false;
  int m_hint_frames = 0; // frames the corner hint has been shown
  std::string m_toast;
  int m_toast_frames = 0;
  bool m_display_mode_dirty = true;
  bool m_back_down = false;
  bool m_start_down = false;
  int m_active_tab = 0;
  int m_requested_tab = -1;
  int m_focus_tab_frames = 0;
  int m_focus_tab_target = -1;
  float m_applied_style_scale = -1.0f;
  // Keyboard rebinding: the action waiting for a key or mouse button (-1: none), and whether the
  // press is added to its keys (Shift-click) instead of replacing them.
  int m_capture_action = -1;
  bool m_capture_add = false;

  ImFont* m_font_body = nullptr;
  ImFont* m_font_header = nullptr;
};

} // namespace mpt::ui
