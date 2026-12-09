#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

namespace mpt::audio {

// Records AI DMA output to a 16-bit stereo PCM WAV file (--dump-audio). Blocks arrive as the
// console plays them: big-endian, right sample first; the file holds little-endian, left first.
class WavWriter {
public:
  WavWriter() = default;
  ~WavWriter();

  WavWriter(const WavWriter&) = delete;
  WavWriter& operator=(const WavWriter&) = delete;

  bool open(const std::filesystem::path& path, std::uint32_t sample_rate);
  void write_ai_block(const std::uint8_t* be16_rl, std::size_t byte_count);
  // Patches the RIFF/data sizes and closes the file.
  void close();

  bool is_open() const noexcept { return m_file.is_open(); }
  std::uint64_t frames_written() const noexcept { return m_data_bytes / 4u; }

private:
  std::ofstream m_file;
  std::vector<std::uint8_t> m_scratch;
  std::uint64_t m_data_bytes = 0;
};

} // namespace mpt::audio
