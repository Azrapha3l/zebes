#pragma once

#include "mpt/memory/guest_memory.hpp"
#include "mpt/runtime/ppc_context.hpp"

#include <array>
#include <cstdint>

namespace mpt::rt {

class RuntimeDispatcher;

// Host input for first-person controls, published by the window thread.
struct PrimeControlInput {
  float look_x = 0.0f;   // camera stick [-1, 1], positive = right
  float look_y = 0.0f;   // camera stick [-1, 1], positive = up
  // Mouse look: running totals of mouse motion in counts (positive = right / down), so a sample
  // that reads the same input twice does not turn twice.
  double mouse_x = 0.0;
  double mouse_y = 0.0;
  bool recentre_pitch = false;
  // Direct picks, PrimeHack's control order: beams 0..3 = Power, Wave, Ice, Plasma (MP2: Power,
  // Dark, Light, Annihilator); visors 0..3 = Combat, Scan, Thermal, X-Ray (MP2: Combat, Scan, Dark,
  // Echo).
  // Bits 4/5 = next/previous.
  std::uint8_t beam_ctl = 0;
  std::uint8_t visor_ctl = 0;
  // Metroid Prime 3: grapple lasso (throw while held, pull on release), jump (also the Wii Remote
  // shake), and whether the move stick is pushed forward or back (grapple voltage).
  bool grapple = false;
  bool jump = false;
  bool forward_back = false;
  // Move stick [-1, 1] (positive = right / forward): motion puzzles, rotary locks.
  float move_x = 0.0f;
  float move_y = 0.0f;
  // VR (docs/VR.md): the headset's yaw (positive = left) and pitch (positive = up) in radians, in
  // the room's frame; and the running total of stick turning in radians (positive = right).
  bool head_valid = false;
  float head_yaw = 0.0f;
  float head_pitch = 0.0f;
  float turn = 0.0f;
};

struct PrimeControlSettings {
  bool enabled = false;
  float sensitivity = 1.0f; // multiplier on PrimeHack's default controller turn rates
  bool invert_x = false;
  bool invert_y = false;
  bool vr = false; // the head turns the camera in first-person play (PrimeControlInput::head_*)
  // The game camera's vertical field of view in degrees (PrimeHack's ViewModifier), so the
  // picture fills a headset's view; 0 leaves the game's own.
  float fov = 0.0f;
  float mouse_sensitivity = 15.0f; // PrimeHack's camera sensitivity for the mouse (its default)
};

// PrimeHack-style first-person controls for Metroid Prime 1, 2 and 3 (Trilogy, NTSC-U), ported from
// PrimeHack Source/Core/Core/PrimeHack/Mods/FpsControls.cpp (GPL-2.0-or-later): the runtime owns
// the camera yaw/pitch and writes them into the player each input sample, beams and visors are
// picked directly, and the recompile-time code patches (code_patches.hpp) are switched on. The
// game state is read at PrimeHack's addresses (AddressDBInit.cpp, "Prime 1 Trilogy").
class PrimeControls {
public:
  enum class Game : std::uint8_t { None, Mp1, Mp2, Mp3 };

  static PrimeControls& instance();

  // Guest-thread setup once the game module is known (registers hooks; patches stay off until
  // the settings enable them).
  void attach(RuntimeDispatcher& disp, Game game, bool trace_mp3_cockpit = false);
  void set_settings(const PrimeControlSettings& settings);   // any thread
  void publish_input(const PrimeControlInput& input);        // window thread
  // Guest thread, from WPADRead: one input sample.
  void on_wpad_read(PpcContext& ctx, mpt::mem::GuestMemory& mem);
  // True while the camera stick turns the camera (first-person play, no menu): the window thread
  // then keeps the stick off the Wii Remote pointer.
  bool camera_active() const noexcept;
  // True outside first-person play (no player yet, pause menu, map): buttons keep their menu roles.
  bool menu_active() const noexcept;
  // VR: the camera the game is drawing with, relative to the body (yaw, pitch in radians), and 1
  // while that is the first-person view (head-driven or locked on) or 0 when the frame belongs on
  // the virtual screen (menus, morph ball, cutscenes). GxFrameSnapshot::host_tag.
  std::array<float, 4> vr_camera_tag() const noexcept;

  // Code patch hook (patch_hook::kMp1BeamChange).
  static void mp1_beam_change_hook(PpcContext& ctx, mpt::mem::GuestMemory& mem);
  static void mp3_camera_change_hook(PpcContext& ctx, mpt::mem::GuestMemory& mem); // patch_hook::kMp3CameraChange
  static void mp2_beam_change_hook(PpcContext& ctx, mpt::mem::GuestMemory& mem); // patch_hook::kMp2BeamChange
  // Metroid Prime 3 hooks (patch_hook::kMp3*).
  static void mp3_control_state_hook(PpcContext& ctx, mpt::mem::GuestMemory& mem);
  static void mp3_shake_hook(PpcContext& ctx, mpt::mem::GuestMemory& mem);
  static void mp3_lasso_hand_hook(PpcContext& ctx, mpt::mem::GuestMemory& mem);
  static void mp3_lasso_state_hook(PpcContext& ctx, mpt::mem::GuestMemory& mem);
  static void mp3_lasso_anim_hook(PpcContext& ctx, mpt::mem::GuestMemory& mem);
  static void mp3_trigger_grapple_hook(PpcContext& ctx, mpt::mem::GuestMemory& mem);
  static void mp3_rotary_hook(PpcContext& ctx, mpt::mem::GuestMemory& mem);

private:
  PrimeControls() = default;
  void run_game(mpt::mem::GuestMemory& mem, const PrimeControlInput& in, float dt, std::uint32_t r13);
  void run_mp3(mpt::mem::GuestMemory& mem, const PrimeControlInput& in, float dt);
  void run_mp3_context(mpt::mem::GuestMemory& mem, const PrimeControlInput& in);
  void apply_fov(mpt::mem::GuestMemory& mem, float fov);
  void apply_patch_groups(bool enabled);
};

// Pure helpers (unit-tested).
namespace prime_math {
// PrimeHack's controller turn rates in radians per second at full stick deflection
// (horizontal 45 x camera 15 x kTurnrateRatio, vertical 35 x 15 x kTurnrateRatio, per 1/60 s frame).
float yaw_rate(float stick, float sensitivity) noexcept;
float pitch_rate(float stick, float sensitivity) noexcept;
float wrap_yaw(float yaw) noexcept;
// PrimeHack's mouse look: radians turned for `counts` of mouse motion (sensitivity x kTurnrateRatio / 60).
float mouse_turn(float counts, float sensitivity) noexcept;
// PrimeHack mp3_handle_lasso (hold mode), one 1/60 s step scaled by `frames`: while the lasso is
// out (`active`), releasing the button pulls; the hand position reaches 1 to complete the pull.
struct LassoState {
  float hand = 0.0f;
  float force = 0.0f;
  bool button = false;
};
// Returns the ProcessGrappleLasso result: 0 (no lasso), 2 (holding) or 4 (pull complete).
std::uint32_t lasso_step(LassoState& s, bool active, bool holding, float frames) noexcept;
// Writes PrimeHack's Transform::build_rotation(yaw) into the 3x3 rotation of a row-major 3x4.
void build_yaw_rotation(float yaw, float m[3][4]) noexcept;
} // namespace prime_math

} // namespace mpt::rt
