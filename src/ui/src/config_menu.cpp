#include "mpt/ui/config_menu.hpp"
#include "mpt/input/key_bindings.hpp"
#include "mpt/ui/option_rows.hpp"
#include "mpt/ui/visor_theme.hpp"
#include "mpt/diagnostics/log.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <string>

namespace mpt::ui {
namespace {

const char* prompt_footer_text(mpt::input::ControllerFamily fam, bool pad_mode) {
  if (!pad_mode) {
    return "[Arrows / Mouse] Navigate    [Enter / Click] Select    [Q / E] Switch Tab    [F1 / Esc] Close";
  }
  switch (fam) {
  case mpt::input::ControllerFamily::PlayStation:
    return "[D-Pad / LS] Navigate    [Cross] Select    [Circle] Close    [L1 / R1] Tab    [Options+Share] Toggle";
  case mpt::input::ControllerFamily::Nintendo:
    return "[D-Pad / LS] Navigate    [A] Select    [B] Close    [L / R] Tab    [+ / -] Toggle";
  case mpt::input::ControllerFamily::Xbox:
  default:
    return "[D-Pad / LS] Navigate    [A] Select    [B] Close    [LB / RB] Tab    [Back+Start] Toggle";
  }
}

void draw_stick_widget(ImDrawList* dl, ImVec2 center, float radius,
                       mpt::input::StickVec2 val, const char* label) {
  dl->AddCircleFilled(center, radius, IM_COL32(10, 22, 34, 210), 24);
  dl->AddCircle(center, radius, VisorPalette::CyanDimU32, 24, 1.5f);
  dl->AddLine(ImVec2(center.x - radius, center.y), ImVec2(center.x + radius, center.y),
              IM_COL32(56, 217, 245, 45), 1.0f);
  dl->AddLine(ImVec2(center.x, center.y - radius), ImVec2(center.x, center.y + radius),
              IM_COL32(56, 217, 245, 45), 1.0f);
  const ImVec2 dot(center.x + val.x * (radius * 0.78f), center.y + val.y * (radius * 0.78f));
  dl->AddCircleFilled(dot, radius * 0.22f, VisorPalette::AmberU32, 16);
  const ImVec2 ts = ImGui::CalcTextSize(label);
  dl->AddText(ImVec2(center.x - ts.x * 0.5f, center.y + radius + 4.0f),
              VisorPalette::TextMutedU32, label);
}

} // namespace

bool ConfigMenu::init(SDL_Window* window, mpt::vk::VkContext& vk) {
  if (m_initialized) {
    return true;
  }
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
  io.IniFilename = nullptr;

  ImFontConfig fcfg{};
  fcfg.OversampleH = 2;
  const char* font_paths[] = {
      "C:/Windows/Fonts/segoeui.ttf",
      "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
      "/usr/share/fonts/TTF/DejaVuSans.ttf",
  };
  for (const char* p : font_paths) {
    if (std::FILE* f = std::fopen(p, "rb")) {
      std::fclose(f);
      if (!m_font_body) {
        m_font_body = io.Fonts->AddFontFromFileTTF(p, 24.0f, &fcfg);
      }
      if (!m_font_header) {
        m_font_header = io.Fonts->AddFontFromFileTTF(p, 38.0f, &fcfg);
      }
    }
  }
  if (!m_font_body) {
    m_font_body = io.Fonts->AddFontDefault();
  }
  if (!m_font_header) {
    m_font_header = m_font_body;
  }

  apply_visor_theme(1.0f);

  if (!ImGui_ImplSDL3_InitForVulkan(window)) {
    MPT_LOG_ERROR(mpt::diag::LogCategory::UI, "ImGui_ImplSDL3_InitForVulkan failed.");
    return false;
  }
  if (!vk.init_imgui_vulkan()) {
    ImGui_ImplSDL3_Shutdown();
    return false;
  }

  m_initialized = true;
  m_display_mode_dirty = true;
  return true;
}

void ConfigMenu::shutdown() {
  if (!m_initialized) {
    return;
  }
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  m_font_body = nullptr;
  m_font_header = nullptr;
  m_initialized = false;
}

void ConfigMenu::set_open(bool open,
                          mpt::config::AppConfig& cfg,
                          const std::filesystem::path& config_path) {
  if (m_open == open) {
    return;
  }
  m_open = open;
  if (open) {
    m_focus_tab_target = m_active_tab;
    m_focus_tab_frames = 0;
  } else {
    mpt::config::save_config(config_path, cfg);
  }
}

bool ConfigMenu::handle_event(const SDL_Event& ev,
                              mpt::config::AppConfig& cfg,
                              const std::filesystem::path& config_path) {
  if (!m_initialized) {
    return false;
  }

  if (m_capture_action >= 0) {
    // Waiting for a key or mouse button for a keyboard binding (F1 > Controls).
    auto& binding = cfg.key_bindings[static_cast<std::size_t>(m_capture_action)];
    if (!m_open) {
      m_capture_action = -1;
    } else if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat &&
               (ev.key.scancode == SDL_SCANCODE_ESCAPE || ev.key.scancode == SDL_SCANCODE_F1 ||
                ev.key.scancode == SDL_SCANCODE_F11 || ev.key.scancode == SDL_SCANCODE_F12)) {
      m_capture_action = -1; // cancelled (these keys stay with the menu, fullscreen and reports)
      return true;
    } else if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat && ev.key.scancode == SDL_SCANCODE_DELETE) {
      binding.clear();
      m_capture_action = -1;
      mpt::config::save_config(config_path, cfg);
      return true;
    } else if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) {
      m_capture_action = -1;
      return true;
    } else if (const int code = mpt::input::binding_code_from_event(ev); code >= 0) {
      std::vector<int> codes = m_capture_add ? mpt::input::parse_binding(binding) : std::vector<int>{};
      if (std::find(codes.begin(), codes.end(), code) == codes.end()) {
        codes.push_back(code);
      }
      binding = mpt::input::format_binding(codes);
      m_capture_action = -1;
      mpt::config::save_config(config_path, cfg);
      return true;
    } else if (ev.type == SDL_EVENT_KEY_DOWN || ev.type == SDL_EVENT_KEY_UP ||
               ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN || ev.type == SDL_EVENT_MOUSE_BUTTON_UP) {
      return true;
    }
  }

  if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
    if (ev.key.scancode == SDL_SCANCODE_F1) {
      set_open(!m_open, cfg, config_path);
      return true;
    }
    if (ev.key.scancode == SDL_SCANCODE_ESCAPE && m_open &&
        !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) {
      set_open(false, cfg, config_path);
      return true;
    }
    if (ev.key.scancode == SDL_SCANCODE_F11 ||
        (ev.key.scancode == SDL_SCANCODE_RETURN && (ev.key.mod & SDL_KMOD_ALT))) {
      cfg.display_mode = (cfg.display_mode == mpt::config::DisplayMode::Windowed)
                             ? mpt::config::DisplayMode::BorderlessFullscreen
                             : mpt::config::DisplayMode::Windowed;
      m_display_mode_dirty = true;
      mpt::config::save_config(config_path, cfg);
      return true;
    }
  }

  if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || ev.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
    const bool down = (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN);
    if (ev.gbutton.button == SDL_GAMEPAD_BUTTON_BACK) {
      m_back_down = down;
    }
    if (ev.gbutton.button == SDL_GAMEPAD_BUTTON_START) {
      m_start_down = down;
    }
    if (down && ((m_back_down && m_start_down) || ev.gbutton.button == SDL_GAMEPAD_BUTTON_GUIDE)) {
      set_open(!m_open, cfg, config_path);
      return true;
    }
  }

  ImGui_ImplSDL3_ProcessEvent(&ev);
  return m_open;
}

void ConfigMenu::apply_window_requests(SDL_Window* window,
                                       mpt::config::AppConfig& cfg,
                                       mpt::vk::VkContext& vk) {
  if (!m_display_mode_dirty) {
    return;
  }
  m_display_mode_dirty = false;
  switch (cfg.display_mode) {
  case mpt::config::DisplayMode::Windowed:
    SDL_SetWindowFullscreen(window, false);
    SDL_SetWindowBordered(window, true);
    SDL_SetWindowSize(window, cfg.window_width, cfg.window_height);
    break;
  case mpt::config::DisplayMode::BorderlessFullscreen:
    SDL_SetWindowFullscreenMode(window, nullptr);
    SDL_SetWindowFullscreen(window, true);
    break;
  case mpt::config::DisplayMode::Fullscreen: {
    const SDL_DisplayID did = SDL_GetDisplayForWindow(window);
    const SDL_DisplayMode* dm = SDL_GetDesktopDisplayMode(did);
    SDL_SetWindowFullscreenMode(window, dm);
    SDL_SetWindowFullscreen(window, true);
    break;
  }
  }
  vk.request_swapchain_rebuild();
}

void ConfigMenu::render(VkCommandBuffer cmd,
                        VkExtent2D extent,
                        mpt::config::AppConfig& cfg,
                        const std::filesystem::path& config_path,
                        mpt::vk::VkContext& vk,
                        mpt::input::InputManager& input,
                        const mpt::diag::FrameStats& frame_stats) {
  if (!m_initialized) {
    return;
  }

  const float scale = std::max(0.65f, static_cast<float>(extent.height) / 1080.0f);
  if (std::abs(m_applied_style_scale - scale) > 0.02f) {
    apply_visor_theme(scale);
    m_applied_style_scale = scale;
  }

  ImGui_ImplVulkan_NewFrame();
  ImGui_ImplSDL3_NewFrame();
  ImGui::NewFrame();
  ImGui::GetIO().FontGlobalScale = scale;

  if (!m_open && !m_guest_running) {
    draw_welcome_shell(scale, cfg, vk, input, frame_stats);
  } else if (!m_open) {
    // In game: a small hint in the corner for the first ~6 seconds, then nothing.
    if (m_hint_frames < 360) {
      ++m_hint_frames;
      ImGui::SetNextWindowPos(ImVec2(12.0f * scale, 12.0f * scale), ImGuiCond_Always);
      ImGui::SetNextWindowBgAlpha(0.55f);
      ImGui::Begin("##visor_hint", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                       ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs);
      ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.18f, 1.0f), "[F1] / [Back + Start] / [Guide]: Visor Configuration Menu");
      ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.18f, 1.0f), "[F12] / [Touchpad]: save a problem report");
      ImGui::End();
    }
  } else {
    draw_menu_overlay(scale, cfg, config_path, vk, input);
  }

  if (m_toast_frames > 0) {
    --m_toast_frames;
    const ImGuiIO& tio = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(tio.DisplaySize.x - 12.0f * scale, 12.0f * scale), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.7f);
    ImGui::Begin("##visor_toast", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs);
    ImGui::TextColored(ImVec4(0.22f, 0.85f, 0.96f, 1.0f), "%s", m_toast.c_str());
    ImGui::End();
  }
  m_ach_popups.draw(m_achievements, scale);
  if (cfg.show_fps_overlay) {
    draw_fps_overlay(scale, frame_stats);
  }
  if (cfg.show_diagnostics_overlay) {
    draw_diagnostics_overlay(scale, vk, frame_stats);
  }

  ImGui::Render();
  ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd);
}

void ConfigMenu::draw_welcome_shell(float scale,
                                    const mpt::config::AppConfig& cfg,
                                    const mpt::vk::VkContext& vk,
                                    const mpt::input::InputManager& input,
                                    const mpt::diag::FrameStats& frame_stats) {
  const ImGuiIO& io = ImGui::GetIO();
  const float w = std::min(io.DisplaySize.x * 0.72f, 920.0f * scale);
  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                          ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(w, 0.0f), ImGuiCond_Always);
  ImGui::Begin("##visor_shell", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
               ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);

  ImDrawList* dl = ImGui::GetWindowDrawList();
  draw_visor_corner_brackets(dl, ImGui::GetWindowPos(),
                             ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowSize().x,
                                    ImGui::GetWindowPos().y + ImGui::GetWindowSize().y),
                             scale, VisorPalette::CyanU32);

  ImGui::PushFont(m_font_header);
  ImGui::TextColored(ImVec4(0.22f, 0.85f, 0.96f, 1.0f), "METROID PRIME TRILOGY");
  ImGui::PopFont();
  ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.18f, 1.0f),
                     "NATIVE PC RECOMPILATION  //  MILESTONE 1 FOUNDATION");
  ImGui::Separator();
  ImGui::Spacing();

  const auto* gpu = vk.active_gpu();
  ImGui::Text("Vulkan 1.3 Device : %s", gpu ? gpu->name.c_str() : "None");
  ImGui::Text("Swapchain         : %u x %u  (VSync: %s | Validation: %s)",
              vk.swapchain_extent().width, vk.swapchain_extent().height,
              cfg.vsync ? "On" : "Off", vk.validation_active() ? "On" : "Off");
  if (input.has_active_controller()) {
    const auto& pad = input.active_controller();
    ImGui::Text("Controller        : %s [%s]  (Gyro: %s, Rumble: %s)",
                pad.name.c_str(), mpt::input::family_display_name(pad.family),
                pad.has_gyro ? "Yes" : "No", pad.has_rumble ? "Yes" : "No");
  } else {
    ImGui::TextDisabled("Controller        : No gamepad detected (plug in via USB/Bluetooth anytime)");
  }
  ImGui::Text("Frame Rate        : %.1f FPS  (%.2f ms avg)",
              frame_stats.current_fps, frame_stats.avg_frame_ms);

  ImGui::Spacing();
  ImGui::Separator();
  ImGui::Spacing();
  ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.18f, 1.0f),
                     "Press [F1] or [Back + Start] / [Guide] to open Visor Configuration Menu");
  ImGui::End();
}

void ConfigMenu::draw_menu_overlay(float scale,
                                   mpt::config::AppConfig& cfg,
                                   const std::filesystem::path& config_path,
                                   mpt::vk::VkContext& vk,
                                   mpt::input::InputManager& input) {
  const ImGuiIO& io = ImGui::GetIO();
  ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(2, 8, 16, 150));

  const float w = std::min(io.DisplaySize.x * 0.90f, 1360.0f * scale);
  const float h = io.DisplaySize.y - 44.0f * scale;
  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                          ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
  ImGui::Begin("##visor_menu", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);

  ImDrawList* dl = ImGui::GetWindowDrawList();
  const ImVec2 win_min = ImGui::GetWindowPos();
  const ImVec2 win_max(win_min.x + ImGui::GetWindowSize().x, win_min.y + ImGui::GetWindowSize().y);
  draw_visor_corner_brackets(dl, win_min, win_max, scale, VisorPalette::CyanU32);

  // Header
  ImGui::PushFont(m_font_header);
  ImGui::TextColored(ImVec4(0.22f, 0.85f, 0.96f, 1.0f), "VISOR CONFIGURATION");
  ImGui::PopFont();
  ImGui::SameLine();
  ImGui::SetCursorPosY(ImGui::GetCursorPosY() + 10.0f * scale);
  ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.18f, 1.0f), "  //  ZEBES");

  // Top-right close X button
  {
    const float bx = 38.0f * scale;
    ImGui::SameLine(ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x - bx);
    const ImVec2 bp = ImGui::GetCursorScreenPos();
    ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
    const bool close_clicked = ImGui::InvisibleButton("##close_btn", ImVec2(bx, bx), ImGuiButtonFlags_EnableNav);
    ImGui::PopStyleColor();
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
    const ImU32 col = hot ? VisorPalette::AmberU32 : VisorPalette::CyanU32;
    if (hot) {
      dl->AddRectFilled(bp, ImVec2(bp.x + bx, bp.y + bx), IM_COL32(56, 217, 245, 36), 5.0f * scale);
    }
    const float m = bx * 0.28f;
    dl->AddLine(ImVec2(bp.x + m, bp.y + m), ImVec2(bp.x + bx - m, bp.y + bx - m), col, 2.5f * scale);
    dl->AddLine(ImVec2(bp.x + bx - m, bp.y + m), ImVec2(bp.x + m, bp.y + bx - m), col, 2.5f * scale);
    if (close_clicked) {
      set_open(false, cfg, config_path);
    }
  }

  static constexpr std::array<const char*, 5> kTabs = {"General", "Video", "Controls", "Achievements", "Advanced"};
  static int focused_tab = -1;

  const bool any_popup = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId);
  if (!any_popup) {
    const int step =
        (ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false) || ImGui::IsKeyPressed(ImGuiKey_E, false)) ? 1
        : (ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false) || ImGui::IsKeyPressed(ImGuiKey_Q, false)) ? -1
                                                                                                   : 0;
    if (step != 0) {
      m_requested_tab = (m_active_tab + step + static_cast<int>(kTabs.size())) % static_cast<int>(kTabs.size());
      if (focused_tab >= 0) {
        m_focus_tab_target = m_requested_tab;
        m_focus_tab_frames = 0;
      }
    }
  }

  const bool down_from_tab =
      focused_tab >= 0 && ImGui::GetCurrentContext()->NavCursorVisible && !any_popup &&
      (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadDown) ||
       ImGui::IsKeyPressed(ImGuiKey_GamepadLStickDown) ||
       ImGui::IsKeyPressed(ImGuiKey_DownArrow));
  opt_focus_first(down_from_tab);

  const float footer_h = ImGui::GetFontSize() * 1.9f;
  if (ImGui::BeginTabBar("##visor_tabs", ImGuiTabBarFlags_NoTabListScrollingButtons)) {
    for (int i = 0; i < static_cast<int>(kTabs.size()); ++i) {
      const ImGuiTabItemFlags tflags = (m_requested_tab == i) ? ImGuiTabItemFlags_SetSelected : 0;
      const bool lit = (focused_tab == i) && ImGui::GetCurrentContext()->NavCursorVisible;
      ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
      char lbl[64]{};
      std::snprintf(lbl, sizeof(lbl), "   %s   ", kTabs[static_cast<std::size_t>(i)]);
      const bool tab_open = ImGui::BeginTabItem(lbl, nullptr, tflags);
      ImGui::PopStyleColor();

      if (m_focus_tab_target == i) {
        ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
        ImGui::GetCurrentContext()->NavCursorVisible = true;
        if (++m_focus_tab_frames >= 3) {
          m_focus_tab_target = -1;
          m_focus_tab_frames = 0;
        }
      }
      if (lit) {
        const ImVec2 a = ImGui::GetItemRectMin();
        const ImVec2 b = ImGui::GetItemRectMax();
        dl->AddRectFilled(ImVec2(a.x + 2, b.y - 3.5f * scale), ImVec2(b.x - 2, b.y),
                          VisorPalette::AmberU32);
      }
      if (ImGui::IsItemFocused()) {
        focused_tab = i;
      } else if (focused_tab == i) {
        focused_tab = -1;
      }

      if (tab_open) {
        m_active_tab = i;
        ImGui::Spacing();
        ImGui::BeginChild("##tab_page", ImVec2(0.0f, -footer_h), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NavFlattened);
        switch (i) {
        case 0: draw_tab_general(cfg, config_path); break;
        case 1: draw_tab_video(cfg, vk); break;
        case 2: draw_tab_controls(cfg, input); break;
        case 3: draw_achievements_page(m_achievements, scale, m_ach_game_tab); break;
        case 4: draw_tab_advanced(cfg, vk); break;
        default: break;
        }
        ImGui::EndChild();
        ImGui::EndTabItem();
      }
    }
    m_requested_tab = -1;
    opt_focus_first(false);
    ImGui::EndTabBar();
  }

  // Controller-specific footer prompt bar
  ImGui::Separator();
  const auto active_fam = input.has_active_controller()
                              ? input.active_controller().family
                              : mpt::input::ControllerFamily::Xbox;
  const auto prompt_fam = mpt::input::resolve_prompt_family(cfg.button_prompt_style, active_fam);
  ImGui::TextColored(ImVec4(0.22f, 0.85f, 0.96f, 0.9f), "%s",
                     prompt_footer_text(prompt_fam, input.last_input_was_gamepad() || input.has_active_controller()));

  // Trilogy Menu and Quit Game (bottom right), each with a confirmation.
  {
    const char* quit_label = "Quit Game";
    const char* menu_label = "Trilogy Menu";
    const float pad = ImGui::GetStyle().FramePadding.x * 4.0f;
    const float quit_w = ImGui::CalcTextSize(quit_label).x + pad;
    const float menu_w = ImGui::CalcTextSize(menu_label).x + pad;
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float right = ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x;
    if (m_trilogy_menu_available) {
      ImGui::SameLine(right - quit_w - spacing - menu_w);
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().FramePadding.y);
      if (ImGui::Button(menu_label, ImVec2(menu_w, 0.0f))) {
        ImGui::OpenPopup("##trilogy_confirm");
      }
      ImGui::SameLine(right - quit_w);
    } else {
      ImGui::SameLine(right - quit_w);
      ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().FramePadding.y);
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.62f, 0.18f, 1.0f));
    if (ImGui::Button(quit_label, ImVec2(quit_w, 0.0f))) {
      ImGui::OpenPopup("##quit_confirm");
    }
    ImGui::PopStyleColor();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("##trilogy_confirm", nullptr,
                               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize)) {
      ImGui::PushFont(m_font_header);
      ImGui::TextColored(ImVec4(0.22f, 0.85f, 0.96f, 1.0f), "RETURN TO THE TRILOGY MENU?");
      ImGui::PopFont();
      ImGui::TextUnformatted("Progress since your last save is lost.");
      ImGui::Spacing();
      const ImVec2 bsize(160.0f * scale, 0.0f);
      if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
      }
      if (ImGui::Button("Keep Playing", bsize) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
          ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine();
      if (ImGui::Button("Trilogy Menu", bsize)) {
        m_trilogy_menu_requested = true;
        ImGui::CloseCurrentPopup();
        set_open(false, cfg, config_path);
      }
      ImGui::EndPopup();
    }
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always,
                            ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal("##quit_confirm", nullptr,
                               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize)) {
      ImGui::PushFont(m_font_header);
      ImGui::TextColored(ImVec4(0.22f, 0.85f, 0.96f, 1.0f), "QUIT GAME?");
      ImGui::PopFont();
      ImGui::TextUnformatted("Progress since your last save is lost.");
      ImGui::Spacing();
      const ImVec2 bsize(160.0f * scale, 0.0f);
      if (ImGui::IsWindowAppearing()) {
        ImGui::SetKeyboardFocusHere();
      }
      if (ImGui::Button("Keep Playing", bsize) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) ||
          ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        ImGui::CloseCurrentPopup();
      }
      ImGui::SameLine();
      ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.62f, 0.18f, 1.0f));
      if (ImGui::Button("Quit", bsize)) {
        m_quit_requested = true;
        ImGui::CloseCurrentPopup();
        set_open(false, cfg, config_path); // saves settings like closing the menu
      }
      ImGui::PopStyleColor();
      ImGui::EndPopup();
    }
  }

  // Controller B / Cancel closes menu when not inside popup
  if (!any_popup && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
      ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false)) {
    set_open(false, cfg, config_path);
  }

  ImGui::End();
}

void ConfigMenu::draw_tab_general(mpt::config::AppConfig& cfg,
                                  const std::filesystem::path& config_path) {
  const float scale = ImGui::GetFontSize() / 24.0f;
  opt_begin("##general", scale);

  opt_section("Diagnostics & Overlays");
  static constexpr std::array<const char*, 6> kLogLevels = {
      "Trace", "Debug", "Info", "Warning", "Error", "Fatal"};
  if (opt_choice("Log Level", &cfg.log_level, kLogLevels.data(), 6, 2,
                 "Minimum severity written to console, zebes.log, and the diagnostics overlay.", false)) {
    mpt::diag::set_log_level(static_cast<mpt::diag::LogLevel>(cfg.log_level));
  }
  opt_toggle("Show Diagnostics Overlay", &cfg.show_diagnostics_overlay, false,
             "Displays frame timings, Vulkan device stats, and recent log entries.");

  opt_section("Configuration");
  if (opt_button("Save Settings Now", "INI",
                 "Atomically writes all settings to disk immediately (also saved automatically when closing this menu).")) {
    mpt::config::save_config(config_path, cfg);
  }
  opt_end();
}

void ConfigMenu::draw_tab_video(mpt::config::AppConfig& cfg, mpt::vk::VkContext& vk) {
  const float scale = ImGui::GetFontSize() / 24.0f;
  opt_begin("##video", scale);

  opt_section("Vulkan Device");
  const auto& gpus = vk.available_gpus();
  const int gpu_count = std::min<int>(static_cast<int>(gpus.size()), 16);
  std::array<std::string, 17> labels;
  std::array<const char*, 17> names{};
  labels[0] = "Auto (Prefer Discrete GPU)";
  names[0] = labels[0].c_str();
  int selected = 0;
  for (int i = 0; i < gpu_count; ++i) {
    labels[static_cast<std::size_t>(i + 1)] =
        gpus[static_cast<std::size_t>(i)].name +
        (i == vk.active_gpu_index() ? " (Active)" : "");
    names[static_cast<std::size_t>(i + 1)] = labels[static_cast<std::size_t>(i + 1)].c_str();
    if (!cfg.gpu_uuid.empty() && cfg.gpu_uuid == gpus[static_cast<std::size_t>(i)].uuid_hex) {
      selected = i + 1;
    }
  }
  const std::string gpu_desc =
      std::string("Select which Vulkan 1.3 GPU renders the game. Active device: ") +
      (vk.active_gpu() ? vk.active_gpu()->name : "None") +
      ". Changing this takes effect after restart.";
  if (opt_choice("Graphics Device", &selected, names.data(), gpu_count + 1, 0, gpu_desc.c_str(), false)) {
    cfg.gpu_uuid = (selected == 0) ? std::string{} : gpus[static_cast<std::size_t>(selected - 1)].uuid_hex;
  }

  opt_section("Display & Pacing");
  opt_toggle("FPS Counter", &cfg.show_fps_overlay, false,
             "Shows the frame rate in the top-right corner, in the Trilogy menu and in every game: the "
             "game's own frames per second, and how often the window is redrawn with its frame time.");
  static constexpr std::array<const char*, 3> kDispModes = {
      "Windowed", "Borderless Fullscreen", "Fullscreen"};
  int dm = static_cast<int>(cfg.display_mode);
  if (opt_choice("Display Mode", &dm, kDispModes.data(), 3, 0,
                 "Switch between Windowed, Borderless Fullscreen, and Exclusive Fullscreen.", true)) {
    cfg.display_mode = static_cast<mpt::config::DisplayMode>(dm);
    m_display_mode_dirty = true;
  }

  bool vsync = cfg.vsync;
  if (opt_toggle("VSync", &vsync, true,
                 "Synchronizes swapchain presentation with display refresh (FIFO) to eliminate tearing.")) {
    cfg.vsync = vsync;
    vk.set_vsync(vsync);
  }

  static constexpr std::array<const char*, 3> kFpsLimits = {
      "60 FPS", "Monitor Refresh", "Uncapped"};
  int fr = static_cast<int>(cfg.frame_rate_limit);
  if (opt_choice("Frame Rate Limit", &fr, kFpsLimits.data(), 3, 0,
                 "Caps the menus and the game list at 60 FPS, at the display's refresh rate, or not at all. "
                 "In play the games show one frame per game frame: all three run at 60 FPS.", false)) {
    cfg.frame_rate_limit = static_cast<mpt::config::FrameRateLimit>(fr);
  }

  bool smooth = cfg.smooth_motion;
  if (opt_toggle("Smooth Motion", &smooth, false,
                 "Draws in-between frames on displays faster than 60 Hz (120, 144 Hz and up): each one is the newest "
                 "game frame with its models and camera blended from the frame before. The games still run at 60; "
                 "this adds about one game frame of delay and more GPU work. No effect on a 60 Hz display.")) {
    cfg.smooth_motion = smooth;
  }

  static constexpr std::array<const char*, 3> kAspects = {"16:9 Widescreen", "4:3 Original", "Stretch to Window"};
  int ar = static_cast<int>(cfg.aspect_ratio);
  if (opt_choice("Aspect Ratio", &ar, kAspects.data(), 3, 0,
                 "16:9 has the games render widescreen, shown with side bars on wider screens. The games read "
                 "16:9 / 4:3 at launch: switching between those two takes effect on the next launch.",
                 false)) {
    cfg.aspect_ratio = static_cast<mpt::config::AspectRatio>(ar);
  }

  static constexpr std::array<const char*, 8> kScales = {"1x Native (480p)", "2x (960p)",  "3x (1440p)",
                                                         "4x (4K)",          "5x (2400p)", "6x (5K)",
                                                         "7x (3360p)",       "8x (8K)"};
  int ir = std::clamp(cfg.internal_resolution, 1, 8) - 1;
  if (opt_choice("Internal Resolution", &ir, kScales.data(), 8, 1,
                 "Renders the game at a multiple of the Wii's 640x480 for sharper output. Higher costs GPU time.",
                 false)) {
    cfg.internal_resolution = ir + 1;
  }

  opt_toggle("HD Texture Packs", &cfg.texture_packs, true,
             "Uses Dolphin/PrimeHack-format HD textures from the texture-pack folder next to the game.");

  opt_toggle("Vulkan Validation", &cfg.vulkan_validation, false,
             "Enables VK_LAYER_KHRONOS_validation on next launch for RenderDoc & driver debugging.");

  opt_end();
}

void ConfigMenu::draw_tab_controls(mpt::config::AppConfig& cfg, mpt::input::InputManager& input) {
  const float scale = ImGui::GetFontSize() / 24.0f;
  opt_begin("##controls", scale);

  opt_section("Controller Calibration");
  static constexpr std::array<const char*, 5> kPrompts = {
      "Auto", "Xbox", "PlayStation", "Nintendo", "Wii (original)"};
  int ps = static_cast<int>(cfg.button_prompt_style);
  if (opt_choice("Button Prompts", &ps, kPrompts.data(), 5, 0,
                 "Button icons in the games and the Visor UI. Auto matches the controller in use (the "
                 "games keep their Wii icons when playing with keyboard and mouse); Wii keeps the "
                 "original icons.", true)) {
    cfg.button_prompt_style = static_cast<mpt::config::ButtonPromptStyle>(ps);
  }

  opt_slider("Left Stick Deadzone", &cfg.left_stick_deadzone, 0.0f, 0.45f, 0.01f, 0.15f, "%.2f",
             "Radial deadzone for movement / UI stick navigation.");
  opt_slider("Right Stick Deadzone", &cfg.right_stick_deadzone, 0.0f, 0.45f, 0.01f, 0.12f, "%.2f",
             "Radial deadzone for camera look / aiming.");
  opt_slider("Camera Sensitivity", &cfg.camera_sensitivity, 0.2f, 3.0f, 0.05f, 1.0f, "%.2fx",
             "Dual-stick camera turn & pitch multiplier.");
  opt_slider("Mouse Sensitivity", &cfg.mouse_sensitivity, 1.0f, 60.0f, 0.5f, 15.0f, "%.1f",
             "Mouse look in first-person play (Dual-Stick Controls), PrimeHack's scale: 15 is its "
             "default. The mouse is captured while you play and freed in menus.");
  opt_slider("Menu Cursor Speed", &cfg.cursor_speed, 0.25f, 3.0f, 0.05f, 1.0f, "%.2fx",
             "How fast the right stick moves the pointer in menus (the Trilogy menu, and the Metroid "
             "Prime menus and Corruption's ship with Dual-Stick Controls). The pointer stays where you "
             "leave it.");
  opt_toggle("Dual-Stick Controls", &cfg.dual_stick_controls, true,
             "PrimeHack-style, all three games: right stick turns the camera, D-pad picks visors, LB + "
             "D-pad picks beams (Prime 1 / 2). In Corruption, Y throws the grapple lasso; let go to pull.");
  opt_toggle("Invert Y-Axis", &cfg.invert_y, false,
             "Inverts vertical camera look direction.");
  opt_toggle("Invert X-Axis", &cfg.invert_x, false,
             "Inverts horizontal camera look direction.");
  opt_toggle("Vibration", &cfg.vibration_enabled, true,
             "Enables SDL3 controller rumble feedback.");

  // Keyboard and mouse bindings in first-person play (main.cpp reads them through KeyBindings).
  opt_section("Keyboard & Mouse");
  static constexpr const char* kBindHelp =
      "Keys and mouse buttons in first-person play (Dual-Stick Controls; the mouse turns the camera). "
      "Select an action, then press a key or mouse button. Shift-click adds another key instead of "
      "replacing them. While waiting, Delete clears the action and Esc cancels.\n\n"
      "Hold Visor with a beam key (1-4) to pick a visor; Visor alone picks Combat. The mouse wheel picks "
      "the next or previous beam (visor while Visor is held). Esc / H is Home and = / - are Plus / "
      "Minus. Menus use the mouse as the pointer: left click A, right click B.";
  for (int i = 0; i < mpt::config::kKeyActionCount; ++i) {
    const auto action = static_cast<mpt::config::KeyAction>(i);
    const std::string& binding = cfg.key_bindings[static_cast<std::size_t>(i)];
    const std::string value = m_capture_action == i ? std::string(m_capture_add ? "Press a key to add..." : "Press a key...")
                              : binding.empty()      ? std::string("Unbound")
                                                     : binding;
    if (opt_button(mpt::config::key_action_label(action), value.c_str(), kBindHelp)) {
      m_capture_action = i;
      m_capture_add = ImGui::GetIO().KeyShift;
    }
  }
  if (opt_button("Reset Keyboard & Mouse", "Defaults",
                 "Puts every key back to the default layout (PrimeHack's): WASD, mouse fire / lock-on, F "
                 "missile, Space jump, Ctrl morph ball, Tab map, ` pause, 1-4 beams, E visor, Shift "
                 "grapple.")) {
    cfg.key_bindings = mpt::config::default_key_bindings();
    m_capture_action = -1;
  }

  if (!input.has_active_controller()) {
    opt_disable_next();
  }
  if (opt_button("Test Rumble", input.has_active_controller() ? "Pulse" : "No Pad",
                 "Sends a 250 ms test vibration pulse to the active controller.")) {
    input.trigger_rumble(0.55f, 0.75f, 250, cfg);
  }

  // Live controller telemetry preview at bottom of Controls list
  ImGui::Spacing();
  opt_section("Live Input Monitor");
  const auto& snap = input.snapshot();
  if (!snap.connected) {
    ImGui::TextDisabled("No active SDL3 gamepad connected.");
  } else {
    ImGui::Text("Active: %s", input.active_controller().name.c_str());
    const float r = 28.0f * scale;
    const ImVec2 base = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    draw_stick_widget(dl, ImVec2(base.x + r + 10.0f * scale, base.y + r + 4.0f * scale),
                      r, snap.left_stick, "LS");
    draw_stick_widget(dl, ImVec2(base.x + r * 3.8f + 16.0f * scale, base.y + r + 4.0f * scale),
                      r, snap.right_stick, "RS");
    ImGui::Dummy(ImVec2(0.0f, r * 2.0f + 26.0f * scale));
    ImGui::Text("LT: %.2f   RT: %.2f   Face: %s%s%s%s",
                snap.left_trigger, snap.right_trigger,
                snap.a_south ? "A " : "", snap.b_east ? "B " : "",
                snap.x_west ? "X " : "", snap.y_north ? "Y " : "");
  }

  opt_end();
}

void ConfigMenu::draw_tab_advanced(mpt::config::AppConfig& cfg, mpt::vk::VkContext& vk) {
  const float scale = ImGui::GetFontSize() / 24.0f;
  opt_begin("##advanced", scale);

  opt_section("Logging & Cache");
  bool verbose = cfg.verbose_logging;
  if (opt_toggle("Verbose Logging", &verbose, false,
                 "Switches runtime logging immediately to Debug verbosity for diagnosing subsystem behavior.")) {
    cfg.verbose_logging = verbose;
    cfg.log_level = verbose ? 1 : 2;
    mpt::diag::set_log_level(static_cast<mpt::diag::LogLevel>(cfg.log_level));
  }

  opt_toggle("Vulkan Pipeline Cache", &cfg.pipeline_cache_enabled, true,
             "Persists compiled GPU pipeline binaries in cache/vk_pipelines.bin across launches.");

  char cache_sz[48]{};
  const double kb = static_cast<double>(vk.pipeline_cache_bytes()) / 1024.0;
  std::snprintf(cache_sz, sizeof(cache_sz), "%.1f KiB", kb);
  if (opt_button("Clear Pipeline Cache", cache_sz,
                 "Deletes cache/vk_pipelines.bin and resets the in-memory VkPipelineCache.")) {
    vk.clear_pipeline_cache();
  }

  opt_end();
}

void ConfigMenu::draw_fps_overlay(float scale, const mpt::diag::FrameStats& stats) {
  const ImGuiIO& io = ImGui::GetIO();
  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 16.0f * scale, 16.0f * scale),
                          ImGuiCond_Always, ImVec2(1.0f, 0.0f));
  ImGui::SetNextWindowBgAlpha(0.68f);
  ImGui::Begin("##fps_overlay", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
               ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
  if (stats.game_fps >= 0.0) {
    ImGui::TextColored(ImVec4(0.22f, 0.85f, 0.96f, 1.0f), "Game %.1f FPS", stats.game_fps);
    ImGui::TextDisabled("Render %.1f FPS (%.2f ms)", stats.current_fps, stats.avg_frame_ms);
  } else {
    ImGui::TextColored(ImVec4(0.22f, 0.85f, 0.96f, 1.0f), "%.1f FPS", stats.current_fps);
    ImGui::SameLine();
    ImGui::TextDisabled("(%.2f ms)", stats.avg_frame_ms);
  }
  ImGui::End();
}

void ConfigMenu::draw_diagnostics_overlay(float scale,
                                          const mpt::vk::VkContext& vk,
                                          const mpt::diag::FrameStats& stats) {
  const ImGuiIO& io = ImGui::GetIO();
  ImGui::SetNextWindowPos(ImVec2(16.0f * scale, io.DisplaySize.y - 16.0f * scale),
                          ImGuiCond_Always, ImVec2(0.0f, 1.0f));
  ImGui::SetNextWindowSize(ImVec2(std::min(io.DisplaySize.x * 0.55f, 700.0f * scale), 0.0f),
                           ImGuiCond_Always);
  ImGui::SetNextWindowBgAlpha(0.75f);
  ImGui::Begin("##diag_overlay", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
               ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing);
  ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.18f, 1.0f),
                     "DIAGNOSTICS  |  Frames: %llu  Avg: %.2f ms  Min/Max: %.2f / %.2f ms  ValErrs: %u",
                     static_cast<unsigned long long>(stats.total_frames),
                     stats.avg_frame_ms, stats.min_frame_ms, stats.max_frame_ms,
                     vk.validation_error_count());
  ImGui::Separator();
  const auto recent = mpt::diag::get_recent_logs(6);
  for (const auto& e : recent) {
    ImGui::TextDisabled("[%.*s][%.*s] %s",
                        static_cast<int>(mpt::diag::level_name(e.level).size()),
                        mpt::diag::level_name(e.level).data(),
                        static_cast<int>(mpt::diag::category_name(e.category).size()),
                        mpt::diag::category_name(e.category).data(),
                        e.message.c_str());
  }
  ImGui::End();
}

} // namespace mpt::ui
