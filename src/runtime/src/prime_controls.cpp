// PrimeHack-style first-person controls. The camera, beam and visor logic is ported from PrimeHack
// Source/Core/Core/PrimeHack/Mods/FpsControls.cpp (FpsControls::run_mod_mp1, run_mod_mp2,
// run_mod_mp3, mp3_handle_lasso, calculate_pitchyaw_delta, update_pitchyaw_locked, handle_beam_visor_switch), PrimeUtils.cpp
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

float mouse_turn(float counts, float sensitivity) noexcept {
  return counts * sensitivity * kTurnrateRatio / 60.0f;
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

std::uint32_t lasso_step(LassoState& s, bool active, bool holding, float frames) noexcept {
  if (!active) {
    s = LassoState{};
    return 0u;
  }
  if (holding && !s.button) {
    s.button = true;
  } else if (!holding) {
    s.button = false;
    s.force += frames;
  }
  const float d = 0.045f * frames;
  if (s.force > 0.0f) {
    s.hand += d;
    s.force -= d;
  } else {
    s.hand -= d;
    s.force = 0.0f;
  }
  s.hand = std::clamp(s.hand, 0.0f, 1.0f);
  return s.hand >= 1.0f ? 4u : 2u;
}

} // namespace prime_math

namespace {

namespace pg = patch_group;

constexpr std::uint32_t kOrbitStateGrapple = 5u;
constexpr float kMaxPitch = 1.52f;

// Per-game addresses from PrimeHack AddressDBInit.cpp (Trilogy, NTSC-U). PrimeHack's dynamic
// addresses read a pointer at every offset but the last, which is added.
struct GameAddrs {
  std::uint32_t state_manager;
  std::uint32_t player_ptr;      // state_manager + this -> CPlayer
  std::uint32_t object_list_ptr; // state_manager + this -> object list
  std::uint32_t camera_mgr_ptr;  // state_manager + this -> pointer ...
  std::uint32_t camera_mgr_add;  // ... + this = camera manager (u16 camera uid)
  std::uint32_t load_state;      // state_manager + this: u32 1 when loaded (0 = no check)
  std::uint32_t lockon_state;    // state_manager + this: u8
  std::uint32_t menu_state;      // state_manager + this: u32
  std::uint32_t xf_offset;
  std::uint32_t camera_state;    // CPlayer offsets
  std::uint32_t orbit_state;
  std::uint32_t pitch;
  std::uint32_t holster_ptr;     // CPlayer + this -> pointer (0: holster state is in CPlayer)
  std::uint32_t holster_add;
  std::int32_t holster_timer;    // from the holster state
  std::uint32_t powerups_base;   // static pointer to the power-up array (MP1) ...
  std::uint32_t powerups_player; // ... or CPlayer + this -> power-up array (MP2)
  std::uint32_t powerups_size;
  std::uint32_t powerups_offset;
  std::uint32_t active_visor;    // power-up array + this
  std::uint32_t cursor_base;
  std::uint32_t bv_menu_base;
  std::uint32_t bv_menu_state;
  std::uint32_t bv_menu_mode;    // 0: none
  unsigned fps_group, gun_move_group, beam_menu_group, visor_menu_group, beam_change_group;
  std::array<std::uint32_t, 4> beams; // beam ids by control
  std::array<std::array<std::uint32_t, 2>, 4> visors; // (visor id, power-up index) by control
};

// rs5mp1_p.dol. Beams: Power, Wave, Ice, Plasma; visors: Combat, Scan, Thermal, X-Ray.
constexpr GameAddrs kMp1{0x804BF420u, 0x84Cu, 0x810u, 0x868u, 0u, 0u, 0xC93u, 0x117Cu, 0x2Cu, 0x2F0u, 0x300u,
                         0x3DCu, 0u, 0x488u, 4, 0x804BFCD4u, 0u, 8u, 0x30u, 0x1Cu, 0x805C28A8u, 0x805C28B0u,
                         0x32Cu, 0u, patch_group::kMp1Fps, patch_group::kMp1GunMove, patch_group::kMp1BeamMenu,
                         patch_group::kMp1VisorMenu, patch_group::kMp1BeamChange, {0u, 2u, 1u, 3u},
                         {{{0u, 0x11u}, {2u, 0x05u}, {3u, 0x09u}, {1u, 0x0Du}}}};
// rs5mp2_p.dol. Beams: Power, Dark, Light, Annihilator; visors: Combat, Scan, Dark, Echo.
constexpr GameAddrs kMp2{0x804E72E8u, 0x14F4u, 0x810u, 0x1514u, 0x10u, 0x153Cu, 0x1667u, 0x2C0Cu, 0x20u, 0x374u,
                         0x390u, 0x5F0u, 0xEA8u, 0x3A4u, -0x20, 0u, 0x12ECu, 12u, 0x5Cu, 0x34u, 0x805CB2C8u,
                         0x805CB314u, 0x340u, 0x34Cu, patch_group::kMp2Fps, patch_group::kMp2GunMove,
                         patch_group::kMp2BeamMenu, patch_group::kMp2VisorMenu, patch_group::kMp2BeamChange,
                         {0u, 1u, 2u, 3u}, {{{0u, 0x08u}, {2u, 0x09u}, {3u, 0x0Au}, {1u, 0x0Bu}}}};

bool guest_ptr(std::uint32_t a) noexcept {
  return a >= 0x80000000u && a < 0x81800000u;
}

// Editor IDs in the Trilogy Olympus cockpit area. These are used only for diagnostic logging.
constexpr std::array kCockpitTraceIds{
    0x18036Fu, 0x180263u, 0x1802A4u, 0x180359u, 0x180208u, 0x180356u,
    0x1802B5u, 0x180453u, 0x180232u,
};

struct CockpitTraceSample {
  std::uint32_t entity = 0, flags = 0, state = 0;
  std::uint32_t stream = 0, channel = 0;
  unsigned reports = 0;
};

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
  bool bv_menu_open = false; // MP2: beam change patch off while the beam/visor menu shows
  // Metroid Prime 3 (read by the code patch hooks on the guest thread).
  prime_math::LassoState lasso{};
  std::uint32_t lasso_result = 0;
  bool trigger_grapple = false;
  bool jump = false;
  bool in_ridley_fight = false;
  const char* mp3_mode = nullptr; // last logged control mode
  float rotary_velocity = 0.0f;   // MP3 combination locks / DNA scanners (mp3_rotary_hook)
  std::uint32_t puzzle_entity = 0, puzzle_state = 0xFFFFFFFFu; // last logged motion puzzle state
  bool trace_cockpit = false;
  std::array<CockpitTraceSample, kCockpitTraceIds.size()> cockpit_trace{};

  std::atomic<bool> camera_active{false};
  std::atomic<bool> menu_active{true};

  // VR (guest thread): the body's yaw (the right stick's turning), whether the head drove the
  // camera last sample, the last turn total seen; and the published camera tag (vr_camera_tag).
  bool vr = false; // PrimeControlSettings::vr, as of this sample
  float fov = 0.0f;           // PrimeControlSettings::fov, as of this sample (read by the MP3 hook)
  bool fov_group_on = false;  // the game's FOV patch group is switched on
  float body_yaw = 0.0f;
  bool vr_free = false;
  bool vr_published = false; // this sample published its camera
  float turn_seen = 0.0f;
  // Mouse look (guest thread): the totals last seen, and this sample's turn in radians.
  double mouse_seen_x = 0.0, mouse_seen_y = 0.0;
  bool mouse_seen = false;
  float mouse_yaw = 0.0f, mouse_pitch = 0.0f;
  std::atomic<float> tag_yaw{0.0f};
  std::atomic<float> tag_pitch{0.0f};
  std::atomic<bool> tag_first_person{false};
};

State& st() {
  static State s;
  return s;
}


// VR: in free look the head turns the camera (body yaw + head yaw, head pitch). Returns false
// when VR is off or there is no head pose, leaving the stick look to the caller.
bool vr_free_look(State& s, const PrimeControlInput& in, float max_pitch) {
  if (!s.vr || !in.head_valid) {
    return false;
  }
  if (!s.vr_free) {
    // Entering free look (game start, after lock-on or the morph ball): keep the current facing.
    s.body_yaw = prime_math::wrap_yaw(s.yaw - in.head_yaw);
    s.turn_seen = in.turn;
    s.vr_free = true;
  }
  const float turned = in.turn - s.turn_seen;
  s.turn_seen = in.turn;
  s.body_yaw = prime_math::wrap_yaw(s.body_yaw - turned);
  s.yaw = prime_math::wrap_yaw(s.body_yaw + in.head_yaw);
  s.pitch = std::clamp(in.head_pitch, -max_pitch, max_pitch);
  return true;
}

// VR: publishes the camera the game draws this sample with (vr_camera_tag). Outside free look the
// head no longer drives the camera; free look picks the facing up again when it resumes.
void vr_publish(State& s, bool first_person, bool free_look) {
  s.vr_published = true;
  if (!free_look) {
    s.vr_free = false;
  }
  s.tag_yaw.store(prime_math::wrap_yaw(s.yaw - s.body_yaw), std::memory_order_relaxed);
  s.tag_pitch.store(s.pitch, std::memory_order_relaxed);
  s.tag_first_person.store(first_person, std::memory_order_relaxed);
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

void trace_cockpit_object(const mpt::mem::GuestMemory& mem, std::uint32_t entity, std::uint32_t flags,
                          std::uint32_t vtable, bool context_action, const PrimeControlInput& in) {
  State& s = st();
  const auto id = mem.read_u32(entity + 0xCu) & 0xFFFFFFu;
  const auto id_position = std::find(kCockpitTraceIds.begin(), kCockpitTraceIds.end(), id);
  if (id_position == kCockpitTraceIds.end() || !guest_ptr(vtable)) {
    return;
  }
  auto& last = s.cockpit_trace[static_cast<std::size_t>(id_position - kCockpitTraceIds.begin())];
  // CScriptStreamedAudio::Think (Trilogy NTSC-U 0x80257E9C) reads these fields.
  const bool streamed_audio = mem.read_u32(vtable + 0x14u) == 0x80257E9Cu;
  const auto state = context_action ? mem.read_u32(entity + 0x14Cu)
                                   : streamed_audio ? mem.read_u8(entity + 0xDCu) : 0u;
  const auto stream = streamed_audio ? mem.read_u32(entity + 0x10Cu) : 0u;
  const auto channel = streamed_audio ? mem.read_u32(entity + 0x110u) : 0u;
  if (last.reports >= 24u || (last.entity == entity && last.flags == flags && last.state == state &&
                              last.stream == stream && last.channel == channel)) {
    return;
  }
  last = {entity, flags, state, stream, channel, last.reports + 1u};
  MPT_LOG_INFO(mpt::diag::LogCategory::Input,
               "MP3 cockpit tb={} id={:06X} entity={:08X} flags={:08X} vtable={:08X} "
               "virtual[3..6]={:08X},{:08X},{:08X},{:08X} state={} progress={:.3f} move=({:.2f},{:.2f}) "
               "stream={:08X} channel={:08X}",
               s.last_tb, id, entity, flags, vtable, mem.read_u32(vtable + 0xCu), mem.read_u32(vtable + 0x10u),
               mem.read_u32(vtable + 0x14u), mem.read_u32(vtable + 0x18u), state,
               context_action ? mem.read_f32(entity + 0x154u) : 0.0f, in.move_x, in.move_y, stream, channel);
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

void PrimeControls::attach(RuntimeDispatcher& disp, Game game, bool trace_mp3_cockpit) {
  State& s = st();
  s.disp = &disp;
  s.game = game;
  s.active = false;
  s.last_player = 0;
  s.trace_cockpit = trace_mp3_cockpit && game == Game::Mp3;
  s.cockpit_trace = {};
  if (game == Game::Mp1) {
    disp.set_patch_hook(patch_hook::kMp1BeamChange, &PrimeControls::mp1_beam_change_hook);
  } else if (game == Game::Mp2) {
    disp.set_patch_hook(patch_hook::kMp2BeamChange, &PrimeControls::mp2_beam_change_hook);
  } else if (game == Game::Mp3) {
    disp.set_patch_hook(patch_hook::kMp3ControlState, &PrimeControls::mp3_control_state_hook);
    disp.set_patch_hook(patch_hook::kMp3Shake, &PrimeControls::mp3_shake_hook);
    disp.set_patch_hook(patch_hook::kMp3LassoHand, &PrimeControls::mp3_lasso_hand_hook);
    disp.set_patch_hook(patch_hook::kMp3LassoState, &PrimeControls::mp3_lasso_state_hook);
    disp.set_patch_hook(patch_hook::kMp3LassoAnim, &PrimeControls::mp3_lasso_anim_hook);
    disp.set_patch_hook(patch_hook::kMp3TriggerGrapple, &PrimeControls::mp3_trigger_grapple_hook);
    disp.set_patch_hook(patch_hook::kMp3Rotary, &PrimeControls::mp3_rotary_hook);
    disp.set_patch_hook(patch_hook::kMp3CameraChange, &PrimeControls::mp3_camera_change_hook);
  }
  s.fov_group_on = false;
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

std::array<float, 4> PrimeControls::vr_camera_tag() const noexcept {
  const State& s = st();
  return {s.tag_yaw.load(std::memory_order_relaxed), s.tag_pitch.load(std::memory_order_relaxed),
          s.tag_first_person.load(std::memory_order_relaxed) ? 1.0f : 0.0f, 0.0f};
}

bool PrimeControls::menu_active() const noexcept {
  return st().menu_active.load(std::memory_order_relaxed);
}

void PrimeControls::apply_patch_groups(bool enabled) {
  State& s = st();
  if (s.disp == nullptr || s.game == Game::None) {
    return;
  }
  if (s.game == Game::Mp3) {
    for (const unsigned group :
         {pg::kMp3Fps, pg::kMp3GunMove, pg::kMp3VisorMenu, pg::kMp3Lasso, pg::kMp3LassoAnim, pg::kMp3Rotary}) {
      s.disp->set_patch_group(group, enabled);
    }
    s.rotary_velocity = 0.0f;
    s.lasso = {};
    s.lasso_result = 0;
    s.trigger_grapple = false;
    s.jump = false;
    s.in_ridley_fight = false;
  } else {
    const GameAddrs& g = s.game == Game::Mp1 ? kMp1 : kMp2;
    for (const unsigned group :
         {g.fps_group, g.gun_move_group, g.beam_menu_group, g.visor_menu_group, g.beam_change_group}) {
      s.disp->set_patch_group(group, enabled);
    }
  }
  s.bv_menu_open = false;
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
  s.fov = s.active ? std::min(settings.fov, 170.0f) : 0.0f;
  apply_fov(mem, s.fov);
  if (!s.active) {
    s.tag_first_person.store(false, std::memory_order_relaxed);
    if (s.trace_cockpit) {
      run_mp3_context(mem, {});
    }
    s.camera_active.store(false, std::memory_order_relaxed);
    s.menu_active.store(true, std::memory_order_relaxed);
    return;
  }
  s.vr = settings.vr;
  if (settings.invert_x) {
    in.look_x = -in.look_x;
  }
  if (settings.invert_y) {
    in.look_y = -in.look_y;
  }
  in.look_x *= settings.sensitivity;
  in.look_y *= settings.sensitivity;
  {
    // PrimeHack FpsControls::calculate_pitchyaw_delta for the mouse: sensitivity * kTurnrateRatio / 60
    // radians per count, moving right turns right and moving up looks up.
    const double dx = s.mouse_seen ? in.mouse_x - s.mouse_seen_x : 0.0;
    const double dy = s.mouse_seen ? in.mouse_y - s.mouse_seen_y : 0.0;
    s.mouse_seen_x = in.mouse_x;
    s.mouse_seen_y = in.mouse_y;
    s.mouse_seen = true;
    s.mouse_yaw = prime_math::mouse_turn(static_cast<float>(dx), settings.mouse_sensitivity) *
                  (settings.invert_x ? -1.0f : 1.0f);
    s.mouse_pitch = prime_math::mouse_turn(static_cast<float>(dy), settings.mouse_sensitivity) *
                    (settings.invert_y ? -1.0f : 1.0f);
  }
  s.vr_published = false;
  if (s.game == Game::Mp3) {
    run_mp3(mem, in, dt);
  } else {
    run_game(mem, in, dt, ctx.gpr[13]);
  }
  if (!s.vr_published) {
    vr_publish(s, false, false); // no player, loading, pointer-only states: the virtual screen
  }
}

void PrimeControls::run_game(mpt::mem::GuestMemory& mem, const PrimeControlInput& in, float dt, std::uint32_t r13) {
  // PrimeHack FpsControls::run_mod_mp1 / run_mod_mp2.
  State& s = st();
  const GameAddrs& g = s.game == Game::Mp1 ? kMp1 : kMp2;
  const auto idle = [&]() {
    s.camera_active.store(false, std::memory_order_relaxed);
    s.menu_active.store(true, std::memory_order_relaxed);
  };
  const std::uint32_t player = mem.read_u32(g.state_manager + g.player_ptr);
  if (!guest_ptr(player)) {
    idle();
    s.last_player = 0;
    return;
  }
  if (g.load_state != 0u && mem.read_u32(g.state_manager + g.load_state) != 1u) {
    idle();
    return;
  }
  const bool menu = mem.read_u32(g.state_manager + g.menu_state) != 0u;
  s.menu_active.store(menu, std::memory_order_relaxed);
  const std::uint32_t xf = player + g.xf_offset;
  float m[3][4];
  read_xf(mem, xf, m);
  if (player != s.last_player) {
    // New player object (game start, area load): take its current view.
    s.yaw = std::atan2(m[1][1], m[0][1]);
    s.pitch = std::clamp(mem.read_f32(player + g.pitch), -kMaxPitch, kMaxPitch);
    s.last_player = player;
  }

  // Beams and visors (handle_beam_visor_switch).
  const std::uint32_t powerups =
      g.powerups_base != 0u ? mem.read_u32(g.powerups_base) : mem.read_u32(player + g.powerups_player);
  if (guest_ptr(powerups)) {
    const auto owned = [&](std::uint32_t index) {
      return mem.read_u32(powerups + index * g.powerups_size + g.powerups_offset) != 0u;
    };
    for (std::size_t i = 0; i < 4u; ++i) {
      s.visor_owned[i] = owned(g.visors[i][1]);
      s.beam_owned[i] = owned(g.beams[i]);
    }
    const int beam = pick(in.beam_ctl, s.beam_pressing, s.current_beam, s.beam_owned);
    if (beam >= 0 && s.switch_ready) {
      s.new_beam = g.beams[static_cast<std::size_t>(beam)];
      s.beamchange_flag = true;
    }
    const std::uint32_t active_visor = powerups + g.active_visor;
    const bool combat = mem.read_u32(active_visor) == 0u;
    std::uint8_t visor_ctl = in.visor_ctl;
    if (combat) {
      visor_ctl &= static_cast<std::uint8_t>(~1u); // Combat is picked only from another visor
    }
    const int visor = pick(visor_ctl, s.visor_pressing, s.current_visor, s.visor_owned);
    if (visor >= 0 && owned(g.visors[static_cast<std::size_t>(visor)][1])) {
      const std::uint32_t id = g.visors[static_cast<std::size_t>(visor)][0];
      mem.write_u32(active_visor, id);
      if (id == 2u) {
        // Scan visor: start the arm cannon holster animation.
        std::uint32_t holster = player + g.holster_add;
        if (g.holster_ptr != 0u) {
          const std::uint32_t p = mem.read_u32(player + g.holster_ptr);
          holster = guest_ptr(p) ? p + g.holster_add : 0u;
        }
        if (holster != 0u) {
          mem.write_u32(holster, 3u);
          mem.write_f32(holster + static_cast<std::uint32_t>(g.holster_timer), 0.2f);
        }
      }
    }
  }

  bool bv_menu = false;
  std::uint32_t bv_base = 0;
  if (const std::uint32_t b = mem.read_u32(g.bv_menu_base); guest_ptr(b)) {
    bv_base = b;
    bv_menu = mem.read_u32(b + g.bv_menu_state) == 1u;
  }
  const bool locked = (mem.read_u32(player + g.orbit_state) != kOrbitStateGrapple &&
                       mem.read_u8(g.state_manager + g.lockon_state) != 0u) ||
                      bv_menu;
  if (locked) {
    // Lock-on: follow the camera so releasing the lock does not snap the view.
    s.disp->set_patch_group(g.gun_move_group, false);
    const std::uint32_t cam_ptr = mem.read_u32(g.state_manager + g.camera_mgr_ptr);
    const std::uint32_t objects = mem.read_u32(g.state_manager + g.object_list_ptr);
    if (guest_ptr(cam_ptr) && guest_ptr(objects)) {
      const std::uint16_t uid = mem.read_u16(cam_ptr + g.camera_mgr_add);
      const std::uint32_t camera = uid != 0xFFFFu ? mem.read_u32(objects + ((uid & 0x3FFu) << 3) + 4u) : 0u;
      if (guest_ptr(camera)) {
        float c[3][4];
        read_xf(mem, camera + g.xf_offset, c);
        s.yaw = std::atan2(c[1][1], c[0][1]);
        s.pitch = std::clamp(std::asin(std::clamp(c[2][1], -1.0f, 1.0f)), -kMaxPitch, kMaxPitch);
      }
    }
    mem.write_f32(player + g.pitch, s.pitch);
    if (bv_menu && g.bv_menu_mode != 0u && mem.read_u32(bv_base + g.bv_menu_mode) != 0xFFFFFFFFu &&
        !s.bv_menu_open) {
      s.disp->set_patch_group(g.beam_change_group, false);
      s.bv_menu_open = true;
    }
    s.camera_active.store(false, std::memory_order_relaxed);
    vr_publish(s, !bv_menu, false); // locked on: still the first-person view
    return;
  }
  if (s.bv_menu_open) {
    s.disp->set_patch_group(g.beam_change_group, true);
    s.bv_menu_open = false;
  }

  s.disp->set_patch_group(g.gun_move_group, true);
  if (const std::uint32_t cb = mem.read_u32(g.cursor_base); guest_ptr(cb)) {
    if (const std::uint32_t cursor = mem.read_u32(cb + 0xC54u); guest_ptr(cursor)) {
      mem.write_u32(cursor + 0x9Cu, 0u);
      mem.write_u32(cursor + 0x15Cu, 0u);
    }
  }

  if (mem.read_u32(player + g.camera_state) != 0u) {
    // Morph ball / camera transition: keep the facing; pitch is 0 when leaving the ball.
    s.yaw = std::atan2(m[1][1], m[0][1]);
    s.pitch = 0.0f;
    s.camera_active.store(false, std::memory_order_relaxed);
    vr_publish(s, false, false);
    return;
  }

  if (!menu && vr_free_look(s, in, kMaxPitch)) {
    // VR: the head turned the camera.
  } else if (!menu) {
    if (in.recentre_pitch) {
      s.pitch = std::abs(s.pitch) < 0.05f ? 0.0f : s.pitch * std::max(0.0f, 1.0f - dt * 8.0f);
    } else {
      s.pitch += prime_math::pitch_rate(in.look_y, 1.0f) * dt - s.mouse_pitch;
    }
    s.pitch = std::clamp(s.pitch, -kMaxPitch, kMaxPitch);
    s.yaw = prime_math::wrap_yaw(s.yaw - prime_math::yaw_rate(in.look_x, 1.0f) * dt - s.mouse_yaw);
  }
  s.camera_active.store(!menu, std::memory_order_relaxed);
  vr_publish(s, !menu, !menu);
  mem.write_f32(player + g.pitch, s.pitch);
  prime_math::build_yaw_rotation(s.yaw, m);
  write_xf(mem, xf, m);
  if (s.game == Game::Mp1) {
    mem.write_f32(0x804DDFF8u + 0x134u, kMaxPitch); // tweak_player max pitch (higher = gimbal lock)
  } else {
    // MP2's tweak_player is found from r13 (SDA) and stores the max pitch in degrees.
    const std::uint32_t p = mem.read_u32(r13 - 0x6410u);
    if (guest_ptr(p)) {
      if (const std::uint32_t tweak = mem.read_u32(p); guest_ptr(tweak)) {
        mem.write_f32(tweak + 0x180u, 87.0896f);
      }
    }
  }
}

void PrimeControls::run_mp3(mpt::mem::GuestMemory& mem, const PrimeControlInput& in, float dt) {
  // PrimeHack FpsControls::run_mod_mp3, at the "Prime 3 Trilogy" addresses (NTSC-U).
  constexpr std::uint32_t kStateManager = 0x805C6C68u;
  constexpr std::uint32_t kCursorDlgEnabled = 0x805C8D77u; // u8
  constexpr std::uint32_t kLockonState = 0x805C6DB7u;      // u8
  constexpr std::uint32_t kCursorBase = 0x8066FD08u;
  constexpr std::uint32_t kWorldBase = 0x8066FCFCu;        // also the beam/visor menu base
  constexpr std::uint32_t kXf = 0x3Cu;
  constexpr std::uint32_t kAngularMomentZ = 0x174u, kBallState = 0x358u, kLockonType = 0x370u,
                          kPitch = 0x784u, kPowerups = 0x35A8u, kControlStatePtr = 0x3AECu;
  // Visors by control (Combat, Scan, Command, X-Ray): visor id, power-up index.
  constexpr std::array<std::array<std::uint32_t, 2>, 4> kVisors{{{0u, 0x0Bu}, {1u, 0x0Cu}, {2u, 0x0Du}, {3u, 0x0Eu}}};
  State& s = st();
  const char* mode = "?";
  const auto set_cam = [&](bool camera, bool menu) {
    s.camera_active.store(camera, std::memory_order_relaxed);
    s.menu_active.store(menu, std::memory_order_relaxed);
    if (mode != s.mp3_mode) {
      s.mp3_mode = mode;
      MPT_LOG_INFO(mpt::diag::LogCategory::Input, "MP3 controls: {}", mode);
    }
  };
  s.trigger_grapple = false;
  s.jump = in.jump;
  run_mp3_context(mem, in);

  if (mem.read_u8(kCursorDlgEnabled) != 0u) {
    // A menu with a cursor (pause, map, logbook, ship): the stick moves the pointer.
    s.disp->set_patch_group(pg::kMp3GunMove, false);
    mode = "cursor menu";
    set_cam(false, true);
    return;
  }
  const std::uint32_t sm = mem.read_u32(kStateManager);
  const std::uint32_t player = guest_ptr(sm) ? mem.read_u32(sm + 0x2184u) : 0u;
  if (!guest_ptr(player)) {
    mode = "no player";
    set_cam(false, true);
    s.last_player = 0;
    return;
  }
  const bool menu = mem.read_u32(kStateManager + 0x32Cu) != 0u;

  // Visors (handle_beam_visor_switch; Metroid Prime 3 has no beams to pick).
  if (const std::uint32_t powerups = mem.read_u32(player + kPowerups); guest_ptr(powerups)) {
    const auto owned = [&](std::uint32_t index) { return mem.read_u32(powerups + index * 12u + 0x58u) != 0u; };
    for (std::size_t i = 0; i < 4u; ++i) {
      s.visor_owned[i] = owned(kVisors[i][1]);
    }
    const std::uint32_t active_visor = powerups + 0x34u;
    std::uint8_t visor_ctl = in.visor_ctl;
    if (mem.read_u32(active_visor) == 0u) {
      visor_ctl &= static_cast<std::uint8_t>(~1u);
    }
    const int visor = pick(visor_ctl, s.visor_pressing, s.current_visor, s.visor_owned);
    if (visor >= 0 && owned(kVisors[static_cast<std::size_t>(visor)][1])) {
      mem.write_u32(active_visor, kVisors[static_cast<std::size_t>(visor)][0]);
    }
  }

  // The Ridley fight (falling down the shaft) is aimed with the pointer: every patch off.
  bool ridley = false;
  if (const std::uint32_t wb = mem.read_u32(kWorldBase); guest_ptr(wb)) {
    const std::uint64_t world = (static_cast<std::uint64_t>(mem.read_u32(wb + 8u)) << 32) | mem.read_u32(wb + 12u);
    ridley = world == 0x6FB8EF2A9523C343ull && mem.read_u32(sm + 0x2150u) == 0x16u;
  }
  if (ridley != s.in_ridley_fight) {
    for (const unsigned group : {pg::kMp3Fps, pg::kMp3GunMove, pg::kMp3VisorMenu, pg::kMp3Lasso, pg::kMp3LassoAnim}) {
      s.disp->set_patch_group(group, !ridley);
    }
    s.in_ridley_fight = ridley;
  }
  if (ridley) {
    mode = "Ridley fall (pointer aim)";
    set_cam(false, true);
    return;
  }

  s.trigger_grapple = in.grapple;
  // Grapple voltage (move stick forward/back while lassoed) keeps the game's own animation.
  s.disp->set_patch_group(pg::kMp3LassoAnim, !in.forward_back);

  const std::uint32_t xf = player + kXf;
  float m[3][4];
  read_xf(mem, xf, m);
  if (player != s.last_player) {
    s.pitch = std::clamp(mem.read_f32(player + kPitch), -kMaxPitch, kMaxPitch);
    s.last_player = player;
  }

  const std::uint32_t lockon_type = mem.read_u32(player + kLockonType);
  bool bv_menu = false;
  if (const std::uint32_t b = mem.read_u32(kWorldBase); guest_ptr(b)) {
    bv_menu = mem.read_u32(b + 0x300u) == 3u;
  }
  if ((lockon_type == 0u && mem.read_u8(kLockonState) != 0u) || lockon_type == 1u || bv_menu) {
    // Lock-on (update_pitchyaw_locked): follow the camera so releasing the lock does not snap.
    s.disp->set_patch_group(pg::kMp3GunMove, false);
    const std::uint32_t objects = mem.read_u32(sm + 0x1010u);
    const std::uint32_t cm0 = mem.read_u32(kStateManager + 0x10u);
    const std::uint32_t cm1 = guest_ptr(cm0) ? mem.read_u32(cm0 + 0xCu) : 0u;
    if (guest_ptr(objects) && guest_ptr(cm1)) {
      const std::uint16_t uid = mem.read_u16(cm1 + 0x16u);
      const std::uint32_t camera = uid != 0xFFFFu ? mem.read_u32(objects + ((uid & 0x3FFu) << 3) + 4u) : 0u;
      if (guest_ptr(camera)) {
        float c[3][4];
        read_xf(mem, camera + kXf, c);
        s.yaw = std::atan2(c[1][1], c[0][1]);
        s.pitch = std::clamp(std::asin(std::clamp(c[2][1], -1.0f, 1.0f)), -kMaxPitch, kMaxPitch);
      }
    }
    mem.write_f32(player + kPitch, s.pitch);
    mode = "lock-on";
    set_cam(false, false);
    vr_publish(s, !bv_menu, false); // locked on: still the first-person view
    return;
  }

  s.lasso_result = prime_math::lasso_step(s.lasso, lockon_type == 2u, in.grapple, dt * 60.0f);

  s.disp->set_patch_group(pg::kMp3GunMove, true);
  if (const std::uint32_t cb = mem.read_u32(kCursorBase); guest_ptr(cb)) {
    if (const std::uint32_t cursor = mem.read_u32(cb + 0xC54u); guest_ptr(cursor)) {
      mem.write_u32(cursor + 0x9Cu, 0u);
      mem.write_u32(cursor + 0x15Cu, 0u);
    }
  }
  s.yaw = std::atan2(m[1][1], m[0][1]);
  if (mem.read_u32(player + kBallState) != 0u) {
    // Morph ball: pitch is 0 when leaving the ball.
    s.pitch = 0.0f;
    mode = "morph ball";
    set_cam(false, false);
    vr_publish(s, false, false);
    return;
  }
  const std::uint32_t cs = mem.read_u32(player + kControlStatePtr);
  if (!guest_ptr(cs) || mem.read_u32(cs + 0x7CCu) != 1u) {
    // Not in free first-person control (ship cockpit, cutscene): the stick moves the pointer.
    mode = "no free control (pointer)";
    set_cam(false, true);
    vr_publish(s, false, false);
    return;
  }
  if (!menu && vr_free_look(s, in, kMaxPitch)) {
    // VR: the head turned the camera.
  } else if (!menu) {
    if (in.recentre_pitch) {
      s.pitch = std::abs(s.pitch) < 0.05f ? 0.0f : s.pitch * std::max(0.0f, 1.0f - dt * 8.0f);
    } else {
      s.pitch += prime_math::pitch_rate(in.look_y, 1.0f) * dt - s.mouse_pitch;
    }
    s.pitch = std::clamp(s.pitch, -kMaxPitch, kMaxPitch);
    s.yaw = prime_math::wrap_yaw(s.yaw - prime_math::yaw_rate(in.look_x, 1.0f) * dt - s.mouse_yaw);
  }
  mode = menu ? "paused" : "free look";
  set_cam(!menu, menu);
  vr_publish(s, !menu, !menu);
  mem.write_f32(player + kPitch, s.pitch);
  prime_math::build_yaw_rotation(s.yaw, m);
  write_xf(mem, xf, m);
  mem.write_f32(player + kAngularMomentZ, 1e-7f); // keeps the game's own turning from fighting the yaw
}

namespace {

// PrimeHack ViewModifier::adjust_viewmodel with its automatic arm adjustment: the arm cannon moves
// in and the near plane closer as the field of view widens, so the arm stays in view.
void adjust_viewmodel(mpt::mem::GuestMemory& mem, float fov, std::uint32_t arm, std::uint32_t znear,
                      std::uint32_t znear_value) {
  float left = 0.25f;
  float forward = 0.30f;
  const float up = -0.35f;
  bool apply_znear = false;
  if (fov > 125.0f) {
    left = 0.22f;
    forward = -0.02f;
    apply_znear = true;
  } else if (fov >= 75.0f) {
    const float t = (fov - 75.0f) / (125.0f - 75.0f);
    left += (0.22f - left) * t;
    forward += (-0.02f - forward) * t;
    apply_znear = true;
  }
  if (apply_znear && guest_ptr(znear)) {
    mem.write_u32(znear, znear_value);
  }
  if (guest_ptr(arm)) {
    mem.write_f32(arm, left);
    mem.write_f32(arm + 4u, forward);
    mem.write_f32(arm + 8u, up);
  }
}

// MP3 (PrimeHack ViewModifier::adjust_fov_mp3): the FOV of the camera with this id, unless it is a
// cinematic camera that keeps its own.
void adjust_fov_mp3(mpt::mem::GuestMemory& mem, float fov, std::uint16_t camera_id) {
  constexpr std::uint32_t kStateManager = 0x805C6C68u;
  const std::uint32_t sm = mem.read_u32(kStateManager);
  const std::uint32_t object_list = guest_ptr(sm) ? mem.read_u32(sm + 0x1010u) : 0u;
  if (!guest_ptr(object_list)) {
    return;
  }
  const std::uint32_t camera = mem.read_u32(object_list + ((camera_id & 0x7FFu) << 3) + 4u);
  if (!guest_ptr(camera)) {
    return;
  }
  const std::uint32_t cine = mem.read_u32(camera + 0x2E4u);
  if (guest_ptr(cine) && (mem.read_u8(cine + 0x38u) & 0x20u) != 0u) {
    return;
  }
  const std::uint32_t params = mem.read_u32(camera + 0x178u);
  if (guest_ptr(params)) {
    mem.write_f32(params + 0x1Cu, fov);
    mem.write_f32(params + 0x18u, fov);
  }
}

} // namespace

// The game camera's field of view each input sample (PrimeHack ViewModifier::run_mod_mp1/2/3, at
// the Trilogy NTSC-U addresses from AddressDBInit.cpp; GPL-2.0-or-later). 0 switches it off.
void PrimeControls::apply_fov(mpt::mem::GuestMemory& mem, float fov) {
  State& s = st();
  const unsigned group = s.game == Game::Mp1 ? pg::kMp1Fov : s.game == Game::Mp2 ? pg::kMp2Fov : pg::kMp3Fov;
  const auto set_group = [&](bool on) {
    if (on != s.fov_group_on) {
      s.fov_group_on = on;
      s.disp->set_patch_group(group, on);
      MPT_LOG_INFO(mpt::diag::LogCategory::Input, "Field of view {}", on ? std::to_string(static_cast<int>(fov + 0.5f)) + " degrees" : std::string("game default"));
    }
  };
  if (fov <= 0.0f) {
    set_group(false);
    return;
  }
  if (s.game == Game::Mp1) {
    constexpr std::uint32_t kStaticFovFp = 0x805C0E38u, kStaticFovTp = 0x805C0E3Cu, kGunPos = 0x804DDAE4u;
    set_group(true);
    const std::uint32_t objects = mem.read_u32(kMp1.state_manager + kMp1.object_list_ptr);
    const std::uint32_t cam_mgr = mem.read_u32(kMp1.state_manager + kMp1.camera_mgr_ptr);
    if (!guest_ptr(objects) || !guest_ptr(cam_mgr)) {
      return;
    }
    const std::uint16_t id = mem.read_u16(cam_mgr);
    if (id == 0xFFFFu) {
      return;
    }
    const std::uint32_t camera = mem.read_u32(objects + ((id & 0x3FFu) << 3) + 4u);
    if (!guest_ptr(camera)) {
      return;
    }
    mem.write_f32(camera + 0x164u, fov);
    mem.write_f32(kStaticFovFp, fov);
    mem.write_f32(kStaticFovTp, fov);
    adjust_viewmodel(mem, fov, kGunPos, camera + 0x168u, 0x3D200000u);
  } else if (s.game == Game::Mp2) {
    constexpr std::uint32_t kMenuWorldId = 0x69802220u, kWorldIdPtr = 0x805081CCu, kTweakGun = 0x805CB274u;
    const std::uint32_t world = mem.read_u32(kWorldIdPtr);
    if (guest_ptr(world) && mem.read_u32(world) == kMenuWorldId) {
      set_group(false); // the title menu world keeps its own views
      return;
    }
    set_group(true);
    const std::uint32_t objects = mem.read_u32(kMp2.state_manager + kMp2.object_list_ptr);
    const std::uint32_t cam_ptr = mem.read_u32(kMp2.state_manager + kMp2.camera_mgr_ptr);
    if (!guest_ptr(objects) || !guest_ptr(cam_ptr) || mem.read_u32(kMp2.state_manager + kMp2.load_state) != 1u) {
      return;
    }
    const std::uint16_t id = mem.read_u16(cam_ptr + kMp2.camera_mgr_add);
    if (id == 0xFFFFu) {
      return;
    }
    const std::uint32_t camera = mem.read_u32(objects + ((id & 0x3FFu) << 3) + 4u);
    if (!guest_ptr(camera)) {
      return;
    }
    mem.write_f32(camera + 0x1E8u, fov);
    const std::uint32_t tweak = mem.read_u32(kTweakGun);
    const std::uint32_t gun = guest_ptr(tweak) ? mem.read_u32(tweak) : 0u;
    adjust_viewmodel(mem, fov, guest_ptr(gun) ? gun + 0x4Cu : 0u, camera + 0x1C4u, 0x3D200000u);
  } else if (s.game == Game::Mp3) {
    constexpr std::uint32_t kStateManager = 0x805C6C68u, kTweakGun = 0x8066F87Cu;
    set_group(true);
    // camera_manager: [[state_manager + 0x10] + 0xC] + 0x16 (a u16 camera id).
    const std::uint32_t a = mem.read_u32(kStateManager + 0x10u);
    const std::uint32_t b = guest_ptr(a) ? mem.read_u32(a + 0xCu) : 0u;
    if (!guest_ptr(b)) {
      return;
    }
    const std::uint32_t cam_mgr = b + 0x16u;
    const std::uint16_t id = mem.read_u16(cam_mgr);
    if (id == 0xFFFFu) {
      return;
    }
    adjust_fov_mp3(mem, fov, id);
    if ((id & 0x7FFu) != 4u) {
      adjust_fov_mp3(mem, fov, 4u); // the third-person camera, kept in step
    }
    // perspective_info: [[camera_manager + 0x2] + 0x14].
    const std::uint32_t c = mem.read_u32(cam_mgr + 0x2u);
    const std::uint32_t persp = guest_ptr(c) ? mem.read_u32(c + 0x14u) : 0u;
    if (!guest_ptr(persp)) {
      return;
    }
    const std::uint32_t tweak = mem.read_u32(kTweakGun);
    const std::uint32_t gun = guest_ptr(tweak) ? mem.read_u32(tweak) : 0u;
    adjust_viewmodel(mem, fov, guest_ptr(gun) ? gun + 0xE0u : 0u, persp + 0x8Cu, 0x3DCCCCCDu);
  }
}

void PrimeControls::mp3_camera_change_hook(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  // The original instruction (stw r0, 0x14(r6)), then the new camera's FOV.
  mem.write_u32(ctx.gpr[6] + 0x14u, ctx.gpr[0]);
  const float fov = st().fov;
  if (fov > 0.0f) {
    adjust_fov_mp3(mem, fov, static_cast<std::uint16_t>(ctx.gpr[0]));
  }
}

void PrimeControls::mp3_control_state_hook(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  // PrimeHack add_control_state_hook_mp3: `stw r6, 0x78(r3)` except on the player.
  std::uint32_t player = 0;
  if (const std::uint32_t a = mem.read_u32(0x805C6C6Cu); guest_ptr(a)) {
    if (const std::uint32_t b = mem.read_u32(a + 4u); guest_ptr(b)) {
      player = mem.read_u32(b + 0x2184u);
    }
  }
  if (ctx.gpr[31] != player) {
    mem.write_u32(ctx.gpr[31] + 0x78u, ctx.gpr[6]);
  }
  ctx.gpr[3] = ctx.gpr[31];
}

void PrimeControls::mp3_shake_hook(PpcContext& ctx, mpt::mem::GuestMemory&) {
  ctx.gpr[26] = st().jump ? 1u : 0u; // PrimeHack wiimote_shake_override
}

void PrimeControls::mp3_lasso_hand_hook(PpcContext& ctx, mpt::mem::GuestMemory&) {
  ctx.fpr[2].set_s(st().lasso.hand); // lfs f2, grapple_hand_x
}

void PrimeControls::mp3_lasso_state_hook(PpcContext& ctx, mpt::mem::GuestMemory&) {
  ctx.gpr[30] = st().lasso_result; // lwz r30, grapple_lasso_state
}

void PrimeControls::mp3_lasso_anim_hook(PpcContext& ctx, mpt::mem::GuestMemory& mem) {
  const float x = st().lasso.hand;
  ctx.fpr[0].set_s(x);
  ctx.fpr[2].set_s(x / 4.0f);
  mem.write_f32(ctx.gpr[23] + 0x1C8u, x / 4.0f);
}

// PrimeHack ContextSensitiveControls::run_mod (Prime 3 Trilogy): motion puzzles (levers, the ship
// radio's frequency dial) are stepped with the move stick forward/back while they are being worked
// (state 3), and combination locks and DNA scanners turn with it left/right. Walks the object list
// as PrimeHack does; runs in every control mode (the cockpit is a cursor menu).
void PrimeControls::run_mp3_context(mpt::mem::GuestMemory& mem, const PrimeControlInput& in) {
  constexpr std::uint32_t kStateManager = 0x805C6C68u;
  constexpr std::uint32_t kMotionVf = 0x802E0DACu;         // motion puzzle accept function
  constexpr int kObjectListMaxSize = 2048;
  State& s = st();
  const bool forward = in.move_y > 0.5f, back = in.move_y < -0.5f;
  const bool right = in.move_x > 0.5f, left = in.move_x < -0.5f;
  s.rotary_velocity = (right ? 0.04f : 0.0f) - (left ? 0.04f : 0.0f);
  const std::uint32_t sm = mem.read_u32(kStateManager);
  const std::uint32_t object_list = guest_ptr(sm) ? mem.read_u32(sm + 0x1010u) : 0u;
  if (!guest_ptr(object_list)) {
    return;
  }
  std::uint32_t it = object_list + 4u;
  for (int i = 0; i < kObjectListMaxSize; ++i) {
    const std::uint32_t entity = mem.read_u32(it);
    if (guest_ptr(entity)) {
      const std::uint32_t flags = mem.read_u32(entity + 0x38u);
      bool process = (flags & 0x20000000u) != 0u && ((flags >> 8) & 0x2000u) == 0u;
      process |= ((flags >> 8) & 0x1000u) != 0u;
      const std::uint32_t vf_table = (process || s.trace_cockpit) ? mem.read_u32(entity) : 0u;
      const bool context_action = guest_ptr(vf_table) && mem.read_u32(vf_table + 0xCu) == kMotionVf;
      if (s.trace_cockpit) {
        trace_cockpit_object(mem, entity, flags, vf_table, context_action, in);
      }
      if (s.active && process && context_action) {
        const std::uint32_t state = mem.read_u32(entity + 0x14Cu);
        if (state != s.puzzle_state || entity != s.puzzle_entity) {
          if (state != 0u || s.puzzle_entity == entity) {
            MPT_LOG_INFO(mpt::diag::LogCategory::Input, "MP3 motion puzzle {:06X} state {} step {:.2f}",
                         mem.read_u32(entity + 0xCu) & 0xFFFFFFu, state, mem.read_f32(entity + 0x154u));
            s.puzzle_entity = entity;
            s.puzzle_state = state;
          }
        }
        if (state == 3u) {
          float step = mem.read_f32(entity + 0x154u);
          step += (forward ? 0.05f : 0.0f) - (back ? 0.05f : 0.0f);
          mem.write_f32(entity + 0x154u, std::clamp(step, 0.0f, 1.0f));
        }
      }
    }
    const std::uint16_t next = mem.read_u16(it + 6u);
    if (next == 0xFFFFu) {
      break;
    }
    it = object_list + 4u + static_cast<std::uint32_t>(next) * 8u;
  }
}

void PrimeControls::mp3_rotary_hook(PpcContext& ctx, mpt::mem::GuestMemory&) {
  ctx.fpr[1].set_s(st().rotary_velocity); // bctrl -> f1: the rotary's turn speed this frame
}

void PrimeControls::mp3_trigger_grapple_hook(PpcContext& ctx, mpt::mem::GuestMemory&) {
  ctx.gpr[3] = st().trigger_grapple ? 1u : 0u; // the patched function then returns (blr)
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

void PrimeControls::mp2_beam_change_hook(PpcContext& ctx, mpt::mem::GuestMemory&) {
  // PrimeHack add_beam_change_code_mp2: as for MP1, with the beam in r30/r31.
  State& s = st();
  s.switch_ready = true;
  if (s.beamchange_flag) {
    ctx.gpr[31] = s.new_beam;
    ctx.gpr[30] = s.new_beam;
    s.beamchange_flag = false;
    s.switch_ready = false;
  }
}

} // namespace mpt::rt
