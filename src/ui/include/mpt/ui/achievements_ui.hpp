#pragma once

#include "mpt/achievements/achievements.hpp"

#include <imgui.h>

namespace mpt::ui {

// An achievement's badge: its glyph in its own colour on a round plate (grey while locked).
void draw_achievement_badge(ImDrawList* dl, ImVec2 center, float radius, const mpt::ach::Achievement& a,
                            bool unlocked);

// The F1 menu's Achievements page.
void draw_achievements_page(mpt::ach::Tracker* tracker, float scale, int& game_tab);

// Unlock popups in the bottom centre, one at a time, about five seconds each.
class AchievementPopups {
public:
  void draw(mpt::ach::Tracker* tracker, float scale);

private:
  bool m_showing = false;
  mpt::ach::Popup m_current{};
  double m_start = 0.0;
};

} // namespace mpt::ui
