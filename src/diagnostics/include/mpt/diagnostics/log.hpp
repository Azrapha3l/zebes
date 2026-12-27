#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <vector>

namespace mpt::diag {

enum class LogCategory : std::uint8_t {
  Core = 0,
  Platform,
  Disc,
  Memory,
  CPU,
  OS,
  GX,
  Vulkan,
  Audio,
  Input,
  UI,
  Textures,
  Save,
  Count
};

enum class LogLevel : std::uint8_t {
  Trace = 0,
  Debug,
  Info,
  Warn,
  Error,
  Fatal
};

struct LogEntry {
  std::uint64_t timestamp_ns = 0;
  LogCategory category = LogCategory::Core;
  LogLevel level = LogLevel::Info;
  std::string message;
};

// `append` adds to an existing log file instead of starting it again (a reboot into another game).
void init_logging(const std::filesystem::path& log_file_path,
                  LogLevel min_level = LogLevel::Info,
                  bool stderr_enabled = true,
                  bool append = false);
void shutdown_logging();

void set_log_level(LogLevel level);
LogLevel get_log_level() noexcept;

void set_category_enabled(LogCategory category, bool enabled);
bool is_category_enabled(LogCategory category) noexcept;

std::string_view category_name(LogCategory category) noexcept;
std::string_view level_name(LogLevel level) noexcept;

// Deduplicated one-shot filter (adapted from TriRod runtime/log.c).
// Returns true on the first occurrence of (site, key) unless Trace/Debug verbose mode is active.
bool should_log_first(const char* site, std::uint32_t key) noexcept;
void reset_log_first_cache() noexcept;

void log_message(LogCategory category, LogLevel level, std::string_view message);

template <typename... Args>
void log_fmt(LogCategory category,
             LogLevel level,
             std::format_string<Args...> fmt,
             Args&&... args) {
  if (static_cast<std::uint8_t>(level) < static_cast<std::uint8_t>(get_log_level()) ||
      !is_category_enabled(category)) {
    return;
  }
  log_message(category, level, std::format(fmt, std::forward<Args>(args)...));
}

// Snapshot recent log lines for the in-app diagnostics overlay.
std::vector<LogEntry> get_recent_logs(std::size_t max_entries = 128);

} // namespace mpt::diag

#define MPT_LOG_TRACE(cat, ...) \
  ::mpt::diag::log_fmt((cat), ::mpt::diag::LogLevel::Trace, __VA_ARGS__)
#define MPT_LOG_DEBUG(cat, ...) \
  ::mpt::diag::log_fmt((cat), ::mpt::diag::LogLevel::Debug, __VA_ARGS__)
#define MPT_LOG_INFO(cat, ...) \
  ::mpt::diag::log_fmt((cat), ::mpt::diag::LogLevel::Info, __VA_ARGS__)
#define MPT_LOG_WARN(cat, ...) \
  ::mpt::diag::log_fmt((cat), ::mpt::diag::LogLevel::Warn, __VA_ARGS__)
#define MPT_LOG_ERROR(cat, ...) \
  ::mpt::diag::log_fmt((cat), ::mpt::diag::LogLevel::Error, __VA_ARGS__)
#define MPT_LOG_FATAL(cat, ...) \
  ::mpt::diag::log_fmt((cat), ::mpt::diag::LogLevel::Fatal, __VA_ARGS__)

#define MPT_LOG_FIRST(cat, level, site_id, key, ...)                       \
  do {                                                                     \
    if (static_cast<std::uint8_t>(level) >= static_cast<std::uint8_t>(::mpt::diag::get_log_level()) &&         ::mpt::diag::should_log_first((site_id), static_cast<std::uint32_t>(key))) { \
      ::mpt::diag::log_fmt((cat), (level), __VA_ARGS__);                   \
    }                                                                      \
  } while (0)
