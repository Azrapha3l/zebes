#pragma once

#include "mpt/memory/guest_memory.hpp"

#include <array>
#include <cstdint>
#include <vector>

namespace mpt::rt {

// High-level emulation of the AX DSP microcode (Wii dialects, and the GameCube-style dialect with
// 5 ms frames that Metroid Prime 1 uses): the CPU-side AX library sends a command list
// (mail 0xBABExxxx followed by its address) once per 3 ms audio frame; the DSP walks the voice
// parameter blocks (PBs), mixes them into its main/aux buses, writes the stereo output buffer that
// the next AI DMA plays and answers DSP_SYNC + DSP_YIELD. Implemented from the mailbox/command-list interface
// only (command ids, argument words, PB field offsets).
struct AxHleStats {
  std::uint64_t command_lists = 0;
  std::uint64_t frames_output = 0;
  std::uint64_t voices_mixed = 0;
  std::uint64_t pbs_walked = 0;   // parameter blocks visited in PROCESS lists
  std::uint32_t max_pb_list = 0;  // longest PB list seen in one frame
  std::uint64_t unknown_lists = 0;
  std::int32_t peak = 0; // largest |sample| written to an output buffer
  int format = -1;       // detected command-list dialect (CmdFormat), -1 = none yet
};

class AxDspHle {
public:
  static constexpr std::uint32_t kFrameSamples = 96;    // 3 ms at 32 kHz (Wii dialects)
  static constexpr std::uint32_t kGcFrameSamples = 160; // 5 ms at 32 kHz (GameCube dialect)
  static constexpr std::uint32_t kGcSubframeSamples = 32; // PB updates are applied every 1 ms
  static constexpr std::uint32_t kMailCmdList = 0xBABE0000u;
  static constexpr std::uint32_t kMailResume = 0xCDD10000u;
  static constexpr std::uint32_t kDspResume = 0xDCD10001u;
  static constexpr std::uint32_t kDspYield = 0xDCD10002u;
  static constexpr std::uint32_t kDspSync = 0xDCD10004u;

  // Command-list dialects of the Wii AX microcode family.
  enum CmdFormat : int {
    kFormatNew = 0,         // PROCESS carries the PB address, OUTPUT carries a volume
    kFormatNewNoVolume = 1, // as kFormatNew without the OUTPUT volume word
    kFormatOld = 2,         // separate PB_ADDR command, ids shifted by one
    kFormatGc = 3,          // GameCube AX: 5 ms frames, ids 0x00-0x13, 3 buses (main, A, B)
  };

  // PB layout (byte offsets); defaults: the Wii variant carrying the 10-byte "updates" block.
  struct PbLayout {
    std::uint32_t vol_env = 0x74;
    std::uint32_t audio_addr = 0x78;
    std::uint32_t adpcm = 0x88;
    std::uint32_t src = 0xB0;
    std::uint32_t adpcm_loop = 0xBE;
    std::uint32_t running = 0x10;   // after the 32-bit Wii mixer_control
    std::uint32_t is_stream = 0x12;
  };
  // GameCube PB: 16-bit mixer_control, 9 {volume, delta} mixer pairs from +0x12, per-ms updates.
  static constexpr PbLayout kGcPbLayout{0x64, 0x6E, 0x7E, 0xA6, 0xB4, 0x0E, 0x10};

  void reset();

  // Handles one CPU->DSP mail addressed to the running AX task; DSP->CPU replies (each raising
  // DSPINT) are appended to `replies`.
  void handle_mail(std::uint32_t mail, mpt::mem::GuestMemory& mem, std::vector<std::uint32_t>& replies);

  // Parses and executes one command list at `addr` (physical or virtual). Returns false when no
  // known dialect parses it.
  bool run_command_list(mpt::mem::GuestMemory& mem, std::uint32_t addr);

  const AxHleStats& stats() const noexcept { return m_stats; }

  static std::uint32_t to_va(std::uint32_t addr) noexcept { return (addr & 0x1FFFFFFFu) | 0x80000000u; }

private:
  struct Command {
    std::uint16_t id = 0;
    std::array<std::uint16_t, 13> args{};
  };
  enum class Op {
    Setup, Skip, PbAddr, Process, ProcessWithAddr, MixAux, Output, End, Invalid,
    // GameCube dialect
    GcDownloadMix, GcMixAux, GcUploadLrs, GcSetLr, GcMixAuxNoWrite, GcMore, GcOutput, GcMixAuxBLr,
    GcSetOppositeLr, GcCompressor, GcSendAuxAndMix,
  };
  struct OpInfo {
    Op op;
    int words;
    int aux;
  };
  static OpInfo decode(int format, std::uint16_t id) noexcept;
  bool parse(mpt::mem::GuestMemory& mem, std::uint32_t va, int format, std::vector<Command>& out) const;
  void execute(mpt::mem::GuestMemory& mem, int format, const std::vector<Command>& cmds);

  void clear_buses();
  void mix_pb_list(mpt::mem::GuestMemory& mem, std::uint32_t pb_addr);
  void mix_voice(mpt::mem::GuestMemory& mem, std::uint32_t pb_va, const PbLayout& lay);
  // Decodes, resamples and envelopes `count` samples of one voice into `out`, writing the DSP-owned
  // PB state back. Returns false when the voice stopped (a one-shot reached its end).
  bool render_voice(mpt::mem::GuestMemory& mem, std::uint32_t pb_va, const PbLayout& lay, std::uint32_t count,
                    std::int32_t* out);

  // GameCube dialect.
  void execute_gc(mpt::mem::GuestMemory& mem, const std::vector<Command>& cmds);
  void gc_mix_pb_list(mpt::mem::GuestMemory& mem, std::uint32_t pb_addr);
  void gc_read_add(mpt::mem::GuestMemory& mem, std::uint32_t va, std::int32_t* dst, std::int32_t sign = 1,
                   std::uint16_t volume = 0x8000u);
  void gc_write(mpt::mem::GuestMemory& mem, std::uint32_t va, const std::int32_t* src);
  void gc_output(mpt::mem::GuestMemory& mem, std::uint32_t surround, std::uint32_t lr);
  void gc_compressor(mpt::mem::GuestMemory& mem, std::uint16_t threshold, std::uint16_t release_frames,
                     std::uint32_t table);
  void mix_aux(mpt::mem::GuestMemory& mem, int aux, std::uint16_t volume, std::uint32_t up, std::uint32_t down);
  void output(mpt::mem::GuestMemory& mem, std::uint16_t volume, std::uint32_t surround, std::uint32_t lr);

  using Bus = std::array<std::int32_t, kFrameSamples>;
  // [0] main, [1] aux A, [2] aux B, [3] aux C; each with left, right, surround.
  std::array<std::array<Bus, 3>, 4> m_bus{};
  using GcBus = std::array<std::int32_t, kGcFrameSamples>;
  // [0] main, [1] aux A, [2] aux B; each with left, right, surround.
  std::array<std::array<GcBus, 3>, 3> m_gc{};
  std::uint16_t m_gc_compressor_pos = 0;
  bool m_expect_cmdlist_addr = false;
  int m_format = -1;
  AxHleStats m_stats;
};

// Decodes one 4-bit GameCube/Wii DSP-ADPCM sample. `coef1`/`coef2` are the predictor pair selected
// by the frame header; `yn1`/`yn2` hold the two previous outputs and are updated.
std::int16_t ax_decode_adpcm_nibble(int nibble, int scale, std::int16_t coef1, std::int16_t coef2,
                                    std::int16_t& yn1, std::int16_t& yn2) noexcept;

} // namespace mpt::rt
