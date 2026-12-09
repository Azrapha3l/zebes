#include "mpt/audio/audio_output.hpp"
#include "mpt/diagnostics/log.hpp"

#include <SDL3/SDL.h>

#include <utility>

namespace mpt::audio {

AudioOutput::~AudioOutput() {
  shutdown();
}

bool AudioOutput::init(int sample_rate) {
  shutdown();
  if (sample_rate <= 0) {
    sample_rate = 32000;
  }

  m_sample_rate = sample_rate;
  SDL_AudioSpec spec{};
  spec.format = SDL_AUDIO_S16;
  spec.channels = 2;
  spec.freq = sample_rate;

  m_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
  if (!m_stream) {
    MPT_LOG_WARN(mpt::diag::LogCategory::Audio,
                 "AudioOutput::init({}) could not open playback stream: {} (continuing muted)",
                 sample_rate, SDL_GetError());
    return false;
  }

  if (!SDL_ResumeAudioStreamDevice(m_stream)) {
    MPT_LOG_WARN(mpt::diag::LogCategory::Audio,
                 "SDL_ResumeAudioStreamDevice failed: {}", SDL_GetError());
  }
  m_initialized = true;
  MPT_LOG_INFO(mpt::diag::LogCategory::Audio,
               "Initialized SDL3 AudioOutput ({} Hz, S16 stereo)", sample_rate);
  return true;
}

void AudioOutput::shutdown() {
  if (m_stream) {
    SDL_DestroyAudioStream(m_stream);
    m_stream = nullptr;
  }
  m_initialized = false;
}

void AudioOutput::convert_be16_to_le16(const std::uint8_t* src,
                                       std::int16_t* dst,
                                       std::size_t sample_count) noexcept {
  if (!src || !dst) {
    return;
  }
  for (std::size_t i = 0; i < sample_count; ++i) {
    const std::uint16_t u = (static_cast<std::uint16_t>(src[i * 2u]) << 8) |
                            static_cast<std::uint16_t>(src[i * 2u + 1u]);
    dst[i] = static_cast<std::int16_t>(u);
  }
}

void AudioOutput::push_pcm_be16(const std::uint8_t* be16_stereo, std::size_t byte_count) {
  if (!be16_stereo || byte_count < 2u) {
    return;
  }
  const std::size_t sample_count = byte_count / 2u;
  if (m_scratch.size() < sample_count) {
    m_scratch.resize(sample_count);
  }
  convert_be16_to_le16(be16_stereo, m_scratch.data(), sample_count);
  // AI DMA frames hold the right sample first; the host stream wants left first.
  for (std::size_t i = 0; i + 1u < sample_count; i += 2u) {
    std::swap(m_scratch[i], m_scratch[i + 1u]);
  }
  m_samples_pushed += sample_count / 2u; // Stereo frames

  if (m_stream && m_max_queued_ms > 0) {
    const std::int64_t cap = static_cast<std::int64_t>(m_sample_rate) * 4 * m_max_queued_ms / 1000;
    if (SDL_GetAudioStreamQueued(m_stream) > cap) {
      m_samples_dropped += sample_count / 2u;
      return;
    }
  }
  if (m_stream) {
    SDL_PutAudioStreamData(
        m_stream, m_scratch.data(), static_cast<int>(sample_count * sizeof(std::int16_t)));
  }
}

} // namespace mpt::audio
