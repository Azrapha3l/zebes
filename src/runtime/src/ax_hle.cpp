#include "mpt/runtime/ax_hle.hpp"

#include "mpt/diagnostics/log.hpp"

#include <algorithm>
#include <cstdlib>

namespace mpt::rt {

namespace {

constexpr int kMaxCommands = 256;
constexpr int kMaxVoices = 256;

// PB fields shared by every layout variant.
constexpr std::uint32_t kPbNext = 0x00;
constexpr std::uint32_t kPbSrcType = 0x08;
constexpr std::uint32_t kPbRunning = 0x10;
constexpr std::uint32_t kPbMixer = 0x14; // 12 x {volume, delta}: L/R per bus, then S per bus

// GameCube PB fields.
constexpr std::uint32_t kGcPbMixer = 0x12;   // 9 x {volume, delta}
constexpr std::uint32_t kGcPbUpdates = 0x44; // num_updates[5], data_hi, data_lo
constexpr std::uint32_t kGcPbWords = 0xC0 / 2u; // update offsets are PB word indices
// Mixer pair index for each (bus, channel): main L/R, A L/R, B L/R, then B S, main S, A S.
constexpr std::array<std::array<std::uint32_t, 3>, 3> kGcMixerSlot{{{0u, 1u, 7u}, {2u, 3u, 8u}, {4u, 5u, 6u}}};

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
  m_gc = {};
  m_gc_compressor_pos = 0;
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
    // End of frame: the Wii microcodes send SYNC, then YIELD so the CPU-side task manager (single
    // task) answers MAIL_CONTINUE and runs the AX resume callback that starts the next frame. The
    // GameCube microcode only yields.
    if (m_format != kFormatGc) {
      replies.push_back(kDspSync);
    }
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
  if (format == kFormatGc) {
    switch (id) {
    case 0x00: return {Op::Setup, 2, 0};
    case 0x01: return {Op::GcDownloadMix, 5, 0};
    case 0x02: return {Op::PbAddr, 2, 0};
    case 0x03: return {Op::Process, 0, 0};
    case 0x04: case 0x05: return {Op::GcMixAux, 4, id - 0x04 + 1};
    case 0x06: return {Op::GcUploadLrs, 2, 0};
    case 0x07: return {Op::GcSetLr, 2, 0};
    case 0x08: return {Op::Skip, 10, 0};
    case 0x09: return {Op::GcMixAuxNoWrite, 2, 2};
    case 0x0A: case 0x0B: case 0x0C: return {Op::Skip, 0, 0};
    case 0x0D: return {Op::GcMore, 3, 0};
    case 0x0E: return {Op::GcOutput, 4, 0};
    case 0x0F: return {Op::End, 0, 0};
    case 0x10: return {Op::GcMixAuxBLr, 4, 0};
    case 0x11: return {Op::GcSetOppositeLr, 2, 0};
    case 0x12: return {Op::GcCompressor, 4, 0};
    case 0x13: return {Op::GcSendAuxAndMix, 12, 0};
    default: return {Op::Invalid, 0, 0};
    }
  }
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
    case Op::PbAddr:
      // The GameCube microcode accepts an empty voice list.
      if (format == kFormatGc && hilo(c.args[0], c.args[1]) == 0u) {
        break;
      }
      [[fallthrough]];
    case Op::Setup:
    case Op::ProcessWithAddr:
    case Op::GcDownloadMix:
    case Op::GcUploadLrs:
    case Op::GcSetLr:
    case Op::GcMixAuxNoWrite:
    case Op::GcMore:
    case Op::GcSetOppositeLr:
      if (!plausible_ram(hilo(c.args[0], c.args[1]))) {
        return false;
      }
      break;
    case Op::GcMixAux: // the upload address may be 0 (no upload)
      if ((hilo(c.args[0], c.args[1]) != 0u && !plausible_ram(hilo(c.args[0], c.args[1]))) ||
          !plausible_ram(hilo(c.args[2], c.args[3]))) {
        return false;
      }
      break;
    case Op::GcOutput:
    case Op::GcMixAuxBLr:
      if (!plausible_ram(hilo(c.args[0], c.args[1])) || !plausible_ram(hilo(c.args[2], c.args[3]))) {
        return false;
      }
      break;
    case Op::GcCompressor:
      if (!plausible_ram(hilo(c.args[2], c.args[3]))) {
        return false;
      }
      break;
    case Op::GcSendAuxAndMix:
      for (std::size_t a = 0; a < 12u; a += 2u) {
        if (!plausible_ram(hilo(c.args[a], c.args[a + 1u]))) {
          return false;
        }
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
    if (info.op == Op::GcMore) { // the list continues at another address
      p = to_va(hilo(c.args[0], c.args[1]));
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
    for (const int f : {kFormatNew, kFormatNewNoVolume, kFormatOld, kFormatGc}) {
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
  if (format == kFormatGc) {
    execute_gc(mem, cmds);
    return;
  }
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
  std::array<std::int32_t, kFrameSamples> samples{};
  render_voice(mem, pb, lay, kFrameSamples, samples.data());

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
}

bool AxDspHle::render_voice(mpt::mem::GuestMemory& mem, std::uint32_t pb, const PbLayout& lay, std::uint32_t count,
                            std::int32_t* out) {
  const std::uint32_t aa = pb + lay.audio_addr;
  const bool looping = mem.read_u16(aa + 0u) != 0u;
  const std::uint16_t format = mem.read_u16(aa + 2u);
  const std::uint32_t loop_addr = hilo(mem.read_u16(aa + 4u), mem.read_u16(aa + 6u));
  const std::uint32_t end_addr = hilo(mem.read_u16(aa + 8u), mem.read_u16(aa + 10u));
  std::uint32_t cur = hilo(mem.read_u16(aa + 12u), mem.read_u16(aa + 14u));
  const bool is_stream = mem.read_u16(pb + lay.is_stream) != 0u;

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

  for (std::uint32_t i = 0; i < count; ++i) {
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
    out[i] = static_cast<std::int32_t>((static_cast<std::int64_t>(s) * vol) >> 15);
    vol = static_cast<std::uint16_t>(std::clamp<int>(vol + vol_delta, 0, 0xFFFF));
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
    mem.write_u16(pb + lay.running, 0u);
  }
  return running;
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
    // Interleaved big-endian stereo in the AI DMA order: right, then left.
    mem.write_u16(lr_va + i * 4u, static_cast<std::uint16_t>(r));
    mem.write_u16(lr_va + i * 4u + 2u, static_cast<std::uint16_t>(l));
    m_stats.peak = std::max({m_stats.peak, std::abs(l), std::abs(r)});
  }
  ++m_stats.frames_output;
  clear_buses();
}

// ---- GameCube dialect -----------------------------------------------------------------------

void AxDspHle::execute_gc(mpt::mem::GuestMemory& mem, const std::vector<Command>& cmds) {
  std::uint32_t pb_addr = 0;
  for (const Command& c : cmds) {
    const OpInfo info = decode(kFormatGc, c.id);
    const std::uint32_t a0 = hilo(c.args[0], c.args[1]);
    const std::uint32_t a1 = hilo(c.args[2], c.args[3]);
    switch (info.op) {
    case Op::Setup: {
      // Nine {value_hi, value_lo, delta} triples (main L/R/S, A L/R/S, B L/R/S) seed the buses
      // with a ramp; a zero value clears the bus.
      const std::uint32_t va = to_va(a0);
      for (std::uint32_t b = 0; b < 9u; ++b) {
        const auto value = static_cast<std::int32_t>(
            hilo(mem.read_u16(va + b * 6u), mem.read_u16(va + b * 6u + 2u)));
        const auto delta = static_cast<std::int16_t>(mem.read_u16(va + b * 6u + 4u));
        auto& bus = m_gc[b / 3u][b % 3u];
        for (std::uint32_t i = 0; i < kGcFrameSamples; ++i) {
          bus[i] = value == 0 ? 0 : value + static_cast<std::int32_t>(i) * delta;
        }
      }
      break;
    }
    case Op::GcDownloadMix: {
      // One L/R/S block from the CPU, mixed into main, A and B with their own volumes.
      const std::uint32_t va = to_va(a0);
      const std::uint16_t vols[3] = {c.args[2], c.args[3], c.args[4]};
      for (std::size_t bus = 0; bus < 3u; ++bus) {
        for (std::size_t ch = 0; ch < 3u; ++ch) {
          gc_read_add(mem, va + static_cast<std::uint32_t>(ch) * kGcFrameSamples * 4u, m_gc[bus][ch].data(), 1,
                      vols[bus]);
        }
      }
      break;
    }
    case Op::PbAddr:
      pb_addr = a0;
      break;
    case Op::Process:
      gc_mix_pb_list(mem, pb_addr);
      break;
    case Op::GcMixAux: {
      // Hand the aux bus to the CPU effect (if an upload address is given), then add the
      // processed L/R/S block it returned to the main bus.
      auto& aux = m_gc[static_cast<std::size_t>(info.aux)];
      if (a0 != 0u) {
        for (std::size_t ch = 0; ch < 3u; ++ch) {
          gc_write(mem, to_va(a0) + static_cast<std::uint32_t>(ch) * kGcFrameSamples * 4u, aux[ch].data());
        }
      }
      for (std::size_t ch = 0; ch < 3u; ++ch) {
        gc_read_add(mem, to_va(a1) + static_cast<std::uint32_t>(ch) * kGcFrameSamples * 4u, m_gc[0][ch].data());
      }
      break;
    }
    case Op::GcMixAuxNoWrite:
      for (std::size_t ch = 0; ch < 3u; ++ch) {
        gc_read_add(mem, to_va(a0) + static_cast<std::uint32_t>(ch) * kGcFrameSamples * 4u, m_gc[0][ch].data());
      }
      break;
    case Op::GcUploadLrs:
      for (std::size_t ch = 0; ch < 3u; ++ch) {
        gc_write(mem, to_va(a0) + static_cast<std::uint32_t>(ch) * kGcFrameSamples * 4u, m_gc[0][ch].data());
      }
      break;
    case Op::GcSetLr:
    case Op::GcSetOppositeLr: {
      // A mono block replaces main L/R (the "opposite" form inverts left), surround cleared.
      const std::uint32_t va = to_va(a0);
      const std::int32_t left_sign = info.op == Op::GcSetOppositeLr ? -1 : 1;
      for (std::uint32_t i = 0; i < kGcFrameSamples; ++i) {
        const auto v = static_cast<std::int32_t>(mem.read_u32(va + i * 4u));
        m_gc[0][0][i] = left_sign * v;
        m_gc[0][1][i] = v;
        m_gc[0][2][i] = 0;
      }
      break;
    }
    case Op::GcMixAuxBLr: {
      // Aux B L/R go up; the returned L/R replace aux B and are added to main left / subtracted
      // from main right (the matrix-surround encoding).
      gc_write(mem, to_va(a0), m_gc[2][0].data());
      gc_write(mem, to_va(a0) + kGcFrameSamples * 4u, m_gc[2][1].data());
      const std::uint32_t dl = to_va(a1);
      for (std::uint32_t i = 0; i < kGcFrameSamples; ++i) {
        const auto l = static_cast<std::int32_t>(mem.read_u32(dl + i * 4u));
        const auto r = static_cast<std::int32_t>(mem.read_u32(dl + (kGcFrameSamples + i) * 4u));
        m_gc[2][0][i] = l;
        m_gc[2][1][i] = r;
        m_gc[0][0][i] += l;
        m_gc[0][1][i] -= r;
      }
      break;
    }
    case Op::GcSendAuxAndMix: {
      const std::uint32_t up_a = to_va(a0);
      for (std::size_t ch = 0; ch < 3u; ++ch) {
        gc_write(mem, up_a + static_cast<std::uint32_t>(ch) * kGcFrameSamples * 4u, m_gc[1][ch].data());
      }
      gc_write(mem, to_va(a1), m_gc[2][2].data());
      gc_read_add(mem, to_va(hilo(c.args[4], c.args[5])), m_gc[0][0].data());
      gc_read_add(mem, to_va(hilo(c.args[6], c.args[7])), m_gc[0][1].data());
      gc_read_add(mem, to_va(hilo(c.args[8], c.args[9])), m_gc[2][0].data());
      gc_read_add(mem, to_va(hilo(c.args[10], c.args[11])), m_gc[2][1].data());
      break;
    }
    case Op::GcCompressor:
      gc_compressor(mem, c.args[0], c.args[1], a1);
      break;
    case Op::GcOutput:
      gc_output(mem, a0, a1);
      break;
    default: // Skip, GcMore (already followed by the parser), End
      break;
    }
  }
}

void AxDspHle::gc_read_add(mpt::mem::GuestMemory& mem, std::uint32_t va, std::int32_t* dst, std::int32_t sign,
                           std::uint16_t volume) {
  for (std::uint32_t i = 0; i < kGcFrameSamples; ++i) {
    std::int64_t v = static_cast<std::int32_t>(mem.read_u32(va + i * 4u));
    if (volume != 0x8000u) {
      v = (v * volume) >> 15;
    }
    dst[i] += sign * static_cast<std::int32_t>(v);
  }
}

void AxDspHle::gc_write(mpt::mem::GuestMemory& mem, std::uint32_t va, const std::int32_t* src) {
  for (std::uint32_t i = 0; i < kGcFrameSamples; ++i) {
    mem.write_u32(va + i * 4u, static_cast<std::uint32_t>(src[i]));
  }
}

void AxDspHle::gc_mix_pb_list(mpt::mem::GuestMemory& mem, std::uint32_t pb_addr) {
  std::uint32_t walked = 0;
  for (int n = 0; n < kMaxVoices && plausible_ram(pb_addr); ++n) {
    const std::uint32_t pb = to_va(pb_addr);
    ++walked;
    // Per-millisecond parameter updates: {word offset, value} pairs, num_updates[ms] of them.
    const std::uint32_t upd = hilo(mem.read_u16(pb + kGcPbUpdates + 10u), mem.read_u16(pb + kGcPbUpdates + 12u));
    std::uint32_t upd_index = 0;
    bool counted = false;
    for (std::uint32_t ms = 0; ms < 5u; ++ms) {
      const std::uint16_t n_upd = mem.read_u16(pb + kGcPbUpdates + ms * 2u);
      if (n_upd != 0u && plausible_ram(upd) && upd_index + n_upd <= 32u) {
        for (std::uint32_t k = 0; k < n_upd; ++k, ++upd_index) {
          const std::uint16_t off = mem.read_u16(to_va(upd) + upd_index * 4u);
          const std::uint16_t val = mem.read_u16(to_va(upd) + upd_index * 4u + 2u);
          if (off < kGcPbWords) {
            mem.write_u16(pb + off * 2u, val);
          }
        }
      }
      if (mem.read_u16(pb + kGcPbLayout.running) != 1u ||
          !valid_format(mem.read_u16(pb + kGcPbLayout.audio_addr + 2u))) {
        continue;
      }
      if (!counted) {
        ++m_stats.voices_mixed;
        counted = true;
      }
      std::array<std::int32_t, kGcSubframeSamples> samples{};
      render_voice(mem, pb, kGcPbLayout, kGcSubframeSamples, samples.data());
      const std::uint32_t base = ms * kGcSubframeSamples;
      for (std::size_t bus = 0; bus < 3u; ++bus) {
        for (std::size_t ch = 0; ch < 3u; ++ch) {
          const std::uint32_t slot = pb + kGcPbMixer + kGcMixerSlot[bus][ch] * 4u;
          auto vol = static_cast<std::int32_t>(mem.read_u16(slot));
          const auto delta = static_cast<std::int16_t>(mem.read_u16(slot + 2u));
          if (vol == 0 && delta == 0) {
            continue;
          }
          auto& dst = m_gc[bus][ch];
          for (std::uint32_t i = 0; i < kGcSubframeSamples; ++i) {
            dst[base + i] += static_cast<std::int32_t>((static_cast<std::int64_t>(samples[i]) * vol) >> 15);
            vol = std::clamp(vol + delta, 0, 0xFFFF);
          }
          if (delta != 0) {
            mem.write_u16(slot, static_cast<std::uint16_t>(vol));
          }
        }
      }
    }
    pb_addr = hilo(mem.read_u16(pb + kPbNext), mem.read_u16(pb + kPbNext + 2u));
  }
  m_stats.pbs_walked += walked;
  m_stats.max_pb_list = std::max(m_stats.max_pb_list, walked);
}

void AxDspHle::gc_compressor(mpt::mem::GuestMemory& mem, std::uint16_t threshold, std::uint16_t release_frames,
                             std::uint32_t table) {
  // A gain ramp from the CPU's table: one attack ramp when the frame peaks above the threshold,
  // then `release_frames` release ramps (stored after the 11 attack ramps).
  constexpr std::uint32_t kAttackRamps = 11;
  bool over = false;
  for (std::uint32_t i = 0; i < kGcFrameSamples && !over; ++i) {
    over = std::abs(m_gc[0][0][i]) > threshold || std::abs(m_gc[0][1][i]) > threshold;
  }
  std::uint32_t ramp = 0;
  if (over) {
    ramp = m_gc_compressor_pos;
    m_gc_compressor_pos = release_frames;
  } else if (m_gc_compressor_pos != 0u) {
    --m_gc_compressor_pos;
    ramp = kAttackRamps + m_gc_compressor_pos;
  } else {
    return;
  }
  const std::uint32_t va = to_va(table) + ramp * kGcFrameSamples * 2u;
  for (std::uint32_t i = 0; i < kGcFrameSamples; ++i) {
    const std::int64_t gain = mem.read_u16(va + i * 2u);
    m_gc[0][0][i] = static_cast<std::int32_t>((m_gc[0][0][i] * gain) >> 15);
    m_gc[0][1][i] = static_cast<std::int32_t>((m_gc[0][1][i] * gain) >> 15);
  }
}

void AxDspHle::gc_output(mpt::mem::GuestMemory& mem, std::uint32_t surround, std::uint32_t lr) {
  gc_write(mem, to_va(surround), m_gc[0][2].data());
  const std::uint32_t lr_va = to_va(lr);
  for (std::uint32_t i = 0; i < kGcFrameSamples; ++i) {
    const std::int32_t l = clamp16(m_gc[0][0][i]);
    const std::int32_t r = clamp16(m_gc[0][1][i]);
    // AI DMA order: right, then left.
    mem.write_u16(lr_va + i * 4u, static_cast<std::uint16_t>(r));
    mem.write_u16(lr_va + i * 4u + 2u, static_cast<std::uint16_t>(l));
    m_stats.peak = std::max({m_stats.peak, std::abs(l), std::abs(r)});
  }
  ++m_stats.frames_output;
}

} // namespace mpt::rt
