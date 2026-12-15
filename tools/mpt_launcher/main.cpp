#include "texture_packs.hpp"
#include "tool_protocol.hpp"

#include "mpt/platform/platform.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifndef MPT_VERSION
#define MPT_VERSION "0.1.0"
#endif
#ifndef MPT_GAMELIB_ID
#define MPT_GAMELIB_ID "dev"
#endif
#ifndef MPT_GAMEBUILD_ID
#define MPT_GAMEBUILD_ID "dev"
#endif

namespace {

constexpr const char* kTargetChoices[] = {"fe", "mp1", "mp2", "mp3", "all"};
constexpr const char* kTargetLabels[] = {
    "Trilogy Launcher (rs5fe_p)",
    "Metroid Prime (rs5mp1_p)",
    "Metroid Prime 2: Echoes (rs5mp2_p)",
    "Metroid Prime 3: Corruption (rs5mp3_p)",
    "All Modules (FE + MP1 + MP2 + MP3)",
};

std::string game_exe_filename() {
#if defined(_WIN32)
  return "Zebes.exe";
#else
  return "Zebes";
#endif
}

std::string game_dll_filename(std::string_view mod) {
#if defined(_WIN32)
  return "mpt_" + std::string(mod) + ".dll";
#elif defined(__APPLE__)
  return "libmpt_" + std::string(mod) + ".dylib";
#else
  return "libmpt_" + std::string(mod) + ".so";
#endif
}

std::filesystem::path find_tool_exe(std::string_view base_name, std::string_view dev_subdir) {
  const auto exe_dir = mpt::platform::get_executable_dir();
#if defined(_WIN32)
  const std::string fname = std::string(base_name) + ".exe";
#else
  const std::string fname = std::string(base_name);
#endif
  const std::filesystem::path candidates[] = {
      exe_dir / fname,
      exe_dir / "tools" / fname,
      exe_dir / ".." / dev_subdir / fname,
  };
  for (const auto& c : candidates) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(c, ec)) {
      return std::filesystem::weakly_canonical(c, ec);
    }
  }
  return {};
}

std::string read_small_text(const std::filesystem::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in.is_open()) return {};
  std::ostringstream ss;
  ss << in.rdbuf();
  std::string s = ss.str();
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
    s.pop_back();
  }
  return s;
}

bool write_small_text(const std::filesystem::path& p, std::string_view s) {
  return mpt::platform::atomic_write_file(
      p,
      std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()),
      nullptr);
}

struct LauncherIni {
  std::string game_source;
  std::string wii_key; // user's Wii common key file, for ISO / WBFS / CISO images
  std::string target = "fe";
};

LauncherIni load_launcher_ini(const std::filesystem::path& p) {
  LauncherIni ini{};
  std::ifstream in(p);
  if (!in.is_open()) return ini;
  std::string line;
  while (std::getline(in, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const auto eq = line.find('=');
    if (eq == std::string::npos) continue;
    const std::string k = line.substr(0, eq);
    const std::string v = line.substr(eq + 1);
    if (k == "game_source") ini.game_source = v;
    else if (k == "wii_key") ini.wii_key = v;
    else if (k == "target") ini.target = v;
  }
  return ini;
}

void save_launcher_ini(const std::filesystem::path& p, const LauncherIni& ini) {
  std::ostringstream ss;
  ss << "game_source=" << ini.game_source << "\n"
     << "wii_key=" << ini.wii_key << "\n"
     << "target=" << ini.target << "\n";
  write_small_text(p, ss.str());
}

struct InstallCheckResult {
  bool ready = false;
  std::string reason;
};

InstallCheckResult check_install_state(const std::filesystem::path& data_dir,
                                       std::string_view target_or_mod) {
  std::error_code ec;
  const auto exe_p = data_dir / game_exe_filename();
  if (!std::filesystem::is_regular_file(exe_p, ec)) {
    return {false, "Game executable not built yet (" + game_exe_filename() + " missing)."};
  }
  const std::string build_id = read_small_text(data_dir / (game_exe_filename() + ".id"));
  if (build_id != MPT_GAMEBUILD_ID) {
    return {false, "Game executable was built for another runtime version (" +
                       (build_id.empty() ? std::string("missing id") : build_id) + ")."};
  }

  const std::string mod = (target_or_mod == "all" || target_or_mod.empty())
                              ? std::string("fe")
                              : std::string(target_or_mod);
  const auto dll_p = data_dir / "extracted" / game_dll_filename(mod);
  if (!std::filesystem::is_regular_file(dll_p, ec)) {
    return {false, "Game module not built yet (" + game_dll_filename(mod) + " missing)."};
  }
  const std::string lib_id = read_small_text(data_dir / "extracted" / (game_dll_filename(mod) + ".id"));
  if (lib_id != MPT_GAMELIB_ID) {
    return {false, "Game module ABI/recompiler ID differs (" +
                       (lib_id.empty() ? std::string("missing id") : lib_id) + ")."};
  }

  return {true, "Built for this version and ready to play."};
}

struct BuildUiState {
  std::mutex mtx;
  bool running = false;
  bool show_details = false;
  bool last_ok = true;
  bool check_ok = false;
  double progress = 0.0;
  std::string stage_title = "Idle";
  std::string activity;
  std::string check_message = "Select your Metroid Prime Trilogy disc image (.rvz, .wia, .iso, .wbfs, .ciso).";
  std::string extracted_state = "none";
  std::string error_message;
  std::vector<std::string> log_lines;
  std::string pending_dialog_path;
  bool dialog_path_ready = false;
  std::string pending_pack_archive; // "Install from archive..." result
  std::string pending_key_path;     // Wii key file Browse result
  bool key_path_ready = false;

  void append_log(std::string line) {
    std::lock_guard lk(mtx);
    log_lines.push_back(std::move(line));
    if (log_lines.size() > 2000) {
      log_lines.erase(log_lines.begin(), log_lines.begin() + 500);
    }
  }
};

void SDLCALL on_file_dialog_result(void* userdata, const char* const* filelist, int) {
  auto* state = static_cast<BuildUiState*>(userdata);
  if (!state || !filelist || !filelist[0]) {
    return;
  }
  std::lock_guard lk(state->mtx);
  state->pending_dialog_path = filelist[0];
  state->dialog_path_ready = true;
}

void SDLCALL on_key_dialog_result(void* userdata, const char* const* filelist, int) {
  auto* state = static_cast<BuildUiState*>(userdata);
  if (!state || !filelist || !filelist[0]) {
    return;
  }
  std::lock_guard lk(state->mtx);
  state->pending_key_path = filelist[0];
  state->key_path_ready = true;
}

void SDLCALL on_pack_dialog_result(void* userdata, const char* const* filelist, int) {
  auto* state = static_cast<BuildUiState*>(userdata);
  if (!state || !filelist || !filelist[0]) {
    return;
  }
  std::lock_guard lk(state->mtx);
  state->pending_pack_archive = filelist[0];
}

// RecompLauncher's setup step (`--prepare` with RECOMPLAUNCHER=1): the tools' protocol lines are
// printed as `progress <0-1> <text>` across the whole step, each tool owning a share of it.
struct RecompLauncherProgress {
  bool on = false;
  double base = 0.0;
  double span = 1.0;
  std::string stage;
};
RecompLauncherProgress g_rl;

bool under_recomplauncher() {
  const char* v = std::getenv("RECOMPLAUNCHER");
  return v != nullptr && std::string_view(v) == "1";
}

void rl_print_event(const mpt::proto::ProtocolEvent& ev) {
  const auto progress_line = [](double p, std::string_view text) {
    std::printf("progress %.3f %.*s\n", std::clamp(p, 0.0, 1.0), static_cast<int>(text.size()), text.data());
  };
  switch (ev.kind) {
  case mpt::proto::EventKind::Stage:
    g_rl.stage = ev.text;
    progress_line(g_rl.base, ev.text);
    break;
  case mpt::proto::EventKind::Progress:
    progress_line(g_rl.base + g_rl.span * std::max(ev.progress, 0.0), ev.text.empty() ? g_rl.stage : ev.text);
    break;
  case mpt::proto::EventKind::Info:
  case mpt::proto::EventKind::Warn:
  case mpt::proto::EventKind::Skip:
  case mpt::proto::EventKind::Check:
  case mpt::proto::EventKind::Error:
    if (!ev.text.empty()) {
      std::printf("%s\n", ev.text.c_str());
    }
    break;
  default:
    break;
  }
  std::fflush(stdout);
}

bool run_tool_streaming(const std::vector<std::string>& args,
                        const std::filesystem::path& cwd,
                        BuildUiState* ui_state,
                        std::ofstream* build_log,
                        bool print_console,
                        int* exit_code_out) {
  auto on_out = [&](std::string_view line) {
    if (build_log && build_log->is_open()) {
      (*build_log) << line << '\n';
      build_log->flush();
    }
    const auto parsed = mpt::proto::parse_protocol_line(line);
    if (print_console && g_rl.on) {
      if (parsed) {
        rl_print_event(*parsed);
      } else {
        std::printf("%.*s\n", static_cast<int>(line.size()), line.data());
      }
    } else if (print_console) {
      std::printf("%.*s\n", static_cast<int>(line.size()), line.data());
    }
    if (const auto& ev = parsed) {
      if (ui_state) {
        std::lock_guard lk(ui_state->mtx);
        switch (ev->kind) {
        case mpt::proto::EventKind::Stage:
          ui_state->stage_title = ev->text;
          ui_state->progress = 0.0;
          break;
        case mpt::proto::EventKind::Progress:
          if (ev->progress >= 0.0) ui_state->progress = ev->progress;
          if (!ev->text.empty()) ui_state->activity = ev->text;
          break;
        case mpt::proto::EventKind::Check:
          ui_state->check_ok = (ev->key == "ok");
          ui_state->check_message = ev->text;
          break;
        case mpt::proto::EventKind::Extracted:
          ui_state->extracted_state = ev->key;
          break;
        case mpt::proto::EventKind::Error:
          ui_state->error_message = ev->text;
          break;
        case mpt::proto::EventKind::Info:
        case mpt::proto::EventKind::Warn:
        case mpt::proto::EventKind::Skip:
          ui_state->activity = ev->text;
          break;
        default:
          break;
        }
        ui_state->log_lines.emplace_back(line);
      }
      return;
    }
    if (ui_state) {
      ui_state->append_log(std::string(line));
    }
  };

  auto on_err = [&](std::string_view line) {
    if (build_log && build_log->is_open()) {
      (*build_log) << "[stderr] " << line << '\n';
    }
    if (print_console) {
      std::fprintf(stderr, "%.*s\n", static_cast<int>(line.size()), line.data());
    }
    if (ui_state) {
      ui_state->append_log("[stderr] " + std::string(line));
    }
  };

  const auto pr = mpt::platform::run_process(args, cwd, on_out, on_err);
  if (exit_code_out) {
    *exit_code_out = pr.exit_code;
  }
  return pr.launched;
}

bool execute_prepare_pipeline(const std::filesystem::path& data_dir,
                              const std::filesystem::path& game_source,
                              const std::filesystem::path& wii_key,
                              const std::string& target,
                              bool poc_subset,
                              BuildUiState* ui_state,
                              bool print_console,
                              bool skip_files = false) {
  const auto build_exe = find_tool_exe("zebes-build", "mpt_build");
  const auto shader_exe = find_tool_exe("zebes-shaderprep", "mpt_shaderprep");
  if (build_exe.empty()) {
    if (ui_state) {
      std::lock_guard lk(ui_state->mtx);
      ui_state->error_message = "Missing zebes-build executable beside launcher.";
      ui_state->last_ok = false;
    } else {
      std::fprintf(stderr, "Missing zebes-build executable beside launcher.\n");
    }
    return false;
  }

  std::error_code ec;
  std::filesystem::create_directories(data_dir / "logs", ec);
  std::ofstream blog(data_dir / "logs" / "last-build.log", std::ios::binary | std::ios::trunc);

  // 1. zebes-build files (skipped when rebuilding from the files an earlier run extracted)
  int rc = 0;
  g_rl.base = 0.0;
  g_rl.span = 0.25;
  std::vector<std::string> files_args = {
      build_exe.string(), "files",
      "--data", data_dir.string(),
      "--source", game_source.string(),
      "--target", target,
  };
  if (!wii_key.empty()) {
    files_args.push_back("--wii-key");
    files_args.push_back(wii_key.string());
  }
  if (!skip_files && (!run_tool_streaming(files_args, {}, ui_state, &blog, print_console, &rc) || rc != 0)) {
    if (ui_state) {
      std::lock_guard lk(ui_state->mtx);
      if (ui_state->error_message.empty()) {
        ui_state->error_message = "Preparing game files failed (exit " + std::to_string(rc) + ").";
      }
      ui_state->last_ok = false;
    }
    return false;
  }

  // 2. zebes-build code
  std::vector<std::string> code_args = {
      build_exe.string(), "code",
      "--data", data_dir.string(),
      "--target", target,
  };
  if (poc_subset) {
    code_args.push_back("--poc-subset");
  }
  g_rl.base = 0.25;
  g_rl.span = 0.65;
  if (!run_tool_streaming(code_args, {}, ui_state, &blog, print_console, &rc) || rc != 0) {
    if (ui_state) {
      std::lock_guard lk(ui_state->mtx);
      if (ui_state->error_message.empty()) {
        ui_state->error_message = "Compiling game code failed (exit " + std::to_string(rc) + ").";
      }
      ui_state->last_ok = false;
    }
    return false;
  }

  // 3. zebes-shaderprep (exit 3 or failure warns without failing build, matching TriRod)
  if (!shader_exe.empty()) {
    std::vector<std::string> sp_args = {
        shader_exe.string(),
        "--data", data_dir.string(),
    };
    int sp_rc = 0;
    g_rl.base = 0.9;
    g_rl.span = 0.1;
    run_tool_streaming(sp_args, {}, ui_state, &blog, print_console, &sp_rc);
    if (sp_rc != 0 && sp_rc != 3 && ui_state) {
      ui_state->append_log("Warning: shader preparation exited with code " + std::to_string(sp_rc));
    }
  }

  if (ui_state) {
    std::lock_guard lk(ui_state->mtx);
    ui_state->stage_title = "Complete";
    ui_state->progress = 1.0;
    ui_state->activity = "Ready to Play";
    ui_state->last_ok = true;
    ui_state->error_message.clear();
  }
  return true;
}

int cmd_play(const std::filesystem::path& data_dir, const std::string& game_mod, bool vr = false) {
  const auto st = check_install_state(data_dir, game_mod);
  if (!st.ready) {
    std::fprintf(stderr, "Cannot launch game: %s\n", st.reason.c_str());
    return 20;
  }
  const auto exe_p = data_dir / game_exe_filename();
  std::string err;
  std::vector<std::string> args = {
      exe_p.string(),
      "--data", data_dir.string(),
      "--game", game_mod,
  };
  if (vr) {
    args.push_back("--vr"); // docs/VR.md: needs an OpenXR runtime (Meta Horizon Link for a Quest)
  }
  if (!mpt::platform::launch_detached_process(args, data_dir, &err)) {
    std::fprintf(stderr, "Failed to start %s: %s\n", exe_p.string().c_str(), err.c_str());
    return 21;
  }
  return 0;
}

void apply_visor_launcher_style() {
  ImGuiStyle& s = ImGui::GetStyle();
  s.WindowRounding = 0.0f;
  s.ChildRounding = 3.0f;
  s.FrameRounding = 3.0f;
  s.FrameBorderSize = 1.0f;
  s.WindowPadding = ImVec2(18.0f, 16.0f);
  s.ItemSpacing = ImVec2(10.0f, 8.0f);

  ImVec4* c = s.Colors;
  c[ImGuiCol_WindowBg] = ImVec4(0.03f, 0.06f, 0.09f, 1.00f);
  c[ImGuiCol_ChildBg] = ImVec4(0.05f, 0.09f, 0.13f, 0.90f);
  c[ImGuiCol_Border] = ImVec4(0.16f, 0.62f, 0.78f, 0.65f);
  c[ImGuiCol_Text] = ImVec4(0.88f, 0.96f, 0.99f, 1.00f);
  c[ImGuiCol_TextDisabled] = ImVec4(0.45f, 0.60f, 0.68f, 1.00f);
  c[ImGuiCol_FrameBg] = ImVec4(0.07f, 0.13f, 0.19f, 1.00f);
  c[ImGuiCol_FrameBgHovered] = ImVec4(0.11f, 0.22f, 0.30f, 1.00f);
  c[ImGuiCol_Button] = ImVec4(0.09f, 0.32f, 0.44f, 0.90f);
  c[ImGuiCol_ButtonHovered] = ImVec4(0.16f, 0.56f, 0.74f, 0.95f);
  c[ImGuiCol_ButtonActive] = ImVec4(0.95f, 0.62f, 0.18f, 0.95f);
  c[ImGuiCol_PlotHistogram] = ImVec4(0.20f, 0.84f, 0.96f, 1.00f);
  c[ImGuiCol_Header] = ImVec4(0.13f, 0.44f, 0.60f, 0.85f);
  c[ImGuiCol_HeaderHovered] = ImVec4(0.18f, 0.58f, 0.78f, 0.90f);
}

struct CliOpts {
  bool console = false;
  bool version = false;
  bool prepare = false;
  bool prepare_shaders = false;
  bool play = false;
  bool vr = false; // --play --vr: in a VR headset (docs/VR.md)
  bool smoke_test = false;
  bool poc_subset = false;
  std::filesystem::path data_dir;
  std::filesystem::path game_source;
  std::filesystem::path wii_key;
  std::string target = "fe";
  std::string game_mod = "fe";
  bool install_texture_packs = false;               // all known packs found in --pack-dir / Downloads
  std::vector<std::filesystem::path> pack_archives; // --install-texture-pack <archive>
  std::filesystem::path pack_dir;
};

CliOpts parse_cli(int argc, char** argv) {
  CliOpts o{};
  for (int i = 1; i < argc; ++i) {
    std::string_view a = argv[i];
    if (a == "--console") o.console = true;
    else if (a == "--version") o.version = true;
    else if (a == "--prepare") o.prepare = true;
    else if (a == "--prepare-shaders") o.prepare_shaders = true;
    else if (a == "--play") o.play = true;
    else if (a == "--vr") o.vr = true;
    else if (a == "--smoke-test") o.smoke_test = true;
    else if (a == "--poc-subset") o.poc_subset = true;
    else if (a == "--data" && i + 1 < argc) o.data_dir = argv[++i];
    else if (a.starts_with("--data=")) o.data_dir = a.substr(7);
    else if (a == "--game" && i + 1 < argc) {
      std::string v = argv[++i];
      if (v.find('.') != std::string::npos || v.find('/') != std::string::npos ||
          v.find('\\') != std::string::npos) {
        o.game_source = v;
      } else {
        o.game_mod = v;
      }
    } else if (a.starts_with("--game=")) {
      o.game_source = a.substr(7);
    } else if (a == "--target" && i + 1 < argc) o.target = argv[++i];
    else if (a == "--wii-key" && i + 1 < argc) o.wii_key = argv[++i];
    else if (a.starts_with("--wii-key=")) o.wii_key = a.substr(10);
    else if (a == "--install-texture-packs") o.install_texture_packs = true;
    else if (a == "--install-texture-pack" && i + 1 < argc) o.pack_archives.emplace_back(argv[++i]);
    else if (a == "--pack-dir" && i + 1 < argc) o.pack_dir = argv[++i];
  }
  return o;
}

// Installed and built for this release: the game executable and every module of `target`.
bool install_is_current(const std::filesystem::path& data_dir, const std::string& target) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(data_dir / "zebes-install.json", ec)) {
    return false;
  }
  std::vector<std::string> mods;
  if (target == "all") {
    mods = {"fe", "mp1", "mp2", "mp3"};
  } else {
    mods = {target};
  }
  for (const auto& m : mods) {
    if (!check_install_state(data_dir, m).ready) {
      return false;
    }
  }
  return true;
}

// `--prepare`: the windowless setup step (RecompLauncher's `prepare`, or by hand). Under
// RecompLauncher (RECOMPLAUNCHER=1) it prints `progress <0-1> <text>` lines, finishes at once with
// `progress 1 Already built` when this release's build is in place, and reports a disc image that
// isn't Metroid Prime Trilogy as `wrong-input game <reason>`.
int cmd_prepare(const std::filesystem::path& data_dir, const CliOpts& cli) {
  g_rl.on = under_recomplauncher();
  if (g_rl.on && install_is_current(data_dir, cli.target)) {
    std::printf("progress 1 Already built\n");
    return 0;
  }
  bool skip_files = false;
  if (cli.game_source.empty()) {
    // Rebuilding without the disc (a new release): the files an earlier run extracted are enough.
    std::error_code ec;
    if (!std::filesystem::is_regular_file(data_dir / "extracted" / "rs5fe_p.dol", ec)) {
      std::fprintf(stderr, "--prepare requires --game=<disc image>\n");
      return 2;
    }
    skip_files = true;
  } else if (g_rl.on) {
    const auto build_exe = find_tool_exe("zebes-build", "mpt_build");
    if (!build_exe.empty()) {
      std::vector<std::string> args = {build_exe.string(), "check", "--data", data_dir.string(),
                                       "--source", cli.game_source.string(), "--target", cli.target};
      if (!cli.wii_key.empty()) {
        args.push_back("--wii-key");
        args.push_back(cli.wii_key.string());
      }
      bool ok = false;
      std::string message;
      const auto on_out = [&](std::string_view line) {
        if (const auto ev = mpt::proto::parse_protocol_line(line); ev && ev->kind == mpt::proto::EventKind::Check) {
          ok = ev->key == "ok";
          message = ev->text;
        }
      };
      const auto pr = mpt::platform::run_process(args, {}, on_out, [](std::string_view) {});
      if (pr.launched && !ok) {
        std::printf("wrong-input game %s\n",
                    message.empty() ? "This isn't a Metroid Prime Trilogy (R3ME01) disc image." : message.c_str());
        return 3;
      }
    }
  }
  const bool ok = execute_prepare_pipeline(data_dir, cli.game_source, cli.wii_key, cli.target, cli.poc_subset,
                                           nullptr, true, skip_files);
  if (!ok && g_rl.on) {
    std::printf("The build stopped. The full log is logs/last-build.log in the game's data folder.\n");
  }
  return ok ? 0 : 1;
}

// Folders searched for downloaded pack archives.
std::vector<std::filesystem::path> pack_search_folders(const std::filesystem::path& data_dir,
                                                       const std::filesystem::path& extra) {
  std::vector<std::filesystem::path> f;
  if (!extra.empty()) {
    f.push_back(extra);
  }
  if (const char* dl = SDL_GetUserFolder(SDL_FOLDER_DOWNLOADS)) {
    f.emplace_back(reinterpret_cast<const char8_t*>(dl));
  }
  f.push_back(data_dir);
  f.push_back(data_dir / "texture-pack");
  return f;
}

int cmd_install_texture_packs(const std::filesystem::path& data_dir, const CliOpts& cli) {
  auto log = [](std::string_view l) { std::printf("%.*s\n", static_cast<int>(l.size()), l.data()); };
  bool ok = true;
  for (const auto& a : cli.pack_archives) {
    ok = mpt::launcher::install_pack_archive(data_dir, a, log) && ok;
  }
  if (cli.install_texture_packs) {
    const auto folders = pack_search_folders(data_dir, cli.pack_dir);
    for (const auto& pack : mpt::launcher::known_packs()) {
      const auto parts = mpt::launcher::find_pack_archives(pack, folders);
      if (parts.empty()) {
        std::printf("%s: archive not found (get it from %s)\n", pack.title, pack.parts.front().page_url);
        continue;
      }
      ok = mpt::launcher::install_pack(data_dir, pack, parts, log) && ok;
    }
  }
  return ok ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
  const CliOpts cli = parse_cli(argc, argv);
  if (cli.version) {
    std::printf("Zebes-Launcher %s gamelib=%s gamebuild=%s\n",
                MPT_VERSION, MPT_GAMELIB_ID, MPT_GAMEBUILD_ID);
    return 0;
  }

  const bool pack_cli = cli.install_texture_packs || !cli.pack_archives.empty();
  if (cli.console || cli.prepare || cli.prepare_shaders || cli.smoke_test || pack_cli) {
    mpt::platform::attach_or_open_console();
  }

  const std::filesystem::path data_dir =
      cli.data_dir.empty() ? mpt::platform::get_user_data_dir() : cli.data_dir;

  if (cli.prepare) {
    return cmd_prepare(data_dir, cli);
  }

  if (cli.prepare_shaders) {
    const auto shader_exe = find_tool_exe("zebes-shaderprep", "mpt_shaderprep");
    if (shader_exe.empty()) {
      std::fprintf(stderr, "Missing zebes-shaderprep executable.\n");
      return 1;
    }
    int rc = 1;
    run_tool_streaming({shader_exe.string(), "--data", data_dir.string()},
                       {}, nullptr, nullptr, true, &rc);
    return (rc == 0 || rc == 3) ? 0 : 1;
  }

  if (cli.play) {
    return cmd_play(data_dir, cli.game_mod, cli.vr);
  }

  if (pack_cli) {
    return cmd_install_texture_packs(data_dir, cli);
  }

  // GUI / Smoke-test mode (SDL3 2D Renderer + ImGui — NO Vulkan)
  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
    std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
    return 1;
  }

  SDL_WindowFlags win_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
  if (cli.smoke_test) {
    win_flags |= SDL_WINDOW_HIDDEN;
  }

  SDL_Window* window = SDL_CreateWindow(
      "Zebes — Launcher & Setup", 860, 660, win_flags);
  SDL_Renderer* renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
  if (!window || !renderer) {
    std::fprintf(stderr, "SDL window/renderer creation failed: %s\n", SDL_GetError());
    if (window) SDL_DestroyWindow(window);
    SDL_Quit();
    return 1;
  }

  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
  io.IniFilename = nullptr;
  apply_visor_launcher_style();

  ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
  ImGui_ImplSDLRenderer3_Init(renderer);

  const auto ini_path = mpt::platform::renamed_data_file(data_dir, "zebes-launcher.ini", "mpt-launcher.ini");
  LauncherIni ini = load_launcher_ini(ini_path);
  char source_buf[1024]{};
  std::snprintf(source_buf, sizeof(source_buf), "%s", ini.game_source.c_str());
  char key_buf[1024]{};
  std::snprintf(key_buf, sizeof(key_buf), "%s", ini.wii_key.c_str());

  int target_idx = 0;
  for (int i = 0; i < 5; ++i) {
    if (ini.target == kTargetChoices[i]) {
      target_idx = i;
      break;
    }
  }

  BuildUiState ui_state;
  std::thread worker;
  auto join_worker_if_finished = [&]() {
    bool is_running = false;
    {
      std::lock_guard lk(ui_state.mtx);
      is_running = ui_state.running;
    }
    if (!is_running && worker.joinable()) {
      worker.join();
    }
  };

  auto trigger_check = [&](const std::string& src_path, const std::string& tgt) {
    const std::string key_path = ini.wii_key;
    join_worker_if_finished();
    const auto build_exe = find_tool_exe("zebes-build", "mpt_build");
    if (build_exe.empty() || src_path.empty()) return;
    {
      std::lock_guard lk(ui_state.mtx);
      if (ui_state.running) return;
      ui_state.running = true;
      ui_state.stage_title = "Checking game image";
      ui_state.progress = 0.0;
      ui_state.error_message.clear();
    }
    worker = std::thread([&, build_exe, src_path, tgt, key_path]() {
      int rc = 1;
      std::vector<std::string> args = {build_exe.string(), "check", "--data", data_dir.string(),
                                       "--source", src_path, "--target", tgt};
      if (!key_path.empty()) {
        args.push_back("--wii-key");
        args.push_back(key_path);
      }
      run_tool_streaming(args, {}, &ui_state, nullptr, false, &rc);
      std::lock_guard lk(ui_state.mtx);
      ui_state.running = false;
      ui_state.stage_title = "Idle";
      ui_state.progress = 0.0;
    });
  };

  if (!cli.smoke_test && !ini.game_source.empty()) {
    trigger_check(ini.game_source, ini.target);
  }

  bool running = true;
  int frames = 0;
  while (running) {
    SDL_Event ev{};
    while (SDL_PollEvent(&ev)) {
      ImGui_ImplSDL3_ProcessEvent(&ev);
      if (ev.type == SDL_EVENT_QUIT) {
        running = false;
      }
    }
    if (!running) break;

    join_worker_if_finished();

    // Start a background job (pack installs) with the shared progress/log display.
    auto start_job = [&](std::string title, std::function<void()> job) {
      join_worker_if_finished();
      {
        std::lock_guard lk(ui_state.mtx);
        ui_state.running = true;
        ui_state.stage_title = std::move(title);
        ui_state.activity.clear();
        ui_state.progress = 0.0;
        ui_state.log_lines.clear();
        ui_state.error_message.clear();
      }
      worker = std::thread([&, job = std::move(job)]() {
        job();
        std::lock_guard lk(ui_state.mtx);
        ui_state.running = false;
        ui_state.progress = 1.0;
      });
    };
    auto pack_log = [&](std::string_view l) {
      std::lock_guard lk(ui_state.mtx);
      ui_state.activity = std::string(l);
      ui_state.log_lines.emplace_back(l);
    };
    {
      std::string archive;
      {
        std::lock_guard lk(ui_state.mtx);
        archive.swap(ui_state.pending_pack_archive);
      }
      if (!archive.empty()) {
        start_job("Installing texture pack", [&, archive]() {
          if (!mpt::launcher::install_pack_archive(data_dir, std::filesystem::path(reinterpret_cast<const char8_t*>(archive.c_str())), pack_log)) {
            std::lock_guard lk(ui_state.mtx);
            ui_state.error_message = "Texture pack install failed (see details).";
          }
        });
      }
    }

    // Handle Browse dialog result
    {
      std::string picked;
      {
        std::lock_guard lk(ui_state.mtx);
        if (ui_state.dialog_path_ready) {
          picked = ui_state.pending_dialog_path;
          ui_state.dialog_path_ready = false;
        }
      }
      if (!picked.empty()) {
        std::snprintf(source_buf, sizeof(source_buf), "%s", picked.c_str());
        ini.game_source = picked;
        ini.target = kTargetChoices[target_idx];
        save_launcher_ini(ini_path, ini);
        trigger_check(ini.game_source, ini.target);
      }
    }

    // Handle the key file Browse result
    {
      std::string picked_key;
      {
        std::lock_guard lk(ui_state.mtx);
        if (ui_state.key_path_ready) {
          picked_key = ui_state.pending_key_path;
          ui_state.key_path_ready = false;
        }
      }
      if (!picked_key.empty()) {
        std::snprintf(key_buf, sizeof(key_buf), "%s", picked_key.c_str());
        ini.wii_key = picked_key;
        save_launcher_ini(ini_path, ini);
        if (!ini.game_source.empty()) {
          trigger_check(ini.game_source, ini.target);
        }
      }
    }

    ImGui_ImplSDLRenderer3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->Pos);
    ImGui::SetNextWindowSize(vp->Size);
    ImGui::Begin("MPT_Launcher_Root", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);

    ImGui::TextColored(ImVec4(0.24f, 0.88f, 0.98f, 1.0f),
                       "ZEBES — METROID PRIME TRILOGY NATIVE PC RECOMPILER & LAUNCHER");
    ImGui::TextDisabled("Version %s | Runtime ID %s | GameLib ID %s",
                        MPT_VERSION, MPT_GAMEBUILD_ID, MPT_GAMELIB_ID);
    ImGui::Separator();

    bool busy = false;
    bool check_ok = false;
    bool show_details = false;
    double progress = 0.0;
    std::string stage, activity, check_msg, err_msg;
    std::vector<std::string> logs_copy;
    {
      std::lock_guard lk(ui_state.mtx);
      busy = ui_state.running;
      check_ok = ui_state.check_ok;
      show_details = ui_state.show_details;
      progress = ui_state.progress;
      stage = ui_state.stage_title;
      activity = ui_state.activity;
      check_msg = ui_state.check_message;
      err_msg = ui_state.error_message;
      if (show_details) logs_copy = ui_state.log_lines;
    }

    ImGui::BeginDisabled(busy);
    ImGui::Text("1. Disc Image (.rvz / .wia / .iso / .wbfs / .ciso):");
    ImGui::SetNextItemWidth(-140.0f);
    if (ImGui::InputText("##source", source_buf, sizeof(source_buf),
                         ImGuiInputTextFlags_EnterReturnsTrue)) {
      ini.game_source = source_buf;
      save_launcher_ini(ini_path, ini);
      trigger_check(ini.game_source, kTargetChoices[target_idx]);
    }
    ImGui::SameLine();
    if (ImGui::Button("Browse...", ImVec2(120.0f, 0.0f))) {
      static const SDL_DialogFileFilter filters[] = {
          {"Wii Disc Image", "rvz;wia;iso;wbfs;ciso"},
          {"All Files", "*"},
      };
      SDL_ShowOpenFileDialog(on_file_dialog_result, &ui_state, window, filters, 2, nullptr, false);
    }

    ImGui::Text("   Wii common key file (only for .iso / .wbfs / .ciso; e.g. BootMii keys.bin):");
    ImGui::SetNextItemWidth(-140.0f);
    if (ImGui::InputText("##wiikey", key_buf, sizeof(key_buf), ImGuiInputTextFlags_EnterReturnsTrue)) {
      ini.wii_key = key_buf;
      save_launcher_ini(ini_path, ini);
      if (!ini.game_source.empty()) {
        trigger_check(ini.game_source, kTargetChoices[target_idx]);
      }
    }
    ImGui::SameLine();
    if (ImGui::Button("Browse Key...", ImVec2(120.0f, 0.0f))) {
      static const SDL_DialogFileFilter key_filters[] = {
          {"Wii Key File", "bin;txt"},
          {"All Files", "*"},
      };
      SDL_ShowOpenFileDialog(on_key_dialog_result, &ui_state, window, key_filters, 2, nullptr, false);
    }

    ImGui::Text("2. Recompile Target:");
    ImGui::SetNextItemWidth(340.0f);
    if (ImGui::Combo("##target", &target_idx, kTargetLabels, 5)) {
      ini.target = kTargetChoices[target_idx];
      save_launcher_ini(ini_path, ini);
      if (!ini.game_source.empty()) {
        trigger_check(ini.game_source, ini.target);
      }
    }
    ImGui::EndDisabled();

    ImGui::TextColored(check_ok ? ImVec4(0.32f, 0.90f, 0.56f, 1.0f)
                                : ImVec4(0.95f, 0.72f, 0.28f, 1.0f),
                       "Source: %s", check_msg.c_str());

    const auto install_st = check_install_state(data_dir, kTargetChoices[target_idx]);
    ImGui::TextColored(install_st.ready ? ImVec4(0.32f, 0.90f, 0.56f, 1.0f)
                                        : ImVec4(0.90f, 0.80f, 0.45f, 1.0f),
                       "Build Status: %s", install_st.reason.c_str());

    ImGui::Spacing();
    ImGui::BeginDisabled(busy || !install_st.ready);
    if (ImGui::Button("Play", ImVec2(150.0f, 38.0f))) {
      const std::string play_mod =
          (std::strcmp(kTargetChoices[target_idx], "all") == 0) ? "fe" : kTargetChoices[target_idx];
      cmd_play(data_dir, play_mod);
    }
    ImGui::SameLine();
    if (ImGui::Button("Play in VR", ImVec2(150.0f, 38.0f))) {
      const std::string play_mod =
          (std::strcmp(kTargetChoices[target_idx], "all") == 0) ? "fe" : kTargetChoices[target_idx];
      cmd_play(data_dir, play_mod, true);
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("Play in a VR headset (Quest through Meta Horizon Link, or SteamVR).\n"
                        "Connect the headset and start Link first. See docs/VR.md.");
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(busy || !check_ok);
    if (ImGui::Button("Build Game", ImVec2(160.0f, 38.0f))) {
      join_worker_if_finished();
      ini.game_source = source_buf;
      ini.target = kTargetChoices[target_idx];
      save_launcher_ini(ini_path, ini);
      {
        std::lock_guard lk(ui_state.mtx);
        ui_state.running = true;
        ui_state.log_lines.clear();
        ui_state.error_message.clear();
      }
      worker = std::thread([&, src = ini.game_source, key = ini.wii_key, tgt = ini.target]() {
        execute_prepare_pipeline(data_dir, src, key, tgt, false, &ui_state, false);
        std::lock_guard lk(ui_state.mtx);
        ui_state.running = false;
      });
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Prepare Shaders", ImVec2(160.0f, 38.0f))) {
      join_worker_if_finished();
      const auto shader_exe = find_tool_exe("zebes-shaderprep", "mpt_shaderprep");
      if (!shader_exe.empty()) {
        std::lock_guard lk(ui_state.mtx);
        ui_state.running = true;
        ui_state.log_lines.clear();
        ui_state.error_message.clear();
        worker = std::thread([&, shader_exe]() {
          int rc = 1;
          run_tool_streaming({shader_exe.string(), "--data", data_dir.string()},
                             {}, &ui_state, nullptr, false, &rc);
          std::lock_guard lk2(ui_state.mtx);
          ui_state.running = false;
        });
      }
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (ImGui::Checkbox("Show details", &show_details)) {
      std::lock_guard lk(ui_state.mtx);
      ui_state.show_details = show_details;
    }

    // HD texture packs: "Get" opens the pack's download page in the browser; once the archive is in
    // Downloads (or the game folder) "Install" extracts it into <game folder>/texture-pack.
    ImGui::Spacing();
    ImGui::Text("3. HD Texture Packs (optional, loaded from the game folder's texture-pack):");
    if (ImGui::BeginTable("packs", 3, ImGuiTableFlags_SizingStretchProp)) {
      // Folder checks every second, not every frame.
      struct PackStatus {
        bool installed = false;
        std::vector<std::filesystem::path> archives;
      };
      static std::vector<PackStatus> status;
      static int status_frame = -1000;
      const auto& packs = mpt::launcher::known_packs();
      if (frames - status_frame >= 60 || status.size() != packs.size()) {
        status_frame = frames;
        status.assign(packs.size(), {});
        const auto folders = pack_search_folders(data_dir, {});
        for (std::size_t k = 0; k < packs.size(); ++k) {
          status[k].installed = mpt::launcher::pack_installed(data_dir, packs[k]);
          if (!status[k].installed) status[k].archives = mpt::launcher::find_pack_archives(packs[k], folders);
        }
      }
      int row = 0;
      for (const auto& pack : packs) {
        const bool installed = status[static_cast<std::size_t>(row)].installed;
        const auto archives = status[static_cast<std::size_t>(row)].archives;
        ImGui::PushID(row++);
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(pack.title);
        ImGui::TableNextColumn();
        if (installed) {
          ImGui::TextColored(ImVec4(0.32f, 0.90f, 0.56f, 1.0f), "Installed");
        } else if (!archives.empty()) {
          ImGui::TextColored(ImVec4(0.90f, 0.80f, 0.45f, 1.0f), "Downloaded, ready to install");
        } else {
          std::uint64_t bytes = 0;
          for (const auto& part : pack.parts) bytes += part.size;
          ImGui::TextDisabled("Not downloaded (%.1f GB%s)", static_cast<double>(bytes) / 1e9,
                              pack.parts.size() > 1u ? ", all parts" : "");
        }
        ImGui::TableNextColumn();
        ImGui::BeginDisabled(busy);
        if (ImGui::SmallButton("Get")) {
          for (const auto& part : pack.parts) {
            SDL_OpenURL(part.page_url);
          }
        }
        ImGui::SameLine();
        ImGui::BeginDisabled(archives.empty());
        if (ImGui::SmallButton(installed ? "Installed" : "Install")) {
          start_job(std::string("Installing ") + pack.title, [&, &pack = pack, archives]() {
            if (!mpt::launcher::install_pack(data_dir, pack, archives, pack_log)) {
              std::lock_guard lk(ui_state.mtx);
              ui_state.error_message = "Texture pack install failed (see details).";
            }
          });
        }
        ImGui::EndDisabled();
        ImGui::EndDisabled();
        ImGui::PopID();
      }
      ImGui::EndTable();
    }
    ImGui::BeginDisabled(busy);
    if (ImGui::Button("Install pack from archive...")) {
      static const SDL_DialogFileFilter pack_filters[] = {
          {"Texture pack archive", "zip;7z;001"},
          {"All Files", "*"},
      };
      SDL_ShowOpenFileDialog(on_pack_dialog_result, &ui_state, window, pack_filters, 2, nullptr, false);
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("Packs: Venomalia's HD pack (CC0), forums.dolphin-emu.org");

    ImGui::Spacing();
    ImGui::Text("Stage: %s   %s", stage.c_str(), activity.c_str());
    ImGui::ProgressBar(static_cast<float>(progress), ImVec2(-1.0f, 0.0f));

    if (!err_msg.empty()) {
      ImGui::TextColored(ImVec4(0.98f, 0.36f, 0.36f, 1.0f), "Error: %s", err_msg.c_str());
    }

    if (show_details) {
      ImGui::BeginChild("DetailsLog", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
      for (const auto& l : logs_copy) {
        ImGui::TextUnformatted(l.c_str());
      }
      if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) {
        ImGui::SetScrollHereY(1.0f);
      }
      ImGui::EndChild();
    }

    ImGui::End();

    ImGui::Render();
    SDL_SetRenderDrawColor(renderer, 8, 15, 22, 255);
    SDL_RenderClear(renderer);
    ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
    SDL_RenderPresent(renderer);

    ++frames;
    if (cli.smoke_test && frames >= 4) {
      running = false;
    }
  }

  if (worker.joinable()) {
    worker.join();
  }

  ImGui_ImplSDLRenderer3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  SDL_DestroyRenderer(renderer);
  SDL_DestroyWindow(window);
  SDL_Quit();

  if (cli.smoke_test) {
    std::printf("Zebes-Launcher smoke test OK (frames=%d, data_dir=%s)\n",
                frames, data_dir.string().c_str());
  }
  return 0;
}
