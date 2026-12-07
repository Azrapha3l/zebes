#pragma once

#include <imgui.h>

namespace mpt::ui {

struct VisorPalette {
  static constexpr ImU32 CyanU32      = IM_COL32(56, 217, 245, 255);
  static constexpr ImU32 CyanDimU32   = IM_COL32(56, 217, 245, 110);
  static constexpr ImU32 AmberU32     = IM_COL32(245, 158, 45, 255);
  static constexpr ImU32 AmberDimU32  = IM_COL32(245, 158, 45, 120);
  static constexpr ImU32 TextU32      = IM_COL32(226, 240, 248, 255);
  static constexpr ImU32 TextMutedU32 = IM_COL32(138, 164, 180, 255);
};

void apply_visor_theme(float scale);
void draw_visor_corner_brackets(ImDrawList* dl, ImVec2 min_pt, ImVec2 max_pt, float scale, ImU32 color);

} // namespace mpt::ui
