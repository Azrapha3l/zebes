// PrimeHack-style first-person controls. The camera, beam and visor logic is ported from PrimeHack
// Source/Core/Core/PrimeHack/Mods/FpsControls.cpp (FpsControls::run_mod_mp1,
// calculate_pitchyaw_delta, update_pitchyaw_locked, handle_beam_visor_switch), PrimeUtils.cpp
// (get_beam_switch, get_visor_switch) and Transform.cpp (build_rotation); the addresses are from
// AddressDBInit.cpp ("Prime 1 Trilogy", NTSC-U). PrimeHack is GPL-2.0-or-later
// (https://github.com/shiiion/dolphin).

#include "mpt/runtime/prime_controls.hpp"

#include "mpt/diagnostics/log.hpp"
#include "mpt/runtime/code_patches.hpp"
#include "mpt/runtime/dispatch.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <mutex>

namespace mpt::rt {

namespace prime_math {

namespace {
// PrimeHack PrimeUtils.h kTurnrateRatio; controller defaults: camera sensitivity 15, horizontal
// stick sensitivity 45, vertical 35 (WiimoteEmu.cpp), applied per 1/60 s frame.
constexpr float kTurnrateRatio = 0.00498665500569808449206349206349f;
constexpr float kPi = 3.141592654f;
} // namespace

float yaw_rate(float stick, float sensitivity) noexcept {
  return stick * 45.0f * 15.0f * kTurnrateRatio * sensitivity;
}

float pitch_rate(float stick, float sensitivity) noexcept {
  return stick * 35.0f * 15.0f * kTurnrateRatio * sensitivity;
}

float wrap_yaw(float t) noexcept {
  constexpr float kTwoPi = kPi * 2.0f;
  return t > kPi ? t - kTwoPi : (t < -kPi ? t + kTwoPi : t);
}

void build_yaw_rotation(float yaw, float m[3][4]) noexcept {
  yaw -= kPi / 2.0f;
  const float sy = std::sin(yaw);
  const float cy = std::cos(yaw);
  m[0][0] = cy;
  m[1][0] = sy;
  m[2][0] = 0.0f;
  m[0][1] = -sy;
  m[1][1] = cy;
  m[2][1] = 0.0f;
  m[0][2] = 0.0f;
  m[1][2] = 0.0f;
  m[2][2] = 1.0f;
}

} // namespace prime_math

namespace {

namespace pg = patch_group;

// Metroid Prime Trilogy, rs5mp1_p.dol (NTSC-U).
constexpr std::uint32_t kStateManager = 0x804BF420u;
constexpr std::uint32_t kTweakPlayer = 0x804DDFF8u;
constexpr std::uint32_t kCursorBase = 0x805C28A8u;
constexpr std::uint32_t kBeamVisorMenuBase = 0x805C28B0u;
constexpr std::uint32_t kPowerupsArrayBase = 0x804BFCD4u;
constexpr std::uint32_t kXfOffset = 0x2Cu;
constexpr std::uint32_t kPowerupsSize = 8u;
constexpr std::uint32_t kPowerupsOffset = 0x30u;
constexpr std::uint32_t kOrbitStateGrapple = 5u;
constexpr float kMaxPitch = 1.52f;

// Beam ids by control (Power, Wave, Ice, Plasma); visors as (visor id, power-up index).
constexpr std::array<std::uint32_t, 4> kBeams{0u, 2u, 1u, 3u};
constexpr std::array<std::array<std::uint32_t, 2>, 4> kVisors{{{0u, 0x11u}, {2u, 0x05u}, {3u, 0x09u}, {1u, 0x0Du}}};

bool guest_ptr(std::uint32_t a) noexcept {
  return a >= 0x80000000u && a < 0x81800000u;
}

struct State {
  std::mutex mutex;
  PrimeControlInput input{};
  PrimeControlSettings settings{};
  bool settings_dirty = true;

  // Guest thread only.
  RuntimeDispatcher* disp = nullptr;
  PrimeControls::Game game = PrimeControls::Game::None;
  bool active = false;
  std::uint64_t last_tb = 0;
  std::uint32_t last_player = 0;
  float pitch = 0.0f;
  float yaw = 0.0f;
  bool beam_pressing = false;
  bool visor_pressing = false;
  int current_beam = 0;
  int current_visor = 0;
  std::array<bool, 4> beam_owned{};
  std::array<bool, 4> visor_owned{};
  // Shared with the beam-change hook (PrimeHack's switch_ready / beamchange_flag / new_beam).
  bool switch_ready = false;
  bool beamchange_flag = false;
  std::uint32_t new_beam = 0;

  std::atomic<bool> camera_active{false};
  std::atomic<bool> menu_active{true};
};

State& st() {
  static State s;
  return s;
}

void read_xf(const mpt::mem::GuestMemory& mem, std::uint32_t addr, float m[3][4]) {
  for (std::uint32_t i = 0; i < 12u; ++i) {
    m[i / 4u][i % 4u] = mem.read_f32(addr + i * 4u);
  }
}

void write_xf(mpt::mem::GuestMemory& mem, std::uint32_t addr, const float m[3][4]) {
  for (std::uint32_t i = 0; i < 12u; ++i) {
    mem.write_f32(addr + i * 4u, m[i / 4u][i % 4u]);
  }
}

// Edge-triggered pick from a control bitmask (bits 0..3 direct, 4 next, 5 previous); returns the
// control index or -1.
int pick(std::uint8_t ctl, bool& pressing, int& current, const std::array<bool, 4>& owned) {
  if ((ctl & 0x3Fu) == 0u) {
    pressing = false;
    return -1;
  }
  if (pressing) {
    return -1;
  }
  pressing = true;
  for (int i = 0; i < 4; ++i) {
    if ((ctl & (1u << i)) != 0u) {
      current = i;
      return i;
    }
  }
  const int step = (ctl & 0x10u) != 0u ? 1 : 3;
  for (int i = 0; i < 4; ++i) {
    current = (current + step) % 4;
    if (owned[static_cast<std::size_t>(current)]) {
      break;
    }
  }
  return current;
}

} // namespace

PrimeControls& PrimeControls::instance() {
  static PrimeControls c;
  return c;
}

void PrimeControls::attach(RuntimeDispatcher& disp, Game game) {
  State& s = st();
  s.disp = &disp;
  s.game = game;
  s.active = false;
  s.last_player = 0;
  if (game == Game::Mp1) {
    disp.set_patch_hook(patch_hook::kMp1BeamChange, &PrimeControls::mp1_beam_change_hook);
  }
  const std::lock_guard<std::mutex> lock(s.mutex);
  s.settings_dirty = true;
}

void PrimeControls::set_settings(const PrimeControlSettings& settings) {
  State& s = st();
  const std::lock_guard<std::mutex> lock(s.mutex);
  if (settings.enabled != s.settings.enabled) {
    s.settings_dirty = true;
  }
  s.settings = settings;
}

void PrimeControls::publish_input(const PrimeControlInput& input) {
  State& s = st();
  const std::lock_guard<std::mutex> lock(s.mutex);
  s.input = input;
}

bool PrimeControls::camera_active() const noexcept {
  return st().camera_active.load(std::memory_order_relaxed);
}

bool PrimeControls::menu_active() const noexcept {
  return st().menu_active.load(std::memory_order_relaxed);
}

void PrimeControls::apply_patch_groups(bool enabled) {
  State& s = st();
  if (s.disp == nullptr || s.game != Game::Mp1) {
    return;
  }
  for (const unsigned g : {pg::kMp1Fps, pg::kMp1GunMove, pg::kMp1BeamMenu, pg::kMp1VisorMenu, pg::kMp1BeamChange}) {
    s.disp->set_patch_group(g, enabled);
  }
  s.switch_ready = false;
  s.beamchange_flag = false;
  MPT_LOG_INFO(mpt::diag::LogCategory::Input, "Dual-stick controls (PrimeHack FpsControls) {}",
               enabled ? "on" : "off");
}

void PrimeControls::on_wpad_read(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  State& s = st();
  if (s.game == Game::None || s.disp == nullptr) {
    return;
  }
  PrimeControlInput in;
  PrimeControlSettings settings;
  bool dirty = false;
  {
    const std::lock_guard<std::mutex> lock(s.mutex);
    in = s.input;
    settings = s.settings;
    dirty = s.settings_dirty;
    s.settings_dirty = false;
  }
  if (dirty) {
    s.active = settings.enabled;
    s.last_player = 0;
    apply_patch_groups(s.active);
  }
  const std::uint64_t tb = (static_cast<std::uint64_t>(ctx.tbu) << 32) | ctx.tbl;
  const std::uint32_t bus_hz = mem.read_u32(0x800000F8u);
  const double tb_hz = static_cast<double>(bus_hz != 0u ? bus_hz / 4u : 60750000u);
  float dt = s.last_tb != 0u && tb > s.last_tb ? static_cast<float>(static_cast<double>(tb - s.last_tb) / tb_hz) : 0.0f;
  dt = std::clamp(dt, 0.0f, 0.05f);
  s.last_tb = tb;
  if (!s.active) {
    s.camera_active.store(false, std::memory_order_relaxed);
    s.menu_active.store(true, std::memory_order_relaxed);
    return;
  }
  if (settings.invert_x) {
    in.look_x = -in.look_x;
  }
  if (settings.invert_y) {
    in.look_y = -in.look_y;
  }
  in.look_x *= settings.sensitivity;
  in.look_y *= settings.sensitivity;
  run_mp1(mem, in, dt);
}

void PrimeControls::run_mp1(mpt::mem::GuestMemory& mem, const PrimeControlInput& in, float dt) {
  State& s = st();
  const std::uint32_t player = mem.read_u32(kStateManager + 0x84Cu);
  if (!guest_ptr(player)) {
    s.camera_active.store(false, std::memory_order_relaxed);
    s.menu_active.store(true, std::memory_order_relaxed);
    s.last_player = 0;
    return;
  }
  const bool menu = mem.read_u32(kStateManager + 0x117Cu) != 0u;
  s.menu_active.store(menu, std::memory_order_relaxed);
  const std::uint32_t xf = player + kXfOffset;
  float m[3][4];
  read_xf(mem, xf, m);
  if (player != s.last_player) {
    // New player object (game start, area load): take its current view.
    s.yaw = std::atan2(m[1][1], m[0][1]);
    s.pitch = std::clamp(mem.read_f32(player + 0x3DCu), -kMaxPitch, kMaxPitch);
    s.last_player = player;
  }

  // Beams and visors.
  const std::uint32_t powerups = mem.read_u32(kPowerupsArrayBase);
  if (guest_ptr(powerups)) {
    const auto owned = [&](std::uint32_t index) {
      return mem.read_u32(powerups + index * kPowerupsSize + kPowerupsOffset) != 0u;
    };
    for (std::size_t i = 0; i < 4u; ++i) {
      s.visor_owned[i] = owned(kVisors[i][1]);
      s.beam_owned[i] = owned(kBeams[i]);
    }
    const int beam = pick(in.beam_ctl, s.beam_pressing, s.current_beam, s.beam_owned);
    if (beam >= 0 && s.switch_ready) {
      s.new_beam = kBeams[static_cast<std::size_t>(beam)];
      s.beamchange_flag = true;
    }
    const std::uint32_t active_visor = powerups + 0x1Cu;
    const bool combat = mem.read_u32(active_visor) == 0u;
    std::uint8_t visor_ctl = in.visor_ctl;
    if (combat) {
      visor_ctl &= static_cast<std::uint8_t>(~1u); // Combat is picked only from another visor
    }
    const int visor = pick(visor_ctl, s.visor_pressing, s.current_visor, s.visor_owned);
    if (visor >= 0 && owned(kVisors[static_cast<std::size_t>(visor)][1])) {
      const std::uint32_t id = kVisors[static_cast<std::size_t>(visor)][0];
      mem.write_u32(active_visor, id);
      if (id == 2u) {
        // Scan visor: start the arm cannon holster animation.
        mem.write_u32(player + 0x488u, 3u);
        mem.write_f32(player + 0x488u + 4u, 0.2f);
      }
    }
  }

  bool bv_menu = false;
  if (const std::uint32_t b = mem.read_u32(kBeamVisorMenuBase); guest_ptr(b)) {
    bv_menu = mem.read_u32(b + 0x32Cu) == 1u;
  }
  const bool locked =
      (mem.read_u32(player + 0x300u) != kOrbitStateGrapple && mem.read_u8(kStateManager + 0xC93u) != 0u) || bv_menu;
  if (locked) {
    // Lock-on: follow the camera so releasing the lock does not snap the view.
    s.disp->set_patch_group(pg::kMp1GunMove, false);
    const std::uint32_t cam_mgr = mem.read_u32(kStateManager + 0x868u);
    const std::uint32_t objects = mem.read_u32(kStateManager + 0x810u);
    if (guest_ptr(cam_mgr) && guest_ptr(objects)) {
      const std::uint16_t uid = mem.read_u16(cam_mgr);
      const std::uint32_t camera = uid != 0xFFFFu ? mem.read_u32(objects + ((uid & 0x3FFu) << 3) + 4u) : 0u;
      if (guest_ptr(camera)) {
        float c[3][4];
        read_xf(mem, camera + kXfOffset, c);
        s.yaw = std::atan2(c[1][1], c[0][1]);
        s.pitch = std::clamp(std::asin(std::clamp(c[2][1], -1.0f, 1.0f)), -kMaxPitch, kMaxPitch);
      }
    }
    mem.write_f32(player + 0x3DCu, s.pitch);
    s.camera_active.store(false, std::memory_order_relaxed);
    return;
  }

  s.disp->set_patch_group(pg::kMp1GunMove, true);
  if (const std::uint32_t cb = mem.read_u32(kCursorBase); guest_ptr(cb)) {
    if (const std::uint32_t cursor = mem.read_u32(cb + 0xC54u); guest_ptr(cursor)) {
      mem.write_u32(cursor + 0x9Cu, 0u);
      mem.write_u32(cursor + 0x15Cu, 0u);
    }
  }

  if (mem.read_u32(player + 0x2F0u) != 0u) {
    // Morph ball / camera transition: keep the facing; pitch is 0 when leaving the ball.
    s.yaw = std::atan2(m[1][1], m[0][1]);
    s.pitch = 0.0f;
    s.camera_active.store(false, std::memory_order_relaxed);
    return;
  }

  if (!menu) {
    if (in.recentre_pitch) {
      s.pitch = std::abs(s.pitch) < 0.05f ? 0.0f : s.pitch * std::max(0.0f, 1.0f - dt * 8.0f);
    } else {
      s.pitch += prime_math::pitch_rate(in.look_y, 1.0f) * dt;
    }
    s.pitch = std::clamp(s.pitch, -kMaxPitch, kMaxPitch);
    s.yaw = prime_math::wrap_yaw(s.yaw - prime_math::yaw_rate(in.look_x, 1.0f) * dt);
  }
  s.camera_active.store(!menu, std::memory_order_relaxed);
  mem.write_f32(player + 0x3DCu, s.pitch);
  prime_math::build_yaw_rotation(s.yaw, m);
  write_xf(mem, xf, m);
  mem.write_f32(kTweakPlayer + 0x134u, kMaxPitch); // max pitch (higher = gimbal lock)
}

void PrimeControls::mp1_beam_change_hook(PpcContext& ctx, mpt::mem::GuestMemory&) {
  // PrimeHack add_beam_change_code_mp1: report readiness; apply a pending pick to r25/r26.
  State& s = st();
  s.switch_ready = true;
  if (s.beamchange_flag) {
    ctx.gpr[26] = s.new_beam;
    ctx.gpr[25] = s.new_beam;
    s.beamchange_flag = false;
    s.switch_ready = false;
  }
}

} // namespace mpt::rt
