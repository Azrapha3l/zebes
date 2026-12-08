#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

struct SDL_AudioStream;

namespace mpt::audio {

class AudioOutput {
public:
  AudioOutput() = default;
  ~AudioOutput();

  AudioOutput(const AudioOutput&) = delete;
  AudioOutput& operator=(const AudioOutput&) = delete;

  bool init(int sample_rate = 32000);
  void shutdown();

  // Decodes big-endian 16-bit stereo AI/DSP samples into host little-endian S16 and queues them.
  void push_pcm_be16(const std::uint8_t* be16_stereo, std::size_t byte_count);

  static void convert_be16_to_le16(const std::uint8_t* src,
                                   std::int16_t* dst,
                                   std::size_t sample_count) noexcept;

  bool is_initialized() const noexcept { return m_initialized; }
  std::uint64_t samples_pushed() const noexcept { return m_samples_pushed; }
  std::uint64_t samples_dropped() const noexcept { return m_samples_dropped; }
  // Pushes that would grow the device queue beyond this much audio are dropped (the guest can
  // produce audio faster than real time). 0 = unlimited.
  void set_max_queued_ms(int ms) noexcept { m_max_queued_ms = ms; }

private:
  SDL_AudioStream* m_stream = nullptr;
  std::vector<std::int16_t> m_scratch;
  std::uint64_t m_samples_pushed = 0;
  std::uint64_t m_samples_dropped = 0;
  int m_sample_rate = 32000;
  int m_max_queued_ms = 150;
  bool m_initialized = false;
};

} // namespace mpt::audio
