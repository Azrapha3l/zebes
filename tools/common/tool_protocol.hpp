#pragma once

#include <cstdio>
#include <optional>
#include <string>
#include <string_view>

namespace mpt::proto {

inline constexpr int kProtocolVersion = 1;

enum class EventKind {
  Protocol,
  Stage,
  Progress,
  Tool,
  Info,
  Warn,
  Skip,
  Check,
  Extracted,
  Error,
  Done,
};

struct ProtocolEvent {
  EventKind kind = EventKind::Info;
  std::string key;    // stage id, tool name, ok/bad, none/current/stale/incomplete
  std::string subkey; // tool start/end, etc.
  std::string text;
  double progress = -1.0;
  int version = 0;
};

inline void emit_raw(std::string_view line) {
  std::fwrite(line.data(), 1, line.size(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}

inline void emit_protocol(std::string_view tool, std::string_view version) {
  std::printf("@@protocol %d %.*s %.*s\n",
              kProtocolVersion,
              static_cast<int>(tool.size()), tool.data(),
              static_cast<int>(version.size()), version.data());
  std::fflush(stdout);
}

inline void emit_stage(std::string_view id, std::string_view title) {
  std::printf("@@stage %.*s %.*s\n",
              static_cast<int>(id.size()), id.data(),
              static_cast<int>(title.size()), title.data());
  std::fflush(stdout);
}

inline void emit_progress(double ratio, std::string_view text = {}) {
  if (ratio < 0.0) ratio = 0.0;
  if (ratio > 1.0) ratio = 1.0;
  if (text.empty()) {
    std::printf("@@progress %.4f\n", ratio);
  } else {
    std::printf("@@progress %.4f %.*s\n", ratio, static_cast<int>(text.size()), text.data());
  }
  std::fflush(stdout);
}

inline void emit_tool_start(std::string_view name, std::string_view cmdline) {
  std::printf("@@tool %.*s start %.*s\n",
              static_cast<int>(name.size()), name.data(),
              static_cast<int>(cmdline.size()), cmdline.data());
  std::fflush(stdout);
}

inline void emit_tool_end(std::string_view name, int exit_code, std::string_view log_path) {
  std::printf("@@tool %.*s end %d %.*s\n",
              static_cast<int>(name.size()), name.data(),
              exit_code,
              static_cast<int>(log_path.size()), log_path.data());
  std::fflush(stdout);
}

inline void emit_info(std::string_view text) {
  std::printf("@@info %.*s\n", static_cast<int>(text.size()), text.data());
  std::fflush(stdout);
}

inline void emit_warn(std::string_view text) {
  std::printf("@@warn %.*s\n", static_cast<int>(text.size()), text.data());
  std::fflush(stdout);
}

inline void emit_skip(std::string_view text) {
  std::printf("@@skip %.*s\n", static_cast<int>(text.size()), text.data());
  std::fflush(stdout);
}

inline void emit_check(bool ok, std::string_view text) {
  std::printf("@@check %s %.*s\n", ok ? "ok" : "bad", static_cast<int>(text.size()), text.data());
  std::fflush(stdout);
}

inline void emit_extracted(std::string_view state, std::string_view text) {
  std::printf("@@extracted %.*s %.*s\n",
              static_cast<int>(state.size()), state.data(),
              static_cast<int>(text.size()), text.data());
  std::fflush(stdout);
}

inline void emit_error(std::string_view text) {
  std::printf("@@error %.*s\n", static_cast<int>(text.size()), text.data());
  std::fflush(stdout);
}

inline void emit_done() {
  std::printf("@@done\n");
  std::fflush(stdout);
}

inline std::pair<std::string_view, std::string_view> split_word(std::string_view s) {
  while (!s.empty() && s.front() == ' ') {
    s.remove_prefix(1);
  }
  const std::size_t sp = s.find(' ');
  if (sp == std::string_view::npos) {
    return {s, {}};
  }
  std::string_view rest = s.substr(sp + 1);
  while (!rest.empty() && rest.front() == ' ') {
    rest.remove_prefix(1);
  }
  return {s.substr(0, sp), rest};
}

inline std::optional<ProtocolEvent> parse_protocol_line(std::string_view line) {
  if (!line.starts_with("@@")) {
    return std::nullopt;
  }
  line.remove_prefix(2);
  const auto [tag, rest] = split_word(line);
  ProtocolEvent ev{};

  if (tag == "done") {
    ev.kind = EventKind::Done;
    return ev;
  }
  if (tag == "protocol") {
    ev.kind = EventKind::Protocol;
    const auto [ver_s, r1] = split_word(rest);
    const auto [tool_s, ver_str] = split_word(r1);
    ev.version = std::atoi(std::string(ver_s).c_str());
    ev.key = std::string(tool_s);
    ev.text = std::string(ver_str);
    return ev;
  }
  if (tag == "stage") {
    ev.kind = EventKind::Stage;
    const auto [id, title] = split_word(rest);
    ev.key = std::string(id);
    ev.text = std::string(title);
    return ev;
  }
  if (tag == "progress") {
    ev.kind = EventKind::Progress;
    const auto [num_s, msg] = split_word(rest);
    ev.progress = std::atof(std::string(num_s).c_str());
    ev.text = std::string(msg);
    return ev;
  }
  if (tag == "tool") {
    ev.kind = EventKind::Tool;
    const auto [name, r1] = split_word(rest);
    const auto [action, r2] = split_word(r1);
    ev.key = std::string(name);
    ev.subkey = std::string(action);
    ev.text = std::string(r2);
    return ev;
  }
  if (tag == "check") {
    ev.kind = EventKind::Check;
    const auto [status, msg] = split_word(rest);
    ev.key = std::string(status);
    ev.text = std::string(msg);
    return ev;
  }
  if (tag == "extracted") {
    ev.kind = EventKind::Extracted;
    const auto [state, msg] = split_word(rest);
    ev.key = std::string(state);
    ev.text = std::string(msg);
    return ev;
  }
  if (tag == "info") {
    ev.kind = EventKind::Info;
    ev.text = std::string(rest);
    return ev;
  }
  if (tag == "warn") {
    ev.kind = EventKind::Warn;
    ev.text = std::string(rest);
    return ev;
  }
  if (tag == "skip") {
    ev.kind = EventKind::Skip;
    ev.text = std::string(rest);
    return ev;
  }
  if (tag == "error") {
    ev.kind = EventKind::Error;
    ev.text = std::string(rest);
    return ev;
  }
  return std::nullopt;
}

} // namespace mpt::proto
