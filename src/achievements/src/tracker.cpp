#include "mpt/achievements/achievements.hpp"
#include "mpt/achievements/rl_channel.hpp"

#include "mpt/diagnostics/log.hpp"
#include "mpt/memory/guest_memory.hpp"
#include "mpt/platform/platform.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <sstream>

namespace mpt::ach {
namespace {

constexpr std::uint64_t kPollFrames = 30;

// Where each game keeps CPlayerState's item records (Trilogy NTSC-U R3ME01). The chains are the
// PrimeHack address database's (Source/Core/Core/PrimeHack/AddressDBInit.cpp, GPL-2.0-or-later,
// facts only); the record layout ({amount, capacity[, unknown]}, after the record count) was read
// from Zebes reports' RAM. The count must match, so a wrong chain reads as "no inventory".
struct Layout {
  std::uint32_t count;   // number of item records
  std::uint32_t stride;  // bytes per record
};

Layout layout_for(Game g) {
  switch (g) {
  case Game::Mp1: return {41, 8};
  case Game::Mp2: return {109, 12};
  case Game::Mp3: return {70, 12};
  }
  return {0, 0};
}

bool read_u32(const mpt::mem::GuestMemory& mem, std::uint32_t addr, std::uint32_t& out) {
  if (mem.translate_ram(addr, 4) == nullptr) {
    return false;
  }
  out = mem.read_u32(addr);
  return true;
}

bool is_ram_pointer(std::uint32_t p) {
  return (p >= 0x80000000u && p < 0x81800000u) || (p >= 0x90000000u && p < 0x94000000u);
}

// Counters and other records that change without a pickup (excluded when telling a pickup from a
// loaded save).
bool is_counter(Game g, std::size_t i) {
  switch (g) {
  case Game::Mp1: return i == 20 || i == 25 || i == 26 || i == 27;
  case Game::Mp2: return i == 41 || i == 45 || i == 46 || i == 47 || (i > 47 && i < 97);
  case Game::Mp3: return i == 17 || i == 18 || i == 19 || i == 21 || i == 46 || i >= 62;
  }
  return false;
}

std::int64_t unix_now() {
  return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch())
      .count();
}

} // namespace

Tracker::Tracker() = default;
Tracker::~Tracker() { shutdown(); }

void Tracker::init(const std::filesystem::path& data_dir, const Game* game) {
  const auto list = all_achievements();
  m_state.assign(list.size(), UnlockState{});
  m_file = data_dir / "achievements.txt";
  // One line per unlock: "<id> <unix time> <1 if from a save>".
  std::ifstream in(m_file);
  std::string line;
  std::size_t loaded = 0;
  while (std::getline(in, line)) {
    std::istringstream ls(line);
    std::string id;
    std::int64_t t = 0;
    int earlier = 0;
    if (!(ls >> id >> t)) {
      continue;
    }
    ls >> earlier;
    for (std::size_t i = 0; i < list.size(); ++i) {
      if (id == list[i].id) {
        m_state[i].unlocked = true;
        m_state[i].time = t;
        m_state[i].earlier = earlier != 0;
        ++loaded;
      }
    }
  }
  m_has_game = game != nullptr;
  if (game) {
    m_game = *game;
  }
  MPT_LOG_INFO(mpt::diag::LogCategory::Core, "Achievements: {} of {} unlocked ({})", loaded, list.size(),
               m_file.string());
  m_rl = RlChannel::create_from_environment();
  if (m_rl && m_has_game) {
    // Unlocks made outside RecompLauncher are passed on as "earlier" (the launcher keeps each once).
    for (std::size_t i = 0; i < list.size(); ++i) {
      if (m_state[i].unlocked && list[i].game == m_game) {
        m_rl->event(list[i].id, true);
      }
    }
  }
}

void Tracker::shutdown() {
  if (m_rl) {
    m_rl->shutdown();
    m_rl.reset();
  }
}

bool Tracker::launcher_shows_toasts() const noexcept { return m_rl && m_rl->quiet(); }
bool Tracker::launcher_connected() const noexcept { return m_rl && m_rl->connected(); }

void Tracker::on_host_frame() {
  if (m_rl) {
    m_rl->pump();
  }
}

void Tracker::on_guest_frame(const mpt::mem::GuestMemory& mem) {
  if (!m_has_game) {
    return;
  }
  if (++m_frames % kPollFrames != 0) {
    return;
  }
  poll(mem);
}

bool Tracker::read_inventory(const mpt::mem::GuestMemory& mem) {
  const Layout lay = layout_for(m_game);
  std::uint32_t arr = 0;
  std::uint32_t first = 0; // address of record 0
  switch (m_game) {
  case Game::Mp1: {
    std::uint32_t p = 0;
    if (!read_u32(mem, 0x804bfcd4u, p) || !is_ram_pointer(p) || !read_u32(mem, p, arr) || !is_ram_pointer(arr)) {
      return false;
    }
    // The record count sits right before record 0; PrimeHack reads items at +0x30.
    for (std::uint32_t off = 0x20; off <= 0x30; off += 4) {
      std::uint32_t n = 0;
      if (read_u32(mem, arr + off, n) && n == lay.count) {
        first = arr + off + 4;
        break;
      }
    }
    break;
  }
  case Game::Mp2: {
    std::uint32_t player = 0;
    if (!read_u32(mem, 0x804e72e8u + 0x14f4u, player) || !is_ram_pointer(player) ||
        !read_u32(mem, player + 0x12ecu, arr) || !is_ram_pointer(arr)) {
      return false;
    }
    std::uint32_t n = 0;
    if (read_u32(mem, arr + 0x54u, n) && n == lay.count) {
      first = arr + 0x58u;
    }
    break;
  }
  case Game::Mp3: {
    std::uint32_t sm = 0, player = 0;
    if (!read_u32(mem, 0x805c6c68u, sm) || !is_ram_pointer(sm) || !read_u32(mem, sm + 0x2184u, player) ||
        !is_ram_pointer(player) || !read_u32(mem, player + 0x35a8u, arr) || !is_ram_pointer(arr)) {
      return false;
    }
    std::uint32_t n = 0;
    if (read_u32(mem, arr + 0x50u, n) && n == lay.count) {
      first = arr + 0x54u;
    }
    break;
  }
  }
  if (first == 0) {
    return false;
  }
  m_cap.resize(lay.count);
  m_amount.resize(lay.count);
  for (std::uint32_t i = 0; i < lay.count; ++i) {
    if (!read_u32(mem, first + i * lay.stride, m_amount[i]) || !read_u32(mem, first + i * lay.stride + 4, m_cap[i])) {
      return false;
    }
  }
  if (!m_logged_layout) {
    m_logged_layout = true;
    MPT_LOG_INFO(mpt::diag::LogCategory::Core, "Achievements: {} inventory found at {:08X} ({} records)",
                 game_title(m_game), first, lay.count);
  }
  return true;
}

void Tracker::poll(const mpt::mem::GuestMemory& mem) {
  const auto list = all_achievements();
  if (!read_inventory(mem)) {
    // No player (title screen, file select, loading): look at the next inventory afresh.
    if (++m_invalid_polls >= 4) {
      m_need_baseline = true;
      m_have_prev = false;
    }
    return;
  }
  m_invalid_polls = 0;

  const auto owned = [&](std::int32_t i) {
    return i >= 0 && static_cast<std::size_t>(i) < m_cap.size() && m_cap[static_cast<std::size_t>(i)] > 0;
  };
  std::vector<std::uint8_t> met(list.size(), 0);
  std::vector<std::uint32_t> progress(list.size(), 0);
  for (std::size_t k = 0; k < list.size(); ++k) {
    const Achievement& a = list[k];
    if (a.game != m_game) {
      continue;
    }
    std::uint32_t value = 0;
    switch (a.rule) {
    case Rule::Have: value = owned(a.a) ? 1u : 0u; break;
    case Rule::Capacity:
      value = static_cast<std::size_t>(a.a) < m_cap.size() ? m_cap[static_cast<std::size_t>(a.a)] : 0u;
      break;
    case Rule::Amount:
      value = static_cast<std::size_t>(a.a) < m_amount.size() ? m_amount[static_cast<std::size_t>(a.a)] : 0u;
      break;
    case Rule::CountHave:
      for (const auto i : a.items) value += owned(i) ? 1u : 0u;
      break;
    case Rule::CountEither:
      for (const auto i : a.items) {
        const auto ia = static_cast<std::size_t>(a.a + i), ib = static_cast<std::size_t>(a.b + i);
        const bool got = (ia < m_amount.size() && m_amount[ia] > 0) || (ib < m_amount.size() && m_amount[ib] > 0);
        value += got ? 1u : 0u;
      }
      break;
    }
    progress[k] = std::min(value, a.target);
    met[k] = value >= a.target ? 1 : 0;
  }

  // A loaded save changes several items at once; a pickup changes one.
  if (m_have_prev && !m_need_baseline) {
    int changed = 0;
    for (std::size_t i = 0; i < m_cap.size() && i < m_prev_cap.size(); ++i) {
      if (!is_counter(m_game, i) && m_cap[i] != m_prev_cap[i]) {
        ++changed;
      }
    }
    if (changed >= 3) {
      MPT_LOG_INFO(mpt::diag::LogCategory::Core, "Achievements: {} items changed at once (a loaded save)", changed);
      m_need_baseline = true;
      m_baseline_stable = 0;
    }
  }
  m_prev_cap = m_cap;
  m_have_prev = true;

  const std::int64_t now = unix_now();
  std::lock_guard lock(m_mutex);
  for (std::size_t k = 0; k < list.size(); ++k) {
    m_state[k].progress = std::max(m_state[k].progress, progress[k]);
  }

  if (m_need_baseline) {
    // The inventory must read the same twice in a row before it counts as the save's.
    if (m_baseline_stable == 0 || met != m_baseline_met) {
      m_baseline_met = met;
      m_baseline_stable = 1;
      return;
    }
    m_need_baseline = false;
    m_baseline_stable = 0;
    m_prev_met = met;
    if (m_rl) {
      m_rl->save_loaded();
    }
    std::uint32_t from_save = 0;
    for (std::size_t k = 0; k < list.size(); ++k) {
      if (met[k] && list[k].from_save && !m_state[k].unlocked) {
        unlock(k, true, now);
        ++from_save;
      }
    }
    if (from_save > 0) {
      m_popups.push_back(Popup{0, true, from_save});
      save_locked();
    }
    return;
  }

  bool any = false;
  for (std::size_t k = 0; k < list.size(); ++k) {
    if (met[k] && !m_prev_met[k] && !m_state[k].unlocked) {
      unlock(k, false, now);
      m_popups.push_back(Popup{k, false, 1});
      any = true;
    }
  }
  m_prev_met = met;
  if (any) {
    save_locked();
  }
}

void Tracker::unlock(std::size_t index, bool earlier, std::int64_t now) {
  const Achievement& a = all_achievements()[index];
  m_state[index].unlocked = true;
  m_state[index].earlier = earlier;
  m_state[index].time = now;
  m_state[index].progress = a.target;
  MPT_LOG_INFO(mpt::diag::LogCategory::Core, "Achievement unlocked{}: {} ({}, {} points)",
               earlier ? " from the save" : "", a.name, a.id, a.points);
  if (m_rl) {
    m_rl->event(a.id, earlier);
  }
}

void Tracker::save_locked() {
  const auto list = all_achievements();
  std::string text;
  for (std::size_t i = 0; i < list.size(); ++i) {
    if (m_state[i].unlocked) {
      text += list[i].id;
      text += ' ';
      text += std::to_string(m_state[i].time);
      text += m_state[i].earlier ? " 1\n" : " 0\n";
    }
  }
  std::string err;
  if (!mpt::platform::atomic_write_file(
          m_file, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()), &err)) {
    MPT_LOG_WARN(mpt::diag::LogCategory::Core, "Achievements: cannot save '{}': {}", m_file.string(), err);
  }
}

std::vector<UnlockState> Tracker::snapshot() const {
  std::lock_guard lock(m_mutex);
  return m_state;
}

void Tracker::preview_popup(std::size_t index) {
  std::lock_guard lock(m_mutex);
  if (index < all_achievements().size()) {
    m_popups.push_back(Popup{index, false, 1});
  }
}

bool Tracker::take_popup(Popup& out) {
  std::lock_guard lock(m_mutex);
  if (m_popups.empty()) {
    return false;
  }
  out = m_popups.front();
  m_popups.pop_front();
  return true;
}

} // namespace mpt::ach
