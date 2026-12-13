#include "mpt/ui/achievements_ui.hpp"
#include "mpt/ui/visor_theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace mpt::ui {
namespace {

using mpt::ach::Achievement;
using mpt::ach::Icon;

constexpr float kPi = 3.14159265f;

ImU32 rgb(std::uint32_t c, int alpha = 255) {
  return IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, alpha);
}

ImU32 grey_of(std::uint32_t c, int alpha = 255) {
  const int l = static_cast<int>(0.3f * ((c >> 16) & 0xFF) + 0.59f * ((c >> 8) & 0xFF) + 0.11f * (c & 0xFF));
  const int g = 60 + l / 3;
  return IM_COL32(g, g, g + 6, alpha);
}

ImVec2 at(ImVec2 c, float r, float x, float y) { return ImVec2(c.x + x * r, c.y + y * r); }

// The glyphs, drawn in a unit box of radius r around c.
void draw_glyph(ImDrawList* dl, ImVec2 c, float r, Icon icon, ImU32 col, float t) {
  switch (icon) {
  case Icon::Beam: // a bolt leaving a ringed muzzle
    dl->AddCircle(at(c, r, -0.35f, 0.0f), 0.28f * r, col, 20, t);
    dl->AddCircleFilled(at(c, r, -0.35f, 0.0f), 0.12f * r, col, 16);
    dl->AddLine(at(c, r, -0.05f, 0.0f), at(c, r, 0.6f, 0.0f), col, t * 1.6f);
    dl->AddLine(at(c, r, 0.0f, -0.25f), at(c, r, 0.5f, -0.45f), col, t);
    dl->AddLine(at(c, r, 0.0f, 0.25f), at(c, r, 0.5f, 0.45f), col, t);
    break;
  case Icon::Missile: { // a missile body, nose and fins, pointing up-right
    const ImVec2 p[] = {at(c, r, -0.45f, 0.45f), at(c, r, 0.2f, -0.2f), at(c, r, 0.5f, -0.5f),
                        at(c, r, 0.4f, -0.1f), at(c, r, -0.25f, 0.55f)};
    dl->AddConvexPolyFilled(p, 5, col);
    dl->AddTriangleFilled(at(c, r, -0.45f, 0.45f), at(c, r, -0.7f, 0.25f), at(c, r, -0.3f, 0.2f), col);
    dl->AddTriangleFilled(at(c, r, -0.25f, 0.55f), at(c, r, -0.45f, 0.75f), at(c, r, -0.05f, 0.35f), col);
    break;
  }
  case Icon::Visor: // a visor band with a lens
    dl->AddRectFilled(at(c, r, -0.65f, -0.22f), at(c, r, 0.65f, 0.22f), col, 0.22f * r);
    dl->AddCircleFilled(at(c, r, 0.25f, 0.0f), 0.13f * r, IM_COL32(8, 16, 26, 230), 16);
    dl->AddLine(at(c, r, -0.5f, -0.45f), at(c, r, 0.5f, -0.45f), col, t);
    dl->AddLine(at(c, r, -0.5f, 0.45f), at(c, r, 0.5f, 0.45f), col, t);
    break;
  case Icon::Suit: { // a shoulder shield
    const ImVec2 p[] = {at(c, r, -0.5f, -0.55f), at(c, r, 0.5f, -0.55f), at(c, r, 0.5f, 0.05f),
                        at(c, r, 0.0f, 0.65f), at(c, r, -0.5f, 0.05f)};
    dl->AddConvexPolyFilled(p, 5, col);
    dl->AddLine(at(c, r, 0.0f, -0.4f), at(c, r, 0.0f, 0.4f), IM_COL32(8, 16, 26, 200), t);
    break;
  }
  case Icon::Ball: // a sphere with its seams
    dl->AddCircle(c, 0.55f * r, col, 28, t * 1.4f);
    dl->AddBezierQuadratic(at(c, r, -0.55f, 0.0f), at(c, r, 0.0f, 0.35f), at(c, r, 0.55f, 0.0f), col, t);
    dl->AddBezierQuadratic(at(c, r, 0.0f, -0.55f), at(c, r, 0.3f, 0.0f), at(c, r, 0.0f, 0.55f), col, t);
    break;
  case Icon::Bomb: // a round charge with sparks
    dl->AddCircleFilled(at(c, r, -0.1f, 0.12f), 0.42f * r, col, 24);
    for (int i = 0; i < 3; ++i) {
      const float a = -kPi * 0.25f + (static_cast<float>(i) - 1.0f) * 0.5f;
      dl->AddLine(at(c, r, 0.3f + 0.12f * std::cos(a), -0.3f + 0.12f * std::sin(a)),
                  at(c, r, 0.3f + 0.3f * std::cos(a), -0.3f + 0.3f * std::sin(a)), col, t);
    }
    break;
  case Icon::Tank: // a capsule with a cross
    dl->AddRect(at(c, r, -0.45f, -0.55f), at(c, r, 0.45f, 0.55f), col, 0.18f * r, 0, t * 1.4f);
    dl->AddRectFilled(at(c, r, -0.08f, -0.32f), at(c, r, 0.08f, 0.32f), col);
    dl->AddRectFilled(at(c, r, -0.28f, -0.08f), at(c, r, 0.28f, 0.08f), col);
    break;
  case Icon::Jump: // stacked chevrons
    for (int i = 0; i < 3; ++i) {
      const float y = 0.45f - 0.35f * static_cast<float>(i);
      dl->AddLine(at(c, r, -0.45f, y), at(c, r, 0.0f, y - 0.3f), col, t * 1.4f);
      dl->AddLine(at(c, r, 0.0f, y - 0.3f), at(c, r, 0.45f, y), col, t * 1.4f);
    }
    break;
  case Icon::Grapple: // a chain ending in a claw
    for (int i = 0; i < 3; ++i) {
      dl->AddCircle(at(c, r, -0.5f + 0.25f * static_cast<float>(i), 0.5f - 0.25f * static_cast<float>(i)),
                    0.1f * r, col, 12, t);
    }
    dl->AddLine(at(c, r, 0.1f, -0.1f), at(c, r, 0.55f, -0.55f), col, t * 1.4f);
    dl->AddLine(at(c, r, 0.35f, -0.35f), at(c, r, 0.6f, -0.15f), col, t);
    dl->AddLine(at(c, r, 0.35f, -0.35f), at(c, r, 0.15f, -0.6f), col, t);
    break;
  case Icon::Relic: { // a carved tablet
    const ImVec2 p[] = {at(c, r, 0.0f, -0.62f), at(c, r, 0.5f, -0.1f), at(c, r, 0.3f, 0.6f),
                        at(c, r, -0.3f, 0.6f), at(c, r, -0.5f, -0.1f)};
    dl->AddConvexPolyFilled(p, 5, col);
    dl->AddCircle(at(c, r, 0.0f, 0.02f), 0.18f * r, IM_COL32(8, 16, 26, 220), 16, t);
    break;
  }
  case Icon::Key: // a key
    dl->AddCircle(at(c, r, -0.3f, -0.25f), 0.25f * r, col, 20, t * 1.4f);
    dl->AddLine(at(c, r, -0.12f, -0.07f), at(c, r, 0.5f, 0.55f), col, t * 1.6f);
    dl->AddLine(at(c, r, 0.3f, 0.35f), at(c, r, 0.45f, 0.2f), col, t * 1.4f);
    dl->AddLine(at(c, r, 0.42f, 0.47f), at(c, r, 0.57f, 0.32f), col, t * 1.4f);
    break;
  case Icon::Cell: // an energy cell
    dl->AddRect(at(c, r, -0.3f, -0.5f), at(c, r, 0.3f, 0.6f), col, 0.08f * r, 0, t * 1.4f);
    dl->AddRectFilled(at(c, r, -0.12f, -0.65f), at(c, r, 0.12f, -0.5f), col);
    dl->AddTriangleFilled(at(c, r, 0.08f, -0.35f), at(c, r, -0.15f, 0.08f), at(c, r, 0.02f, 0.08f), col);
    dl->AddTriangleFilled(at(c, r, -0.02f, 0.02f), at(c, r, 0.15f, 0.02f), at(c, r, -0.08f, 0.45f), col);
    break;
  case Icon::Stat: // a rising bar chart
    for (int i = 0; i < 4; ++i) {
      const float x = -0.5f + 0.27f * static_cast<float>(i);
      dl->AddRectFilled(at(c, r, x, 0.5f - 0.28f * static_cast<float>(i + 1)), at(c, r, x + 0.18f, 0.5f), col);
    }
    break;
  case Icon::Star: { // a five-pointed star
    ImVec2 p[10];
    for (int i = 0; i < 10; ++i) {
      const float a = -kPi / 2.0f + static_cast<float>(i) * kPi / 5.0f;
      const float rr = (i % 2 == 0) ? 0.62f : 0.27f;
      p[i] = at(c, r, rr * std::cos(a), rr * std::sin(a));
    }
    for (int i = 0; i < 10; i += 2) {
      dl->AddTriangleFilled(c, p[i], p[(i + 1) % 10], col);
      dl->AddTriangleFilled(c, p[(i + 9) % 10], p[i], col);
    }
    break;
  }
  case Icon::Ship: { // a gunship from above
    const ImVec2 p[] = {at(c, r, 0.0f, -0.6f), at(c, r, 0.6f, 0.3f), at(c, r, 0.0f, 0.1f), at(c, r, -0.6f, 0.3f)};
    dl->AddConvexPolyFilled(p, 4, col);
    dl->AddCircleFilled(at(c, r, 0.0f, -0.15f), 0.1f * r, IM_COL32(8, 16, 26, 220), 12);
    break;
  }
  }
}

std::string format_date(std::int64_t t) {
  if (t <= 0) {
    return {};
  }
  const std::time_t tt = static_cast<std::time_t>(t);
  std::tm tm{};
#if defined(_WIN32)
  localtime_s(&tm, &tt);
#else
  localtime_r(&tt, &tm);
#endif
  char buf[32];
  std::strftime(buf, sizeof(buf), "%Y-%m-%d", &tm);
  return buf;
}

} // namespace

void draw_achievement_badge(ImDrawList* dl, ImVec2 center, float radius, const Achievement& a, bool unlocked) {
  const ImU32 plate = unlocked ? rgb(a.color, 70) : IM_COL32(40, 46, 54, 200);
  const ImU32 ring = unlocked ? rgb(a.color) : IM_COL32(90, 98, 110, 255);
  const ImU32 glyph = unlocked ? rgb(a.color) : grey_of(a.color);
  dl->AddCircleFilled(center, radius, IM_COL32(8, 16, 26, 235), 32);
  dl->AddCircleFilled(center, radius * 0.92f, plate, 32);
  dl->AddCircle(center, radius * 0.92f, ring, 32, std::max(1.5f, radius * 0.07f));
  draw_glyph(dl, center, radius * 0.78f, a.icon, glyph, std::max(1.2f, radius * 0.07f));
  if (!unlocked) {
    // A small lock in the corner.
    const ImVec2 l(center.x + radius * 0.55f, center.y + radius * 0.55f);
    const float s = radius * 0.22f;
    dl->AddCircleFilled(l, s * 1.5f, IM_COL32(8, 16, 26, 240), 16);
    dl->AddRectFilled(ImVec2(l.x - s * 0.7f, l.y - s * 0.1f), ImVec2(l.x + s * 0.7f, l.y + s * 0.8f),
                      IM_COL32(150, 160, 172, 255), s * 0.15f);
    dl->AddCircle(ImVec2(l.x, l.y - s * 0.15f), s * 0.5f, IM_COL32(150, 160, 172, 255), 12, s * 0.25f);
  }
}

void draw_achievements_page(mpt::ach::Tracker* tracker, float scale, int& game_tab) {
  const auto list = mpt::ach::all_achievements();
  const std::vector<mpt::ach::UnlockState> state =
      tracker ? tracker->snapshot() : std::vector<mpt::ach::UnlockState>(list.size());

  static constexpr mpt::ach::Game kGames[] = {mpt::ach::Game::Mp1, mpt::ach::Game::Mp2, mpt::ach::Game::Mp3};
  static constexpr const char* kShort[] = {"Prime", "Echoes", "Corruption"};
  std::size_t total_n = 0, total_got = 0;
  unsigned total_pts = 0, got_pts = 0;
  for (std::size_t i = 0; i < list.size(); ++i) {
    ++total_n;
    total_pts += list[i].points;
    if (state[i].unlocked) {
      ++total_got;
      got_pts += list[i].points;
    }
  }
  ImGui::TextColored(ImVec4(0.22f, 0.85f, 0.96f, 1.0f), "%zu / %zu unlocked   %u / %u G", total_got, total_n,
                     got_pts, total_pts);
  if (tracker && tracker->launcher_connected()) {
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.96f, 0.62f, 0.18f, 1.0f), "   RecompLauncher connected");
  }
  for (int g = 0; g < 3; ++g) {
    if (g > 0) {
      ImGui::SameLine();
    }
    std::size_t n = 0, got = 0;
    for (std::size_t i = 0; i < list.size(); ++i) {
      if (list[i].game == kGames[g]) {
        ++n;
        got += state[i].unlocked ? 1 : 0;
      }
    }
    char lbl[64];
    std::snprintf(lbl, sizeof(lbl), "%s  %zu/%zu##achgame%d", kShort[g], got, n, g);
    const bool sel = game_tab == g;
    if (sel) {
      ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.85f, 0.96f, 0.35f));
    }
    if (ImGui::Button(lbl)) {
      game_tab = g;
    }
    if (sel) {
      ImGui::PopStyleColor();
    }
  }
  ImGui::Spacing();

  ImGui::BeginChild("##ach_list", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NavFlattened);
  const float badge = 30.0f * scale;
  const float row_h = badge * 2.0f + 10.0f * scale;
  ImDrawList* dl = ImGui::GetWindowDrawList();
  for (std::size_t i = 0; i < list.size(); ++i) {
    const Achievement& a = list[i];
    if (a.game != kGames[game_tab]) {
      continue;
    }
    const auto& st = state[i];
    ImGui::PushID(static_cast<int>(i));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = ImGui::GetContentRegionAvail().x;
    ImGui::Selectable("##row", false, ImGuiSelectableFlags_None, ImVec2(w, row_h));
    const bool hot = ImGui::IsItemHovered() || ImGui::IsItemFocused();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + row_h), hot ? IM_COL32(56, 217, 245, 28) : IM_COL32(10, 22, 34, 120),
                      6.0f * scale);
    draw_achievement_badge(dl, ImVec2(p.x + 8.0f * scale + badge, p.y + row_h * 0.5f), badge, a, st.unlocked);
    const float tx = p.x + 20.0f * scale + badge * 2.0f;
    const ImU32 name_col = st.unlocked ? VisorPalette::TextU32 : VisorPalette::TextMutedU32;
    dl->AddText(ImVec2(tx, p.y + 8.0f * scale), name_col, a.name);
    dl->AddText(ImVec2(tx, p.y + 8.0f * scale + ImGui::GetFontSize() * 1.15f), VisorPalette::TextMutedU32,
                a.description);
    char right[96];
    if (st.unlocked) {
      std::snprintf(right, sizeof(right), "%uG   %s%s", a.points, format_date(st.time).c_str(),
                    st.earlier ? " (save)" : "");
    } else if (a.target > 1) {
      std::snprintf(right, sizeof(right), "%u / %u   %uG", st.progress, a.target, a.points);
    } else {
      std::snprintf(right, sizeof(right), "%uG", a.points);
    }
    const float rw = ImGui::CalcTextSize(right).x;
    dl->AddText(ImVec2(p.x + w - rw - 12.0f * scale, p.y + 8.0f * scale),
                st.unlocked ? VisorPalette::AmberU32 : VisorPalette::TextMutedU32, right);
    if (!st.unlocked && a.target > 1) {
      const float bw = 160.0f * scale, bh = 4.0f * scale;
      const ImVec2 b0(p.x + w - bw - 12.0f * scale, p.y + row_h - 14.0f * scale);
      dl->AddRectFilled(b0, ImVec2(b0.x + bw, b0.y + bh), IM_COL32(40, 56, 70, 255), bh);
      const float f = std::min(1.0f, static_cast<float>(st.progress) / static_cast<float>(a.target));
      dl->AddRectFilled(b0, ImVec2(b0.x + bw * f, b0.y + bh), VisorPalette::CyanU32, bh);
    }
    ImGui::PopID();
  }
  if (!tracker || !tracker->active()) {
    ImGui::Spacing();
    ImGui::TextDisabled("Achievements unlock while Metroid Prime, Echoes or Corruption runs.");
  }
  ImGui::EndChild();
}

void AchievementPopups::draw(mpt::ach::Tracker* tracker, float scale) {
  if (!tracker) {
    return;
  }
  const double now = ImGui::GetTime();
  if (!m_showing) {
    if (!tracker->take_popup(m_current)) {
      return;
    }
    if (tracker->launcher_shows_toasts()) {
      return; // RecompLauncher shows its own
    }
    m_showing = true;
    m_start = now;
  }
  constexpr double kShow = 5.5, kSlide = 0.35;
  const double t = now - m_start;
  if (t > kShow) {
    m_showing = false;
    return;
  }
  // Slide up and fade in, then back down.
  float k = 1.0f;
  if (t < kSlide) {
    k = static_cast<float>(t / kSlide);
  } else if (t > kShow - kSlide) {
    k = static_cast<float>((kShow - t) / kSlide);
  }
  k = std::clamp(k, 0.0f, 1.0f);
  k = 1.0f - (1.0f - k) * (1.0f - k);

  const auto list = mpt::ach::all_achievements();
  const Achievement* a = m_current.summary ? nullptr : &list[m_current.index];
  char line1[64], line2[160];
  if (a) {
    std::snprintf(line1, sizeof(line1), "Achievement unlocked");
    std::snprintf(line2, sizeof(line2), "%uG  -  %s", a->points, a->name);
  } else {
    std::snprintf(line1, sizeof(line1), "Achievements unlocked");
    std::snprintf(line2, sizeof(line2), "%u from your save", m_current.count);
  }

  const ImGuiIO& io = ImGui::GetIO();
  ImDrawList* dl = ImGui::GetForegroundDrawList();
  const float h = 68.0f * scale;
  const float text_w = std::max(ImGui::CalcTextSize(line1).x, ImGui::CalcTextSize(line2).x);
  const float w = h + 24.0f * scale + text_w + 28.0f * scale;
  const float x = (io.DisplaySize.x - w) * 0.5f;
  const float y = io.DisplaySize.y - (h + 48.0f * scale) * k;
  const int alpha = static_cast<int>(235.0f * k);
  dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), IM_COL32(16, 20, 26, alpha), h * 0.5f);
  dl->AddRect(ImVec2(x, y), ImVec2(x + w, y + h), IM_COL32(56, 217, 245, static_cast<int>(120.0f * k)), h * 0.5f, 0,
              1.5f * scale);
  const ImVec2 bc(x + h * 0.5f, y + h * 0.5f);
  if (a) {
    draw_achievement_badge(dl, bc, h * 0.42f, *a, true);
  } else {
    Achievement star{};
    star.icon = Icon::Star;
    star.color = 0xFFE08A;
    draw_achievement_badge(dl, bc, h * 0.42f, star, true);
  }
  const float tx = x + h + 10.0f * scale;
  dl->AddText(ImVec2(tx, y + h * 0.5f - ImGui::GetFontSize() * 1.1f), IM_COL32(138, 164, 180, alpha), line1);
  dl->AddText(ImVec2(tx, y + h * 0.5f + ImGui::GetFontSize() * 0.05f), IM_COL32(240, 246, 250, alpha), line2);
}

} // namespace mpt::ui
