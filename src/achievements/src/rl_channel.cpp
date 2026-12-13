#include "mpt/achievements/rl_channel.hpp"

#include "mpt/diagnostics/log.hpp"

#include <chrono>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace mpt::ach {
namespace {

std::string json_escape(const std::string& s) {
  std::string o;
  for (const char c : s) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      o += ' ';
    } else {
      o += c;
    }
  }
  return o;
}

std::uint64_t now_ms() {
  return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                        std::chrono::steady_clock::now().time_since_epoch())
                                        .count());
}

// A connection that never blocks the game: reads what is waiting, writes what fits.
class Conn {
public:
  ~Conn() { close(); }
  bool open(const std::string& address) {
#if defined(_WIN32)
    const std::wstring w(address.begin(), address.end());
    HANDLE h = CreateFileW(w.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
      if (GetLastError() == ERROR_PIPE_BUSY && WaitNamedPipeW(w.c_str(), 200)) {
        h = CreateFileW(w.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
      }
      if (h == INVALID_HANDLE_VALUE) {
        return false;
      }
    }
    DWORD mode = PIPE_READMODE_BYTE;
    SetNamedPipeHandleState(h, &mode, nullptr, nullptr);
    m_h = h;
    return true;
#else
    const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
      return false;
    }
    sockaddr_un sa{};
    sa.sun_family = AF_UNIX;
    if (address.size() >= sizeof(sa.sun_path)) {
      ::close(fd);
      return false;
    }
    std::memcpy(sa.sun_path, address.c_str(), address.size() + 1);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
      ::close(fd);
      return false;
    }
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    m_fd = fd;
    return true;
#endif
  }
  void close() {
#if defined(_WIN32)
    if (m_h != INVALID_HANDLE_VALUE) {
      CloseHandle(m_h);
      m_h = INVALID_HANDLE_VALUE;
    }
#else
    if (m_fd >= 0) {
      ::close(m_fd);
      m_fd = -1;
    }
#endif
  }
  bool is_open() const {
#if defined(_WIN32)
    return m_h != INVALID_HANDLE_VALUE;
#else
    return m_fd >= 0;
#endif
  }
  // Appends what is waiting; false when the connection is gone.
  bool read_some(std::string& buf) {
#if defined(_WIN32)
    DWORD avail = 0;
    if (!PeekNamedPipe(m_h, nullptr, 0, nullptr, &avail, nullptr)) {
      return false;
    }
    while (avail > 0) {
      char tmp[4096];
      DWORD got = 0;
      const DWORD want = avail < sizeof(tmp) ? avail : static_cast<DWORD>(sizeof(tmp));
      if (!ReadFile(m_h, tmp, want, &got, nullptr)) {
        return false;
      }
      buf.append(tmp, got);
      avail -= got;
    }
    return true;
#else
    char tmp[4096];
    for (;;) {
      const ssize_t n = ::recv(m_fd, tmp, sizeof(tmp), 0);
      if (n > 0) {
        buf.append(tmp, static_cast<std::size_t>(n));
        continue;
      }
      if (n == 0) {
        return false;
      }
      return errno == EAGAIN || errno == EWOULDBLOCK;
    }
#endif
  }
  // Writes a whole line or nothing that matters: false when the connection is gone.
  bool write_all(const std::string& s) {
#if defined(_WIN32)
    std::size_t off = 0;
    while (off < s.size()) {
      DWORD put = 0;
      if (!WriteFile(m_h, s.data() + off, static_cast<DWORD>(s.size() - off), &put, nullptr)) {
        return false;
      }
      off += put;
    }
    return true;
#else
    std::size_t off = 0;
    while (off < s.size()) {
      const ssize_t n = ::send(m_fd, s.data() + off, s.size() - off, MSG_NOSIGNAL);
      if (n > 0) {
        off += static_cast<std::size_t>(n);
        continue;
      }
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        pollfd pfd{m_fd, POLLOUT, 0};
        ::poll(&pfd, 1, 50);
        continue;
      }
      return false;
    }
    return true;
#endif
  }

private:
#if defined(_WIN32)
  HANDLE m_h = INVALID_HANDLE_VALUE;
#else
  int m_fd = -1;
#endif
};

} // namespace

std::unique_ptr<RlChannel> RlChannel::create_from_environment() {
  const char* s = std::getenv("RL_SESSION");
  if (s == nullptr || *s == '\0') {
    return nullptr;
  }
  const std::string addr(s);
  if (addr.rfind("tcp:", 0) == 0) {
    MPT_LOG_WARN(mpt::diag::LogCategory::Core, "Achievements: RecompLauncher's TCP channel (Android) is not supported");
    return nullptr;
  }
  MPT_LOG_INFO(mpt::diag::LogCategory::Core, "Achievements: RecompLauncher channel '{}'", addr);
  return std::make_unique<RlChannel>(addr);
}

RlChannel::RlChannel(std::string address) : m_address(std::move(address)), m_frame_base(now_ms()) {
  m_thread = std::thread([this] { run(); });
}

RlChannel::~RlChannel() { shutdown(); }

void RlChannel::shutdown() {
  m_stop.store(true);
  if (m_thread.joinable()) {
    m_thread.join();
  }
}

void RlChannel::queue_line(std::string line) {
  std::lock_guard lock(m_mutex);
  m_out.push_back(std::move(line));
}

void RlChannel::event(const std::string& name, bool earlier) {
  // `frame`: 60ths of a second since the game started.
  const std::uint64_t frame = (now_ms() - m_frame_base) * 60 / 1000;
  std::string l = "{\"t\":\"event\",\"name\":\"" + json_escape(name) + "\",\"frame\":" + std::to_string(frame);
  if (earlier) {
    l += ",\"earlier\":true";
  }
  queue_line(l + "}\n");
}

void RlChannel::save_loaded() {
  const std::uint64_t frame = (now_ms() - m_frame_base) * 60 / 1000;
  queue_line("{\"t\":\"save_loaded\",\"frame\":" + std::to_string(frame) + "}\n");
}

void RlChannel::handle_line(const std::string& line) {
  // Only `quiet` matters to an events-only game (no memory rules, so `list` carries nothing to run).
  if (line.find("\"t\":\"quiet\"") != std::string::npos || line.find("\"t\": \"quiet\"") != std::string::npos) {
    if (!m_quiet.exchange(true)) {
      MPT_LOG_INFO(mpt::diag::LogCategory::Core, "Achievements: RecompLauncher shows the unlock toasts");
    }
  }
}

void RlChannel::run() {
  Conn conn;
  std::string inbuf;
  std::uint64_t next_try = 0;
  while (!m_stop.load()) {
    if (!conn.is_open()) {
      m_connected.store(false);
      const std::uint64_t t = now_ms();
      if (t >= next_try) {
        next_try = t + 2000;
        if (conn.open(m_address)) {
          inbuf.clear();
          const std::string hello = std::string("{\"t\":\"hello\",\"sdk\":\"zebes-") + MPT_VERSION +
                                    "\",\"console\":\"\",\"memory\":false,\"game\":\"zebes\",\"version\":\"" +
                                    MPT_VERSION + "\"}\n";
          if (conn.write_all(hello)) {
            m_connected.store(true);
            MPT_LOG_INFO(mpt::diag::LogCategory::Core, "Achievements: connected to RecompLauncher");
          } else {
            conn.close();
          }
        }
      }
    }
    if (conn.is_open()) {
      if (!conn.read_some(inbuf)) {
        conn.close();
        continue;
      }
      std::size_t nl;
      while ((nl = inbuf.find('\n')) != std::string::npos) {
        handle_line(inbuf.substr(0, nl));
        inbuf.erase(0, nl + 1);
      }
      for (;;) {
        std::string line;
        {
          std::lock_guard lock(m_mutex);
          if (m_out.empty()) {
            break;
          }
          line = m_out.front();
        }
        if (!conn.write_all(line)) {
          conn.close(); // the line stays queued and goes again whole
          break;
        }
        std::lock_guard lock(m_mutex);
        m_out.pop_front();
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

} // namespace mpt::ach
