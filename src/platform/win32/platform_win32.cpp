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

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <map>
#include <mutex>
#include <thread>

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
  // Under RecompLauncher everything goes in the game's data folder it passes.
  if (const wchar_t* rl = _wgetenv(L"RECOMPLAUNCHER_DATA"); rl != nullptr && *rl != L'\0') {
    return std::filesystem::path(rl);
  }
  // Portable by default: keep runtime data next to the executable unless overridden later.
  return get_executable_dir();
}

std::filesystem::path get_system_bold_font() {
  wchar_t win[MAX_PATH] = {};
  const UINT n = GetWindowsDirectoryW(win, MAX_PATH);
  if (n == 0u || n >= MAX_PATH) {
    return {};
  }
  const std::filesystem::path fonts = std::filesystem::path(win) / L"Fonts";
  for (const wchar_t* name : {L"segoeuib.ttf", L"arialbd.ttf", L"tahomabd.ttf"}) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(fonts / name, ec)) {
      return fonts / name;
    }
  }
  return {};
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

namespace {

std::wstring utf8_to_wide(std::string_view utf8) {
  if (utf8.empty()) {
    return {};
  }
  const int needed = MultiByteToWideChar(
      CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (needed <= 0) {
    return {};
  }
  std::wstring out(static_cast<std::size_t>(needed), L'\0');
  MultiByteToWideChar(
      CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
  return out;
}

std::string wide_to_utf8(std::wstring_view wide) {
  if (wide.empty()) {
    return {};
  }
  const int needed = WideCharToMultiByte(
      CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
  if (needed <= 0) {
    return {};
  }
  std::string out(static_cast<std::size_t>(needed), '\0');
  WideCharToMultiByte(
      CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
  return out;
}

std::wstring quote_win_arg(std::wstring_view arg) {
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring_view::npos) {
    return std::wstring(arg);
  }
  std::wstring out;
  out.push_back(L'"');
  for (std::size_t i = 0; i < arg.size(); ++i) {
    std::size_t backslashes = 0;
    while (i < arg.size() && arg[i] == L'\\') {
      ++backslashes;
      ++i;
    }
    if (i == arg.size()) {
      out.append(backslashes * 2u, L'\\');
      break;
    }
    if (arg[i] == L'"') {
      out.append(backslashes * 2u + 1u, L'\\');
      out.push_back(L'"');
    } else {
      out.append(backslashes, L'\\');
      out.push_back(arg[i]);
    }
  }
  out.push_back(L'"');
  return out;
}

std::wstring build_command_line(const std::vector<std::string>& args) {
  std::wstring cmd;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (i > 0) {
      cmd.push_back(L' ');
    }
    cmd += quote_win_arg(utf8_to_wide(args[i]));
  }
  return cmd;
}

std::vector<wchar_t> build_env_block(const std::vector<std::pair<std::string, std::string>>& extra) {
  if (extra.empty()) {
    return {};
  }
  struct CaseInsensitiveLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const {
      return _wcsicmp(a.c_str(), b.c_str()) < 0;
    }
  };
  std::map<std::wstring, std::wstring, CaseInsensitiveLess> env_map;

  LPWCH raw = GetEnvironmentStringsW();
  if (raw) {
    for (const wchar_t* p = raw; *p != L'\0'; p += std::wcslen(p) + 1) {
      std::wstring_view entry(p);
      const std::size_t eq = entry.find(L'=', 1);
      if (eq != std::wstring_view::npos) {
        env_map[std::wstring(entry.substr(0, eq))] = std::wstring(entry.substr(eq + 1));
      }
    }
    FreeEnvironmentStringsW(raw);
  }
  for (const auto& [k, v] : extra) {
    env_map[utf8_to_wide(k)] = utf8_to_wide(v);
  }

  std::vector<wchar_t> block;
  for (const auto& [k, v] : env_map) {
    block.insert(block.end(), k.begin(), k.end());
    block.push_back(L'=');
    block.insert(block.end(), v.begin(), v.end());
    block.push_back(L'\0');
  }
  block.push_back(L'\0');
  return block;
}

void pump_pipe_lines(HANDLE pipe_read, const std::function<void(std::string_view)>& cb) {
  char buf[4096];
  std::string pending;
  DWORD bytes_read = 0;
  while (ReadFile(pipe_read, buf, sizeof(buf), &bytes_read, nullptr) && bytes_read > 0) {
    pending.append(buf, bytes_read);
    std::size_t pos = 0;
    while (true) {
      const std::size_t nl = pending.find('\n', pos);
      if (nl == std::string::npos) {
        break;
      }
      std::size_t len = nl - pos;
      if (len > 0 && pending[pos + len - 1] == '\r') {
        --len;
      }
      if (cb) {
        cb(std::string_view(pending.data() + pos, len));
      }
      pos = nl + 1;
    }
    if (pos > 0) {
      pending.erase(0, pos);
    }
  }
  if (!pending.empty() && cb) {
    if (pending.back() == '\r') {
      pending.pop_back();
    }
    cb(pending);
  }
}

} // namespace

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

  SECURITY_ATTRIBUTES sa{};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;

  HANDLE out_read = nullptr;
  HANDLE out_write = nullptr;
  HANDLE err_read = nullptr;
  HANDLE err_write = nullptr;
  if (!CreatePipe(&out_read, &out_write, &sa, 0) ||
      !CreatePipe(&err_read, &err_write, &sa, 0)) {
    if (out_read) CloseHandle(out_read);
    if (out_write) CloseHandle(out_write);
    if (err_read) CloseHandle(err_read);
    if (err_write) CloseHandle(err_write);
    return res;
  }

  SetHandleInformation(out_read, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(err_read, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
  si.hStdOutput = out_write;
  si.hStdError = err_write;

  PROCESS_INFORMATION pi{};
  std::wstring cmd = build_command_line(args);
  std::vector<wchar_t> env_block = build_env_block(extra_env);
  const wchar_t* cwd_ptr = working_dir.empty() ? nullptr : working_dir.c_str();
  DWORD flags = CREATE_NO_WINDOW;
  if (!env_block.empty()) {
    flags |= CREATE_UNICODE_ENVIRONMENT;
  }

  const BOOL ok = CreateProcessW(
      nullptr,
      cmd.data(),
      nullptr,
      nullptr,
      TRUE,
      flags,
      env_block.empty() ? nullptr : env_block.data(),
      cwd_ptr,
      &si,
      &pi);

  CloseHandle(out_write);
  CloseHandle(err_write);

  if (!ok) {
    CloseHandle(out_read);
    CloseHandle(err_read);
    return res;
  }

  res.launched = true;
  std::thread t_out([&] { pump_pipe_lines(out_read, on_stdout_line); });
  std::thread t_err([&] { pump_pipe_lines(err_read, on_stderr_line); });
  t_out.join();
  t_err.join();

  CloseHandle(out_read);
  CloseHandle(err_read);

  WaitForSingleObject(pi.hProcess, INFINITE);
  DWORD exit_code = 1;
  GetExitCodeProcess(pi.hProcess, &exit_code);
  res.exit_code = static_cast<int>(exit_code);

  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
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
  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  std::wstring cmd = build_command_line(args);
  const wchar_t* cwd_ptr = working_dir.empty() ? nullptr : working_dir.c_str();

  // The game relaunches itself for each game (OSExec): let the new process take the foreground,
  // or Windows leaves its window behind ours without keyboard focus.
  AllowSetForegroundWindow(ASFW_ANY);
  if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                      NORMAL_PRIORITY_CLASS, nullptr, cwd_ptr, &si, &pi)) {
    if (error_out) {
      *error_out = "CreateProcessW failed with error " + std::to_string(GetLastError());
    }
    return false;
  }
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  return true;
}

void* open_dynamic_library(const std::filesystem::path& path, std::string* error_out) {
  HMODULE mod = LoadLibraryW(path.c_str());
  if (!mod && error_out) {
    *error_out = "LoadLibraryW failed for '" + wide_to_utf8(path.wstring()) +
                 "' (error " + std::to_string(GetLastError()) + ")";
  }
  return reinterpret_cast<void*>(mod);
}

void* get_library_symbol(void* handle, const char* symbol_name) {
  if (!handle || !symbol_name) {
    return nullptr;
  }
  return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(handle), symbol_name));
}

void close_dynamic_library(void* handle) {
  if (handle) {
    FreeLibrary(reinterpret_cast<HMODULE>(handle));
  }
}

void* open_current_thread() {
  HANDLE h = nullptr;
  if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h,
                       THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0)) {
    return nullptr;
  }
  return h;
}

void close_thread_handle(void* handle) {
  if (handle != nullptr) {
    CloseHandle(static_cast<HANDLE>(handle));
  }
}

namespace {

// Sampler stack walk support: the top of the sampled thread's stack is copied while it is
// suspended; StackWalk64 then reads that copy, and anything else through ReadProcessMemory,
// which fails instead of faulting on a bad address.
struct SampleStackCopy {
  DWORD64 lo = 0;
  DWORD64 hi = 0;
  std::uint8_t data[64 * 1024];
};
thread_local SampleStackCopy* t_sample_copy = nullptr;

BOOL CALLBACK sample_read_memory(HANDLE, DWORD64 addr, PVOID buf, DWORD size, LPDWORD bytes_read) {
  const SampleStackCopy* c = t_sample_copy;
  if (c != nullptr && addr >= c->lo && addr + size <= c->hi) {
    std::memcpy(buf, c->data + (addr - c->lo), size);
    *bytes_read = size;
    return TRUE;
  }
  SIZE_T got = 0;
  const BOOL ok = ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr), buf, size, &got);
  *bytes_read = static_cast<DWORD>(got);
  return ok;
}

PVOID CALLBACK sample_function_table(HANDLE, DWORD64 addr) {
  DWORD64 base = 0;
  return RtlLookupFunctionEntry(addr, &base, nullptr);
}

DWORD64 CALLBACK sample_module_base(HANDLE, DWORD64 addr) {
  DWORD64 base = 0;
  return RtlLookupFunctionEntry(addr, &base, nullptr) != nullptr ? base : 0;
}

} // namespace

int sample_thread_stack(void* handle, std::uintptr_t* pcs, int max_frames) {
#if defined(_M_X64) || defined(__x86_64__)
  HANDLE th = static_cast<HANDLE>(handle);
  if (th == nullptr || max_frames <= 0) {
    return 0;
  }
  struct ThreadBasicInfo {
    LONG exit_status;
    PVOID teb;
    ULONG_PTR client_id[2];
    ULONG_PTR affinity;
    LONG priority;
    LONG base_priority;
  };
  using NtQit = LONG(WINAPI*)(HANDLE, int, PVOID, ULONG, PULONG);
  static const auto nt_qit = reinterpret_cast<NtQit>(
      reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread")));
  ThreadBasicInfo tbi{};
  if (nt_qit == nullptr || nt_qit(th, 0, &tbi, sizeof(tbi), nullptr) != 0 || tbi.teb == nullptr) {
    return 0;
  }
  static thread_local SampleStackCopy* copy = new SampleStackCopy();
  CONTEXT ctx{};
  ctx.ContextFlags = CONTEXT_FULL;
  if (SuspendThread(th) == static_cast<DWORD>(-1)) {
    return 0;
  }
  bool have = false;
  if (GetThreadContext(th, &ctx)) {
    const auto* tib = static_cast<const NT_TIB*>(tbi.teb);
    const auto stack_hi = reinterpret_cast<DWORD64>(tib->StackBase);
    const auto stack_lo = reinterpret_cast<DWORD64>(tib->StackLimit);
    if (ctx.Rsp >= stack_lo && ctx.Rsp < stack_hi) {
      // Between RSP and the stack base the stack is committed: plain copy, no allocation.
      const DWORD64 n = std::min<DWORD64>(stack_hi - ctx.Rsp, sizeof(copy->data));
      std::memcpy(copy->data, reinterpret_cast<const void*>(ctx.Rsp), static_cast<std::size_t>(n));
      copy->lo = ctx.Rsp;
      copy->hi = ctx.Rsp + n;
      have = true;
    }
  }
  ResumeThread(th);
  if (!have) {
    return 0;
  }
  STACKFRAME64 frame{};
  frame.AddrPC.Offset = ctx.Rip;
  frame.AddrPC.Mode = AddrModeFlat;
  frame.AddrStack.Offset = ctx.Rsp;
  frame.AddrStack.Mode = AddrModeFlat;
  frame.AddrFrame.Offset = ctx.Rbp;
  frame.AddrFrame.Mode = AddrModeFlat;
  t_sample_copy = copy;
  int n = 0;
  while (n < max_frames &&
         StackWalk64(IMAGE_FILE_MACHINE_AMD64, GetCurrentProcess(), th, &frame, &ctx, sample_read_memory,
                     sample_function_table, sample_module_base, nullptr) &&
         frame.AddrPC.Offset >= 0x10000u) {
    pcs[n++] = static_cast<std::uintptr_t>(frame.AddrPC.Offset);
  }
  t_sample_copy = nullptr;
  return n;
#else
  (void)handle;
  (void)pcs;
  (void)max_frames;
  return 0;
#endif
}

bool module_from_address(std::uintptr_t addr, std::filesystem::path& module, std::uintptr_t& base) {
  HMODULE mod = nullptr;
  if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(addr), &mod)) {
    return false;
  }
  wchar_t buf[MAX_PATH];
  const DWORD len = GetModuleFileNameW(mod, buf, MAX_PATH);
  if (len == 0u) {
    return false;
  }
  module = std::filesystem::path(std::wstring(buf, len));
  base = reinterpret_cast<std::uintptr_t>(mod);
  return true;
}

} // namespace mpt::platform
