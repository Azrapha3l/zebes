#pragma once

#include "mpt/config/config.hpp"

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

struct SDL_Window;
struct VmaAllocator_T;
using VmaAllocator = VmaAllocator_T*;

namespace mpt::vk {

struct GpuInfo {
  VkPhysicalDevice physical_device = VK_NULL_HANDLE;
  std::string name;
  std::string uuid_hex;
  std::uint32_t vendor_id = 0;
  std::uint32_t device_id = 0;
  std::uint32_t api_version = 0;
  std::uint32_t graphics_queue_family = 0;
  bool is_discrete = false;
};

// Replacements for the plain Vulkan calls that create the instance, pick the GPU and create the
// device. VR mode sets them: an OpenXR runtime (XR_KHR_vulkan_enable2) creates the instance and
// device itself, adding the extensions it needs, and names the GPU the headset is attached to.
struct VkCreateHooks {
  std::function<VkResult(const VkInstanceCreateInfo&, VkInstance*)> create_instance;
  std::function<VkPhysicalDevice(VkInstance)> physical_device;
  std::function<VkResult(VkPhysicalDevice, const VkDeviceCreateInfo&, VkDevice*)> create_device;
};

class VkContext {
public:
  // Before init(): VR mode's instance, GPU and device creation (see VkCreateHooks).
  void set_create_hooks(VkCreateHooks hooks) { m_hooks = std::move(hooks); }
  VkInstance instance() const noexcept { return m_instance; }
  VkQueue queue() const noexcept { return m_queue; }
  std::uint32_t queue_family() const noexcept { return m_queue_family; }
  static constexpr std::uint32_t kFramesInFlight = 2;

  VkContext() = default;
  ~VkContext();

  VkContext(const VkContext&) = delete;
  VkContext& operator=(const VkContext&) = delete;

  bool init(SDL_Window* window,
            const mpt::config::AppConfig& cfg,
            const std::filesystem::path& cache_dir,
            std::string* error_out = nullptr);
  bool init_headless(const mpt::config::AppConfig& cfg,
                     const std::filesystem::path& cache_dir,
                     std::string* error_out = nullptr);
  void shutdown();

  void set_vsync(bool vsync);
  void request_swapchain_rebuild() noexcept { m_swapchain_dirty = true; }

  // Renders one frame, calling `draw_overlay(cmd, extent)` inside dynamic rendering.
  bool render_frame(const std::function<void(VkCommandBuffer, VkExtent2D)>& draw_overlay);
  // As above; `prepass(cmd, slot)` runs first, outside any rendering, after the fence of frame
  // slot `slot` (0..kFramesInFlight-1) has signalled, so per-slot resources may be reused.
  bool render_frame(const std::function<void(VkCommandBuffer, std::uint32_t)>& prepass,
                    const std::function<void(VkCommandBuffer, VkExtent2D)>& draw_overlay);

  bool init_imgui_vulkan();
  void shutdown_imgui_vulkan();

  void clear_pipeline_cache();
  void save_pipeline_cache() const;
  bool save_pipeline_cache_tag(bool prepared) const;

  const std::vector<GpuInfo>& available_gpus() const noexcept { return m_gpus; }
  int active_gpu_index() const noexcept { return m_active_gpu_index; }
  const GpuInfo* active_gpu() const noexcept;
  bool validation_active() const noexcept { return m_validation_active; }
  std::uint32_t validation_error_count() const noexcept;
  VkExtent2D swapchain_extent() const noexcept { return m_swapchain_extent; }
  std::uint64_t pipeline_cache_bytes() const noexcept;
  VkDevice device() const noexcept { return m_device; }
  VmaAllocator allocator() const noexcept { return m_vma; }
  VkFormat swapchain_format() const noexcept { return m_swapchain_format; }
  VkPipelineCache pipeline_cache() const noexcept { return m_pipeline_cache; }
  // Optional device features enabled when the GPU has them.
  bool logic_op_enabled() const noexcept { return m_logic_op; }
  // Depth clamping plus clip distances (GX depth ranges past the far plane clamp, not clip).
  bool depth_clamp_enabled() const noexcept { return m_depth_clamp; }
  bool dual_src_blend_enabled() const noexcept { return m_dual_src_blend; }
  bool bc_textures() const noexcept { return m_bc_textures; }
  VkPhysicalDevice physical() const noexcept { return m_phys; }

  void begin_debug_label(VkCommandBuffer cmd, const char* name, float r = 0.22f, float g = 0.85f, float b = 0.96f);
  void end_debug_label(VkCommandBuffer cmd);

private:
  bool create_instance(bool enable_validation, bool headless, std::string* error_out);
  bool select_physical_device(const std::string& preferred_uuid, bool headless, std::string* error_out);
  bool create_logical_device(bool headless, std::string* error_out);
  bool create_vma_allocator(std::string* error_out);
  bool create_swapchain(std::string* error_out);
  void destroy_swapchain();
  bool create_command_and_sync_objects(std::string* error_out);
  void load_pipeline_cache();
  void set_object_name(VkObjectType type, std::uint64_t handle, const char* name);

  struct FrameSync {
    VkCommandPool cmd_pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkSemaphore image_available = VK_NULL_HANDLE;
    VkFence in_flight = VK_NULL_HANDLE;
  };

  SDL_Window* m_window = nullptr;
  std::filesystem::path m_cache_dir;

  VkCreateHooks m_hooks;
  VkInstance m_instance = VK_NULL_HANDLE;
  VkDebugUtilsMessengerEXT m_debug_messenger = VK_NULL_HANDLE;
  bool m_validation_active = false;
  VkSurfaceKHR m_surface = VK_NULL_HANDLE;

  std::vector<GpuInfo> m_gpus;
  int m_active_gpu_index = -1;
  VkPhysicalDevice m_phys = VK_NULL_HANDLE;
  VkDevice m_device = VK_NULL_HANDLE;
  VkQueue m_queue = VK_NULL_HANDLE;
  bool m_logic_op = false;
  bool m_depth_clamp = false;
  bool m_dual_src_blend = false;
  bool m_bc_textures = false;
  std::uint32_t m_queue_family = 0;

  VmaAllocator m_vma = nullptr;
  VkPipelineCache m_pipeline_cache = VK_NULL_HANDLE;

  VkSwapchainKHR m_swapchain = VK_NULL_HANDLE;
  VkFormat m_swapchain_format = VK_FORMAT_B8G8R8A8_UNORM;
  VkExtent2D m_swapchain_extent{};
  std::vector<VkImage> m_swapchain_images;
  std::vector<VkImageView> m_swapchain_views;
  std::vector<VkSemaphore> m_render_finished;
  bool m_vsync = true;
  bool m_swapchain_dirty = false;

  std::array<FrameSync, kFramesInFlight> m_frames{};
  std::uint32_t m_frame_index = 0;

  // Frame timing, logged as "RenderTiming" every kTimingWindow frames: host time per stage of
  // render_frame and GPU time per frame (timestamp queries, two per frame slot).
  static constexpr std::uint32_t kTimingWindow = 300;
  struct TimingAccum {
    double fence = 0, acquire = 0, prepass = 0, overlay = 0, submit = 0, present = 0, gpu = 0, gpu_max = 0;
    std::uint32_t frames = 0, gpu_frames = 0;
    std::uint64_t start_ns = 0;
  };
  TimingAccum m_timing{};
  VkQueryPool m_timestamp_pool = VK_NULL_HANDLE;
  float m_timestamp_period_ns = 0.0f;
  std::array<bool, kFramesInFlight> m_timestamp_written{};
  void record_gpu_time(std::uint32_t slot);
  void log_timing_window();
  bool m_imgui_initialized = false;

  PFN_vkCmdBeginDebugUtilsLabelEXT m_pfn_begin_label = nullptr;
  PFN_vkCmdEndDebugUtilsLabelEXT m_pfn_end_label = nullptr;
  PFN_vkSetDebugUtilsObjectNameEXT m_pfn_set_name = nullptr;
};

} // namespace mpt::vk
