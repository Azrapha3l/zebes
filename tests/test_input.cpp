#include "test_harness.hpp"
#include "mpt/gx/gx_types.hpp"
#include "mpt/input/input_manager.hpp"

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
