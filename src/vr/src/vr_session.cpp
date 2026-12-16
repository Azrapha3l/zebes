#include "mpt/vr/vr_session.hpp"

#include "mpt/diagnostics/log.hpp"
#include "mpt/platform/platform.hpp"

#define XR_NO_PROTOTYPES 1
#define XR_USE_GRAPHICS_API_VULKAN 1
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace mpt::vr {
namespace {

#define MPT_XR_FUNCS(X)                                                                                                \
  X(xrGetInstanceProperties)                                                                                           \
  X(xrGetSystem)                                                                                                       \
  X(xrGetSystemProperties)                                                                                             \
  X(xrDestroyInstance)                                                                                                 \
  X(xrPollEvent)                                                                                                       \
  X(xrResultToString)                                                                                                  \
  X(xrGetVulkanGraphicsRequirements2KHR)                                                                               \
  X(xrCreateVulkanInstanceKHR)                                                                                         \
  X(xrGetVulkanGraphicsDevice2KHR)                                                                                     \
  X(xrCreateVulkanDeviceKHR)                                                                                           \
  X(xrCreateSession)                                                                                                   \
  X(xrDestroySession)                                                                                                  \
  X(xrBeginSession)                                                                                                    \
  X(xrEndSession)                                                                                                      \
  X(xrCreateReferenceSpace)                                                                                            \
  X(xrDestroySpace)                                                                                                    \
  X(xrLocateSpace)                                                                                                     \
  X(xrEnumerateViewConfigurationViews)                                                                                 \
  X(xrEnumerateSwapchainFormats)                                                                                       \
  X(xrCreateSwapchain)                                                                                                 \
  X(xrDestroySwapchain)                                                                                                \
  X(xrEnumerateSwapchainImages)                                                                                        \
  X(xrAcquireSwapchainImage)                                                                                           \
  X(xrWaitSwapchainImage)                                                                                              \
  X(xrReleaseSwapchainImage)                                                                                           \
  X(xrWaitFrame)                                                                                                       \
  X(xrBeginFrame)                                                                                                      \
  X(xrEndFrame)                                                                                                        \
  X(xrLocateViews)                                                                                                     \
  X(xrStringToPath)                                                                                                    \
  X(xrCreateActionSet)                                                                                                 \
  X(xrDestroyActionSet)                                                                                                \
  X(xrCreateAction)                                                                                                    \
  X(xrCreateActionSpace)                                                                                               \
  X(xrSuggestInteractionProfileBindings)                                                                               \
  X(xrAttachSessionActionSets)                                                                                         \
  X(xrSyncActions)                                                                                                     \
  X(xrGetActionStateBoolean)                                                                                           \
  X(xrGetActionStateFloat)                                                                                             \
  X(xrGetActionStateVector2f)

struct XrFns {
  PFN_xrGetInstanceProcAddr xrGetInstanceProcAddr = nullptr;
  PFN_xrEnumerateInstanceExtensionProperties xrEnumerateInstanceExtensionProperties = nullptr;
  PFN_xrCreateInstance xrCreateInstance = nullptr;
#define MPT_XR_DECL(name) PFN_##name name = nullptr;
  MPT_XR_FUNCS(MPT_XR_DECL)
#undef MPT_XR_DECL
};

Pose to_pose(const XrPosef& p) {
  return {{p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w},
          {p.position.x, p.position.y, p.position.z}};
}

XrPosef to_xr(const Pose& p) {
  XrPosef r{};
  r.orientation = {p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w};
  r.position = {p.position.x, p.position.y, p.position.z};
  return r;
}

constexpr XrViewConfigurationType kViewConfig = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;

} // namespace

struct VrSession::Impl {
  void* lib = nullptr;
  XrFns f;
  XrInstance instance = XR_NULL_HANDLE;
  XrSystemId system = XR_NULL_SYSTEM_ID;
  std::string runtime;
  XrSession session = XR_NULL_HANDLE;
  XrSessionState state = XR_SESSION_STATE_UNKNOWN;
  bool running = false;
  XrSpace local = XR_NULL_HANDLE; // the runtime's LOCAL space
  XrSpace play = XR_NULL_HANDLE;  // LOCAL moved by recentre(): the space everything is located in
  XrSpace view = XR_NULL_HANDLE;
  bool recentre_pending = false;

  VkDevice device = VK_NULL_HANDLE;
  struct Eye {
    XrSwapchain swapchain = XR_NULL_HANDLE;
    std::uint32_t width = 0, height = 0;
    std::vector<VkImage> images;
    std::vector<VkImageView> views;
    std::uint32_t acquired = 0;
  };
  std::array<Eye, 2> eyes;
  VkFormat format = VK_FORMAT_UNDEFINED;

  XrActionSet actions = XR_NULL_HANDLE;
  XrAction move = XR_NULL_HANDLE, look = XR_NULL_HANDLE;
  XrAction trigger_l = XR_NULL_HANDLE, trigger_r = XR_NULL_HANDLE, grip_l = XR_NULL_HANDLE, grip_r = XR_NULL_HANDLE;
  XrAction a = XR_NULL_HANDLE, b = XR_NULL_HANDLE, x = XR_NULL_HANDLE, y = XR_NULL_HANDLE, menu = XR_NULL_HANDLE;
  XrAction stick_l = XR_NULL_HANDLE, stick_r = XR_NULL_HANDLE;
  XrAction aim = XR_NULL_HANDLE;
  XrSpace aim_space = XR_NULL_HANDLE;

  // This frame (begin_frame -> end_frame).
  bool frame_begun = false;
  bool images_acquired = false;
  XrTime display_time = 0;
  std::array<XrView, 2> located{};
  bool views_valid = false;
  bool fov_logged = false;

  std::string result(XrResult r) const {
    char buf[XR_MAX_RESULT_STRING_SIZE] = {};
    if (f.xrResultToString != nullptr && instance != XR_NULL_HANDLE &&
        f.xrResultToString(instance, r, buf) == XR_SUCCESS) {
      return buf;
    }
    return "XrResult " + std::to_string(static_cast<int>(r));
  }

  bool fail(std::string* error_out, const std::string& what, XrResult r) const {
    if (error_out) {
      *error_out = what + " (" + result(r) + ")";
    }
    return false;
  }

  XrPath path(const char* s) const {
    XrPath p = XR_NULL_PATH;
    f.xrStringToPath(instance, s, &p);
    return p;
  }

  bool make_action(const char* name, const char* localized, XrActionType type, XrAction& out) {
    XrActionCreateInfo ci{XR_TYPE_ACTION_CREATE_INFO};
    std::strncpy(ci.actionName, name, sizeof(ci.actionName) - 1);
    std::strncpy(ci.localizedActionName, localized, sizeof(ci.localizedActionName) - 1);
    ci.actionType = type;
    return f.xrCreateAction(actions, &ci, &out) == XR_SUCCESS;
  }

  bool create_actions(std::string* error_out);
  bool create_swapchains(std::string* error_out);
  void read_controllers(VrControllers& c);
};

float screen_aspect(const std::array<float, 4>& fov) noexcept {
  const float h = fov[2] - fov[3];
  return h > 0.0f ? std::clamp((fov[1] - fov[0]) / h, 1.0f, 2.4f) : 4.0f / 3.0f;
}

VrSession::VrSession() : m(std::make_unique<Impl>()) {}

VrSession::~VrSession() {
  shutdown();
}

bool VrSession::load(const std::filesystem::path& dir, std::string* error_out) {
  if (m->lib != nullptr) {
    return true;
  }
  std::string err;
  m->lib = mpt::platform::open_dynamic_library(dir / "libopenxr_loader.dll", &err);
  if (m->lib == nullptr) {
    m->lib = mpt::platform::open_dynamic_library("libopenxr_loader.dll", &err);
  }
  if (m->lib == nullptr) {
    m->lib = mpt::platform::open_dynamic_library("openxr_loader.dll", &err);
  }
  if (m->lib == nullptr) {
    if (error_out) {
      *error_out = "The OpenXR loader (libopenxr_loader.dll) was not found next to Zebes.exe: " + err;
    }
    return false;
  }
  m->f.xrGetInstanceProcAddr =
      reinterpret_cast<PFN_xrGetInstanceProcAddr>(mpt::platform::get_library_symbol(m->lib, "xrGetInstanceProcAddr"));
  if (m->f.xrGetInstanceProcAddr == nullptr) {
    if (error_out) {
      *error_out = "The OpenXR loader has no xrGetInstanceProcAddr.";
    }
    return false;
  }
  m->f.xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrEnumerateInstanceExtensionProperties",
                             reinterpret_cast<PFN_xrVoidFunction*>(&m->f.xrEnumerateInstanceExtensionProperties));
  m->f.xrGetInstanceProcAddr(XR_NULL_HANDLE, "xrCreateInstance",
                             reinterpret_cast<PFN_xrVoidFunction*>(&m->f.xrCreateInstance));
  return m->f.xrEnumerateInstanceExtensionProperties != nullptr && m->f.xrCreateInstance != nullptr;
}

bool VrSession::create_instance(std::string* error_out) {
  Impl& s = *m;
  std::uint32_t count = 0;
  XrResult r = s.f.xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr);
  if (XR_FAILED(r)) {
    if (error_out) {
      *error_out = "No OpenXR runtime is active. Install and open Meta Horizon Link (Quest) or SteamVR, and set it "
                   "as the OpenXR runtime.";
    }
    return false;
  }
  std::vector<XrExtensionProperties> exts(count, XrExtensionProperties{XR_TYPE_EXTENSION_PROPERTIES});
  s.f.xrEnumerateInstanceExtensionProperties(nullptr, count, &count, exts.data());
  const bool has_vk2 = std::any_of(exts.begin(), exts.end(), [](const XrExtensionProperties& e) {
    return std::strcmp(e.extensionName, XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME) == 0;
  });
  if (!has_vk2) {
    if (error_out) {
      *error_out = "The OpenXR runtime does not support Vulkan (XR_KHR_vulkan_enable2).";
    }
    return false;
  }
  const char* enabled[] = {XR_KHR_VULKAN_ENABLE2_EXTENSION_NAME};
  XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
  std::strncpy(ci.applicationInfo.applicationName, "Zebes", XR_MAX_APPLICATION_NAME_SIZE - 1);
  ci.applicationInfo.applicationVersion = 1;
  std::strncpy(ci.applicationInfo.engineName, "Zebes", XR_MAX_ENGINE_NAME_SIZE - 1);
  ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
  ci.enabledExtensionCount = 1;
  ci.enabledExtensionNames = enabled;
  r = s.f.xrCreateInstance(&ci, &s.instance);
  if (XR_FAILED(r)) {
    return s.fail(error_out, "Could not start the OpenXR runtime", r);
  }
  bool all = true;
#define MPT_XR_LOAD(name)                                                                                              \
  if (XR_FAILED(s.f.xrGetInstanceProcAddr(s.instance, #name, reinterpret_cast<PFN_xrVoidFunction*>(&s.f.name)))) {    \
    all = false;                                                                                                       \
  }
  MPT_XR_FUNCS(MPT_XR_LOAD)
#undef MPT_XR_LOAD
  if (!all) {
    if (error_out) {
      *error_out = "The OpenXR runtime is missing functions Zebes needs.";
    }
    return false;
  }
  XrInstanceProperties props{XR_TYPE_INSTANCE_PROPERTIES};
  if (XR_SUCCEEDED(s.f.xrGetInstanceProperties(s.instance, &props))) {
    s.runtime = std::string(props.runtimeName) + " " + std::to_string(XR_VERSION_MAJOR(props.runtimeVersion)) + "." +
                std::to_string(XR_VERSION_MINOR(props.runtimeVersion)) + "." +
                std::to_string(XR_VERSION_PATCH(props.runtimeVersion));
  }
  XrSystemGetInfo gi{XR_TYPE_SYSTEM_GET_INFO};
  gi.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
  r = s.f.xrGetSystem(s.instance, &gi, &s.system);
  if (XR_FAILED(r)) {
    return s.fail(error_out,
                  "No headset found by " + s.runtime +
                      ". Connect the Quest (Link cable or Air Link) and keep Link running, then try again",
                  r);
  }
  XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES};
  if (XR_SUCCEEDED(s.f.xrGetSystemProperties(s.instance, s.system, &sp))) {
    MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "VR: {} on {}", sp.systemName, s.runtime);
  }
  XrGraphicsRequirementsVulkan2KHR req{XR_TYPE_GRAPHICS_REQUIREMENTS_VULKAN2_KHR};
  r = s.f.xrGetVulkanGraphicsRequirements2KHR(s.instance, s.system, &req);
  if (XR_FAILED(r)) {
    return s.fail(error_out, "The OpenXR runtime's Vulkan requirements could not be read", r);
  }
  return true;
}

mpt::vk::VkCreateHooks VrSession::vk_hooks() {
  Impl* s = m.get();
  mpt::vk::VkCreateHooks h;
  h.create_instance = [s](const VkInstanceCreateInfo& ci, VkInstance* out) {
    XrVulkanInstanceCreateInfoKHR xi{XR_TYPE_VULKAN_INSTANCE_CREATE_INFO_KHR};
    xi.systemId = s->system;
    xi.pfnGetInstanceProcAddr = &vkGetInstanceProcAddr;
    xi.vulkanCreateInfo = &ci;
    VkResult vr = VK_SUCCESS;
    const XrResult r = s->f.xrCreateVulkanInstanceKHR(s->instance, &xi, out, &vr);
    if (XR_FAILED(r)) {
      MPT_LOG_ERROR(mpt::diag::LogCategory::Vulkan, "VR: xrCreateVulkanInstanceKHR failed ({})", s->result(r));
      return vr != VK_SUCCESS ? vr : VK_ERROR_INITIALIZATION_FAILED;
    }
    return vr;
  };
  h.physical_device = [s](VkInstance inst) {
    XrVulkanGraphicsDeviceGetInfoKHR gi{XR_TYPE_VULKAN_GRAPHICS_DEVICE_GET_INFO_KHR};
    gi.systemId = s->system;
    gi.vulkanInstance = inst;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    s->f.xrGetVulkanGraphicsDevice2KHR(s->instance, &gi, &phys);
    return phys;
  };
  h.create_device = [s](VkPhysicalDevice phys, const VkDeviceCreateInfo& ci, VkDevice* out) {
    XrVulkanDeviceCreateInfoKHR xi{XR_TYPE_VULKAN_DEVICE_CREATE_INFO_KHR};
    xi.systemId = s->system;
    xi.pfnGetInstanceProcAddr = &vkGetInstanceProcAddr;
    xi.vulkanPhysicalDevice = phys;
    xi.vulkanCreateInfo = &ci;
    VkResult vr = VK_SUCCESS;
    const XrResult r = s->f.xrCreateVulkanDeviceKHR(s->instance, &xi, out, &vr);
    if (XR_FAILED(r)) {
      MPT_LOG_ERROR(mpt::diag::LogCategory::Vulkan, "VR: xrCreateVulkanDeviceKHR failed ({})", s->result(r));
      return vr != VK_SUCCESS ? vr : VK_ERROR_INITIALIZATION_FAILED;
    }
    return vr;
  };
  return h;
}

bool VrSession::create_session(const mpt::vk::VkContext& vk, std::string* error_out) {
  Impl& s = *m;
  s.device = vk.device();
  XrGraphicsBindingVulkan2KHR binding{XR_TYPE_GRAPHICS_BINDING_VULKAN2_KHR};
  binding.instance = vk.instance();
  binding.physicalDevice = vk.physical();
  binding.device = vk.device();
  binding.queueFamilyIndex = vk.queue_family();
  binding.queueIndex = 0;
  XrSessionCreateInfo ci{XR_TYPE_SESSION_CREATE_INFO};
  ci.next = &binding;
  ci.systemId = s.system;
  XrResult r = s.f.xrCreateSession(s.instance, &ci, &s.session);
  if (XR_FAILED(r)) {
    return s.fail(error_out, "Could not start the VR session", r);
  }
  XrReferenceSpaceCreateInfo sci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
  sci.poseInReferenceSpace.orientation.w = 1.0f;
  sci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
  if (XR_FAILED(r = s.f.xrCreateReferenceSpace(s.session, &sci, &s.local)) ||
      XR_FAILED(r = s.f.xrCreateReferenceSpace(s.session, &sci, &s.play))) {
    return s.fail(error_out, "Could not create the VR play space", r);
  }
  sci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
  if (XR_FAILED(r = s.f.xrCreateReferenceSpace(s.session, &sci, &s.view))) {
    return s.fail(error_out, "Could not create the VR view space", r);
  }
  return s.create_swapchains(error_out) && s.create_actions(error_out);
}

bool VrSession::Impl::create_swapchains(std::string* error_out) {
  std::uint32_t count = 0;
  f.xrEnumerateViewConfigurationViews(instance, system, kViewConfig, 0, &count, nullptr);
  if (count < 2u) {
    if (error_out) {
      *error_out = "The headset has no stereo view.";
    }
    return false;
  }
  std::vector<XrViewConfigurationView> cfg(count, XrViewConfigurationView{XR_TYPE_VIEW_CONFIGURATION_VIEW});
  f.xrEnumerateViewConfigurationViews(instance, system, kViewConfig, count, &count, cfg.data());

  std::uint32_t nfmt = 0;
  f.xrEnumerateSwapchainFormats(session, 0, &nfmt, nullptr);
  std::vector<std::int64_t> fmts(nfmt);
  f.xrEnumerateSwapchainFormats(session, nfmt, &nfmt, fmts.data());
  for (const VkFormat want : {VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_SRGB, VK_FORMAT_R8G8B8A8_UNORM,
                              VK_FORMAT_B8G8R8A8_UNORM}) {
    if (std::find(fmts.begin(), fmts.end(), static_cast<std::int64_t>(want)) != fmts.end()) {
      format = want;
      break;
    }
  }
  if (format == VK_FORMAT_UNDEFINED) {
    if (error_out) {
      *error_out = "The OpenXR runtime offers no 8-bit RGBA eye image format.";
    }
    return false;
  }
  for (std::size_t e = 0; e < 2u; ++e) {
    Eye& eye = eyes[e];
    eye.width = cfg[e].recommendedImageRectWidth;
    eye.height = cfg[e].recommendedImageRectHeight;
    XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    ci.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT | XR_SWAPCHAIN_USAGE_SAMPLED_BIT;
    ci.format = format;
    ci.sampleCount = 1;
    ci.width = eye.width;
    ci.height = eye.height;
    ci.faceCount = 1;
    ci.arraySize = 1;
    ci.mipCount = 1;
    const XrResult r = f.xrCreateSwapchain(session, &ci, &eye.swapchain);
    if (XR_FAILED(r)) {
      return fail(error_out, "Could not create the eye images", r);
    }
    std::uint32_t n = 0;
    f.xrEnumerateSwapchainImages(eye.swapchain, 0, &n, nullptr);
    std::vector<XrSwapchainImageVulkan2KHR> imgs(n, XrSwapchainImageVulkan2KHR{XR_TYPE_SWAPCHAIN_IMAGE_VULKAN2_KHR});
    f.xrEnumerateSwapchainImages(eye.swapchain, n, &n, reinterpret_cast<XrSwapchainImageBaseHeader*>(imgs.data()));
    for (const auto& img : imgs) {
      VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      vi.image = img.image;
      vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
      vi.format = format;
      vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      VkImageView view = VK_NULL_HANDLE;
      if (vkCreateImageView(device, &vi, nullptr, &view) != VK_SUCCESS) {
        if (error_out) {
          *error_out = "Could not create views of the eye images.";
        }
        return false;
      }
      eye.images.push_back(img.image);
      eye.views.push_back(view);
    }
  }
  MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "VR: eye images {}x{}, format {}", eyes[0].width, eyes[0].height,
               static_cast<int>(format));
  return true;
}

bool VrSession::Impl::create_actions(std::string* error_out) {
  XrActionSetCreateInfo ci{XR_TYPE_ACTION_SET_CREATE_INFO};
  std::strncpy(ci.actionSetName, "gameplay", sizeof(ci.actionSetName) - 1);
  std::strncpy(ci.localizedActionSetName, "Gameplay", sizeof(ci.localizedActionSetName) - 1);
  XrResult r = f.xrCreateActionSet(instance, &ci, &actions);
  if (XR_FAILED(r)) {
    return fail(error_out, "Could not create the controller actions", r);
  }
  const bool ok = make_action("move", "Move", XR_ACTION_TYPE_VECTOR2F_INPUT, move) &&
                  make_action("turn", "Turn and visors", XR_ACTION_TYPE_VECTOR2F_INPUT, look) &&
                  make_action("lock_on", "Lock on", XR_ACTION_TYPE_FLOAT_INPUT, trigger_l) &&
                  make_action("fire", "Fire", XR_ACTION_TYPE_FLOAT_INPUT, trigger_r) &&
                  make_action("grip_left", "Left grip", XR_ACTION_TYPE_FLOAT_INPUT, grip_l) &&
                  make_action("grip_right", "Right grip", XR_ACTION_TYPE_FLOAT_INPUT, grip_r) &&
                  make_action("jump", "Jump", XR_ACTION_TYPE_BOOLEAN_INPUT, a) &&
                  make_action("missile", "Missile", XR_ACTION_TYPE_BOOLEAN_INPUT, b) &&
                  make_action("morph", "Morph ball", XR_ACTION_TYPE_BOOLEAN_INPUT, x) &&
                  make_action("map", "Map", XR_ACTION_TYPE_BOOLEAN_INPUT, y) &&
                  make_action("pause", "Pause", XR_ACTION_TYPE_BOOLEAN_INPUT, menu) &&
                  make_action("stick_left", "Left stick click", XR_ACTION_TYPE_BOOLEAN_INPUT, stick_l) &&
                  make_action("recentre", "Recentre", XR_ACTION_TYPE_BOOLEAN_INPUT, stick_r) &&
                  make_action("point", "Point", XR_ACTION_TYPE_POSE_INPUT, aim);
  if (!ok) {
    if (error_out) {
      *error_out = "Could not create the controller actions.";
    }
    return false;
  }
  const std::vector<XrActionSuggestedBinding> touch = {
      {move, path("/user/hand/left/input/thumbstick")},
      {look, path("/user/hand/right/input/thumbstick")},
      {trigger_l, path("/user/hand/left/input/trigger/value")},
      {trigger_r, path("/user/hand/right/input/trigger/value")},
      {grip_l, path("/user/hand/left/input/squeeze/value")},
      {grip_r, path("/user/hand/right/input/squeeze/value")},
      {a, path("/user/hand/right/input/a/click")},
      {b, path("/user/hand/right/input/b/click")},
      {x, path("/user/hand/left/input/x/click")},
      {y, path("/user/hand/left/input/y/click")},
      {menu, path("/user/hand/left/input/menu/click")},
      {stick_l, path("/user/hand/left/input/thumbstick/click")},
      {stick_r, path("/user/hand/right/input/thumbstick/click")},
      {aim, path("/user/hand/right/input/aim/pose")},
  };
  XrInteractionProfileSuggestedBinding sb{XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
  sb.interactionProfile = path("/interaction_profiles/oculus/touch_controller");
  sb.suggestedBindings = touch.data();
  sb.countSuggestedBindings = static_cast<std::uint32_t>(touch.size());
  r = f.xrSuggestInteractionProfileBindings(instance, &sb);
  if (XR_FAILED(r)) {
    return fail(error_out, "The runtime refused the Touch controller bindings", r);
  }
  XrSessionActionSetsAttachInfo ai{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
  ai.countActionSets = 1;
  ai.actionSets = &actions;
  r = f.xrAttachSessionActionSets(session, &ai);
  if (XR_FAILED(r)) {
    return fail(error_out, "Could not attach the controller actions", r);
  }
  XrActionSpaceCreateInfo asi{XR_TYPE_ACTION_SPACE_CREATE_INFO};
  asi.action = aim;
  asi.poseInActionSpace.orientation.w = 1.0f;
  if (XR_FAILED(f.xrCreateActionSpace(session, &asi, &aim_space))) {
    aim_space = XR_NULL_HANDLE; // no pointing; everything else works
  }
  return true;
}

bool VrSession::poll() {
  Impl& s = *m;
  if (s.instance == XR_NULL_HANDLE) {
    return false;
  }
  XrEventDataBuffer ev{XR_TYPE_EVENT_DATA_BUFFER};
  while (s.f.xrPollEvent(s.instance, &ev) == XR_SUCCESS) {
    switch (ev.type) {
    case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
      MPT_LOG_WARN(mpt::diag::LogCategory::Vulkan, "VR: the OpenXR runtime is closing");
      return false;
    case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED: {
      const auto& sc = *reinterpret_cast<const XrEventDataSessionStateChanged*>(&ev);
      s.state = sc.state;
      if (sc.state == XR_SESSION_STATE_READY) {
        XrSessionBeginInfo bi{XR_TYPE_SESSION_BEGIN_INFO};
        bi.primaryViewConfigurationType = kViewConfig;
        if (XR_SUCCEEDED(s.f.xrBeginSession(s.session, &bi))) {
          s.running = true;
          MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "VR: session running");
        }
      } else if (sc.state == XR_SESSION_STATE_STOPPING) {
        s.f.xrEndSession(s.session);
        s.running = false;
        MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "VR: session stopped");
      } else if (sc.state == XR_SESSION_STATE_EXITING || sc.state == XR_SESSION_STATE_LOSS_PENDING) {
        s.running = false;
        return false;
      }
      break;
    }
    default:
      break;
    }
    ev = XrEventDataBuffer{XR_TYPE_EVENT_DATA_BUFFER};
  }
  return true;
}

bool VrSession::running() const noexcept {
  return m->running;
}

const std::string& VrSession::runtime_name() const noexcept {
  return m->runtime;
}

void VrSession::Impl::read_controllers(VrControllers& c) {
  XrActiveActionSet active{actions, XR_NULL_PATH};
  XrActionsSyncInfo si{XR_TYPE_ACTIONS_SYNC_INFO};
  si.countActiveActionSets = 1;
  si.activeActionSets = &active;
  if (f.xrSyncActions(session, &si) != XR_SUCCESS) {
    return; // not focused (the Quest menu is open): no input
  }
  c.active = true;
  XrActionStateGetInfo gi{XR_TYPE_ACTION_STATE_GET_INFO};
  const auto vec2 = [&](XrAction act, float& ox, float& oy) {
    gi.action = act;
    XrActionStateVector2f st{XR_TYPE_ACTION_STATE_VECTOR2F};
    if (XR_SUCCEEDED(f.xrGetActionStateVector2f(session, &gi, &st)) && st.isActive) {
      ox = st.currentState.x;
      oy = st.currentState.y;
    }
  };
  const auto flt = [&](XrAction act) {
    gi.action = act;
    XrActionStateFloat st{XR_TYPE_ACTION_STATE_FLOAT};
    return XR_SUCCEEDED(f.xrGetActionStateFloat(session, &gi, &st)) && st.isActive ? st.currentState : 0.0f;
  };
  const auto btn = [&](XrAction act) {
    gi.action = act;
    XrActionStateBoolean st{XR_TYPE_ACTION_STATE_BOOLEAN};
    return XR_SUCCEEDED(f.xrGetActionStateBoolean(session, &gi, &st)) && st.isActive && st.currentState == XR_TRUE;
  };
  vec2(move, c.move_x, c.move_y);
  vec2(look, c.look_x, c.look_y);
  c.trigger_l = flt(trigger_l);
  c.trigger_r = flt(trigger_r);
  c.grip_l = flt(grip_l);
  c.grip_r = flt(grip_r);
  c.a = btn(a);
  c.b = btn(b);
  c.x = btn(x);
  c.y = btn(y);
  c.menu = btn(menu);
  c.stick_l = btn(stick_l);
  c.stick_r = btn(stick_r);
  if (aim_space != XR_NULL_HANDLE) {
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    constexpr XrSpaceLocationFlags kValid =
        XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    if (XR_SUCCEEDED(f.xrLocateSpace(aim_space, play, display_time, &loc)) &&
        (loc.locationFlags & kValid) == kValid) {
      c.aim = to_pose(loc.pose);
      c.aim_valid = true;
    }
  }
}

bool VrSession::begin_frame(VrFrame& frame) {
  Impl& s = *m;
  frame = VrFrame{};
  if (!s.running) {
    return false;
  }
  if (s.recentre_pending) {
    // The new play space: LOCAL turned and moved to the current head (yaw only, no tilt).
    s.recentre_pending = false;
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    if (XR_SUCCEEDED(s.f.xrLocateSpace(s.view, s.local, s.display_time, &loc)) &&
        (loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0u &&
        (loc.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0u) {
      float yaw = 0.0f, pitch = 0.0f;
      yaw_pitch_of(to_pose(loc.pose).orientation, yaw, pitch);
      Pose p;
      p.orientation = quat_from_yaw_pitch(yaw, 0.0f);
      p.position = to_pose(loc.pose).position;
      XrReferenceSpaceCreateInfo sci{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
      sci.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
      sci.poseInReferenceSpace = to_xr(p);
      XrSpace space = XR_NULL_HANDLE;
      if (XR_SUCCEEDED(s.f.xrCreateReferenceSpace(s.session, &sci, &space))) {
        s.f.xrDestroySpace(s.play);
        s.play = space;
      }
    }
  }
  XrFrameState fs{XR_TYPE_FRAME_STATE};
  XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO};
  if (XR_FAILED(s.f.xrWaitFrame(s.session, &wi, &fs))) {
    return false;
  }
  XrFrameBeginInfo bi{XR_TYPE_FRAME_BEGIN_INFO};
  if (XR_FAILED(s.f.xrBeginFrame(s.session, &bi))) {
    return false;
  }
  s.frame_begun = true;
  s.display_time = fs.predictedDisplayTime;
  s.views_valid = false;
  s.images_acquired = false;
  if (s.state == XR_SESSION_STATE_FOCUSED) {
    s.read_controllers(frame.controllers);
  }
  XrSpaceLocation head{XR_TYPE_SPACE_LOCATION};
  if (XR_SUCCEEDED(s.f.xrLocateSpace(s.view, s.play, s.display_time, &head)) &&
      (head.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT) != 0u) {
    frame.head = to_pose(head.pose);
    yaw_pitch_of(frame.head.orientation, frame.head_yaw, frame.head_pitch);
    frame.head_valid = true;
  }
  if (fs.shouldRender != XR_TRUE) {
    return true;
  }
  XrViewLocateInfo li{XR_TYPE_VIEW_LOCATE_INFO};
  li.viewConfigurationType = kViewConfig;
  li.displayTime = s.display_time;
  li.space = s.play;
  XrViewState vs{XR_TYPE_VIEW_STATE};
  std::uint32_t n = 0;
  s.located = {XrView{XR_TYPE_VIEW}, XrView{XR_TYPE_VIEW}};
  if (XR_FAILED(s.f.xrLocateViews(s.session, &li, &vs, 2u, &n, s.located.data())) || n < 2u ||
      (vs.viewStateFlags & XR_VIEW_STATE_ORIENTATION_VALID_BIT) == 0u) {
    return true;
  }
  s.views_valid = true;
  for (std::size_t e = 0; e < 2u; ++e) {
    frame.eyes[e] = to_pose(s.located[e].pose);
    const XrFovf& f = s.located[e].fov;
    frame.eye_fov[e] = {std::tan(f.angleLeft), std::tan(f.angleRight), std::tan(f.angleUp), std::tan(f.angleDown)};
    if (!s.fov_logged) {
      MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "VR: eye {} view tangents left {:.3f} right {:.3f} up {:.3f} down {:.3f}",
                   e, frame.eye_fov[e][0], frame.eye_fov[e][1], frame.eye_fov[e][2], frame.eye_fov[e][3]);
      s.fov_logged = e == 1u;
    }
    Impl::Eye& eye = s.eyes[e];
    XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
    if (XR_FAILED(s.f.xrAcquireSwapchainImage(eye.swapchain, &ai, &eye.acquired))) {
      return true;
    }
    XrSwapchainImageWaitInfo wait{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
    wait.timeout = XR_INFINITE_DURATION;
    s.f.xrWaitSwapchainImage(eye.swapchain, &wait);
    frame.images[e] = {eye.images[eye.acquired], eye.views[eye.acquired], s.format, eye.width, eye.height};
  }
  if (!frame.head_valid) {
    frame.head = frame.eyes[0];
  }
  s.images_acquired = true;
  frame.render = true;
  return true;
}

void VrSession::end_frame(const VrSubmit& submit) {
  Impl& s = *m;
  if (!s.frame_begun) {
    return;
  }
  s.frame_begun = false;
  if (s.images_acquired) {
    for (Impl::Eye& eye : s.eyes) {
      XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
      s.f.xrReleaseSwapchainImage(eye.swapchain, &ri);
    }
  }
  std::array<XrCompositionLayerProjectionView, 2> views{};
  XrCompositionLayerProjection proj{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
  XrCompositionLayerQuad quad{XR_TYPE_COMPOSITION_LAYER_QUAD};
  const XrCompositionLayerBaseHeader* layer = nullptr;
  if (s.images_acquired && s.views_valid) {
    if (submit.first_person) {
      // The eye images cover each eye's own view (as located); the game's view, narrower than
      // the headset's, is drawn into its part of them and the edges stay dark.
      for (std::size_t e = 0; e < 2u; ++e) {
        views[e] = {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW};
        views[e].pose = s.located[e].pose;
        views[e].fov = s.located[e].fov;
        views[e].subImage.swapchain = s.eyes[e].swapchain;
        views[e].subImage.imageRect = {{0, 0},
                                       {static_cast<std::int32_t>(s.eyes[e].width),
                                        static_cast<std::int32_t>(s.eyes[e].height)}};
      }
      proj.space = s.play;
      proj.viewCount = 2;
      proj.views = views.data();
      layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&proj);
    } else {
      // Menus, cutscenes, morph ball: the frame on a screen 2.5 m ahead, 3 m wide.
      const float aspect = screen_aspect(submit.fov);
      quad.space = s.play;
      quad.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
      quad.subImage.swapchain = s.eyes[0].swapchain;
      quad.subImage.imageRect = {{0, 0},
                                 {static_cast<std::int32_t>(s.eyes[0].width),
                                  static_cast<std::int32_t>(s.eyes[0].height)}};
      quad.pose.orientation.w = 1.0f;
      quad.pose.position = {0.0f, 0.0f, -kScreenDistance};
      quad.size = {kScreenWidth, kScreenWidth / aspect};
      layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&quad);
    }
  }
  XrFrameEndInfo ei{XR_TYPE_FRAME_END_INFO};
  ei.displayTime = s.display_time;
  ei.environmentBlendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
  ei.layerCount = layer != nullptr ? 1u : 0u;
  ei.layers = layer != nullptr ? &layer : nullptr;
  s.f.xrEndFrame(s.session, &ei);
}

void VrSession::recentre() {
  m->recentre_pending = true;
}

void VrSession::shutdown() {
  Impl& s = *m;
  if (s.device != VK_NULL_HANDLE) {
    vkDeviceWaitIdle(s.device);
  }
  for (Impl::Eye& eye : s.eyes) {
    for (VkImageView v : eye.views) {
      vkDestroyImageView(s.device, v, nullptr);
    }
    eye.views.clear();
    eye.images.clear();
    if (eye.swapchain != XR_NULL_HANDLE) {
      s.f.xrDestroySwapchain(eye.swapchain);
      eye.swapchain = XR_NULL_HANDLE;
    }
  }
  for (XrSpace* sp : {&s.aim_space, &s.play, &s.local, &s.view}) {
    if (*sp != XR_NULL_HANDLE) {
      s.f.xrDestroySpace(*sp);
      *sp = XR_NULL_HANDLE;
    }
  }
  if (s.actions != XR_NULL_HANDLE) {
    s.f.xrDestroyActionSet(s.actions);
    s.actions = XR_NULL_HANDLE;
  }
  if (s.session != XR_NULL_HANDLE) {
    s.f.xrDestroySession(s.session);
    s.session = XR_NULL_HANDLE;
  }
  if (s.instance != XR_NULL_HANDLE) {
    s.f.xrDestroyInstance(s.instance);
    s.instance = XR_NULL_HANDLE;
  }
  // The loader stays loaded: the Vulkan instance the runtime created may still use its layers.
  s.running = false;
  s.device = VK_NULL_HANDLE;
}

} // namespace mpt::vr
