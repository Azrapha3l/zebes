#include "test_harness.hpp"

#include "mpt/achievements/achievements.hpp"
#include "mpt/memory/guest_memory.hpp"

#include <filesystem>
#include <fstream>
#include <string>

namespace {

using mpt::ach::Game;

// A fake Prime 3 inventory: the state manager pointer chain and 70 item records, as in the game.
struct Mp3Ram {
  mpt::mem::GuestMemory mem;
  static constexpr std::uint32_t kSm = 0x80700000u, kPlayer = 0x80710000u, kArr = 0x80720000u;
  Mp3Ram() {
    mem.write_u32(0x805c6c68u, kSm);
    mem.write_u32(kSm + 0x2184u, kPlayer);
    mem.write_u32(kPlayer + 0x35a8u, kArr);
    mem.write_u32(kArr + 0x50u, 70);
  }
  void set(int item, std::uint32_t amount, std::uint32_t cap) {
    mem.write_u32(kArr + 0x54u + 12u * static_cast<std::uint32_t>(item), amount);
    mem.write_u32(kArr + 0x58u + 12u * static_cast<std::uint32_t>(item), cap);
  }
};

void run_polls(mpt::ach::Tracker& t, const mpt::mem::GuestMemory& mem, int polls) {
  for (int i = 0; i < polls * 30; ++i) {
    t.on_guest_frame(mem);
  }
}

std::size_t index_of(const char* id) {
  const auto list = mpt::ach::all_achievements();
  for (std::size_t i = 0; i < list.size(); ++i) {
    if (std::string(list[i].id) == id) {
      return i;
    }
  }
  return static_cast<std::size_t>(-1);
}

std::filesystem::path fresh_dir(const char* name) {
  const auto dir = std::filesystem::temp_directory_path() / name;
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir, ec);
  return dir;
}

} // namespace

MPT_TEST(achievements_ids_unique_and_points_valid) {
  const auto list = mpt::ach::all_achievements();
  MPT_CHECK(list.size() > 90);
  for (std::size_t i = 0; i < list.size(); ++i) {
    const auto p = list[i].points;
    MPT_CHECK(p == 5 || p == 10 || p == 25 || p == 50);
    for (std::size_t j = i + 1; j < list.size(); ++j) {
      MPT_CHECK(std::string(list[i].id) != list[j].id);
    }
  }
}

MPT_TEST(achievements_mp3_live_pickup_and_save) {
  const auto dir = fresh_dir("zebes_ach_test_live");
  Mp3Ram ram;
  ram.set(0, 1, 1);   // Power Beam
  ram.set(4, 5, 5);   // Missile Launcher, already owned at the start: never from a save
  ram.set(66, 0, 0);  // Hypermode uses
  {
    mpt::ach::Tracker t;
    const Game g = Game::Mp3;
    t.init(dir, &g);
    run_polls(t, ram.mem, 3); // baseline: nothing unlocks from the starting inventory
    mpt::ach::Popup p{};
    MPT_CHECK(!t.take_popup(p));
    MPT_CHECK(!t.snapshot()[index_of("mp3_missile_launcher")].unlocked);

    ram.set(1, 1, 1); // Plasma Beam picked up
    run_polls(t, ram.mem, 1);
    MPT_CHECK(t.take_popup(p));
    MPT_CHECK(!p.summary);
    MPT_CHECK_EQ(p.index, index_of("mp3_plasma_beam"));
    MPT_CHECK(!t.snapshot()[p.index].earlier);

    ram.set(66, 1, 1); // first Hypermode
    run_polls(t, ram.mem, 1);
    MPT_CHECK(t.take_popup(p));
    MPT_CHECK_EQ(p.index, index_of("mp3_hypermode_1"));
  }
  // Saved and loaded again.
  mpt::ach::Tracker t2;
  t2.init(dir, nullptr);
  const auto st = t2.snapshot();
  MPT_CHECK(st[index_of("mp3_plasma_beam")].unlocked);
  MPT_CHECK(st[index_of("mp3_hypermode_1")].unlocked);
  MPT_CHECK(!st[index_of("mp3_nova_beam")].unlocked);
}

MPT_TEST(achievements_mp3_loaded_save_unlocks_as_earlier) {
  const auto dir = fresh_dir("zebes_ach_test_save");
  Mp3Ram ram;
  ram.set(0, 1, 1);
  mpt::ach::Tracker t;
  const Game g = Game::Mp3;
  t.init(dir, &g);
  run_polls(t, ram.mem, 3);
  // A later save is loaded: several upgrades appear at once.
  ram.set(1, 1, 1);
  ram.set(2, 1, 1);
  ram.set(5, 1, 1);
  ram.set(4, 50, 50);
  run_polls(t, ram.mem, 3);
  mpt::ach::Popup p{};
  MPT_CHECK(t.take_popup(p));
  MPT_CHECK(p.summary);
  MPT_CHECK(p.count >= 3);
  const auto st = t.snapshot();
  MPT_CHECK(st[index_of("mp3_nova_beam")].unlocked);
  MPT_CHECK(st[index_of("mp3_nova_beam")].earlier);
  MPT_CHECK(!st[index_of("mp3_missile_launcher")].unlocked); // a starting item: live only
}

MPT_TEST(achievements_wrong_layout_reads_nothing) {
  const auto dir = fresh_dir("zebes_ach_test_layout");
  Mp3Ram ram;
  ram.mem.write_u32(Mp3Ram::kArr + 0x50u, 12); // not the game's record count
  ram.set(1, 1, 1);
  mpt::ach::Tracker t;
  const Game g = Game::Mp3;
  t.init(dir, &g);
  run_polls(t, ram.mem, 5);
  ram.set(2, 1, 1);
  run_polls(t, ram.mem, 2);
  mpt::ach::Popup p{};
  MPT_CHECK(!t.take_popup(p));
}
