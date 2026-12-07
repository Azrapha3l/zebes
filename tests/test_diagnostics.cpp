#include "test_harness.hpp"
#include "mpt/diagnostics/frame_timer.hpp"
#include "mpt/diagnostics/log.hpp"
#include "mpt/diagnostics/symbol_registry.hpp"

MPT_TEST(diagnostics_log_first_and_timer) {
  mpt::diag::init_logging({}, mpt::diag::LogLevel::Info, false);
  mpt::diag::reset_log_first_cache();

  MPT_CHECK(mpt::diag::should_log_first("siteA", 0x80001000u));
  MPT_CHECK(!mpt::diag::should_log_first("siteA", 0x80001000u));
  MPT_CHECK(mpt::diag::should_log_first("siteA", 0x80001004u));

  mpt::diag::FrameTimer timer;
  timer.record_frame(16'000'000ULL);
  timer.record_frame(20'000'000ULL);
  const auto st = timer.stats();
  MPT_CHECK_EQ(st.total_frames, 2ULL);
  MPT_CHECK_NEAR(static_cast<float>(st.avg_frame_ms), 18.0f, 0.01f);
  MPT_CHECK_NEAR(static_cast<float>(st.min_frame_ms), 16.0f, 0.01f);
  MPT_CHECK_NEAR(static_cast<float>(st.max_frame_ms), 20.0f, 0.01f);

  mpt::diag::GuestSymbolRegistry reg;
  reg.add({0x80003100u, 0x40u, "rs5fe_p", "OSInit"});
  reg.sort_and_index();
  const auto sym = reg.lookup(0x80003110u);
  MPT_CHECK(sym.has_value());
  MPT_CHECK_EQ(sym->name, std::string("OSInit"));
  MPT_CHECK_EQ(reg.format_address(0x80003110u), std::string("0x80003110 (rs5fe_p::OSInit+0x10)"));
}
