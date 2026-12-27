#include "test_harness.hpp"
#include "mpt/gx/gx_types.hpp"
#include "mpt/input/input_manager.hpp"
#include "mpt/input/key_bindings.hpp"

#include <string>

MPT_TEST(input_deadzone_and_prompt_resolution) {
  const auto inside = mpt::input::apply_radial_deadzone(0.05f, 0.05f, 0.15f);
  MPT_CHECK_NEAR(inside.x, 0.0f, 1e-5f);
  MPT_CHECK_NEAR(inside.y, 0.0f, 1e-5f);

  const auto full = mpt::input::apply_radial_deadzone(1.0f, 0.0f, 0.20f);
  MPT_CHECK_NEAR(full.x, 1.0f, 1e-5f);
  MPT_CHECK_NEAR(full.y, 0.0f, 1e-5f);

  const auto mid = mpt::input::apply_radial_deadzone(0.60f, 0.0f, 0.20f);
  MPT_CHECK_NEAR(mid.x, 0.50f, 1e-5f);

  MPT_CHECK_EQ(
      static_cast<int>(mpt::input::resolve_prompt_family(
          mpt::config::ButtonPromptStyle::Auto, mpt::input::ControllerFamily::PlayStation)),
      static_cast<int>(mpt::input::ControllerFamily::PlayStation));
  MPT_CHECK_EQ(
      static_cast<int>(mpt::input::resolve_prompt_family(
          mpt::config::ButtonPromptStyle::Nintendo, mpt::input::ControllerFamily::Xbox)),
      static_cast<int>(mpt::input::ControllerFamily::Nintendo));

  mpt::gx::GxShaderKey k1{};
  mpt::gx::GxShaderKey k2{};
  k2.alpha_test_enabled = true;
  MPT_CHECK(k1.hash() != k2.hash());
}

MPT_TEST(input_merges_every_controller_into_one) {
  using mpt::input::GamepadSnapshot;
  GamepadSnapshot merged{};
  GamepadSnapshot first{};
  first.connected = true;
  first.a_south = true;
  first.left_stick = {0.2f, 0.0f};
  first.right_trigger = 0.3f;
  GamepadSnapshot second{};
  second.connected = true;
  second.start = true;
  second.left_stick = {0.0f, -0.9f};
  second.right_stick = {0.5f, 0.5f};
  second.right_trigger = 0.1f;
  GamepadSnapshot unplugged{};
  unplugged.b_east = true; // not connected: ignored
  mpt::input::merge_gamepad_snapshot(merged, first);
  mpt::input::merge_gamepad_snapshot(merged, second);
  mpt::input::merge_gamepad_snapshot(merged, unplugged);
  MPT_CHECK(merged.connected);
  MPT_CHECK(merged.a_south && merged.start && !merged.b_east);
  MPT_CHECK_NEAR(merged.left_stick.y, -0.9f, 1e-6f); // the stick pushed furthest
  MPT_CHECK_NEAR(merged.left_stick.x, 0.0f, 1e-6f);
  MPT_CHECK_NEAR(merged.right_stick.x, 0.5f, 1e-6f);
  MPT_CHECK_NEAR(merged.right_trigger, 0.3f, 1e-6f);
}

MPT_TEST(input_key_bindings_parse_format_and_hold) {
  using mpt::config::KeyAction;
  namespace in = mpt::input;
  MPT_CHECK_EQ(in::parse_binding_code("Space"), static_cast<int>(SDL_SCANCODE_SPACE));
  MPT_CHECK_EQ(in::parse_binding_code("left ctrl"), static_cast<int>(SDL_SCANCODE_LCTRL));
  MPT_CHECK_EQ(in::parse_binding_code("Mouse Middle"), in::kMouseCodeBase + 2);
  MPT_CHECK_EQ(in::parse_binding_code("NoSuchKey"), -1);
  const auto codes = in::parse_binding("F | Mouse Middle | F | Bogus");
  MPT_CHECK_EQ(codes.size(), 2u);
  MPT_CHECK_EQ(in::format_binding(codes), std::string("F | Mouse Middle"));
  MPT_CHECK(in::parse_binding("").empty());
  // Every default binding names known keys only.
  for (int i = 0; i < mpt::config::kKeyActionCount; ++i) {
    const std::string def = mpt::config::default_key_binding(static_cast<KeyAction>(i));
    MPT_CHECK_EQ(in::format_binding(in::parse_binding(def)), def);
  }
  auto list = mpt::config::default_key_bindings();
  list[static_cast<std::size_t>(KeyAction::Jump)] = "J | Mouse X1";
  in::KeyBindings kb;
  kb.update(list);
  bool keys[SDL_SCANCODE_COUNT] = {};
  MPT_CHECK(!kb.down(KeyAction::Jump, keys, 0u));
  keys[SDL_SCANCODE_SPACE] = true; // no longer jump
  MPT_CHECK(!kb.down(KeyAction::Jump, keys, 0u));
  keys[SDL_SCANCODE_J] = true;
  MPT_CHECK(kb.down(KeyAction::Jump, keys, 0u));
  keys[SDL_SCANCODE_J] = false;
  MPT_CHECK(kb.down(KeyAction::Jump, keys, SDL_BUTTON_MASK(SDL_BUTTON_X1)));
  MPT_CHECK(kb.down(KeyAction::Fire, keys, SDL_BUTTON_LMASK));
  SDL_Event ev{};
  ev.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
  ev.button.button = SDL_BUTTON_RIGHT;
  MPT_CHECK_EQ(in::binding_code_from_event(ev), in::kMouseCodeBase + 3);
}
