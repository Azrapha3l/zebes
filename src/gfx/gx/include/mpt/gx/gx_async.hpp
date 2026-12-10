#pragma once

#include "mpt/gx/gx_fifo.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace mpt::gx {

// Runs a GxFifoProcessor on its own thread, like the GPU consuming the command FIFO in parallel
// with the CPU. The guest thread writes the gather pipe into a single-producer ring in 32-byte
// bursts; the worker feeds the processor. The backlog is bounded (the real CPU FIFO is too), so
// the worker never trails the guest by more than `max_backlog` bytes of commands.
//
// Callbacks the processor raises on the worker (PE finish / token) are not run there: install
// queue_pe_finish / queue_pe_token as the processor's PE callbacks and call drain_events() on the
// guest thread, which runs the guest-side handlers in order.
class GxAsyncFeeder {
public:
  GxAsyncFeeder(GxFifoProcessor& fifo, std::size_t max_backlog = 1u << 20);
  ~GxAsyncFeeder();

  GxAsyncFeeder(const GxAsyncFeeder&) = delete;
  GxAsyncFeeder& operator=(const GxAsyncFeeder&) = delete;

  // Runs first on the worker thread (e.g. to register it with a profiler).
  void set_worker_start_hook(std::function<void()> hook) { m_start_hook = std::move(hook); }
  void start();
  // Processes everything already pushed, then stops the worker.
  void stop();
  bool running() const noexcept { return m_thread.joinable(); }

  // Guest thread: one gather-pipe write (1, 2 or 4 bytes, big-endian value).
  void push_write(std::uint32_t size, std::uint32_t value);
  // Guest thread: publish a partial burst (call where the guest may wait on the GPU).
  void flush();
  // Guest thread: block until the worker has processed everything pushed so far.
  void sync();
  // Guest thread, at each video retrace: wait until the worker has processed everything pushed
  // before the retrace `max_lag_frames()` retraces ago, then mark this one. Keeps the worker within
  // a couple of frames of the
  // guest, as the real GPU is: the worker reads vertex arrays and display lists from guest memory
  // when it gets to them, and games rewrite per-frame buffers (skinned models) once the frame that
  // used them has been shown. A worker frames behind drew those draws with the new data.
  void retrace();
  void set_max_lag_frames(std::uint32_t frames) noexcept { m_max_lag = std::min<std::uint32_t>(frames, 7u); } // 0 = no bound
  std::uint32_t max_lag_frames() const noexcept { return m_max_lag; }
  std::uint64_t retrace_waits() const noexcept { return m_retrace_waits.load(std::memory_order_relaxed); }

  // Worker side (processor callbacks).
  void queue_pe_finish();
  void queue_pe_token(std::uint16_t token, bool irq);
  // Guest thread: run queued PE events.
  void drain_events(const std::function<void()>& on_finish,
                    const std::function<void(std::uint16_t, bool)>& on_token);

  std::uint64_t bytes_pushed() const noexcept { return m_write.load(std::memory_order_relaxed); }
  std::uint64_t stalls() const noexcept { return m_stalls.load(std::memory_order_relaxed); }

private:
  void publish(const std::uint8_t* data, std::size_t size);
  void worker();

  GxFifoProcessor& m_fifo;
  std::vector<std::uint8_t> m_ring;
  std::size_t m_mask = 0;
  std::size_t m_max_backlog = 0;
  alignas(64) std::atomic<std::uint64_t> m_write{0};
  alignas(64) std::atomic<std::uint64_t> m_read{0};
  // Bytes fully processed (m_read moves first, so the guest can refill the ring meanwhile).
  alignas(64) std::atomic<std::uint64_t> m_done{0};
  alignas(64) std::atomic<bool> m_stop{false};
  std::atomic<std::uint64_t> m_stalls{0};
  std::atomic<std::uint64_t> m_retrace_waits{0};
  std::array<std::uint64_t, 8> m_retrace_marks{}; // m_write at the last 8 retraces (ring)
  std::uint32_t m_retrace_count = 0;
  std::uint32_t m_max_lag = 2;
  std::chrono::steady_clock::time_point m_last_retrace{};
  std::array<std::uint8_t, 32> m_burst{};
  std::size_t m_burst_len = 0;
  std::thread m_thread;
  std::function<void()> m_start_hook;

  struct PeEvent {
    bool finish = false;
    std::uint16_t token = 0;
    bool irq = false;
  };
  std::mutex m_event_mutex;
  std::vector<PeEvent> m_events;
  std::atomic<bool> m_have_events{false};
};

} // namespace mpt::gx
