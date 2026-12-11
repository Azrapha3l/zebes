#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace mpt::platform {

enum class MemoryProtect {
  None,
  Read,
  ReadWrite,
};

struct StackFrame {
  std::uintptr_t address = 0;
  std::string symbol;
};

using FaultCallback = std::function<bool(std::uintptr_t fault_addr, std::uintptr_t pc)>;

// High-resolution monotonic clock in nanoseconds.
std::uint64_t now_ns() noexcept;

// Sleep until absolute monotonic timestamp (ns) with low jitter.
void sleep_until_ns(std::uint64_t target_ns) noexcept;

// Virtual address space reservation / commit / protection (for guest memory).
void* reserve_virtual_memory(std::uintptr_t preferred_base, std::size_t size);
bool release_virtual_memory(void* base, std::size_t size);
bool commit_memory(void* addr, std::size_t size);
bool decommit_memory(void* addr, std::size_t size);
bool protect_memory(void* addr, std::size_t size, MemoryProtect prot);

// Directory paths.
std::filesystem::path get_executable_dir();

// Data files renamed with the project (Zebes): returns dir/new_name, first moving
// dir/old_name there when only the old file exists, so earlier installs keep their
// settings, logs and manifest.
inline std::filesystem::path renamed_data_file(const std::filesystem::path& dir,
                                               std::string_view new_name,
                                               std::string_view old_name) {
  const std::filesystem::path fresh = dir / std::filesystem::path(new_name);
  const std::filesystem::path old = dir / std::filesystem::path(old_name);
  std::error_code ec;
  if (!std::filesystem::exists(fresh, ec) && std::filesystem::exists(old, ec)) {
    std::filesystem::rename(old, fresh, ec);
    if (ec) {
      return old;
    }
  }
  return fresh;
}
std::filesystem::path get_user_data_dir();
// A bold sans-serif TrueType font installed with the OS (button prompt labels); empty if none.
std::filesystem::path get_system_bold_font();

// Crash reporting & stack traces.
void install_crash_handler(const std::filesystem::path& crash_log_path,
                           FaultCallback fault_cb = {});
std::vector<StackFrame> capture_native_stacktrace(std::uint32_t max_frames = 32,
                                                  std::uint32_t skip_frames = 0);

// Atomically writes bytes to `path` (temp file + flush + replace).
bool atomic_write_file(const std::filesystem::path& path,
                       std::span<const std::uint8_t> data,
                       std::string* error_out = nullptr);

// Optional console attachment on Windows GUI subsystems (no-op on POSIX).
void attach_or_open_console();

// Returns current process ID.
std::uint32_t current_process_id() noexcept;

struct ProcessResult {
  bool launched = false;
  int exit_code = -1;
};

// Executes a child process synchronously, streaming stdout and stderr lines via callbacks.
ProcessResult run_process(
    const std::vector<std::string>& args,
    const std::filesystem::path& working_dir = {},
    const std::function<void(std::string_view)>& on_stdout_line = {},
    const std::function<void(std::string_view)>& on_stderr_line = {},
    const std::vector<std::pair<std::string, std::string>>& extra_env = {});

// Launches a detached child process without waiting for exit (used by Launcher Play).
bool launch_detached_process(const std::vector<std::string>& args,
                             const std::filesystem::path& working_dir = {},
                             std::string* error_out = nullptr);

// Dynamic library loading (.dll on Windows, .so/.dylib on POSIX).
void* open_dynamic_library(const std::filesystem::path& path, std::string* error_out = nullptr);
void* get_library_symbol(void* handle, const char* symbol_name);
void close_dynamic_library(void* handle);

// Sampling profiler support. open_current_thread returns a handle another thread can sample;
// sample_thread_stack suspends that thread, unwinds up to max_frames return addresses (leaf
// first) and resumes it. It allocates nothing while the thread is suspended.
void* open_current_thread();
void close_thread_handle(void* handle);
int sample_thread_stack(void* handle, std::uintptr_t* pcs, int max_frames);
// The module containing addr and its load address.
bool module_from_address(std::uintptr_t addr, std::filesystem::path& module, std::uintptr_t& base);

} // namespace mpt::platform
