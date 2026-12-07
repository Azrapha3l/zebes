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
