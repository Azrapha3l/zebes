#pragma once

#include <array>
#include <cstdint>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace mpt::gx {

// Vertex as handed to the host renderers: `pos` is in GX view space (after the position matrix),
// the batch's `mvp` maps it to clip space.
struct GxVertex {
  std::array<float, 3> pos{};
  std::array<float, 4> color{1.0f, 1.0f, 1.0f, 1.0f};  // color channel 0 (COLOR0A0) after lighting
  std::array<float, 2> uv{};
  std::array<float, 4> color1{1.0f, 1.0f, 1.0f, 1.0f}; // color channel 1 (COLOR1A1) after lighting
};

// Texture decoded to RGBA8 for a frame snapshot (only when texture decoding is enabled). The pixels
// are shared and immutable: the decode cache hands the same buffer to every frame that uses the
// texture, and `hash` identifies the contents (host renderers cache uploads by it).
struct GxTexture {
  std::uint32_t width = 0;  // GX size (texel units for texture coordinates and indirect offsets)
  std::uint32_t height = 0;
  // Size of the base level in `pixels` when it differs from the GX size (HD replacement); 0 = same.
  std::uint32_t pixel_width = 0;
  std::uint32_t pixel_height = 0;
  std::uint8_t pixel_format = 0; // 0 RGBA8; 1/2/3/7 = BC1/BC2/BC3/BC7 blocks (HD replacements)
  std::uint32_t format = 0;
  std::uint32_t address = 0; // physical
  std::uint64_t hash = 0;
  std::uint32_t levels = 1; // mip levels in `pixels`, each level half the size of the last
  std::shared_ptr<const std::vector<std::uint8_t>> pixels; // RGBA8 levels, row-major, back to back
  // A GPU EFB copy read as a C4/C8 texture: the snapshot texture holding its palette (RGBA8,
  // 16 or 256 x 1) and the index bits; -1 when the copy is read as it is.
  std::int32_t palette = -1;
  std::uint8_t palette_bits = 0;
  const std::uint8_t* rgba() const noexcept { return pixels ? pixels->data() : nullptr; }
  std::size_t rgba_size() const noexcept { return pixels ? pixels->size() : 0u; }
  std::uint32_t data_width() const noexcept { return pixel_width != 0u ? pixel_width : width; }
  std::uint32_t data_height() const noexcept { return pixel_height != 0u ? pixel_height : height; }
};

// A guest texture as read from memory, for texture replacement (HD packs).
struct GxTextureSource {
  std::uint32_t format = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  bool mipmaps = false; // TX_SETMODE0 mip filter on (Dolphin's "_m")
  std::uint32_t levels = 1;
  const std::uint8_t* data = nullptr; // all levels
  std::size_t size = 0;
  const std::uint8_t* palette = nullptr; // TMEM at the TLUT offset, big-endian entries
  std::size_t palette_bytes = 0;
  std::uint32_t palette_format = 0; // TLUT format (IA8, RGB565, RGB5A3)
};

struct GxReplacement {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t levels = 1;
  std::uint8_t pixel_format = 0; // as GxTexture::pixel_format
  std::uint64_t id = 0;
  std::shared_ptr<const std::vector<std::uint8_t>> pixels;
};

enum class GxReplaceResult : std::uint8_t { None, Pending, Ready };

// 64-bit content hash used for texture caching.
std::uint64_t gx_hash_bytes(const std::uint8_t* data, std::size_t size, std::uint64_t seed) noexcept;

// TEV (texture environment) state of a draw, captured when texture decoding is enabled.
struct GxTevState {
  std::uint32_t num_stages = 1;
  std::array<std::uint32_t, 16> color_env{}; // BP 0xC0 + 2s
  std::array<std::uint32_t, 16> alpha_env{}; // BP 0xC1 + 2s
  std::array<std::uint32_t, 8> order{};      // BP 0x28..0x2F (two stages each)
  std::array<std::uint32_t, 8> ksel{};       // BP 0xF6..0xFD (konst selection + swap tables)
  std::array<std::array<float, 4>, 4> regs{};  // PREV, C0, C1, C2 (RGBA)
  std::array<std::array<float, 4>, 4> konst{}; // K0..K3 (RGBA)
  std::uint32_t alpha_compare = 0;            // BP 0xF3
  std::array<std::int32_t, 8> texture{-1, -1, -1, -1, -1, -1, -1, -1}; // per texture map
  std::array<std::uint8_t, 8> wrap_s{};
  std::array<std::uint8_t, 8> wrap_t{};
  // TX_SETMODE0 / TX_SETMODE1 per texture map (filters, LOD bias, LOD range).
  std::array<std::uint32_t, 8> tex_mode0{};
  std::array<std::uint32_t, 8> tex_mode1{};
  // Indirect texturing: IND_CMD per stage (BP 0x10..0x1F), the three matrices (BP 0x06..0x0E),
  // RAS1_SS0/SS1 coordinate scales (BP 0x25, 0x26), RAS1_IREF (BP 0x27) and the stage count
  // (GENMODE bits 16..18).
  std::array<std::uint32_t, 16> ind_cmd{};
  std::array<std::uint32_t, 9> ind_mtx{};
  std::array<std::uint32_t, 2> ind_scale{};
  std::uint32_t ind_ref = 0;
  std::uint32_t num_ind_stages = 0;
  bool operator==(const GxTevState&) const = default;
};

// Eight texgen outputs (s, t pairs) per vertex.
using GxTexCoords = std::array<float, 16>;

// Untransformed vertex (GPU transform mode): the attributes as unpacked from the command stream,
// and the slots of its draw's matrix table that its position and texgen matrices use. The layout is
// also the Vulkan renderer's vertex format (gx.vert). gx_transform_vertex gives the GxVertex.
struct GxRawVertex {
  std::array<float, 3> pos{};
  std::array<float, 3> nrm{};
  std::array<float, 4> clr0{1.0f, 1.0f, 1.0f, 1.0f};
  std::array<float, 4> clr1{1.0f, 1.0f, 1.0f, 1.0f};
  std::array<float, 16> tex{};                  // TEX0..7 (s, t)
  std::array<std::uint32_t, 3> slots{};         // 8 bits each: position matrix, then texgen 0..7
};

// Transform records (GxFrameSnapshot::xf_data, 32-bit words; gx.vert reads the same layout).
namespace gx_xf {
// State record (per change of XF lighting/texgen state): word 0 flags (bit 0 pass-through: the
// raw vertex already holds the view-space position, final colors and texture coordinates; bit 4
// dual texture transform; bits 8-11 texgen count, 1..8), 1-8 texgen configs (XF 0x1040+g),
// 9-16 post-transform configs (0x1050+g), 17-20 channel controls (color 0, alpha 0, color 1,
// alpha 1: XF 0x100E, 0x1010, 0x100F, 0x1011), 21-22 material colors (0x100C-D), 23-24 ambient
// colors (0x100A-B), 32 + 12 g post-transform matrix rows of texgen g, 128 + 16 i light i (XF
// 0x600 + 16 i).
inline constexpr std::uint32_t kStateWords = 256;
inline constexpr std::uint32_t kStatePostMtx = 32;
inline constexpr std::uint32_t kStateLights = 128;
// Matrix table (per draw): word 0 flags (bit 0 normal, 1 color 0, 2 color 1 present), word 1 slot
// count, word 2 position slots (bit per slot, first 32; the rest are texture matrices), then
// kSlotWords per slot: 12 words of matrix rows (position matrix, or a texgen's 2 or 3 rows; zero
// when out of range), 9 words of normal matrix (position slots).
inline constexpr std::uint32_t kTableHeader = 4;
inline constexpr std::uint32_t kSlotWords = 24;
} // namespace gx_xf

// The CPU transform of a raw vertex: position and normal matrices, lighting, texgens. `state` and
// `table` point at its batch's records in xf_data.
GxVertex gx_transform_vertex(const GxRawVertex& raw, const std::uint32_t* state, const std::uint32_t* table,
                             GxTexCoords* texcoords) noexcept;

struct GxDrawBatch {
  std::uint8_t primitive = 0;
  std::uint32_t first_vertex = 0;
  std::uint32_t vertex_count = 0;
  // Column-major (GLSL) view-space -> clip-space matrix: GX projection, then the GX viewport mapped
  // onto the presented XFB copy rectangle. Clip z follows Vulkan (0 = near, w = far).
  std::array<float, 16> mvp{
      1.0f, 0.0f, 0.0f, 0.0f,
      0.0f, 1.0f, 0.0f, 0.0f,
      0.0f, 0.0f, 1.0f, 0.0f,
      0.0f, 0.0f, 0.0f, 1.0f,
  };
  // PE z mode (BP 0x40) at draw time.
  bool z_enable = false;
  std::uint8_t z_func = 7; // GX_ALWAYS
  bool z_update = false;
  // TEV stage 0 texture (index into GxFrameSnapshot::textures, -1 = none) and its wrap modes
  // (0 clamp, 1 repeat, 2 mirror).
  // PE blend mode (BP 0x41): blending enabled, source/destination factors (GX_BL_*).
  bool blend = false;
  std::uint8_t blend_src = 4; // GX_BL_SRCALPHA
  std::uint8_t blend_dst = 5; // GX_BL_INVSRCALPHA
  std::int32_t texture = -1;
  std::int32_t tev = -1; // index into GxFrameSnapshot::tev_states (texture decoding only)
  std::uint8_t wrap_s = 0;
  std::uint8_t wrap_t = 0;
  // Fog (BP 0xEE A, 0xEF B magnitude, 0xF0 B shift, 0xF1 C/projection/function, 0xF2 color) and
  // the XF viewport depth mapping (screen z = far_z - z_range * (1 - depth)).
  std::array<std::uint32_t, 5> fog{};
  // PE control: BP 0x41 (cmode0: blend, logic op, dither, color/alpha update, subtract) and
  // BP 0x42 (cmode1: constant destination alpha).
  std::uint32_t cmode0 = 0;
  std::uint32_t cmode1 = 0;
  std::uint8_t pixel_format = 0; // BP 0x43 bits 0-2: 0 RGB8_Z24, 1 RGBA6_Z24 (EFB has alpha), 2 RGB565_Z16
  // GX clip z = dot(clip_z, view position); zero for batches that GX never clips (EFB clears).
  std::array<float, 4> clip_z{};
  // GX scissor (BP 0x20, 0x21, 0x59) in EFB pixels: x, y, width, height. EFB clears ignore it.
  std::array<std::uint16_t, 4> scissor{0, 0, 640, 528};
  // GPU transform mode: word offsets of the batch's state record and matrix table in xf_data.
  std::uint32_t xf_state = 0;
  std::uint32_t mtx_table = 0;
  float vp_z_range = 16777215.0f;
  float vp_far_z = 16777215.0f;
};

// Fog amount (0 = none, 1 = fog color) of a fragment of `batch` at Vulkan depth `depth` (0 near,
// 1 far); 0 when the batch has fog off.
float gx_fog_amount(const GxDrawBatch& batch, float depth) noexcept;

// EFB -> texture copy recorded for a GPU renderer (GPU EFB copy mode): after drawing batches
// [0, batch_end), copy the EFB rectangle to the texture at `dest`, then clear the EFB if `clear`.
struct GxEfbCopy {
  std::uint32_t batch_end = 0;
  std::uint32_t left = 0, top = 0, width = 0, height = 0; // EFB pixels
  bool half = false;      // box-filtered to half size
  bool intensity = false; // luma formats
  bool clear = false;
  std::array<float, 4> clear_color{};
  std::uint32_t dest = 0;         // physical address of the texture
  std::uint32_t format = 6;       // copy format (command bits 4-6 and 3): 0 R4 ... 6 RGBA8 ... 12 GB8
  std::uint32_t pixel_format = 0; // EFB pixel format (BP 0x43 bits 0-2): 1 RGBA6_Z24, 3 Z24 (depth copy)
  std::uint32_t stride = 0;       // destination bytes per row of blocks (BP 0x4D, in 32-byte lines)
};

// Texture `format` of a reference to a GPU EFB copy (no pixels: the GPU renderer owns the image).
inline constexpr std::uint32_t kGxFormatGpuEfbCopy = 0xFEu;
// Texture `format` of an EFB copy rasterized on the CPU.
inline constexpr std::uint32_t kGxFormatHostEfbCopy = 0xFFu;

struct GxFrameSnapshot {
  std::array<float, 4> clear_color{0.025f, 0.045f, 0.065f, 1.0f};
  // GPU EFB copy mode: batches cover the whole 640x528 EFB (not remapped to the XFB rectangle),
  // `efb_copies` lists the texture copies between them and `xfb_rect` is the presented rectangle
  // (left, top, width, height in EFB pixels). Batches before `present_first_batch` were cleared
  // away by a copy and are not visible in the presented frame.
  bool efb_space = false;
  std::array<float, 4> xfb_rect{0.0f, 0.0f, 640.0f, 480.0f};
  std::vector<GxEfbCopy> efb_copies;
  std::uint32_t present_first_batch = 0;
  std::vector<GxVertex> vertices;
  std::vector<GxDrawBatch> batches;
  std::vector<GxTexture> textures;
  std::vector<GxTevState> tev_states;
  std::vector<GxTexCoords> texcoords; // parallel to `vertices` (texture decoding only)
  // GPU transform mode: batches index `raw_vertices` instead of `vertices`, which stays empty
  // (gx_expand_vertices fills it when a CPU consumer needs it); `xf_data` holds the records.
  std::vector<GxRawVertex> raw_vertices;
  std::vector<std::uint32_t> xf_data;
  std::uint64_t frame_index = 0;
  // Set by the host when the frame is submitted, passed through to the renderer untouched. VR mode:
  // the camera yaw and pitch (radians, relative to the body) the game drew this frame with, and
  // whether the head drove the camera (1) or the frame goes on the virtual screen (0).
  std::array<float, 4> host_tag{};
  // Size of the EFB rectangle copied to the XFB (BP 0x4A).
  std::uint32_t width = 640;
  std::uint32_t height = 480;
};

// Fills `vertices` and `texcoords` of a GPU transform mode snapshot on the CPU (frame reports).
void gx_expand_vertices(GxFrameSnapshot& snap);

struct GxFifoStats {
  std::uint64_t bytes_received = 0;
  std::uint64_t nop_cmds = 0;
  std::uint64_t cp_writes = 0;
  std::uint64_t xf_writes = 0;
  std::uint64_t bp_writes = 0;
  std::uint64_t draw_calls = 0;
  std::uint64_t vertices_submitted = 0;
  std::uint64_t xfb_copies = 0;
  std::uint64_t efb_texture_copies = 0;
  std::uint64_t display_lists = 0;
  std::uint64_t indexed_loads = 0;
  std::uint64_t array_read_failures = 0;
  std::uint64_t textures_decoded = 0;
  std::uint64_t texture_cache_hits = 0; // decodes avoided by the cross-frame cache
  std::uint64_t textures_replaced = 0;  // texture uses drawn with an HD pack replacement
  std::uint64_t tlut_loads = 0;
  std::uint64_t efb_copies_rendered = 0;
  std::uint64_t efb_copies_invalidated = 0; // copies dropped: memory rewritten or overlapped by a newer copy
  std::uint64_t efb_copy_mismatches = 0;    // lookups of a copy address with another size/format (use RAM)
  std::uint64_t efb_rect_clears = 0; // clearing EFB copies applied as a rectangle draw
  std::uint64_t pe_finishes = 0;
  std::uint64_t pe_tokens = 0;
  std::uint64_t unknown_opcodes = 0;
};

using PeFinishCallback = std::function<void()>;
using PeTokenCallback = std::function<void(std::uint16_t token, bool raise_irq)>;
// The callback may move from the snapshot (the processor does not use it afterwards).
using XfbCopyCallback = std::function<void(GxFrameSnapshot& frame)>;
// Copies `size` bytes of guest memory at physical/effective `addr` into `dst`; false if unmapped.
using MemoryReadFn = std::function<bool(std::uint32_t addr, std::uint8_t* dst, std::uint32_t size)>;
using MemoryWriteFn = std::function<bool(std::uint32_t addr, const std::uint8_t* src, std::uint32_t size)>;

class GxFifoProcessor {
public:
  static constexpr float kEfbWidth = 640.0f;
  static constexpr float kEfbHeight = 528.0f;
  static constexpr float kViewportOffset = 342.0f; // XF viewport origin bias

  GxFifoProcessor();

  void reset();
  void set_pe_finish_callback(PeFinishCallback cb) { m_pe_finish_cb = std::move(cb); }
  void set_pe_token_callback(PeTokenCallback cb) { m_pe_token_cb = std::move(cb); }
  void set_xfb_copy_callback(XfbCopyCallback cb) { m_xfb_copy_cb = std::move(cb); }
  // Needed for display lists (CALL_DL), indexed XF loads and indexed vertex attributes.
  void set_memory_reader(MemoryReadFn fn) { m_mem_read = std::move(fn); }
  // EFB copies to RAM: writes guest memory (physical addresses) for queue_copy_writeback.
  void set_memory_writer(MemoryWriteFn fn) { m_mem_write = std::move(fn); }
  // Any thread: the encoded texels of a GPU EFB copy (`block_rows` rows of `row_bytes`, row r at
  // dest + r * stride). Applied by the processing thread before its next commands, which then
  // re-hashes the GPU copies the write overlaps: the written-back bytes are the copy's own, not
  // the game rewriting the texture.
  void queue_copy_writeback(std::uint32_t dest, std::uint32_t stride, std::uint32_t row_bytes,
                            std::uint32_t block_rows, const std::uint8_t* rows);
  std::uint64_t copies_written_back() const noexcept { return m_copies_written_back; }
  // Texture replacement (HD packs): asked for each decoded texture until it answers None or
  // Ready; Pending asks again on later uses. Called on the processing thread.
  using TextureReplacer = std::function<GxReplaceResult(const GxTextureSource&, GxReplacement&)>;
  void set_texture_replacer(TextureReplacer fn) {
    m_replacer = std::move(fn);
    m_decode_cache.clear();
  }
  // Asks the replacer again for every texture from the next frame (packs switched on or off).
  // Any thread.
  void request_replacement_refresh() noexcept { m_replace_refresh.store(true, std::memory_order_relaxed); }
  // Decode the TEV stage 0 texture of every draw into the frame snapshot (costly; for frame dumps).
  void set_decode_textures(bool on) { m_decode_textures = on; }
  // EFB -> texture copies are performed by a GPU renderer from markers in the snapshot instead of
  // being rasterized on the CPU (texture decoding only).
  void set_gpu_efb_copies(bool on) { m_gpu_efb_copies = on; }
  // Vertices are left untransformed (GxFrameSnapshot::raw_vertices) for the GPU's vertex shader;
  // only for a GPU renderer with GPU EFB copies (the CPU EFB copy rasterizer needs vertices).
  void set_gpu_transform(bool on) { m_gpu_transform = on; }
  void push_write(std::uint32_t size, std::uint32_t value);
  // Appends raw gather-pipe bytes and processes every complete command.
  void push_bytes(const std::uint8_t* data, std::size_t size);

  const GxFifoStats& stats() const noexcept { return m_stats; }
  std::uint32_t cp_reg(std::uint8_t reg) const noexcept { return m_cp_regs[reg]; }
  std::uint32_t bp_reg(std::uint8_t reg) const noexcept { return m_bp_regs[reg]; }
  std::uint32_t xf_reg(std::uint16_t addr) const noexcept;

private:
  struct VtxLayout {
    std::uint32_t size = 0;
    std::uint32_t nrm_type = 0;
    bool has_pnmtx = false;
    std::uint32_t texmtx_count = 0;
    std::array<std::uint32_t, 12> mode{};   // 0 pos, 1 nrm, 2 clr0, 3 clr1, 4..11 tex0..7
    std::array<std::uint32_t, 12> direct{}; // bytes of the attribute when sent directly
    std::uint32_t nrm_indices = 1;          // NBT3 normals carry three indices
    std::uint32_t pos_cnt = 3, pos_type = 4, pos_frac = 0;
    std::uint32_t clr0_type = 5;
    std::uint32_t clr1_type = 5;
    std::array<std::uint32_t, 8> tex_cnt{};
    std::array<std::uint32_t, 8> tex_type{};
    std::array<std::uint32_t, 8> tex_frac{};
  };

  void try_consume();
  // Executes complete commands from `data`; returns the bytes consumed. `depth` > 0 inside a
  // display list (nested CALL_DL is ignored, as on hardware).
  std::size_t process(const std::uint8_t* data, std::size_t size, int depth);
  void handle_bp(std::uint32_t data);
  void handle_indexed_load(std::uint8_t op, std::uint16_t index, std::uint16_t addr_len);
  void call_display_list(std::uint32_t addr, std::uint32_t size, int depth);
  VtxLayout layout(std::uint8_t vat_idx) const noexcept;
  std::int32_t texmap_texture(std::uint32_t map, std::uint8_t& wrap_s, std::uint8_t& wrap_t);
  std::int32_t capture_tev();
  bool fetch_attr(std::uint32_t array, std::uint32_t index, std::uint8_t* dst, std::uint32_t size);
  std::array<float, 16> efb_mvp() const noexcept;
  // Row of the projection giving GX clip z (clipped to -w..0) from the view-space position.
  std::array<float, 4> efb_clip_z() const noexcept;
  std::array<std::uint16_t, 4> efb_scissor() const noexcept;
  float xf_float(std::uint16_t addr) const noexcept;
  std::int32_t stage0_texture(std::uint8_t& wrap_s, std::uint8_t& wrap_t);
  void capture_efb_copy(std::uint32_t copy_cmd);
  // A clearing EFB copy clears only the copied rectangle (color when color update is on, depth when
  // z update is on): appended as a draw so both renderers keep what lies outside it.
  // Returns false (nothing appended) when color update is off.
  bool push_clear_rect(std::uint32_t left, std::uint32_t top, std::uint32_t width, std::uint32_t height);
  void load_tlut(std::uint32_t value);

  std::vector<std::uint8_t> m_buffer;
  std::array<std::uint32_t, 256> m_cp_regs{};
  std::array<std::uint32_t, 256> m_bp_regs{};
  std::array<std::uint32_t, 0x1058> m_xf_regs{};
  std::array<float, 4> m_clear_color{0.025f, 0.045f, 0.065f, 1.0f};
  std::vector<GxVertex> m_pending_vertices;
  std::vector<GxDrawBatch> m_pending_batches;
  std::uint64_t m_frame_counter = 0;
  GxFifoStats m_stats{};
  PeFinishCallback m_pe_finish_cb;
  PeTokenCallback m_pe_token_cb;
  XfbCopyCallback m_xfb_copy_cb;
  MemoryReadFn m_mem_read;
  MemoryWriteFn m_mem_write;
  struct RamWrite {
    std::uint32_t dest = 0, stride = 0, row_bytes = 0, block_rows = 0;
    std::vector<std::uint8_t> rows;
  };
  void apply_copy_writebacks();
  std::mutex m_ram_write_mutex;
  std::vector<RamWrite> m_ram_writes;
  std::atomic<bool> m_have_ram_writes{false};
  std::uint64_t m_copies_written_back = 0;
  bool m_decode_textures = false;
  bool m_gpu_transform = false;
  std::vector<GxRawVertex> m_pending_raw;
  std::vector<GxRawVertex> m_draw_raw; // CPU transform: one draw's raw vertices
  std::vector<std::uint32_t> m_xf_data;
  bool m_xf_state_dirty = true;
  std::uint32_t m_xf_state_off = 0;
  void begin_xf_frame();
  void decode_draw(const VtxLayout& lay, const std::uint8_t* ptr, std::uint32_t count, GxDrawBatch& batch);
  bool m_gpu_efb_copies = false;
  std::vector<GxEfbCopy> m_pending_efb_copies;
  std::uint32_t m_present_first_batch = 0;
  // EFB copies made so far (GPU and host), by destination address. As in Dolphin's texture cache
  // (TextureCacheBase, GPL-2.0-or-later), a copy stands in for a texture at its address only
  // while the texture has the copy's size and bits per texel and guest memory over the copy's
  // range still hashes as it did when the copy was made; a newer copy over the range drops it.
  struct CopyEntry {
    std::uint32_t width = 0, height = 0, bpp = 0, size = 0;
    std::uint32_t format = 0; // copy format (R4 ... GB8, see the BP copy command)
    std::uint64_t hash = 0;
  };
  std::map<std::uint32_t, CopyEntry> m_gpu_copy_dims;
  std::uint64_t hash_guest_range(std::uint32_t addr, std::uint32_t size);
  void record_copy(std::uint32_t dest, std::uint32_t width, std::uint32_t height, std::uint32_t copy_cmd);
  bool copy_usable(std::uint32_t addr, std::uint32_t image0);
  std::vector<GxTexture> m_pending_textures;
  // Last decoded commands (logged once when an unknown opcode shows the stream lost sync).
  struct CmdTrace {
    std::uint8_t op = 0;
    int depth = 0;
    std::uint32_t size = 0;
    std::uint32_t a = 0, b = 0, c = 0, d = 0, e = 0;
  };
  std::array<CmdTrace, 16> m_trace{};
  std::uint32_t m_trace_pos = 0;
  bool m_trace_dumped = false;
  void trace_cmd(std::uint8_t op, int depth, std::uint32_t size, std::uint32_t a = 0, std::uint32_t b = 0,
                 std::uint32_t c = 0, std::uint32_t d = 0, std::uint32_t e = 0) {
    m_trace[m_trace_pos++ & 15u] = {op, depth, size, a, b, c, d, e};
  }
  std::vector<GxTevState> m_pending_tev;
  std::vector<GxTexCoords> m_pending_texcoords;
  std::array<std::array<float, 4>, 4> m_tev_regs{};
  std::array<std::array<float, 4>, 4> m_tev_konst{};
  struct TexKey {
    std::uint32_t addr, image0, tlut, tlut_gen;
  };
  std::vector<TexKey> m_tex_keys;
  std::vector<std::uint8_t> m_tmem; // texture memory (TLUTs only), allocated on first TLUT load
  std::uint32_t m_tlut_gen = 0;
  // Cross-frame decode cache: content hash (source bytes, palette, format/size) -> RGBA8.
  struct DecodedTexture {
    std::shared_ptr<const std::vector<std::uint8_t>> pixels;
    std::uint64_t last_frame = 0;
    GxReplaceResult replace = GxReplaceResult::Pending; // Pending: ask the replacer (again)
    GxReplacement replacement;
  };
  TextureReplacer m_replacer;
  std::atomic<bool> m_replace_refresh{false};
  std::unordered_map<std::uint64_t, DecodedTexture> m_decode_cache;
  void trim_decode_cache();
  std::vector<std::uint8_t> m_raw_scratch;
  // EFB -> texture copies rasterized on the host (texture decoding only), by destination address.
  // Guest memory is not written: lookups of these addresses use the host image instead.
  std::map<std::uint32_t, GxTexture> m_efb_copies;
};

} // namespace mpt::gx
