#include "test_harness.hpp"
#include "tool_protocol.hpp"

#include "mpt/platform/platform.hpp"
#include "mpt/runtime/gamelib_abi.hpp"

#include <string>
#include <vector>

MPT_TEST(tool_protocol_parse_events) {
  MPT_CHECK(!mpt::proto::parse_protocol_line("plain log line").has_value());

  const auto p = mpt::proto::parse_protocol_line("@@protocol 1 zebes-build 0.1.0");
  MPT_CHECK(p.has_value());
  MPT_CHECK(p->kind == mpt::proto::EventKind::Protocol);
  MPT_CHECK_EQ(p->version, 1);
  MPT_CHECK_EQ(p->key, std::string("zebes-build"));
  MPT_CHECK_EQ(p->text, std::string("0.1.0"));

  const auto st = mpt::proto::parse_protocol_line("@@stage compile Compiling and linking");
  MPT_CHECK(st.has_value());
  MPT_CHECK(st->kind == mpt::proto::EventKind::Stage);
  MPT_CHECK_EQ(st->key, std::string("compile"));
  MPT_CHECK_EQ(st->text, std::string("Compiling and linking"));

  const auto prog = mpt::proto::parse_protocol_line("@@progress 0.7500 Lifting DOL");
  MPT_CHECK(prog.has_value());
  MPT_CHECK(prog->kind == mpt::proto::EventKind::Progress);
  MPT_CHECK_NEAR(static_cast<float>(prog->progress), 0.75f, 1e-4f);
  MPT_CHECK_EQ(prog->text, std::string("Lifting DOL"));

  const auto chk = mpt::proto::parse_protocol_line("@@check ok R3ME01 verified");
  MPT_CHECK(chk.has_value());
  MPT_CHECK(chk->kind == mpt::proto::EventKind::Check);
  MPT_CHECK_EQ(chk->key, std::string("ok"));

  const auto done = mpt::proto::parse_protocol_line("@@done");
  MPT_CHECK(done.has_value());
  MPT_CHECK(done->kind == mpt::proto::EventKind::Done);
}

MPT_TEST(platform_run_process_and_abi) {
  MPT_CHECK_EQ(mpt::rt::kGameLibAbiVersion, 2u);

#if defined(_WIN32)
  std::vector<std::string> out_lines;
  const auto res = mpt::platform::run_process(
      {"cmd.exe", "/c", "echo mpt_subproc_ok"},
      {},
      [&](std::string_view line) { out_lines.emplace_back(line); });
  MPT_CHECK(res.launched);
  MPT_CHECK_EQ(res.exit_code, 0);
  MPT_CHECK(!out_lines.empty());
  MPT_CHECK(out_lines.front().find("mpt_subproc_ok") != std::string::npos);
#else
  std::vector<std::string> out_lines;
  const auto res = mpt::platform::run_process(
      {"sh", "-c", "echo mpt_subproc_ok"},
      {},
      [&](std::string_view line) { out_lines.emplace_back(line); });
  MPT_CHECK(res.launched);
  MPT_CHECK_EQ(res.exit_code, 0);
  MPT_CHECK(!out_lines.empty());
  MPT_CHECK(out_lines.front().find("mpt_subproc_ok") != std::string::npos);
#endif
}
