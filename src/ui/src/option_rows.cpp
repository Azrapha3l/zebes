#include "mpt/ui/option_rows.hpp"
#include "mpt/ui/visor_theme.hpp"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>

namespace mpt::ui {
namespace {

float g_scale = 1.0f;
std::string g_desc_hover;
std::string g_desc_focus;
std::string g_desc_shown;
std::string g_desc_first;

bool g_next_disabled = false;
bool g_focus_req = false;
bool g_take_first = false;
bool g_held = false;

int draw_row(const char* label,
             const std::string& value,
             bool changed,
             const char* desc,
             bool arrows) {
  ImGui::PushID(label);
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const float w = ImGui::GetContentRegionAvail().x;
  const float h = ImGui::GetFontSize() * 1.95f;

  ImGui::PushStyleColor(ImGuiCol_NavCursor, ImVec4(0, 0, 0, 0));
  const bool clicked = ImGui::InvisibleButton("##row", ImVec2(w, h), ImGuiButtonFlags_EnableNav);
  ImGui::PopStyleColor();

  if (g_take_first) {
    g_take_first = false;
    ImGui::SetFocusID(ImGui::GetItemID(), ImGui::GetCurrentWindow());
    ImGui::GetCurrentContext()->NavCursorVisible = true;
    ImGui::SetScrollHereY(0.0f);
  }

  const bool off = g_next_disabled;
  g_next_disabled = false;

  const bool hov = ImGui::IsItemHovered();
  const bool foc = ImGui::IsItemFocused() && ImGui::GetCurrentContext()->NavCursorVisible;

  int step = (clicked && !off) ? 2 : 0;
  g_held = false;
  if (foc && !off) {
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft) ||
        ImGui::IsKeyPressed(ImGuiKey_GamepadLStickLeft) ||
        ImGui::IsKeyPressed(ImGuiKey_LeftArrow)) {
      step = -1;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight) ||
        ImGui::IsKeyPressed(ImGuiKey_GamepadLStickRight) ||
        ImGui::IsKeyPressed(ImGuiKey_RightArrow)) {
      step = 1;
    }
    for (ImGuiKey k : {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight,
                       ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight,
                       ImGuiKey_LeftArrow, ImGuiKey_RightArrow}) {
      if (ImGui::GetKeyData(k)->DownDuration > 0.9f) {
        g_held = true;
      }
    }
    for (ImGuiKey k : {ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight,
                       ImGuiKey_LeftArrow, ImGuiKey_RightArrow}) {
      ImGui::SetKeyOwner(k, ImGui::GetItemID());
    }
  }

  if (foc) {
    g_desc_focus = desc ? desc : "";
  }
  if (hov) {
    g_desc_hover = desc ? desc : "";
  }
  if (g_desc_first.empty() && desc) {
    g_desc_first = desc;
  }

  ImDrawList* dl = ImGui::GetWindowDrawList();
  const float r = 6.0f * g_scale;
  const float pad = 14.0f * g_scale;
  const float fs = ImGui::GetFontSize();

  const ImU32 bg = (hov || foc) ? IM_COL32(24, 62, 84, 140) : IM_COL32(10, 22, 34, 150);
  const ImU32 border = (hov || foc)
                           ? (off ? VisorPalette::CyanDimU32 : VisorPalette::CyanU32)
                           : IM_COL32(56, 217, 245, off ? 24 : 52);
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), bg, r);
  dl->AddRect(p, ImVec2(p.x + w, p.y + h), border, r, 0, (hov || foc) ? 1.8f : 1.0f);

  std::string upper_label = label ? label : "";
  for (char& c : upper_label) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }

  const float ty = p.y + (h - fs) * 0.5f;
  const ImU32 label_col = off ? VisorPalette::TextMutedU32 : VisorPalette::TextU32;
  dl->AddText(ImVec2(p.x + pad, ty), label_col, upper_label.c_str());

  float right = p.x + w - pad;
  if (arrows && !value.empty()) {
    const float aw = fs * 0.40f;
    const float gap = fs * 0.50f;
    const float cy = ty + fs * 0.52f;
    const float rx = right - aw;
    const float val_w = ImGui::CalcTextSize(value.c_str()).x;
    const float lx = rx - gap - val_w - gap - aw;
    const ImU32 ac = off ? VisorPalette::TextMutedU32
                         : (hov || foc ? VisorPalette::AmberU32 : IM_COL32(130, 175, 195, 255));
    dl->AddTriangleFilled(ImVec2(lx, cy), ImVec2(lx + aw, cy - aw * 0.72f),
                          ImVec2(lx + aw, cy + aw * 0.72f), ac);
    dl->AddTriangleFilled(ImVec2(rx + aw, cy), ImVec2(rx, cy - aw * 0.72f),
                          ImVec2(rx, cy + aw * 0.72f), ac);
    if (clicked && !off) {
      const float mx = ImGui::GetIO().MousePos.x;
      if (mx >= lx - gap && mx <= lx + aw + gap) {
        step = -1;
      } else if (mx >= rx - gap && mx <= rx + aw + gap) {
        step = 1;
      }
    }
    right = rx - gap;
  }

  if (!value.empty()) {
    const float vw = ImGui::CalcTextSize(value.c_str()).x;
    const float vx = right - vw;
    const ImU32 val_col = off ? VisorPalette::TextMutedU32
                              : (changed ? VisorPalette::AmberU32 : IM_COL32(190, 224, 238, 255));
    dl->AddText(ImVec2(vx, ty), val_col, value.c_str());
  }

  ImGui::PopID();
  return step;
}

} // namespace

void opt_focus_first(bool on) {
  g_focus_req = on;
}

void opt_disable_next() {
  g_next_disabled = true;
}

void opt_begin(const char* id, float scale) {
  g_scale = scale;
  g_take_first = g_focus_req;
  g_focus_req = false;
  if (g_take_first) {
    ImGui::NavMoveRequestCancel();
  }
  g_desc_hover.clear();
  g_desc_focus.clear();
  g_desc_first.clear();

  const ImVec2 avail = ImGui::GetContentRegionAvail();
  ImGui::PushID(id);
  ImGui::BeginChild("##rows", ImVec2(avail.x * 0.50f, avail.y), ImGuiChildFlags_None,
                    ImGuiWindowFlags_NavFlattened);
  ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ImGui::GetStyle().ItemSpacing.x, 5.0f * scale));
}

void opt_section(const char* title) {
  std::string t = title ? title : "";
  for (char& c : t) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  if (ImGui::GetCursorPosY() > ImGui::GetStyle().WindowPadding.y + 1.0f) {
    ImGui::Dummy(ImVec2(0.0f, 8.0f * g_scale));
  }
  ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.18f, 1.0f), "%s", t.c_str());
}

bool opt_toggle(const char* label, bool* v, bool def, const char* desc) {
  if (!draw_row(label, *v ? "On" : "Off", *v != def, desc, false)) {
    return false;
  }
  *v = !*v;
  return true;
}

bool opt_choice(const char* label, int* v, const char* const* names, int n, int def,
                const char* desc, bool wrap) {
  if (n <= 0 || !names) {
    return false;
  }
  const int cur = (*v >= 0 && *v < n) ? *v : 0;
  const int step = draw_row(label, names[cur], cur != def, desc, true);
  if (!step) {
    return false;
  }
  int nv = cur + (step == 2 ? 1 : step);
  if (wrap) {
    nv = (nv + n) % n;
  } else {
    nv = std::clamp(nv, 0, n - 1);
  }
  if (nv == cur) {
    return false;
  }
  *v = nv;
  return true;
}

bool opt_slider(const char* label, float* v, float lo, float hi, float step, float def,
                const char* fmt, const char* desc) {
  char buf[48]{};
  std::snprintf(buf, sizeof(buf), fmt, *v);
  const int s = draw_row(label, buf, std::fabs(*v - def) > step * 0.01f, desc, true);
  if (!s) {
    return false;
  }
  const float mult = g_held ? 2.0f : 1.0f;
  const float eps = step * 0.01f;
  float nv = std::round(*v / step) * step + (s == 2 ? step : static_cast<float>(s) * step * mult);
  if (s == 2 && nv > hi + eps) {
    nv = lo;
  }
  *v = std::clamp(nv, lo, hi);
  return true;
}

bool opt_button(const char* label, const char* value, const char* desc) {
  return draw_row(label, value ? value : "", false, desc, false) == 2;
}

void opt_end() {
  ImGui::PopStyleVar();
  ImGui::EndChild();

  if (!g_desc_hover.empty()) {
    g_desc_shown = g_desc_hover;
  } else if (!g_desc_focus.empty()) {
    g_desc_shown = g_desc_focus;
  } else if (g_desc_shown.empty()) {
    g_desc_shown = g_desc_first;
  }

  ImGui::SameLine(0.0f, 0.0f);
  const ImVec2 p = ImGui::GetCursorScreenPos();
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float gap = 22.0f * g_scale;
  ImGui::GetWindowDrawList()->AddLine(ImVec2(p.x + gap * 0.5f, p.y),
                                      ImVec2(p.x + gap * 0.5f, p.y + avail.y),
                                      VisorPalette::CyanDimU32, 1.5f);
  ImGui::SetCursorScreenPos(ImVec2(p.x + gap, p.y));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * g_scale, 10.0f * g_scale));
  ImGui::BeginChild("##desc", ImVec2(0.0f, avail.y), ImGuiChildFlags_AlwaysUseWindowPadding,
                    ImGuiWindowFlags_NoNav);
  ImGui::PopStyleVar();
  ImGui::TextColored(ImVec4(0.22f, 0.85f, 0.96f, 1.0f), "VISOR BRIEFING");
  ImGui::Separator();
  ImGui::Spacing();
  ImGui::SetWindowFontScale(1.15f);
  ImGui::PushTextWrapPos(0.0f);
  ImGui::TextUnformatted(g_desc_shown.c_str());
  ImGui::PopTextWrapPos();
  ImGui::SetWindowFontScale(1.0f);
  ImGui::EndChild();
  ImGui::PopID();
}

} // namespace mpt::ui
