#include "mpt/gx/gx_async.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace mpt::gx {
namespace {

std::size_t round_up_pow2(std::size_t v) {
  std::size_t p = 1;
  while (p < v) {
    p <<= 1;
  }
  return p;
}

} // namespace

GxAsyncFeeder::GxAsyncFeeder(GxFifoProcessor& fifo, std::size_t max_backlog)
    : m_fifo(fifo), m_max_backlog(std::max<std::size_t>(max_backlog, 4096u)) {
  m_ring.resize(round_up_pow2(m_max_backlog * 2u));
  m_mask = m_ring.size() - 1u;
}

GxAsyncFeeder::~GxAsyncFeeder() {
  stop();
}

void GxAsyncFeeder::start() {
  if (m_thread.joinable()) {
    return;
  }
  m_stop.store(false, std::memory_order_release);
  m_thread = std::thread([this]() {
    if (m_start_hook) {
      m_start_hook();
    }
    worker();
  });
}

void GxAsyncFeeder::stop() {
  if (!m_thread.joinable()) {
    return;
  }
  flush();
  m_stop.store(true, std::memory_order_release);
  m_thread.join();
}

void GxAsyncFeeder::push_write(std::uint32_t size, std::uint32_t value) {
  if (!m_thread.joinable()) {
    m_fifo.push_write(size, value);
    return;
  }
  std::uint8_t b[4];
  std::size_t n = 0;
  if (size == 4u) {
    b[0] = static_cast<std::uint8_t>(value >> 24);
    b[1] = static_cast<std::uint8_t>(value >> 16);
    b[2] = static_cast<std::uint8_t>(value >> 8);
    b[3] = static_cast<std::uint8_t>(value);
    n = 4;
  } else if (size == 2u) {
    b[0] = static_cast<std::uint8_t>(value >> 8);
    b[1] = static_cast<std::uint8_t>(value);
    n = 2;
  } else if (size == 1u) {
    b[0] = static_cast<std::uint8_t>(value);
    n = 1;
  } else {
    return;
  }
  for (std::size_t i = 0; i < n; ++i) {
    m_burst[m_burst_len++] = b[i];
    if (m_burst_len == m_burst.size()) {
      publish(m_burst.data(), m_burst_len);
      m_burst_len = 0;
    }
  }
}

void GxAsyncFeeder::flush() {
  if (m_burst_len != 0u) {
    publish(m_burst.data(), m_burst_len);
    m_burst_len = 0;
  }
}

void GxAsyncFeeder::publish(const std::uint8_t* data, std::size_t size) {
  std::uint64_t w = m_write.load(std::memory_order_relaxed);
  // Bounded backlog: wait for the worker, as the CPU stalls on a full FIFO.
  if (w + size - m_read.load(std::memory_order_acquire) > m_max_backlog) {
    m_stalls.fetch_add(1, std::memory_order_relaxed);
    while (w + size - m_read.load(std::memory_order_acquire) > m_max_backlog) {
      std::this_thread::yield();
    }
  }
  for (std::size_t i = 0; i < size; ++i) {
    m_ring[(w + i) & m_mask] = data[i];
  }
  m_write.store(w + size, std::memory_order_release);
}

void GxAsyncFeeder::sync() {
  if (!m_thread.joinable()) {
    return;
  }
  flush();
  const std::uint64_t target = m_write.load(std::memory_order_relaxed);
  while (m_done.load(std::memory_order_acquire) < target) {
    std::this_thread::yield();
  }
}

void GxAsyncFeeder::retrace() {
  if (!m_thread.joinable() || m_max_lag == 0u) {
    return;
  }
  flush();
  // Retraces the guest clock fires back to back to catch up (after a wait) would mark almost the
  // same position and shrink the allowed lag to nothing: count at most one per ~10 ms.
  const auto now = std::chrono::steady_clock::now();
  if (m_retrace_count != 0u && now - m_last_retrace < std::chrono::milliseconds(10)) {
    return;
  }
  m_last_retrace = now;
  // Everything pushed before the retrace m_max_lag retraces back must be processed.
  const std::uint64_t mark = m_retrace_marks[(m_retrace_count + 8u - m_max_lag) % 8u];
  if (m_retrace_count >= m_max_lag && m_done.load(std::memory_order_acquire) < mark) {
    m_retrace_waits.fetch_add(1, std::memory_order_relaxed);
    while (m_done.load(std::memory_order_acquire) < mark) {
      std::this_thread::yield();
    }
  }
  m_retrace_marks[m_retrace_count % 8u] = m_write.load(std::memory_order_relaxed);
  ++m_retrace_count;
}

void GxAsyncFeeder::worker() {
  std::vector<std::uint8_t> chunk;
  chunk.reserve(64u * 1024u);
  std::uint32_t idle = 0;
  for (;;) {
    const std::uint64_t r = m_read.load(std::memory_order_relaxed);
    const std::uint64_t w = m_write.load(std::memory_order_acquire);
    if (w == r) {
      if (m_stop.load(std::memory_order_acquire) && m_write.load(std::memory_order_acquire) == r) {
        break;
      }
      // Spin briefly (commands usually follow quickly), then back off.
      if (++idle < 2000u) {
        std::this_thread::yield();
      } else {
        std::this_thread::sleep_for(std::chrono::microseconds(200));
      }
      continue;
    }
    idle = 0;
    const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(w - r, 64u * 1024u));
    chunk.resize(n);
    const std::size_t start = static_cast<std::size_t>(r & m_mask);
    const std::size_t first = std::min(n, m_ring.size() - start);
    std::memcpy(chunk.data(), m_ring.data() + start, first);
    if (first < n) {
      std::memcpy(chunk.data() + first, m_ring.data(), n - first);
    }
    // Free the ring space before processing so the guest keeps running while we decode.
    m_read.store(r + n, std::memory_order_release);
    m_fifo.push_bytes(chunk.data(), n);
    m_done.store(r + n, std::memory_order_release);
  }
}

void GxAsyncFeeder::queue_pe_finish() {
  std::lock_guard lock(m_event_mutex);
  m_events.push_back(PeEvent{true, 0, false});
  m_have_events.store(true, std::memory_order_release);
}

void GxAsyncFeeder::queue_pe_token(std::uint16_t token, bool irq) {
  std::lock_guard lock(m_event_mutex);
  m_events.push_back(PeEvent{false, token, irq});
  m_have_events.store(true, std::memory_order_release);
}

void GxAsyncFeeder::drain_events(const std::function<void()>& on_finish,
                                 const std::function<void(std::uint16_t, bool)>& on_token) {
  if (!m_have_events.load(std::memory_order_acquire)) {
    return;
  }
  std::vector<PeEvent> events;
  {
    std::lock_guard lock(m_event_mutex);
    events.swap(m_events);
    m_have_events.store(false, std::memory_order_release);
  }
  for (const auto& e : events) {
    if (e.finish) {
      on_finish();
    } else {
      on_token(e.token, e.irq);
    }
  }
}

} // namespace mpt::gx
