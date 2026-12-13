#include "mpt/gx/gx_fifo.hpp"
#include "mpt/gx/gx_soft_raster.hpp"
#include "mpt/gx/gx_texture.hpp"
#include "mpt/diagnostics/log.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <bit>
#include <cstring>

// GX command-processor stream decoder. Register/command layouts follow the documented GX hardware
// interface (CP/XF/BP register maps, LOAD_INDX and CALL_DL formats, XF projection/viewport blocks);
// see docs/ThirdParty.md for the references consulted.

namespace mpt::gx {
namespace {

std::uint16_t read_be16_buf(const std::uint8_t* p) noexcept {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t read_be32_buf(const std::uint8_t* p) noexcept {
  return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

// Bytes per component of a GX vertex component type (U8, S8, U16, S16, F32).
std::uint32_t comp_bytes(std::uint32_t type) noexcept {
  switch (type) {
  case 0:
  case 1:
    return 1u;
  case 2:
  case 3:
    return 2u;
  default:
    return 4u;
  }
}

// Bytes of a GX color attribute: RGB565, RGB8, RGBX8, RGBA4, RGBA6, RGBA8.
std::uint32_t color_bytes(std::uint32_t fmt) noexcept {
  switch (fmt) {
  case 0:
  case 3:
    return 2u;
  case 1:
  case 4:
    return 3u;
  default:
    return 4u;
  }
}

float read_comp(const std::uint8_t*& p, std::uint32_t type, float scale) noexcept {
  switch (type) {
  case 0: {
    const float r = static_cast<float>(*p) * scale;
    ++p;
    return r;
  }
  case 1: {
    const float r = static_cast<float>(static_cast<std::int8_t>(*p)) * scale;
    ++p;
    return r;
  }
  case 2: {
    const float r = static_cast<float>(read_be16_buf(p)) * scale;
    p += 2;
    return r;
  }
  case 3: {
    const float r = static_cast<float>(static_cast<std::int16_t>(read_be16_buf(p))) * scale;
    p += 2;
    return r;
  }
  case 4: {
    const float r = std::bit_cast<float>(read_be32_buf(p));
    p += 4;
    return r;
  }
  default:
    p += 4;
    return 0.0f;
  }
}

std::array<float, 4> decode_color(const std::uint8_t* p, std::uint32_t fmt) noexcept {
  switch (fmt) {
  case 0: { // RGB565
    const std::uint16_t raw = read_be16_buf(p);
    return {static_cast<float>((raw >> 11) & 0x1Fu) / 31.0f, static_cast<float>((raw >> 5) & 0x3Fu) / 63.0f,
            static_cast<float>(raw & 0x1Fu) / 31.0f, 1.0f};
  }
  case 1: // RGB8
  case 2: // RGBX8
    return {static_cast<float>(p[0]) / 255.0f, static_cast<float>(p[1]) / 255.0f,
            static_cast<float>(p[2]) / 255.0f, 1.0f};
  case 3: { // RGBA4
    const std::uint16_t raw = read_be16_buf(p);
    return {static_cast<float>((raw >> 12) & 0xFu) / 15.0f, static_cast<float>((raw >> 8) & 0xFu) / 15.0f,
            static_cast<float>((raw >> 4) & 0xFu) / 15.0f, static_cast<float>(raw & 0xFu) / 15.0f};
  }
  case 4: { // RGBA6
    const std::uint32_t raw =
        (static_cast<std::uint32_t>(p[0]) << 16) | (static_cast<std::uint32_t>(p[1]) << 8) | p[2];
    return {static_cast<float>((raw >> 18) & 0x3Fu) / 63.0f, static_cast<float>((raw >> 12) & 0x3Fu) / 63.0f,
            static_cast<float>((raw >> 6) & 0x3Fu) / 63.0f, static_cast<float>(raw & 0x3Fu) / 63.0f};
  }
  default: // RGBA8
    return {static_cast<float>(p[0]) / 255.0f, static_cast<float>(p[1]) / 255.0f,
            static_cast<float>(p[2]) / 255.0f, static_cast<float>(p[3]) / 255.0f};
  }
}

constexpr std::uint32_t kOne = 0x3F800000u; // 1.0f

} // namespace

GxFifoProcessor::GxFifoProcessor() {
  reset();
}

void GxFifoProcessor::reset() {
  m_buffer.clear();
  m_cp_regs.fill(0u);
  m_bp_regs.fill(0u);
  m_xf_regs.fill(0u);
  // Benign defaults until the game loads its own state: position matrix 0 = identity, both color
  // channels take the material color from the vertex (GXInit's default).
  m_xf_regs[0] = kOne;
  m_xf_regs[5] = kOne;
  m_xf_regs[10] = kOne;
  m_xf_regs[0x100E] = 1u;
  m_xf_regs[0x100F] = 1u;
  m_xf_regs[0x1010] = 1u;
  m_xf_regs[0x1011] = 1u;
  for (std::uint32_t g = 0; g < 8u; ++g) {
    m_xf_regs[0x1040u + g] = (5u + g) << 7; // texgen g: regular, from TEXg
  }
  m_clear_color = {0.025f, 0.045f, 0.065f, 1.0f};
  m_pending_vertices.clear();
  m_pending_raw.clear();
  begin_xf_frame();
  m_pending_batches.clear();
  m_pending_textures.clear();
  m_pending_tev.clear();
  m_pending_texcoords.clear();
  m_tev_regs = {};
  m_tev_konst = {};
  m_tex_keys.clear();
  m_tmem.clear();
  m_tlut_gen = 0;
  m_efb_copies.clear();
  m_decode_cache.clear();
  m_pending_efb_copies.clear();
  m_present_first_batch = 0;
  m_gpu_copy_dims.clear();
  m_frame_counter = 0;
  m_stats = GxFifoStats{};
}

std::uint32_t GxFifoProcessor::xf_reg(std::uint16_t addr) const noexcept {
  return (addr < m_xf_regs.size()) ? m_xf_regs[addr] : 0u;
}

float GxFifoProcessor::xf_float(std::uint16_t addr) const noexcept {
  return std::bit_cast<float>(xf_reg(addr));
}

void GxFifoProcessor::queue_copy_writeback(std::uint32_t dest, std::uint32_t stride, std::uint32_t row_bytes,
                                           std::uint32_t block_rows, const std::uint8_t* rows) {
  RamWrite w;
  w.dest = dest;
  w.stride = stride != 0u ? stride : row_bytes;
  w.row_bytes = row_bytes;
  w.block_rows = block_rows;
  w.rows.assign(rows, rows + static_cast<std::size_t>(row_bytes) * block_rows);
  const std::lock_guard<std::mutex> lock(m_ram_write_mutex);
  m_ram_writes.push_back(std::move(w));
  m_have_ram_writes.store(true, std::memory_order_release);
}

void GxFifoProcessor::apply_copy_writebacks() {
  if (!m_have_ram_writes.load(std::memory_order_acquire)) {
    return;
  }
  std::vector<RamWrite> writes;
  {
    const std::lock_guard<std::mutex> lock(m_ram_write_mutex);
    writes.swap(m_ram_writes);
    m_have_ram_writes.store(false, std::memory_order_relaxed);
  }
  if (!m_mem_write) {
    return;
  }
  for (const RamWrite& w : writes) {
    for (std::uint32_t r = 0; r < w.block_rows; ++r) {
      m_mem_write(w.dest + r * w.stride, w.rows.data() + static_cast<std::size_t>(r) * w.row_bytes, w.row_bytes);
    }
    ++m_copies_written_back;
    const std::uint32_t end = w.dest + (w.block_rows - 1u) * w.stride + w.row_bytes;
    for (auto& [addr, e] : m_gpu_copy_dims) {
      if (addr < end && w.dest < addr + e.size) {
        e.hash = hash_guest_range(addr, e.size);
      }
    }
  }
}

void GxFifoProcessor::push_write(std::uint32_t size, std::uint32_t value) {
  apply_copy_writebacks();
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

void GxFifoProcessor::push_bytes(const std::uint8_t* data, std::size_t size) {
  if (size == 0u) {
    return;
  }
  apply_copy_writebacks();
  m_buffer.insert(m_buffer.end(), data, data + size);
  m_stats.bytes_received += size;
  try_consume();
}

GxFifoProcessor::VtxLayout GxFifoProcessor::layout(std::uint8_t vat_idx) const noexcept {
  const std::uint8_t vat = vat_idx & 7u;
  // VCD_LO/HI are single registers shared by all eight vertex formats.
  const std::uint32_t vcd_lo = m_cp_regs[0x50u];
  const std::uint32_t vcd_hi = m_cp_regs[0x60u];
  const std::uint32_t vat_a = m_cp_regs[0x70u + vat];
  const std::uint32_t vat_b = m_cp_regs[0x80u + vat];
  const std::uint32_t vat_c = m_cp_regs[0x90u + vat];

  VtxLayout lay{};
  lay.has_pnmtx = (vcd_lo & 1u) != 0u;
  for (std::uint32_t b = 1u; b <= 8u; ++b) {
    lay.texmtx_count += (vcd_lo >> b) & 1u;
  }
  lay.mode[0] = (vcd_lo >> 9) & 3u;
  lay.mode[1] = (vcd_lo >> 11) & 3u;
  lay.mode[2] = (vcd_lo >> 13) & 3u;
  lay.mode[3] = (vcd_lo >> 15) & 3u;
  for (std::uint32_t t = 0; t < 8u; ++t) {
    lay.mode[4u + t] = (vcd_hi >> (t * 2u)) & 3u;
  }

  lay.pos_cnt = (vat_a & 1u) ? 3u : 2u;
  lay.pos_type = (vat_a >> 1) & 7u;
  lay.pos_frac = (vat_a >> 4) & 31u;
  lay.direct[0] = lay.pos_cnt * comp_bytes(lay.pos_type);

  const bool nbt = (vat_a & (1u << 9)) != 0u;
  const bool nbt3 = nbt && (vat_a >> 31) != 0u;
  lay.direct[1] = (nbt ? 9u : 3u) * comp_bytes((vat_a >> 10) & 7u);
  lay.nrm_indices = nbt3 ? 3u : 1u;
  lay.nrm_type = (vat_a >> 10) & 7u;

  lay.clr0_type = (vat_a >> 14) & 7u;
  lay.direct[2] = color_bytes(lay.clr0_type);
  lay.clr1_type = (vat_a >> 18) & 7u;
  lay.direct[3] = color_bytes(lay.clr1_type);

  const std::uint32_t tex_cnt[8] = {
      (vat_a >> 21) & 1u, (vat_b >> 0) & 1u, (vat_b >> 9) & 1u, (vat_b >> 18) & 1u,
      (vat_b >> 27) & 1u, (vat_c >> 5) & 1u, (vat_c >> 14) & 1u, (vat_c >> 23) & 1u,
  };
  const std::uint32_t tex_type[8] = {
      (vat_a >> 22) & 7u, (vat_b >> 1) & 7u, (vat_b >> 10) & 7u, (vat_b >> 19) & 7u,
      (vat_b >> 28) & 7u, (vat_c >> 6) & 7u, (vat_c >> 15) & 7u, (vat_c >> 24) & 7u,
  };
  const std::uint32_t tex_frac[8] = {
      (vat_a >> 25) & 31u, (vat_b >> 4) & 31u, (vat_b >> 13) & 31u, (vat_b >> 22) & 31u,
      (vat_c >> 0) & 31u,  (vat_c >> 9) & 31u, (vat_c >> 18) & 31u, (vat_c >> 27) & 31u,
  };
  for (std::uint32_t t = 0; t < 8u; ++t) {
    lay.direct[4u + t] = (tex_cnt[t] ? 2u : 1u) * comp_bytes(tex_type[t]);
    lay.tex_cnt[t] = tex_cnt[t] ? 2u : 1u;
    lay.tex_type[t] = tex_type[t];
    lay.tex_frac[t] = tex_frac[t];
  }

  lay.size = (lay.has_pnmtx ? 1u : 0u) + lay.texmtx_count;
  for (std::uint32_t a = 0; a < 12u; ++a) {
    const std::uint32_t m = lay.mode[a];
    if (m == 1u) {
      lay.size += lay.direct[a];
    } else if (m >= 2u) {
      lay.size += (m == 2u ? 1u : 2u) * (a == 1u ? lay.nrm_indices : 1u);
    }
  }
  return lay;
}

bool GxFifoProcessor::fetch_attr(std::uint32_t array, std::uint32_t index, std::uint8_t* dst,
                                 std::uint32_t size) {
  const std::uint32_t base = m_cp_regs[0xA0u + array];
  const std::uint32_t stride = m_cp_regs[0xB0u + array] & 0xFFu;
  if (m_mem_read && m_mem_read(base + index * stride, dst, size)) {
    return true;
  }
  ++m_stats.array_read_failures;
  std::memset(dst, 0, size);
  return false;
}

GxVertex gx_transform_vertex(const GxRawVertex& raw, const std::uint32_t* S, const std::uint32_t* T,
                             GxTexCoords* texcoords) noexcept {
  const auto f = [](std::uint32_t w) { return std::bit_cast<float>(w); };
  GxVertex v{};
  GxTexCoords tc{};
  if ((S[0] & 1u) != 0u) { // pass-through
    v.pos = raw.pos;
    v.color = raw.clr0;
    v.color1 = raw.clr1;
    tc = raw.tex;
    v.uv = {tc[0], tc[1]};
    if (texcoords != nullptr) {
      *texcoords = tc;
    }
    return v;
  }
  const bool have_nrm = (T[0] & 1u) != 0u;
  const bool have_clr0 = (T[0] & 2u) != 0u;
  const bool have_clr1 = (T[0] & 4u) != 0u;
  if (have_clr0) {
    v.color = raw.clr0;
  }
  if (have_clr1) {
    v.color1 = raw.clr1;
  }
  const std::array<float, 3>& pos = raw.pos;
  const std::array<float, 3>& nrm = raw.nrm;
  const std::uint32_t* M = T + gx_xf::kTableHeader + (raw.slots[0] & 0xFFu) * gx_xf::kSlotWords;
  for (std::uint32_t r = 0; r < 3u; ++r) {
    v.pos[r] = f(M[r * 4u]) * pos[0] + f(M[r * 4u + 1u]) * pos[1] + f(M[r * 4u + 2u]) * pos[2] + f(M[r * 4u + 3u]);
  }
  std::array<float, 3> n{};
  if (have_nrm) {
    const std::uint32_t* N = M + 12u;
    for (std::uint32_t r = 0; r < 3u; ++r) {
      n[r] = f(N[r * 3u]) * nrm[0] + f(N[r * 3u + 1u]) * nrm[1] + f(N[r * 3u + 2u]) * nrm[2];
    }
    const float len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (len > 1e-20f) {
      n = {n[0] / len, n[1] / len, n[2] / len};
    }
  }

  // Lighting: material, ambient and the enabled hardware lights at the view-space vertex with its
  // view-space normal. ctrl: bit 0 material from vertex, 1 lighting, 2-5 lights 0-3, 6 ambient
  // from vertex, 7-8 diffuse (0 none, 1 sign, 2 clamp), 9-10 attenuation (0 none, 1 specular,
  // 2 directional, 3 spot), 11-14 lights 4-7. A channel whose vertex color is absent uses the other
  // one (or white when there is none).
  {
    auto unpack = [](std::uint32_t c) {
      return std::array<float, 4>{static_cast<float>((c >> 24) & 0xFFu) / 255.0f,
                                  static_cast<float>((c >> 16) & 0xFFu) / 255.0f,
                                  static_cast<float>((c >> 8) & 0xFFu) / 255.0f, static_cast<float>(c & 0xFFu) / 255.0f};
    };
    auto dot3 = [](const std::array<float, 3>& x, const std::array<float, 3>& y) {
      return x[0] * y[0] + x[1] * y[1] + x[2] * y[2];
    };
    const std::array<float, 4> white{1.0f, 1.0f, 1.0f, 1.0f};
    const std::array<float, 4> vtx_colors[2] = {have_clr0 ? v.color : have_clr1 ? v.color1 : white,
                                                have_clr1 ? v.color1 : have_clr0 ? v.color : white};
    for (std::uint32_t ch = 0; ch < 2u; ++ch) {
      const std::array<float, 4>& vtx = vtx_colors[ch];
      std::array<float, 4>& out = ch == 0u ? v.color : v.color1;
      const std::array<float, 4> mat_reg = unpack(S[21u + ch]);
      const std::array<float, 4> amb_reg = unpack(S[23u + ch]);
      for (std::uint32_t part = 0; part < 2u; ++part) {
        const std::uint32_t ctrl = S[17u + ch * 2u + part];
        const std::uint32_t c0 = part == 0u ? 0u : 3u;
        const std::uint32_t c1 = part == 0u ? 3u : 4u;
        std::array<float, 4> mat = (ctrl & 1u) != 0u ? vtx : mat_reg;
        if ((ctrl & 2u) != 0u) {
          std::array<float, 4> sum = (ctrl & 0x40u) != 0u ? vtx : amb_reg;
          const std::uint32_t mask = ((ctrl >> 2) & 0xFu) | (((ctrl >> 11) & 0xFu) << 4);
          const std::uint32_t diffuse_fn = (ctrl >> 7) & 3u;
          const std::uint32_t attn_fn = (ctrl >> 9) & 3u;
          for (std::uint32_t i = 0; i < 8u; ++i) {
            if ((mask & (1u << i)) == 0u) {
              continue;
            }
            const std::uint32_t* L = S + gx_xf::kStateLights + i * 16u;
            const std::array<float, 4> col = unpack(L[3]);
            const float a0 = f(L[4]), a1 = f(L[5]), a2 = f(L[6]);
            const float k0 = f(L[7]), k1 = f(L[8]), k2 = f(L[9]);
            const std::array<float, 3> lpos{f(L[10]), f(L[11]), f(L[12])};
            const std::array<float, 3> ldir{f(L[13]), f(L[14]), f(L[15])};
            std::array<float, 3> l{lpos[0] - v.pos[0], lpos[1] - v.pos[1], lpos[2] - v.pos[2]};
            float attn = 1.0f;
            if (attn_fn == 1u) {
              // Specular, per Dolphin VideoCommon/LightingShaderGen.cpp (GPL-2.0-or-later): the light
              // direction is taken from the vertex, the half-angle vector is in ldir, and the distance
              // coefficients are normalized when a diffuse function is set.
              const float len = std::sqrt(dot3(l, l));
              if (len > 1e-20f) {
                l = {l[0] / len, l[1] / len, l[2] / len};
              }
              const float cosv = have_nrm && dot3(n, l) >= 0.0f ? std::max(0.0f, dot3(n, ldir)) : 0.0f;
              float kk0 = k0, kk1 = k1, kk2 = k2;
              if (diffuse_fn != 0u) {
                const float klen = std::sqrt(k0 * k0 + k1 * k1 + k2 * k2);
                if (klen > 0.0f) {
                  kk0 /= klen;
                  kk1 /= klen;
                  kk2 /= klen;
                }
              }
              const float num = std::max(0.0f, a0 + a1 * cosv + a2 * cosv * cosv);
              const float den = kk0 + kk1 * cosv + kk2 * cosv * cosv;
              attn = den != 0.0f ? num / den : 0.0f;
            } else {
              const float dist2 = dot3(l, l);
              const float dist = std::sqrt(dist2);
              if (dist > 1e-20f) {
                l = {l[0] / dist, l[1] / dist, l[2] / dist};
              }
              if (attn_fn == 3u) { // spot: angular (A) and distance (K) attenuation
                const float cosv = std::max(0.0f, dot3(l, ldir));
                const float num = std::max(0.0f, a0 + a1 * cosv + a2 * cosv * cosv);
                const float den = k0 + k1 * dist + k2 * dist2;
                attn = den != 0.0f ? num / den : 0.0f;
              }
            }
            float diffuse = 1.0f;
            if (diffuse_fn != 0u) {
              diffuse = have_nrm ? dot3(n, l) : 1.0f;
              if (diffuse_fn == 2u) {
                diffuse = std::max(0.0f, diffuse);
              }
            }
            for (std::uint32_t c = c0; c < c1; ++c) {
              sum[c] += col[c] * attn * diffuse;
            }
          }
          for (std::uint32_t c = c0; c < c1; ++c) {
            mat[c] *= std::clamp(sum[c], 0.0f, 1.0f);
          }
        }
        for (std::uint32_t c = c0; c < c1; ++c) {
          out[c] = mat[c];
        }
      }
    }
  }

  // Texgens, based on Dolphin Source/Core/VideoCommon/VertexShaderGen.cpp (GPL-2.0-or-later).
  // Config (XF 0x1040+g): bit 1 projection (STQ), bit 2 input form (AB11), bits 4-6 type
  // (0 regular, 1 emboss, 2/3 color 0/1), bits 7-11 source row (0 position, 1 normal, 2 colors,
  // 3/4 binormals, 5-12 TEXn), bits 12-14 emboss source texgen. Regular texgens multiply the source
  // by their texture matrix (all-zero = identity); with dual texture transform the result is
  // optionally normalized (0x1050+g bit 8) and multiplied by the post-transform matrix, which is how
  // normal-based reflection maps are made. The q divide happens per vertex here.
  const std::uint32_t gen_count = (S[0] >> 8) & 0xFu;
  const bool dual_tex = (S[0] & 0x10u) != 0u;
  std::array<std::array<float, 3>, 8> gen_out{};
  for (std::uint32_t g = 0; g < gen_count; ++g) {
    const std::uint32_t cfg = S[1u + g];
    const std::uint32_t type = (cfg >> 4) & 7u;
    const std::uint32_t row = (cfg >> 7) & 0x1Fu;
    const bool proj = (cfg & 2u) != 0u;
    float in[4] = {0.0f, 0.0f, 1.0f, 1.0f};
    if (row == 0u) {
      in[0] = pos[0];
      in[1] = pos[1];
      in[2] = pos[2];
    } else if (row == 1u) {
      if (have_nrm) {
        in[0] = nrm[0];
        in[1] = nrm[1];
        in[2] = nrm[2];
      }
    } else if (row >= 5u && row <= 12u) {
      in[0] = raw.tex[(row - 5u) * 2u];
      in[1] = raw.tex[(row - 5u) * 2u + 1u];
    }
    if ((cfg & 4u) != 0u) {
      in[2] = 1.0f; // AB11
    }
    for (float& c : in) {
      if (std::isnan(c)) {
        c = 1.0f;
      }
    }
    std::array<float, 3> out{in[0], in[1], 1.0f};
    if (type == 2u || type == 3u) {
      const std::array<float, 4>& col = type == 2u ? v.color : v.color1;
      out = {col[0], col[1], 1.0f};
    } else if (type == 1u) {
      // Emboss: the source texgen offset by the light direction in tangent space. Binormals are
      // not decoded, so the offset is zero and the source coordinates pass through.
      const std::uint32_t src_gen = (cfg >> 12) & 7u;
      out = src_gen < g ? gen_out[src_gen] : std::array<float, 3>{in[0], in[1], 1.0f};
    } else {
      const std::uint32_t si = g + 1u;
      const std::uint32_t slot = (raw.slots[si / 4u] >> ((si % 4u) * 8u)) & 0xFFu;
      const std::uint32_t* TM = T + gx_xf::kTableHeader + slot * gx_xf::kSlotWords;
      const std::uint32_t rows = proj ? 3u : 2u;
      float m[3][4] = {};
      bool any = false;
      for (std::uint32_t r = 0; r < rows; ++r) {
        for (std::uint32_t k = 0; k < 4u; ++k) {
          m[r][k] = f(TM[r * 4u + k]);
          any = any || m[r][k] != 0.0f;
        }
      }
      if (any) {
        for (std::uint32_t r = 0; r < rows; ++r) {
          out[r] = m[r][0] * in[0] + m[r][1] * in[1] + m[r][2] * in[2] + m[r][3] * in[3];
        }
      }
      if (dual_tex) {
        if ((S[9u + g] & 0x100u) != 0u) {
          const float len = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
          if (len > 1e-20f) {
            out = {out[0] / len, out[1] / len, out[2] / len};
          }
        }
        const std::uint32_t* P = S + gx_xf::kStatePostMtx + g * 12u;
        std::array<float, 3> r{};
        for (std::uint32_t k = 0; k < 3u; ++k) {
          r[k] = f(P[k * 4u]) * out[0] + f(P[k * 4u + 1u]) * out[1] + f(P[k * 4u + 2u]) * out[2] + f(P[k * 4u + 3u]);
        }
        out = r;
      }
      if (out[2] == 0.0f) {
        // GX special case for q = 0 (Dolphin: needed by Rogue Squadron 3 and The Last Story).
        out[0] = std::clamp(out[0] / 2.0f, -1.0f, 1.0f);
        out[1] = std::clamp(out[1] / 2.0f, -1.0f, 1.0f);
        out[2] = 1.0f;
      }
    }
    gen_out[g] = out;
    const float q = out[2]; // Dolphin divides by q per pixel unless it is 0
    tc[g * 2u] = q != 0.0f ? out[0] / q : out[0];
    tc[g * 2u + 1u] = q != 0.0f ? out[1] / q : out[1];
  }
  v.uv = {tc[0], tc[1]};
  if (texcoords != nullptr) {
    *texcoords = tc;
  }
  return v;
}

void gx_expand_vertices(GxFrameSnapshot& snap) {
  if (snap.raw_vertices.empty() || snap.xf_data.empty()) {
    return;
  }
  snap.vertices.assign(snap.raw_vertices.size(), GxVertex{});
  snap.texcoords.assign(snap.raw_vertices.size(), GxTexCoords{});
  const std::size_t words = snap.xf_data.size();
  for (const GxDrawBatch& b : snap.batches) {
    if (b.xf_state + gx_xf::kStateWords > words || b.mtx_table >= words) {
      continue;
    }
    for (std::uint32_t i = 0; i < b.vertex_count && b.first_vertex + i < snap.raw_vertices.size(); ++i) {
      const std::size_t k = b.first_vertex + i;
      snap.vertices[k] = gx_transform_vertex(snap.raw_vertices[k], &snap.xf_data[b.xf_state],
                                             &snap.xf_data[b.mtx_table], &snap.texcoords[k]);
    }
  }
}

void GxFifoProcessor::begin_xf_frame() {
  m_xf_data.clear();
  m_xf_data.resize(gx_xf::kStateWords, 0u);
  m_xf_data[0] = 1u; // state 0: pass-through (EFB clear rectangles)
  m_xf_state_dirty = true;
  m_xf_state_off = 0;
}

void GxFifoProcessor::decode_draw(const VtxLayout& lay, const std::uint8_t* ptr, std::uint32_t count,
                                  GxDrawBatch& batch) {
  // State record: rewritten only after XF writes to the lighting/texgen state.
  if (m_xf_state_dirty) {
    m_xf_state_off = static_cast<std::uint32_t>(m_xf_data.size());
    m_xf_data.resize(m_xf_data.size() + gx_xf::kStateWords, 0u);
    std::uint32_t* S = &m_xf_data[m_xf_state_off];
    const std::uint32_t gen_count = std::max<std::uint32_t>(std::min<std::uint32_t>(m_xf_regs[0x103Fu] & 0xFu, 8u), 1u);
    S[0] = ((m_xf_regs[0x1012u] & 1u) != 0u ? 0x10u : 0u) | (gen_count << 8);
    for (std::uint32_t g = 0; g < 8u; ++g) {
      S[1u + g] = m_xf_regs[0x1040u + g];
      S[9u + g] = m_xf_regs[0x1050u + g];
      const std::uint32_t pidx = m_xf_regs[0x1050u + g] & 0x3Fu;
      for (std::uint32_t k = 0; k < 3u; ++k) {
        const std::uint32_t pa = 0x500u + ((pidx + k) & 0x3Fu) * 4u;
        std::memcpy(&S[gx_xf::kStatePostMtx + g * 12u + k * 4u], &m_xf_regs[pa], 16u);
      }
    }
    S[17] = m_xf_regs[0x100Eu];
    S[18] = m_xf_regs[0x1010u];
    S[19] = m_xf_regs[0x100Fu];
    S[20] = m_xf_regs[0x1011u];
    S[21] = m_xf_regs[0x100Cu];
    S[22] = m_xf_regs[0x100Du];
    S[23] = m_xf_regs[0x100Au];
    S[24] = m_xf_regs[0x100Bu];
    std::memcpy(&S[gx_xf::kStateLights], &m_xf_regs[0x600u], 128u * 4u);
    m_xf_state_dirty = false;
  }
  batch.xf_state = m_xf_state_off;
  const std::uint32_t S_gens = m_xf_data[m_xf_state_off];
  const std::uint32_t gen_count = (S_gens >> 8) & 0xFu;

  // Matrix table: one slot per (matrix id, use) the draw's vertices need.
  const std::uint32_t table = static_cast<std::uint32_t>(m_xf_data.size());
  batch.mtx_table = table;
  m_xf_data.resize(m_xf_data.size() + gx_xf::kTableHeader, 0u);
  m_xf_data[table] = (lay.mode[1] != 0u ? 1u : 0u) | (lay.mode[2] != 0u ? 2u : 0u) | (lay.mode[3] != 0u ? 4u : 0u);
  // Keys: id (position), 64 + id (2-row texture matrix), 128 + id (3-row).
  std::array<std::uint8_t, 192> slot_of;
  slot_of.fill(0xFFu);
  std::uint32_t nslots = 0;
  std::uint32_t position_slots = 0;
  auto slot = [&](std::uint32_t key) -> std::uint32_t {
    std::uint8_t& sl = slot_of[key];
    if (sl == 0xFFu) {
      sl = static_cast<std::uint8_t>(nslots++);
      if (key < 64u && sl < 32u) {
        position_slots |= 1u << sl;
      }
      const std::size_t at = m_xf_data.size();
      m_xf_data.resize(at + gx_xf::kSlotWords, 0u);
      std::uint32_t* w = &m_xf_data[at];
      const std::uint32_t id = key & 63u;
      if (key < 64u) {
        // Position matrix: rows of four words at XF id*4; normal matrix: rows of three at 0x400 + (id % 32) * 3.
        std::uint32_t base = id * 4u;
        if (base + 11u >= 0x100u) {
          base = 0u;
        }
        std::memcpy(w, &m_xf_regs[base], 12u * 4u);
        std::memcpy(w + 12, &m_xf_regs[0x400u + (id & 31u) * 3u], 9u * 4u);
      } else {
        const bool proj = key >= 128u;
        const std::uint32_t tbase = id * 4u;
        if (tbase + (proj ? 11u : 7u) < 0x100u) {
          std::memcpy(w, &m_xf_regs[tbase], (proj ? 12u : 8u) * 4u);
        }
      }
    }
    return sl;
  };
  std::array<std::uint32_t, 8> gen_kind{}; // 0 no matrix, 64 two rows, 128 three rows
  for (std::uint32_t g = 0; g < gen_count; ++g) {
    const std::uint32_t cfg = m_xf_regs[0x1040u + g];
    const std::uint32_t type = (cfg >> 4) & 7u;
    gen_kind[g] = (type == 1u || type == 2u || type == 3u) ? 0u : ((cfg & 2u) != 0u ? 128u : 64u);
  }
  auto make_slots = [&](std::uint32_t mtx, const std::array<std::uint32_t, 8>& tm) {
    std::array<std::uint32_t, 3> w{};
    w[0] = slot(mtx);
    for (std::uint32_t g = 0; g < gen_count; ++g) {
      if (gen_kind[g] != 0u) {
        const std::uint32_t si = g + 1u;
        w[si / 4u] |= slot(gen_kind[g] + tm[g]) << ((si % 4u) * 8u);
      }
    }
    return w;
  };
  const std::uint32_t vcd_lo = m_cp_regs[0x50u];
  const std::uint32_t def_mtx = m_cp_regs[0x30u] & 0x3Fu;
  std::array<std::uint32_t, 8> def_tex{};
  for (std::uint32_t t = 0; t < 4u; ++t) {
    def_tex[t] = (m_cp_regs[0x30u] >> (6u + t * 6u)) & 0x3Fu;
    def_tex[4u + t] = (m_cp_regs[0x40u] >> (t * 6u)) & 0x3Fu;
  }
  const bool uniform = !lay.has_pnmtx && lay.texmtx_count == 0u;
  const std::array<std::uint32_t, 3> uniform_slots = uniform ? make_slots(def_mtx, def_tex) : std::array<std::uint32_t, 3>{};

  std::vector<GxRawVertex>& out = m_gpu_transform ? m_pending_raw : m_draw_raw;
  const std::size_t first = m_gpu_transform ? out.size() : 0u;
  out.resize(first + count);
  for (std::uint32_t i = 0; i < count; ++i) {
    GxRawVertex& r = out[first + i];
    const std::uint8_t* p = ptr + static_cast<std::size_t>(i) * lay.size;
    std::uint32_t mtx = def_mtx;
    std::array<std::uint32_t, 8> tex_mtx = def_tex;
    if (lay.has_pnmtx) {
      mtx = *p++ & 0x3Fu;
    }
    if (lay.texmtx_count != 0u) {
      for (std::uint32_t t = 0; t < 8u; ++t) {
        if ((vcd_lo >> (1u + t)) & 1u) {
          tex_mtx[t] = *p++ & 0x3Fu;
        }
      }
    }
    for (std::uint32_t a = 0; a < 12u; ++a) {
      const std::uint32_t mode = lay.mode[a];
      if (mode == 0u) {
        continue;
      }
      std::uint8_t tmp[40];
      const std::uint8_t* src = p;
      if (mode == 1u) {
        p += lay.direct[a];
      } else {
        const std::uint32_t index = mode == 2u ? *p : read_be16_buf(p);
        p += (mode == 2u ? 1u : 2u) * (a == 1u ? lay.nrm_indices : 1u);
        fetch_attr(a, index, tmp, lay.direct[a]);
        src = tmp;
      }
      if (a == 0u) {
        const float scale = lay.pos_type == 4u ? 1.0f : 1.0f / static_cast<float>(1u << lay.pos_frac);
        for (std::uint32_t k = 0; k < lay.pos_cnt; ++k) {
          r.pos[k] = read_comp(src, lay.pos_type, scale);
        }
      } else if (a == 1u) {
        // Normals use fixed exponents: 6 for s8, 14 for s16.
        const float scale = lay.nrm_type == 1u ? 1.0f / 64.0f : lay.nrm_type == 3u ? 1.0f / 16384.0f : 1.0f;
        for (std::uint32_t k = 0; k < 3u; ++k) {
          r.nrm[k] = read_comp(src, lay.nrm_type, scale);
        }
      } else if (a == 2u) {
        r.clr0 = decode_color(src, lay.clr0_type);
      } else if (a == 3u) {
        r.clr1 = decode_color(src, lay.clr1_type);
      } else {
        const std::uint32_t t = a - 4u;
        const float scale = lay.tex_type[t] == 4u ? 1.0f : 1.0f / static_cast<float>(1u << lay.tex_frac[t]);
        for (std::uint32_t k = 0; k < lay.tex_cnt[t]; ++k) {
          r.tex[t * 2u + k] = read_comp(src, lay.tex_type[t], scale);
        }
      }
    }
    r.slots = uniform ? uniform_slots : make_slots(mtx, tex_mtx);
  }
  m_xf_data[table + 1u] = nslots; // for Smooth Motion's matching (gx_vk_renderer.cpp)
  m_xf_data[table + 2u] = position_slots;
  if (m_gpu_transform) {
    return;
  }
  const std::uint32_t* S = &m_xf_data[batch.xf_state];
  const std::uint32_t* T = &m_xf_data[table];
  for (std::uint32_t i = 0; i < count; ++i) {
    GxTexCoords tc{};
    m_pending_vertices.push_back(gx_transform_vertex(out[i], S, T, &tc));
    if (m_decode_textures) {
      m_pending_texcoords.push_back(tc);
    }
  }
}

std::array<std::uint16_t, 4> GxFifoProcessor::efb_scissor() const noexcept {
  // Based on Dolphin Source/Core/VideoCommon/BPFunctions.cpp ComputeScissorRects (GPL-2.0-or-later).
  // The corners and the offset (in units of two pixels) all carry GX's +342 bias, which cancels.
  const std::uint32_t tl = m_bp_regs[0x20u], br = m_bp_regs[0x21u], off = m_bp_regs[0x59u];
  if (tl == 0u && br == 0u) {
    return {0, 0, 640, 528}; // never set
  }
  const int left = static_cast<int>((tl >> 12) & 0x7FFu), top = static_cast<int>(tl & 0x7FFu);
  const int right = static_cast<int>((br >> 12) & 0x7FFu), bottom = static_cast<int>(br & 0x7FFu);
  const int xoff = static_cast<int>(off & 0x1FFu) << 1, yoff = static_cast<int>((off >> 10) & 0x1FFu) << 1;
  const int x0 = std::clamp(left - xoff, 0, 640), x1 = std::clamp(right - xoff + 1, 0, 640);
  const int y0 = std::clamp(top - yoff, 0, 528), y1 = std::clamp(bottom - yoff + 1, 0, 528);
  if (left > right || top > bottom || x1 <= x0 || y1 <= y0) {
    return {0, 0, 0, 0};
  }
  return {static_cast<std::uint16_t>(x0), static_cast<std::uint16_t>(y0), static_cast<std::uint16_t>(x1 - x0),
          static_cast<std::uint16_t>(y1 - y0)};
}

std::array<float, 4> GxFifoProcessor::efb_clip_z() const noexcept {
  const float p4 = xf_float(0x1024), p5 = xf_float(0x1025);
  for (std::uint32_t r = 0x1020u; r <= 0x1025u; ++r) {
    if (xf_float(r) != 0.0f) {
      return {0.0f, 0.0f, p4, p5};
    }
  }
  return {0.0f, 0.0f, 1.0f, 0.0f};
}

std::array<float, 16> GxFifoProcessor::efb_mvp() const noexcept {
  // Row-major working matrices.
  float proj[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
  const float p0 = xf_float(0x1020), p1 = xf_float(0x1021), p2 = xf_float(0x1022);
  const float p3 = xf_float(0x1023), p4 = xf_float(0x1024), p5 = xf_float(0x1025);
  const bool proj_set = p0 != 0.0f || p1 != 0.0f || p2 != 0.0f || p3 != 0.0f || p4 != 0.0f || p5 != 0.0f;
  if (proj_set) {
    const bool ortho = m_xf_regs[0x1026u] != 0u;
    float m[4][4] = {};
    m[0][0] = p0;
    m[1][1] = p2;
    m[2][2] = p4;
    m[2][3] = p5;
    if (ortho) {
      m[0][3] = p1;
      m[1][3] = p3;
      m[3][3] = 1.0f;
    } else {
      m[0][2] = p1;
      m[1][2] = p3;
      m[3][2] = -1.0f;
    }
    std::memcpy(proj, m, sizeof(m));
  }

  // GX clip z runs from -w (near) to 0 (far). The viewport maps it to 24-bit screen depth
  // zs = far_z + z_range * z / w (XF 0x101F, 0x101C); the depth buffer stores zs / (2^24 - 1), so
  // clip z' = (far_z * w + z_range * z) / (2^24 - 1), as Dolphin's vertex shader does (games use
  // depth ranges to draw skies at the far end of the depth buffer). Values past 2^24 - 1 are
  // clamped by depth clamping; GX's own -w..0 clipping uses clip distances (see clip_z).
  //
  // Based on Dolphin Source/Core/VideoCommon/VertexShaderGen.cpp (GPL-2.0-or-later).
  float vp[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 1}, {0, 0, 0, 1}};
  const float z_range = xf_float(0x101C), far_z = xf_float(0x101F);
  const float sx = xf_float(0x101A), sy = xf_float(0x101B);
  // GXSetViewport writes all six registers at once, so a set x/y scale means the depth range is
  // set too, even when it is zero: a zero range with far 0 puts every pixel at depth 0 (MP1's map
  // legend: depth-tested against the near-depth mask quad drawn before it). Only a viewport that
  // was never set keeps the raw clip z.
  if (z_range != 0.0f || far_z != 0.0f || sx != 0.0f || sy != 0.0f) {
    vp[2][2] = z_range / 16777215.0f;
    vp[2][3] = far_z / 16777215.0f;
  }
  const float ox = xf_float(0x101D), oy = xf_float(0x101E);
  if (sx != 0.0f || sy != 0.0f) {
    vp[0][0] = 2.0f * sx / kEfbWidth;
    vp[0][3] = 2.0f * (ox - kViewportOffset) / kEfbWidth - 1.0f;
    vp[1][1] = 2.0f * sy / kEfbHeight;
    vp[1][3] = 2.0f * (oy - kViewportOffset) / kEfbHeight - 1.0f;
  }

  std::array<float, 16> out{};
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) {
      float s = 0.0f;
      for (int k = 0; k < 4; ++k) {
        s += vp[r][k] * proj[k][c];
      }
      out[static_cast<std::size_t>(c * 4 + r)] = s; // column-major
    }
  }
  return out;
}

void GxFifoProcessor::handle_indexed_load(std::uint8_t op, std::uint16_t index, std::uint16_t addr_len) {
  ++m_stats.indexed_loads;
  const std::uint32_t array = 12u + static_cast<std::uint32_t>(op - 0x20u) / 8u;
  const std::uint32_t len = (static_cast<std::uint32_t>(addr_len) >> 12) + 1u;
  const std::uint32_t dst = addr_len & 0x0FFFu;
  std::uint8_t buf[16 * 4];
  if (!fetch_attr(array, index, buf, len * 4u)) {
    return;
  }
  for (std::uint32_t i = 0; i < len; ++i) {
    if (dst + i < m_xf_regs.size()) {
      m_xf_regs[dst + i] = read_be32_buf(&buf[i * 4u]);
    }
    if (dst + i >= 0x500u) {
      m_xf_state_dirty = true; // post matrices, lights, XF registers: see decode_draw
    }
  }
}

float gx_fog_amount(const GxDrawBatch& batch, float depth) noexcept {
  const std::uint32_t p3 = batch.fog[3];
  const std::uint32_t fsel = (p3 >> 21) & 7u;
  if (fsel == 0u) {
    return 0.0f;
  }
  // A and C are floats with an 11-bit mantissa, 8-bit exponent and a sign at bit 19.
  auto fog_float = [](std::uint32_t v) {
    return std::bit_cast<float>(((v >> 19) & 1u) << 31 | ((v >> 11) & 0xFFu) << 23 | (v & 0x7FFu) << 12);
  };
  const float a = fog_float(batch.fog[0]);
  const float c = fog_float(p3);
  // The depth buffer holds the 24-bit screen depth / (2^24 - 1) (see efb_mvp).
  const float zs_f = std::clamp(depth * 16777215.0f, 0.0f, 16777215.0f);
  const std::int64_t zs = static_cast<std::int64_t>(zs_f);
  float ze = 0.0f;
  if (((p3 >> 20) & 1u) == 0u) { // perspective: ze = A / (B_mag - (zs >> B_shift)), A in units of 2^-24
    const std::int64_t den = static_cast<std::int64_t>(batch.fog[1] & 0xFFFFFFu) - (zs >> (batch.fog[2] & 31u));
    ze = den != 0 ? a * 16777216.0f / static_cast<float>(den) : 0.0f;
  } else { // orthographic: ze = A * zs
    ze = a * static_cast<float>(zs) / 16777216.0f;
  }
  if (!std::isfinite(ze - c)) {
    return 0.0f;
  }
  float f = std::clamp(ze - c, 0.0f, 1.0f);
  switch (fsel) {
  case 4u: f = 1.0f - std::exp2(-8.0f * f); break;
  case 5u: f = 1.0f - std::exp2(-8.0f * f * f); break;
  case 6u: f = std::exp2(-8.0f * (1.0f - f)); break;
  case 7u: f = std::exp2(-8.0f * (1.0f - f) * (1.0f - f)); break;
  default: break; // 2 linear (1 and 3 are treated as linear)
  }
  return std::round(f * 256.0f) / 256.0f;
}

std::uint64_t gx_hash_bytes(const std::uint8_t* data, std::size_t size, std::uint64_t seed) noexcept {
  // 64-bit multiply-xorshift over 8-byte words; not cryptographic, only for cache keys.
  constexpr std::uint64_t kMul = 0x9E3779B97F4A7C15ull;
  std::uint64_t h = seed ^ (static_cast<std::uint64_t>(size) * kMul);
  std::size_t i = 0;
  for (; i + 8u <= size; i += 8u) {
    std::uint64_t w;
    std::memcpy(&w, data + i, 8u);
    h = (h ^ w) * kMul;
    h ^= h >> 29;
  }
  std::uint64_t tail = 0;
  for (std::size_t k = 0; i + k < size; ++k) {
    tail |= static_cast<std::uint64_t>(data[i + k]) << (8u * k);
  }
  h = (h ^ tail) * kMul;
  h ^= h >> 32;
  return h;
}

void GxFifoProcessor::trim_decode_cache() {
  if (m_replace_refresh.exchange(false, std::memory_order_relaxed)) {
    // Ask the replacer again for every cached texture (decoded pixels are kept).
    for (auto& kv : m_decode_cache) {
      kv.second.replace = GxReplaceResult::Pending;
      kv.second.replacement = {};
    }
  }
  // Every 120 frames, drop textures unused for 600 frames; keep the cache under 4096 entries.
  if (m_frame_counter % 120u != 0u && m_decode_cache.size() < 4096u) {
    return;
  }
  const std::uint64_t keep_after = m_frame_counter > 600u ? m_frame_counter - 600u : 0u;
  const std::uint64_t recent = m_frame_counter > 2u ? m_frame_counter - 2u : 0u;
  const bool full = m_decode_cache.size() >= 4096u;
  std::erase_if(m_decode_cache, [&](const auto& kv) {
    return kv.second.last_frame < keep_after || (full && kv.second.last_frame < recent);
  });
}

void GxFifoProcessor::load_tlut(std::uint32_t value) {
  // BP 0x64 holds the source address (>> 5); BP 0x65 the TMEM address (in 512-byte units) and
  // the count of 16-entry (32-byte) lines.
  ++m_stats.tlut_loads;
  ++m_tlut_gen;
  const std::uint32_t src = (m_bp_regs[0x64u] & 0x00FFFFFFu) << 5;
  const std::uint32_t dst = (value & 0x3FFu) << 9;
  const std::uint32_t bytes = ((value >> 10) & 0x7FFu) << 5;
  if (m_tmem.empty()) {
    m_tmem.assign(1u << 20, 0u);
  }
  if (bytes == 0u || dst + bytes > m_tmem.size() || !m_mem_read || !m_mem_read(src, &m_tmem[dst], bytes)) {
    if (bytes != 0u) {
      ++m_stats.array_read_failures;
    }
  }
}

std::int32_t GxFifoProcessor::stage0_texture(std::uint8_t& wrap_s, std::uint8_t& wrap_t) {
  const std::uint32_t order = m_bp_regs[0x28u];
  if ((order & 0x40u) == 0u) {
    return -1;
  }
  return texmap_texture(order & 7u, wrap_s, wrap_t);
}

std::int32_t GxFifoProcessor::capture_tev() {
  GxTevState st{};
  st.num_stages = ((m_bp_regs[0x00u] >> 10) & 0xFu) + 1u;
  for (std::uint32_t s = 0; s < 16u; ++s) {
    st.color_env[s] = m_bp_regs[0xC0u + s * 2u];
    st.alpha_env[s] = m_bp_regs[0xC1u + s * 2u];
  }
  for (std::uint32_t k = 0; k < 8u; ++k) {
    st.order[k] = m_bp_regs[0x28u + k];
    st.ksel[k] = m_bp_regs[0xF6u + k];
  }
  st.regs = m_tev_regs;
  st.konst = m_tev_konst;
  st.alpha_compare = m_bp_regs[0xF3u];
  st.num_ind_stages = std::min<std::uint32_t>((m_bp_regs[0x00u] >> 16) & 7u, 4u);
  for (std::uint32_t s = 0; s < 16u; ++s) {
    st.ind_cmd[s] = s < st.num_stages ? m_bp_regs[0x10u + s] & 0x1FFFFFu : 0u;
  }
  for (std::uint32_t k = 0; k < 9u; ++k) {
    st.ind_mtx[k] = m_bp_regs[0x06u + k];
  }
  st.ind_scale = {m_bp_regs[0x25u], m_bp_regs[0x26u]};
  st.ind_ref = m_bp_regs[0x27u];
  for (std::uint32_t i = 0; i < st.num_ind_stages; ++i) {
    const std::uint32_t map = (st.ind_ref >> (6u * i)) & 7u;
    if (st.texture[map] < 0) {
      st.texture[map] = texmap_texture(map, st.wrap_s[map], st.wrap_t[map]);
    }
  }
  for (std::uint32_t s = 0; s < st.num_stages; ++s) {
    const std::uint32_t order = st.order[s / 2u] >> ((s & 1u) ? 12u : 0u);
    const std::uint32_t map = order & 7u;
    if ((order & 0x40u) != 0u && st.texture[map] < 0) {
      st.texture[map] = texmap_texture(map, st.wrap_s[map], st.wrap_t[map]);
    }
  }
  for (std::uint32_t map = 0; map < 8u; ++map) {
    if (st.texture[map] >= 0) {
      st.tex_mode0[map] = m_bp_regs[map < 4u ? 0x80u + map : 0xA0u + map - 4u];
      st.tex_mode1[map] = m_bp_regs[map < 4u ? 0x84u + map : 0xA4u + map - 4u];
    }
  }
  if (!m_pending_tev.empty() && m_pending_tev.back() == st) {
    return static_cast<std::int32_t>(m_pending_tev.size() - 1u);
  }
  m_pending_tev.push_back(st);
  return static_cast<std::int32_t>(m_pending_tev.size() - 1u);
}

namespace {

// Bits per texel of an EFB copy's destination format (copy command bits 4-6 and 3).
std::uint32_t copy_format_bpp(std::uint32_t copy_cmd) noexcept {
  const std::uint32_t fmt = ((copy_cmd >> 4) & 7u) | (((copy_cmd >> 3) & 1u) << 3);
  switch (fmt) {
  case 0u: return 4u;                                        // R4 / I4 / Z4
  case 3u: case 4u: case 5u: case 11u: case 12u: return 16u; // RA8, RGB565, RGB5A3, RG8, GB8
  case 6u: return 32u;                                       // RGBA8 / Z24X8
  default: return 8u;                                        // R8, RA4, A8, G8, B8
  }
}

// Bits per texel of a texture format (0 for CMPR, which an EFB copy never matches).
std::uint32_t texture_format_bpp(std::uint32_t fmt) noexcept {
  switch (fmt) {
  case 0u: case 8u: return 4u;
  case 1u: case 2u: case 9u: return 8u;
  case 3u: case 4u: case 5u: case 10u: return 16u;
  case 6u: return 32u;
  default: return 0u;
  }
}

std::uint32_t bpp_size(std::uint32_t bpp, std::uint32_t w, std::uint32_t h) noexcept {
  const std::uint32_t fmt = bpp == 4u ? 0u : (bpp == 8u ? 1u : (bpp == 16u ? 3u : 6u));
  return gx_texture_size(fmt, w, h);
}

} // namespace

std::uint64_t GxFifoProcessor::hash_guest_range(std::uint32_t addr, std::uint32_t size) {
  // Sampled like Dolphin's safe texture cache: small ranges whole, large ones at 128 points.
  constexpr std::uint32_t kChunk = 32u, kSamples = 128u;
  std::array<std::uint8_t, kChunk> buf{};
  std::uint64_t h = 0x9E3779B97F4A7C15ull ^ size;
  if (!m_mem_read || size == 0u) {
    return h;
  }
  if (size <= kChunk * kSamples) {
    m_raw_scratch.resize(size);
    return m_mem_read(addr, m_raw_scratch.data(), size) ? gx_hash_bytes(m_raw_scratch.data(), size, h) : h;
  }
  const std::uint32_t step = (size - kChunk) / (kSamples - 1u);
  for (std::uint32_t i = 0; i < kSamples; ++i) {
    if (m_mem_read(addr + i * step, buf.data(), kChunk)) {
      h = gx_hash_bytes(buf.data(), kChunk, h * 397u);
    }
  }
  return h;
}

void GxFifoProcessor::record_copy(std::uint32_t dest, std::uint32_t width, std::uint32_t height,
                                  std::uint32_t copy_cmd) {
  CopyEntry e{};
  e.width = width;
  e.height = height;
  e.bpp = copy_format_bpp(copy_cmd);
  e.format = ((copy_cmd >> 4) & 7u) | (((copy_cmd >> 3) & 1u) << 3);
  e.size = bpp_size(e.bpp, width, height);
  // A newer copy over any part of an older one's range makes the older one stale.
  for (auto it = m_gpu_copy_dims.begin(); it != m_gpu_copy_dims.end();) {
    if (it->first != dest && it->first < dest + e.size && dest < it->first + it->second.size) {
      m_efb_copies.erase(it->first);
      it = m_gpu_copy_dims.erase(it);
      ++m_stats.efb_copies_invalidated;
    } else {
      ++it;
    }
  }
  e.hash = hash_guest_range(dest, e.size);
  m_gpu_copy_dims[dest] = e;
  // Draws after the copy look the address up again (address 0 is never looked up).
  for (TexKey& k : m_tex_keys) {
    if (k.addr >= dest && k.addr < dest + e.size) {
      k.addr = 0u;
    }
  }
}

bool GxFifoProcessor::copy_usable(std::uint32_t addr, std::uint32_t image0) {
  const auto it = m_gpu_copy_dims.find(addr);
  if (it == m_gpu_copy_dims.end()) {
    return false;
  }
  const CopyEntry& e = it->second;
  if (hash_guest_range(addr, e.size) != e.hash) {
    // The game wrote something else (a loaded texture, reused heap) over the copy.
    MPT_LOG_FIRST(mpt::diag::LogCategory::GX, mpt::diag::LogLevel::Info, "gx_efb_copy_stale", addr,
                  "EFB copy at 0x{:08X} ({}x{}) dropped: guest memory was rewritten", addr, e.width, e.height);
    m_efb_copies.erase(addr);
    m_gpu_copy_dims.erase(it);
    ++m_stats.efb_copies_invalidated;
    return false;
  }
  const std::uint32_t width = (image0 & 0x3FFu) + 1u;
  const std::uint32_t height = ((image0 >> 10) & 0x3FFu) + 1u;
  if (width != e.width || height != e.height || texture_format_bpp((image0 >> 20) & 0xFu) != e.bpp) {
    MPT_LOG_FIRST(mpt::diag::LogCategory::GX, mpt::diag::LogLevel::Info, "gx_efb_copy_mismatch", addr ^ image0,
                  "EFB copy at 0x{:08X} ({}x{}, {} bpp) read as {}x{} format {}: using guest memory", addr, e.width,
                  e.height, e.bpp, width, height, (image0 >> 20) & 0xFu);
    ++m_stats.efb_copy_mismatches;
    return false;
  }
  return true;
}

std::int32_t GxFifoProcessor::texmap_texture(std::uint32_t map, std::uint8_t& wrap_s, std::uint8_t& wrap_t) {
  const std::uint32_t n = map & 7u;
  const std::uint32_t image0 = m_bp_regs[n < 4u ? 0x88u + n : 0xA8u + n - 4u];
  const std::uint32_t image3 = m_bp_regs[n < 4u ? 0x94u + n : 0xB4u + n - 4u];
  const std::uint32_t mode0 = m_bp_regs[n < 4u ? 0x80u + n : 0xA0u + n - 4u];
  const std::uint32_t tlut = m_bp_regs[n < 4u ? 0x98u + n : 0xB8u + n - 4u];
  wrap_s = static_cast<std::uint8_t>(mode0 & 3u);
  wrap_t = static_cast<std::uint8_t>((mode0 >> 2) & 3u);
  const std::uint32_t addr = (image3 & 0x00FFFFFFu) << 5;
  if (addr == 0u) {
    return -1;
  }
  const std::uint32_t format = (image0 >> 20) & 0xFu;
  const bool paletted = format == 8u || format == 9u || format == 10u;
  const std::uint32_t gen = paletted ? m_tlut_gen : 0u;
  // Already referenced this frame (as a copy or decoded): no second copy check.
  for (std::size_t i = 0; i < m_tex_keys.size(); ++i) {
    const TexKey& k = m_tex_keys[i];
    if (k.addr == addr && k.image0 == image0 &&
        (k.tlut_gen >= 0xFFFFFFFEu || (k.tlut == (paletted ? tlut : 0u) && k.tlut_gen == gen))) {
      return static_cast<std::int32_t>(i);
    }
  }
  const bool use_copy = !m_gpu_copy_dims.empty() && copy_usable(addr, image0);
  if (const auto gpu = m_gpu_copy_dims.find(addr); use_copy && m_gpu_efb_copies && gpu != m_gpu_copy_dims.end()) {
    GxTexture ref{};
    ref.width = gpu->second.width;
    ref.height = gpu->second.height;
    ref.format = kGxFormatGpuEfbCopy;
    ref.address = addr;
    std::uint32_t key_tlut = 0u;
    std::uint32_t key_gen = 0xFFFFFFFEu;
    // Read as a palette texture (MP2's Scan visor reads its A8 copy of the EFB alpha as C8 to
    // colour the scannable objects): the copy's 8-bit (or 4-bit) values index the TLUT, which the
    // renderer applies on the GPU as Dolphin does for EFB copies to texture.
    const std::uint32_t cf = gpu->second.format;
    const bool idx8 = format == 9u && (cf == 1u || cf == 7u || cf == 8u || cf == 9u || cf == 10u);
    const bool idx4 = format == 8u && cf == 0u;
    if ((idx8 || idx4) && !m_tmem.empty() && gpu->second.bpp != 0u) {
      const std::uint32_t off = (tlut & 0x3FFu) << 9;
      if (off < m_tmem.size()) {
        const std::uint32_t count = idx8 ? 256u : 16u;
        auto px = std::make_shared<std::vector<std::uint8_t>>();
        gx_decode_tlut(&m_tmem[off], static_cast<std::uint32_t>((m_tmem.size() - off) / 2u), (tlut >> 10) & 3u,
                       count, *px);
        GxTexture pal{};
        pal.width = count;
        pal.height = 1u;
        pal.format = 6u;
        pal.hash = gx_hash_bytes(px->data(), px->size(), 0x9A1E77E5ull);
        pal.pixels = std::move(px);
        m_pending_textures.push_back(std::move(pal));
        m_tex_keys.push_back({0u, 0u, 0u, 0u}); // never looked up (address 0)
        ref.palette = static_cast<std::int32_t>(m_pending_textures.size() - 1u);
        ref.palette_bits = idx8 ? 8u : 4u;
        key_tlut = tlut;
        key_gen = gen;
        MPT_LOG_FIRST(mpt::diag::LogCategory::GX, mpt::diag::LogLevel::Info, "gx_efb_copy_palette", addr,
                      "EFB copy at 0x{:08X} (copy format {}) read as C{} with a palette", addr, cf,
                      idx8 ? 8 : 4);
      }
    }
    m_pending_textures.push_back(std::move(ref));
    m_tex_keys.push_back({addr, image0, key_tlut, key_gen});
    return static_cast<std::int32_t>(m_pending_textures.size() - 1u);
  }
  if (const auto copy = m_efb_copies.find(addr); use_copy && copy != m_efb_copies.end()) {
    m_pending_textures.push_back(copy->second);
    m_tex_keys.push_back({addr, image0, 0u, 0xFFFFFFFFu});
    return static_cast<std::int32_t>(m_pending_textures.size() - 1u);
  }
  const std::uint32_t width = (image0 & 0x3FFu) + 1u;
  const std::uint32_t height = ((image0 >> 10) & 0x3FFu) + 1u;
  // Mip levels follow the base level in memory. As in Dolphin VideoCommon/TextureCacheBase.cpp
  // (GPL-2.0-or-later): a min filter with a mip mode uses (max LOD + 15) / 16 + 1 levels, at most
  // log2(max(width, height)) + 1.
  const std::uint32_t mode1 = m_bp_regs[n < 4u ? 0x84u + n : 0xA4u + n - 4u];
  std::uint32_t levels = 1u;
  if (((mode0 >> 5) & 3u) != 0u) {
    levels = (((mode1 >> 8) & 0xFFu) + 0xFu) / 0x10u + 1u;
    levels = std::min<std::uint32_t>(levels, std::bit_width(std::max(width, height)));
  }
  std::uint32_t size = 0;
  for (std::uint32_t l = 0; l < levels; ++l) {
    size += gx_texture_size(format, std::max(width >> l, 1u), std::max(height >> l, 1u));
  }
  GxTexture tex{};
  tex.width = width;
  tex.height = height;
  tex.format = format;
  tex.address = addr;
  tex.levels = levels;
  m_raw_scratch.resize(size);
  const bool have = size != 0u && m_mem_read && m_mem_read(addr, m_raw_scratch.data(), size);
  if (!have) {
    ++m_stats.array_read_failures;
  }
  const std::uint8_t* pal = nullptr;
  std::uint32_t entries = 0;
  if (paletted && !m_tmem.empty()) {
    const std::uint32_t off = (tlut & 0x3FFu) << 9;
    if (off < m_tmem.size()) {
      pal = &m_tmem[off];
      entries = static_cast<std::uint32_t>((m_tmem.size() - off) / 2u);
    }
  }
  // The decoded image depends on the source bytes, the format/size word, and for palette formats
  // on the palette entries the format can index and their format.
  std::uint64_t key = gx_hash_bytes(have ? m_raw_scratch.data() : nullptr, have ? size : 0u,
                                    (static_cast<std::uint64_t>(image0) << 1) | (have ? 1u : 0u) |
                                        (static_cast<std::uint64_t>(levels) << 40));
  if (pal != nullptr) {
    const std::uint32_t used = format == 8u ? 16u : (format == 9u ? 256u : 16384u);
    key = gx_hash_bytes(pal, std::min(used, entries) * 2u, key ^ (static_cast<std::uint64_t>((tlut >> 10) & 3u) << 60));
  }
  tex.hash = key;
  DecodedTexture* entry = nullptr;
  if (auto it = m_decode_cache.find(key); it != m_decode_cache.end()) {
    it->second.last_frame = m_frame_counter;
    tex.pixels = it->second.pixels;
    ++m_stats.texture_cache_hits;
    entry = &it->second;
  } else {
    auto rgba = std::make_shared<std::vector<std::uint8_t>>();
    gx_decode_texture(format, width, height, have ? m_raw_scratch.data() : nullptr, pal, entries, (tlut >> 10) & 3u,
                      *rgba);
    std::uint32_t src_off = gx_texture_size(format, width, height);
    std::vector<std::uint8_t> level_rgba;
    for (std::uint32_t l = 1; l < levels; ++l) {
      const std::uint32_t lw = std::max(width >> l, 1u);
      const std::uint32_t lh = std::max(height >> l, 1u);
      gx_decode_texture(format, lw, lh, have ? m_raw_scratch.data() + src_off : nullptr, pal, entries,
                        (tlut >> 10) & 3u, level_rgba);
      rgba->insert(rgba->end(), level_rgba.begin(), level_rgba.end());
      src_off += gx_texture_size(format, lw, lh);
    }
    ++m_stats.textures_decoded;
    tex.pixels = rgba;
    entry = &m_decode_cache.emplace(key, DecodedTexture{std::move(rgba), m_frame_counter, GxReplaceResult::Pending, {}}).first->second;
  }
  if (m_replacer && have && entry->replace == GxReplaceResult::Pending) {
    GxTextureSource src;
    src.format = format;
    src.width = width;
    src.height = height;
    src.mipmaps = ((mode0 >> 5) & 3u) != 0u;
    src.levels = levels;
    src.data = m_raw_scratch.data();
    src.size = size;
    src.palette = pal;
    src.palette_bytes = static_cast<std::size_t>(entries) * 2u;
    src.palette_format = (tlut >> 10) & 3u;
    entry->replace = m_replacer(src, entry->replacement);
  } else if (!m_replacer) {
    entry->replace = GxReplaceResult::None;
  }
  if (entry->replace == GxReplaceResult::Ready && entry->replacement.pixels) {
    // An HD replacement: same GX size for texture coordinates, its own pixels and cache key.
    const GxReplacement& r = entry->replacement;
    tex.pixel_width = r.width;
    tex.pixel_height = r.height;
    tex.pixel_format = r.pixel_format;
    tex.levels = r.levels;
    tex.pixels = r.pixels;
    tex.hash = key ^ (r.id * 0x9E3779B97F4A7C15ull) ^ 0x5245504Cull;
    ++m_stats.textures_replaced;
  }
  m_pending_textures.push_back(std::move(tex));
  m_tex_keys.push_back({addr, image0, paletted ? tlut : 0u, gen});
  return static_cast<std::int32_t>(m_pending_textures.size() - 1u);
}

void GxFifoProcessor::capture_efb_copy(std::uint32_t copy_cmd) {
  const std::uint32_t tl = m_bp_regs[0x49u];
  const std::uint32_t wh = m_bp_regs[0x4Au];
  const std::uint32_t dest = (m_bp_regs[0x4Bu] & 0x00FFFFFFu) << 5;
  if (wh == 0u || dest == 0u) {
    return;
  }
  const float left = static_cast<float>(tl & 0x3FFu);
  const float top = static_cast<float>((tl >> 10) & 0x3FFu);
  const std::uint32_t width = (wh & 0x3FFu) + 1u;
  const std::uint32_t height = ((wh >> 10) & 0x3FFu) + 1u;
  std::vector<GxDrawBatch> batches = m_pending_batches;
  gx_remap_to_rect(batches, left, top, static_cast<float>(width), static_cast<float>(height));
  const GxRasterImage img =
      rasterize_batches(m_clear_color, m_pending_vertices, batches, m_pending_textures, width, height,
                        &m_pending_tev, &m_pending_texcoords);
  // Bit 9 halves the copy with a box filter; bit 15 selects intensity (luma) formats.
  const bool half = (copy_cmd & (1u << 9)) != 0u;
  const bool intensity = (copy_cmd & (1u << 15)) != 0u;
  GxTexture tex{};
  tex.width = half ? std::max<std::uint32_t>(width / 2u, 1u) : width;
  tex.height = half ? std::max<std::uint32_t>(height / 2u, 1u) : height;
  tex.format = kGxFormatHostEfbCopy;
  tex.address = dest;
  auto pixels = std::make_shared<std::vector<std::uint8_t>>(static_cast<std::size_t>(tex.width) * tex.height * 4u);
  for (std::uint32_t y = 0; y < tex.height; ++y) {
    for (std::uint32_t x = 0; x < tex.width; ++x) {
      float rgb[3] = {0.0f, 0.0f, 0.0f};
      const std::uint32_t n = half ? 2u : 1u;
      for (std::uint32_t sy = 0; sy < n; ++sy) {
        for (std::uint32_t sx = 0; sx < n; ++sx) {
          const std::uint32_t px = std::min(x * n + sx, width - 1u);
          const std::uint32_t py = std::min(y * n + sy, height - 1u);
          const std::uint8_t* s = &img.rgb[(static_cast<std::size_t>(py) * width + px) * 3u];
          rgb[0] += s[0];
          rgb[1] += s[1];
          rgb[2] += s[2];
        }
      }
      const float inv = 1.0f / static_cast<float>(n * n);
      std::uint8_t* d = &(*pixels)[(static_cast<std::size_t>(y) * tex.width + x) * 4u];
      if (intensity) {
        const auto lum = static_cast<std::uint8_t>(
            std::min(255.0f, (0.299f * rgb[0] + 0.587f * rgb[1] + 0.114f * rgb[2]) * inv + 0.5f));
        d[0] = d[1] = d[2] = d[3] = lum;
      } else {
        d[0] = static_cast<std::uint8_t>(rgb[0] * inv + 0.5f);
        d[1] = static_cast<std::uint8_t>(rgb[1] * inv + 0.5f);
        d[2] = static_cast<std::uint8_t>(rgb[2] * inv + 0.5f);
        d[3] = 255u;
      }
    }
  }
  tex.hash = gx_hash_bytes(pixels->data(), pixels->size(), 0xEFB0000000000000ull ^ dest);
  tex.pixels = std::move(pixels);
  record_copy(dest, tex.width, tex.height, copy_cmd);
  m_efb_copies[dest] = std::move(tex);
  ++m_stats.efb_copies_rendered;
}

bool GxFifoProcessor::push_clear_rect(std::uint32_t left, std::uint32_t top, std::uint32_t width,
                                      std::uint32_t height) {
  const bool color = (m_bp_regs[0x41u] & 0x8u) != 0u;
  const bool alpha = (m_bp_regs[0x41u] & 0x10u) != 0u;
  const bool depth = (m_bp_regs[0x40u] & 0x10u) != 0u;
  if (!color && !m_gpu_efb_copies) {
    // The CPU rasterizer always writes color: the caller clears the whole EFB.
    MPT_LOG_FIRST(mpt::diag::LogCategory::GX, mpt::diag::LogLevel::Warn, "gx_clear_no_color", 0,
                  "EFB copy clear with color update off: whole EFB cleared (depth update {})", depth);
    return false;
  }
  if (!color && !alpha && !depth) {
    return true; // the copy clears nothing
  }
  // Batch matrices map to the EFB as NDC = 2 * pixel / size - 1 (Vulkan: y down, depth 0..1).
  const float x0 = 2.0f * static_cast<float>(left) / kEfbWidth - 1.0f;
  const float x1 = 2.0f * static_cast<float>(left + width) / kEfbWidth - 1.0f;
  const float y0 = 2.0f * static_cast<float>(top) / kEfbHeight - 1.0f;
  const float y1 = 2.0f * static_cast<float>(top + height) / kEfbHeight - 1.0f;
  const float z = static_cast<float>(m_bp_regs[0x51u] & 0xFFFFFFu) / 16777215.0f;
  GxDrawBatch batch{};
  batch.primitive = 0xA0u; // triangle fan
  batch.first_vertex = static_cast<std::uint32_t>(m_gpu_transform ? m_pending_raw.size() : m_pending_vertices.size());
  batch.vertex_count = 4u;
  batch.xf_state = 0; // pass-through
  batch.mvp = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
  batch.z_enable = depth;
  batch.z_func = 7u; // always
  batch.z_update = depth;
  batch.cmode0 = (color ? 0x8u : 0u) | (alpha ? 0x10u : 0u); // the clear writes what PE updates
  batch.pixel_format = static_cast<std::uint8_t>(m_bp_regs[0x43u] & 7u);
  const float corners[4][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
  for (const auto& c : corners) {
    if (m_gpu_transform) {
      GxRawVertex r{};
      r.pos = {c[0], c[1], z};
      r.clr0 = m_clear_color;
      r.clr1 = m_clear_color;
      m_pending_raw.push_back(r);
      continue;
    }
    GxVertex v{};
    v.pos = {c[0], c[1], z};
    v.color = m_clear_color;
    v.color1 = m_clear_color;
    m_pending_vertices.push_back(v);
    if (m_decode_textures) {
      m_pending_texcoords.push_back(GxTexCoords{});
    }
  }
  m_pending_batches.push_back(batch);
  ++m_stats.efb_rect_clears;
  return true;
}

void GxFifoProcessor::call_display_list(std::uint32_t addr, std::uint32_t size, int depth) {
  if (depth > 0) {
    return; // nested display lists are ignored by the command processor
  }
  ++m_stats.display_lists;
  if (size == 0u || size > (16u << 20) || !m_mem_read) {
    return;
  }
  std::vector<std::uint8_t> dl(size);
  if (!m_mem_read(addr, dl.data(), size)) {
    ++m_stats.array_read_failures;
    return;
  }
  process(dl.data(), dl.size(), depth + 1);
}

void GxFifoProcessor::handle_bp(std::uint32_t data) {
  const std::uint8_t reg = static_cast<std::uint8_t>((data >> 24) & 0xFFu);
  const std::uint32_t val = data & 0x00FFFFFFu;
  m_bp_regs[reg] = val;
  ++m_stats.bp_writes;
  if (reg == 0x45u) { // PE_DONE (draw done / finish)
    ++m_stats.pe_finishes;
    if (m_pe_finish_cb) {
      m_pe_finish_cb();
    }
  } else if (reg == 0x47u || reg == 0x48u) { // PE_TOKEN / PE_TOKEN_INT
    ++m_stats.pe_tokens;
    if (m_pe_token_cb) {
      m_pe_token_cb(static_cast<std::uint16_t>(val & 0xFFFFu), reg == 0x48u);
    }
  } else if (reg >= 0xE0u && reg <= 0xE7u) { // TEV_REGISTERL/H
    const std::uint32_t idx = (reg - 0xE0u) / 2u;
    const bool high = ((reg - 0xE0u) & 1u) != 0u;
    auto s11 = [](std::uint32_t v) {
      const auto x = static_cast<std::int32_t>(v & 0x7FFu);
      return static_cast<float>((x & 0x400) != 0 ? x - 0x800 : x) / 255.0f;
    };
    auto& dst = ((val >> 23) & 1u) != 0u ? m_tev_konst[idx] : m_tev_regs[idx];
    if (high) {
      dst[2] = s11(val);       // B
      dst[1] = s11(val >> 12); // G
    } else {
      dst[0] = s11(val);       // R
      dst[3] = s11(val >> 12); // A
    }
  } else if (reg == 0x65u) { // LOADTLUT1: copy a palette into TMEM
    load_tlut(val);
  } else if (reg == 0x4Fu) { // PE_COPY_CLEAR_AR
    m_clear_color[0] = static_cast<float>(val & 0xFFu) / 255.0f;
    m_clear_color[3] = static_cast<float>((val >> 8) & 0xFFu) / 255.0f;
  } else if (reg == 0x50u) { // PE_COPY_CLEAR_GB
    m_clear_color[2] = static_cast<float>(val & 0xFFu) / 255.0f;
    m_clear_color[1] = static_cast<float>((val >> 8) & 0xFFu) / 255.0f;
  } else if (reg == 0x52u) { // PE_COPY_EXECUTE
    const bool to_xfb = (val & (1u << 14)) != 0u;
    const bool clear = (val & (1u << 11)) != 0u;
    if (!to_xfb) {
      // EFB -> texture copy: what was drawn so far became a texture; it only stays in the EFB
      // (and so in the presented frame) when the copy does not clear.
      ++m_stats.efb_texture_copies;
      MPT_LOG_FIRST(mpt::diag::LogCategory::GX, mpt::diag::LogLevel::Info, "gx_efb_copy_dest",
                    (m_bp_regs[0x4Bu] & 0x00FFFFFFu) << 5,
                    "EFB copy -> 0x{:08X}: cmd 0x{:06X} (format {}, intensity {}, half {}, clear {}) rect {:X}/{:X} "
                    "pixel format {}",
                    (m_bp_regs[0x4Bu] & 0x00FFFFFFu) << 5, val, ((val >> 4) & 7u) | (((val >> 3) & 1u) << 3),
                    (val >> 15) & 1u, (val >> 9) & 1u, clear, m_bp_regs[0x49u], m_bp_regs[0x4Au], m_bp_regs[0x43u] & 7u);
      if (m_decode_textures && m_gpu_efb_copies) {
        // Recorded for the GPU renderer; every batch stays in the frame, in EFB space.
        const std::uint32_t tl = m_bp_regs[0x49u];
        const std::uint32_t wh = m_bp_regs[0x4Au];
        const std::uint32_t dest = (m_bp_regs[0x4Bu] & 0x00FFFFFFu) << 5;
        if (wh != 0u && dest != 0u) {
          GxEfbCopy c{};
          c.batch_end = static_cast<std::uint32_t>(m_pending_batches.size());
          c.left = tl & 0x3FFu;
          c.top = (tl >> 10) & 0x3FFu;
          c.width = (wh & 0x3FFu) + 1u;
          c.height = ((wh >> 10) & 0x3FFu) + 1u;
          c.half = (val & (1u << 9)) != 0u;
          c.intensity = (val & (1u << 15)) != 0u;
          c.clear = clear;
          c.clear_color = m_clear_color;
          c.dest = dest;
          c.format = ((val >> 4) & 7u) | (((val >> 3) & 1u) << 3);
          c.pixel_format = m_bp_regs[0x43u] & 7u;
          c.stride = (m_bp_regs[0x4Du] & 0x3FFu) << 5;
          record_copy(dest, c.half ? std::max(c.width / 2u, 1u) : c.width,
                      c.half ? std::max(c.height / 2u, 1u) : c.height, val);
          // References to `dest` resolve to the GPU image at draw time, so draws after this copy
          // sample the new contents through the same texture entry.
          m_pending_efb_copies.push_back(c);
        }
        const bool had_copy =
            !m_pending_efb_copies.empty() && m_pending_efb_copies.back().batch_end == m_pending_batches.size();
        if (clear && push_clear_rect(m_bp_regs[0x49u] & 0x3FFu, (m_bp_regs[0x49u] >> 10) & 0x3FFu,
                                     (m_bp_regs[0x4Au] & 0x3FFu) + 1u, ((m_bp_regs[0x4Au] >> 10) & 0x3FFu) + 1u)) {
          if (had_copy) {
            m_pending_efb_copies.back().clear = false; // cleared by the rectangle draw instead
          }
        } else if (clear) {
          m_present_first_batch = static_cast<std::uint32_t>(m_pending_batches.size());
        }
        return;
      }
      if (m_decode_textures) {
        capture_efb_copy(val);
      }
      if (clear && !push_clear_rect(m_bp_regs[0x49u] & 0x3FFu, (m_bp_regs[0x49u] >> 10) & 0x3FFu,
                                    (m_bp_regs[0x4Au] & 0x3FFu) + 1u, ((m_bp_regs[0x4Au] >> 10) & 0x3FFu) + 1u)) {
        m_pending_vertices.clear();
        m_pending_raw.clear();
        begin_xf_frame();
        m_pending_batches.clear();
        m_pending_textures.clear();
        m_pending_tev.clear();
        m_pending_texcoords.clear();
        m_tex_keys.clear();
      }
      return;
    }
    ++m_stats.xfb_copies;
    const std::uint32_t tl = m_bp_regs[0x49u];
    const std::uint32_t wh = m_bp_regs[0x4Au];
    float left = static_cast<float>(tl & 0x3FFu);
    float top = static_cast<float>((tl >> 10) & 0x3FFu);
    std::uint32_t width = (wh & 0x3FFu) + 1u;
    std::uint32_t height = ((wh >> 10) & 0x3FFu) + 1u;
    if (wh == 0u) {
      left = 0.0f;
      top = 0.0f;
      width = 640u;
      height = 480u;
    }
    if (m_xfb_copy_cb) {
      GxFrameSnapshot snap{};
      if (m_decode_textures && m_gpu_efb_copies) {
        snap.efb_space = true;
        snap.xfb_rect = {left, top, static_cast<float>(width), static_cast<float>(height)};
        snap.efb_copies = std::move(m_pending_efb_copies);
        snap.present_first_batch = m_present_first_batch;
      } else {
        // Map the EFB-wide NDC of each batch onto the copied rectangle.
        gx_remap_to_rect(m_pending_batches, left, top, static_cast<float>(width), static_cast<float>(height));
      }
      snap.clear_color = m_clear_color;
      // The snapshot takes the pending buffers; give the next frame room for as much as this one
      // so it does not regrow them from empty.
      const std::size_t cap_v = m_pending_vertices.size(), cap_b = m_pending_batches.size(),
                        cap_t = m_pending_texcoords.size(), cap_s = m_pending_tev.size();
      snap.vertices = std::move(m_pending_vertices);
      if (m_gpu_transform) {
        const std::size_t cap_r = m_pending_raw.size(), cap_x = m_xf_data.size();
        snap.raw_vertices = std::move(m_pending_raw);
        snap.xf_data = std::move(m_xf_data);
        m_pending_raw.clear();
        m_pending_raw.reserve(cap_r + cap_r / 8u);
        m_xf_data.clear();
        m_xf_data.reserve(cap_x + cap_x / 8u);
      }
      begin_xf_frame();
      snap.batches = std::move(m_pending_batches);
      snap.textures = std::move(m_pending_textures);
      snap.tev_states = std::move(m_pending_tev);
      snap.texcoords = std::move(m_pending_texcoords);
      snap.frame_index = ++m_frame_counter;
      trim_decode_cache();
      snap.width = width;
      snap.height = height;
      m_pending_vertices.clear();
      m_pending_batches.clear();
      m_pending_textures.clear();
      m_pending_tev.clear();
      m_pending_texcoords.clear();
      m_tex_keys.clear();
      m_pending_efb_copies.clear();
      m_present_first_batch = 0;
      m_pending_vertices.reserve(cap_v + cap_v / 8u);
      m_pending_batches.reserve(cap_b + cap_b / 8u);
      m_pending_texcoords.reserve(cap_t + cap_t / 8u);
      m_pending_tev.reserve(cap_s + cap_s / 8u);
      m_xfb_copy_cb(snap);
    } else {
      m_pending_vertices.clear();
      m_pending_raw.clear();
      begin_xf_frame();
      m_pending_batches.clear();
      m_pending_textures.clear();
      m_pending_tev.clear();
      m_pending_texcoords.clear();
      m_tex_keys.clear();
      m_pending_efb_copies.clear();
      m_present_first_batch = 0;
      ++m_frame_counter;
      trim_decode_cache();
    }
  }
}

void GxFifoProcessor::try_consume() {
  const std::size_t off = process(m_buffer.data(), m_buffer.size(), 0);
  if (off > 0u) {
    m_buffer.erase(m_buffer.begin(), m_buffer.begin() + static_cast<std::ptrdiff_t>(off));
  }
}

std::size_t GxFifoProcessor::process(const std::uint8_t* data, std::size_t avail, int depth) {
  std::size_t off = 0;
  while (off < avail) {
    const std::uint8_t op = data[off];
    if (op == 0x00u) { // NOP
      ++m_stats.nop_cmds;
      ++off;
    } else if (op == 0x08u) { // LOAD_CP_REG: [op][reg][u32 val]
      if (avail - off < 6u) break;
      const std::uint8_t reg = data[off + 1u];
      m_cp_regs[reg] = read_be32_buf(&data[off + 2u]);
      trace_cmd(op, depth, 6u, reg, m_cp_regs[reg]);
      ++m_stats.cp_writes;
      off += 6u;
    } else if (op == 0x10u) { // LOAD_XF_REG: [op][u16 cnt_m1][u16 addr][(cnt_m1+1)*4 bytes]
      if (avail - off < 5u) break;
      const std::uint32_t cnt = static_cast<std::uint32_t>(read_be16_buf(&data[off + 1u])) + 1u;
      const std::uint16_t addr = read_be16_buf(&data[off + 3u]);
      const std::size_t need = 5u + static_cast<std::size_t>(cnt) * 4u;
      if (avail - off < need) break;
      for (std::uint32_t i = 0; i < cnt; ++i) {
        const std::uint32_t dst = static_cast<std::uint32_t>(addr) + i;
        if (dst < m_xf_regs.size()) {
          m_xf_regs[dst] = read_be32_buf(&data[off + 5u + i * 4u]);
        }
        if (dst >= 0x500u) {
          m_xf_state_dirty = true; // post matrices, lights, XF registers: see decode_draw
        }
      }
      ++m_stats.xf_writes;
      trace_cmd(op, depth, static_cast<std::uint32_t>(need), addr, cnt);
      off += need;
    } else if (op == 0x20u || op == 0x28u || op == 0x30u || op == 0x38u) {
      // LOAD_INDX_A..D: [op][u16 array index][u16 (len-1)<<12 | xf addr]
      if (avail - off < 5u) break;
      handle_indexed_load(op, read_be16_buf(&data[off + 1u]), read_be16_buf(&data[off + 3u]));
      off += 5u;
    } else if (op == 0x40u) { // CALL_DL: [op][u32 addr][u32 size]
      if (avail - off < 9u) break;
      const std::uint32_t addr = read_be32_buf(&data[off + 1u]);
      const std::uint32_t size = read_be32_buf(&data[off + 5u]);
      off += 9u;
      trace_cmd(op, depth, 9u, addr, size);
      call_display_list(addr, size, depth);
    } else if (op == 0x48u) { // INVAL_VTX_CACHE
      ++off;
    } else if (op == 0x61u) { // LOAD_BP_REG: [op][u32 data]
      if (avail - off < 5u) break;
      const std::uint32_t bp = read_be32_buf(&data[off + 1u]);
      off += 5u;
      trace_cmd(op, depth, 5u, bp);
      handle_bp(bp);
    } else if ((op & 0xC0u) == 0x80u) { // Primitives (0x80..0xBF)
      if (avail - off < 3u) break;
      const std::uint8_t vat = op & 7u;
      const std::uint16_t vtx_cnt = read_be16_buf(&data[off + 1u]);
      const VtxLayout lay = layout(vat);
      const std::size_t need = 3u + static_cast<std::size_t>(vtx_cnt) * lay.size;
      if (avail - off < need) break;
      trace_cmd(op, depth, static_cast<std::uint32_t>(need), vtx_cnt, lay.size, m_cp_regs[0x50u], m_cp_regs[0x60u],
                m_cp_regs[0x70u + vat]);
      GxDrawBatch batch{};
      batch.primitive = op & 0xF8u;
      batch.first_vertex = static_cast<std::uint32_t>(m_gpu_transform ? m_pending_raw.size() : m_pending_vertices.size());
      batch.vertex_count = vtx_cnt;
      batch.mvp = efb_mvp();
      batch.clip_z = efb_clip_z();
      batch.scissor = efb_scissor();
      const std::uint32_t zmode = m_bp_regs[0x40u];
      batch.z_enable = (zmode & 1u) != 0u;
      batch.z_func = static_cast<std::uint8_t>((zmode >> 1) & 7u);
      batch.z_update = (zmode & 0x10u) != 0u;
      const std::uint32_t cmode0 = m_bp_regs[0x41u];
      batch.cmode0 = cmode0 & 0xFFFFFFu;
      batch.cmode1 = m_bp_regs[0x42u] & 0xFFFFFFu;
      batch.pixel_format = static_cast<std::uint8_t>(m_bp_regs[0x43u] & 7u);
      batch.blend = (cmode0 & 1u) != 0u;
      batch.blend_dst = static_cast<std::uint8_t>((cmode0 >> 5) & 7u);
      batch.blend_src = static_cast<std::uint8_t>((cmode0 >> 8) & 7u);
      for (std::uint32_t k = 0; k < 5u; ++k) {
        batch.fog[k] = m_bp_regs[0xEEu + k];
      }
      batch.vp_z_range = xf_float(0x101C);
      batch.vp_far_z = xf_float(0x101F);
      if (m_decode_textures) {
        batch.texture = stage0_texture(batch.wrap_s, batch.wrap_t);
        batch.tev = capture_tev();
      }
      if (lay.size > 0u) {
        decode_draw(lay, &data[off + 3u], vtx_cnt, batch);
      }
      m_pending_batches.push_back(batch);
      ++m_stats.draw_calls;
      m_stats.vertices_submitted += vtx_cnt;
      off += need;
    } else {
      ++m_stats.unknown_opcodes;
      if (!m_trace_dumped) {
        m_trace_dumped = true;
        MPT_LOG_WARN(mpt::diag::LogCategory::GX, "GX stream lost sync at opcode 0x{:02X} (depth {}); last commands:", op,
                     depth);
        std::string bytes;
        const std::size_t from = off >= 48u ? off - 48u : 0u;
        for (std::size_t k = from; k < std::min(avail, off + 32u); ++k) {
          char hex[4];
          std::snprintf(hex, sizeof(hex), k == off ? "[%02X" : " %02X", data[k]);
          bytes += hex;
          if (k == off) bytes += "]";
        }
        MPT_LOG_WARN(mpt::diag::LogCategory::GX, "  bytes around it: {}", bytes);
        for (std::uint32_t k = 0; k < 16u; ++k) {
          const CmdTrace& t = m_trace[(m_trace_pos + k) & 15u];
          MPT_LOG_WARN(mpt::diag::LogCategory::GX,
                       "  op=0x{:02X} depth={} size={} a=0x{:X} b=0x{:X} c=0x{:08X} d=0x{:08X} e=0x{:08X}", t.op,
                       t.depth, t.size, t.a, t.b, t.c, t.d, t.e);
        }
      }
      MPT_LOG_FIRST(mpt::diag::LogCategory::GX, mpt::diag::LogLevel::Warn,
                    "gx_unknown_op", op, "Unknown GX FIFO opcode 0x{:02X}", op);
      ++off;
    }
  }
  return depth > 0 ? avail : off;
}

} // namespace mpt::gx
