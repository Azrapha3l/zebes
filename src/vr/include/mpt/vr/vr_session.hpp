#pragma once

// VR mode (docs/VR.md): an OpenXR session on the game's Vulkan device. The OpenXR loader
// (libopenxr_loader.dll) is loaded at run time, so builds and runs without VR need nothing extra;
// the headset runtime (Meta Horizon Link for a Quest, SteamVR, Virtual Desktop) is whichever the
// loader finds as the system's active OpenXR runtime.
//
// Order of use on the render thread:
//   load() -> create_instance() -> VkContext::set_create_hooks(vk_hooks()) -> VkContext::init()
//   -> create_session() -> each loop: poll() then, when running(), begin_frame() ... end_frame().

#include "mpt/gfx/vulkan/vk_context.hpp"
#include "mpt/vr/vr_math.hpp"

#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace mpt::vr {

// Touch controller state (Quest Touch / Touch Plus, and other controllers through the runtime's
// binding remaps), sampled by begin_frame().
struct VrControllers {
  bool active = false; // the action set synced and a controller is on
  float move_x = 0.0f, move_y = 0.0f; // left stick
  float look_x = 0.0f, look_y = 0.0f; // right stick
  float trigger_l = 0.0f, trigger_r = 0.0f;
  float grip_l = 0.0f, grip_r = 0.0f;
  bool a = false, b = false, x = false, y = false;
  bool menu = false;                 // left controller's menu button
  bool stick_l = false, stick_r = false;
  bool aim_valid = false; // the right controller's aim pose (its pointing ray along -Z), play space
  Pose aim{};
};

// The screen menus, cutscenes and the Morph Ball are shown on (VrSubmit::first_person false):
// centred kScreenDistance metres ahead of the recentred view, kScreenWidth metres wide.
inline constexpr float kScreenDistance = 2.5f;
inline constexpr float kScreenWidth = 3.0f;
// Its width over height for a frame with the view tangents `fov` (VrSubmit::fov).
float screen_aspect(const std::array<float, 4>& fov) noexcept;

// One eye image to draw into this frame (an OpenXR swapchain image, COLOR_ATTACHMENT_OPTIMAL).
struct VrEyeImage {
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  VkFormat format = VK_FORMAT_UNDEFINED;
  std::uint32_t width = 0, height = 0;
};

struct VrFrame {
  bool render = false; // false: the runtime does not want this frame drawn (headset off, hidden)
  std::array<Pose, 2> eyes{}; // eye poses in the play space
  // Each eye's view (the runtime's, usually lopsided): tangents (left, right, up, down).
  std::array<std::array<float, 4>, 2> eye_fov{};
  Pose head{};                // head (view) pose in the play space
  float head_yaw = 0.0f, head_pitch = 0.0f; // of `head`
  bool head_valid = false;
  std::array<VrEyeImage, 2> images{};
  VrControllers controllers;
};

// How the drawn frame is shown (end_frame).
struct VrSubmit {
  bool first_person = true; // projection layer from the eye poses; false: a screen in front of you
  // The drawn image's view: tangents (left, right, up, down) of the game's projection. A
  // first-person frame is drawn into each eye's own view (VrFrame::eye_fov) instead.
  std::array<float, 4> fov{-1.0f, 1.0f, 1.0f, -1.0f};
};

class VrSession {
public:
  VrSession();
  ~VrSession();
  VrSession(const VrSession&) = delete;
  VrSession& operator=(const VrSession&) = delete;

  // Loads the OpenXR loader from `dir` (next to Zebes.exe) or the system path.
  bool load(const std::filesystem::path& dir, std::string* error_out);
  // Creates the OpenXR instance and finds the headset; the error names what is missing (no
  // runtime, headset not connected).
  bool create_instance(std::string* error_out);
  // Hooks that make VkContext create its Vulkan instance and device through the runtime.
  mpt::vk::VkCreateHooks vk_hooks();
  // After VkContext::init: the session, play space, eye swapchains and controller actions.
  bool create_session(const mpt::vk::VkContext& vk, std::string* error_out);

  // Handles runtime events. Returns false when the session ended (headset app quit, runtime
  // closed): VR mode is over.
  bool poll();
  // The session is running: frames go to the headset.
  bool running() const noexcept;
  // The runtime's name (for the log).
  const std::string& runtime_name() const noexcept;

  // Waits for the headset's next frame (this paces the loop), and acquires the eye images.
  bool begin_frame(VrFrame& frame);
  // After the frame's commands were submitted: hands the images to the compositor.
  void end_frame(const VrSubmit& submit);
  // Makes the current head facing (yaw and position) the play space's forward and origin.
  void recentre();

  void shutdown();

private:
  struct Impl;
  std::unique_ptr<Impl> m;
};

} // namespace mpt::vr
