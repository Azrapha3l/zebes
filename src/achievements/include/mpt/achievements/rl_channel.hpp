#pragma once

// The Recomp Achievements channel to RecompLauncher, Zebes's own code written from the published
// description of the channel (github.com/elripalda/RecompAchievements, docs/SPEC.md "The channel";
// its license lets a game talk to RecompLauncher with its own code under any license).
//
// RecompLauncher starts the game with RL_SESSION naming a pipe (\\.\pipe\RecompLauncher-<session>
// on Windows, a socket path elsewhere). Both sides send one JSON object per line. Zebes sends
// `hello`, then `event` (an achievement id; `earlier` when a save already had it) and
// `save_loaded`; the launcher's `quiet` means it shows the unlock toasts itself. Lines that matter
// wait until they can be sent; the pipe is looked for again about every 2 seconds if it drops.

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

namespace mpt::ach {

class RlChannel {
public:
  // nullptr when RL_SESSION is not set (the game was not started by RecompLauncher with
  // achievements on).
  static std::unique_ptr<RlChannel> create_from_environment();
  explicit RlChannel(std::string address);
  ~RlChannel();
  RlChannel(const RlChannel&) = delete;
  RlChannel& operator=(const RlChannel&) = delete;

  void event(const std::string& name, bool earlier);
  void save_loaded();
  void pump() {}
  void shutdown();

  bool quiet() const noexcept { return m_quiet.load(std::memory_order_relaxed); }
  bool connected() const noexcept { return m_connected.load(std::memory_order_relaxed); }

private:
  void run();
  void queue_line(std::string line);
  void handle_line(const std::string& line);

  std::string m_address;
  std::mutex m_mutex;
  std::deque<std::string> m_out;
  std::atomic<bool> m_stop{false};
  std::atomic<bool> m_quiet{false};
  std::atomic<bool> m_connected{false};
  std::uint64_t m_frame_base = 0;
  std::thread m_thread;
};

} // namespace mpt::ach
