#include "mpt/runtime/ax_hle.hpp"

#include "mpt/diagnostics/log.hpp"

#include <algorithm>
#include <cstdlib>

namespace mpt::rt {

namespace {

constexpr int kMaxCommands = 64;
constexpr int kMaxVoices = 256;

// PB fields shared by every layout variant.
constexpr std::uint32_t kPbNext = 0x00;
constexpr std::uint32_t kPbSrcType = 0x08;
constexpr std::uint32_t kPbRunning = 0x10;
constexpr std::uint32_t kPbIsStream = 0x12;
constexpr std::uint32_t kPbMixer = 0x14; // 12 x {volume, delta}: L/R per bus, then S per bus

constexpr std::uint16_t kFmtAdpcm = 0x0000u;
constexpr std::uint16_t kFmtPcm16 = 0x000Au;
constexpr std::uint16_t kFmtPcm8 = 0x0019u;

std::uint32_t hilo(std::uint16_t hi, std::uint16_t lo) noexcept {
  return (static_cast<std::uint32_t>(hi) << 16) | lo;
}

bool plausible_ram(std::uint32_t addr) noexcept {
  const std::uint32_t phys = addr & 0x1FFFFFFFu;
  return (phys != 0u && phys < 0x01800000u) || (phys >= 0x10000000u && phys < 0x14000000u);
}

std::int32_t clamp16(std::int64_t v) noexcept {
  return static_cast<std::int32_t>(std::clamp<std::int64_t>(v, -32768, 32767));
}

bool valid_format(std::uint16_t f) noexcept {
  return f == kFmtAdpcm || f == kFmtPcm16 || f == kFmtPcm8;
}

} // namespace

std::int16_t ax_decode_adpcm_nibble(int nibble, int scale, std::int16_t coef1, std::int16_t coef2,
                                    std::int16_t& yn1, std::int16_t& yn2) noexcept {
  const int signed_nibble = nibble >= 8 ? nibble - 16 : nibble;
  const std::int64_t acc = (static_cast<std::int64_t>(signed_nibble) << scale << 11) +
                           static_cast<std::int64_t>(coef1) * yn1 +
                           static_cast<std::int64_t>(coef2) * yn2;
  const auto out = static_cast<std::int16_t>(clamp16((acc + 1024) >> 11));
  yn2 = yn1;
  yn1 = out;
  return out;
}

void AxDspHle::reset() {
  m_bus = {};
  m_expect_cmdlist_addr = false;
  m_format = -1;
  m_stats = {};
}

void AxDspHle::handle_mail(std::uint32_t mail, mpt::mem::GuestMemory& mem,
                           std::vector<std::uint32_t>& replies) {
  if (m_expect_cmdlist_addr) {
    m_expect_cmdlist_addr = false;
    ++m_stats.command_lists;
    if (!run_command_list(mem, mail)) {
      ++m_stats.unknown_lists;
    }
    // End of frame: SYNC, then YIELD so the CPU-side task manager (single task) answers
    // MAIL_CONTINUE and runs the AX resume callback that starts the next frame.
    replies.push_back(kDspSync);
    replies.push_back(kDspYield);
    return;
  }
  if ((mail & 0xFFFF0000u) == kMailCmdList) {
    m_expect_cmdlist_addr = true;
    return;
  }
  if (mail == kMailResume) {
    replies.push_back(kDspResume);
  }
  // MAIL_NEW_UCODE / MAIL_RESET / MAIL_CONTINUE: nothing to answer for the HLE task.
}

AxDspHle::OpInfo AxDspHle::decode(int format, std::uint16_t id) noexcept {
  if (format == kFormatOld) {
    switch (id) {
    case 0x00: return {Op::Setup, 2, 0};
    case 0x01: case 0x02: case 0x03: return {Op::Skip, 2, 0};
    case 0x04: return {Op::PbAddr, 2, 0};
    case 0x05: return {Op::Process, 0, 0};
    case 0x06: case 0x07: case 0x08: return {Op::MixAux, 5, id - 0x06 + 1};
    case 0x09: case 0x0A: return {Op::Skip, 13, 0};
    case 0x0B: return {Op::Skip, 4, 0};
    case 0x0C: case 0x0D: return {Op::Output, 4, 0};
    case 0x0E: return {Op::Skip, 8, 0};
    case 0x0F: return {Op::End, 0, 0};
    default: return {Op::Invalid, 0, 0};
    }
  }
  switch (id) {
  case 0x00: return {Op::Setup, 2, 0};
  case 0x01: case 0x02: case 0x03: return {Op::Skip, 2, 0};
  case 0x04: return {Op::ProcessWithAddr, 2, 0};
  case 0x05: case 0x06: case 0x07: return {Op::MixAux, 5, id - 0x05 + 1};
  case 0x08: case 0x09: return {Op::Skip, 13, 0};
  case 0x0A: return {Op::Skip, 4, 0};
  case 0x0B: case 0x0C: return {Op::Output, format == kFormatNew ? 5 : 4, 0};
  case 0x0D: return {Op::Skip, 8, 0};
  case 0x0E: return {Op::End, 0, 0};
  default: return {Op::Invalid, 0, 0};
  }
}

bool AxDspHle::parse(mpt::mem::GuestMemory& mem, std::uint32_t va, int format,
                     std::vector<Command>& out) const {
  out.clear();
  std::uint32_t p = va;
  for (int n = 0; n < kMaxCommands; ++n) {
    Command c;
    c.id = mem.read_u16(p);
    p += 2u;
    const OpInfo info = decode(format, c.id);
    if (info.op == Op::Invalid) {
      return false;
    }
    for (int k = 0; k < info.words; ++k) {
      c.args[static_cast<std::size_t>(k)] = mem.read_u16(p);
      p += 2u;
    }
    // Address arguments must point into RAM for the dialect guess to be accepted.
    switch (info.op) {
    case Op::Setup:
    case Op::PbAddr:
    case Op::ProcessWithAddr:
      if (!plausible_ram(hilo(c.args[0], c.args[1]))) {
        return false;
      }
      break;
    case Op::MixAux:
      if (!plausible_ram(hilo(c.args[1], c.args[2])) || !plausible_ram(hilo(c.args[3], c.args[4]))) {
        return false;
      }
      break;
    case Op::Output: {
      const std::size_t a = info.words == 5 ? 1u : 0u;
      if (!plausible_ram(hilo(c.args[a], c.args[a + 1])) ||
          !plausible_ram(hilo(c.args[a + 2], c.args[a + 3]))) {
        return false;
      }
      break;
    }
    default:
      break;
    }
    out.push_back(c);
    if (info.op == Op::End) {
      return true;
    }
  }
  return false;
}

bool AxDspHle::run_command_list(mpt::mem::GuestMemory& mem, std::uint32_t addr) {
  const std::uint32_t va = to_va(addr);
  std::vector<Command> cmds;
  int format = -1;
  if (m_format >= 0 && parse(mem, va, m_format, cmds)) {
    format = m_format;
  } else {
    for (const int f : {kFormatNew, kFormatNewNoVolume, kFormatOld}) {
      if (parse(mem, va, f, cmds)) {
        format = f;
        break;
      }
    }
  }
  if (format < 0) {
    MPT_LOG_FIRST(mpt::diag::LogCategory::Audio, mpt::diag::LogLevel::Warn, "ax_unknown_list", va,
                  "AX: unrecognized command list at 0x{:08X} (words {:04X} {:04X} {:04X} {:04X} {:04X} {:04X})", va,
                  mem.read_u16(va), mem.read_u16(va + 2u), mem.read_u16(va + 4u), mem.read_u16(va + 6u),
                  mem.read_u16(va + 8u), mem.read_u16(va + 10u));
    return false;
  }
  if (format != m_format) {
    MPT_LOG_INFO(mpt::diag::LogCategory::Audio, "AX: command-list dialect {} ({} commands at 0x{:08X})", format,
                 cmds.size(), va);
    m_format = format;
    m_stats.format = format;
  }
  execute(mem, format, cmds);
  return true;
}

void AxDspHle::execute(mpt::mem::GuestMemory& mem, int format, const std::vector<Command>& cmds) {
  std::uint32_t pb_addr = 0;
  for (const Command& c : cmds) {
    const OpInfo info = decode(format, c.id);
    switch (info.op) {
    case Op::Setup:
      clear_buses();
      break;
    case Op::PbAddr:
      pb_addr = hilo(c.args[0], c.args[1]);
      break;
    case Op::Process:
      mix_pb_list(mem, pb_addr);
      break;
    case Op::ProcessWithAddr:
      mix_pb_list(mem, hilo(c.args[0], c.args[1]));
      break;
    case Op::MixAux:
      mix_aux(mem, info.aux, c.args[0], hilo(c.args[1], c.args[2]), hilo(c.args[3], c.args[4]));
      break;
    case Op::Output:
      if (info.words == 5) {
        output(mem, c.args[0], hilo(c.args[1], c.args[2]), hilo(c.args[3], c.args[4]));
      } else {
        output(mem, 0x8000u, hilo(c.args[0], c.args[1]), hilo(c.args[2], c.args[3]));
      }
      break;
    default:
      break;
    }
  }
}

void AxDspHle::clear_buses() {
  for (auto& bus : m_bus) {
    for (auto& ch : bus) {
      ch.fill(0);
    }
  }
}

void AxDspHle::mix_pb_list(mpt::mem::GuestMemory& mem, std::uint32_t pb_addr) {
  // Two PB variants exist: with a 10-byte "updates" block before the volume envelope, and
  // without it (every later field 10 bytes earlier). Pick the one whose sample format is valid.
  PbLayout with_updates{};
  PbLayout without_updates{0x6A, 0x6E, 0x7E, 0xA6, 0xB4};
  std::uint32_t walked = 0;
  for (int n = 0; n < kMaxVoices && plausible_ram(pb_addr); ++n) {
    const std::uint32_t va = to_va(pb_addr);
    ++walked;
    if (mem.read_u16(va + kPbRunning) == 1u) {
      const std::uint16_t f1 = mem.read_u16(va + with_updates.audio_addr + 2u);
      const std::uint16_t f2 = mem.read_u16(va + without_updates.audio_addr + 2u);
      if (valid_format(f1)) {
        mix_voice(mem, va, with_updates);
      } else if (valid_format(f2)) {
        mix_voice(mem, va, without_updates);
      }
    }
    pb_addr = hilo(mem.read_u16(va + kPbNext), mem.read_u16(va + kPbNext + 2u));
  }
  m_stats.pbs_walked += walked;
  m_stats.max_pb_list = std::max(m_stats.max_pb_list, walked);
}

void AxDspHle::mix_voice(mpt::mem::GuestMemory& mem, std::uint32_t pb, const PbLayout& lay) {
  ++m_stats.voices_mixed;
  const std::uint32_t aa = pb + lay.audio_addr;
  const bool looping = mem.read_u16(aa + 0u) != 0u;
  const std::uint16_t format = mem.read_u16(aa + 2u);
  const std::uint32_t loop_addr = hilo(mem.read_u16(aa + 4u), mem.read_u16(aa + 6u));
  const std::uint32_t end_addr = hilo(mem.read_u16(aa + 8u), mem.read_u16(aa + 10u));
  std::uint32_t cur = hilo(mem.read_u16(aa + 12u), mem.read_u16(aa + 14u));
  const bool is_stream = mem.read_u16(pb + kPbIsStream) != 0u;

  std::array<std::int16_t, 16> coefs{};
  for (std::size_t i = 0; i < coefs.size(); ++i) {
    coefs[i] = static_cast<std::int16_t>(mem.read_u16(pb + lay.adpcm + static_cast<std::uint32_t>(i) * 2u));
  }
  std::uint16_t pred_scale = mem.read_u16(pb + lay.adpcm + 0x22u);
  auto yn1 = static_cast<std::int16_t>(mem.read_u16(pb + lay.adpcm + 0x24u));
  auto yn2 = static_cast<std::int16_t>(mem.read_u16(pb + lay.adpcm + 0x26u));

  const std::uint32_t ratio = hilo(mem.read_u16(pb + lay.src), mem.read_u16(pb + lay.src + 2u));
  std::uint32_t frac = mem.read_u16(pb + lay.src + 4u);
  std::array<std::int16_t, 4> hist{};
  for (std::size_t i = 0; i < hist.size(); ++i) {
    hist[i] = static_cast<std::int16_t>(mem.read_u16(pb + lay.src + 6u + static_cast<std::uint32_t>(i) * 2u));
  }
  const bool resample = mem.read_u16(pb + kPbSrcType) != 2u; // 2 = no rate conversion

  std::uint16_t vol = mem.read_u16(pb + lay.vol_env);
  const auto vol_delta = static_cast<std::int16_t>(mem.read_u16(pb + lay.vol_env + 2u));

  bool running = true;
  auto fetch = [&]() -> std::int16_t {
    if (!running) {
      return 0;
    }
    std::int16_t s = 0;
    if (format == kFmtAdpcm) {
      if ((cur & 0xFu) == 0u) { // frame header occupies the first two nibbles
        pred_scale = mem.read_u8(to_va(cur >> 1));
        cur += 2u;
      }
      const std::uint8_t byte = mem.read_u8(to_va(cur >> 1));
      const int nib = (cur & 1u) != 0u ? (byte & 0xF) : (byte >> 4);
      const std::size_t ci = static_cast<std::size_t>((pred_scale >> 4) & 7u) * 2u;
      s = ax_decode_adpcm_nibble(nib, pred_scale & 0xF, coefs[ci], coefs[ci + 1], yn1, yn2);
    } else if (format == kFmtPcm16) {
      s = static_cast<std::int16_t>(mem.read_u16(to_va(cur * 2u)));
    } else {
      s = static_cast<std::int16_t>(static_cast<std::int8_t>(mem.read_u8(to_va(cur))) * 256);
    }
    if (cur == end_addr) {
      if (looping) {
        cur = loop_addr;
        if (format == kFmtAdpcm && !is_stream) {
          pred_scale = mem.read_u16(pb + lay.adpcm_loop);
          yn1 = static_cast<std::int16_t>(mem.read_u16(pb + lay.adpcm_loop + 2u));
          yn2 = static_cast<std::int16_t>(mem.read_u16(pb + lay.adpcm_loop + 4u));
        }
      } else {
        running = false;
      }
    } else {
      ++cur;
    }
    return s;
  };

  std::array<std::int32_t, kFrameSamples> samples{};
  for (std::uint32_t i = 0; i < kFrameSamples; ++i) {
    std::int32_t s = 0;
    if (resample) {
      // Linear interpolation between the two newest history samples, then advance by `ratio`
      // (16.16 source samples per output sample).
      s = hist[2] + static_cast<std::int32_t>((static_cast<std::int64_t>(hist[3] - hist[2]) * frac) >> 16);
      frac += ratio;
      for (; frac >= 0x10000u; frac -= 0x10000u) {
        hist = {hist[1], hist[2], hist[3], fetch()};
      }
    } else {
      hist = {hist[1], hist[2], hist[3], fetch()};
      s = hist[3];
    }
    samples[i] = static_cast<std::int32_t>((static_cast<std::int64_t>(s) * vol) >> 15);
    vol = static_cast<std::uint16_t>(std::clamp<int>(vol + vol_delta, 0, 0xFFFF));
  }

  // Bus sends: volumes are 1.15 fixed point; L/R pairs first (main, A, B, C), then surround.
  for (std::size_t bus = 0; bus < 4u; ++bus) {
    const auto vl = mem.read_u16(pb + kPbMixer + static_cast<std::uint32_t>(bus) * 8u);
    const auto vr = mem.read_u16(pb + kPbMixer + static_cast<std::uint32_t>(bus) * 8u + 4u);
    const auto vs = mem.read_u16(pb + kPbMixer + 0x20u + static_cast<std::uint32_t>(bus) * 4u);
    if (vl == 0u && vr == 0u && vs == 0u) {
      continue;
    }
    for (std::uint32_t i = 0; i < kFrameSamples; ++i) {
      m_bus[bus][0][i] += (samples[i] * vl) >> 15;
      m_bus[bus][1][i] += (samples[i] * vr) >> 15;
      m_bus[bus][2][i] += (samples[i] * vs) >> 15;
    }
  }

  // Write back the DSP-owned state.
  mem.write_u16(aa + 12u, static_cast<std::uint16_t>(cur >> 16));
  mem.write_u16(aa + 14u, static_cast<std::uint16_t>(cur));
  mem.write_u16(pb + lay.adpcm + 0x22u, pred_scale);
  mem.write_u16(pb + lay.adpcm + 0x24u, static_cast<std::uint16_t>(yn1));
  mem.write_u16(pb + lay.adpcm + 0x26u, static_cast<std::uint16_t>(yn2));
  mem.write_u16(pb + lay.src + 4u, static_cast<std::uint16_t>(frac));
  for (std::size_t i = 0; i < hist.size(); ++i) {
    mem.write_u16(pb + lay.src + 6u + static_cast<std::uint32_t>(i) * 2u, static_cast<std::uint16_t>(hist[i]));
  }
  mem.write_u16(pb + lay.vol_env, vol);
  if (!running) {
    mem.write_u16(pb + kPbRunning, 0u);
  }
}

void AxDspHle::mix_aux(mpt::mem::GuestMemory& mem, int aux, std::uint16_t volume, std::uint32_t up,
                       std::uint32_t down) {
  if (aux < 1 || aux > 3) {
    return;
  }
  // Upload this frame's aux bus (L, R, S as s32) for the CPU effect callback, then mix the
  // processed block it returned into the main bus.
  auto& bus = m_bus[static_cast<std::size_t>(aux)];
  const std::uint32_t up_va = to_va(up);
  const std::uint32_t down_va = to_va(down);
  for (std::size_t ch = 0; ch < 3u; ++ch) {
    for (std::uint32_t i = 0; i < kFrameSamples; ++i) {
      const std::uint32_t off = (static_cast<std::uint32_t>(ch) * kFrameSamples + i) * 4u;
      mem.write_u32(up_va + off, static_cast<std::uint32_t>(bus[ch][i]));
      const auto ret = static_cast<std::int32_t>(mem.read_u32(down_va + off));
      m_bus[0][ch][i] += static_cast<std::int32_t>((static_cast<std::int64_t>(ret) * volume) >> 15);
    }
    bus[ch].fill(0);
  }
}

void AxDspHle::output(mpt::mem::GuestMemory& mem, std::uint16_t volume, std::uint32_t surround,
                      std::uint32_t lr) {
  const std::uint32_t s_va = to_va(surround);
  const std::uint32_t lr_va = to_va(lr);
  for (std::uint32_t i = 0; i < kFrameSamples; ++i) {
    mem.write_u32(s_va + i * 4u, static_cast<std::uint32_t>(m_bus[0][2][i]));
    const std::int32_t l = clamp16((static_cast<std::int64_t>(m_bus[0][0][i]) * volume) >> 15);
    const std::int32_t r = clamp16((static_cast<std::int64_t>(m_bus[0][1][i]) * volume) >> 15);
    // Interleaved big-endian stereo in the order AudioOutput::push_pcm_be16 consumes (L, R).
    mem.write_u16(lr_va + i * 4u, static_cast<std::uint16_t>(l));
    mem.write_u16(lr_va + i * 4u + 2u, static_cast<std::uint16_t>(r));
    m_stats.peak = std::max({m_stats.peak, std::abs(l), std::abs(r)});
  }
  ++m_stats.frames_output;
  clear_buses();
}

} // namespace mpt::rt
