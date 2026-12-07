#include "mpt/platform/platform.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>
#include <fcntl.h>
#include <io.h>
#include <timeapi.h>

#include <cstdio>
#include <cstring>
#include <mutex>

namespace mpt::platform {
namespace {

LARGE_INTEGER g_qpc_freq{};
std::once_flag g_qpc_once;

std::filesystem::path g_crash_log_path;
FaultCallback g_fault_cb;
std::mutex g_crash_mutex;
bool g_handler_installed = false;

LONG CALLBACK vectored_exception_handler(EXCEPTION_POINTERS* ep) {
  if (!ep || !ep->ExceptionRecord) {
    return EXCEPTION_CONTINUE_SEARCH;
  }

  const auto code = ep->ExceptionRecord->ExceptionCode;
  if (code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2 && g_fault_cb) {
    const auto fault_addr = static_cast<std::uintptr_t>(ep->ExceptionRecord->ExceptionInformation[1]);
#if defined(_M_X64) || defined(__x86_64__)
    const auto pc = static_cast<std::uintptr_t>(ep->ContextRecord->Rip);
#else
    const auto pc = 0;
#endif
    if (g_fault_cb(fault_addr, pc)) {
      return EXCEPTION_CONTINUE_EXECUTION;
    }
  }

  // Only log severe fatal exceptions; ignore C++ EH / debugger / RPC exceptions.
  const bool is_fatal = (code == EXCEPTION_ACCESS_VIOLATION ||
                         code == EXCEPTION_ILLEGAL_INSTRUCTION ||
                         code == EXCEPTION_INT_DIVIDE_BY_ZERO ||
                         code == EXCEPTION_STACK_OVERFLOW ||
                         code == EXCEPTION_PRIV_INSTRUCTION);
  if (!is_fatal) {
    return EXCEPTION_CONTINUE_SEARCH;
  }

  std::lock_guard lock(g_crash_mutex);
  if (!g_crash_log_path.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(g_crash_log_path.parent_path(), ec);
    if (FILE* f = std::fopen(g_crash_log_path.string().c_str(), "ab")) {
      std::fprintf(f, "\n=== UNHANDLED WIN32 EXCEPTION 0x%08lX ===\n",
                   static_cast<unsigned long>(code));
      std::fprintf(f, "ExceptionAddress: 0x%p\n", ep->ExceptionRecord->ExceptionAddress);
      const auto frames = capture_native_stacktrace(32, 1);
      for (std::size_t i = 0; i < frames.size(); ++i) {
        std::fprintf(f, "  #%02zu 0x%016llX %s\n",
                     i,
                     static_cast<unsigned long long>(frames[i].address),
                     frames[i].symbol.c_str());
      }
      std::fclose(f);
    }
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

std::uint64_t now_ns() noexcept {
  std::call_once(g_qpc_once, [] {
    QueryPerformanceFrequency(&g_qpc_freq);
  });
  LARGE_INTEGER counter{};
  QueryPerformanceCounter(&counter);
  if (g_qpc_freq.QuadPart == 0) {
    return 0;
  }
  const unsigned __int128 ticks = static_cast<unsigned __int128>(counter.QuadPart);
  return static_cast<std::uint64_t>((ticks * 1000000000ULL) / static_cast<unsigned __int128>(g_qpc_freq.QuadPart));
}

void sleep_until_ns(std::uint64_t target_ns) noexcept {
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x2
#endif
  thread_local HANDLE timer = nullptr;
  if (!timer) {
    timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) {
      timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    }
  }

  for (;;) {
    const std::uint64_t now = now_ns();
    if (now >= target_ns) {
      return;
    }
    const std::uint64_t remaining = target_ns - now;
    if (remaining < 200'000ULL) {
      YieldProcessor();
      continue;
    }
    LARGE_INTEGER due{};
    due.QuadPart = -static_cast<LONGLONG>((remaining - 100'000ULL) / 100ULL);
    if (!timer || !SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
      Sleep(1);
      continue;
    }
    WaitForSingleObject(timer, INFINITE);
  }
}

void* reserve_virtual_memory(std::uintptr_t preferred_base, std::size_t size) {
  return VirtualAlloc(reinterpret_cast<void*>(preferred_base), size, MEM_RESERVE, PAGE_READWRITE);
}

bool release_virtual_memory(void* base, std::size_t) {
  if (!base) {
    return true;
  }
  return VirtualFree(base, 0, MEM_RELEASE) != 0;
}

bool commit_memory(void* addr, std::size_t size) {
  if (!addr || size == 0) {
    return false;
  }
  return VirtualAlloc(addr, size, MEM_COMMIT, PAGE_READWRITE) != nullptr;
}

bool decommit_memory(void* addr, std::size_t size) {
  if (!addr || size == 0) {
    return false;
  }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  return VirtualFree(addr, size, MEM_DECOMMIT) != 0;
#pragma clang diagnostic pop
}

bool protect_memory(void* addr, std::size_t size, MemoryProtect prot) {
  DWORD win_prot = PAGE_READWRITE;
  switch (prot) {
  case MemoryProtect::None:
    win_prot = PAGE_NOACCESS;
    break;
  case MemoryProtect::Read:
    win_prot = PAGE_READONLY;
    break;
  case MemoryProtect::ReadWrite:
    win_prot = PAGE_READWRITE;
    break;
  }
  DWORD old_prot = 0;
  return VirtualProtect(addr, size, win_prot, &old_prot) != 0;
}

std::filesystem::path get_executable_dir() {
  wchar_t buf[MAX_PATH]{};
  const DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  if (len == 0 || len >= MAX_PATH) {
    return std::filesystem::current_path();
  }
  return std::filesystem::path(buf).parent_path();
}

std::filesystem::path get_user_data_dir() {
  // Portable by default: keep runtime data next to the executable unless overridden later.
  return get_executable_dir();
}

void install_crash_handler(const std::filesystem::path& crash_log_path, FaultCallback fault_cb) {
  std::lock_guard lock(g_crash_mutex);
  g_crash_log_path = crash_log_path;
  g_fault_cb = std::move(fault_cb);
  if (!g_handler_installed) {
    AddVectoredExceptionHandler(1, vectored_exception_handler);
    g_handler_installed = true;
  }
}

std::vector<StackFrame> capture_native_stacktrace(std::uint32_t max_frames, std::uint32_t skip_frames) {
  std::vector<StackFrame> result;
  if (max_frames == 0) {
    return result;
  }
  if (max_frames > 62) {
    max_frames = 62;
  }
  void* raw_frames[62]{};
  const USHORT captured = CaptureStackBackTrace(skip_frames + 1, max_frames, raw_frames, nullptr);

  HANDLE proc = GetCurrentProcess();
  static std::once_flag sym_once;
  std::call_once(sym_once, [proc] {
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS);
    SymInitialize(proc, nullptr, TRUE);
  });

  alignas(SYMBOL_INFO) char sym_buf[sizeof(SYMBOL_INFO) + 256]{};
  auto* sym = reinterpret_cast<SYMBOL_INFO*>(sym_buf);
  sym->SizeOfStruct = sizeof(SYMBOL_INFO);
  sym->MaxNameLen = 255;

  result.reserve(captured);
  for (USHORT i = 0; i < captured; ++i) {
    StackFrame frame{};
    frame.address = reinterpret_cast<std::uintptr_t>(raw_frames[i]);
    DWORD64 disp = 0;
    if (SymFromAddr(proc, static_cast<DWORD64>(frame.address), &disp, sym)) {
      frame.symbol = std::string(sym->Name) + "+0x" +
                     [disp] {
                       char hex[32]{};
                       std::snprintf(hex, sizeof(hex), "%llx", static_cast<unsigned long long>(disp));
                       return std::string(hex);
                     }();
    } else {
      frame.symbol = "<unknown>";
    }
    result.push_back(std::move(frame));
  }
  return result;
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
  tmp += L".tmp";

  HANDLE h = CreateFileW(tmp.c_str(),
                         GENERIC_WRITE,
                         0,
                         nullptr,
                         CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL,
                         nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (error_out) {
      *error_out = "CreateFileW failed with error " + std::to_string(GetLastError());
    }
    return false;
  }

  std::size_t written_total = 0;
  while (written_total < data.size()) {
    const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(data.size() - written_total, 0x40000000ULL));
    DWORD written = 0;
    if (!WriteFile(h, data.data() + written_total, chunk, &written, nullptr) || written == 0) {
      const DWORD err = GetLastError();
      CloseHandle(h);
      DeleteFileW(tmp.c_str());
      if (error_out) {
        *error_out = "WriteFile failed with error " + std::to_string(err);
      }
      return false;
    }
    written_total += written;
  }

  FlushFileBuffers(h);
  CloseHandle(h);

  if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    const DWORD err = GetLastError();
    DeleteFileW(tmp.c_str());
    if (error_out) {
      *error_out = "MoveFileExW failed with error " + std::to_string(err);
    }
    return false;
  }

  return true;
}

void attach_or_open_console() {
  HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
  if (err && err != INVALID_HANDLE_VALUE) {
    return;
  }
  if (!AttachConsole(ATTACH_PARENT_PROCESS) && !AllocConsole()) {
    return;
  }
  FILE* fp = nullptr;
  freopen_s(&fp, "CONOUT$", "w", stdout);
  freopen_s(&fp, "CONOUT$", "w", stderr);
}

std::uint32_t current_process_id() noexcept {
  return static_cast<std::uint32_t>(GetCurrentProcessId());
}

} // namespace mpt::platform
