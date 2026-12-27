#include "mpt/diagnostics/log.hpp"
#include "mpt/platform/platform.hpp"

#include <array>
#include <atomic>
#include <cstdio>
#include <deque>
#include <mutex>

namespace mpt::diag {
namespace {

constexpr std::size_t kRingCapacity = 512;
constexpr std::size_t kSeenCapacity = 1024;

std::mutex g_log_mutex;
std::FILE* g_log_file = nullptr;
bool g_stderr_enabled = true;
std::atomic<LogLevel> g_min_level{LogLevel::Info};
std::atomic<std::uint32_t> g_category_mask{0xFFFFFFFFu};

std::deque<LogEntry> g_ring;

std::mutex g_first_mutex;
std::array<std::uint64_t, kSeenCapacity> g_seen{};

} // namespace

void init_logging(const std::filesystem::path& log_file_path,
                  LogLevel min_level,
                  bool stderr_enabled,
                  bool append) {
  std::lock_guard lock(g_log_mutex);
  if (g_log_file) {
    std::fclose(g_log_file);
    g_log_file = nullptr;
  }
  g_min_level.store(min_level, std::memory_order_relaxed);
  g_stderr_enabled = stderr_enabled;

  if (!log_file_path.empty()) {
    std::error_code ec;
    if (!log_file_path.parent_path().empty()) {
      std::filesystem::create_directories(log_file_path.parent_path(), ec);
    }
    g_log_file = std::fopen(log_file_path.string().c_str(), append ? "ab" : "wb");
    if (g_log_file) {
      std::setvbuf(g_log_file, nullptr, _IONBF, 0);
    }
  }
}

void shutdown_logging() {
  std::lock_guard lock(g_log_mutex);
  if (g_log_file) {
    std::fclose(g_log_file);
    g_log_file = nullptr;
  }
}

void set_log_level(LogLevel level) {
  g_min_level.store(level, std::memory_order_relaxed);
}

LogLevel get_log_level() noexcept {
  return g_min_level.load(std::memory_order_relaxed);
}

void set_category_enabled(LogCategory category, bool enabled) {
  const auto idx = static_cast<std::uint32_t>(category);
  if (idx < static_cast<std::uint32_t>(LogCategory::Count)) {
    const std::uint32_t bit = 1u << idx;
    if (enabled) {
      g_category_mask.fetch_or(bit, std::memory_order_relaxed);
    } else {
      g_category_mask.fetch_and(~bit, std::memory_order_relaxed);
    }
  }
}

bool is_category_enabled(LogCategory category) noexcept {
  const auto idx = static_cast<std::uint32_t>(category);
  if (idx >= static_cast<std::uint32_t>(LogCategory::Count)) {
    return true;
  }
  return (g_category_mask.load(std::memory_order_relaxed) & (1u << idx)) != 0;
}

std::string_view category_name(LogCategory category) noexcept {
  switch (category) {
  case LogCategory::Core: return "Core";
  case LogCategory::Platform: return "Platform";
  case LogCategory::Disc: return "Disc";
  case LogCategory::Memory: return "Memory";
  case LogCategory::CPU: return "CPU";
  case LogCategory::OS: return "OS";
  case LogCategory::GX: return "GX";
  case LogCategory::Vulkan: return "Vulkan";
  case LogCategory::Audio: return "Audio";
  case LogCategory::Input: return "Input";
  case LogCategory::UI: return "UI";
  case LogCategory::Textures: return "Textures";
  case LogCategory::Save: return "Save";
  default: return "Unknown";
  }
}

std::string_view level_name(LogLevel level) noexcept {
  switch (level) {
  case LogLevel::Trace: return "TRACE";
  case LogLevel::Debug: return "DEBUG";
  case LogLevel::Info:  return "INFO";
  case LogLevel::Warn:  return "WARN";
  case LogLevel::Error: return "ERROR";
  case LogLevel::Fatal: return "FATAL";
  default: return "INFO";
  }
}

bool should_log_first(const char* site, std::uint32_t key) noexcept {
  if (static_cast<std::uint8_t>(get_log_level()) <= static_cast<std::uint8_t>(LogLevel::Debug)) {
    return true;
  }
  std::uint64_t h = 0xcbf29ce484222325ULL;
  if (site) {
    for (const char* p = site; *p; ++p) {
      h = (h ^ static_cast<std::uint8_t>(*p)) * 0x100000001b3ULL;
    }
  }
  h = ((h ^ key) * 0x100000001b3ULL) | 1ULL;

  std::lock_guard lock(g_first_mutex);
  std::uint32_t idx = static_cast<std::uint32_t>(h) & (kSeenCapacity - 1);
  for (std::size_t n = 0; n < kSeenCapacity; ++n) {
    if (g_seen[idx] == h) {
      return false;
    }
    if (g_seen[idx] == 0) {
      g_seen[idx] = h;
      return true;
    }
    idx = (idx + 1) & (kSeenCapacity - 1);
  }
  return false;
}

void reset_log_first_cache() noexcept {
  std::lock_guard lock(g_first_mutex);
  g_seen.fill(0);
}

void log_message(LogCategory category, LogLevel level, std::string_view message) {
  if (static_cast<std::uint8_t>(level) < static_cast<std::uint8_t>(get_log_level()) ||
      !is_category_enabled(category)) {
    return;
  }

  const std::uint64_t ts = mpt::platform::now_ns();
  const auto cat_sv = category_name(category);
  const auto lvl_sv = level_name(level);

  std::lock_guard lock(g_log_mutex);
  if (g_stderr_enabled) {
    std::fprintf(stderr, "[%.*s][%.*s] %.*s\n",
                 static_cast<int>(lvl_sv.size()), lvl_sv.data(),
                 static_cast<int>(cat_sv.size()), cat_sv.data(),
                 static_cast<int>(message.size()), message.data());
  }
  if (g_log_file) {
    std::fprintf(g_log_file, "[%llu][%.*s][%.*s] %.*s\n",
                 static_cast<unsigned long long>(ts / 1'000'000ULL),
                 static_cast<int>(lvl_sv.size()), lvl_sv.data(),
                 static_cast<int>(cat_sv.size()), cat_sv.data(),
                 static_cast<int>(message.size()), message.data());
  }

  if (g_ring.size() >= kRingCapacity) {
    g_ring.pop_front();
  }
  g_ring.push_back(LogEntry{ts, category, level, std::string(message)});
}

std::vector<LogEntry> get_recent_logs(std::size_t max_entries) {
  std::lock_guard lock(g_log_mutex);
  if (max_entries == 0 || g_ring.empty()) {
    return {};
  }
  const std::size_t count = std::min(max_entries, g_ring.size());
  return std::vector<LogEntry>(g_ring.end() - static_cast<std::ptrdiff_t>(count), g_ring.end());
}

} // namespace mpt::diag
