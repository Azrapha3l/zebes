#include "mpt/gfx/vulkan/vk_context.hpp"
#include "mpt/diagnostics/log.hpp"
#include "mpt/platform/platform.hpp"

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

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

#include <imgui.h>
#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace mpt::vk {
namespace {

std::atomic<std::uint32_t> g_validation_errors{0};

constexpr char kPipelineCacheMagic[8] = {'M', 'P', 'T', 'V', 'K', 'P', 'C', '1'};
constexpr std::uint32_t kPipelineCacheScheme = 1;

struct PipelineCacheDiskHeader {
  char magic[8];
  std::uint32_t scheme;
  std::uint32_t vendor_id;
  std::uint32_t device_id;
  std::uint8_t pipeline_cache_uuid[VK_UUID_SIZE];
  std::uint64_t payload_size;
};

std::string uuid_to_hex(const std::uint8_t uuid[VK_UUID_SIZE]) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out(VK_UUID_SIZE * 2, '0');
  for (std::size_t i = 0; i < VK_UUID_SIZE; ++i) {
    out[i * 2 + 0] = kHex[(uuid[i] >> 4) & 0xFu];
    out[i * 2 + 1] = kHex[uuid[i] & 0xFu];
  }
  return out;
}

VKAPI_ATTR VkBool32 VKAPI_CALL vk_debug_callback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT,
    const VkDebugUtilsMessengerCallbackDataEXT* data,
    void*) {
  if (!data || !data->pMessage) {
    return VK_FALSE;
  }
  if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
    g_validation_errors.fetch_add(1, std::memory_order_relaxed);
    MPT_LOG_ERROR(mpt::diag::LogCategory::Vulkan, "Validation: {}", data->pMessage);
  } else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
    MPT_LOG_WARN(mpt::diag::LogCategory::Vulkan, "Validation: {}", data->pMessage);
  } else {
    MPT_LOG_DEBUG(mpt::diag::LogCategory::Vulkan, "Validation: {}", data->pMessage);
  }
  return VK_FALSE;
}

} // namespace

VkContext::~VkContext() {
  shutdown();
}

bool VkContext::init(SDL_Window* window,
                     const mpt::config::AppConfig& cfg,
                     const std::filesystem::path& cache_dir,
                     std::string* error_out) {
  shutdown();
  m_window = window;
  m_cache_dir = cache_dir;
  m_vsync = cfg.vsync;
  g_validation_errors.store(0, std::memory_order_relaxed);

  if (!create_instance(cfg.vulkan_validation, false, error_out)) {
    shutdown();
    return false;
  }

  if (!SDL_Vulkan_CreateSurface(m_window, m_instance, nullptr, &m_surface)) {
    if (error_out) {
      *error_out = std::string("SDL_Vulkan_CreateSurface failed: ") + SDL_GetError();
    }
    shutdown();
    return false;
  }

  if (!select_physical_device(cfg.gpu_uuid, false, error_out) ||
      !create_logical_device(false, error_out) ||
      !create_vma_allocator(error_out)) {
    shutdown();
    return false;
  }

  if (cfg.pipeline_cache_enabled) {
    load_pipeline_cache();
  } else {
    VkPipelineCacheCreateInfo pcci{};
    pcci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    vkCreatePipelineCache(m_device, &pcci, nullptr, &m_pipeline_cache);
  }

  if (!create_swapchain(error_out) || !create_command_and_sync_objects(error_out)) {
    shutdown();
    return false;
  }

  MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan,
               "Vulkan 1.3 initialized on '{}' (UUID={}, validation={})",
               active_gpu() ? active_gpu()->name : "Unknown",
               active_gpu() ? active_gpu()->uuid_hex : "",
               m_validation_active ? "ON" : "OFF");
  return true;
}

bool VkContext::init_headless(const mpt::config::AppConfig& cfg,
                              const std::filesystem::path& cache_dir,
                              std::string* error_out) {
  shutdown();
  m_window = nullptr;
  m_cache_dir = cache_dir;
  m_vsync = false;
  g_validation_errors.store(0, std::memory_order_relaxed);

  if (!create_instance(cfg.vulkan_validation, true, error_out)) {
    shutdown();
    return false;
  }

  if (!select_physical_device(cfg.gpu_uuid, true, error_out) ||
      !create_logical_device(true, error_out) ||
      !create_vma_allocator(error_out)) {
    shutdown();
    return false;
  }

  if (cfg.pipeline_cache_enabled) {
    load_pipeline_cache();
  } else {
    VkPipelineCacheCreateInfo pcci{};
    pcci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    vkCreatePipelineCache(m_device, &pcci, nullptr, &m_pipeline_cache);
  }

  MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan,
               "Vulkan 1.3 headless initialized on '{}' (UUID={}, validation={})",
               active_gpu() ? active_gpu()->name : "Unknown",
               active_gpu() ? active_gpu()->uuid_hex : "",
               m_validation_active ? "ON" : "OFF");
  return true;
}

void VkContext::shutdown() {
  if (m_device != VK_NULL_HANDLE) {
    vkDeviceWaitIdle(m_device);
  }
  shutdown_imgui_vulkan();
  save_pipeline_cache();

  if (m_timestamp_pool != VK_NULL_HANDLE) {
    vkDestroyQueryPool(m_device, m_timestamp_pool, nullptr);
    m_timestamp_pool = VK_NULL_HANDLE;
  }
  for (auto& f : m_frames) {
    if (f.in_flight != VK_NULL_HANDLE) {
      vkDestroyFence(m_device, f.in_flight, nullptr);
      f.in_flight = VK_NULL_HANDLE;
    }
    if (f.image_available != VK_NULL_HANDLE) {
      vkDestroySemaphore(m_device, f.image_available, nullptr);
      f.image_available = VK_NULL_HANDLE;
    }
    if (f.cmd_pool != VK_NULL_HANDLE) {
      vkDestroyCommandPool(m_device, f.cmd_pool, nullptr);
      f.cmd_pool = VK_NULL_HANDLE;
    }
    f.cmd = VK_NULL_HANDLE;
  }

  destroy_swapchain();

  if (m_pipeline_cache != VK_NULL_HANDLE) {
    vkDestroyPipelineCache(m_device, m_pipeline_cache, nullptr);
    m_pipeline_cache = VK_NULL_HANDLE;
  }
  if (m_vma) {
    vmaDestroyAllocator(m_vma);
    m_vma = nullptr;
  }
  if (m_device != VK_NULL_HANDLE) {
    vkDestroyDevice(m_device, nullptr);
    m_device = VK_NULL_HANDLE;
  }
  if (m_surface != VK_NULL_HANDLE && m_instance != VK_NULL_HANDLE) {
    SDL_Vulkan_DestroySurface(m_instance, m_surface, nullptr);
    m_surface = VK_NULL_HANDLE;
  }
  if (m_debug_messenger != VK_NULL_HANDLE && m_instance != VK_NULL_HANDLE) {
    auto destroy_fn = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(m_instance, "vkDestroyDebugUtilsMessengerEXT"));
    if (destroy_fn) {
      destroy_fn(m_instance, m_debug_messenger, nullptr);
    }
    m_debug_messenger = VK_NULL_HANDLE;
  }
  if (m_instance != VK_NULL_HANDLE) {
    vkDestroyInstance(m_instance, nullptr);
    m_instance = VK_NULL_HANDLE;
  }

  m_gpus.clear();
  m_active_gpu_index = -1;
  m_phys = VK_NULL_HANDLE;
  m_queue = VK_NULL_HANDLE;
  m_validation_active = false;
}

bool VkContext::create_instance(bool enable_validation, bool headless, std::string* error_out) {
  std::vector<const char*> extensions;
  if (!headless) {
    Uint32 sdl_ext_count = 0;
    const char* const* sdl_exts = SDL_Vulkan_GetInstanceExtensions(&sdl_ext_count);
    if (!sdl_exts) {
      if (error_out) {
        *error_out = std::string("SDL_Vulkan_GetInstanceExtensions failed: ") + SDL_GetError();
      }
      return false;
    }
    extensions.assign(sdl_exts, sdl_exts + sdl_ext_count);
  }

  std::uint32_t avail_ext_count = 0;
  vkEnumerateInstanceExtensionProperties(nullptr, &avail_ext_count, nullptr);
  std::vector<VkExtensionProperties> avail_exts(avail_ext_count);
  vkEnumerateInstanceExtensionProperties(nullptr, &avail_ext_count, avail_exts.data());

  const bool has_debug_utils = std::any_of(avail_exts.begin(), avail_exts.end(), [](const auto& ep) {
    return std::strcmp(ep.extensionName, VK_EXT_DEBUG_UTILS_EXTENSION_NAME) == 0;
  });
  if (has_debug_utils) {
    extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
  }

  bool use_validation = false;
  if (enable_validation) {
    std::uint32_t layer_count = 0;
    vkEnumerateInstanceLayerProperties(&layer_count, nullptr);
    std::vector<VkLayerProperties> layers(layer_count);
    vkEnumerateInstanceLayerProperties(&layer_count, layers.data());
    const bool has_khronos = std::any_of(layers.begin(), layers.end(), [](const auto& lp) {
      return std::strcmp(lp.layerName, "VK_LAYER_KHRONOS_validation") == 0;
    });
    if (has_khronos && has_debug_utils) {
      use_validation = true;
    } else {
      MPT_LOG_WARN(mpt::diag::LogCategory::Vulkan,
                   "VK_LAYER_KHRONOS_validation unavailable; continuing without validation.");
    }
  }

  VkApplicationInfo app_info{};
  app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
  app_info.pApplicationName = "Zebes";
  app_info.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
  app_info.pEngineName = "Zebes-Runtime";
  app_info.engineVersion = VK_MAKE_VERSION(0, 1, 0);
  app_info.apiVersion = VK_API_VERSION_1_3;

  const char* validation_layer = "VK_LAYER_KHRONOS_validation";
  VkInstanceCreateInfo ci{};
  ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
  ci.pApplicationInfo = &app_info;
  ci.enabledExtensionCount = static_cast<std::uint32_t>(extensions.size());
  ci.ppEnabledExtensionNames = extensions.data();
  if (use_validation) {
    ci.enabledLayerCount = 1;
    ci.ppEnabledLayerNames = &validation_layer;
  }

  const VkResult r = m_hooks.create_instance ? m_hooks.create_instance(ci, &m_instance)
                                             : vkCreateInstance(&ci, nullptr, &m_instance);
  if (r != VK_SUCCESS) {
    if (error_out) {
      *error_out = "vkCreateInstance failed with VkResult " + std::to_string(static_cast<int>(r));
    }
    return false;
  }

  m_pfn_begin_label = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
      vkGetInstanceProcAddr(m_instance, "vkCmdBeginDebugUtilsLabelEXT"));
  m_pfn_end_label = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(
      vkGetInstanceProcAddr(m_instance, "vkCmdEndDebugUtilsLabelEXT"));
  m_pfn_set_name = reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(
      vkGetInstanceProcAddr(m_instance, "vkSetDebugUtilsObjectNameEXT"));

  if (use_validation) {
    auto create_fn = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(m_instance, "vkCreateDebugUtilsMessengerEXT"));
    if (create_fn) {
      VkDebugUtilsMessengerCreateInfoEXT dci{};
      dci.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
      dci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                            VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
      dci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                        VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                        VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
      dci.pfnUserCallback = vk_debug_callback;
      if (create_fn(m_instance, &dci, nullptr, &m_debug_messenger) == VK_SUCCESS) {
        m_validation_active = true;
      }
    }
  }
  return true;
}

bool VkContext::select_physical_device(const std::string& preferred_uuid,
                                       bool headless,
                                       std::string* error_out) {
  std::uint32_t count = 0;
  vkEnumeratePhysicalDevices(m_instance, &count, nullptr);
  if (count == 0) {
    if (error_out) {
      *error_out = "No Vulkan physical devices found.";
    }
    return false;
  }
  std::vector<VkPhysicalDevice> devices(count);
  vkEnumeratePhysicalDevices(m_instance, &count, devices.data());

  m_gpus.clear();
  for (VkPhysicalDevice pd : devices) {
    VkPhysicalDeviceDriverProperties driver_props{};
    driver_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
    VkPhysicalDeviceIDProperties id_props{};
    id_props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
    id_props.pNext = &driver_props;
    VkPhysicalDeviceProperties2 props2{};
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    props2.pNext = &id_props;
    vkGetPhysicalDeviceProperties2(pd, &props2);

    const auto& p = props2.properties;
    const char* type_name = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU     ? "discrete"
                            : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? "integrated"
                            : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU            ? "cpu"
                            : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU    ? "virtual"
                                                                                     : "other";
    // The startup log names every GPU, so a performance report shows which one rendered.
    MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan,
                 "GPU found: {} ({}, vendor {:04X} device {:04X}, Vulkan {}.{}.{}, driver {} {})", p.deviceName,
                 type_name, p.vendorID, p.deviceID, VK_API_VERSION_MAJOR(p.apiVersion),
                 VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion), driver_props.driverName,
                 driver_props.driverInfo);
    if (props2.properties.apiVersion < VK_API_VERSION_1_3) {
      MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "GPU skipped: {} has no Vulkan 1.3", p.deviceName);
      continue;
    }

    std::uint32_t q_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &q_count, nullptr);
    std::vector<VkQueueFamilyProperties> q_props(q_count);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &q_count, q_props.data());

    std::uint32_t chosen_q = UINT32_MAX;
    for (std::uint32_t qi = 0; qi < q_count; ++qi) {
      VkBool32 present = headless ? VK_TRUE : VK_FALSE;
      if (!headless) {
        vkGetPhysicalDeviceSurfaceSupportKHR(pd, qi, m_surface, &present);
      }
      const bool gfx_compute =
          (q_props[qi].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
          (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT);
      if (gfx_compute && present == VK_TRUE) {
        chosen_q = qi;
        break;
      }
    }
    if (chosen_q == UINT32_MAX) {
      MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "GPU skipped: {} has no graphics queue that can present here",
                   p.deviceName);
      continue;
    }

    GpuInfo info{};
    info.physical_device = pd;
    info.name = props2.properties.deviceName;
    info.uuid_hex = uuid_to_hex(id_props.deviceUUID);
    info.vendor_id = props2.properties.vendorID;
    info.device_id = props2.properties.deviceID;
    info.api_version = props2.properties.apiVersion;
    info.graphics_queue_family = chosen_q;
    info.is_discrete = (props2.properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
    m_gpus.push_back(std::move(info));
  }

  if (m_gpus.empty()) {
    if (error_out) {
      *error_out = "No Vulkan 1.3 capable GPU with graphics+compute+present queue found.";
    }
    return false;
  }

  m_active_gpu_index = -1;
  const char* reason = "first usable";
  if (m_hooks.physical_device) {
    reason = "the VR runtime's GPU";
    // VR: the GPU the headset's runtime renders on.
    const VkPhysicalDevice want = m_hooks.physical_device(m_instance);
    for (int i = 0; i < static_cast<int>(m_gpus.size()); ++i) {
      if (m_gpus[static_cast<std::size_t>(i)].physical_device == want) {
        m_active_gpu_index = i;
        break;
      }
    }
    if (m_active_gpu_index < 0) {
      if (error_out) {
        *error_out = "The VR runtime's GPU is not a usable Vulkan 1.3 device.";
      }
      return false;
    }
  }
  if (m_active_gpu_index < 0 && !preferred_uuid.empty()) {
    for (int i = 0; i < static_cast<int>(m_gpus.size()); ++i) {
      if (m_gpus[static_cast<std::size_t>(i)].uuid_hex == preferred_uuid) {
        m_active_gpu_index = i;
        reason = "chosen in the F1 menu";
        break;
      }
    }
  }
  if (m_active_gpu_index < 0) {
    for (int i = 0; i < static_cast<int>(m_gpus.size()); ++i) {
      if (m_gpus[static_cast<std::size_t>(i)].is_discrete) {
        m_active_gpu_index = i;
        reason = preferred_uuid.empty() ? "first discrete" : "first discrete; the F1 menu choice is not present";
        break;
      }
    }
  }
  if (m_active_gpu_index < 0) {
    m_active_gpu_index = 0;
  }

  m_phys = m_gpus[static_cast<std::size_t>(m_active_gpu_index)].physical_device;
  MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "GPU selected: {} ({})",
               m_gpus[static_cast<std::size_t>(m_active_gpu_index)].name, reason);
  m_queue_family = m_gpus[static_cast<std::size_t>(m_active_gpu_index)].graphics_queue_family;
  return true;
}

bool VkContext::create_logical_device(bool headless, std::string* error_out) {
  const float priority = 1.0f;
  VkDeviceQueueCreateInfo qci{};
  qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
  qci.queueFamilyIndex = m_queue_family;
  qci.queueCount = 1;
  qci.pQueuePriorities = &priority;

  const char* dev_exts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};

  VkPhysicalDeviceVulkan13Features vk13{};
  vk13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
  vk13.dynamicRendering = VK_TRUE;
  vk13.synchronization2 = VK_TRUE;
  // Required by Vulkan 1.3; the GX fragment shader's alpha test (`discard`) compiles to it.
  vk13.shaderDemoteToHelperInvocation = VK_TRUE;

  // GX logic ops (PE BP 0x41) map onto Vulkan logic ops when the GPU has them.
  VkPhysicalDeviceFeatures supported{};
  vkGetPhysicalDeviceFeatures(m_phys, &supported);
  VkPhysicalDeviceFeatures2 features2{};
  features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
  features2.pNext = &vk13;
  features2.features.logicOp = supported.logicOp;
  m_logic_op = supported.logicOp == VK_TRUE;
  // gx.vert writes gl_ClipDistance; every desktop Vulkan GPU has both features.
  if (supported.shaderClipDistance != VK_TRUE) {
    if (error_out) {
      *error_out = "Vulkan device lacks shaderClipDistance";
    }
    return false;
  }
  features2.features.shaderClipDistance = VK_TRUE;
  features2.features.depthClamp = supported.depthClamp;
  // Constant destination alpha with source-alpha blending (gx.frag DUAL_SOURCE).
  features2.features.dualSrcBlend = supported.dualSrcBlend;
  m_dual_src_blend = supported.dualSrcBlend == VK_TRUE;
  m_depth_clamp = supported.depthClamp == VK_TRUE;
  // BC1-BC7 textures from HD texture packs (DDS) are sampled as they are.
  features2.features.textureCompressionBC = supported.textureCompressionBC;
  m_bc_textures = supported.textureCompressionBC == VK_TRUE;

  VkDeviceCreateInfo dci{};
  dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
  dci.pNext = &features2;
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  if (!headless) {
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dev_exts;
  }

  const VkResult r = m_hooks.create_device ? m_hooks.create_device(m_phys, dci, &m_device)
                                           : vkCreateDevice(m_phys, &dci, nullptr, &m_device);
  if (r != VK_SUCCESS) {
    if (error_out) {
      *error_out = "vkCreateDevice failed with VkResult " + std::to_string(static_cast<int>(r));
    }
    return false;
  }

  vkGetDeviceQueue(m_device, m_queue_family, 0, &m_queue);
  set_object_name(VK_OBJECT_TYPE_DEVICE, reinterpret_cast<std::uint64_t>(m_device), "MPT_Device");
  set_object_name(VK_OBJECT_TYPE_QUEUE, reinterpret_cast<std::uint64_t>(m_queue), "MPT_GraphicsQueue");
  return true;
}

bool VkContext::create_vma_allocator(std::string* error_out) {
  VmaAllocatorCreateInfo aci{};
  aci.vulkanApiVersion = VK_API_VERSION_1_3;
  aci.physicalDevice = m_phys;
  aci.device = m_device;
  aci.instance = m_instance;
  const VkResult r = vmaCreateAllocator(&aci, &m_vma);
  if (r != VK_SUCCESS) {
    if (error_out) {
      *error_out = "vmaCreateAllocator failed with VkResult " + std::to_string(static_cast<int>(r));
    }
    return false;
  }
  return true;
}

void VkContext::load_pipeline_cache() {
  std::vector<std::uint8_t> initial_data;
  const auto path = m_cache_dir / "vk_pipelines.bin";
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (in.is_open()) {
    const auto sz = static_cast<std::size_t>(in.tellg());
    if (sz >= sizeof(PipelineCacheDiskHeader)) {
      in.seekg(0);
      PipelineCacheDiskHeader hdr{};
      in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
      VkPhysicalDeviceProperties props{};
      vkGetPhysicalDeviceProperties(m_phys, &props);
      const bool valid =
          std::memcmp(hdr.magic, kPipelineCacheMagic, 8) == 0 &&
          hdr.scheme == kPipelineCacheScheme &&
          hdr.vendor_id == props.vendorID &&
          hdr.device_id == props.deviceID &&
          std::memcmp(hdr.pipeline_cache_uuid, props.pipelineCacheUUID, VK_UUID_SIZE) == 0 &&
          hdr.payload_size == sz - sizeof(PipelineCacheDiskHeader);
      if (valid && hdr.payload_size > 0) {
        initial_data.resize(hdr.payload_size);
        in.read(reinterpret_cast<char*>(initial_data.data()),
                static_cast<std::streamsize>(hdr.payload_size));
        MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan,
                     "Loaded pipeline cache ({} bytes)", initial_data.size());
      } else {
        MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan,
                     "Discarded stale/incompatible pipeline cache.");
      }
    }
  }

  VkPipelineCacheCreateInfo pcci{};
  pcci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
  pcci.initialDataSize = initial_data.size();
  pcci.pInitialData = initial_data.empty() ? nullptr : initial_data.data();
  if (vkCreatePipelineCache(m_device, &pcci, nullptr, &m_pipeline_cache) != VK_SUCCESS) {
    pcci.initialDataSize = 0;
    pcci.pInitialData = nullptr;
    vkCreatePipelineCache(m_device, &pcci, nullptr, &m_pipeline_cache);
  }
}

void VkContext::save_pipeline_cache() const {
  if (m_device == VK_NULL_HANDLE || m_pipeline_cache == VK_NULL_HANDLE || m_cache_dir.empty()) {
    return;
  }
  std::size_t data_size = 0;
  if (vkGetPipelineCacheData(m_device, m_pipeline_cache, &data_size, nullptr) != VK_SUCCESS || data_size == 0) {
    return;
  }
  std::vector<std::uint8_t> buf(sizeof(PipelineCacheDiskHeader) + data_size);
  if (vkGetPipelineCacheData(m_device, m_pipeline_cache, &data_size,
                             buf.data() + sizeof(PipelineCacheDiskHeader)) != VK_SUCCESS) {
    return;
  }
  VkPhysicalDeviceProperties props{};
  vkGetPhysicalDeviceProperties(m_phys, &props);
  PipelineCacheDiskHeader hdr{};
  std::memcpy(hdr.magic, kPipelineCacheMagic, 8);
  hdr.scheme = kPipelineCacheScheme;
  hdr.vendor_id = props.vendorID;
  hdr.device_id = props.deviceID;
  std::memcpy(hdr.pipeline_cache_uuid, props.pipelineCacheUUID, VK_UUID_SIZE);
  hdr.payload_size = data_size;
  std::memcpy(buf.data(), &hdr, sizeof(hdr));
  buf.resize(sizeof(PipelineCacheDiskHeader) + data_size);

  std::string err;
  mpt::platform::atomic_write_file(m_cache_dir / "vk_pipelines.bin", buf, &err);
}

bool VkContext::save_pipeline_cache_tag(bool prepared) const {
  if (m_device == VK_NULL_HANDLE || m_cache_dir.empty()) {
    return false;
  }
  const GpuInfo* gpu = active_gpu();
  if (!gpu) {
    return false;
  }
  char tag[512]{};
  std::snprintf(tag, sizeof(tag),
                "scheme=%u\nprepared=%d\nvendor=0x%04X\ndevice=0x%04X\nuuid=%s\ngpu=%s\n",
                kPipelineCacheScheme,
                prepared ? 1 : 0,
                gpu->vendor_id,
                gpu->device_id,
                gpu->uuid_hex.c_str(),
                gpu->name.c_str());
  const std::string s(tag);
  std::string err;
  return mpt::platform::atomic_write_file(
      m_cache_dir / "vk_pipelines.tag",
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()),
      &err);
}

void VkContext::clear_pipeline_cache() {
  if (m_device == VK_NULL_HANDLE) {
    return;
  }
  vkDeviceWaitIdle(m_device);
  if (m_pipeline_cache != VK_NULL_HANDLE) {
    vkDestroyPipelineCache(m_device, m_pipeline_cache, nullptr);
    m_pipeline_cache = VK_NULL_HANDLE;
  }
  std::error_code ec;
  std::filesystem::remove(m_cache_dir / "vk_pipelines.bin", ec);

  VkPipelineCacheCreateInfo pcci{};
  pcci.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
  vkCreatePipelineCache(m_device, &pcci, nullptr, &m_pipeline_cache);
  MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "Pipeline cache cleared.");
}

std::uint64_t VkContext::pipeline_cache_bytes() const noexcept {
  if (m_device == VK_NULL_HANDLE || m_pipeline_cache == VK_NULL_HANDLE) {
    return 0;
  }
  std::size_t sz = 0;
  vkGetPipelineCacheData(m_device, m_pipeline_cache, &sz, nullptr);
  return static_cast<std::uint64_t>(sz);
}

bool VkContext::create_swapchain(std::string* error_out) {
  VkSurfaceCapabilitiesKHR caps{};
  vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_phys, m_surface, &caps);

  int win_w = 0, win_h = 0;
  SDL_GetWindowSizeInPixels(m_window, &win_w, &win_h);
  if (win_w <= 0 || win_h <= 0) {
    m_swapchain_extent = {0, 0};
    return true;
  }

  if (caps.currentExtent.width != UINT32_MAX) {
    m_swapchain_extent = caps.currentExtent;
  } else {
    m_swapchain_extent.width = std::clamp(static_cast<std::uint32_t>(win_w),
                                          caps.minImageExtent.width, caps.maxImageExtent.width);
    m_swapchain_extent.height = std::clamp(static_cast<std::uint32_t>(win_h),
                                           caps.minImageExtent.height, caps.maxImageExtent.height);
  }

  std::uint32_t fmt_count = 0;
  vkGetPhysicalDeviceSurfaceFormatsKHR(m_phys, m_surface, &fmt_count, nullptr);
  std::vector<VkSurfaceFormatKHR> formats(fmt_count);
  vkGetPhysicalDeviceSurfaceFormatsKHR(m_phys, m_surface, &fmt_count, formats.data());

  VkSurfaceFormatKHR chosen_fmt = formats.front();
  for (const auto& f : formats) {
    if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
        f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
      chosen_fmt = f;
      break;
    }
  }
  m_swapchain_format = chosen_fmt.format;

  std::uint32_t pm_count = 0;
  vkGetPhysicalDeviceSurfacePresentModesKHR(m_phys, m_surface, &pm_count, nullptr);
  std::vector<VkPresentModeKHR> modes(pm_count);
  vkGetPhysicalDeviceSurfacePresentModesKHR(m_phys, m_surface, &pm_count, modes.data());

  VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;
  if (!m_vsync) {
    if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_MAILBOX_KHR) != modes.end()) {
      present_mode = VK_PRESENT_MODE_MAILBOX_KHR;
    } else if (std::find(modes.begin(), modes.end(), VK_PRESENT_MODE_IMMEDIATE_KHR) != modes.end()) {
      present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
    }
  }

  std::uint32_t image_count = caps.minImageCount + 1;
  if (caps.maxImageCount > 0 && image_count > caps.maxImageCount) {
    image_count = caps.maxImageCount;
  }

  VkSwapchainCreateInfoKHR sci{};
  sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
  sci.surface = m_surface;
  sci.minImageCount = image_count;
  sci.imageFormat = chosen_fmt.format;
  sci.imageColorSpace = chosen_fmt.colorSpace;
  sci.imageExtent = m_swapchain_extent;
  sci.imageArrayLayers = 1;
  sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
  sci.preTransform = caps.currentTransform;
  sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
  sci.presentMode = present_mode;
  sci.clipped = VK_TRUE;

  const VkResult r = vkCreateSwapchainKHR(m_device, &sci, nullptr, &m_swapchain);
  if (r != VK_SUCCESS) {
    if (error_out) {
      *error_out = "vkCreateSwapchainKHR failed with VkResult " + std::to_string(static_cast<int>(r));
    }
    return false;
  }

  std::uint32_t actual_count = 0;
  vkGetSwapchainImagesKHR(m_device, m_swapchain, &actual_count, nullptr);
  m_swapchain_images.resize(actual_count);
  vkGetSwapchainImagesKHR(m_device, m_swapchain, &actual_count, m_swapchain_images.data());

  m_swapchain_views.resize(actual_count);
  m_render_finished.resize(actual_count);
  for (std::uint32_t i = 0; i < actual_count; ++i) {
    VkImageViewCreateInfo ivci{};
    ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    ivci.image = m_swapchain_images[i];
    ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    ivci.format = m_swapchain_format;
    ivci.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    ivci.subresourceRange.levelCount = 1;
    ivci.subresourceRange.layerCount = 1;
    if (vkCreateImageView(m_device, &ivci, nullptr, &m_swapchain_views[i]) != VK_SUCCESS) {
      if (error_out) {
        *error_out = "vkCreateImageView failed.";
      }
      return false;
    }

    VkSemaphoreCreateInfo sci_sem{};
    sci_sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (vkCreateSemaphore(m_device, &sci_sem, nullptr, &m_render_finished[i]) != VK_SUCCESS) {
      if (error_out) {
        *error_out = "vkCreateSemaphore failed.";
      }
      return false;
    }
  }

  m_swapchain_dirty = false;
  return true;
}

void VkContext::destroy_swapchain() {
  for (VkSemaphore sem : m_render_finished) {
    if (sem != VK_NULL_HANDLE) {
      vkDestroySemaphore(m_device, sem, nullptr);
    }
  }
  m_render_finished.clear();
  for (VkImageView iv : m_swapchain_views) {
    if (iv != VK_NULL_HANDLE) {
      vkDestroyImageView(m_device, iv, nullptr);
    }
  }
  m_swapchain_views.clear();
  m_swapchain_images.clear();
  if (m_swapchain != VK_NULL_HANDLE) {
    vkDestroySwapchainKHR(m_device, m_swapchain, nullptr);
    m_swapchain = VK_NULL_HANDLE;
  }
}

bool VkContext::create_command_and_sync_objects(std::string* error_out) {
  {
    // GPU frame timing (optional: skipped if the queue has no timestamps).
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(m_phys, &props);
    std::uint32_t qf_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(m_phys, &qf_count, nullptr);
    std::vector<VkQueueFamilyProperties> qfs(qf_count);
    vkGetPhysicalDeviceQueueFamilyProperties(m_phys, &qf_count, qfs.data());
    if (m_queue_family < qf_count && qfs[m_queue_family].timestampValidBits != 0u &&
        props.limits.timestampPeriod > 0.0f) {
      VkQueryPoolCreateInfo qpci{};
      qpci.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
      qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
      qpci.queryCount = 2u * kFramesInFlight;
      if (vkCreateQueryPool(m_device, &qpci, nullptr, &m_timestamp_pool) == VK_SUCCESS) {
        m_timestamp_period_ns = props.limits.timestampPeriod;
      }
    }
  }
  for (std::uint32_t i = 0; i < kFramesInFlight; ++i) {
    VkCommandPoolCreateInfo cpci{};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = m_queue_family;
    if (vkCreateCommandPool(m_device, &cpci, nullptr, &m_frames[i].cmd_pool) != VK_SUCCESS) {
      if (error_out) {
        *error_out = "vkCreateCommandPool failed.";
      }
      return false;
    }

    VkCommandBufferAllocateInfo cbai{};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = m_frames[i].cmd_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(m_device, &cbai, &m_frames[i].cmd) != VK_SUCCESS) {
      if (error_out) {
        *error_out = "vkAllocateCommandBuffers failed.";
      }
      return false;
    }

    VkSemaphoreCreateInfo sci{};
    sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (vkCreateSemaphore(m_device, &sci, nullptr, &m_frames[i].image_available) != VK_SUCCESS) {
      if (error_out) {
        *error_out = "vkCreateSemaphore failed.";
      }
      return false;
    }

    VkFenceCreateInfo fci{};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (vkCreateFence(m_device, &fci, nullptr, &m_frames[i].in_flight) != VK_SUCCESS) {
      if (error_out) {
        *error_out = "vkCreateFence failed.";
      }
      return false;
    }
  }
  return true;
}

void VkContext::set_vsync(bool vsync) {
  if (m_vsync != vsync) {
    m_vsync = vsync;
    m_swapchain_dirty = true;
  }
}

bool VkContext::init_imgui_vulkan() {
  if (m_imgui_initialized || m_device == VK_NULL_HANDLE) {
    return m_imgui_initialized;
  }

  ImGui_ImplVulkan_InitInfo ii{};
  ii.ApiVersion = VK_API_VERSION_1_3;
  ii.Instance = m_instance;
  ii.PhysicalDevice = m_phys;
  ii.Device = m_device;
  ii.QueueFamily = m_queue_family;
  ii.Queue = m_queue;
  ii.DescriptorPoolSize = 64;
  ii.MinImageCount = 2;
  ii.ImageCount = std::max<std::uint32_t>(3u, static_cast<std::uint32_t>(m_swapchain_images.size()));
  ii.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
  ii.PipelineCache = m_pipeline_cache;
  ii.UseDynamicRendering = true;
  ii.PipelineRenderingCreateInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR;
  ii.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
  ii.PipelineRenderingCreateInfo.pColorAttachmentFormats = &m_swapchain_format;

  m_imgui_initialized = ImGui_ImplVulkan_Init(&ii);
  if (!m_imgui_initialized) {
    MPT_LOG_ERROR(mpt::diag::LogCategory::Vulkan, "ImGui_ImplVulkan_Init failed.");
  }
  return m_imgui_initialized;
}

void VkContext::shutdown_imgui_vulkan() {
  if (!m_imgui_initialized) {
    return;
  }
  vkDeviceWaitIdle(m_device);
  if (ImGui::GetCurrentContext()) {
    ImGui_ImplVulkan_Shutdown();
  }
  m_imgui_initialized = false;
}

bool VkContext::render_frame(const std::function<void(VkCommandBuffer, VkExtent2D)>& draw_overlay) {
  return render_frame({}, draw_overlay);
}

bool VkContext::render_frame(const std::function<void(VkCommandBuffer, std::uint32_t)>& prepass,
                             const std::function<void(VkCommandBuffer, VkExtent2D)>& draw_overlay) {
  if (m_device == VK_NULL_HANDLE) {
    return false;
  }

  int w = 0, h = 0;
  SDL_GetWindowSizeInPixels(m_window, &w, &h);
  if (w <= 0 || h <= 0) {
    return true;
  }

  if (m_swapchain_dirty || m_swapchain == VK_NULL_HANDLE ||
      m_swapchain_extent.width != static_cast<std::uint32_t>(w) ||
      m_swapchain_extent.height != static_cast<std::uint32_t>(h)) {
    vkDeviceWaitIdle(m_device);
    destroy_swapchain();
    if (!create_swapchain(nullptr)) {
      return false;
    }
    if (m_swapchain == VK_NULL_HANDLE) {
      return true;
    }
  }

  FrameSync& frame = m_frames[m_frame_index];
  const std::uint64_t t0 = mpt::platform::now_ns();
  if (m_timing.start_ns == 0u) {
    m_timing.start_ns = t0;
  }
  vkWaitForFences(m_device, 1, &frame.in_flight, VK_TRUE, UINT64_MAX);
  record_gpu_time(m_frame_index);
  const std::uint64_t t1 = mpt::platform::now_ns();

  std::uint32_t image_idx = 0;
  const VkResult acq = vkAcquireNextImageKHR(
      m_device, m_swapchain, UINT64_MAX, frame.image_available, VK_NULL_HANDLE, &image_idx);
  const std::uint64_t t2 = mpt::platform::now_ns();
  if (acq == VK_ERROR_OUT_OF_DATE_KHR) {
    m_swapchain_dirty = true;
    return true;
  }
  if (acq != VK_SUCCESS && acq != VK_SUBOPTIMAL_KHR) {
    MPT_LOG_WARN(mpt::diag::LogCategory::Vulkan,
                 "vkAcquireNextImageKHR failed ({})", static_cast<int>(acq));
    return false;
  }

  vkResetFences(m_device, 1, &frame.in_flight);
  vkResetCommandPool(m_device, frame.cmd_pool, 0);

  VkCommandBufferBeginInfo cbbi{};
  cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
  cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  vkBeginCommandBuffer(frame.cmd, &cbbi);

  begin_debug_label(frame.cmd, "MPT_Frame", 0.16f, 0.72f, 0.88f);
  if (m_timestamp_pool != VK_NULL_HANDLE) {
    vkCmdResetQueryPool(frame.cmd, m_timestamp_pool, 2u * m_frame_index, 2u);
    vkCmdWriteTimestamp(frame.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, m_timestamp_pool, 2u * m_frame_index);
  }
  if (prepass) {
    prepass(frame.cmd, m_frame_index);
  }
  const std::uint64_t t3 = mpt::platform::now_ns();

  VkImageMemoryBarrier2 to_color{};
  to_color.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
  to_color.srcStageMask = VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT;
  to_color.srcAccessMask = 0;
  to_color.dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
  to_color.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
  to_color.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  to_color.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  to_color.image = m_swapchain_images[image_idx];
  to_color.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

  VkDependencyInfo dep_begin{};
  dep_begin.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  dep_begin.imageMemoryBarrierCount = 1;
  dep_begin.pImageMemoryBarriers = &to_color;
  vkCmdPipelineBarrier2(frame.cmd, &dep_begin);

  VkRenderingAttachmentInfo color_att{};
  color_att.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
  color_att.imageView = m_swapchain_views[image_idx];
  color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  color_att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  color_att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  color_att.clearValue.color = {{0.025f, 0.045f, 0.065f, 1.0f}};

  VkRenderingInfo ri{};
  ri.sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
  ri.renderArea = {{0, 0}, m_swapchain_extent};
  ri.layerCount = 1;
  ri.colorAttachmentCount = 1;
  ri.pColorAttachments = &color_att;

  vkCmdBeginRendering(frame.cmd, &ri);
  if (draw_overlay) {
    begin_debug_label(frame.cmd, "MPT_VisorUI", 0.96f, 0.62f, 0.18f);
    draw_overlay(frame.cmd, m_swapchain_extent);
    end_debug_label(frame.cmd);
  }
  vkCmdEndRendering(frame.cmd);

  VkImageMemoryBarrier2 to_present{};
  to_present.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
  to_present.srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
  to_present.srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
  to_present.dstStageMask = VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT;
  to_present.dstAccessMask = 0;
  to_present.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
  to_present.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  to_present.image = m_swapchain_images[image_idx];
  to_present.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

  VkDependencyInfo dep_end{};
  dep_end.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO;
  dep_end.imageMemoryBarrierCount = 1;
  dep_end.pImageMemoryBarriers = &to_present;
  vkCmdPipelineBarrier2(frame.cmd, &dep_end);

  end_debug_label(frame.cmd);
  if (m_timestamp_pool != VK_NULL_HANDLE) {
    vkCmdWriteTimestamp(frame.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, m_timestamp_pool, 2u * m_frame_index + 1u);
    m_timestamp_written[m_frame_index] = true;
  }
  vkEndCommandBuffer(frame.cmd);
  const std::uint64_t t4 = mpt::platform::now_ns();

  const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
  VkSubmitInfo submit{};
  submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
  submit.waitSemaphoreCount = 1;
  submit.pWaitSemaphores = &frame.image_available;
  submit.pWaitDstStageMask = &wait_stage;
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &frame.cmd;
  submit.signalSemaphoreCount = 1;
  submit.pSignalSemaphores = &m_render_finished[image_idx];

  const VkResult sub_res = vkQueueSubmit(m_queue, 1, &submit, frame.in_flight);
  if (sub_res != VK_SUCCESS) {
    MPT_LOG_ERROR(mpt::diag::LogCategory::Vulkan,
                  "vkQueueSubmit failed ({})", static_cast<int>(sub_res));
    return false;
  }

  VkPresentInfoKHR pi{};
  pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
  pi.waitSemaphoreCount = 1;
  pi.pWaitSemaphores = &m_render_finished[image_idx];
  pi.swapchainCount = 1;
  pi.pSwapchains = &m_swapchain;
  pi.pImageIndices = &image_idx;

  const std::uint64_t t5 = mpt::platform::now_ns();
  const VkResult pres = vkQueuePresentKHR(m_queue, &pi);
  if (pres == VK_ERROR_OUT_OF_DATE_KHR || pres == VK_SUBOPTIMAL_KHR) {
    m_swapchain_dirty = true;
  }
  const std::uint64_t t6 = mpt::platform::now_ns();

  const auto ms = [](std::uint64_t a, std::uint64_t b) { return static_cast<double>(b - a) * 1e-6; };
  m_timing.fence += ms(t0, t1);
  m_timing.acquire += ms(t1, t2);
  m_timing.prepass += ms(t2, t3);
  m_timing.overlay += ms(t3, t4);
  m_timing.submit += ms(t4, t5);
  m_timing.present += ms(t5, t6);
  if (++m_timing.frames >= kTimingWindow) {
    log_timing_window();
  }

  m_frame_index = (m_frame_index + 1) % kFramesInFlight;
  return true;
}

void VkContext::record_gpu_time(std::uint32_t slot) {
  // The slot's fence has signalled, so its timestamps from the previous use are available.
  if (m_timestamp_pool == VK_NULL_HANDLE || !m_timestamp_written[slot]) {
    return;
  }
  std::uint64_t ts[2] = {0, 0};
  if (vkGetQueryPoolResults(m_device, m_timestamp_pool, 2u * slot, 2u, sizeof(ts), ts, sizeof(std::uint64_t),
                            VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
      ts[1] >= ts[0]) {
    const double gpu_ms = static_cast<double>(ts[1] - ts[0]) * static_cast<double>(m_timestamp_period_ns) * 1e-6;
    m_timing.gpu += gpu_ms;
    m_timing.gpu_max = std::max(m_timing.gpu_max, gpu_ms);
    ++m_timing.gpu_frames;
  }
}

void VkContext::log_timing_window() {
  const double n = static_cast<double>(m_timing.frames);
  const double gn = m_timing.gpu_frames != 0u ? static_cast<double>(m_timing.gpu_frames) : 1.0;
  const double wall = static_cast<double>(mpt::platform::now_ns() - m_timing.start_ns) * 1e-6 / n;
  MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan,
               "RenderTiming: {} frames {}x{}, {:.2f} ms/frame wall; host ms/frame: fence {:.2f}, acquire {:.2f}, prepare {:.2f}, "
               "draw {:.2f}, submit {:.2f}, present {:.2f}; GPU ms/frame {:.2f} (max {:.2f})",
               m_timing.frames, m_swapchain_extent.width, m_swapchain_extent.height, wall, m_timing.fence / n,
               m_timing.acquire / n, m_timing.prepass / n, m_timing.overlay / n, m_timing.submit / n,
               m_timing.present / n, m_timing.gpu / gn, m_timing.gpu_max);
  m_timing = TimingAccum{};
}

const GpuInfo* VkContext::active_gpu() const noexcept {
  if (m_active_gpu_index < 0 || m_active_gpu_index >= static_cast<int>(m_gpus.size())) {
    return nullptr;
  }
  return &m_gpus[static_cast<std::size_t>(m_active_gpu_index)];
}

std::uint32_t VkContext::validation_error_count() const noexcept {
  return g_validation_errors.load(std::memory_order_relaxed);
}

void VkContext::begin_debug_label(VkCommandBuffer cmd, const char* name, float r, float g, float b) {
  if (!m_pfn_begin_label || !name) {
    return;
  }
  VkDebugUtilsLabelEXT lbl{};
  lbl.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
  lbl.pLabelName = name;
  lbl.color[0] = r;
  lbl.color[1] = g;
  lbl.color[2] = b;
  lbl.color[3] = 1.0f;
  m_pfn_begin_label(cmd, &lbl);
}

void VkContext::end_debug_label(VkCommandBuffer cmd) {
  if (m_pfn_end_label) {
    m_pfn_end_label(cmd);
  }
}

void VkContext::set_object_name(VkObjectType type, std::uint64_t handle, const char* name) {
  if (!m_pfn_set_name || !name) {
    return;
  }
  VkDebugUtilsObjectNameInfoEXT info{};
  info.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT;
  info.objectType = type;
  info.objectHandle = handle;
  info.pObjectName = name;
  m_pfn_set_name(m_device, &info);
}

} // namespace mpt::vk
