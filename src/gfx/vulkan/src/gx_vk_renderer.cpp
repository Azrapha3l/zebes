#include "mpt/gfx/vulkan/gx_vk_renderer.hpp"
#include "mpt/gx/gx_texture.hpp"
#include "mpt/diagnostics/log.hpp"
#include "mpt/platform/platform.hpp"

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <vma/vk_mem_alloc.h>
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstddef>
#include <cstring>

namespace mpt::vk {
namespace {

// Pipeline key bit: the draw's alpha test can fail, so its fragment shader keeps `discard`.
constexpr std::uint32_t kAlphaTestKeyBit = 1u << 24;
// Pipeline key bit: constant destination alpha with color blend factors that read source alpha.
// The shader is gx.frag's DUAL_SOURCE variant and those factors read its second output.
constexpr std::uint32_t kDualSourceKeyBit = 1u << 25;

// SPIR-V compiled from ../shaders at build time (glslc -mfmt=num).
constexpr std::uint32_t kGxVertSpv[] = {
#include "shaders/gx.vert.inc"
};
constexpr std::uint32_t kGxFragSpv[] = {
#include "shaders/gx.frag.inc"
};
constexpr std::uint32_t kGxFragDualSpv[] = {
#include "shaders/gx_dual.frag.inc"
};
constexpr std::uint32_t kBlitVertSpv[] = {
#include "shaders/blit.vert.inc"
};
constexpr std::uint32_t kBlitFragSpv[] = {
#include "shaders/blit.frag.inc"
};
constexpr std::uint32_t kPaletteFragSpv[] = {
#include "shaders/palette.frag.inc"
};

constexpr VkFormat kEfbColorFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat kEfbDepthFormat = VK_FORMAT_D32_SFLOAT;
constexpr std::uint32_t kMaxTexSets = 4096;
constexpr std::uint64_t kTextureIdleFrames = 600;

struct GxPush {
  float mvp[16];
  std::uint32_t tev;
  std::uint32_t flags;
  std::uint32_t fog[5]; // BP 0xEE..0xF2
  std::uint32_t dst_alpha = 0; // constant destination alpha (bit 8 = on)
  float clip_z[4]; // GX clip z row (gx.vert clip distances)
  std::uint32_t xf_state;  // gx.vert transform records (word offsets in the Xf buffer)
  std::uint32_t mtx_table;
  std::uint32_t prev_table = 0; // Smooth Motion: the draw's matrix table in the previous frame (0 = none)
  float blend = 1.0f;           // and the weight toward the current one
};
static_assert(sizeof(GxPush) <= 128u, "push constants must fit the guaranteed 128 bytes");
struct BlitPush {
  float rect[4];
  std::uint32_t mode;
};

// VR helpers. Matrices are column-major 4x4 (element (row r, column c) at [c * 4 + r]).
std::array<float, 16> identity4() {
  return {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f};
}

// A projection whose w depends on view z (a perspective camera; HUD and 2D draws are orthographic).
bool is_perspective(const float* mvp) {
  return std::abs(mvp[11]) > 1e-6f;
}

// mvp * eye and the clip z row times eye: the draw seen from the eye instead of the game camera.
void apply_eye_view(const float* mvp, const float* clip_z, const float* eye, float* mvp_out, float* clip_out) {
  float m[16];
  for (int c = 0; c < 4; ++c) {
    for (int r = 0; r < 4; ++r) {
      float v = 0.0f;
      for (int k = 0; k < 4; ++k) {
        v += mvp[k * 4 + r] * eye[c * 4 + k];
      }
      m[c * 4 + r] = v;
    }
  }
  float z[4];
  for (int c = 0; c < 4; ++c) {
    float v = 0.0f;
    for (int k = 0; k < 4; ++k) {
      v += clip_z[k] * eye[c * 4 + k];
    }
    z[c] = v;
  }
  std::memcpy(mvp_out, m, sizeof(m));
  std::memcpy(clip_out, z, sizeof(z));
}

bool is_srgb(VkFormat f) {
  return f == VK_FORMAT_R8G8B8A8_SRGB || f == VK_FORMAT_B8G8R8A8_SRGB || f == VK_FORMAT_A8B8G8R8_SRGB_PACK32;
}

template <std::size_t N>
VkShaderModule create_shader_module(VkDevice device, const std::uint32_t (&words)[N]) {
  VkShaderModuleCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  info.codeSize = N * sizeof(std::uint32_t);
  info.pCode = words;
  VkShaderModule mod = VK_NULL_HANDLE;
  if (vkCreateShaderModule(device, &info, nullptr, &mod) != VK_SUCCESS) {
    return VK_NULL_HANDLE;
  }
  return mod;
}

// GX blend factors (BP 0x41): 0 ZERO, 1 ONE, 2 SRCCLR/DSTCLR, 3 INVSRCCLR/INVDSTCLR, 4 SRCALPHA,
// 5 INVSRCALPHA, 6 DSTALPHA, 7 INVDSTALPHA. Factor 2/3 name the other operand's color.
VkBlendFactor blend_factor(std::uint32_t f, bool is_src) {
  switch (f & 7u) {
  case 0: return VK_BLEND_FACTOR_ZERO;
  case 1: return VK_BLEND_FACTOR_ONE;
  case 2: return is_src ? VK_BLEND_FACTOR_DST_COLOR : VK_BLEND_FACTOR_SRC_COLOR;
  case 3: return is_src ? VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR : VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
  case 4: return VK_BLEND_FACTOR_SRC_ALPHA;
  case 5: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  case 6: return VK_BLEND_FACTOR_DST_ALPHA;
  default: return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
  }
}

// Pipeline key of a batch's PE state, following Dolphin's BlendingState::Generate
// (VideoCommon/RenderState.cpp, GPL-2.0-or-later). Bits: 0 blend, 1-3 color src factor, 4-6 color
// dst factor (GX_BL_* values, see blend_factor), 8-9 topology (set by the caller), 10-12 alpha src
// factor, 13-15 alpha dst factor, 16 subtract, 17 logic op, 18-21 logic mode, 22 color update,
// 23 alpha update.
// Texture pixel layouts (GxTexture::pixel_format): RGBA8 rows or BCn blocks from HD packs.
VkFormat tex_vk_format(std::uint8_t pixel_format) {
  switch (pixel_format) {
  case 1u: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
  case 2u: return VK_FORMAT_BC2_UNORM_BLOCK;
  case 3u: return VK_FORMAT_BC3_UNORM_BLOCK;
  case 7u: return VK_FORMAT_BC7_UNORM_BLOCK;
  default: return VK_FORMAT_R8G8B8A8_UNORM;
  }
}

VkDeviceSize tex_level_bytes(std::uint8_t pixel_format, std::uint32_t w, std::uint32_t h) {
  const VkDeviceSize bw = (w + 3u) / 4u;
  const VkDeviceSize bh = (h + 3u) / 4u;
  switch (pixel_format) {
  case 1u: return bw * bh * 8u;
  case 2u:
  case 3u:
  case 7u: return bw * bh * 16u;
  default: return static_cast<VkDeviceSize>(w) * h * 4u;
  }
}

// Mip levels to upload: all of them when the buffer holds the whole chain, else the base level.
template <typename T>
std::uint32_t tex_upload_levels(const T& t) {
  const std::uint32_t want = std::min<std::uint32_t>(std::max(t.levels, 1u), 16u);
  VkDeviceSize chain = 0;
  for (std::uint32_t l = 0; l < want; ++l) {
    chain += tex_level_bytes(t.pixel_format, std::max(t.width >> l, 1u), std::max(t.height >> l, 1u));
  }
  return t.pixels->size() >= chain ? want : 1u;
}

template <typename T>
VkDeviceSize tex_upload_bytes(const T& t) {
  VkDeviceSize bytes = 0;
  const std::uint32_t levels = tex_upload_levels(t);
  for (std::uint32_t l = 0; l < levels; ++l) {
    bytes += tex_level_bytes(t.pixel_format, std::max(t.width >> l, 1u), std::max(t.height >> l, 1u));
  }
  return bytes;
}

// Whether the alpha test (BP 0xF3) passes every fragment. Then the draw uses the pipeline whose
// fragment shader has no `discard`, which keeps early depth testing on: with `discard` the GPU must
// shade every fragment before its depth test, occluded or not.
bool alpha_test_always_passes(std::uint32_t ac) {
  auto always = [](std::uint32_t func, std::uint32_t ref) {
    return func == 7u || (func == 6u && ref == 0u) || (func == 3u && ref == 255u); // ALWAYS, >= 0, <= 255
  };
  auto never = [](std::uint32_t func, std::uint32_t ref) {
    return func == 0u || (func == 1u && ref == 0u) || (func == 4u && ref == 255u); // NEVER, < 0, > 255
  };
  const std::uint32_t f0 = (ac >> 16) & 7u, f1 = (ac >> 19) & 7u, r0 = ac & 0xFFu, r1 = (ac >> 8) & 0xFFu;
  const bool a0 = always(f0, r0), a1 = always(f1, r1), n0 = never(f0, r0), n1 = never(f1, r1);
  switch ((ac >> 22) & 3u) {
  case 0u: return a0 && a1;                         // AND
  case 1u: return a0 || a1;                         // OR
  case 2u: return (a0 && n1) || (n0 && a1);         // XOR
  default: return (a0 && a1) || (n0 && n1);         // XNOR
  }
}

std::uint32_t pe_pipeline_key(const mpt::gx::GxDrawBatch& b, bool logic_op_supported) {
  const std::uint32_t cm = b.cmode0;
  const bool target_has_alpha = b.pixel_format == 1u;
  bool color_update = (cm & (1u << 3)) != 0u;
  bool alpha_update = (cm & (1u << 4)) != 0u && target_has_alpha;
  const bool dst_alpha = (b.cmode1 & (1u << 8)) != 0u && alpha_update;
  bool blend = false, subtract = false, logic = false;
  std::uint32_t src = 1u, dst = 0u, src_a = 1u, dst_a = 0u, logic_mode = 3u;
  // Factor encodings: GX src factors (2 DSTCLR, 3 INVDSTCLR, 6 DSTALPHA, 7 INVDSTALPHA) and GX dst
  // factors (2 SRCCLR, 3 INVSRCCLR, 6/7 as for src).
  auto no_dst_alpha = [](std::uint32_t f) { return f == 6u ? 1u : (f == 7u ? 0u : f); };
  if ((cm & 1u) != 0u) {
    blend = true;
    if ((cm & (1u << 11)) != 0u) {
      subtract = true;
      src = src_a = 1u;
      dst = dst_a = 1u;
    } else {
      src = (cm >> 8) & 7u;
      dst = (cm >> 5) & 7u;
      if (!target_has_alpha) {
        src = no_dst_alpha(src);
        dst = no_dst_alpha(dst);
      }
      // Alpha blending reads alpha where the color factor reads color.
      src_a = src == 2u ? 6u : (src == 3u ? 7u : src);
      dst_a = dst == 2u ? 4u : (dst == 3u ? 5u : dst);
    }
    if (dst_alpha) {
      src_a = 1u; // the shader writes the constant destination alpha as is
      dst_a = 0u;
    }
  } else if ((cm & (1u << 1)) != 0u) {
    logic_mode = (cm >> 12) & 0xFu;
    if (logic_mode == 5u) { // NOOP
      color_update = false;
      alpha_update = alpha_update && dst_alpha;
    } else if (logic_mode != 3u) { // COPY is a plain write
      if (logic_op_supported) {
        logic = true;
      } else {
        // Dolphin's blending approximations of the logic ops (ApproximateLogicOpWithBlending).
        struct Approx {
          bool blend, subtract;
          std::uint8_t src, dst;
        };
        static constexpr Approx kApprox[16] = {
            {false, false, 1, 0}, {true, false, 2, 0}, {true, true, 1, 3}, {false, false, 1, 0},
            {true, true, 2, 1},   {true, false, 0, 1}, {true, false, 3, 3}, {true, false, 3, 1},
            {true, false, 3, 3},  {true, false, 3, 0}, {true, false, 3, 0}, {true, false, 1, 7},
            {false, false, 1, 0}, {true, false, 3, 1}, {true, false, 3, 3}, {false, false, 1, 0}};
        const Approx& a = kApprox[logic_mode];
        blend = a.blend;
        subtract = a.subtract;
        src = src_a = a.src;
        dst = dst_a = a.dst;
      }
    }
  }
  if (!color_update) {
    src = 0u;
    dst = 1u;
  }
  if (!alpha_update) {
    src_a = 0u;
    dst_a = 1u;
  }
  return (blend ? 1u : 0u) | (src << 1) | (dst << 4) | (src_a << 10) | (dst_a << 13) | (subtract ? 1u << 16 : 0u) |
         (logic ? 1u << 17 : 0u) | (logic_mode << 18) | (color_update ? 1u << 22 : 0u) |
         (alpha_update ? 1u << 23 : 0u);
}

VkSamplerAddressMode address_mode(std::uint32_t wrap) {
  switch (wrap) {
  case 1: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
  case 2: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
  default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  }
}

void image_barrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspect, VkImageLayout from,
                   VkImageLayout to, VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access,
                   VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
  VkImageMemoryBarrier2 b{};
  b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
  b.srcStageMask = src_stage;
  b.srcAccessMask = src_access;
  b.dstStageMask = dst_stage;
  b.dstAccessMask = dst_access;
  b.oldLayout = from;
  b.newLayout = to;
  b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = image;
  b.subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
  VkDependencyInfo dep{};
  dep.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  dep.imageMemoryBarrierCount = 1;
  dep.pImageMemoryBarriers = &b;
  vkCmdPipelineBarrier2(cmd, &dep);
}

constexpr VkPipelineStageFlags2 kDepthStages =
    VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
constexpr VkAccessFlags2 kDepthAccess =
    VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
constexpr VkAccessFlags2 kColorAccess =
    VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;

} // namespace

bool GxVulkanRenderer::init(VkContext& vk, std::string* error_out) {
  auto fail = [&](const char* what) {
    if (error_out) *error_out = what;
    shutdown(vk);
    return false;
  };
  m_device = vk.device();
  m_vma = vk.allocator();
  m_queue = vk.queue();
  m_queue_family = vk.queue_family();
  m_pipeline_cache = vk.pipeline_cache();
  m_swapchain_format = vk.swapchain_format();
  m_logic_op = vk.logic_op_enabled();
  m_depth_clamp = vk.depth_clamp_enabled();
  m_dual_src_blend = vk.dual_src_blend_enabled();
  if (vk.physical() != VK_NULL_HANDLE) {
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(vk.physical(), &props);
    m_max_lod_bias = props.limits.maxSamplerLodBias;
  }
  if (m_device == VK_NULL_HANDLE || !m_vma) {
    if (error_out) *error_out = "VkContext not initialized for GxVulkanRenderer.";
    return false;
  }

  m_gx_vert = create_shader_module(m_device, kGxVertSpv);
  m_gx_frag = create_shader_module(m_device, kGxFragSpv);
  if (m_dual_src_blend) {
    m_gx_frag_dual = create_shader_module(m_device, kGxFragDualSpv);
    m_dual_src_blend = m_gx_frag_dual != VK_NULL_HANDLE;
  }
  m_blit_vert = create_shader_module(m_device, kBlitVertSpv);
  m_blit_frag = create_shader_module(m_device, kBlitFragSpv);
  m_palette_frag = create_shader_module(m_device, kPaletteFragSpv);
  if (!m_gx_vert || !m_gx_frag || !m_blit_vert || !m_blit_frag || !m_palette_frag) {
    return fail("Failed to create GX SPIR-V shader modules.");
  }

  // Descriptor set layouts: TEV states (SSBO), eight texture maps, one blit source.
  {
    // Set 0: TEV states (fragment, binding 0) and transform records (vertex, binding 1).
    VkDescriptorSetLayoutBinding sb[2]{};
    sb[0].binding = 0;
    sb[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    sb[0].descriptorCount = 1;
    sb[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    sb[1] = sb[0];
    sb[1].binding = 1;
    sb[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    ci.bindingCount = 2;
    ci.pBindings = sb;
    if (vkCreateDescriptorSetLayout(m_device, &ci, nullptr, &m_tev_set_layout) != VK_SUCCESS) {
      return fail("vkCreateDescriptorSetLayout (TEV) failed.");
    }
    VkDescriptorSetLayoutBinding b{};
    b.binding = 0;
    b.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    ci.bindingCount = 1;
    ci.pBindings = &b;
    b.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    b.descriptorCount = 8;
    if (vkCreateDescriptorSetLayout(m_device, &ci, nullptr, &m_tex_set_layout) != VK_SUCCESS) {
      return fail("vkCreateDescriptorSetLayout (textures) failed.");
    }
    b.descriptorCount = 1;
    if (vkCreateDescriptorSetLayout(m_device, &ci, nullptr, &m_blit_set_layout) != VK_SUCCESS) {
      return fail("vkCreateDescriptorSetLayout (blit) failed.");
    }
  }
  {
    VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(GxPush)};
    const VkDescriptorSetLayout sets[2] = {m_tev_set_layout, m_tex_set_layout};
    VkPipelineLayoutCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    ci.setLayoutCount = 2;
    ci.pSetLayouts = sets;
    ci.pushConstantRangeCount = 1;
    ci.pPushConstantRanges = &pcr;
    if (vkCreatePipelineLayout(m_device, &ci, nullptr, &m_gx_layout) != VK_SUCCESS) {
      return fail("vkCreatePipelineLayout (GX) failed.");
    }
    VkPushConstantRange bpcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(BlitPush)};
    ci.setLayoutCount = 1;
    ci.pSetLayouts = &m_blit_set_layout;
    ci.pPushConstantRanges = &bpcr;
    if (vkCreatePipelineLayout(m_device, &ci, nullptr, &m_blit_layout) != VK_SUCCESS) {
      return fail("vkCreatePipelineLayout (blit) failed.");
    }
    ci.pSetLayouts = &m_tex_set_layout; // palette pass: the copy and its palette in a texture set
    if (vkCreatePipelineLayout(m_device, &ci, nullptr, &m_palette_layout) != VK_SUCCESS) {
      return fail("vkCreatePipelineLayout (palette) failed.");
    }
  }

  // Samplers: one per (wrap_s, wrap_t) pair, linear filtering; plus a clamped one for the EFB.
  for (std::uint32_t i = 0; i < 9u; ++i) {
    VkSamplerCreateInfo si{};
    si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    si.magFilter = VK_FILTER_LINEAR;
    si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = address_mode(i % 3u);
    si.addressModeV = address_mode(i / 3u);
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = 0.0f;
    if (vkCreateSampler(m_device, &si, nullptr, &m_wrap_samplers[i]) != VK_SUCCESS) {
      return fail("vkCreateSampler failed.");
    }
    if (i == 0u && vkCreateSampler(m_device, &si, nullptr, &m_linear_clamp) != VK_SUCCESS) {
      return fail("vkCreateSampler failed.");
    }
    if (i == 0u) {
      si.magFilter = VK_FILTER_NEAREST;
      si.minFilter = VK_FILTER_NEAREST;
      if (vkCreateSampler(m_device, &si, nullptr, &m_nearest_clamp) != VK_SUCCESS) {
        return fail("vkCreateSampler failed.");
      }
      si.magFilter = VK_FILTER_LINEAR;
      si.minFilter = VK_FILTER_LINEAR;
    }
  }

  // EFB targets and a 1x1 white texture for unbound maps.
  m_efb_scale = m_requested_scale.load(std::memory_order_relaxed);
  m_efb_width = 640u * m_efb_scale;
  m_efb_height = 528u * m_efb_scale;
  if (!create_image(kEfbColorFormat, m_efb_width, m_efb_height,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                    VK_IMAGE_ASPECT_COLOR_BIT, m_efb_color) ||
      !create_image(kEfbDepthFormat, m_efb_width, m_efb_height,
                    VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                    VK_IMAGE_ASPECT_DEPTH_BIT, m_efb_depth) ||
      !create_image(kEfbColorFormat, 1u, 1u, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    VK_IMAGE_ASPECT_COLOR_BIT, m_white)) {
    return fail("Failed to create the EFB images.");
  }

  // Descriptor pools: a static one (EFB blit source), one per frame slot (TEV + texture sets).
  {
    VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3};
    VkDescriptorPoolCreateInfo ci{};
    ci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    ci.maxSets = 3; // EFB colour, EFB depth, VR desktop mirror
    ci.poolSizeCount = 1;
    ci.pPoolSizes = &size;
    if (vkCreateDescriptorPool(m_device, &ci, nullptr, &m_static_pool) != VK_SUCCESS) {
      return fail("vkCreateDescriptorPool failed.");
    }
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = m_static_pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &m_blit_set_layout;
    if (vkAllocateDescriptorSets(m_device, &ai, &m_efb_set) != VK_SUCCESS) {
      return fail("vkAllocateDescriptorSets failed.");
    }
    VkDescriptorImageInfo ii{m_linear_clamp, m_efb_color.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = m_efb_set;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    vkUpdateDescriptorSets(m_device, 1, &w, 0, nullptr);
    if (vkAllocateDescriptorSets(m_device, &ai, &m_efb_depth_set) != VK_SUCCESS) {
      return fail("vkAllocateDescriptorSets failed.");
    }
    VkDescriptorImageInfo di{m_nearest_clamp, m_efb_depth.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    w.dstSet = m_efb_depth_set;
    w.pImageInfo = &di;
    vkUpdateDescriptorSets(m_device, 1, &w, 0, nullptr);

    const VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 8},
                                           {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kMaxTexSets * 8u}};
    ci.maxSets = kMaxTexSets + 4u;
    ci.poolSizeCount = 2;
    ci.pPoolSizes = sizes;
    for (Slot& slot : m_slots) {
      if (vkCreateDescriptorPool(m_device, &ci, nullptr, &slot.pool) != VK_SUCCESS) {
        return fail("vkCreateDescriptorPool failed.");
      }
    }
  }

  m_copy_pipeline = create_blit_pipeline(kEfbColorFormat);
  m_present_pipeline = create_blit_pipeline(m_swapchain_format);
  m_palette_pipeline = create_blit_pipeline(kEfbColorFormat, m_palette_frag, m_palette_layout);
  if (!m_copy_pipeline || !m_present_pipeline || !m_palette_pipeline || !gx_pipeline(0u)) {
    return fail("vkCreateGraphicsPipelines failed for GxVulkanRenderer.");
  }

  MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan,
               "Initialized GxVulkanRenderer (EFB {}x{}, TEV in shaders, GPU EFB copies)", m_efb_width, m_efb_height);
  return true;
}

bool GxVulkanRenderer::create_image(VkFormat format, std::uint32_t w, std::uint32_t h, VkImageUsageFlags usage,
                                    VkImageAspectFlags aspect, GpuImage& out, std::uint32_t levels) {
  VkImageCreateInfo ici{};
  ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
  ici.imageType = VK_IMAGE_TYPE_2D;
  ici.format = format;
  ici.extent = {std::max(w, 1u), std::max(h, 1u), 1u};
  ici.mipLevels = std::max(levels, 1u);
  ici.arrayLayers = 1;
  ici.samples = VK_SAMPLE_COUNT_1_BIT;
  ici.tiling = VK_IMAGE_TILING_OPTIMAL;
  ici.usage = usage;
  ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  VmaAllocationCreateInfo aci{};
  aci.usage = VMA_MEMORY_USAGE_AUTO;
  if (vmaCreateImage(m_vma, &ici, &aci, &out.image, &out.alloc, nullptr) != VK_SUCCESS) {
    out = {};
    return false;
  }
  VkImageViewCreateInfo vci{};
  vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
  vci.image = out.image;
  vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
  vci.format = format;
  vci.subresourceRange = {aspect, 0, std::max(levels, 1u), 0, 1};
  if (vkCreateImageView(m_device, &vci, nullptr, &out.view) != VK_SUCCESS) {
    vmaDestroyImage(m_vma, out.image, out.alloc);
    out = {};
    return false;
  }
  out.width = std::max(w, 1u);
  out.height = std::max(h, 1u);
  return true;
}

VkSampler GxVulkanRenderer::texture_sampler(std::uint8_t wrap, std::uint32_t mode0, std::uint32_t mode1) {
  // TX_SETMODE0: bit 4 mag filter (linear), bits 5-7 min filter (0 near, 1 near/mip near,
  // 2 near/mip linear, 4 linear, 5 linear/mip near, 6 linear/mip linear), bits 9-16 LOD bias
  // (s2.5). TX_SETMODE1: bits 0-7 min LOD, 8-15 max LOD (u4.4). Following Dolphin
  // VideoCommon/SamplerCommon.h and TextureCacheBase.cpp (GPL-2.0-or-later).
  const std::uint32_t ws = std::min<std::uint32_t>(wrap & 3u, 2u);
  const std::uint32_t wt = std::min<std::uint32_t>((wrap >> 2) & 3u, 2u);
  const std::uint32_t mag = (mode0 >> 4) & 1u;
  const std::uint32_t min = (mode0 >> 5) & 7u;
  const bool mips = (min & 3u) != 0u;
  const std::uint32_t bias = mips ? (mode0 >> 9) & 0xFFu : 0u;
  const std::uint32_t lods = mips ? mode1 & 0xFFFFu : 0u;
  const std::uint64_t key = static_cast<std::uint64_t>(ws | (wt << 2) | (mag << 4) | (min << 5) | (bias << 8)) |
                            (static_cast<std::uint64_t>(lods) << 16);
  if (const auto it = m_samplers.find(key); it != m_samplers.end()) {
    return it->second;
  }
  VkSamplerCreateInfo si{};
  si.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
  si.magFilter = mag != 0u ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  si.minFilter = (min & 4u) != 0u ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
  si.mipmapMode = (min & 3u) == 2u ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
  si.addressModeU = address_mode(ws);
  si.addressModeV = address_mode(wt);
  si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  if (mips) {
    const float lod_bias = static_cast<float>(static_cast<std::int8_t>(bias)) / 32.0f;
    si.mipLodBias = std::clamp(lod_bias, -m_max_lod_bias, m_max_lod_bias);
    si.minLod = static_cast<float>(lods & 0xFFu) / 16.0f;
    si.maxLod = std::max(si.minLod, static_cast<float>((lods >> 8) & 0xFFu) / 16.0f);
  }
  VkSampler s = VK_NULL_HANDLE;
  if (vkCreateSampler(m_device, &si, nullptr, &s) != VK_SUCCESS) {
    return m_wrap_samplers[ws + wt * 3u];
  }
  m_samplers.emplace(key, s);
  return s;
}

void GxVulkanRenderer::destroy_image(GpuImage& img) {
  if (img.view != VK_NULL_HANDLE) {
    vkDestroyImageView(m_device, img.view, nullptr);
  }
  if (img.image != VK_NULL_HANDLE) {
    vmaDestroyImage(m_vma, img.image, img.alloc);
  }
  img = {};
}

bool GxVulkanRenderer::ensure_buffer(GpuBuffer& buf, VkDeviceSize size, VkBufferUsageFlags usage, bool readback) {
  if (buf.buffer != VK_NULL_HANDLE && buf.size >= size) {
    return true;
  }
  destroy_buffer(buf); // the slot's fence has signalled: nothing in flight uses it
  VkDeviceSize cap = 1u << 20;
  while (cap < size) {
    cap *= 2u;
  }
  VkBufferCreateInfo bci{};
  bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bci.size = cap;
  bci.usage = usage;
  VmaAllocationCreateInfo aci{};
  aci.usage = VMA_MEMORY_USAGE_AUTO;
  aci.flags = (readback ? VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT : VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT) |
              VMA_ALLOCATION_CREATE_MAPPED_BIT;
  VmaAllocationInfo info{};
  if (vmaCreateBuffer(m_vma, &bci, &aci, &buf.buffer, &buf.alloc, &info) != VK_SUCCESS) {
    buf = {};
    return false;
  }
  buf.mapped = info.pMappedData;
  buf.size = cap;
  return true;
}

void GxVulkanRenderer::destroy_buffer(GpuBuffer& buf) {
  if (buf.buffer != VK_NULL_HANDLE) {
    vmaDestroyBuffer(m_vma, buf.buffer, buf.alloc);
  }
  buf = {};
}

VkPipeline GxVulkanRenderer::create_blit_pipeline(VkFormat color_format, VkShaderModule frag,
                                                  VkPipelineLayout layout) {
  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stages[0].module = m_blit_vert;
  stages[0].pName = "main";
  stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  stages[1].module = frag != VK_NULL_HANDLE ? frag : m_blit_frag;
  stages[1].pName = "main";
  VkPipelineVertexInputStateCreateInfo vi{};
  vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
  VkPipelineInputAssemblyStateCreateInfo ia{};
  ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo vp{};
  vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  vp.viewportCount = 1;
  vp.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{};
  rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
  rs.polygonMode = VK_POLYGON_MODE_FILL;
  rs.cullMode = VK_CULL_MODE_NONE;
  rs.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo ms{};
  ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineColorBlendAttachmentState att{};
  att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT |
                       VK_COLOR_COMPONENT_A_BIT;
  VkPipelineColorBlendStateCreateInfo cb{};
  cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  cb.attachmentCount = 1;
  cb.pAttachments = &att;
  const VkDynamicState dyn_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dyn{};
  dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dyn.dynamicStateCount = 2;
  dyn.pDynamicStates = dyn_states;
  VkPipelineRenderingCreateInfo rendering{};
  rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachmentFormats = &color_format;
  VkGraphicsPipelineCreateInfo gpci{};
  gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  gpci.pNext = &rendering;
  gpci.stageCount = 2;
  gpci.pStages = stages;
  gpci.pVertexInputState = &vi;
  gpci.pInputAssemblyState = &ia;
  gpci.pViewportState = &vp;
  gpci.pRasterizationState = &rs;
  gpci.pMultisampleState = &ms;
  gpci.pColorBlendState = &cb;
  gpci.pDynamicState = &dyn;
  gpci.layout = layout != VK_NULL_HANDLE ? layout : m_blit_layout;
  VkPipeline pipe = VK_NULL_HANDLE;
  if (vkCreateGraphicsPipelines(m_device, m_pipeline_cache, 1, &gpci, nullptr, &pipe) != VK_SUCCESS) {
    return VK_NULL_HANDLE;
  }
  return pipe;
}

// Pipelines differ by blend mode (key: bit 0 enable, bits 1..3 source, 4..6 destination),
// topology (bits 8..9: triangles, lines, points) and whether the alpha test can fail
// (kAlphaTestKeyBit); depth test/write/compare are dynamic state.
VkPipeline GxVulkanRenderer::gx_pipeline(std::uint32_t blend_key) {
  if (const auto it = m_gx_pipelines.find(blend_key); it != m_gx_pipelines.end()) {
    return it->second;
  }
  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stages[0].module = m_gx_vert;
  stages[0].pName = "main";
  stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  const bool dual = (blend_key & kDualSourceKeyBit) != 0u && m_gx_frag_dual != VK_NULL_HANDLE;
  stages[1].module = dual ? m_gx_frag_dual : m_gx_frag;
  stages[1].pName = "main";
  // gx.frag constant_id 0: whether the alpha test can fail (and the shader needs `discard`).
  const VkBool32 alpha_test = (blend_key & kAlphaTestKeyBit) != 0u ? VK_TRUE : VK_FALSE;
  const VkSpecializationMapEntry spec_entry{0u, 0u, sizeof(VkBool32)};
  VkSpecializationInfo spec{};
  spec.mapEntryCount = 1u;
  spec.pMapEntries = &spec_entry;
  spec.dataSize = sizeof(alpha_test);
  spec.pData = &alpha_test;
  stages[1].pSpecializationInfo = &spec;

  VkVertexInputBindingDescription binding{0, sizeof(GpuVertex), VK_VERTEX_INPUT_RATE_VERTEX};
  VkVertexInputAttributeDescription attrs[9]{};
  attrs[0] = {0, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<std::uint32_t>(offsetof(GpuVertex, pos))};
  attrs[1] = {1, 0, VK_FORMAT_R32G32B32_SFLOAT, static_cast<std::uint32_t>(offsetof(GpuVertex, nrm))};
  attrs[2] = {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, static_cast<std::uint32_t>(offsetof(GpuVertex, clr0))};
  attrs[3] = {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, static_cast<std::uint32_t>(offsetof(GpuVertex, clr1))};
  for (std::uint32_t i = 0; i < 4u; ++i) {
    attrs[4 + i] = {4 + i, 0, VK_FORMAT_R32G32B32A32_SFLOAT,
                    static_cast<std::uint32_t>(offsetof(GpuVertex, tex) + i * 4u * sizeof(float))};
  }
  attrs[8] = {8, 0, VK_FORMAT_R32G32B32_UINT, static_cast<std::uint32_t>(offsetof(GpuVertex, slots))};
  VkPipelineVertexInputStateCreateInfo vi{};
  vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
  vi.vertexBindingDescriptionCount = 1;
  vi.pVertexBindingDescriptions = &binding;
  vi.vertexAttributeDescriptionCount = 9;
  vi.pVertexAttributeDescriptions = attrs;
  VkPipelineInputAssemblyStateCreateInfo ia{};
  ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
  const std::uint32_t topology = (blend_key >> 8) & 3u;
  ia.topology = topology == 1u   ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                : topology == 2u ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST
                                 : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
  VkPipelineViewportStateCreateInfo vp{};
  vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
  vp.viewportCount = 1;
  vp.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{};
  rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
  rs.polygonMode = VK_POLYGON_MODE_FILL;
  rs.cullMode = VK_CULL_MODE_NONE;
  rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  rs.lineWidth = 1.0f;
  // GX clamps screen depth to 24 bits instead of clipping at the far plane (gx.vert).
  rs.depthClampEnable = m_depth_clamp ? VK_TRUE : VK_FALSE;
  VkPipelineMultisampleStateCreateInfo ms{};
  ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkPipelineDepthStencilStateCreateInfo ds{};
  ds.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
  ds.depthTestEnable = VK_TRUE;
  ds.depthWriteEnable = VK_TRUE;
  ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
  VkPipelineColorBlendAttachmentState att{};
  // PE state from pe_pipeline_key. The EFB alpha channel is written only when the EFB format has
  // alpha (RGBA6_Z24); blend factors reading destination alpha read one otherwise.
  const bool sub = (blend_key & (1u << 16)) != 0u;
  att.blendEnable = (blend_key & 1u) != 0u ? VK_TRUE : VK_FALSE;
  att.srcColorBlendFactor = blend_factor((blend_key >> 1) & 7u, true);
  att.dstColorBlendFactor = blend_factor((blend_key >> 4) & 7u, false);
  att.colorBlendOp = sub ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
  att.srcAlphaBlendFactor = blend_factor((blend_key >> 10) & 7u, true);
  att.dstAlphaBlendFactor = blend_factor((blend_key >> 13) & 7u, false);
  att.alphaBlendOp = att.colorBlendOp;
  if (dual) {
    // Source alpha in the color factors is the fragment's (output 1); output 0 carries the
    // constant destination alpha, which the alpha factors (ONE / ZERO) write as is.
    auto src1 = [](VkBlendFactor f) {
      return f == VK_BLEND_FACTOR_SRC_ALPHA             ? VK_BLEND_FACTOR_SRC1_ALPHA
             : f == VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA ? VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA
                                                        : f;
    };
    att.srcColorBlendFactor = src1(att.srcColorBlendFactor);
    att.dstColorBlendFactor = src1(att.dstColorBlendFactor);
  }
  att.colorWriteMask = ((blend_key & (1u << 22)) != 0u
                            ? VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT
                            : 0u) |
                       ((blend_key & (1u << 23)) != 0u ? VK_COLOR_COMPONENT_A_BIT : 0u);
  VkPipelineColorBlendStateCreateInfo cb{};
  cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  if ((blend_key & (1u << 17)) != 0u) {
    cb.logicOpEnable = VK_TRUE; // GX logic op numbering matches VkLogicOp
    cb.logicOp = static_cast<VkLogicOp>((blend_key >> 18) & 0xFu);
  }
  cb.attachmentCount = 1;
  cb.pAttachments = &att;
  const VkDynamicState dyn_states[5] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
                                        VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
                                        VK_DYNAMIC_STATE_DEPTH_COMPARE_OP};
  VkPipelineDynamicStateCreateInfo dyn{};
  dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dyn.dynamicStateCount = 5;
  dyn.pDynamicStates = dyn_states;
  const VkFormat color_format = kEfbColorFormat;
  VkPipelineRenderingCreateInfo rendering{};
  rendering.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
  rendering.colorAttachmentCount = 1;
  rendering.pColorAttachmentFormats = &color_format;
  rendering.depthAttachmentFormat = kEfbDepthFormat;
  VkGraphicsPipelineCreateInfo gpci{};
  gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  gpci.pNext = &rendering;
  gpci.stageCount = 2;
  gpci.pStages = stages;
  gpci.pVertexInputState = &vi;
  gpci.pInputAssemblyState = &ia;
  gpci.pViewportState = &vp;
  gpci.pRasterizationState = &rs;
  gpci.pMultisampleState = &ms;
  gpci.pDepthStencilState = &ds;
  gpci.pColorBlendState = &cb;
  gpci.pDynamicState = &dyn;
  gpci.layout = m_gx_layout;
  VkPipeline pipe = VK_NULL_HANDLE;
  if (vkCreateGraphicsPipelines(m_device, m_pipeline_cache, 1, &gpci, nullptr, &pipe) != VK_SUCCESS) {
    MPT_LOG_FIRST(mpt::diag::LogCategory::Vulkan, mpt::diag::LogLevel::Error, "gx_pipeline_fail", blend_key,
                  "GX pipeline creation failed (blend key 0x{:X})", blend_key);
    return VK_NULL_HANDLE;
  }
  if (dual) {
    MPT_LOG_FIRST(mpt::diag::LogCategory::Vulkan, mpt::diag::LogLevel::Info, "gx_dual_source", 0u,
                  "Dual-source blending for constant destination alpha (pipeline key 0x{:X})", blend_key);
  }
  m_gx_pipelines.emplace(blend_key, pipe);
  return pipe;
}

void GxVulkanRenderer::shutdown(VkContext& vk) {
  stop_build_thread();
  VkDevice dev = (m_device != VK_NULL_HANDLE) ? m_device : vk.device();
  if (dev == VK_NULL_HANDLE) {
    return;
  }
  m_device = dev;
  if (!m_vma) {
    m_vma = vk.allocator();
  }
  vkDeviceWaitIdle(dev);
  for (auto& [key, pipe] : m_gx_pipelines) {
    vkDestroyPipeline(dev, pipe, nullptr);
  }
  m_gx_pipelines.clear();
  for (auto& [fmt, pipe] : m_eye_pipelines) {
    vkDestroyPipeline(dev, pipe, nullptr);
  }
  m_eye_pipelines.clear();
  for (GpuImage& img : m_preview_images) {
    if (img.image != VK_NULL_HANDLE) {
      destroy_image(img);
    }
  }
  if (m_mirror.image != VK_NULL_HANDLE) {
    destroy_image(m_mirror);
  }
  m_mirror_set = VK_NULL_HANDLE; // freed with the static pool
  m_mirror_ready = false;
  destroy_buffer(m_preview_readback);
  m_last_frame.reset();
  m_stereo = {};
  for (VkPipeline* p : {&m_copy_pipeline, &m_present_pipeline, &m_palette_pipeline}) {
    if (*p != VK_NULL_HANDLE) {
      vkDestroyPipeline(dev, *p, nullptr);
      *p = VK_NULL_HANDLE;
    }
  }
  for (VkPipelineLayout* l : {&m_gx_layout, &m_blit_layout, &m_palette_layout}) {
    if (*l != VK_NULL_HANDLE) {
      vkDestroyPipelineLayout(dev, *l, nullptr);
      *l = VK_NULL_HANDLE;
    }
  }
  for (VkDescriptorSetLayout* l : {&m_tev_set_layout, &m_tex_set_layout, &m_blit_set_layout}) {
    if (*l != VK_NULL_HANDLE) {
      vkDestroyDescriptorSetLayout(dev, *l, nullptr);
      *l = VK_NULL_HANDLE;
    }
  }
  for (VkShaderModule* m : {&m_gx_vert, &m_gx_frag, &m_gx_frag_dual, &m_blit_vert, &m_blit_frag, &m_palette_frag}) {
    if (*m != VK_NULL_HANDLE) {
      vkDestroyShaderModule(dev, *m, nullptr);
      *m = VK_NULL_HANDLE;
    }
  }
  for (VkSampler& s : m_wrap_samplers) {
    if (s != VK_NULL_HANDLE) {
      vkDestroySampler(dev, s, nullptr);
      s = VK_NULL_HANDLE;
    }
  }
  for (auto& [key, s] : m_samplers) {
    vkDestroySampler(dev, s, nullptr);
  }
  m_samplers.clear();
  if (m_linear_clamp != VK_NULL_HANDLE) {
    vkDestroySampler(dev, m_linear_clamp, nullptr);
    m_linear_clamp = VK_NULL_HANDLE;
  }
  if (m_nearest_clamp != VK_NULL_HANDLE) {
    vkDestroySampler(dev, m_nearest_clamp, nullptr);
    m_nearest_clamp = VK_NULL_HANDLE;
  }
  if (m_static_pool != VK_NULL_HANDLE) {
    vkDestroyDescriptorPool(dev, m_static_pool, nullptr);
    m_static_pool = VK_NULL_HANDLE;
    m_efb_set = VK_NULL_HANDLE;
    m_efb_depth_set = VK_NULL_HANDLE;
  }
  if (m_vma) {
    for (Slot& slot : m_slots) {
      destroy_buffer(slot.vertices);
      destroy_buffer(slot.tevs);
      destroy_buffer(slot.xf);
      destroy_buffer(slot.staging);
      destroy_buffer(slot.copy_readback);
      slot.readbacks.clear();
      destroy_buffer(m_readback);
      if (slot.pool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(dev, slot.pool, nullptr);
        slot.pool = VK_NULL_HANDLE;
      }
    }
    for (auto& [hash, img] : m_textures) {
      destroy_image(img);
    }
    m_textures.clear();
    for (auto& [addr, img] : m_copy_images) {
      destroy_image(img);
    }
    m_copy_images.clear();
    for (auto& [key, p] : m_palette_images) {
      destroy_image(p.image);
    }
    m_palette_images.clear();
    for (auto& [frame, img] : m_graveyard) {
      destroy_image(img);
    }
    m_graveyard.clear();
    destroy_image(m_efb_color);
    destroy_image(m_efb_depth);
    destroy_image(m_white);
  }
  m_efb_ready = false;
  m_device = VK_NULL_HANDLE;
  m_vma = nullptr;
}

std::shared_ptr<GxVulkanRenderer::Frame> GxVulkanRenderer::build_frame(const mpt::gx::GxFrameSnapshot& snap) const {
  auto frame = std::make_shared<Frame>();
  frame->clear_color = snap.clear_color;
  frame->host_tag = snap.host_tag;
  frame->efb_space = snap.efb_space;
  frame->xfb_rect = snap.efb_space ? snap.xfb_rect
                                   : std::array<float, 4>{0.0f, 0.0f, mpt::gx::GxFifoProcessor::kEfbWidth,
                                                          mpt::gx::GxFifoProcessor::kEfbHeight};
  frame->textures.reserve(snap.textures.size());
  for (const auto& t : snap.textures) {
    TexRef r;
    r.hash = t.hash;
    r.width = t.data_width(); // pixel size (an HD replacement can be larger than the GX size)
    r.height = t.data_height();
    r.address = t.address;
    r.efb_copy = t.format == mpt::gx::kGxFormatGpuEfbCopy;
    r.levels = std::max(t.levels, 1u);
    r.pixel_format = t.pixel_format;
    r.pixels = t.pixels;
    if (r.efb_copy && t.palette >= 0 && static_cast<std::size_t>(t.palette) < snap.textures.size()) {
      r.palette = t.palette;
      r.palette_hash = snap.textures[static_cast<std::size_t>(t.palette)].hash;
      r.palette_bits = t.palette_bits;
    }
    frame->textures.push_back(std::move(r));
  }
  frame->tevs.reserve(snap.tev_states.size());
  for (const auto& st : snap.tev_states) {
    GpuTev g{};
    std::uint32_t mask = 0;
    for (std::uint32_t m = 0; m < 8u; ++m) {
      if (st.texture[m] >= 0 && static_cast<std::size_t>(st.texture[m]) < snap.textures.size()) {
        mask |= 1u << m;
        const auto& t = snap.textures[static_cast<std::size_t>(st.texture[m])];
        g.dims[m] = (t.width & 0xFFFFu) | (t.height << 16);
      }
    }
    g.hdr[0] = st.num_stages;
    g.hdr[1] = st.alpha_compare;
    g.hdr[2] = mask;
    std::copy(st.color_env.begin(), st.color_env.end(), g.cenv);
    std::copy(st.alpha_env.begin(), st.alpha_env.end(), g.aenv);
    std::copy(st.order.begin(), st.order.end(), g.order);
    std::copy(st.ksel.begin(), st.ksel.end(), g.ksel);
    for (std::size_t i = 0; i < 4u; ++i) {
      for (std::size_t k = 0; k < 4u; ++k) {
        g.regs[i * 4u + k] = st.regs[i][k];
        g.konst[i * 4u + k] = st.konst[i][k];
      }
    }
    std::copy(st.ind_cmd.begin(), st.ind_cmd.end(), g.icmd);
    std::copy(st.ind_mtx.begin(), st.ind_mtx.end(), g.imtx);
    g.iref[0] = st.ind_scale[0];
    g.iref[1] = st.ind_scale[1];
    g.iref[2] = st.ind_ref;
    g.iref[3] = st.num_ind_stages;
    frame->tevs.push_back(g);
  }

  // GPU transform: raw vertices and their records go to gx.vert as they are. Otherwise the CPU
  // transformed them, and every draw uses the pass-through state.
  const bool gpu_xf = !snap.raw_vertices.empty() && !snap.xf_data.empty();
  const std::size_t vertex_total = gpu_xf ? snap.raw_vertices.size() : snap.vertices.size();
  const bool have_tc = gpu_xf || snap.texcoords.size() == snap.vertices.size();
  if (gpu_xf) {
    frame->xf_data = std::make_shared<const std::vector<std::uint32_t>>(snap.xf_data);
  }
  auto push_vertex = [&](std::uint32_t i) {
    GpuVertex g{};
    if (gpu_xf) {
      std::memcpy(&g, &snap.raw_vertices[i], sizeof(GpuVertex));
      frame->vertices.push_back(g);
      return;
    }
    const auto& v = snap.vertices[i];
    std::copy(v.pos.begin(), v.pos.end(), g.pos);
    std::copy(v.color.begin(), v.color.end(), g.clr0);
    std::copy(v.color1.begin(), v.color1.end(), g.clr1);
    if (snap.texcoords.size() == snap.vertices.size()) {
      std::copy(snap.texcoords[i].begin(), snap.texcoords[i].end(), g.tex);
    } else {
      g.tex[0] = v.uv[0];
      g.tex[1] = v.uv[1];
    }
    frame->vertices.push_back(g);
  };

  frame->vertices.reserve(vertex_total * 2u);
  frame->draws.reserve(snap.batches.size());
  std::size_t next_copy = 0;
  auto flush_copies = [&](std::size_t batch_index) {
    while (next_copy < snap.efb_copies.size() && snap.efb_copies[next_copy].batch_end <= batch_index) {
      frame->copies.push_back({static_cast<std::uint32_t>(frame->draws.size()), snap.efb_copies[next_copy]});
      ++next_copy;
    }
  };
  for (std::size_t bi = 0; bi < snap.batches.size(); ++bi) {
    flush_copies(bi);
    const auto& batch = snap.batches[bi];
    if (batch.first_vertex + batch.vertex_count > vertex_total ||
        (gpu_xf && (batch.xf_state + mpt::gx::gx_xf::kStateWords > snap.xf_data.size() ||
                    batch.mtx_table >= snap.xf_data.size()))) {
      continue;
    }
    const std::uint32_t out_first = static_cast<std::uint32_t>(frame->vertices.size());
    const std::uint32_t base = batch.first_vertex;
    const std::uint32_t cnt = batch.vertex_count;
    switch (batch.primitive) {
    case 0x90u: // TRIANGLES
      for (std::uint32_t t = 0; t + 2u < cnt; t += 3u) {
        push_vertex(base + t);
        push_vertex(base + t + 1u);
        push_vertex(base + t + 2u);
      }
      break;
    case 0x98u: // TRIANGLESTRIP
      for (std::uint32_t i = 2; i < cnt; ++i) {
        if ((i & 1u) == 0u) {
          push_vertex(base + i - 2u);
          push_vertex(base + i - 1u);
        } else {
          push_vertex(base + i - 1u);
          push_vertex(base + i - 2u);
        }
        push_vertex(base + i);
      }
      break;
    case 0xA0u: // TRIANGLEFAN
      for (std::uint32_t i = 2; i < cnt; ++i) {
        push_vertex(base);
        push_vertex(base + i - 1u);
        push_vertex(base + i);
      }
      break;
    case 0x80u: // QUADS
    case 0x88u: // QUADS_2
      for (std::uint32_t q = 0; q + 3u < cnt; q += 4u) {
        push_vertex(base + q);
        push_vertex(base + q + 1u);
        push_vertex(base + q + 2u);
        push_vertex(base + q);
        push_vertex(base + q + 2u);
        push_vertex(base + q + 3u);
      }
      break;
    case 0xA8u: // LINES
      for (std::uint32_t l = 0; l + 1u < cnt; l += 2u) {
        push_vertex(base + l);
        push_vertex(base + l + 1u);
      }
      break;
    case 0xB0u: // LINESTRIP
      for (std::uint32_t i = 1; i < cnt; ++i) {
        push_vertex(base + i - 1u);
        push_vertex(base + i);
      }
      break;
    case 0xB8u: // POINTS
      for (std::uint32_t i = 0; i < cnt; ++i) {
        push_vertex(base + i);
      }
      break;
    default:
      break;
    }
    const std::uint32_t out_count = static_cast<std::uint32_t>(frame->vertices.size()) - out_first;
    if (out_count == 0u) {
      continue;
    }
    Draw d;
    d.first = out_first;
    d.count = out_count;
    d.mvp = batch.mvp;
    if (gpu_xf) {
      d.xf_state = batch.xf_state;
      d.mtx_table = batch.mtx_table;
      mpt::gx::smooth::DrawRef ref;
      if ((snap.xf_data[batch.xf_state] & 1u) == 0u && batch.mtx_table + mpt::gx::gx_xf::kTableHeader <= snap.xf_data.size()) {
        ref.key = mpt::gx::smooth::draw_key(batch.primitive, &snap.raw_vertices[base], cnt, &snap.xf_data[batch.mtx_table]);
      }
      ref.table = batch.mtx_table;
      ref.mvp = batch.mvp;
      frame->refs.push_back(ref);
    }
    d.z_enable = batch.z_enable;
    d.z_func = batch.z_func;
    d.z_update = batch.z_update;
    d.fog = batch.fog;
    d.clip_z = batch.clip_z;
    d.scissor = batch.scissor;
    d.blend_key = pe_pipeline_key(batch, m_logic_op);
    if ((batch.cmode1 & (1u << 8)) != 0u && batch.pixel_format == 1u && (batch.cmode0 & (1u << 4)) != 0u) {
      // Constant destination alpha (BP 0x42): the EFB alpha gets the constant, while blending keeps
      // the fragment's alpha (pe_pipeline_key writes alpha with factors ONE/ZERO). The shader can
      // replace the output alpha unless the color factors read source alpha (GX 4/5), which needs
      // dual-source blending as in Dolphin (logged once).
      const std::uint32_t cm = batch.cmode0;
      const std::uint32_t sf = (cm >> 8) & 7u, df = (cm >> 5) & 7u;
      const bool reads_src_alpha = (cm & 1u) != 0u && (cm & (1u << 11)) == 0u &&
                                   (sf == 4u || sf == 5u || df == 4u || df == 5u);
      if (!reads_src_alpha) {
        d.dst_alpha = 0x100u | (batch.cmode1 & 0xFFu);
      } else if (m_dual_src_blend) {
        d.dst_alpha = 0x100u | (batch.cmode1 & 0xFFu);
        d.blend_key |= kDualSourceKeyBit;
      } else {
        MPT_LOG_FIRST(mpt::diag::LogCategory::Vulkan, mpt::diag::LogLevel::Info, "gx_const_dst_alpha", 0u,
                      "Constant destination alpha with source-alpha blending (BP 0x42 = 0x{:06X}) needs "
                      "dual-source blending; alpha keeps the fragment's",
                      batch.cmode1);
      }
    }
    if (batch.primitive == 0xA8u || batch.primitive == 0xB0u) {
      d.blend_key |= 1u << 8;
    } else if (batch.primitive == 0xB8u) {
      d.blend_key |= 2u << 8;
    }
    if (batch.tev >= 0 && static_cast<std::size_t>(batch.tev) < snap.tev_states.size() && have_tc) {
      const auto& st = snap.tev_states[static_cast<std::size_t>(batch.tev)];
      d.tev = static_cast<std::uint32_t>(batch.tev);
      if (!alpha_test_always_passes(st.alpha_compare)) {
        d.blend_key |= kAlphaTestKeyBit;
      }
      for (std::size_t m = 0; m < 8u; ++m) {
        d.tex[m] = st.texture[m] < static_cast<std::int32_t>(snap.textures.size()) ? st.texture[m] : -1;
        d.wrap[m] = static_cast<std::uint8_t>((st.wrap_s[m] & 3u) | ((st.wrap_t[m] & 3u) << 2));
        d.mode0[m] = st.tex_mode0[m];
        d.mode1[m] = st.tex_mode1[m];
      }
    } else if (batch.texture >= 0 && static_cast<std::size_t>(batch.texture) < snap.textures.size()) {
      d.flags = 1u;
      d.tex[0] = batch.texture;
      d.wrap[0] = static_cast<std::uint8_t>((batch.wrap_s & 3u) | ((batch.wrap_t & 3u) << 2));
      d.mode0[0] = 0x90u; // linear min/mag, no mips
    }
    frame->draws.push_back(d);
  }
  flush_copies(snap.batches.size());
  // Batches cleared away by a copy are still drawn (copies need them); the final clearing copy
  // leaves only what follows it in the EFB, as on hardware.

  // Group draws by (textures, wraps): prepare() writes one texture descriptor set per group.
  struct KeyHash {
    std::size_t operator()(const std::array<std::uint32_t, 8>& k) const noexcept {
      std::uint64_t h = 1469598103934665603ull;
      for (const std::uint32_t v : k) {
        h = (h ^ v) * 1099511628211ull;
      }
      return static_cast<std::size_t>(h);
    }
  };
  std::unordered_map<std::array<std::uint32_t, 8>, std::uint32_t, KeyHash> groups;
  groups.reserve(256);
  for (std::size_t di = 0; di < frame->draws.size(); ++di) {
    Draw& d = frame->draws[di];
    std::array<std::uint32_t, 8> key{};
    for (std::size_t m = 0; m < 8u; ++m) {
      key[m] = (static_cast<std::uint32_t>(d.tex[m] + 1) << 4) | d.wrap[m];
    }
    const auto [it, added] = groups.try_emplace(key, static_cast<std::uint32_t>(frame->set_first_draw.size()));
    if (added) {
      frame->set_first_draw.push_back(static_cast<std::uint32_t>(di));
    }
    d.set_index = it->second;
  }

  // Smooth Motion: pair the draws with the last frame built.
  if (gpu_xf && m_last_built && m_last_built->xf_data && frame->refs.size() == frame->draws.size()) {
    const Frame& prev = *m_last_built;
    const auto match = mpt::gx::smooth::match_frames(prev.refs, *prev.xf_data, frame->refs, *frame->xf_data);
    std::uint32_t paired = 0;
    for (std::size_t di = 0; di < frame->draws.size(); ++di) {
      if (match.prev_table[di] != 0u) {
        frame->draws[di].prev_table = match.prev_table[di];
        frame->draws[di].prev_mvp = prev.refs[static_cast<std::size_t>(match.prev_index[di])].mvp;
        ++paired;
      }
    }
    if (match.cut) {
      m_interp_cuts.fetch_add(1, std::memory_order_relaxed);
    }
    frame->interp = paired != 0u;
    if (frame->interp) {
      frame->prev_xf = prev.xf_data;
    }
  }
  if (gpu_xf && frame->refs.size() == frame->draws.size()) {
    m_last_built = frame;
  } else {
    m_last_built.reset();
  }
  return frame;
}

void GxVulkanRenderer::build_loop() {
  std::unique_lock<std::mutex> lock(m_mutex);
  for (;;) {
    m_build_cv.wait(lock, [this]() { return m_build_stop || !m_pending_snaps.empty(); });
    if (m_build_stop) {
      return;
    }
    auto snap = std::move(m_pending_snaps.front());
    m_pending_snaps.pop_front();
    m_building = true;
    lock.unlock();
    auto frame = build_frame(*snap);
    snap.reset();
    lock.lock();
    m_building = false;
    m_ready_frames.push_back(std::move(frame));
  }
}

void GxVulkanRenderer::stop_build_thread() {
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_build_stop = true;
  }
  m_build_cv.notify_all();
  if (m_build_thread.joinable()) {
    m_build_thread.join();
  }
  std::lock_guard<std::mutex> lock(m_mutex);
  m_pending_snaps.clear();
  m_ready_frames.clear();
  m_building = false;
}

void GxVulkanRenderer::submit_frame(const mpt::gx::GxFrameSnapshot& snap) {
  auto frame = build_frame(snap);
  std::lock_guard<std::mutex> lock(m_mutex);
  m_pending = std::move(frame);
  m_pending_snaps.clear();
  ++m_submitted_frames;
}

void GxVulkanRenderer::submit_frame(mpt::gx::GxFrameSnapshot&& snap) {
  auto owned = std::make_shared<mpt::gx::GxFrameSnapshot>(std::move(snap));
  std::unique_lock<std::mutex> lock(m_mutex);
  if (!m_build_thread.joinable()) {
    m_build_stop = false;
    m_build_thread = std::thread([this]() { build_loop(); });
  }
  // Back-pressure: a frame dropped before it is drawn loses its EFB copies (render-to-texture),
  // which later frames sample. Wait (bounded, so a stalled render thread cannot block the guest)
  // for room: at most kMaxPendingSnaps frames waiting for the render thread, plus the one being
  // converted. On time-out the oldest waiting frame is dropped.
  const auto backlog = [this]() { return m_pending_snaps.size() + (m_building ? 1u : 0u) + m_ready_frames.size(); };
  m_taken_cv.wait_for(lock, std::chrono::milliseconds(100),
                      [&]() { return backlog() <= kMaxPendingSnaps && !m_pending; });
  if (backlog() > kMaxPendingSnaps || m_pending) {
    m_dropped.fetch_add(1, std::memory_order_relaxed);
    if (!m_ready_frames.empty()) {
      m_ready_frames.pop_front();
    } else if (!m_pending_snaps.empty()) {
      m_pending_snaps.pop_front();
    }
  }
  m_pending_snaps.push_back(std::move(owned));
  m_pending.reset();
  ++m_submitted_frames;
  lock.unlock();
  m_build_cv.notify_one();
}

void GxVulkanRenderer::begin_efb(VkCommandBuffer cmd, bool clear, const std::array<float, 4>& color) {
  VkRenderingAttachmentInfo color_att{};
  color_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  color_att.imageView = m_efb_color.view;
  color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  color_att.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
  color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  color_att.clearValue.color = {{color[0], color[1], color[2], 1.0f}};
  VkRenderingAttachmentInfo depth_att{};
  depth_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  depth_att.imageView = m_efb_depth.view;
  depth_att.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
  depth_att.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD;
  depth_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  depth_att.clearValue.depthStencil = {1.0f, 0u};
  VkRenderingInfo ri{};
  ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
  ri.renderArea = {{0, 0}, {m_efb_width, m_efb_height}};
  ri.layerCount = 1;
  ri.colorAttachmentCount = 1;
  ri.pColorAttachments = &color_att;
  ri.pDepthAttachment = &depth_att;
  vkCmdBeginRendering(cmd, &ri);
  VkViewport vp{0.0f, 0.0f, static_cast<float>(m_efb_width), static_cast<float>(m_efb_height), 0.0f, 1.0f};
  vkCmdSetViewport(cmd, 0, 1, &vp);
  VkRect2D sc{{0, 0}, {m_efb_width, m_efb_height}};
  vkCmdSetScissor(cmd, 0, 1, &sc);
}

// A copy read as C4/C8: its stored values through the palette into the derived image the draws
// sample (outside any EFB rendering; the copy image is in shader-read layout).
void GxVulkanRenderer::apply_palette(VkCommandBuffer cmd, Slot& slot, const PaletteKey& key, VkImageView palette_view,
                                     std::uint8_t bits) {
  const auto src = m_copy_images.find(key.first);
  const auto dst_it = m_palette_images.find(key);
  if (src == m_copy_images.end() || dst_it == m_palette_images.end()) {
    return;
  }
  GpuImage& dst = dst_it->second.image;
  VkDescriptorSetAllocateInfo ai{};
  ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
  ai.descriptorPool = slot.pool;
  ai.descriptorSetCount = 1;
  ai.pSetLayouts = &m_tex_set_layout;
  VkDescriptorSet set = VK_NULL_HANDLE;
  if (vkAllocateDescriptorSets(m_device, &ai, &set) != VK_SUCCESS) {
    return;
  }
  std::array<VkDescriptorImageInfo, 8> infos{};
  for (auto& ii : infos) {
    ii = {m_nearest_clamp, m_white.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  }
  infos[0].imageView = src->second.view;
  infos[1].imageView = palette_view;
  VkWriteDescriptorSet w{};
  w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
  w.dstSet = set;
  w.descriptorCount = 8;
  w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  w.pImageInfo = infos.data();
  vkUpdateDescriptorSets(m_device, 1, &w, 0, nullptr);

  image_barrier(cmd, dst.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
  VkRenderingAttachmentInfo att{};
  att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  att.imageView = dst.view;
  att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo ri{};
  ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
  ri.renderArea = {{0, 0}, {dst.width, dst.height}};
  ri.layerCount = 1;
  ri.colorAttachmentCount = 1;
  ri.pColorAttachments = &att;
  vkCmdBeginRendering(cmd, &ri);
  VkViewport vp{0.0f, 0.0f, static_cast<float>(dst.width), static_cast<float>(dst.height), 0.0f, 1.0f};
  vkCmdSetViewport(cmd, 0, 1, &vp);
  VkRect2D sc{{0, 0}, {dst.width, dst.height}};
  vkCmdSetScissor(cmd, 0, 1, &sc);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_palette_pipeline);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_palette_layout, 0, 1, &set, 0, nullptr);
  BlitPush push{};
  push.rect[2] = 1.0f;
  push.rect[3] = 1.0f;
  push.mode = bits;
  vkCmdPushConstants(cmd, m_palette_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0,
                     sizeof(push), &push);
  vkCmdDraw(cmd, 3, 1, 0, 0);
  vkCmdEndRendering(cmd);
  image_barrier(cmd, dst.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
}

void GxVulkanRenderer::run_copy(VkCommandBuffer cmd, const mpt::gx::GxEfbCopy& copy) {
  const auto it = m_copy_images.find(copy.dest);
  if (it == m_copy_images.end()) {
    return;
  }
  GpuImage& dst = it->second;
  const bool depth = copy.pixel_format == 3u; // Z24 EFB: the copy reads depth
  if (depth) {
    image_barrier(cmd, m_efb_depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kDepthStages, kDepthAccess,
                  VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
  }
  // EFB color: attachment -> sampled; destination: sampled -> attachment.
  image_barrier(cmd, m_efb_color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                kColorAccess, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
  image_barrier(cmd, dst.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                kColorAccess);
  VkRenderingAttachmentInfo att{};
  att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  att.imageView = dst.view;
  att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo ri{};
  ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
  ri.renderArea = {{0, 0}, {dst.width, dst.height}};
  ri.layerCount = 1;
  ri.colorAttachmentCount = 1;
  ri.pColorAttachments = &att;
  vkCmdBeginRendering(cmd, &ri);
  VkViewport vp{0.0f, 0.0f, static_cast<float>(dst.width), static_cast<float>(dst.height), 0.0f, 1.0f};
  vkCmdSetViewport(cmd, 0, 1, &vp);
  VkRect2D sc{{0, 0}, {dst.width, dst.height}};
  vkCmdSetScissor(cmd, 0, 1, &sc);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_copy_pipeline);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_blit_layout, 0, 1,
                          depth ? &m_efb_depth_set : &m_efb_set, 0, nullptr);
  BlitPush push{};
  push.rect[0] = static_cast<float>(copy.left) / 640.0f;
  push.rect[1] = static_cast<float>(copy.top) / 528.0f;
  push.rect[2] = static_cast<float>(copy.left + copy.width) / 640.0f;
  push.rect[3] = static_cast<float>(copy.top + copy.height) / 528.0f;
  push.mode = (copy.intensity && !depth ? 1u : 0u) | 2u | ((copy.format & 0xFu) << 4) |
              (copy.pixel_format == 1u ? 0x100u : 0u) | (depth ? 0x200u : 0u);
  vkCmdPushConstants(cmd, m_blit_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push),
                     &push);
  vkCmdDraw(cmd, 3, 1, 0, 0);
  vkCmdEndRendering(cmd);
  image_barrier(cmd, dst.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                kColorAccess, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
  image_barrier(cmd, m_efb_color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                kColorAccess);
  if (depth) {
    image_barrier(cmd, m_efb_depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                  VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, kDepthStages, kDepthAccess);
  }
  ++m_efb_copies_done;
}

bool GxVulkanRenderer::wants_writeback(const mpt::gx::GxEfbCopy& copy) const noexcept {
  const std::uint32_t w = copy.half ? std::max(copy.width / 2u, 1u) : copy.width;
  const std::uint32_t h = copy.half ? std::max(copy.height / 2u, 1u) : copy.height;
  return m_copy_writeback && w * h <= kMaxWritebackTexels && m_copy_images.count(copy.dest) != 0u;
}

void GxVulkanRenderer::record_readback(VkCommandBuffer cmd, Slot& slot, const mpt::gx::GxEfbCopy& copy,
                                       VkDeviceSize& offset) {
  const auto it = m_copy_images.find(copy.dest);
  if (it == m_copy_images.end() || slot.copy_readback.buffer == VK_NULL_HANDLE) {
    return;
  }
  const GpuImage& img = it->second;
  const VkDeviceSize bytes = static_cast<VkDeviceSize>(img.width) * img.height * 4u;
  if (offset + bytes > slot.copy_readback.size) {
    return;
  }
  image_barrier(cmd, img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, kColorAccess,
                VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
  VkBufferImageCopy region{};
  region.bufferOffset = offset;
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {img.width, img.height, 1u};
  vkCmdCopyImageToBuffer(cmd, img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, slot.copy_readback.buffer, 1,
                         &region);
  image_barrier(cmd, img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT,
                VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
  CopyReadback rb;
  rb.copy = copy;
  rb.offset = offset;
  rb.width = img.width;
  rb.height = img.height;
  rb.scale = m_efb_scale;
  slot.readbacks.push_back(rb);
  offset += bytes;
}

void GxVulkanRenderer::deliver_readbacks(Slot& slot) {
  if (slot.readbacks.empty()) {
    return;
  }
  if (m_copy_writeback && slot.copy_readback.mapped != nullptr) {
    vmaInvalidateAllocation(m_vma, slot.copy_readback.alloc, 0, VK_WHOLE_SIZE);
    std::vector<std::uint8_t> texels;
    std::vector<std::uint8_t> rows;
    for (const CopyReadback& rb : slot.readbacks) {
      const mpt::gx::GxEfbCopy& c = rb.copy;
      const std::uint32_t w = c.half ? std::max(c.width / 2u, 1u) : c.width;
      const std::uint32_t h = c.half ? std::max(c.height / 2u, 1u) : c.height;
      // The copy image holds the copy at EFB scale or larger (an address that also took a larger
      // copy this frame): take the centre sample of each native texel.
      const auto* src = static_cast<const std::uint8_t*>(slot.copy_readback.mapped) + rb.offset;
      texels.resize(static_cast<std::size_t>(w) * h * 4u);
      // An RGBA6 EFB keeps 6 bits per channel: the hardware reads them back widened to 8 bits.
      const bool rgba6 = c.pixel_format == 1u && !c.intensity;
      for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint32_t sy = std::min((2u * y + 1u) * rb.height / (2u * h), rb.height - 1u);
        for (std::uint32_t x = 0; x < w; ++x) {
          const std::uint32_t sx = std::min((2u * x + 1u) * rb.width / (2u * w), rb.width - 1u);
          const std::uint8_t* p = src + (static_cast<std::size_t>(sy) * rb.width + sx) * 4u;
          std::uint8_t* d = &texels[(static_cast<std::size_t>(y) * w + x) * 4u];
          for (int k = 0; k < 4; ++k) {
            d[k] = rgba6 ? static_cast<std::uint8_t>((p[k] & 0xFCu) | (p[k] >> 6)) : p[k];
          }
        }
      }
      std::uint32_t row_bytes = 0;
      std::uint32_t block_rows = 0;
      if (mpt::gx::gx_encode_efb_copy(c.format, w, h, texels.data(), rows, row_bytes, block_rows)) {
        m_copy_writeback(c, rows.data(), row_bytes, block_rows);
        ++m_copies_written_back;
      }
    }
  }
  slot.readbacks.clear();
}

void GxVulkanRenderer::prepare(VkCommandBuffer cmd, std::uint32_t slot_index) {
  if (m_device == VK_NULL_HANDLE || slot_index >= m_slots.size()) {
    return;
  }
  ++m_frame_counter;
  // This slot's fence has signalled: the EFB copies its last frame read back are complete.
  deliver_readbacks(m_slots[slot_index]);
  if (const std::uint32_t want = m_requested_scale.load(std::memory_order_relaxed); want != m_efb_scale) {
    if (!rescale_efb(want)) {
      m_requested_scale.store(m_efb_scale, std::memory_order_relaxed);
    }
  }
  // Images retired more than a full ring of frames ago are no longer referenced by the GPU.
  std::erase_if(m_graveyard, [&](auto& entry) {
    if (entry.first + VkContext::kFramesInFlight + 1u < m_frame_counter) {
      destroy_image(entry.second);
      return true;
    }
    return false;
  });

  const std::uint64_t now = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
  // Presentations come once per display refresh (the render loop waits for vsync or paces itself
  // to it while in-between frames are due), or slower when rendering cannot keep up: then the
  // steps grow so the newest frame is still shown as it is before the next one arrives. (Outside
  // in-between frames the loop's interval follows the guest and says nothing about the display.)
  const double display_ns = m_display_period_ns.load(std::memory_order_relaxed);
  if (m_last_prepare_smooth && m_last_prepare_ns != 0u) {
    const double d = static_cast<double>(now - m_last_prepare_ns);
    if (d > 0.0 && d < 50e6) {
      m_loop_period_ns = m_loop_period_ns <= 0.0 ? d : m_loop_period_ns + (d - m_loop_period_ns) * 0.2;
    }
  }
  m_last_prepare_ns = now;
  m_host_period_ns = std::max(display_ns, m_loop_period_ns);
  std::shared_ptr<Frame> frame;
  bool more_ready = false;
  {
    std::lock_guard<std::mutex> lock(m_mutex);
    frame = std::move(m_pending);
    if (!frame && !m_ready_frames.empty()) {
      frame = std::move(m_ready_frames.front());
      m_ready_frames.pop_front();
    }
    more_ready = !m_ready_frames.empty();
  }
  m_taken_cv.notify_all();
  // Smooth Motion: a new frame is first drawn blended from its previous one, at a weight that
  // follows the time since it arrived, until it is due as it is (or the next one arrives).
  float blend = 1.0f;
  if (frame) {
    if (m_last_take_ns != 0u) {
      const double d = static_cast<double>(now - m_last_take_ns);
      if (d > 4e6 && d < 50e6) {
        m_guest_period_ns += (d - m_guest_period_ns) * 0.1;
      }
    }
    m_last_take_ns = now;
    m_host_period_ms.store(static_cast<float>(m_host_period_ns / 1e6), std::memory_order_relaxed);
    m_guest_period_ms.store(static_cast<float>(m_guest_period_ns / 1e6), std::memory_order_relaxed);
    if (m_smooth_cur) {
      m_smooth_replaced.fetch_add(1, std::memory_order_relaxed);
    }
    m_smooth_cur.reset();
    if (m_smooth.load(std::memory_order_relaxed) && frame->interp && frame->prev_xf && !more_ready && m_efb_ready) {
      blend = mpt::gx::smooth::blend_weight(0.0, m_host_period_ns, m_guest_period_ns);
      if (blend < 1.0f) {
        m_smooth_cur = frame;
        m_smooth_arrival_ns = now;
      }
    }
  } else if (m_smooth_cur) {
    if (!m_smooth.load(std::memory_order_relaxed) || more_ready) {
      blend = 1.0f;
    } else {
      blend = mpt::gx::smooth::blend_weight(static_cast<double>(now - m_smooth_arrival_ns), m_host_period_ns,
                                            m_guest_period_ns);
    }
    frame = m_smooth_cur;
    if (blend >= 1.0f) {
      m_smooth_cur.reset();
    }
  }
  // VR: the headset needs every refresh drawn with the newest head pose, so without a new frame
  // the last one is drawn again (no RAM write-back for it).
  m_redraw = false;
  if (!frame && m_stereo.eyes != 0u && m_last_frame && m_efb_ready) {
    frame = m_last_frame;
    blend = 1.0f;
    m_redraw = true;
  }
  const bool first_use = !m_efb_ready;
  if (first_use) {
    // The white fallback texture and the initial EFB state.
    image_barrier(cmd, m_white.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_CLEAR_BIT,
                  VK_ACCESS_2_TRANSFER_WRITE_BIT);
    const VkClearColorValue white{{1.0f, 1.0f, 1.0f, 1.0f}};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, m_white.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &white, 1, &range);
    image_barrier(cmd, m_white.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_CLEAR_BIT,
                  VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
  }
  if (!frame) {
    if (first_use) {
      // Nothing drawn yet: present a cleared EFB.
      image_barrier(cmd, m_efb_color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0,
                    VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, kColorAccess);
      image_barrier(cmd, m_efb_depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, kDepthStages, kDepthAccess);
      begin_efb(cmd, true, {0.0f, 0.0f, 0.0f, 1.0f});
      vkCmdEndRendering(cmd);
      image_barrier(cmd, m_efb_color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    kColorAccess, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
      m_efb_ready = true;
    }
    return;
  }
  m_last_prepare_smooth = m_smooth_cur != nullptr;
  m_last_frame = frame;
  draw_frame(cmd, m_slots[slot_index], *frame, blend, first_use);
}

void GxVulkanRenderer::draw_frame(VkCommandBuffer cmd, Slot& slot, const Frame& frame_ref, float blend,
                                  bool first_use) {
  const Frame* frame = &frame_ref;
  const bool interp = blend < 1.0f && frame->prev_xf != nullptr;

  // 1. Upload textures not yet on the GPU (one staging buffer per slot).
  VkDeviceSize staging_bytes = 0;
  std::vector<std::size_t> uploads;
  for (std::size_t i = 0; i < frame->textures.size(); ++i) {
    const TexRef& t = frame->textures[i];
    if (t.efb_copy || !t.pixels || t.pixels->size() < tex_level_bytes(t.pixel_format, t.width, t.height)) {
      continue;
    }
    if (auto it = m_textures.find(t.hash); it != m_textures.end()) {
      it->second.last_used = m_frame_counter;
      continue;
    }
    if (std::find_if(uploads.begin(), uploads.end(),
                     [&](std::size_t k) { return frame->textures[k].hash == t.hash; }) != uploads.end()) {
      continue;
    }
    uploads.push_back(i);
    staging_bytes += static_cast<VkDeviceSize>(tex_upload_bytes(t)) + 16u; // + offset alignment
  }
  if (!uploads.empty() && ensure_buffer(slot.staging, staging_bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT)) {
    VkDeviceSize off = 0;
    for (const std::size_t i : uploads) {
      const TexRef& t = frame->textures[i];
      GpuImage img;
      const std::uint32_t levels = tex_upload_levels(t);
      off = (off + 15u) & ~VkDeviceSize{15u}; // BCn copies need block-aligned offsets
      if (!create_image(tex_vk_format(t.pixel_format), t.width, t.height,
                        VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, img,
                        levels)) {
        continue;
      }
      std::array<VkBufferImageCopy, 16> regions{};
      VkDeviceSize bytes = 0;
      for (std::uint32_t l = 0; l < levels && l < regions.size(); ++l) {
        const std::uint32_t lw = std::max(t.width >> l, 1u);
        const std::uint32_t lh = std::max(t.height >> l, 1u);
        regions[l].bufferOffset = off + bytes;
        regions[l].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, l, 0, 1};
        regions[l].imageExtent = {lw, lh, 1u};
        bytes += tex_level_bytes(t.pixel_format, lw, lh);
      }
      std::memcpy(static_cast<std::uint8_t*>(slot.staging.mapped) + off, t.pixels->data(), bytes);
      image_barrier(cmd, img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_COPY_BIT,
                    VK_ACCESS_2_TRANSFER_WRITE_BIT);
      vkCmdCopyBufferToImage(cmd, slot.staging.buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, levels,
                             regions.data());
      image_barrier(cmd, img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                    VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                    VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
      img.last_used = m_frame_counter;
      m_textures.emplace(t.hash, img);
      ++m_textures_uploaded;
      off += bytes;
    }
    vmaFlushAllocation(m_vma, slot.staging.alloc, 0, off);
  }
  // Evict textures unused for a while.
  if (m_frame_counter % 120u == 0u) {
    for (auto it = m_textures.begin(); it != m_textures.end();) {
      if (it->second.last_used + kTextureIdleFrames < m_frame_counter) {
        m_graveyard.emplace_back(m_frame_counter, it->second);
        it = m_textures.erase(it);
      } else {
        ++it;
      }
    }
  }

  // 2. Destination images of this frame's EFB copies (created black, kept sampled between uses).
  // Copies of different sizes to one address in a frame share its image, sized for the largest:
  // MP2's Scan visor copies the full-screen EFB alpha (read through the palette as the tint) and
  // then the scan window's 88x80 square to the same address. Sized per copy, the image was remade
  // at the small size and the full-screen copy squeezed into it, which made the tint blocky. A
  // smaller copy fills the larger image (sampled by normalized coordinates, so it reads the same).
  std::unordered_map<std::uint32_t, std::pair<std::uint32_t, std::uint32_t>> copy_sizes; // dest -> scaled w, h
  for (const CopyPass& cp : frame->copies) {
    const std::uint32_t w = cp.copy.half ? std::max(cp.copy.width / 2u, 1u) : cp.copy.width;
    const std::uint32_t h = cp.copy.half ? std::max(cp.copy.height / 2u, 1u) : cp.copy.height;
    auto& size = copy_sizes[cp.copy.dest];
    size.first = std::max(size.first, w * m_efb_scale);
    size.second = std::max(size.second, h * m_efb_scale);
  }
  for (const auto& [dest, size] : copy_sizes) {
    const std::uint32_t sw = size.first;
    const std::uint32_t sh = size.second;
    auto it = m_copy_images.find(dest);
    if (it != m_copy_images.end() && (it->second.width != sw || it->second.height != sh)) {
      m_graveyard.emplace_back(m_frame_counter, it->second);
      m_copy_images.erase(it);
      it = m_copy_images.end();
    }
    if (it == m_copy_images.end()) {
      GpuImage img;
      if (!create_image(kEfbColorFormat, sw, sh,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                        VK_IMAGE_ASPECT_COLOR_BIT, img)) {
        continue;
      }
      image_barrier(cmd, img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, VK_PIPELINE_STAGE_2_CLEAR_BIT,
                    VK_ACCESS_2_TRANSFER_WRITE_BIT);
      const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
      const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      vkCmdClearColorImage(cmd, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
      image_barrier(cmd, img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_CLEAR_BIT,
                    VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                    VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
      m_copy_images.emplace(dest, img);
    }
  }
  // Copies read through a palette: one derived image per (copy, palette), the copy's size.
  std::vector<std::pair<PaletteKey, std::size_t>> palette_reads; // key, TexRef index
  for (std::size_t i = 0; i < frame->textures.size(); ++i) {
    const TexRef& t = frame->textures[i];
    if (!t.efb_copy || t.palette < 0) {
      continue;
    }
    const PaletteKey key{t.address, t.palette_hash};
    const auto src = m_copy_images.find(t.address);
    if (src == m_copy_images.end()) {
      continue;
    }
    bool seen = false;
    for (const auto& pr : palette_reads) {
      seen = seen || pr.first == key;
    }
    if (seen) {
      continue;
    }
    auto it = m_palette_images.find(key);
    if (it != m_palette_images.end() &&
        (it->second.image.width != src->second.width || it->second.image.height != src->second.height)) {
      m_graveyard.emplace_back(m_frame_counter, it->second.image);
      m_palette_images.erase(it);
      it = m_palette_images.end();
    }
    if (it == m_palette_images.end()) {
      PaletteImage p;
      if (!create_image(kEfbColorFormat, src->second.width, src->second.height,
                        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                        p.image)) {
        continue;
      }
      image_barrier(cmd, p.image.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0,
                    VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
      it = m_palette_images.emplace(key, p).first;
    }
    it->second.last_frame = m_frame_counter;
    palette_reads.emplace_back(key, i);
  }
  if (m_frame_counter % 120u == 0u) {
    for (auto it = m_palette_images.begin(); it != m_palette_images.end();) {
      if (it->second.last_frame + kTextureIdleFrames < m_frame_counter ||
          m_copy_images.find(it->first.first) == m_copy_images.end()) {
        m_graveyard.emplace_back(m_frame_counter, it->second.image);
        it = m_palette_images.erase(it);
      } else {
        ++it;
      }
    }
  }

  // 3. Vertex and TEV buffers.
  const VkDeviceSize vbytes = std::max<VkDeviceSize>(frame->vertices.size() * sizeof(GpuVertex), sizeof(GpuVertex));
  const VkDeviceSize tbytes = std::max<VkDeviceSize>(frame->tevs.size() * sizeof(GpuTev), sizeof(GpuTev));
  // An in-between frame appends the previous frame's records; its draws find their counterparts there.
  const std::size_t xf_words = frame->xf_data ? frame->xf_data->size() : 0u;
  const std::size_t prev_words = interp ? frame->prev_xf->size() : 0u;
  const VkDeviceSize xbytes =
      std::max<VkDeviceSize>((xf_words + prev_words) * 4u, mpt::gx::gx_xf::kStateWords * 4u);
  if (!ensure_buffer(slot.vertices, vbytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) ||
      !ensure_buffer(slot.tevs, tbytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) ||
      !ensure_buffer(slot.xf, xbytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT)) {
    return;
  }
  if (xf_words != 0u) {
    std::memcpy(slot.xf.mapped, frame->xf_data->data(), xf_words * 4u);
    if (prev_words != 0u) {
      std::memcpy(static_cast<std::uint32_t*>(slot.xf.mapped) + xf_words, frame->prev_xf->data(), prev_words * 4u);
    }
  } else {
    // CPU-transformed frame: every draw is pass-through (state 0).
    std::memset(slot.xf.mapped, 0, mpt::gx::gx_xf::kStateWords * 4u);
    static_cast<std::uint32_t*>(slot.xf.mapped)[0] = 1u;
  }
  vmaFlushAllocation(m_vma, slot.xf.alloc, 0, xbytes);
  if (!frame->vertices.empty()) {
    std::memcpy(slot.vertices.mapped, frame->vertices.data(), frame->vertices.size() * sizeof(GpuVertex));
  }
  if (!frame->tevs.empty()) {
    std::memcpy(slot.tevs.mapped, frame->tevs.data(), frame->tevs.size() * sizeof(GpuTev));
  }
  vmaFlushAllocation(m_vma, slot.vertices.alloc, 0, vbytes);
  vmaFlushAllocation(m_vma, slot.tevs.alloc, 0, tbytes);

  // 4. Descriptor sets: the TEV buffer, and one texture set per distinct (textures, wraps) tuple.
  vkResetDescriptorPool(m_device, slot.pool, 0);
  VkDescriptorSet tev_set = VK_NULL_HANDLE;
  {
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = slot.pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &m_tev_set_layout;
    if (vkAllocateDescriptorSets(m_device, &ai, &tev_set) != VK_SUCCESS) {
      return;
    }
    const VkDescriptorBufferInfo bi[2] = {{slot.tevs.buffer, 0, VK_WHOLE_SIZE}, {slot.xf.buffer, 0, VK_WHOLE_SIZE}};
    VkWriteDescriptorSet w[2]{};
    for (std::uint32_t k = 0; k < 2u; ++k) {
      w[k].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      w[k].dstSet = tev_set;
      w[k].dstBinding = k;
      w[k].descriptorCount = 1;
      w[k].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      w[k].pBufferInfo = &bi[k];
    }
    vkUpdateDescriptorSets(m_device, 2, w, 0, nullptr);
  }
  auto texture_view = [&](std::int32_t ref) -> VkImageView {
    if (ref < 0 || static_cast<std::size_t>(ref) >= frame->textures.size()) {
      return m_white.view;
    }
    const TexRef& t = frame->textures[static_cast<std::size_t>(ref)];
    if (t.efb_copy) {
      if (t.palette >= 0) {
        const auto it = m_palette_images.find({t.address, t.palette_hash});
        return it != m_palette_images.end() ? it->second.image.view : m_white.view;
      }
      const auto it = m_copy_images.find(t.address);
      return it != m_copy_images.end() ? it->second.view : m_white.view;
    }
    const auto it = m_textures.find(t.hash);
    return it != m_textures.end() ? it->second.view : m_white.view;
  };
  std::vector<VkDescriptorSet> group_sets(frame->set_first_draw.size(), VK_NULL_HANDLE);
  for (std::size_t g = 0; g < group_sets.size() && g < kMaxTexSets; ++g) {
    const Draw& d = frame->draws[frame->set_first_draw[g]];
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = slot.pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &m_tex_set_layout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(m_device, &ai, &set) != VK_SUCCESS) {
      break;
    }
    std::array<VkDescriptorImageInfo, 8> infos{};
    for (std::size_t m = 0; m < 8u; ++m) {
      infos[m] = {texture_sampler(d.wrap[m], d.mode0[m], d.mode1[m]), texture_view(d.tex[m]),
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    }
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = set;
    w.descriptorCount = 8;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = infos.data();
    vkUpdateDescriptorSets(m_device, 1, &w, 0, nullptr);
    group_sets[g] = set;
  }
  std::vector<VkDescriptorSet> draw_sets(frame->draws.size(), VK_NULL_HANDLE);
  VkDescriptorSet last_set = VK_NULL_HANDLE;
  for (std::size_t di = 0; di < frame->draws.size(); ++di) {
    VkDescriptorSet set = group_sets[frame->draws[di].set_index];
    if (set == VK_NULL_HANDLE) {
      set = last_set; // pool exhausted: reuse the previous set rather than drop the draw
    }
    draw_sets[di] = set;
    last_set = set;
  }

  // EFB copies to RAM (not for in-between frames, which repeat the newest frame's copies).
  VkDeviceSize readback_offset = 0;
  bool readbacks = false;
  if (!interp && m_copy_writeback) {
    VkDeviceSize bytes = 0;
    for (const CopyPass& cp : frame->copies) {
      if (wants_writeback(cp.copy)) {
        const GpuImage& img = m_copy_images.find(cp.copy.dest)->second;
        bytes += static_cast<VkDeviceSize>(img.width) * img.height * 4u;
      }
    }
    readbacks = bytes != 0u && ensure_buffer(slot.copy_readback, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
  }

  // Palette reads of copies made in earlier frames (those made this frame are redone after the copy).
  auto palette_view = [&](std::size_t tex_index) -> VkImageView {
    const TexRef& t = frame->textures[frame->textures[tex_index].palette >= 0
                                          ? static_cast<std::size_t>(frame->textures[tex_index].palette)
                                          : tex_index];
    const auto it = m_textures.find(t.hash);
    return it != m_textures.end() ? it->second.view : VK_NULL_HANDLE;
  };
  auto run_palettes = [&](std::uint32_t dest) {
    for (const auto& [key, idx] : palette_reads) {
      if (key.first == dest) {
        if (const VkImageView v = palette_view(idx); v != VK_NULL_HANDLE) {
          apply_palette(cmd, slot, key, v, frame->textures[idx].palette_bits);
        }
      }
    }
  };
  for (const auto& [key, idx] : palette_reads) {
    if (const VkImageView v = palette_view(idx); v != VK_NULL_HANDLE) {
      apply_palette(cmd, slot, key, v, frame->textures[idx].palette_bits);
    }
  }

  // 5. Render into the EFB, with the EFB copies between draws.
  // VR: the frame is drawn once per eye, each into its eye target, with the eye's view applied
  // to perspective draws. The first eye also writes small copies back to RAM (once per frame, and
  // not for a frame drawn again); the last one is the frame captured and shown on the desktop.
  const std::uint32_t eye_count = m_stereo.eyes != 0u ? m_stereo.eyes : 1u;
  std::array<std::array<float, 16>, 2> eye_views{};
  if (m_stereo.eyes != 0u) {
    eye_views[0] = identity4();
    eye_views[1] = identity4();
    if (m_stereo.eye_views) {
      m_stereo.eye_views(frame->host_tag, eye_views);
    }
    m_drawn_tag = frame->host_tag;
    const auto fov = frame_fov_tangents(*frame);
    if (std::abs(fov[0] - m_drawn_fov[0]) + std::abs(fov[1] - m_drawn_fov[1]) + std::abs(fov[2] - m_drawn_fov[2]) +
            std::abs(fov[3] - m_drawn_fov[3]) > 0.02f) {
      MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan,
                   "VR: game view tangents left {:.3f} right {:.3f} up {:.3f} down {:.3f} (first person {})", fov[0],
                   fov[1], fov[2], fov[3], frame->host_tag[2] > 0.5f);
    }
    m_drawn_fov = fov;
  }
  for (std::uint32_t eye = 0; eye < eye_count; ++eye) {
    const bool eye_first_use = first_use && eye == 0u;
    const bool eye_readbacks = readbacks && eye == 0u && !m_redraw;
    const float* eye_view = m_stereo.eyes != 0u ? eye_views[eye].data() : nullptr;
    image_barrier(cmd, m_efb_color.image, VK_IMAGE_ASPECT_COLOR_BIT,
                  eye_first_use ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, kColorAccess);
    image_barrier(cmd, m_efb_depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, kDepthStages, kDepthAccess, kDepthStages, kDepthAccess);
    begin_efb(cmd, true, frame->clear_color);
    const VkDeviceSize zero = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &slot.vertices.buffer, &zero);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_gx_layout, 0, 1, &tev_set, 0, nullptr);
    VkPipeline bound = VK_NULL_HANDLE;
    VkDescriptorSet bound_set = VK_NULL_HANDLE;
    std::size_t next_copy = 0;
    auto do_copies = [&](std::size_t draw_index) {
      while (next_copy < frame->copies.size() && frame->copies[next_copy].draw_end <= draw_index) {
        const auto& pass = frame->copies[next_copy++];
        const auto& cp = pass.copy;
        vkCmdEndRendering(cmd);
        run_copy(cmd, cp);
        run_palettes(cp.dest);
        if (eye_readbacks && wants_writeback(cp)) {
          record_readback(cmd, slot, cp, readback_offset);
        }
        // Depth written before the copy is read/written after it.
        image_barrier(cmd, m_efb_depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                      VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, kDepthStages, kDepthAccess, kDepthStages, kDepthAccess);
        begin_efb(cmd, cp.clear, cp.clear_color);
        vkCmdBindVertexBuffers(cmd, 0, 1, &slot.vertices.buffer, &zero);
        bound = VK_NULL_HANDLE;
        bound_set = VK_NULL_HANDLE;
      }
    };
    for (std::size_t di = 0; di < frame->draws.size(); ++di) {
      do_copies(di);
      const Draw& d = frame->draws[di];
      const VkPipeline pipe = gx_pipeline(d.blend_key);
      if (pipe == VK_NULL_HANDLE || draw_sets[di] == VK_NULL_HANDLE) {
        continue;
      }
      if (pipe != bound) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_gx_layout, 0, 1, &tev_set, 0, nullptr);
        bound = pipe;
        bound_set = VK_NULL_HANDLE;
      }
      if (draw_sets[di] != bound_set) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_gx_layout, 1, 1, &draw_sets[di], 0, nullptr);
        bound_set = draw_sets[di];
      }
      if (d.scissor[2] == 0u || d.scissor[3] == 0u) {
        continue; // an empty GX scissor draws nothing
      }
      // GX scissor is in EFB pixels; the EFB target is m_efb_scale times larger.
      const VkRect2D dsc{{static_cast<std::int32_t>(d.scissor[0] * m_efb_scale), static_cast<std::int32_t>(d.scissor[1] * m_efb_scale)},
                         {d.scissor[2] * m_efb_scale, d.scissor[3] * m_efb_scale}};
      vkCmdSetScissor(cmd, 0, 1, &dsc);
      vkCmdSetDepthTestEnable(cmd, d.z_enable ? VK_TRUE : VK_FALSE);
      vkCmdSetDepthWriteEnable(cmd, d.z_enable && d.z_update ? VK_TRUE : VK_FALSE);
      // GX compare functions use the same order as VkCompareOp (NEVER .. ALWAYS).
      vkCmdSetDepthCompareOp(cmd, static_cast<VkCompareOp>(d.z_func & 7u));
      GxPush push{};
      std::copy(d.mvp.begin(), d.mvp.end(), push.mvp);
      if (interp && d.prev_table != 0u) {
        for (std::size_t k = 0; k < 16u; ++k) {
          push.mvp[k] = d.prev_mvp[k] + (d.mvp[k] - d.prev_mvp[k]) * blend;
        }
        push.prev_table = d.prev_table + static_cast<std::uint32_t>(xf_words);
        push.blend = blend;
      }
      if (eye_view != nullptr && is_perspective(push.mvp)) {
        // VR: this eye's view of the scene (HUD and other orthographic draws stay as they are).
        apply_eye_view(push.mvp, d.clip_z.data(), eye_view, push.mvp, push.clip_z);
      } else {
        std::memcpy(push.clip_z, d.clip_z.data(), sizeof(push.clip_z));
      }
      push.tev = d.tev;
      push.flags = d.flags;
      std::copy(d.fog.begin(), d.fog.end(), push.fog);
      push.dst_alpha = d.dst_alpha;
      push.xf_state = d.xf_state;
      push.mtx_table = d.mtx_table;
      vkCmdPushConstants(cmd, m_gx_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push),
                         &push);
      vkCmdDraw(cmd, d.count, 1, d.first, 0);
      ++m_rendered_draws;
    }
    do_copies(frame->draws.size());
    vkCmdEndRendering(cmd);
    m_present_rect = {frame->xfb_rect[0] / 640.0f, frame->xfb_rect[1] / 528.0f,
                      (frame->xfb_rect[0] + frame->xfb_rect[2]) / 640.0f,
                      (frame->xfb_rect[1] + frame->xfb_rect[3]) / 528.0f};
    if (m_capture_requested && interp == m_capture_interp && eye + 1u == eye_count &&
        ensure_buffer(m_readback, static_cast<VkDeviceSize>(m_efb_width) * m_efb_height * 4u,
                      VK_BUFFER_USAGE_TRANSFER_DST_BIT, true)) {
      image_barrier(cmd, m_efb_color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    kColorAccess, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
      VkBufferImageCopy region{};
      region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.imageExtent = {m_efb_width, m_efb_height, 1u};
      vkCmdCopyImageToBuffer(cmd, m_efb_color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m_readback.buffer, 1,
                             &region);
      image_barrier(cmd, m_efb_color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                    VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                    VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
      m_capture_requested = false;
      m_capture_ready = true;
      m_capture_frame = m_frame_counter;
      m_capture_rect = m_present_rect;
    } else {
      image_barrier(cmd, m_efb_color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    kColorAccess, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    if (m_stereo.eyes != 0u) {
      blit_to_eye(cmd, eye);
      blit_to_mirror(cmd, eye);
    }
  }
  m_efb_ready = true;
  if (interp) {
    ++m_interp_frames;
  } else {
    ++m_rendered_frames;
  }
}

bool GxVulkanRenderer::take_capture(std::vector<std::uint8_t>& rgb, std::uint32_t& width, std::uint32_t& height) {
  // The readback is complete once the frame that recorded it has left flight: prepare() of a
  // later frame waits on that slot's fence.
  if (!m_capture_ready || m_readback.mapped == nullptr ||
      m_frame_counter < m_capture_frame + VkContext::kFramesInFlight) {
    return false;
  }
  vmaInvalidateAllocation(m_vma, m_readback.alloc, 0, VK_WHOLE_SIZE);
  const auto x0 = static_cast<std::uint32_t>(std::clamp(m_capture_rect[0], 0.0f, 1.0f) * m_efb_width);
  const auto y0 = static_cast<std::uint32_t>(std::clamp(m_capture_rect[1], 0.0f, 1.0f) * m_efb_height);
  const auto x1 = static_cast<std::uint32_t>(std::clamp(m_capture_rect[2], 0.0f, 1.0f) * m_efb_width);
  const auto y1 = static_cast<std::uint32_t>(std::clamp(m_capture_rect[3], 0.0f, 1.0f) * m_efb_height);
  width = x1 > x0 ? x1 - x0 : 1u;
  height = y1 > y0 ? y1 - y0 : 1u;
  rgb.resize(static_cast<std::size_t>(width) * height * 3u);
  const auto* src = static_cast<const std::uint8_t*>(m_readback.mapped);
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const std::uint8_t* p = src + ((static_cast<std::size_t>(y0 + y) * m_efb_width) + x0 + x) * 4u;
      std::uint8_t* d = &rgb[(static_cast<std::size_t>(y) * width + x) * 3u];
      d[0] = p[0];
      d[1] = p[1];
      d[2] = p[2];
    }
  }
  m_capture_ready = false;
  return true;
}

void GxVulkanRenderer::set_internal_scale(std::uint32_t scale) noexcept {
  m_requested_scale.store(std::clamp<std::uint32_t>(scale, 1u, kMaxInternalScale), std::memory_order_relaxed);
}

void GxVulkanRenderer::set_display_aspect(float aspect) noexcept {
  m_display_aspect.store(aspect, std::memory_order_relaxed);
}

std::array<float, 4> GxVulkanRenderer::display_rect() const noexcept {
  const std::lock_guard<std::mutex> lock(m_display_mutex);
  return m_display_rect;
}

bool GxVulkanRenderer::rescale_efb(std::uint32_t scale) {
  // Rare (a settings change): wait for the GPU, so the EFB images and the descriptor sets that
  // name them are free, then rebuild them at the new size. EFB copies are dropped and restart.
  vkDeviceWaitIdle(m_device);
  for (auto& [frame, img] : m_graveyard) {
    destroy_image(img);
  }
  m_graveyard.clear();
  for (auto& [addr, img] : m_copy_images) {
    destroy_image(img);
  }
  m_copy_images.clear();
  for (auto& [key, p] : m_palette_images) {
    destroy_image(p.image);
  }
  m_palette_images.clear();
  destroy_image(m_efb_color);
  destroy_image(m_efb_depth);
  for (std::uint32_t s : {scale, 2u, 1u}) {
    m_efb_scale = s;
    m_efb_width = 640u * s;
    m_efb_height = 528u * s;
    if (create_image(kEfbColorFormat, m_efb_width, m_efb_height,
                     VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                     VK_IMAGE_ASPECT_COLOR_BIT, m_efb_color) &&
        create_image(kEfbDepthFormat, m_efb_width, m_efb_height,
                     VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                     VK_IMAGE_ASPECT_DEPTH_BIT, m_efb_depth)) {
      break;
    }
    destroy_image(m_efb_color);
    destroy_image(m_efb_depth);
  }
  if (m_efb_color.image == VK_NULL_HANDLE || m_efb_depth.image == VK_NULL_HANDLE) {
    MPT_LOG_ERROR(mpt::diag::LogCategory::Vulkan, "Could not create the EFB at any internal resolution");
    return false;
  }
  VkDescriptorImageInfo ii{m_linear_clamp, m_efb_color.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkDescriptorImageInfo di{m_nearest_clamp, m_efb_depth.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet w[2]{};
  for (int i = 0; i < 2; ++i) {
    w[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w[i].descriptorCount = 1;
    w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  }
  w[0].dstSet = m_efb_set;
  w[0].pImageInfo = &ii;
  w[1].dstSet = m_efb_depth_set;
  w[1].pImageInfo = &di;
  vkUpdateDescriptorSets(m_device, 2, w, 0, nullptr);
  m_efb_ready = false; // the next frame starts the new images from UNDEFINED
  MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "Internal resolution {}x ({}x{})", m_efb_scale, m_efb_width,
               m_efb_height);
  return m_efb_scale == scale;
}

void GxVulkanRenderer::render(VkCommandBuffer cmd, VkExtent2D extent) {
  if (!m_efb_ready || m_present_pipeline == VK_NULL_HANDLE || extent.width == 0u || extent.height == 0u) {
    return;
  }
  // Centre the frame at the display aspect ratio, with black bars (pillarbox/letterbox). In VR the
  // window shows both eyes side by side: twice as wide.
  const bool mirror = m_stereo.eyes == 2u && m_mirror_ready && m_mirror_set != VK_NULL_HANDLE;
  float x = 0.0f, y = 0.0f;
  float w = static_cast<float>(extent.width), h = static_cast<float>(extent.height);
  float aspect = m_display_aspect.load(std::memory_order_relaxed);
  if (mirror) {
    aspect = (aspect > 0.0f ? aspect : 4.0f / 3.0f) * 2.0f;
  }
  if (aspect > 0.0f) {
    if (w / h > aspect) {
      x = std::floor((w - h * aspect) * 0.5f);
      w = std::round(h * aspect);
    } else {
      y = std::floor((h - w / aspect) * 0.5f);
      h = std::round(w / aspect);
    }
    VkClearAttachment ca{};
    ca.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ca.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
    const VkClearRect cr{{{0, 0}, extent}, 0, 1};
    vkCmdClearAttachments(cmd, 1, &ca, 1, &cr);
  }
  {
    const std::lock_guard<std::mutex> lock(m_display_mutex);
    m_display_rect = {x, y, w, h};
  }
  VkViewport vp{x, y, w, h, 0.0f, 1.0f};
  vkCmdSetViewport(cmd, 0, 1, &vp);
  VkRect2D sc{{0, 0}, extent};
  vkCmdSetScissor(cmd, 0, 1, &sc);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_present_pipeline);
  BlitPush push{};
  if (mirror) {
    // VR: both eyes side by side, as each was drawn.
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_blit_layout, 0, 1, &m_mirror_set, 0, nullptr);
    push.rect[2] = 1.0f;
    push.rect[3] = 1.0f;
  } else {
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_blit_layout, 0, 1, &m_efb_set, 0, nullptr);
    std::copy(m_present_rect.begin(), m_present_rect.end(), push.rect);
  }
  push.mode = 0;
  vkCmdPushConstants(cmd, m_blit_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push),
                     &push);
  vkCmdDraw(cmd, 3, 1, 0, 0);
}

void GxVulkanRenderer::blit_to_mirror(VkCommandBuffer cmd, std::uint32_t eye) {
  constexpr VkFormat kMirrorFormat = VK_FORMAT_R8G8B8A8_UNORM;
  constexpr std::uint32_t kEyeW = 1280u, kEyeH = 960u;
  if (m_mirror.image == VK_NULL_HANDLE) {
    if (!create_image(kMirrorFormat, kEyeW * 2u, kEyeH, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
                      VK_IMAGE_ASPECT_COLOR_BIT, m_mirror)) {
      return;
    }
    VkDescriptorSetAllocateInfo ai{};
    ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ai.descriptorPool = m_static_pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &m_blit_set_layout;
    if (m_mirror_set == VK_NULL_HANDLE && vkAllocateDescriptorSets(m_device, &ai, &m_mirror_set) != VK_SUCCESS) {
      m_mirror_set = VK_NULL_HANDLE;
      return;
    }
    VkDescriptorImageInfo ii{m_linear_clamp, m_mirror.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet w{};
    w.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet = m_mirror_set;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    vkUpdateDescriptorSets(m_device, 1, &w, 0, nullptr);
    m_mirror_ready = false;
  }
  VkPipeline pipe = VK_NULL_HANDLE;
  for (const auto& [fmt, p] : m_eye_pipelines) {
    if (fmt == kMirrorFormat) {
      pipe = p;
    }
  }
  if (pipe == VK_NULL_HANDLE) {
    pipe = create_blit_pipeline(kMirrorFormat);
    if (pipe == VK_NULL_HANDLE) {
      return;
    }
    m_eye_pipelines.emplace_back(kMirrorFormat, pipe);
  }
  if (eye == 0u) {
    image_barrier(cmd, m_mirror.image, VK_IMAGE_ASPECT_COLOR_BIT,
                  m_mirror_ready ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
  }
  VkRenderingAttachmentInfo att{};
  att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  att.imageView = m_mirror.view;
  att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  if (!m_mirror_ready && eye == 0u) {
    att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    att.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
  }
  VkRenderingInfo ri{};
  ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
  ri.renderArea = {{static_cast<std::int32_t>(eye * kEyeW), 0}, {kEyeW, kEyeH}};
  ri.layerCount = 1;
  ri.colorAttachmentCount = 1;
  ri.pColorAttachments = &att;
  vkCmdBeginRendering(cmd, &ri);
  VkViewport vp{static_cast<float>(eye * kEyeW), 0.0f, static_cast<float>(kEyeW), static_cast<float>(kEyeH), 0.0f, 1.0f};
  vkCmdSetViewport(cmd, 0, 1, &vp);
  VkRect2D sc{{static_cast<std::int32_t>(eye * kEyeW), 0}, {kEyeW, kEyeH}};
  vkCmdSetScissor(cmd, 0, 1, &sc);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_blit_layout, 0, 1, &m_efb_set, 0, nullptr);
  BlitPush push{};
  std::copy(m_present_rect.begin(), m_present_rect.end(), push.rect);
  push.mode = 0;
  vkCmdPushConstants(cmd, m_blit_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push),
                     &push);
  vkCmdDraw(cmd, 3, 1, 0, 0);
  vkCmdEndRendering(cmd);
  if (eye + 1u == m_stereo.eyes) {
    image_barrier(cmd, m_mirror.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                  VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    m_mirror_ready = true;
  }
}

void GxVulkanRenderer::set_stereo(std::uint32_t eyes, const std::array<EyeTarget, 2>& targets, EyeViewsFn eye_views) {
  m_stereo.eyes = std::min(eyes, 2u);
  m_stereo.targets = targets;
  m_stereo.eye_views = std::move(eye_views);
}

std::array<float, 4> GxVulkanRenderer::frame_fov_tangents(const Frame& frame) const {
  // The view of the presented rectangle: from the game camera's projection, the view-space x and
  // y at depth 1 of the rectangle's edges. The projection maps to the whole 640x528 EFB (Vulkan
  // NDC, y down); view space looks down -z with y up. The game camera is the perspective
  // projection most draws use: the first one can be an off-centre one for a small viewport (a HUD
  // model, a render to texture), which put the picture far up and right in the headset.
  struct Candidate {
    const float* m;
    std::size_t draws;
  };
  std::vector<Candidate> seen;
  for (const Draw& d : frame.draws) {
    const float* m = d.mvp.data();
    if (!is_perspective(m) || std::abs(m[0]) < 1e-6f || std::abs(m[5]) < 1e-6f) {
      continue;
    }
    bool found = false;
    for (Candidate& c : seen) {
      bool same = true;
      for (int k : {0, 5, 8, 9, 11, 12, 13, 15}) {
        if (std::abs(c.m[k] - m[k]) > 1e-4f * std::max(1.0f, std::abs(m[k]))) {
          same = false;
          break;
        }
      }
      if (same) {
        ++c.draws;
        found = true;
        break;
      }
    }
    if (!found && seen.size() < 64u) {
      seen.push_back({m, 1u});
    }
  }
  std::stable_sort(seen.begin(), seen.end(), [](const Candidate& a, const Candidate& b) { return a.draws > b.draws; });
  for (const Candidate& c : seen) {
    const float* m = c.m;
    const float w = m[15] - m[11];
    if (w <= 0.0f) {
      continue;
    }
    const auto view_x = [&](float ndc) { return (ndc * w + m[8] - m[12]) / m[0]; };
    const auto view_y = [&](float ndc) { return (ndc * w + m[9] - m[13]) / m[5]; };
    const float ndc_l = frame.xfb_rect[0] / 640.0f * 2.0f - 1.0f;
    const float ndc_r = (frame.xfb_rect[0] + frame.xfb_rect[2]) / 640.0f * 2.0f - 1.0f;
    const float ndc_t = frame.xfb_rect[1] / 528.0f * 2.0f - 1.0f;
    const float ndc_b = (frame.xfb_rect[1] + frame.xfb_rect[3]) / 528.0f * 2.0f - 1.0f;
    const float l = view_x(ndc_l);
    const float r = view_x(ndc_r);
    const float t = view_y(ndc_t);
    const float b = view_y(ndc_b);
    if (l < 0.0f && r > 0.0f && b < 0.0f && t > 0.0f) { // the camera looks into the picture
      return {l, r, t, b};
    }
  }
  return m_drawn_fov; // no 3D draw (a menu): keep the last view
}

void GxVulkanRenderer::blit_to_eye(VkCommandBuffer cmd, std::uint32_t eye) {
  const EyeTarget& t = m_stereo.targets[eye];
  if (t.image == VK_NULL_HANDLE || t.width == 0u || t.height == 0u) {
    return;
  }
  VkPipeline pipe = VK_NULL_HANDLE;
  for (const auto& [fmt, p] : m_eye_pipelines) {
    if (fmt == t.format) {
      pipe = p;
    }
  }
  if (pipe == VK_NULL_HANDLE) {
    pipe = create_blit_pipeline(t.format);
    if (pipe == VK_NULL_HANDLE) {
      return;
    }
    m_eye_pipelines.emplace_back(t.format, pipe);
  }
  // The target stays in COLOR_ATTACHMENT_OPTIMAL; order this write after earlier ones.
  image_barrier(cmd, t.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
  VkRenderingAttachmentInfo att{};
  att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  att.imageView = t.view;
  att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  // A headset eye's image covers the eye's whole (lopsided) view; the game's view goes where its
  // tangents fall inside it (both linear in tangent), and the rest is cleared black. A first-person
  // frame only: a frame for the virtual screen fills the image.
  const bool place = t.fov[1] > t.fov[0] && t.fov[2] > t.fov[3] && m_drawn_tag[2] > 0.5f;
  float vx = 0.0f;
  float vy = 0.0f;
  float vw = static_cast<float>(t.width);
  float vh = static_cast<float>(t.height);
  if (place) {
    const auto& g = m_drawn_fov;
    const float sx = static_cast<float>(t.width) / (t.fov[1] - t.fov[0]);
    const float sy = static_cast<float>(t.height) / (t.fov[2] - t.fov[3]);
    vx = (g[0] - t.fov[0]) * sx;
    vw = (g[1] - g[0]) * sx;
    vy = (t.fov[2] - g[2]) * sy; // image rows run down from the top (up tangent)
    vh = (g[2] - g[3]) * sy;
  }
  att.loadOp = place ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.clearValue.color = {{0.0f, 0.0f, 0.0f, 1.0f}};
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  VkRenderingInfo ri{};
  ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
  ri.renderArea = {{0, 0}, {t.width, t.height}};
  ri.layerCount = 1;
  ri.colorAttachmentCount = 1;
  ri.pColorAttachments = &att;
  vkCmdBeginRendering(cmd, &ri);
  VkViewport vp{vx, vy, std::max(vw, 1.0f), std::max(vh, 1.0f), 0.0f, 1.0f};
  vkCmdSetViewport(cmd, 0, 1, &vp);
  const auto clamp_px = [](float v, std::uint32_t hi) {
    return static_cast<std::int32_t>(std::clamp(v, 0.0f, static_cast<float>(hi)));
  };
  const std::int32_t sx0 = clamp_px(vx, t.width);
  const std::int32_t sy0 = clamp_px(vy, t.height);
  const std::int32_t sx1 = clamp_px(vx + vw, t.width);
  const std::int32_t sy1 = clamp_px(vy + vh, t.height);
  VkRect2D sc{{sx0, sy0},
              {static_cast<std::uint32_t>(std::max(sx1 - sx0, 1)), static_cast<std::uint32_t>(std::max(sy1 - sy0, 1))}};
  vkCmdSetScissor(cmd, 0, 1, &sc);
  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
  vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_blit_layout, 0, 1, &m_efb_set, 0, nullptr);
  BlitPush push{};
  std::copy(m_present_rect.begin(), m_present_rect.end(), push.rect);
  push.mode = is_srgb(t.format) ? 0x400u : 0u; // blit.frag: write linear values for an sRGB target
  vkCmdPushConstants(cmd, m_blit_layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push),
                     &push);
  vkCmdDraw(cmd, 3, 1, 0, 0);
  vkCmdEndRendering(cmd);

  // --vr-preview capture: the preview images (owned here) side by side into the readback buffer.
  if (m_stereo_capture_requested && t.image == m_preview_images[eye].image) {
    const VkDeviceSize eye_bytes = static_cast<VkDeviceSize>(t.width) * t.height * 4u;
    if (ensure_buffer(m_preview_readback, eye_bytes * 2u, VK_BUFFER_USAGE_TRANSFER_DST_BIT, true)) {
      image_barrier(cmd, t.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
      VkBufferImageCopy region{};
      region.bufferOffset = eye_bytes * eye;
      region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.imageExtent = {t.width, t.height, 1u};
      vkCmdCopyImageToBuffer(cmd, t.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m_preview_readback.buffer, 1,
                             &region);
      image_barrier(cmd, t.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_COPY_BIT,
                    VK_ACCESS_2_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
      if (eye + 1u == m_stereo.eyes) {
        m_stereo_capture_requested = false;
        m_stereo_capture_ready = true;
        m_stereo_capture_frame = m_frame_counter;
      }
    }
  }
}

bool GxVulkanRenderer::create_preview_targets(std::uint32_t width, std::uint32_t height,
                                              std::array<EyeTarget, 2>& out) {
  for (std::size_t e = 0; e < 2u; ++e) {
    GpuImage& img = m_preview_images[e];
    if (img.image != VK_NULL_HANDLE) {
      destroy_image(img);
    }
    if (!create_image(VK_FORMAT_R8G8B8A8_UNORM, width, height,
                      VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT,
                      img)) {
      return false;
    }
    out[e] = {img.image, img.view, VK_FORMAT_R8G8B8A8_UNORM, width, height};
  }
  // Into the layout eye targets are kept in, before the first frame uses them.
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandPoolCreateInfo pci{};
  pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
  pci.queueFamilyIndex = m_queue_family;
  if (vkCreateCommandPool(m_device, &pci, nullptr, &pool) != VK_SUCCESS) {
    return false;
  }
  VkCommandBufferAllocateInfo ai{};
  ai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
  ai.commandPool = pool;
  ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
  ai.commandBufferCount = 1;
  VkCommandBuffer cmd = VK_NULL_HANDLE;
  vkAllocateCommandBuffers(m_device, &ai, &cmd);
  VkCommandBufferBeginInfo bi{};
  bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(cmd, &bi);
  for (const GpuImage& img : m_preview_images) {
    image_barrier(cmd, img.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                  VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0,
                  VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
  }
  vkEndCommandBuffer(cmd);
  VkSubmitInfo si{};
  si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  si.commandBufferCount = 1;
  si.pCommandBuffers = &cmd;
  vkQueueSubmit(m_queue, 1, &si, VK_NULL_HANDLE);
  vkQueueWaitIdle(m_queue);
  vkDestroyCommandPool(m_device, pool, nullptr);
  return true;
}

bool GxVulkanRenderer::take_stereo_capture(std::vector<std::uint8_t>& rgb, std::uint32_t& width,
                                           std::uint32_t& height) {
  if (!m_stereo_capture_ready || m_preview_readback.mapped == nullptr ||
      m_frame_counter < m_stereo_capture_frame + VkContext::kFramesInFlight) {
    return false;
  }
  m_stereo_capture_ready = false;
  const std::uint32_t w = m_preview_images[0].width;
  const std::uint32_t h = m_preview_images[0].height;
  vmaInvalidateAllocation(m_vma, m_preview_readback.alloc, 0, VK_WHOLE_SIZE);
  const auto* src = static_cast<const std::uint8_t*>(m_preview_readback.mapped);
  width = w * 2u;
  height = h;
  rgb.resize(static_cast<std::size_t>(width) * height * 3u);
  for (std::uint32_t y = 0; y < h; ++y) {
    for (std::uint32_t e = 0; e < 2u; ++e) {
      const std::uint8_t* row = src + (static_cast<std::size_t>(e) * w * h + static_cast<std::size_t>(y) * w) * 4u;
      std::uint8_t* dst = &rgb[(static_cast<std::size_t>(y) * width + static_cast<std::size_t>(e) * w) * 3u];
      for (std::uint32_t x = 0; x < w; ++x) {
        dst[x * 3u + 0u] = row[x * 4u + 0u];
        dst[x * 3u + 1u] = row[x * 4u + 1u];
        dst[x * 3u + 2u] = row[x * 4u + 2u];
      }
    }
  }
  return true;
}

} // namespace mpt::vk
