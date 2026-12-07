#include "mpt/ui/visor_theme.hpp"

namespace mpt::ui {

void apply_visor_theme(float scale) {
  ImGuiStyle& s = ImGui::GetStyle();
  ImGui::StyleColorsDark();

  s.WindowRounding = 8.0f * scale;
  s.ChildRounding = 6.0f * scale;
  s.FrameRounding = 5.0f * scale;
  s.GrabRounding = 5.0f * scale;
  s.TabRounding = 5.0f * scale;
  s.PopupRounding = 6.0f * scale;
  s.WindowPadding = ImVec2(24.0f * scale, 20.0f * scale);
  s.FramePadding = ImVec2(12.0f * scale, 7.0f * scale);
  s.ItemSpacing = ImVec2(12.0f * scale, 10.0f * scale);
  s.WindowBorderSize = 1.5f;
  s.ChildBorderSize = 1.0f;
  s.ScrollbarSize = 14.0f * scale;

  ImVec4* c = s.Colors;
  const ImVec4 cyan(0.22f, 0.85f, 0.96f, 1.0f);
  const ImVec4 cyan_dim(0.11f, 0.44f, 0.54f, 1.0f);
  const ImVec4 amber(0.96f, 0.62f, 0.18f, 1.0f);

  c[ImGuiCol_WindowBg]         = ImVec4(0.03f, 0.06f, 0.10f, 0.93f);
  c[ImGuiCol_ChildBg]          = ImVec4(0.05f, 0.09f, 0.14f, 0.85f);
  c[ImGuiCol_PopupBg]          = ImVec4(0.04f, 0.08f, 0.12f, 0.97f);
  c[ImGuiCol_Border]           = ImVec4(0.22f, 0.85f, 0.96f, 0.40f);
  c[ImGuiCol_Text]             = ImVec4(0.89f, 0.94f, 0.97f, 1.0f);
  c[ImGuiCol_TextDisabled]     = ImVec4(0.50f, 0.61f, 0.69f, 1.0f);
  c[ImGuiCol_FrameBg]          = ImVec4(0.08f, 0.15f, 0.22f, 1.0f);
  c[ImGuiCol_FrameBgHovered]   = ImVec4(0.12f, 0.27f, 0.37f, 1.0f);
  c[ImGuiCol_FrameBgActive]    = ImVec4(0.16f, 0.36f, 0.48f, 1.0f);
  c[ImGuiCol_Button]           = ImVec4(0.09f, 0.20f, 0.29f, 1.0f);
  c[ImGuiCol_ButtonHovered]    = cyan_dim;
  c[ImGuiCol_ButtonActive]     = ImVec4(0.18f, 0.56f, 0.68f, 1.0f);
  c[ImGuiCol_Header]           = ImVec4(0.12f, 0.30f, 0.40f, 1.0f);
  c[ImGuiCol_HeaderHovered]    = ImVec4(0.16f, 0.40f, 0.52f, 1.0f);
  c[ImGuiCol_HeaderActive]     = cyan_dim;
  c[ImGuiCol_Tab]              = ImVec4(0.07f, 0.13f, 0.20f, 1.0f);
  c[ImGuiCol_TabHovered]       = ImVec4(0.14f, 0.31f, 0.42f, 1.0f);
  c[ImGuiCol_TabSelected]      = ImVec4(0.14f, 0.36f, 0.47f, 1.0f);
  c[ImGuiCol_TabSelectedOverline] = amber;
  c[ImGuiCol_CheckMark]        = amber;
  c[ImGuiCol_SliderGrab]       = cyan_dim;
  c[ImGuiCol_SliderGrabActive] = cyan;
  c[ImGuiCol_NavCursor]        = cyan;
  c[ImGuiCol_Separator]        = ImVec4(0.22f, 0.85f, 0.96f, 0.30f);
  c[ImGuiCol_TitleBg]          = c[ImGuiCol_WindowBg];
  c[ImGuiCol_TitleBgActive]    = c[ImGuiCol_WindowBg];
}

void draw_visor_corner_brackets(ImDrawList* dl, ImVec2 min_pt, ImVec2 max_pt, float scale, ImU32 color) {
  const float len = 18.0f * scale;
  const float thick = 2.5f * scale;
  // Top-left
  dl->AddLine(min_pt, ImVec2(min_pt.x + len, min_pt.y), color, thick);
  dl->AddLine(min_pt, ImVec2(min_pt.x, min_pt.y + len), color, thick);
  // Top-right
  dl->AddLine(ImVec2(max_pt.x, min_pt.y), ImVec2(max_pt.x - len, min_pt.y), color, thick);
  dl->AddLine(ImVec2(max_pt.x, min_pt.y), ImVec2(max_pt.x, min_pt.y + len), color, thick);
  // Bottom-left
  dl->AddLine(ImVec2(min_pt.x, max_pt.y), ImVec2(min_pt.x + len, max_pt.y), color, thick);
  dl->AddLine(ImVec2(min_pt.x, max_pt.y), ImVec2(min_pt.x, max_pt.y - len), color, thick);
  // Bottom-right
  dl->AddLine(max_pt, ImVec2(max_pt.x - len, max_pt.y), color, thick);
  dl->AddLine(max_pt, ImVec2(max_pt.x, max_pt.y - len), color, thick);
}

} // namespace mpt::ui
