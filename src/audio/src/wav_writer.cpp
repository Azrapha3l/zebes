#include "mpt/audio/wav_writer.hpp"

#include <algorithm>

namespace mpt::audio {

namespace {

void put_le(std::ofstream& f, std::uint32_t v, int bytes) {
  for (int i = 0; i < bytes; ++i) {
    f.put(static_cast<char>((v >> (8 * i)) & 0xFFu));
  }
}

} // namespace

WavWriter::~WavWriter() {
  close();
}

bool WavWriter::open(const std::filesystem::path& path, std::uint32_t sample_rate) {
  close();
  m_file.open(path, std::ios::binary | std::ios::trunc);
  if (!m_file.is_open()) {
    return false;
  }
  m_data_bytes = 0;
  m_file.write("RIFF", 4);
  put_le(m_file, 0u, 4); // patched by close()
  m_file.write("WAVEfmt ", 8);
  put_le(m_file, 16u, 4);              // fmt chunk size
  put_le(m_file, 1u, 2);               // PCM
  put_le(m_file, 2u, 2);               // channels
  put_le(m_file, sample_rate, 4);
  put_le(m_file, sample_rate * 4u, 4); // byte rate
  put_le(m_file, 4u, 2);               // block align
  put_le(m_file, 16u, 2);              // bits per sample
  m_file.write("data", 4);
  put_le(m_file, 0u, 4); // patched by close()
  return static_cast<bool>(m_file);
}

void WavWriter::write_ai_block(const std::uint8_t* be16_rl, std::size_t byte_count) {
  if (!m_file.is_open() || be16_rl == nullptr) {
    return;
  }
  const std::size_t frames = byte_count / 4u;
  m_scratch.resize(frames * 4u);
  for (std::size_t i = 0; i < frames; ++i) {
    const std::uint8_t* in = be16_rl + i * 4u;
    std::uint8_t* out = m_scratch.data() + i * 4u;
    out[0] = in[3]; // left (second in the AI frame), little-endian
    out[1] = in[2];
    out[2] = in[1]; // right (first in the AI frame)
    out[3] = in[0];
  }
  m_file.write(reinterpret_cast<const char*>(m_scratch.data()), static_cast<std::streamsize>(m_scratch.size()));
  m_data_bytes += m_scratch.size();
}

void WavWriter::close() {
  if (!m_file.is_open()) {
    return;
  }
  const auto data = static_cast<std::uint32_t>(std::min<std::uint64_t>(m_data_bytes, 0xFFFFFFFFu - 36u));
  m_file.seekp(4);
  put_le(m_file, data + 36u, 4);
  m_file.seekp(40);
  put_le(m_file, data, 4);
  m_file.close();
}

} // namespace mpt::audio
