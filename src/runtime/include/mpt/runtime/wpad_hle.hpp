#pragma once

#include "mpt/memory/guest_memory.hpp"

#include <cstdint>

namespace mpt::rt {

namespace wpad_btn {
inline constexpr std::uint16_t kLeft = 0x0001u;
inline constexpr std::uint16_t kRight = 0x0002u;
inline constexpr std::uint16_t kDown = 0x0004u;
inline constexpr std::uint16_t kUp = 0x0008u;
inline constexpr std::uint16_t kPlus = 0x0010u;
inline constexpr std::uint16_t kTwo = 0x0100u;
inline constexpr std::uint16_t kOne = 0x0200u;
inline constexpr std::uint16_t kB = 0x0400u;
inline constexpr std::uint16_t kA = 0x0800u;
inline constexpr std::uint16_t kMinus = 0x1000u;
inline constexpr std::uint16_t kZ = 0x2000u;
inline constexpr std::uint16_t kC = 0x4000u;
inline constexpr std::uint16_t kHome = 0x8000u;
} // namespace wpad_btn

namespace pad_mask {
inline constexpr std::uint32_t kA = 1u << 0;
inline constexpr std::uint32_t kB = 1u << 1;
inline constexpr std::uint32_t kX = 1u << 2;
inline constexpr std::uint32_t kY = 1u << 3;
inline constexpr std::uint32_t kLb = 1u << 4;
inline constexpr std::uint32_t kRb = 1u << 5;
inline constexpr std::uint32_t kLt = 1u << 6;
inline constexpr std::uint32_t kRt = 1u << 7;
inline constexpr std::uint32_t kBack = 1u << 8;
inline constexpr std::uint32_t kStart = 1u << 9;
inline constexpr std::uint32_t kGuide = 1u << 10;
inline constexpr std::uint32_t kDpadUp = 1u << 11;
inline constexpr std::uint32_t kDpadDown = 1u << 12;
inline constexpr std::uint32_t kDpadLeft = 1u << 13;
inline constexpr std::uint32_t kDpadRight = 1u << 14;
inline constexpr std::uint32_t kLs = 1u << 15; // left stick click
inline constexpr std::uint32_t kRs = 1u << 16; // right stick click
} // namespace pad_mask

struct WpadVirtualState {
  bool connected = true;
  std::uint16_t buttons = 0;
  float ir_x = 0.0f; // Normalized [-1, 1] left..right
  float ir_y = 0.0f; // Normalized [-1, 1] bottom..top
  std::int8_t stick_x = 0; // Nunchuk stick [-128, 127]
  std::int8_t stick_y = 0; // Nunchuk stick [-128, 127] (positive = up)
  bool c_held = false;
  bool z_held = false;
};

// Keyboard/mouse fallback for players without a gamepad (windowed runtime).
struct WpadKeyboardMouse {
  bool a = false, b = false, one = false, two = false;
  bool plus = false, minus = false, home = false;
  bool up = false, down = false, left = false, right = false;
  bool c = false, z = false;
  float stick_x = 0.0f, stick_y = 0.0f; // Nunchuk stick [-1, 1], positive = up
  bool pointer_valid = false;           // mouse inside the window
  float pointer_x = 0.0f, pointer_y = 0.0f; // normalized [-1, 1], positive = right / up
};

class WpadHle {
public:
  // Accelerometer 1 g in WPADStatus units (readings are zero-centred), as Aurora's
  // WPADGetAccGravityUnit reports them; written into WPAD's calibration so KPAD can divide by it.
  static constexpr std::uint16_t kAccOneG = 106u;
  static constexpr std::uint16_t kNunchukAccOneG = 204u;

  // Maps modern dual-stick gamepad input to virtual Wii Remote + Nunchuk state.
  // `ly > 0` means stick pushed up; `ry > 0` moves IR cursor upward.
  void update_from_gamepad(float lx,
                           float ly,
                           float rx,
                           float ry,
                           std::uint32_t pad_buttons,
                           bool connected);

  // ORs keyboard buttons into the state set by update_from_gamepad(), adds the keyboard stick and
  // points the IR cursor at the mouse while it is inside the window.
  void apply_keyboard_mouse(const WpadKeyboardMouse& km);

  // PrimeHack-style dual-stick layout (Metroid Prime). In play: RT/East = A (fire), LT = Z
  // (lock-on), South = B (jump), West = C (morph ball), North/RB = D-pad down (missile), D-pad =
  // visors and LB + D-pad = beams (returned in `prime_ctl`, not sent to the Wii Remote), Back = 1
  // (map), Start = 2 (pause), LB + Back / LB + Start = - / +, Guide = HOME, R3 = recentre pitch.
  // In menus (`menu`): South = A, East = B and the D-pad is the D-pad. The right stick drives the
  // pointer unless `camera` (it turns the camera; the pointer stays centred).
  struct PrimeCtl {
    std::uint8_t beam_ctl = 0;
    std::uint8_t visor_ctl = 0;
    bool recentre_pitch = false;
  };
  PrimeCtl update_from_gamepad_prime(float lx, float ly, float rx, float ry, std::uint32_t pad_buttons,
                                     bool menu, bool camera);

  // Menu cursor like PrimeHack's: while `relative`, the right stick moves the pointer instead of
  // placing it (speed grows with the square of the deflection, `units_per_second` at full tilt,
  // one unit = half the screen) and the pointer stays where it is when the stick is let go. Set it
  // before update_from_gamepad*() each frame; `dt` is the frame's length in seconds.
  void set_pointer_motion(bool relative, float units_per_second, float dt) noexcept {
    m_relative_pointer = relative;
    m_pointer_step = units_per_second * dt;
  }

  void recenter_ir() noexcept {
    m_state.ir_x = 0.0f;
    m_state.ir_y = 0.0f;
  }

  const WpadVirtualState& state() const noexcept { return m_state; }

  // Writes big-endian WPADStatus (0x2A bytes) or WPADFSStatus (0x32 bytes) to guest memory.
  void write_wpad_status(mpt::mem::GuestMemory& mem,
                         std::uint32_t dst_va,
                         int chan,
                         bool include_nunchuk) const;

private:
  WpadVirtualState m_state{};
  bool m_stick_pointer = false; // the right stick placed the cursor last frame
  bool m_relative_pointer = false;
  float m_pointer_step = 0.0f;
};

} // namespace mpt::rt
