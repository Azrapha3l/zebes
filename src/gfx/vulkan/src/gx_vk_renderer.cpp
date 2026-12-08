#include "mpt/gfx/vulkan/gx_vk_renderer.hpp"
#include "mpt/diagnostics/log.hpp"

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
#include <cstddef>
#include <cstring>

namespace mpt::vk {
namespace {

constexpr std::uint32_t kGxVertSpv[] = {
    0x07230203u, 0x00010000u, 0x000D000Bu, 0x0000002Du, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000Bu,
    0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu, 0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u,
    0x000B000Fu, 0x00000000u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x0000000Du, 0x00000019u, 0x00000023u,
    0x00000025u, 0x00000029u, 0x0000002Bu, 0x00030003u, 0x00000002u, 0x000001C2u, 0x000A0004u, 0x475F4C47u,
    0x4C474F4Fu, 0x70635F45u, 0x74735F70u, 0x5F656C79u, 0x656E696Cu, 0x7269645Fu, 0x69746365u, 0x00006576u,
    0x00080004u, 0x475F4C47u, 0x4C474F4Fu, 0x6E695F45u, 0x64756C63u, 0x69645F65u, 0x74636572u, 0x00657669u,
    0x00040005u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x00060005u, 0x0000000Bu, 0x505F6C67u, 0x65567265u,
    0x78657472u, 0x00000000u, 0x00060006u, 0x0000000Bu, 0x00000000u, 0x505F6C67u, 0x7469736Fu, 0x006E6F69u,
    0x00070006u, 0x0000000Bu, 0x00000001u, 0x505F6C67u, 0x746E696Fu, 0x657A6953u, 0x00000000u, 0x00070006u,
    0x0000000Bu, 0x00000002u, 0x435F6C67u, 0x4470696Cu, 0x61747369u, 0x0065636Eu, 0x00070006u, 0x0000000Bu,
    0x00000003u, 0x435F6C67u, 0x446C6C75u, 0x61747369u, 0x0065636Eu, 0x00030005u, 0x0000000Du, 0x00000000u,
    0x00040005u, 0x00000011u, 0x68737550u, 0x00000000u, 0x00040006u, 0x00000011u, 0x00000000u, 0x0070766Du,
    0x00030005u, 0x00000013u, 0x00006370u, 0x00040005u, 0x00000019u, 0x6F506E69u, 0x00000073u, 0x00050005u,
    0x00000023u, 0x67617266u, 0x6F6C6F43u, 0x00000072u, 0x00040005u, 0x00000025u, 0x6F436E69u, 0x00726F6Cu,
    0x00040005u, 0x00000029u, 0x67617266u, 0x00007655u, 0x00040005u, 0x0000002Bu, 0x76556E69u, 0x00000000u,
    0x00030047u, 0x0000000Bu, 0x00000002u, 0x00050048u, 0x0000000Bu, 0x00000000u, 0x0000000Bu, 0x00000000u,
    0x00050048u, 0x0000000Bu, 0x00000001u, 0x0000000Bu, 0x00000001u, 0x00050048u, 0x0000000Bu, 0x00000002u,
    0x0000000Bu, 0x00000003u, 0x00050048u, 0x0000000Bu, 0x00000003u, 0x0000000Bu, 0x00000004u, 0x00030047u,
    0x00000011u, 0x00000002u, 0x00040048u, 0x00000011u, 0x00000000u, 0x00000005u, 0x00050048u, 0x00000011u,
    0x00000000u, 0x00000007u, 0x00000010u, 0x00050048u, 0x00000011u, 0x00000000u, 0x00000023u, 0x00000000u,
    0x00040047u, 0x00000019u, 0x0000001Eu, 0x00000000u, 0x00040047u, 0x00000023u, 0x0000001Eu, 0x00000000u,
    0x00040047u, 0x00000025u, 0x0000001Eu, 0x00000001u, 0x00040047u, 0x00000029u, 0x0000001Eu, 0x00000001u,
    0x00040047u, 0x0000002Bu, 0x0000001Eu, 0x00000002u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u,
    0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u, 0x00000006u, 0x00000004u,
    0x00040015u, 0x00000008u, 0x00000020u, 0x00000000u, 0x0004002Bu, 0x00000008u, 0x00000009u, 0x00000001u,
    0x0004001Cu, 0x0000000Au, 0x00000006u, 0x00000009u, 0x0006001Eu, 0x0000000Bu, 0x00000007u, 0x00000006u,
    0x0000000Au, 0x0000000Au, 0x00040020u, 0x0000000Cu, 0x00000003u, 0x0000000Bu, 0x0004003Bu, 0x0000000Cu,
    0x0000000Du, 0x00000003u, 0x00040015u, 0x0000000Eu, 0x00000020u, 0x00000001u, 0x0004002Bu, 0x0000000Eu,
    0x0000000Fu, 0x00000000u, 0x00040018u, 0x00000010u, 0x00000007u, 0x00000004u, 0x0003001Eu, 0x00000011u,
    0x00000010u, 0x00040020u, 0x00000012u, 0x00000009u, 0x00000011u, 0x0004003Bu, 0x00000012u, 0x00000013u,
    0x00000009u, 0x00040020u, 0x00000014u, 0x00000009u, 0x00000010u, 0x00040017u, 0x00000017u, 0x00000006u,
    0x00000003u, 0x00040020u, 0x00000018u, 0x00000001u, 0x00000017u, 0x0004003Bu, 0x00000018u, 0x00000019u,
    0x00000001u, 0x0004002Bu, 0x00000006u, 0x0000001Bu, 0x3F800000u, 0x00040020u, 0x00000021u, 0x00000003u,
    0x00000007u, 0x0004003Bu, 0x00000021u, 0x00000023u, 0x00000003u, 0x00040020u, 0x00000024u, 0x00000001u,
    0x00000007u, 0x0004003Bu, 0x00000024u, 0x00000025u, 0x00000001u, 0x00040017u, 0x00000027u, 0x00000006u,
    0x00000002u, 0x00040020u, 0x00000028u, 0x00000003u, 0x00000027u, 0x0004003Bu, 0x00000028u, 0x00000029u,
    0x00000003u, 0x00040020u, 0x0000002Au, 0x00000001u, 0x00000027u, 0x0004003Bu, 0x0000002Au, 0x0000002Bu,
    0x00000001u, 0x00050036u, 0x00000002u, 0x00000004u, 0x00000000u, 0x00000003u, 0x000200F8u, 0x00000005u,
    0x00050041u, 0x00000014u, 0x00000015u, 0x00000013u, 0x0000000Fu, 0x0004003Du, 0x00000010u, 0x00000016u,
    0x00000015u, 0x0004003Du, 0x00000017u, 0x0000001Au, 0x00000019u, 0x00050051u, 0x00000006u, 0x0000001Cu,
    0x0000001Au, 0x00000000u, 0x00050051u, 0x00000006u, 0x0000001Du, 0x0000001Au, 0x00000001u, 0x00050051u,
    0x00000006u, 0x0000001Eu, 0x0000001Au, 0x00000002u, 0x00070050u, 0x00000007u, 0x0000001Fu, 0x0000001Cu,
    0x0000001Du, 0x0000001Eu, 0x0000001Bu, 0x00050091u, 0x00000007u, 0x00000020u, 0x00000016u, 0x0000001Fu,
    0x00050041u, 0x00000021u, 0x00000022u, 0x0000000Du, 0x0000000Fu, 0x0003003Eu, 0x00000022u, 0x00000020u,
    0x0004003Du, 0x00000007u, 0x00000026u, 0x00000025u, 0x0003003Eu, 0x00000023u, 0x00000026u, 0x0004003Du,
    0x00000027u, 0x0000002Cu, 0x0000002Bu, 0x0003003Eu, 0x00000029u, 0x0000002Cu, 0x000100FDu, 0x00010038u,
};

constexpr std::uint32_t kGxFragSpv[] = {
    0x07230203u, 0x00010000u, 0x000D000Bu, 0x00000010u, 0x00000000u, 0x00020011u, 0x00000001u, 0x0006000Bu,
    0x00000001u, 0x4C534C47u, 0x6474732Eu, 0x3035342Eu, 0x00000000u, 0x0003000Eu, 0x00000000u, 0x00000001u,
    0x0008000Fu, 0x00000004u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x00000009u, 0x0000000Bu, 0x0000000Fu,
    0x00030010u, 0x00000004u, 0x00000007u, 0x00030003u, 0x00000002u, 0x000001C2u, 0x000A0004u, 0x475F4C47u,
    0x4C474F4Fu, 0x70635F45u, 0x74735F70u, 0x5F656C79u, 0x656E696Cu, 0x7269645Fu, 0x69746365u, 0x00006576u,
    0x00080004u, 0x475F4C47u, 0x4C474F4Fu, 0x6E695F45u, 0x64756C63u, 0x69645F65u, 0x74636572u, 0x00657669u,
    0x00040005u, 0x00000004u, 0x6E69616Du, 0x00000000u, 0x00050005u, 0x00000009u, 0x4374756Fu, 0x726F6C6Fu,
    0x00000000u, 0x00050005u, 0x0000000Bu, 0x67617266u, 0x6F6C6F43u, 0x00000072u, 0x00040005u, 0x0000000Fu,
    0x67617266u, 0x00007655u, 0x00040047u, 0x00000009u, 0x0000001Eu, 0x00000000u, 0x00040047u, 0x0000000Bu,
    0x0000001Eu, 0x00000000u, 0x00040047u, 0x0000000Fu, 0x0000001Eu, 0x00000001u, 0x00020013u, 0x00000002u,
    0x00030021u, 0x00000003u, 0x00000002u, 0x00030016u, 0x00000006u, 0x00000020u, 0x00040017u, 0x00000007u,
    0x00000006u, 0x00000004u, 0x00040020u, 0x00000008u, 0x00000003u, 0x00000007u, 0x0004003Bu, 0x00000008u,
    0x00000009u, 0x00000003u, 0x00040020u, 0x0000000Au, 0x00000001u, 0x00000007u, 0x0004003Bu, 0x0000000Au,
    0x0000000Bu, 0x00000001u, 0x00040017u, 0x0000000Du, 0x00000006u, 0x00000002u, 0x00040020u, 0x0000000Eu,
    0x00000001u, 0x0000000Du, 0x0004003Bu, 0x0000000Eu, 0x0000000Fu, 0x00000001u, 0x00050036u, 0x00000002u,
    0x00000004u, 0x00000000u, 0x00000003u, 0x000200F8u, 0x00000005u, 0x0004003Du, 0x00000007u, 0x0000000Cu,
    0x0000000Bu, 0x0003003Eu, 0x00000009u, 0x0000000Cu, 0x000100FDu, 0x00010038u,
};

VkShaderModule create_shader_module(VkDevice device, const std::uint32_t* words, std::size_t word_count) {
  VkShaderModuleCreateInfo info{};
  info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
  info.codeSize = word_count * sizeof(std::uint32_t);
  info.pCode = words;
  VkShaderModule mod = VK_NULL_HANDLE;
  if (vkCreateShaderModule(device, &info, nullptr, &mod) != VK_SUCCESS) {
    return VK_NULL_HANDLE;
  }
  return mod;
}

} // namespace

bool GxVulkanRenderer::init(VkContext& vk, std::string* error_out) {
  m_device = vk.device();
  m_vma = vk.allocator();
  if (m_device == VK_NULL_HANDLE || !m_vma) {
    if (error_out) *error_out = "VkContext not initialized for GxVulkanRenderer.";
    return false;
  }

  m_vert_shader = create_shader_module(m_device, kGxVertSpv, sizeof(kGxVertSpv) / sizeof(kGxVertSpv[0]));
  m_frag_shader = create_shader_module(m_device, kGxFragSpv, sizeof(kGxFragSpv) / sizeof(kGxFragSpv[0]));
  if (m_vert_shader == VK_NULL_HANDLE || m_frag_shader == VK_NULL_HANDLE) {
    if (error_out) *error_out = "Failed to create GX SPIR-V shader modules.";
    shutdown(vk);
    return false;
  }

  VkPushConstantRange pcr{};
  pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
  pcr.offset = 0;
  pcr.size = sizeof(float) * 16;

  VkPipelineLayoutCreateInfo plci{};
  plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
  plci.pushConstantRangeCount = 1;
  plci.pPushConstantRanges = &pcr;
  if (vkCreatePipelineLayout(m_device, &plci, nullptr, &m_pipeline_layout) != VK_SUCCESS) {
    if (error_out) *error_out = "vkCreatePipelineLayout failed for GxVulkanRenderer.";
    shutdown(vk);
    return false;
  }

  VkPipelineShaderStageCreateInfo stages[2]{};
  stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stages[0].module = m_vert_shader;
  stages[0].pName = "main";
  stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  stages[1].module = m_frag_shader;
  stages[1].pName = "main";

  VkVertexInputBindingDescription binding{};
  binding.binding = 0;
  binding.stride = sizeof(mpt::gx::GxVertex);
  binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

  VkVertexInputAttributeDescription attrs[3]{};
  attrs[0].location = 0;
  attrs[0].binding = 0;
  attrs[0].format = VK_FORMAT_R32G32B32_SFLOAT;
  attrs[0].offset = static_cast<std::uint32_t>(offsetof(mpt::gx::GxVertex, pos));
  attrs[1].location = 1;
  attrs[1].binding = 0;
  attrs[1].format = VK_FORMAT_R32G32B32A32_SFLOAT;
  attrs[1].offset = static_cast<std::uint32_t>(offsetof(mpt::gx::GxVertex, color));
  attrs[2].location = 2;
  attrs[2].binding = 0;
  attrs[2].format = VK_FORMAT_R32G32_SFLOAT;
  attrs[2].offset = static_cast<std::uint32_t>(offsetof(mpt::gx::GxVertex, uv));

  VkPipelineVertexInputStateCreateInfo vi{};
  vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
  vi.vertexBindingDescriptionCount = 1;
  vi.pVertexBindingDescriptions = &binding;
  vi.vertexAttributeDescriptionCount = 3;
  vi.pVertexAttributeDescriptions = attrs;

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
  rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
  rs.lineWidth = 1.0f;

  VkPipelineMultisampleStateCreateInfo ms{};
  ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

  VkPipelineColorBlendAttachmentState cb_att{};
  cb_att.blendEnable = VK_TRUE;
  cb_att.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
  cb_att.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  cb_att.colorBlendOp = VK_BLEND_OP_ADD;
  cb_att.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
  cb_att.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
  cb_att.alphaBlendOp = VK_BLEND_OP_ADD;
  cb_att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                          VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

  VkPipelineColorBlendStateCreateInfo cb{};
  cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
  cb.attachmentCount = 1;
  cb.pAttachments = &cb_att;

  const VkDynamicState dyn_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dyn{};
  dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
  dyn.dynamicStateCount = 2;
  dyn.pDynamicStates = dyn_states;

  const VkFormat color_fmt = vk.swapchain_format();
  VkPipelineRenderingCreateInfo dyn_render{};
  dyn_render.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
  dyn_render.colorAttachmentCount = 1;
  dyn_render.pColorAttachmentFormats = &color_fmt;

  VkGraphicsPipelineCreateInfo gpci{};
  gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
  gpci.pNext = &dyn_render;
  gpci.stageCount = 2;
  gpci.pStages = stages;
  gpci.pVertexInputState = &vi;
  gpci.pInputAssemblyState = &ia;
  gpci.pViewportState = &vp;
  gpci.pRasterizationState = &rs;
  gpci.pMultisampleState = &ms;
  gpci.pColorBlendState = &cb;
  gpci.pDynamicState = &dyn;
  gpci.layout = m_pipeline_layout;

  if (vkCreateGraphicsPipelines(
          m_device, vk.pipeline_cache(), 1, &gpci, nullptr, &m_pipeline) != VK_SUCCESS) {
    if (error_out) *error_out = "vkCreateGraphicsPipelines failed for GxVulkanRenderer.";
    shutdown(vk);
    return false;
  }

  VkBufferCreateInfo bci{};
  bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
  bci.size = kMaxVertexBufferBytes;
  bci.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;

  VmaAllocationCreateInfo vaci{};
  vaci.usage = VMA_MEMORY_USAGE_AUTO;
  vaci.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
               VMA_ALLOCATION_CREATE_MAPPED_BIT;

  VmaAllocationInfo vinfo{};
  if (vmaCreateBuffer(m_vma, &bci, &vaci, &m_vtx_buffer, &m_vtx_alloc, &vinfo) != VK_SUCCESS) {
    if (error_out) *error_out = "vmaCreateBuffer failed for GxVulkanRenderer.";
    shutdown(vk);
    return false;
  }
  m_vtx_mapped = vinfo.pMappedData;

  MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan,
               "Initialized GxVulkanRenderer (Vulkan 1.3 dynamic pipeline + 2 MiB VMA VBO)");
  return true;
}

void GxVulkanRenderer::shutdown(VkContext& vk) {
  VkDevice dev = (m_device != VK_NULL_HANDLE) ? m_device : vk.device();
  if (dev != VK_NULL_HANDLE) {
    vkDeviceWaitIdle(dev);
    if (m_pipeline != VK_NULL_HANDLE) {
      vkDestroyPipeline(dev, m_pipeline, nullptr);
      m_pipeline = VK_NULL_HANDLE;
    }
    if (m_pipeline_layout != VK_NULL_HANDLE) {
      vkDestroyPipelineLayout(dev, m_pipeline_layout, nullptr);
      m_pipeline_layout = VK_NULL_HANDLE;
    }
    if (m_vert_shader != VK_NULL_HANDLE) {
      vkDestroyShaderModule(dev, m_vert_shader, nullptr);
      m_vert_shader = VK_NULL_HANDLE;
    }
    if (m_frag_shader != VK_NULL_HANDLE) {
      vkDestroyShaderModule(dev, m_frag_shader, nullptr);
      m_frag_shader = VK_NULL_HANDLE;
    }
  }
  if (m_vma && m_vtx_buffer != VK_NULL_HANDLE) {
    vmaDestroyBuffer(m_vma, m_vtx_buffer, m_vtx_alloc);
  }
  m_vtx_buffer = VK_NULL_HANDLE;
  m_vtx_alloc = nullptr;
  m_vtx_mapped = nullptr;
  m_device = VK_NULL_HANDLE;
  m_vma = nullptr;
}

void GxVulkanRenderer::submit_frame(const mpt::gx::GxFrameSnapshot& snap) {
  std::vector<mpt::gx::GxVertex> tri_verts;
  std::vector<DrawCmd> draw_cmds;
  tri_verts.reserve(snap.vertices.size() * 2u);
  draw_cmds.reserve(snap.batches.size());

  for (const auto& batch : snap.batches) {
    if (batch.first_vertex + batch.vertex_count > snap.vertices.size()) {
      continue;
    }
    const std::uint32_t out_first = static_cast<std::uint32_t>(tri_verts.size());
    const std::uint32_t cnt = batch.vertex_count;
    const auto* src = &snap.vertices[batch.first_vertex];

    if (batch.primitive == 0x90u) { // GX_TRIANGLES
      const std::uint32_t tris = cnt / 3u;
      for (std::uint32_t t = 0; t < tris * 3u; ++t) {
        tri_verts.push_back(src[t]);
      }
    } else if (batch.primitive == 0x98u && cnt >= 3u) { // GX_TRIANGLESTRIP
      for (std::uint32_t i = 2; i < cnt; ++i) {
        if ((i & 1u) == 0u) {
          tri_verts.push_back(src[i - 2u]);
          tri_verts.push_back(src[i - 1u]);
          tri_verts.push_back(src[i]);
        } else {
          tri_verts.push_back(src[i - 1u]);
          tri_verts.push_back(src[i - 2u]);
          tri_verts.push_back(src[i]);
        }
      }
    } else if (batch.primitive == 0xA0u && cnt >= 3u) { // GX_TRIANGLEFAN
      for (std::uint32_t i = 2; i < cnt; ++i) {
        tri_verts.push_back(src[0]);
        tri_verts.push_back(src[i - 1u]);
        tri_verts.push_back(src[i]);
      }
    } else if (batch.primitive == 0x80u && cnt >= 4u) { // GX_QUADS
      for (std::uint32_t q = 0; q + 3u < cnt; q += 4u) {
        tri_verts.push_back(src[q + 0u]);
        tri_verts.push_back(src[q + 1u]);
        tri_verts.push_back(src[q + 2u]);
        tri_verts.push_back(src[q + 0u]);
        tri_verts.push_back(src[q + 2u]);
        tri_verts.push_back(src[q + 3u]);
      }
    }

    const std::uint32_t out_count = static_cast<std::uint32_t>(tri_verts.size()) - out_first;
    if (out_count > 0u) {
      DrawCmd cmd{};
      cmd.first_vertex = out_first;
      cmd.vertex_count = out_count;
      cmd.mvp = batch.mvp;
      draw_cmds.push_back(cmd);
    }
  }

  std::lock_guard<std::mutex> lock(m_mutex);
  m_vertices = std::move(tri_verts);
  m_draws = std::move(draw_cmds);
  ++m_submitted_frames;
}

void GxVulkanRenderer::render(VkCommandBuffer cmd, VkExtent2D extent) {
  if (m_pipeline == VK_NULL_HANDLE || m_vtx_buffer == VK_NULL_HANDLE || !m_vtx_mapped ||
      extent.width == 0u || extent.height == 0u) {
    return;
  }

  std::lock_guard<std::mutex> lock(m_mutex);
  if (m_draws.empty() || m_vertices.empty()) {
    return;
  }

  const std::size_t max_verts = kMaxVertexBufferBytes / sizeof(mpt::gx::GxVertex);
  const std::size_t upload_verts = std::min(m_vertices.size(), max_verts);
  const std::size_t copy_bytes = upload_verts * sizeof(mpt::gx::GxVertex);
  std::memcpy(m_vtx_mapped, m_vertices.data(), copy_bytes);
  vmaFlushAllocation(m_vma, m_vtx_alloc, 0, copy_bytes);

  VkViewport vp{};
  vp.x = 0.0f;
  vp.y = 0.0f;
  vp.width = static_cast<float>(extent.width);
  vp.height = static_cast<float>(extent.height);
  vp.minDepth = 0.0f;
  vp.maxDepth = 1.0f;
  vkCmdSetViewport(cmd, 0, 1, &vp);

  VkRect2D sc{{0, 0}, extent};
  vkCmdSetScissor(cmd, 0, 1, &sc);

  vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, m_pipeline);
  const VkDeviceSize offset = 0;
  vkCmdBindVertexBuffers(cmd, 0, 1, &m_vtx_buffer, &offset);

  for (const auto& dc : m_draws) {
    if (dc.first_vertex + dc.vertex_count > upload_verts) {
      break;
    }
    vkCmdPushConstants(
        cmd, m_pipeline_layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(dc.mvp), dc.mvp.data());
    vkCmdDraw(cmd, dc.vertex_count, 1, dc.first_vertex, 0);
    ++m_rendered_draws;
  }
}

} // namespace mpt::vk
