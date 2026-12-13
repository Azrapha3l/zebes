#include "mpt/runtime/wpad_hle.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace mpt::rt {

void WpadHle::update_from_gamepad(float lx,
                                  float ly,
                                  float rx,
                                  float ry,
                                  std::uint32_t pad_buttons,
                                  bool connected) {
  m_state.connected = connected;
  if (!connected) {
    m_state.buttons = 0;
    m_state.stick_x = 0;
    m_state.stick_y = 0;
    m_state.c_held = false;
    m_state.z_held = false;
    return;
  }

  const float clx = std::clamp(lx, -1.0f, 1.0f);
  const float cly = std::clamp(ly, -1.0f, 1.0f);
  m_state.stick_x = static_cast<std::int8_t>(std::clamp(std::lround(clx * 127.0f), -128L, 127L));
  m_state.stick_y = static_cast<std::int8_t>(std::clamp(std::lround(cly * 127.0f), -128L, 127L));

  const float crx = std::clamp(rx, -1.0f, 1.0f);
  const float cry = std::clamp(ry, -1.0f, 1.0f);
  // Right stick = pointer position (absolute mode): deflection places the cursor (pushing to the edge turns the
  // view, as pointing at the screen edge does), release re-centres it once. While the stick rests
  // the cursor is left alone, so the mouse can drive it.
  if (m_relative_pointer) {
    m_state.ir_x = std::clamp(m_state.ir_x + crx * std::fabs(crx) * m_pointer_step, -1.0f, 1.0f);
    m_state.ir_y = std::clamp(m_state.ir_y + cry * std::fabs(cry) * m_pointer_step, -1.0f, 1.0f);
    m_stick_pointer = false;
  } else if (crx != 0.0f || cry != 0.0f) {
    m_state.ir_x = crx;
    m_state.ir_y = cry;
    m_stick_pointer = true;
  } else if (m_stick_pointer) {
    m_state.ir_x = 0.0f;
    m_state.ir_y = 0.0f;
    m_stick_pointer = false;
  }

  std::uint16_t btn = 0;
  if (pad_buttons & pad_mask::kA) btn |= wpad_btn::kA;
  if (pad_buttons & pad_mask::kB) btn |= wpad_btn::kB;
  if (pad_buttons & pad_mask::kX) btn |= wpad_btn::kOne;
  if (pad_buttons & pad_mask::kY) btn |= wpad_btn::kTwo;
  if (pad_buttons & pad_mask::kStart) btn |= wpad_btn::kPlus;
  if (pad_buttons & pad_mask::kBack) btn |= wpad_btn::kMinus;
  if (pad_buttons & pad_mask::kGuide) btn |= wpad_btn::kHome;
  if (pad_buttons & pad_mask::kDpadLeft) btn |= wpad_btn::kLeft;
  if (pad_buttons & pad_mask::kDpadRight) btn |= wpad_btn::kRight;
  if (pad_buttons & pad_mask::kDpadDown) btn |= wpad_btn::kDown;
  if (pad_buttons & pad_mask::kDpadUp) btn |= wpad_btn::kUp;

  m_state.c_held = (pad_buttons & (pad_mask::kLb | pad_mask::kLt)) != 0u;
  m_state.z_held = (pad_buttons & (pad_mask::kRb | pad_mask::kRt)) != 0u;
  if (m_state.c_held) btn |= wpad_btn::kC;
  if (m_state.z_held) btn |= wpad_btn::kZ;
  m_state.buttons = btn;
}

WpadHle::PrimeCtl WpadHle::update_from_gamepad_prime(float lx, float ly, float rx, float ry,
                                                     std::uint32_t pad_buttons, bool menu, bool camera) {
  PrimeCtl ctl;
  namespace pm = pad_mask;
  const bool lb = (pad_buttons & pm::kLb) != 0u;
  // Reuse the standard path for the Nunchuk stick and the pointer, then replace the buttons.
  update_from_gamepad(lx, ly, camera ? 0.0f : rx, camera ? 0.0f : ry, 0u, true);
  if (camera) {
    m_state.ir_x = 0.0f;
    m_state.ir_y = 0.0f;
    m_stick_pointer = false;
  }
  std::uint16_t btn = 0;
  const auto on = [&](std::uint32_t m) { return (pad_buttons & m) != 0u; };
  if (on(pm::kRt)) btn |= wpad_btn::kA;
  if (on(pm::kLt)) btn |= wpad_btn::kZ;
  if (on(pm::kX)) btn |= wpad_btn::kC;
  if (on(pm::kGuide)) btn |= wpad_btn::kHome;
  if (menu) {
    // Menus (the map, pause screens): the bumpers are - and +, the map's zoom out / zoom in and
    // the pause screens' page switch. Missile (Down) stays on the D-pad and Y.
    if (lb) btn |= wpad_btn::kMinus;
    if (on(pm::kRb)) btn |= wpad_btn::kPlus;
    if (on(pm::kY)) btn |= wpad_btn::kDown;
  } else if (on(pm::kRb) || on(pm::kY)) {
    btn |= wpad_btn::kDown;
  }
  if (lb) {
    if (on(pm::kBack)) btn |= wpad_btn::kMinus;
    if (on(pm::kStart)) btn |= wpad_btn::kPlus;
  } else {
    if (on(pm::kBack)) btn |= wpad_btn::kOne;
    if (on(pm::kStart)) btn |= wpad_btn::kTwo;
  }
  if (menu) {
    if (on(pm::kA)) btn |= wpad_btn::kA;
    if (on(pm::kB)) btn |= wpad_btn::kB;
    if (on(pm::kDpadLeft)) btn |= wpad_btn::kLeft;
    if (on(pm::kDpadRight)) btn |= wpad_btn::kRight;
    if (on(pm::kDpadDown)) btn |= wpad_btn::kDown;
    if (on(pm::kDpadUp)) btn |= wpad_btn::kUp;
  } else {
    if (on(pm::kA)) btn |= wpad_btn::kB;
    if (on(pm::kB)) btn |= wpad_btn::kA;
    // Control order: beams Power, Wave, Ice, Plasma = up, right, down, left;
    // visors Combat, Scan, Thermal, X-Ray = right, up, left, down (the GameCube layout).
    std::uint8_t dir = 0;
    if (lb) {
      dir |= on(pm::kDpadUp) ? 0x1u : 0u;
      dir |= on(pm::kDpadRight) ? 0x2u : 0u;
      dir |= on(pm::kDpadDown) ? 0x4u : 0u;
      dir |= on(pm::kDpadLeft) ? 0x8u : 0u;
      ctl.beam_ctl = dir;
    } else {
      dir |= on(pm::kDpadRight) ? 0x1u : 0u;
      dir |= on(pm::kDpadUp) ? 0x2u : 0u;
      dir |= on(pm::kDpadLeft) ? 0x4u : 0u;
      dir |= on(pm::kDpadDown) ? 0x8u : 0u;
      ctl.visor_ctl = dir;
    }
  }
  ctl.recentre_pitch = on(pm::kRs);
  m_state.c_held = (btn & wpad_btn::kC) != 0u;
  m_state.z_held = (btn & wpad_btn::kZ) != 0u;
  m_state.buttons = btn;
  return ctl;
}

void WpadHle::apply_keyboard_mouse(const WpadKeyboardMouse& km) {
  if (!m_state.connected) {
    return;
  }
  std::uint16_t btn = 0;
  if (km.a) btn |= wpad_btn::kA;
  if (km.b) btn |= wpad_btn::kB;
  if (km.one) btn |= wpad_btn::kOne;
  if (km.two) btn |= wpad_btn::kTwo;
  if (km.plus) btn |= wpad_btn::kPlus;
  if (km.minus) btn |= wpad_btn::kMinus;
  if (km.home) btn |= wpad_btn::kHome;
  if (km.up) btn |= wpad_btn::kUp;
  if (km.down) btn |= wpad_btn::kDown;
  if (km.left) btn |= wpad_btn::kLeft;
  if (km.right) btn |= wpad_btn::kRight;
  if (km.c) {
    btn |= wpad_btn::kC;
    m_state.c_held = true;
  }
  if (km.z) {
    btn |= wpad_btn::kZ;
    m_state.z_held = true;
  }
  m_state.buttons = static_cast<std::uint16_t>(m_state.buttons | btn);

  if (km.stick_x != 0.0f || km.stick_y != 0.0f) {
    const float sx = std::clamp(km.stick_x, -1.0f, 1.0f);
    const float sy = std::clamp(km.stick_y, -1.0f, 1.0f);
    m_state.stick_x = static_cast<std::int8_t>(std::clamp(std::lround(sx * 127.0f), -128L, 127L));
    m_state.stick_y = static_cast<std::int8_t>(std::clamp(std::lround(sy * 127.0f), -128L, 127L));
  }
  if (km.pointer_valid) {
    m_state.ir_x = std::clamp(km.pointer_x, -1.0f, 1.0f);
    m_state.ir_y = std::clamp(km.pointer_y, -1.0f, 1.0f);
  }
}

void WpadHle::write_wpad_status(mpt::mem::GuestMemory& mem,
                                std::uint32_t dst_va,
                                int chan,
                                bool include_nunchuk) const {
  if (dst_va == 0u) {
    return;
  }

  const std::size_t struct_sz = include_nunchuk ? 0x32u : 0x2Au;
  std::array<std::uint8_t, 0x32> zero{};
  mem.write_bytes(dst_va, zero.data(), struct_sz);

  if (chan != 0 || !m_state.connected) {
    mem.write_u8(dst_va + 0x28u, 0xFDu); // WPAD_DEV_NONE
    mem.write_u8(dst_va + 0x29u, 0xFFu); // WPAD_ERR_NO_CONTROLLER (-1)
    return;
  }

  mem.write_u16(dst_va + 0x00u, m_state.buttons);
  // At rest, pointing at the screen: 1 g on Z (zero-centred, in the calibration's 1 g units)
  mem.write_u16(dst_va + 0x02u, 0u);
  mem.write_u16(dst_va + 0x04u, 0u);
  mem.write_u16(dst_va + 0x06u, kAccOneG);

  // Two synthetic sensor-bar LED dots in the 1024x768 camera image. The camera sees the bar move
  // opposite to where the remote points (pointing right/up moves the dots left/down), and KPAD maps
  // the dot midpoint to the screen at about kIrPixelsX/Y camera pixels per half screen (measured on
  // the launcher's cursor), so ir_x/ir_y in [-1, 1] land on the same spot of the picture.
  constexpr float kIrPixelsX = 252.0f;
  constexpr float kIrPixelsY = 270.0f;
  const int cx = static_cast<int>(std::lround(512.0f - m_state.ir_x * kIrPixelsX));
  const int cy = static_cast<int>(std::lround(384.0f + m_state.ir_y * kIrPixelsY));
  const std::uint16_t d0x = static_cast<std::uint16_t>(std::clamp(cx - 80, 0, 1023));
  const std::uint16_t d1x = static_cast<std::uint16_t>(std::clamp(cx + 80, 0, 1023));
  const std::uint16_t dy = static_cast<std::uint16_t>(std::clamp(cy, 0, 767));
  mem.write_u16(dst_va + 0x08u, d0x);
  mem.write_u16(dst_va + 0x0Au, dy);
  mem.write_u16(dst_va + 0x0Cu, 4u);
  mem.write_u8(dst_va + 0x0Eu, 0u);
  mem.write_u16(dst_va + 0x10u, d1x);
  mem.write_u16(dst_va + 0x12u, dy);
  mem.write_u16(dst_va + 0x14u, 4u);
  mem.write_u8(dst_va + 0x16u, 1u);

  mem.write_u8(dst_va + 0x28u, include_nunchuk ? 1u : 0u); // WPAD_DEV_FREESTYLE / WPAD_DEV_CORE
  mem.write_u8(dst_va + 0x29u, 0u); // WPAD_ERR_NONE

  if (include_nunchuk) {
    mem.write_u16(dst_va + 0x2Eu, kNunchukAccOneG); // fsAccZ: 1 g, held level
    mem.write_u8(dst_va + 0x30u, static_cast<std::uint8_t>(m_state.stick_x));
    mem.write_u8(dst_va + 0x31u, static_cast<std::uint8_t>(m_state.stick_y));
  }
}

} // namespace mpt::rt
