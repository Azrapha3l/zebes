#include "mpt/gx/gx_fifo.hpp"
#include "mpt/diagnostics/log.hpp"

#include <cstring>

namespace mpt::gx {
namespace {

std::uint16_t read_be16_buf(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t read_be32_buf(const std::uint8_t* p) noexcept {
  return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

// GX VAT component count + format byte size helper for vertex descriptor stride calculation.
std::uint32_t direct_attr_bytes(std::uint32_t fmt, std::uint32_t cnt_is_multi, std::uint32_t comps_multi) noexcept {
  const std::uint32_t comps = cnt_is_multi ? comps_multi : 1u;
  switch (fmt) {
  case 0: // U8
  case 1: // S8
    return comps * 1u;
  case 2: // U16
  case 3: // S16
    return comps * 2u;
  case 4: // F32
    return comps * 4u;
  default:
    return comps * 4u;
  }
}

std::uint32_t color_bytes(std::uint32_t fmt) noexcept {
  switch (fmt) {
  case 0: // RGB565
  case 1: // RGB8 -> 24-bit? wait: GX 0=RGB565(2B), 1=RGB8(3B), 2=RGBX8(4B), 3=RGBA4(2B), 4=RGBA6(3B), 5=RGBA8(4B)
    return fmt == 0 ? 2u : 3u;
  case 2:
    return 4u;
  case 3:
    return 2u;
  case 4:
    return 3u;
  case 5:
    return 4u;
  default:
    return 4u;
  }
}

} // namespace

GxFifoProcessor::GxFifoProcessor() {
  reset();
}

void GxFifoProcessor::reset() {
  m_buffer.clear();
  m_cp_regs.fill(0u);
  m_bp_regs.fill(0u);
  m_xf_regs.fill(0u);
  m_clear_color = {0.025f, 0.045f, 0.065f, 1.0f};
  m_pending_vertices.clear();
  m_pending_batches.clear();
  m_frame_counter = 0;
  m_stats = GxFifoStats{};
}

std::uint32_t GxFifoProcessor::xf_reg(std::uint16_t addr) const noexcept {
  return (addr < m_xf_regs.size()) ? m_xf_regs[addr] : 0u;
}

void GxFifoProcessor::push_write(std::uint32_t size, std::uint32_t value) {
  if (size == 4u) {
    m_buffer.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFu));
    m_buffer.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFu));
    m_buffer.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    m_buffer.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  } else if (size == 2u) {
    m_buffer.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFu));
    m_buffer.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  } else if (size == 1u) {
    m_buffer.push_back(static_cast<std::uint8_t>(value & 0xFFu));
  } else {
    return;
  }
  m_stats.bytes_received += size;
  try_consume();
}

std::uint32_t GxFifoProcessor::compute_vertex_size(std::uint8_t vat_idx) const noexcept {
  const std::uint8_t vat = vat_idx & 7u;
  const std::uint32_t vcd_lo = m_cp_regs[0x50u + vat];
  const std::uint32_t vcd_hi = m_cp_regs[0x60u + vat];
  const std::uint32_t vat_a = m_cp_regs[0x70u + vat];
  const std::uint32_t vat_b = m_cp_regs[0x80u + vat];
  const std::uint32_t vat_c = m_cp_regs[0x90u + vat];

  auto mode_bytes = [&](std::uint32_t mode, std::uint32_t direct_bytes) -> std::uint32_t {
    if (mode == 0u) return 0u;
    if (mode == 1u) return direct_bytes;
    if (mode == 2u) return 1u;
    return 2u;
  };

  std::uint32_t total = 0;
  // Matrix indices (1 byte each if enabled)
  if (vcd_lo & (1u << 0)) ++total; // PMTXIDX
  for (std::uint32_t b = 1u; b <= 8u; ++b) {
    if (vcd_lo & (1u << b)) ++total; // T0MTXIDX..T7MTXIDX
  }

  // Position (bits 9..10)
  total += mode_bytes((vcd_lo >> 9) & 3u,
                      direct_attr_bytes((vat_a >> 1) & 7u, vat_a & 1u ? 1u : 0u, 3u) +
                          ((vat_a & 1u) ? 0u : direct_attr_bytes((vat_a >> 1) & 7u, 0u, 2u)));
  // Normal (bits 11..12)
  {
    const std::uint32_t nrm_mode = (vcd_lo >> 11) & 3u;
    if (nrm_mode != 0u) {
      const bool nbt = (vat_a & (1u << 9)) != 0u;
      const std::uint32_t nrm_cnt = ((vat_a >> 31) != 0u && nbt) ? 9u : (nbt ? 9u : 3u);
      total += mode_bytes(nrm_mode, direct_attr_bytes((vat_a >> 10) & 7u, 1u, nrm_cnt));
    }
  }
  // Color 0 (bits 13..14) & Color 1 (bits 15..16)
  total += mode_bytes((vcd_lo >> 13) & 3u, color_bytes((vat_a >> 14) & 7u));
  total += mode_bytes((vcd_lo >> 15) & 3u, color_bytes((vat_a >> 18) & 7u));

  // TexCoord 0..7 in vcd_hi bits (0..1, 2..3, ..., 14..15)
  const std::uint32_t tex_modes[8] = {
      (vcd_hi >> 0) & 3u, (vcd_hi >> 2) & 3u, (vcd_hi >> 4) & 3u, (vcd_hi >> 6) & 3u,
      (vcd_hi >> 8) & 3u, (vcd_hi >> 10) & 3u, (vcd_hi >> 12) & 3u, (vcd_hi >> 14) & 3u,
  };
  const std::uint32_t tex_cnt[8] = {
      (vat_a >> 21) & 1u, (vat_b >> 0) & 1u, (vat_b >> 9) & 1u, (vat_b >> 18) & 1u,
      (vat_b >> 27) & 1u, (vat_c >> 5) & 1u, (vat_c >> 14) & 1u, (vat_c >> 23) & 1u,
  };
  const std::uint32_t tex_fmt[8] = {
      (vat_a >> 22) & 7u, (vat_b >> 1) & 7u, (vat_b >> 10) & 7u, (vat_b >> 19) & 7u,
      (vat_b >> 28) & 7u, (vat_c >> 6) & 7u, (vat_c >> 15) & 7u, (vat_c >> 24) & 7u,
  };
  for (int t = 0; t < 8; ++t) {
    total += mode_bytes(tex_modes[t], direct_attr_bytes(tex_fmt[t], tex_cnt[t], 2u));
  }
  return total;
}

GxVertex GxFifoProcessor::decode_vertex(std::uint8_t vat_idx, const std::uint8_t* ptr) const noexcept {
  GxVertex v{};
  const std::uint8_t vat = vat_idx & 7u;
  const std::uint32_t vcd_lo = m_cp_regs[0x50u + vat];
  const std::uint32_t vcd_hi = m_cp_regs[0x60u + vat];
  const std::uint32_t vat_a = m_cp_regs[0x70u + vat];

  auto read_f32_be = [](const std::uint8_t* p) noexcept {
    const std::uint32_t bits = read_be32_buf(p);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
  };
  auto read_comp = [&](const std::uint8_t*& p, std::uint32_t fmt, float scale) noexcept -> float {
    switch (fmt) {
    case 0: { // U8
      const float r = static_cast<float>(*p) * scale;
      ++p;
      return r;
    }
    case 1: { // S8
      const float r = static_cast<float>(static_cast<std::int8_t>(*p)) * scale;
      ++p;
      return r;
    }
    case 2: { // U16
      const float r = static_cast<float>(read_be16_buf(p)) * scale;
      p += 2;
      return r;
    }
    case 3: { // S16
      const float r = static_cast<float>(static_cast<std::int16_t>(read_be16_buf(p))) * scale;
      p += 2;
      return r;
    }
    case 4: { // F32
      const float r = read_f32_be(p);
      p += 4;
      return r;
    }
    default:
      p += 4;
      return 0.0f;
    }
  };
  auto skip_mode = [](const std::uint8_t*& p, std::uint32_t mode) noexcept {
    if (mode == 2u) ++p;
    else if (mode == 3u) p += 2;
  };

  const std::uint8_t* p = ptr;
  for (std::uint32_t b = 0u; b <= 8u; ++b) {
    if (vcd_lo & (1u << b)) ++p;
  }

  // Position
  const std::uint32_t pos_mode = (vcd_lo >> 9) & 3u;
  if (pos_mode == 1u) {
    const std::uint32_t pos_cnt = (vat_a & 1u) ? 3u : 2u;
    const std::uint32_t pos_fmt = (vat_a >> 1) & 7u;
    const std::uint32_t pos_shft = (vat_a >> 4) & 31u;
    const float scale = (pos_fmt == 4u) ? 1.0f : (1.0f / static_cast<float>(1ULL << pos_shft));
    for (std::uint32_t c = 0; c < pos_cnt; ++c) {
      v.pos[c] = read_comp(p, pos_fmt, scale);
    }
  } else {
    skip_mode(p, pos_mode);
  }

  // Normal
  const std::uint32_t nrm_mode = (vcd_lo >> 11) & 3u;
  if (nrm_mode == 1u) {
    const bool nbt = (vat_a & (1u << 9)) != 0u;
    const std::uint32_t nrm_cnt = nbt ? 9u : 3u;
    p += direct_attr_bytes((vat_a >> 10) & 7u, 1u, nrm_cnt);
  } else {
    skip_mode(p, nrm_mode);
  }

  // Color 0
  const std::uint32_t col0_mode = (vcd_lo >> 13) & 3u;
  if (col0_mode == 1u) {
    const std::uint32_t cfmt = (vat_a >> 14) & 7u;
    if (cfmt == 0u) { // RGB565
      const std::uint16_t raw = read_be16_buf(p);
      p += 2;
      v.color[0] = static_cast<float>((raw >> 11) & 0x1Fu) / 31.0f;
      v.color[1] = static_cast<float>((raw >> 5) & 0x3Fu) / 63.0f;
      v.color[2] = static_cast<float>(raw & 0x1Fu) / 31.0f;
      v.color[3] = 1.0f;
    } else if (cfmt == 1u || cfmt == 2u) { // RGB8 / RGBX8
      v.color[0] = static_cast<float>(p[0]) / 255.0f;
      v.color[1] = static_cast<float>(p[1]) / 255.0f;
      v.color[2] = static_cast<float>(p[2]) / 255.0f;
      v.color[3] = 1.0f;
      p += (cfmt == 1u) ? 3u : 4u;
    } else if (cfmt == 3u) { // RGBA4
      const std::uint16_t raw = read_be16_buf(p);
      p += 2;
      v.color[0] = static_cast<float>((raw >> 12) & 0xFu) / 15.0f;
      v.color[1] = static_cast<float>((raw >> 8) & 0xFu) / 15.0f;
      v.color[2] = static_cast<float>((raw >> 4) & 0xFu) / 15.0f;
      v.color[3] = static_cast<float>(raw & 0xFu) / 15.0f;
    } else if (cfmt == 4u) { // RGBA6
      const std::uint32_t raw =
          (static_cast<std::uint32_t>(p[0]) << 16) |
          (static_cast<std::uint32_t>(p[1]) << 8) | p[2];
      p += 3;
      v.color[0] = static_cast<float>((raw >> 18) & 0x3Fu) / 63.0f;
      v.color[1] = static_cast<float>((raw >> 12) & 0x3Fu) / 63.0f;
      v.color[2] = static_cast<float>((raw >> 6) & 0x3Fu) / 63.0f;
      v.color[3] = static_cast<float>(raw & 0x3Fu) / 63.0f;
    } else { // RGBA8
      v.color[0] = static_cast<float>(p[0]) / 255.0f;
      v.color[1] = static_cast<float>(p[1]) / 255.0f;
      v.color[2] = static_cast<float>(p[2]) / 255.0f;
      v.color[3] = static_cast<float>(p[3]) / 255.0f;
      p += 4;
    }
  } else {
    skip_mode(p, col0_mode);
  }

  // Color 1
  const std::uint32_t col1_mode = (vcd_lo >> 15) & 3u;
  if (col1_mode == 1u) {
    p += color_bytes((vat_a >> 18) & 7u);
  } else {
    skip_mode(p, col1_mode);
  }

  // TexCoord 0
  const std::uint32_t tex0_mode = vcd_hi & 3u;
  if (tex0_mode == 1u) {
    const std::uint32_t t0_cnt = ((vat_a >> 21) & 1u) ? 2u : 1u;
    const std::uint32_t t0_fmt = (vat_a >> 22) & 7u;
    const std::uint32_t t0_shft = (vat_a >> 25) & 31u;
    const float scale = (t0_fmt == 4u) ? 1.0f : (1.0f / static_cast<float>(1ULL << t0_shft));
    for (std::uint32_t c = 0; c < t0_cnt; ++c) {
      v.uv[c] = read_comp(p, t0_fmt, scale);
    }
  }
  return v;
}

void GxFifoProcessor::try_consume() {
  std::size_t off = 0;
  const std::size_t avail = m_buffer.size();

  while (off < avail) {
    const std::uint8_t op = m_buffer[off];
    if (op == 0x00u) { // NOP
      ++m_stats.nop_cmds;
      ++off;
    } else if (op == 0x08u) { // LOAD_CP_REG: [op][reg][u32 val]
      if (avail - off < 6u) break;
      const std::uint8_t reg = m_buffer[off + 1u];
      const std::uint32_t val = read_be32_buf(&m_buffer[off + 2u]);
      m_cp_regs[reg] = val;
      ++m_stats.cp_writes;
      off += 6u;
    } else if (op == 0x10u) { // LOAD_XF_REG: [op][u16 cnt_m1][u16 addr][(cnt_m1+1)*4 bytes]
      if (avail - off < 5u) break;
      const std::uint32_t cnt = static_cast<std::uint32_t>(read_be16_buf(&m_buffer[off + 1u])) + 1u;
      const std::uint16_t addr = read_be16_buf(&m_buffer[off + 3u]);
      const std::size_t need = 5u + static_cast<std::size_t>(cnt) * 4u;
      if (avail - off < need) break;
      for (std::uint32_t i = 0; i < cnt; ++i) {
        const std::uint32_t dst = static_cast<std::uint32_t>(addr) + i;
        if (dst < m_xf_regs.size()) {
          m_xf_regs[dst] = read_be32_buf(&m_buffer[off + 5u + i * 4u]);
        }
      }
      ++m_stats.xf_writes;
      off += need;
    } else if (op == 0x20u || op == 0x28u || op == 0x30u || op == 0x38u) { // LOAD_INDX_A/B/C/D
      if (avail - off < 5u) break;
      off += 5u;
    } else if (op == 0x40u) { // CALL_DL
      if (avail - off < 9u) break;
      off += 9u;
    } else if (op == 0x48u) { // INVAL_VTX_CACHE
      ++off;
    } else if (op == 0x61u) { // LOAD_BP_REG: [op][u32 data]
      if (avail - off < 5u) break;
      const std::uint32_t data = read_be32_buf(&m_buffer[off + 1u]);
      const std::uint8_t reg = static_cast<std::uint8_t>((data >> 24) & 0xFFu);
      const std::uint32_t val = data & 0x00FFFFFFu;
      m_bp_regs[reg] = val;
      ++m_stats.bp_writes;
      if (reg == 0x45u) { // PE_DONE_INT (PE_FINISH)
        ++m_stats.pe_finishes;
        if (m_pe_finish_cb) {
          m_pe_finish_cb();
        }
      } else if (reg == 0x47u || reg == 0x48u) { // PE_TOKEN / PE_TOKEN_INT
        ++m_stats.pe_tokens;
        if (m_pe_token_cb) {
          m_pe_token_cb(static_cast<std::uint16_t>(val & 0xFFFFu), reg == 0x48u);
        }
      } else if (reg == 0x4Fu) { // PE_COPY_CLEAR_AR
        m_clear_color[0] = static_cast<float>(val & 0xFFu) / 255.0f;
        m_clear_color[3] = static_cast<float>((val >> 8) & 0xFFu) / 255.0f;
      } else if (reg == 0x50u) { // PE_COPY_CLEAR_GB
        m_clear_color[2] = static_cast<float>(val & 0xFFu) / 255.0f;
        m_clear_color[1] = static_cast<float>((val >> 8) & 0xFFu) / 255.0f;
      } else if (reg == 0x52u) { // PE_COPY_EXECUTE
        ++m_stats.xfb_copies;
        if (m_xfb_copy_cb) {
          GxFrameSnapshot snap{};
          snap.clear_color = m_clear_color;
          snap.vertices = std::move(m_pending_vertices);
          snap.batches = std::move(m_pending_batches);
          snap.frame_index = ++m_frame_counter;
          m_pending_vertices.clear();
          m_pending_batches.clear();
          m_xfb_copy_cb(snap);
        } else {
          m_pending_vertices.clear();
          m_pending_batches.clear();
          ++m_frame_counter;
        }
      }
      off += 5u;
    } else if (op >= 0x80u && (op & 0xC0u) == 0x80u) { // Primitives (0x80..0xBF)
      if (avail - off < 3u) break;
      const std::uint8_t vat = op & 7u;
      const std::uint16_t vtx_cnt = read_be16_buf(&m_buffer[off + 1u]);
      const std::uint32_t stride = compute_vertex_size(vat);
      const std::size_t need = 3u + static_cast<std::size_t>(vtx_cnt) * stride;
      if (avail - off < need) break;
      GxDrawBatch batch{};
      batch.primitive = op & 0xF8u;
      batch.first_vertex = static_cast<std::uint32_t>(m_pending_vertices.size());
      batch.vertex_count = vtx_cnt;
      if (stride > 0u) {
        for (std::uint16_t i = 0; i < vtx_cnt; ++i) {
          const std::size_t v_off = off + 3u + static_cast<std::size_t>(i) * stride;
          m_pending_vertices.push_back(decode_vertex(vat, &m_buffer[v_off]));
        }
      }
      m_pending_batches.push_back(batch);
      ++m_stats.draw_calls;
      m_stats.vertices_submitted += vtx_cnt;
      off += need;
    } else {
      ++m_stats.unknown_opcodes;
      MPT_LOG_FIRST(mpt::diag::LogCategory::GX, mpt::diag::LogLevel::Warn,
                    "gx_unknown_op", op, "Unknown GX FIFO opcode 0x{:02X}", op);
      ++off;
    }
  }

  if (off > 0u) {
    m_buffer.erase(m_buffer.begin(), m_buffer.begin() + static_cast<std::ptrdiff_t>(off));
  }
}

} // namespace mpt::gx
