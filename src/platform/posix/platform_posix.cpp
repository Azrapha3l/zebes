#include "mpt/platform/platform.hpp"

#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/wait.h>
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
  // Under RecompLauncher everything goes in the game's data folder it passes.
  if (const char* rl = std::getenv("RECOMPLAUNCHER_DATA"); rl && *rl) {
    return std::filesystem::path(rl);
  }
  if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg) {
    return std::filesystem::path(xdg) / "Zebes";
  }
  if (const char* home = std::getenv("HOME"); home && *home) {
    return std::filesystem::path(home) / ".local/share/Zebes";
  }
  return get_executable_dir();
}

std::filesystem::path get_system_bold_font() {
  for (const char* p : {"/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
                        "/usr/share/fonts/dejavu/DejaVuSans-Bold.ttf",
                        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
                        "/System/Library/Fonts/Supplemental/Arial Bold.ttf"}) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(p, ec)) {
      return p;
    }
  }
  return {};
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

ProcessResult run_process(
    const std::vector<std::string>& args,
    const std::filesystem::path& working_dir,
    const std::function<void(std::string_view)>& on_stdout_line,
    const std::function<void(std::string_view)>& on_stderr_line,
    const std::vector<std::pair<std::string, std::string>>& extra_env) {
  ProcessResult res{};
  if (args.empty()) {
    return res;
  }

  int out_pipe[2]{-1, -1};
  int err_pipe[2]{-1, -1};
  if (pipe(out_pipe) != 0 || pipe(err_pipe) != 0) {
    if (out_pipe[0] >= 0) close(out_pipe[0]);
    if (out_pipe[1] >= 0) close(out_pipe[1]);
    if (err_pipe[0] >= 0) close(err_pipe[0]);
    if (err_pipe[1] >= 0) close(err_pipe[1]);
    return res;
  }

  const pid_t pid = fork();
  if (pid < 0) {
    close(out_pipe[0]);
    close(out_pipe[1]);
    close(err_pipe[0]);
    close(err_pipe[1]);
    return res;
  }

  if (pid == 0) {
    dup2(out_pipe[1], STDOUT_FILENO);
    dup2(err_pipe[1], STDERR_FILENO);
    close(out_pipe[0]);
    close(out_pipe[1]);
    close(err_pipe[0]);
    close(err_pipe[1]);
    if (!working_dir.empty()) {
      (void)chdir(working_dir.c_str());
    }
    for (const auto& [k, v] : extra_env) {
      setenv(k.c_str(), v.c_str(), 1);
    }
    std::vector<char*> cargs;
    cargs.reserve(args.size() + 1);
    for (const auto& s : args) {
      cargs.push_back(const_cast<char*>(s.c_str()));
    }
    cargs.push_back(nullptr);
    execvp(cargs[0], cargs.data());
    _exit(127);
  }

  close(out_pipe[1]);
  close(err_pipe[1]);
  res.launched = true;

  std::string out_pending;
  std::string err_pending;
  bool out_open = true;
  bool err_open = true;
  auto flush_lines = [](std::string& pending,
                        const std::function<void(std::string_view)>& cb,
                        bool eof) {
    std::size_t pos = 0;
    while (true) {
      const std::size_t nl = pending.find('\n', pos);
      if (nl == std::string::npos) {
        break;
      }
      if (cb) {
        cb(std::string_view(pending.data() + pos, nl - pos));
      }
      pos = nl + 1;
    }
    if (pos > 0) {
      pending.erase(0, pos);
    }
    if (eof && !pending.empty()) {
      if (cb) {
        cb(pending);
      }
      pending.clear();
    }
  };

  while (out_open || err_open) {
    pollfd fds[2]{};
    nfds_t nfds = 0;
    if (out_open) {
      fds[nfds++] = pollfd{out_pipe[0], POLLIN, 0};
    }
    if (err_open) {
      fds[nfds++] = pollfd{err_pipe[0], POLLIN, 0};
    }
    if (poll(fds, nfds, -1) < 0) {
      if (errno == EINTR) continue;
      break;
    }
    char buf[4096];
    for (nfds_t i = 0; i < nfds; ++i) {
      if (fds[i].revents & (POLLIN | POLLHUP)) {
        const bool is_out = (fds[i].fd == out_pipe[0]);
        const ssize_t n = read(fds[i].fd, buf, sizeof(buf));
        if (n > 0) {
          std::string& pend = is_out ? out_pending : err_pending;
          pend.append(buf, static_cast<std::size_t>(n));
          flush_lines(pend, is_out ? on_stdout_line : on_stderr_line, false);
        } else if (n == 0 || (n < 0 && errno != EINTR)) {
          flush_lines(is_out ? out_pending : err_pending,
                      is_out ? on_stdout_line : on_stderr_line, true);
          close(fds[i].fd);
          if (is_out) out_open = false;
          else err_open = false;
        }
      }
    }
  }

  int status = 0;
  while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
  res.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
  return res;
}

bool launch_detached_process(const std::vector<std::string>& args,
                             const std::filesystem::path& working_dir,
                             std::string* error_out) {
  if (args.empty()) {
    if (error_out) {
      *error_out = "Empty launch command.";
    }
    return false;
  }
  const pid_t pid = fork();
  if (pid < 0) {
    if (error_out) {
      *error_out = std::strerror(errno);
    }
    return false;
  }
  if (pid == 0) {
    setsid();
    if (!working_dir.empty()) {
      (void)chdir(working_dir.c_str());
    }
    std::vector<char*> cargs;
    cargs.reserve(args.size() + 1);
    for (const auto& s : args) {
      cargs.push_back(const_cast<char*>(s.c_str()));
    }
    cargs.push_back(nullptr);
    execvp(cargs[0], cargs.data());
    _exit(127);
  }
  return true;
}

void* open_dynamic_library(const std::filesystem::path& path, std::string* error_out) {
  void* h = dlopen(path.c_str(), RTLD_NOW);
  if (!h && error_out) {
    const char* err = dlerror();
    *error_out = err ? err : "dlopen failed";
  }
  return h;
}

void* get_library_symbol(void* handle, const char* symbol_name) {
  if (!handle || !symbol_name) {
    return nullptr;
  }
  return dlsym(handle, symbol_name);
}

void close_dynamic_library(void* handle) {
  if (handle) {
    dlclose(handle);
  }
}

void* open_current_thread() {
  return nullptr;
}

void close_thread_handle(void*) {}

int sample_thread_stack(void*, std::uintptr_t*, int) {
  return 0;
}

bool module_from_address(std::uintptr_t, std::filesystem::path&, std::uintptr_t&) {
  return false;
}

} // namespace mpt::platform
