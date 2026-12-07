#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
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
std::filesystem::path get_user_data_dir();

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

} // namespace mpt::platform
