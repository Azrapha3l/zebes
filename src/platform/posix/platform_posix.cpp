#include "mpt/platform/platform.hpp"

#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>

namespace mpt::platform {
namespace {

std::filesystem::path g_crash_log_path;
std::mutex g_crash_mutex;
bool g_handler_installed = false;

void posix_signal_handler(int sig) {
  std::lock_guard lock(g_crash_mutex);
  if (!g_crash_log_path.empty()) {
    if (FILE* f = std::fopen(g_crash_log_path.string().c_str(), "ab")) {
      std::fprintf(f, "\n=== UNHANDLED SIGNAL %d ===\n", sig);
      void* addrs[32]{};
      const int n = backtrace(addrs, 32);
      backtrace_symbols_fd(addrs, n, fileno(f));
      std::fclose(f);
    }
  }
  std::signal(sig, SIG_DFL);
  std::raise(sig);
}

} // namespace

std::uint64_t now_ns() noexcept {
  struct timespec ts{};
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ULL + static_cast<std::uint64_t>(ts.tv_nsec);
}

void sleep_until_ns(std::uint64_t target_ns) noexcept {
  struct timespec ts{};
  ts.tv_sec = static_cast<time_t>(target_ns / 1'000'000'000ULL);
  ts.tv_nsec = static_cast<long>(target_ns % 1'000'000'000ULL);
  while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR) {
  }
}

void* reserve_virtual_memory(std::uintptr_t preferred_base, std::size_t size) {
  void* p = mmap(reinterpret_cast<void*>(preferred_base), size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) {
    return nullptr;
  }
  return p;
}

bool release_virtual_memory(void* base, std::size_t size) {
  if (!base) {
    return true;
  }
  return munmap(base, size) == 0;
}

bool commit_memory(void* addr, std::size_t size) {
  return mprotect(addr, size, PROT_READ | PROT_WRITE) == 0;
}

bool decommit_memory(void* addr, std::size_t size) {
  return mprotect(addr, size, PROT_NONE) == 0;
}

bool protect_memory(void* addr, std::size_t size, MemoryProtect prot) {
  int p = PROT_NONE;
  switch (prot) {
  case MemoryProtect::None:
    p = PROT_NONE;
    break;
  case MemoryProtect::Read:
    p = PROT_READ;
    break;
  case MemoryProtect::ReadWrite:
    p = PROT_READ | PROT_WRITE;
    break;
  }
  return mprotect(addr, size, p) == 0;
}

std::filesystem::path get_executable_dir() {
  char buf[4096]{};
  const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  if (n > 0) {
    buf[n] = '\0';
    return std::filesystem::path(buf).parent_path();
  }
  return std::filesystem::current_path();
}

std::filesystem::path get_user_data_dir() {
  if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
    return std::filesystem::path(xdg) / "MetroidPrimeTrilogyRecomp";
  }
  if (const char* home = std::getenv("HOME"); home && *home) {
    return std::filesystem::path(home) / ".local/share/MetroidPrimeTrilogyRecomp";
  }
  return get_executable_dir();
}

void install_crash_handler(const std::filesystem::path& crash_log_path, FaultCallback) {
  std::lock_guard lock(g_crash_mutex);
  g_crash_log_path = crash_log_path;
  if (!g_handler_installed) {
    std::signal(SIGSEGV, posix_signal_handler);
    std::signal(SIGILL, posix_signal_handler);
    std::signal(SIGABRT, posix_signal_handler);
    std::signal(SIGFPE, posix_signal_handler);
    g_handler_installed = true;
  }
}

std::vector<StackFrame> capture_native_stacktrace(std::uint32_t max_frames, std::uint32_t skip_frames) {
  std::vector<StackFrame> frames;
  if (max_frames == 0) {
    return frames;
  }
  std::vector<void*> addrs(max_frames + skip_frames + 1);
  const int count = backtrace(addrs.data(), static_cast<int>(addrs.size()));
  char** symbols = backtrace_symbols(addrs.data(), count);
  for (int i = static_cast<int>(skip_frames) + 1; i < count; ++i) {
    StackFrame f{};
    f.address = reinterpret_cast<std::uintptr_t>(addrs[static_cast<std::size_t>(i)]);
    f.symbol = (symbols && symbols[i]) ? symbols[i] : "<unknown>";
    frames.push_back(std::move(f));
  }
  std::free(symbols);
  return frames;
}

bool atomic_write_file(const std::filesystem::path& path,
                       std::span<const std::uint8_t> data,
                       std::string* error_out) {
  std::error_code ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      if (error_out) {
        *error_out = "Failed to create parent directories: " + ec.message();
      }
      return false;
    }
  }

  std::filesystem::path tmp = path;
  tmp += ".tmp";

  const int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (fd < 0) {
    if (error_out) {
      *error_out = std::strerror(errno);
    }
    return false;
  }

  std::size_t total = 0;
  while (total < data.size()) {
    const ssize_t n = write(fd, data.data() + total, data.size() - total);
    if (n <= 0) {
      if (n < 0 && errno == EINTR) {
        continue;
      }
      if (error_out) {
        *error_out = std::strerror(errno);
      }
      close(fd);
      unlink(tmp.c_str());
      return false;
    }
    total += static_cast<std::size_t>(n);
  }

  fsync(fd);
  close(fd);

  if (rename(tmp.c_str(), path.c_str()) != 0) {
    if (error_out) {
      *error_out = std::strerror(errno);
    }
    unlink(tmp.c_str());
    return false;
  }
  return true;
}

void attach_or_open_console() {}

std::uint32_t current_process_id() noexcept {
  return static_cast<std::uint32_t>(getpid());
}

} // namespace mpt::platform
