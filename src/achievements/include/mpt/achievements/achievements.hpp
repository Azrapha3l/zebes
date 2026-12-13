#pragma once

// Zebes's own achievements for the three games: rules over each game's player inventory
// (CPlayerState's item records in guest RAM), unlocks kept in <data>/achievements.txt, shown in
// the F1 menu and as unlock popups, and reported to RecompLauncher (Recomp Achievements events,
// see rl_channel.hpp) when it started the game.

#include <array>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

namespace mpt::mem {
class GuestMemory;
}

namespace mpt::ach {

enum class Game : std::uint8_t { Mp1, Mp2, Mp3 };

const char* game_title(Game g) noexcept;

// The glyph an achievement's badge is drawn with (each achievement also has its own colour).
enum class Icon : std::uint8_t {
  Beam, Missile, Visor, Suit, Ball, Bomb, Tank, Jump, Grapple, Relic, Key, Cell, Stat, Star, Ship
};

enum class Rule : std::uint8_t {
  Have,       // item `a` owned (capacity > 0)
  Capacity,   // item `a` capacity >= target
  Amount,     // item `a` amount >= target (counters such as Prime 3's statistics)
  CountHave,  // number of owned items among `items` >= target
  CountEither // number of i with item a+i or item b+i owned (i < count) >= target
};

struct Achievement {
  const char* id;          // stable: the saved unlock and the RecompLauncher event name
  Game game;
  const char* name;
  const char* description;
  std::uint8_t points;     // 5, 10, 25 or 50
  Icon icon;
  std::uint32_t color;     // badge colour, 0xRRGGBB
  Rule rule;
  std::int16_t a = 0;
  std::int16_t b = 0;
  std::uint32_t target = 1;
  // May unlock from what a loaded save already has. Off for items a game hands out (or takes
  // away) at the start, which unlock only when picked up live.
  bool from_save = true;
  std::vector<std::int16_t> items{};
};

std::span<const Achievement> all_achievements();

struct UnlockState {
  bool unlocked = false;
  bool earlier = false;        // came from a loaded save
  std::int64_t time = 0;       // unix seconds
  std::uint32_t progress = 0;  // last seen value towards the target (counting rules)
};

struct Popup {
  std::size_t index;  // into all_achievements()
  bool summary;       // "N achievements from your save" instead of one achievement
  std::uint32_t count;
};

class RlChannel;

class Tracker {
public:
  Tracker();
  ~Tracker();
  Tracker(const Tracker&) = delete;
  Tracker& operator=(const Tracker&) = delete;

  // Loads the saved unlocks. `game` is set when one of the three games runs.
  void init(const std::filesystem::path& data_dir, const Game* game);
  // Call once per guest frame from the guest side; checks the rules every 30 frames.
  void on_guest_frame(const mpt::mem::GuestMemory& mem);
  // Call once per host frame (keeps the RecompLauncher channel going).
  void on_host_frame();
  void shutdown();

  bool active() const noexcept { return m_has_game; }
  Game game() const noexcept { return m_game; }
  // RecompLauncher shows its own unlock toasts: Zebes's popups stay hidden.
  bool launcher_shows_toasts() const noexcept;
  bool launcher_connected() const noexcept;

  std::vector<UnlockState> snapshot() const;
  bool take_popup(Popup& out);
  // Developer preview (--achievements-preview): show the popup of achievement `index`.
  void preview_popup(std::size_t index);

private:
  bool read_inventory(const mpt::mem::GuestMemory& mem);
  void poll(const mpt::mem::GuestMemory& mem);
  void unlock(std::size_t index, bool earlier, std::int64_t now);
  void save_locked();

  std::filesystem::path m_file;
  bool m_has_game = false;
  Game m_game = Game::Mp1;
  std::uint64_t m_frames = 0;

  // Inventory read at the last poll: capacity and amount per item.
  std::vector<std::uint32_t> m_cap;
  std::vector<std::uint32_t> m_amount;
  std::vector<std::uint32_t> m_prev_cap;
  bool m_have_prev = false;
  bool m_need_baseline = true;
  int m_invalid_polls = 0;
  std::vector<std::uint8_t> m_prev_met;
  std::vector<std::uint8_t> m_baseline_met;
  int m_baseline_stable = 0;
  bool m_logged_layout = false;

  mutable std::mutex m_mutex;
  std::vector<UnlockState> m_state;
  std::deque<Popup> m_popups;
  std::unique_ptr<RlChannel> m_rl;
};

} // namespace mpt::ach
