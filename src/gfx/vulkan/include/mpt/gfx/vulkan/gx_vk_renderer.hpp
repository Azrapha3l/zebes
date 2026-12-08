#pragma once

#include "mpt/gfx/vulkan/vk_context.hpp"
#include "mpt/gx/gx_fifo.hpp"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct VmaAllocation_T;
using VmaAllocation = VmaAllocation_T*;

namespace mpt::vk {

class GxVulkanRenderer {
public:
  static constexpr std::size_t kMaxVertexBufferBytes = 2u * 1024u * 1024u;

  GxVulkanRenderer() = default;
  ~GxVulkanRenderer() = default;

  GxVulkanRenderer(const GxVulkanRenderer&) = delete;
  GxVulkanRenderer& operator=(const GxVulkanRenderer&) = delete;

  bool init(VkContext& vk, std::string* error_out = nullptr);
  void shutdown(VkContext& vk);

  void submit_frame(const mpt::gx::GxFrameSnapshot& snap);
  void render(VkCommandBuffer cmd, VkExtent2D extent);

  std::uint64_t submitted_frames() const noexcept { return m_submitted_frames; }
  std::uint64_t rendered_draws() const noexcept { return m_rendered_draws; }

private:
  struct DrawCmd {
    std::uint32_t first_vertex = 0;
    std::uint32_t vertex_count = 0;
    std::array<float, 16> mvp{};
  };

  VkDevice m_device = VK_NULL_HANDLE;
  VmaAllocator m_vma = nullptr;
  VkShaderModule m_vert_shader = VK_NULL_HANDLE;
  VkShaderModule m_frag_shader = VK_NULL_HANDLE;
  VkPipelineLayout m_pipeline_layout = VK_NULL_HANDLE;
  VkPipeline m_pipeline = VK_NULL_HANDLE;

  VkBuffer m_vtx_buffer = VK_NULL_HANDLE;
  VmaAllocation m_vtx_alloc = nullptr;
  void* m_vtx_mapped = nullptr;

  mutable std::mutex m_mutex;
  std::vector<mpt::gx::GxVertex> m_vertices;
  std::vector<DrawCmd> m_draws;
  std::uint64_t m_submitted_frames = 0;
  std::uint64_t m_rendered_draws = 0;
};

} // namespace mpt::vk
