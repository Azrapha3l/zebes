#include "gamelib_loader.hpp"

#include "mpt/audio/audio_output.hpp"
#include "mpt/audio/wav_writer.hpp"
#include "mpt/config/config.hpp"
#include "mpt/diagnostics/frame_timer.hpp"
#include "mpt/diagnostics/log.hpp"
#include "mpt/disc/dol_image.hpp"
#include "mpt/disc/static_module.hpp"
#include "mpt/disc/extracted_disc.hpp"
#include "mpt/disc/disc_image.hpp"
#include "mpt/gx/gx_async.hpp"
#include "mpt/gx/gx_fifo.hpp"
#include "mpt/gx/gx_soft_raster.hpp"
#include "mpt/gfx/vulkan/gx_vk_renderer.hpp"
#include "mpt/gfx/vulkan/vk_context.hpp"
#include "mpt/input/input_manager.hpp"
#include "mpt/input/key_bindings.hpp"
#include "mpt/memory/endian.hpp"
#include "mpt/memory/guest_memory.hpp"
#include "mpt/platform/platform.hpp"
#include "mpt/runtime/guest_clock.hpp"
#include "mpt/runtime/guest_threads.hpp"
#include "mpt/runtime/rso_modules.hpp"
#include "mpt/runtime/dispatch.hpp"
#include "mpt/runtime/os_hle.hpp"
#include "mpt/runtime/ppc_context.hpp"
#include "mpt/runtime/sdk_hle.hpp"
#include "mpt/runtime/wii_mmio.hpp"
#include "mpt/runtime/prime_controls.hpp"
#include "mpt/runtime/wpad_hle.hpp"
#include "mpt/achievements/achievements.hpp"
#include "mpt/ui/config_menu.hpp"
#include "mpt/gx/gx_texture.hpp"
#include "mpt/texpack/button_prompts.hpp"
#include "mpt/texpack/texture_pack.hpp"
#include "mpt/vr/vr_session.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <filesystem>
#include <fstream>
#include <functional>
#include <cmath>
#include <iterator>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#ifndef MPT_GAMELIB_ID
#define MPT_GAMELIB_ID "dev"
#endif
#ifndef MPT_GAMEBUILD_ID
#define MPT_GAMEBUILD_ID "dev"
#endif
#ifndef MPT_VERSION
#define MPT_VERSION "0.1.0"
#endif

namespace {

struct CliOptions {
  bool console = false;
  bool verbose = false;
  bool vk_validation = false;
  int internal_resolution = 0; // --internal-resolution N (this run only; 0 = config)
  int aspect_ratio = -1;       // --aspect N: 0 16:9, 1 4:3, 2 stretch (this run only)
  int texture_packs = -1;      // --texture-packs 0|1: HD texture packs off/on (this run only)
  bool cpu_transform = false;  // --cpu-transform: GX vertex transform on the CPU (comparisons)
  bool mute = false;           // --mute: no sound output (--dump-audio still records)
  bool vr = false;             // --vr: play in a VR headset through OpenXR (docs/VR.md)
  bool vr_preview = false;     // --vr-preview: draw both eyes with a made-up head motion (no headset);
                               // --screenshot saves them side by side
  bool smooth_motion = false;  // --smooth-motion: Smooth Motion on whatever the config says
  bool smooth_capture = false; // --smooth-capture: screenshots of in-between frames only
  std::uint64_t wpad_pulse_until = 0; // --wpad-pulse-until <guest frame>: stop --wpad-pulse there
  int dual_stick = -1;         // --dual-stick 0|1: dual-stick controls off/on (this run only)
  bool achievements_preview = false; // --achievements-preview: open the Achievements page, show a popup
  std::uint64_t hidden_run = 0; // --hidden-run <n>: normal interactive loop in a hidden window, exits after n frames
  std::uint64_t trilogy_menu_at = 0; // --trilogy-menu-at <n>: as if F1 > Trilogy Menu were chosen at host frame n
  int button_prompts = -1;     // --button-prompts N: 0 auto, 1 Xbox, 2 PlayStation, 3 Nintendo, 4 Wii (this run only)
  std::uint64_t rescale_at = 0; // --rescale-at F:N: internal resolution N from guest frame F (testing)
  int rescale_to = 0;
  bool smoke_test = false;
  bool boot_test = false;
  bool trace_calls = false;
  bool trace_mp3_cockpit = false; // --trace-mp3-cockpit: selected Trilogy MP3 cockpit objects
  bool halt_on_unmapped = false;
  bool version = false;
  bool no_guest = false;    // --no-guest: windowed shell without running the game
  bool smoke_guest = false; // --smoke-guest: run the guest during --smoke-test
  bool realtime = false;      // --realtime: host-clock pacing in --boot-test
  bool deterministic = false; // --deterministic: call-count pacing in the windowed runtime
  int report_at = 0;          // --report-at N: save a problem report (as F12 does) at host frame N
  int report_every = 0;       // --report-every N: and every N host frames after that
  bool gx_sync = false;       // --gx-sync: process GX commands on the guest thread in windowed runs
  int gx_max_lag = 2;         // --gx-max-lag N: GX worker at most N video frames behind the guest
  std::filesystem::path profile_path; // --profile <file>: sample the guest thread's native stack (~1 kHz)
  int smoke_frames = 8;
  std::uint64_t max_calls = 50000;
  std::uint64_t timeout_ms = 15000;
  std::filesystem::path data_dir;
  std::filesystem::path rvz_path;
  std::string game_module = "fe";
  std::vector<std::pair<std::uint32_t, std::uint32_t>> dump_ranges; // --dump-mem addr:len
  std::filesystem::path dump_ram_dir;                                // --dump-ram <dir>
  std::uint32_t profile_lo = 0;                                      // --profile-range lo:hi
  std::uint16_t wpad_hold = 0;                                       // --wpad-hold <hex buttons>
  bool wpad_pulse = false;                                           // --wpad-pulse <hex buttons>
  bool wpad_ir = false;                                              // --wpad-ir <x>,<y> (pointer, [-1, 1], +y = up)
  float wpad_ir_x = 0.0f, wpad_ir_y = 0.0f;
  // --wpad-script "<frame>:<x>,<y>;...": pointer moves at given XFB copies (boot test menu walks).
  struct PointerStep {
    std::uint64_t frame; // XFB copy, A press number ("p<N>:x,y") or texture content hash ("t<hex>:x,y")
    float x, y;
    bool by_press = false;
    bool by_texture = false; // fires on the first frame that uses a texture with that hash
    bool stick = false;      // ",s" suffix: sets the Nunchuk stick instead of the pointer (windowed runs)
    bool look = false;       // ",l" suffix: sets the dual-stick camera stick (Metroid Prime)
    bool has_buttons = false; // ",b<hex>" suffix: holds these Wii Remote buttons until the next ",b" step
    std::uint16_t buttons = 0;
    bool has_pad = false;     // ",g<hex>" suffix: holds these controller buttons (pad_mask) until the next ",g" step
    std::uint32_t pad = 0;
  };
  std::vector<PointerStep> wpad_script;
  std::vector<std::uint32_t> dump_batches; // --dump-batches n1,n2,..: also write each dumped frame cut after n batches
  std::uint32_t profile_hi = 0;
  std::filesystem::path dump_frames_dir; // --dump-frames <dir>: software-rasterized PPMs of XFB copies
  std::filesystem::path dump_textures_dir; // --dump-textures <dir>: each new texture as a Dolphin-named PNG
  std::filesystem::path dump_audio;      // --dump-audio <file.wav>: record the AI DMA output
  std::uint32_t watch_u32 = 0;           // --watch-u32 <hex addr>: report every change at call boundaries
  std::filesystem::path screenshot;      // --screenshot <file.ppm>: GPU frame at the end of a smoke test
  std::uint64_t screenshot_from = 0;     // --screenshot-from N: --screenshot-every starts at guest frame N
  int screenshot_every = 0;              // --screenshot-every N: --screenshot names a directory, one shot per N host frames
  std::uint64_t dump_every = 60;         // --dump-every <n>: dump every n-th XFB copy
  std::uint64_t max_frames = 0;          // --max-frames <n>: end --boot-test after n XFB copies
  std::filesystem::path exec_handoff;    // --exec-handoff <file>: boot as the DOL an OSExec asked for
  bool follow_exec = false;              // --follow-exec: --boot-test reboots into an OSExec'd DOL
};

CliOptions parse_cli(int argc, char** argv) {
  CliOptions opts{};
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--console") == 0) {
      opts.console = true;
    } else if (std::strcmp(argv[i], "--verbose") == 0) {
      opts.verbose = true;
    } else if (std::strcmp(argv[i], "--vk-validation") == 0) {
      opts.vk_validation = true;
    } else if (std::strcmp(argv[i], "--internal-resolution") == 0 && i + 1 < argc) {
      opts.internal_resolution = std::clamp(std::atoi(argv[++i]), 1, 8);
    } else if (std::strcmp(argv[i], "--rescale-at") == 0 && i + 1 < argc) {
      char* e = nullptr;
      opts.rescale_at = std::strtoull(argv[++i], &e, 10);
      opts.rescale_to = (e != nullptr && *e == ':') ? std::clamp(std::atoi(e + 1), 1, 8) : 0;
    } else if (std::strcmp(argv[i], "--texture-packs") == 0 && i + 1 < argc) {
      opts.texture_packs = std::atoi(argv[++i]) != 0 ? 1 : 0;
    } else if (std::strcmp(argv[i], "--cpu-transform") == 0) {
      opts.cpu_transform = true;
    } else if (std::strcmp(argv[i], "--mute") == 0) {
      opts.mute = true;
    } else if (std::strcmp(argv[i], "--vr") == 0) {
      opts.vr = true;
    } else if (std::strcmp(argv[i], "--vr-preview") == 0) {
      opts.vr_preview = true;
    } else if (std::strcmp(argv[i], "--smooth-motion") == 0) {
      opts.smooth_motion = true;
    } else if (std::strcmp(argv[i], "--smooth-capture") == 0) {
      opts.smooth_motion = true;
      opts.smooth_capture = true;
    } else if (std::strcmp(argv[i], "--wpad-pulse-until") == 0 && i + 1 < argc) {
      opts.wpad_pulse_until = std::strtoull(argv[++i], nullptr, 10);
    } else if (std::strcmp(argv[i], "--hidden-run") == 0 && i + 1 < argc) {
      opts.hidden_run = std::strtoull(argv[++i], nullptr, 10);
    } else if (std::strcmp(argv[i], "--trilogy-menu-at") == 0 && i + 1 < argc) {
      opts.trilogy_menu_at = std::strtoull(argv[++i], nullptr, 10);
    } else if (std::strcmp(argv[i], "--dual-stick") == 0 && i + 1 < argc) {
      opts.dual_stick = std::atoi(argv[++i]) != 0 ? 1 : 0;
    } else if (std::strcmp(argv[i], "--button-prompts") == 0 && i + 1 < argc) {
      opts.button_prompts = std::clamp(std::atoi(argv[++i]), 0, 4);
    } else if (std::strcmp(argv[i], "--aspect") == 0 && i + 1 < argc) {
      opts.aspect_ratio = std::clamp(std::atoi(argv[++i]), 0, 2);
    } else if (std::strcmp(argv[i], "--smoke-test") == 0) {
      opts.smoke_test = true;
    } else if (std::strcmp(argv[i], "--boot-test") == 0) {
      opts.boot_test = true;
    } else if (std::strcmp(argv[i], "--trace-calls") == 0) {
      opts.trace_calls = true;
    } else if (std::strcmp(argv[i], "--trace-mp3-cockpit") == 0) {
      opts.trace_mp3_cockpit = true;
    } else if (std::strcmp(argv[i], "--dump-mem") == 0 && i + 1 < argc) {
      const char* spec = argv[++i];
      char* end = nullptr;
      const auto addr = static_cast<std::uint32_t>(std::strtoul(spec, &end, 16));
      const auto len = (end && *end == ':') ? static_cast<std::uint32_t>(std::strtoul(end + 1, nullptr, 16)) : 0x40u;
      opts.dump_ranges.emplace_back(addr, len);
    } else if (std::strcmp(argv[i], "--wpad-pulse") == 0 && i + 1 < argc) {
      opts.wpad_hold = static_cast<std::uint16_t>(std::strtoul(argv[++i], nullptr, 16));
      opts.wpad_pulse = true;
    } else if (std::strcmp(argv[i], "--wpad-ir") == 0 && i + 1 < argc) {
      char* end = nullptr;
      opts.wpad_ir_x = std::strtof(argv[++i], &end);
      opts.wpad_ir_y = (end && *end == ',') ? std::strtof(end + 1, nullptr) : 0.0f;
      opts.wpad_ir = true;
    } else if (std::strcmp(argv[i], "--wpad-script") == 0 && i + 1 < argc) {
      const char* p = argv[++i];
      while (p != nullptr && *p != '\0') {
        char* e = nullptr;
        CliOptions::PointerStep step{};
        if (*p == 'p') {
          step.by_press = true;
          ++p;
        } else if (*p == 't') {
          step.by_texture = true;
          ++p;
        }
        step.frame = std::strtoull(p, &e, step.by_texture ? 16 : 10);
        if (e == nullptr || *e != ':') {
          break;
        }
        step.x = std::strtof(e + 1, &e);
        step.y = (e != nullptr && *e == ',') ? std::strtof(e + 1, &e) : 0.0f;
        if (e != nullptr && e[0] == ',' && (e[1] == 's' || e[1] == 'l')) {
          (e[1] == 's' ? step.stick : step.look) = true;
          e += 2;
        }
        if (e != nullptr && e[0] == ',' && e[1] == 'b') {
          step.has_buttons = true;
          step.buttons = static_cast<std::uint16_t>(std::strtoul(e + 2, &e, 16));
        }
        if (e != nullptr && e[0] == ',' && e[1] == 'g') {
          step.has_pad = true;
          step.pad = static_cast<std::uint32_t>(std::strtoul(e + 2, &e, 16));
        }
        opts.wpad_script.push_back(step);
        p = (e != nullptr && *e == ';') ? e + 1 : nullptr;
      }
    } else if (std::strcmp(argv[i], "--dump-batches") == 0 && i + 1 < argc) {
      for (const char* p = argv[++i]; p != nullptr && *p != '\0';) {
        char* e = nullptr;
        opts.dump_batches.push_back(static_cast<std::uint32_t>(std::strtoul(p, &e, 10)));
        p = (e != nullptr && *e == ',') ? e + 1 : nullptr;
      }
    } else if (std::strcmp(argv[i], "--wpad-hold") == 0 && i + 1 < argc) {
      opts.wpad_hold = static_cast<std::uint16_t>(std::strtoul(argv[++i], nullptr, 16));
    } else if (std::strcmp(argv[i], "--profile-range") == 0 && i + 1 < argc) {
      char* end = nullptr;
      opts.profile_lo = static_cast<std::uint32_t>(std::strtoul(argv[++i], &end, 16));
      opts.profile_hi = (end && *end == ':') ? static_cast<std::uint32_t>(std::strtoul(end + 1, nullptr, 16)) : 0u;
    } else if (std::strcmp(argv[i], "--watch-u32") == 0 && i + 1 < argc) {
      opts.watch_u32 = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 16));
    } else if (std::strcmp(argv[i], "--gx-max-lag") == 0 && i + 1 < argc) {
      opts.gx_max_lag = std::atoi(argv[++i]);
    } else if (std::strcmp(argv[i], "--achievements-preview") == 0) {
      opts.achievements_preview = true;
    } else if (std::strcmp(argv[i], "--screenshot-from") == 0 && i + 1 < argc) {
      opts.screenshot_from = std::strtoull(argv[++i], nullptr, 10);
    } else if (std::strcmp(argv[i], "--screenshot-every") == 0 && i + 1 < argc) {
      opts.screenshot_every = std::max(4, std::atoi(argv[++i]));
    } else if (std::strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) {
      opts.screenshot = argv[++i];
    } else if (std::strcmp(argv[i], "--dump-audio") == 0 && i + 1 < argc) {
      opts.dump_audio = argv[++i];
    } else if (std::strcmp(argv[i], "--dump-textures") == 0 && i + 1 < argc) {
      opts.dump_textures_dir = argv[++i];
    } else if (std::strcmp(argv[i], "--dump-frames") == 0 && i + 1 < argc) {
      opts.dump_frames_dir = argv[++i];
    } else if (std::strcmp(argv[i], "--max-frames") == 0 && i + 1 < argc) {
      opts.max_frames = std::strtoull(argv[++i], nullptr, 10);
    } else if (std::strcmp(argv[i], "--dump-every") == 0 && i + 1 < argc) {
      opts.dump_every = std::max<std::uint64_t>(1u, std::strtoull(argv[++i], nullptr, 10));
    } else if (std::strcmp(argv[i], "--dump-ram") == 0 && i + 1 < argc) {
      opts.dump_ram_dir = argv[++i];
    } else if (std::strcmp(argv[i], "--halt-on-unmapped") == 0) {
      opts.halt_on_unmapped = true;
    } else if (std::strcmp(argv[i], "--smoke-frames") == 0 && i + 1 < argc) {
      opts.smoke_frames = std::max(2, std::atoi(argv[++i]));
    } else if (std::strcmp(argv[i], "--realtime") == 0) {
      opts.realtime = true;
    } else if (std::strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
      opts.profile_path = argv[++i];
    } else if (std::strcmp(argv[i], "--gx-sync") == 0) {
      opts.gx_sync = true;
    } else if (std::strcmp(argv[i], "--report-every") == 0 && i + 1 < argc) {
      opts.report_every = std::max(8, std::atoi(argv[++i]));
    } else if (std::strcmp(argv[i], "--report-at") == 0 && i + 1 < argc) {
      opts.report_at = std::max(1, std::atoi(argv[++i]));
    } else if (std::strcmp(argv[i], "--deterministic") == 0) {
      opts.deterministic = true;
    } else if (std::strcmp(argv[i], "--no-guest") == 0) {
      opts.no_guest = true;
    } else if (std::strcmp(argv[i], "--smoke-guest") == 0) {
      opts.smoke_guest = true;
    } else if (std::strcmp(argv[i], "--version") == 0) {
      opts.version = true;
    } else if (std::strcmp(argv[i], "--max-calls") == 0 && i + 1 < argc) {
      opts.max_calls = std::strtoull(argv[++i], nullptr, 10);
    } else if (std::strcmp(argv[i], "--timeout-ms") == 0 && i + 1 < argc) {
      opts.timeout_ms = std::strtoull(argv[++i], nullptr, 10);
    } else if (std::strcmp(argv[i], "--data") == 0 && i + 1 < argc) {
      opts.data_dir = argv[++i];
    } else if (std::strcmp(argv[i], "--rvz") == 0 && i + 1 < argc) {
      opts.rvz_path = argv[++i];
    } else if (std::strcmp(argv[i], "--game") == 0 && i + 1 < argc) {
      opts.game_module = argv[++i];
    } else if (std::strcmp(argv[i], "--exec-handoff") == 0 && i + 1 < argc) {
      opts.exec_handoff = argv[++i];
    } else if (std::strcmp(argv[i], "--follow-exec") == 0) {
      opts.follow_exec = true;
    }
  }
  return opts;
}

std::filesystem::path resolve_rvz_path(const CliOptions& cli, const std::filesystem::path& data_dir) {
  if (!cli.rvz_path.empty()) {
    return cli.rvz_path;
  }
  const std::filesystem::path manifest =
      mpt::platform::renamed_data_file(data_dir, "zebes-install.json", "mpt-install.json");
  std::ifstream mf(manifest);
  if (mf.is_open()) {
    std::string text((std::istreambuf_iterator<char>(mf)), std::istreambuf_iterator<char>());
    const auto key_pos = text.find("\"source_image\"");
    if (key_pos != std::string::npos) {
      const auto colon = text.find(':', key_pos + 14);
      const auto q1 = (colon != std::string::npos) ? text.find('"', colon + 1) : std::string::npos;
      const auto q2 = (q1 != std::string::npos) ? text.find('"', q1 + 1) : std::string::npos;
      if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1 + 1) {
        return std::filesystem::path(text.substr(q1 + 1, q2 - q1 - 1));
      }
    }
  }
  return {};
}

std::string dol_filename_for_module(std::string_view mod) {
  return "rs5" + std::string(mod) + "_p.dol";
}

std::string game_module_filename(std::string_view mod) {
#if defined(_WIN32)
  return "mpt_" + std::string(mod) + ".dll";
#elif defined(__APPLE__)
  return "libmpt_" + std::string(mod) + ".dylib";
#else
  return "libmpt_" + std::string(mod) + ".so";
#endif
}

// The console reboot behind OSExec: the hand-off (save region, arguments) is written next to the game
// data and this executable starts again as the requested game. Every other option carries over.
std::vector<std::string> exec_relaunch_args(int argc, char** argv, const std::string& module,
                                            const std::filesystem::path& handoff) {
  std::vector<std::string> args;
  args.push_back((mpt::platform::get_executable_dir() / std::filesystem::path(argv[0]).filename()).string());
  for (int i = 1; i < argc; ++i) {
    if ((std::strcmp(argv[i], "--game") == 0 || std::strcmp(argv[i], "--exec-handoff") == 0) && i + 1 < argc) {
      ++i;
      continue;
    }
    args.emplace_back(argv[i]);
  }
  args.emplace_back("--game");
  args.push_back(module);
  args.emplace_back("--exec-handoff");
  args.push_back(handoff.string());
  return args;
}

// What outlives one boot of a guest: the SDL window. An OSExec (the Trilogy menu starting a game)
// tears the guest, renderer, UI and audio down and boots the requested game in the same window.
struct HostSession {
  SDL_Window* window = nullptr;
  bool sdl_up = false;
  std::vector<std::string> next_args; // set when the session ends in an in-process OSExec reboot
  void close() {
    if (window != nullptr) {
      SDL_DestroyWindow(window);
      window = nullptr;
    }
    if (sdl_up) {
      SDL_Quit();
      sdl_up = false;
    }
  }
};

constexpr int kRebootSession = -0x5EB007;

int run_session(int argc, char** argv, HostSession& host) {
  const CliOptions cli = parse_cli(argc, argv);
  if (cli.version) {
    std::printf("Zebes %s gamelib=%s gamebuild=%s\n",
                MPT_VERSION, MPT_GAMELIB_ID, MPT_GAMEBUILD_ID);
    return 0;
  }

  if (cli.console || cli.smoke_test || cli.boot_test) {
    mpt::platform::attach_or_open_console();
  }

  const std::filesystem::path data_dir =
      cli.data_dir.empty() ? mpt::platform::get_user_data_dir() : cli.data_dir;
  const std::filesystem::path log_path = mpt::platform::renamed_data_file(data_dir, "zebes.log", "mpt.log");
  const std::filesystem::path config_path = mpt::platform::renamed_data_file(data_dir, "zebes.ini", "mpt.ini");
  const std::filesystem::path cache_dir = data_dir / "cache";

  mpt::platform::install_crash_handler(data_dir / "zebes_crash.log");

  mpt::config::AppConfig cfg{};
  mpt::config::load_config(config_path, cfg);
  // Command-line debug switches apply to this run only: the saved settings keep their own values.
  const mpt::config::AppConfig saved_cfg = cfg;

  if (cli.verbose) {
    cfg.verbose_logging = true;
    cfg.log_level = static_cast<int>(mpt::diag::LogLevel::Debug);
  }
  if (cli.vk_validation) {
    cfg.vulkan_validation = true;
  }
  if (cli.internal_resolution > 0) {
    cfg.internal_resolution = cli.internal_resolution;
  }
  if (cli.aspect_ratio >= 0) {
    cfg.aspect_ratio = static_cast<mpt::config::AspectRatio>(cli.aspect_ratio);
  }
  if (cli.button_prompts >= 0) {
    cfg.button_prompt_style = static_cast<mpt::config::ButtonPromptStyle>(cli.button_prompts);
  }
  if (cli.texture_packs >= 0) {
    cfg.texture_packs = cli.texture_packs != 0;
  }
  if (cli.dual_stick >= 0) {
    cfg.dual_stick_controls = cli.dual_stick != 0;
  }

  // One log per run: the menu session and every game it reboots into (in this process, or a
  // --follow-exec child) go in the same file; the run before is kept as zebes.prev.log.
  static bool log_started = false;
  const bool log_append = log_started || !cli.exec_handoff.empty();
  if (!log_append) {
    std::error_code lec;
    if (std::filesystem::exists(log_path, lec)) {
      std::filesystem::remove(data_dir / "zebes.prev.log", lec);
      std::filesystem::rename(log_path, data_dir / "zebes.prev.log", lec);
    }
  }
  log_started = true;
  mpt::diag::init_logging(
      log_path,
      static_cast<mpt::diag::LogLevel>(cfg.log_level),
      cli.console || cli.smoke_test || cli.boot_test,
      log_append);

  MPT_LOG_INFO(mpt::diag::LogCategory::Core,
               "Metroid Prime Trilogy Native Runtime {} (gamebuild={}, gamelib={}) starting...",
               MPT_VERSION, MPT_GAMEBUILD_ID, MPT_GAMELIB_ID);

  // Booted by an OSExec hand-off: the game to run comes from the request.
  std::string game_module = cli.game_module;
  mpt::rt::SdkHleManager::ExecRequest exec_handoff;
  bool have_exec_handoff = false;
  if (!cli.exec_handoff.empty()) {
    std::string herr;
    if (mpt::rt::SdkHleManager::load_exec_request(cli.exec_handoff, exec_handoff, &herr)) {
      const std::string mod = mpt::rt::SdkHleManager::module_for_dol(exec_handoff.dol_name);
      if (!mod.empty()) {
        game_module = mod;
      }
      have_exec_handoff = true;
      MPT_LOG_INFO(mpt::diag::LogCategory::OS, "Rebooting into '{}' (module '{}') from an OSExec hand-off",
                   exec_handoff.dol_name, game_module);
    } else {
      MPT_LOG_ERROR(mpt::diag::LogCategory::OS, "Ignoring the OSExec hand-off: {}", herr);
    }
  }
  const std::filesystem::path exec_handoff_path = data_dir / "cache" / "exec_handoff.bin";

  // Initialize guest memory, MMIO, dispatcher, and attempt to load the recompiled game module DLL.
  mpt::mem::GuestMemory mem;
  mpt::rt::RuntimeDispatcher dispatcher;
  mpt::rt::WiiOsRuntime os_runtime;
  mpt::rt::WiiHardwareMmio mmio;
  mpt::gx::GxFifoProcessor gx_fifo;
  // Windowed runs process GX commands on their own thread (see GxAsyncFeeder); until it is
  // started, writes go straight to gx_fifo on the guest thread.
  mpt::gx::GxAsyncFeeder gx_feeder(gx_fifo);
  mpt::audio::AudioOutput audio;
  mpt::rt::SdkHleManager sdk_hle;
  mpt::rt::PpcContext ppc_ctx;
  mpt::rt::GuestClock guest_clock;

  mmio.attach(mem);
  // The console's NAND (saves, SYSCONF) lives next to the game data and persists across runs.
  mmio.set_nand_root(data_dir / "nand");
  // The games read the TV aspect ratio once at boot (16:9 = anamorphic widescreen).
  const bool boot_widescreen = cfg.aspect_ratio != mpt::config::AspectRatio::Standard;
  mmio.set_widescreen(boot_widescreen);
  mmio.set_wgp_callback([&gx_feeder](std::uint32_t size, std::uint32_t value) {
    gx_feeder.push_write(size, value);
  });
  mpt::audio::WavWriter wav;
  if (!cli.dump_audio.empty() && !wav.open(cli.dump_audio, 32000u)) {
    MPT_LOG_ERROR(mpt::diag::LogCategory::Audio, "--dump-audio: cannot write '{}'", cli.dump_audio.string());
  }
  mmio.set_ai_dma_callback([&mem, &audio, &wav](std::uint32_t addr, std::uint32_t bytes) {
    if (bytes == 0u || (!audio.is_initialized() && !wav.is_open())) {
      return;
    }
    const std::uint8_t* ptr = mem.translate_ram(addr, bytes);
    if (ptr) {
      if (audio.is_initialized()) {
        audio.push_pcm_be16(ptr, bytes);
      }
      wav.write_ai_block(ptr, bytes);
    }
  });
  gx_fifo.set_memory_reader([&mem](std::uint32_t addr, std::uint8_t* dst, std::uint32_t size) {
    const std::uint8_t* ptr = mem.translate_ram(addr, size);
    if (ptr == nullptr) {
      return false;
    }
    std::memcpy(dst, ptr, size);
    return true;
  });
  gx_fifo.set_memory_writer([&mem](std::uint32_t addr, const std::uint8_t* src, std::uint32_t size) {
    std::uint8_t* ptr = mem.translate_ram(addr, size);
    if (ptr == nullptr) {
      return false;
    }
    std::memcpy(ptr, src, size);
    return true;
  });
  // --dump-frames: rasterize every n-th presented frame on the CPU and write it as a PPM.
  std::atomic<std::uint64_t> frames_dumped{0};
  if (!cli.dump_frames_dir.empty()) {
    std::error_code ec;
    std::filesystem::create_directories(cli.dump_frames_dir, ec);
    gx_fifo.set_decode_textures(true);
  }
  if (std::any_of(cli.wpad_script.begin(), cli.wpad_script.end(), [](const auto& st) { return st.by_texture; })) {
    gx_fifo.set_decode_textures(true); // texture triggers need content hashes
  }
  // Writes the CPU reference render of a frame (frame_N.ppm), any --dump-batches cuts and the
  // per-batch summary (frame_N.txt) into `dir`.
  auto write_snapshot = [&cli](const std::filesystem::path& dir, const mpt::gx::GxFrameSnapshot& snap) -> bool {
    char name[64];
    std::snprintf(name, sizeof(name), "frame_%06llu.ppm", static_cast<unsigned long long>(snap.frame_index));
    const auto img = mpt::gx::rasterize_snapshot(snap);
    const bool wrote = mpt::gx::write_ppm((dir / name).string(), img);
    for (const std::uint32_t cut : cli.dump_batches) {
      if (cut >= snap.batches.size()) {
        continue;
      }
      mpt::gx::GxFrameSnapshot part = snap;
      part.batches.resize(cut);
      std::snprintf(name, sizeof(name), "frame_%06llu_b%u.ppm", static_cast<unsigned long long>(snap.frame_index), cut);
      mpt::gx::write_ppm((dir / name).string(), mpt::gx::rasterize_snapshot(part));
    }
    // Batch summary next to the image: primitive, vertex count, texture, z mode, first vertex.
    std::snprintf(name, sizeof(name), "frame_%06llu.txt", static_cast<unsigned long long>(snap.frame_index));
    if (std::FILE* f = std::fopen((dir / name).string().c_str(), "w")) {
      std::fprintf(f, "frame %llu %ux%u batches=%zu vertices=%zu textures=%zu clear=%.3f,%.3f,%.3f\n",
                   static_cast<unsigned long long>(snap.frame_index), snap.width, snap.height,
                   snap.batches.size(), snap.vertices.size(), snap.textures.size(), snap.clear_color[0],
                   snap.clear_color[1], snap.clear_color[2]);
      for (const auto& t : snap.textures) {
        std::fprintf(f, "tex addr=%08X fmt=%u %ux%u hash=%016llX\n", t.address, t.format, t.width, t.height,
                     static_cast<unsigned long long>(t.hash));
      }
      std::fprintf(f, "present_first_batch=%u xfb_rect=%.0f,%.0f,%.0f,%.0f efb_space=%d\n", snap.present_first_batch,
                   snap.xfb_rect[0], snap.xfb_rect[1], snap.xfb_rect[2], snap.xfb_rect[3], snap.efb_space ? 1 : 0);
      for (const auto& c : snap.efb_copies) {
        std::fprintf(f, "copy after_batch=%u dest=%08X rect=%u,%u %ux%u half=%d int=%d clear=%d fmt=%u pixfmt=%u\n", c.batch_end, c.dest,
                     c.left, c.top, c.width, c.height, c.half ? 1 : 0, c.intensity ? 1 : 0, c.clear ? 1 : 0, c.format, c.pixel_format);
      }
      for (const auto& b : snap.batches) {
        std::fprintf(f, "prim=%02X n=%u tex=%d wrap=%u/%u z=%d/%u/%d", b.primitive, b.vertex_count, b.texture,
                     b.wrap_s, b.wrap_t, b.z_enable ? 1 : 0, b.z_func, b.z_update ? 1 : 0);
        if (b.vertex_count != 0u && b.first_vertex < snap.vertices.size()) {
          const auto& v = snap.vertices[b.first_vertex];
          std::fprintf(f, " v0=(%.2f,%.2f,%.2f) rgba=(%.2f,%.2f,%.2f,%.2f) uv=(%.3f,%.3f)", v.pos[0], v.pos[1],
                       v.pos[2], v.color[0], v.color[1], v.color[2], v.color[3], v.uv[0], v.uv[1]);
          // View-space extent of the batch: a model collapsed to a point has a zero extent.
          float ext = 0.0f;
          for (std::uint32_t k = 1; k < b.vertex_count && b.first_vertex + k < snap.vertices.size(); ++k) {
            const auto& w = snap.vertices[b.first_vertex + k];
            for (int c = 0; c < 3; ++c) {
              ext = std::max(ext, w.pos[c] > v.pos[c] ? w.pos[c] - v.pos[c] : v.pos[c] - w.pos[c]);
            }
          }
          std::fprintf(f, " ext=%.3f", ext);
          // Clip-space depth of v0: host depth (z/w) and GX clip z/w (-1..0 is inside).
          float cz = b.mvp[14], cw = b.mvp[15], gz = b.clip_z[3];
          for (int c = 0; c < 3; ++c) {
            cz += b.mvp[static_cast<std::size_t>(c * 4 + 2)] * v.pos[c];
            cw += b.mvp[static_cast<std::size_t>(c * 4 + 3)] * v.pos[c];
            gz += b.clip_z[static_cast<std::size_t>(c)] * v.pos[c];
          }
          if (cw != 0.0f) {
            std::fprintf(f, " d=%.7f gz=%.5f w=%.3f", cz / cw, gz / cw, cw);
          }
          // Screen bounds (EFB pixels) of the batch's vertices in front of the camera.
          float bx0 = 1e9f, by0 = 1e9f, bx1 = -1e9f, by1 = -1e9f;
          for (std::uint32_t k = 0; k < b.vertex_count && b.first_vertex + k < snap.vertices.size(); ++k) {
            const auto& w = snap.vertices[b.first_vertex + k];
            float c4[4];
            for (int r = 0; r < 4; ++r) {
              c4[r] = b.mvp[static_cast<std::size_t>(12 + r)];
              for (int c = 0; c < 3; ++c) {
                c4[r] += b.mvp[static_cast<std::size_t>(c * 4 + r)] * w.pos[c];
              }
            }
            if (c4[3] > 1e-6f) {
              const float sx = (c4[0] / c4[3] * 0.5f + 0.5f) * 640.0f, sy = (c4[1] / c4[3] * 0.5f + 0.5f) * 528.0f;
              bx0 = std::min(bx0, sx); by0 = std::min(by0, sy); bx1 = std::max(bx1, sx); by1 = std::max(by1, sy);
            }
          }
          if (bx1 >= bx0) {
            std::fprintf(f, " bb=%.0f,%.0f,%.0f,%.0f", bx0, by0, bx1, by1);
          }
        }
        std::fprintf(f, " cm=%04X/%03X", b.cmode0 & 0xFFFFu, b.cmode1 & 0x1FFu);
        std::fprintf(f, " sc=%u,%u,%u,%u", b.scissor[0], b.scissor[1], b.scissor[2], b.scissor[3]);
        if (b.tev >= 0 && static_cast<std::size_t>(b.tev) < snap.tev_states.size()) {
          const auto& t = snap.tev_states[static_cast<std::size_t>(b.tev)];
          std::fprintf(f, " tev=%u", t.num_stages);
          for (std::uint32_t s = 0; s < t.num_stages && s < 16u; ++s) {
            std::fprintf(f, " [%06X %06X %03X]", t.color_env[s] & 0xFFFFFFu, t.alpha_env[s] & 0xFFFFFFu,
                         (t.order[s / 2u] >> ((s & 1u) ? 12u : 0u)) & 0xFFFu);
          }
          std::fprintf(f, " maps=%d,%d,%d,%d c0=(%.2f,%.2f,%.2f) c1=(%.2f,%.2f,%.2f) c2=(%.2f,%.2f,%.2f) k=", t.texture[0],
                       t.texture[1], t.texture[2], t.texture[3], t.regs[1][0], t.regs[1][1], t.regs[1][2], t.regs[2][0],
                       t.regs[2][1], t.regs[2][2], t.regs[3][0], t.regs[3][1], t.regs[3][2]);
          for (const auto& k : t.konst) {
            std::fprintf(f, "(%.2f,%.2f,%.2f,%.2f)", k[0], k[1], k[2], k[3]);
          }
          std::fprintf(f, " ksel=%06X,%06X", t.ksel[0] & 0xFFFFFFu, t.ksel[1] & 0xFFFFFFu);
        }
        if (((b.fog[3] >> 21) & 7u) != 0u) {
          std::fprintf(f, " fog=%06X/%06X/%02X/%06X/%06X", b.fog[0] & 0xFFFFFFu, b.fog[1] & 0xFFFFFFu,
                       b.fog[2] & 0xFFu, b.fog[3] & 0xFFFFFFu, b.fog[4] & 0xFFFFFFu);
        }
        std::fprintf(f, " zr=%.0f far=%.0f", b.vp_z_range, b.vp_far_z);
        std::fprintf(f, "\n");
      }
      std::fclose(f);
    }
    return wrote;
  };
  auto dump_frame = [&cli, &frames_dumped, &write_snapshot](const mpt::gx::GxFrameSnapshot& snap) {
    if (cli.dump_frames_dir.empty() || snap.frame_index % cli.dump_every != 0u) {
      return;
    }
    if (write_snapshot(cli.dump_frames_dir, snap)) {
      frames_dumped.fetch_add(1, std::memory_order_relaxed);
    }
  };
  // PE interrupts: raised directly when GX runs on the guest thread, queued for the guest thread
  // when it runs on the feeder's worker.
  gx_fifo.set_pe_finish_callback([&mmio, &gx_feeder]() {
    if (gx_feeder.running()) {
      gx_feeder.queue_pe_finish();
    } else {
      mmio.trigger_pe_finish_irq();
    }
  });
  gx_fifo.set_pe_token_callback([&mmio, &gx_feeder](std::uint16_t tok, bool irq) {
    if (gx_feeder.running()) {
      gx_feeder.queue_pe_token(tok, irq);
    } else {
      mmio.trigger_pe_token_irq(tok, irq);
    }
  });
  const std::function<void()> on_pe_finish = [&mmio]() { mmio.trigger_pe_finish_irq(); };
  const std::function<void(std::uint16_t, bool)> on_pe_token = [&mmio](std::uint16_t tok, bool irq) {
    mmio.trigger_pe_token_irq(tok, irq);
  };
  dispatcher.set_irq_check_callback(
      [&mmio, &guest_clock, &gx_feeder, &on_pe_finish, &on_pe_token](const mpt::rt::RuntimeDispatcher& disp,
                                                                    mpt::rt::PpcContext& ctx,
                                                                    mpt::mem::GuestMemory& m) {
        guest_clock.sync(ctx, mpt::platform::now_ns());
        if (gx_feeder.running()) {
          gx_feeder.flush();
          gx_feeder.drain_events(on_pe_finish, on_pe_token);
        }
        const std::uint32_t bus_hz = m.read_u32(0x800000F8u);
        mmio.advance_audio((static_cast<std::uint64_t>(ctx.tbu) << 32) | ctx.tbl,
                           bus_hz != 0u ? bus_hz / 4u : 60750000u);
        mmio.advance_ipc();
        mmio.dispatch_pending_irqs(disp, ctx, m);
        mpt::rt::GuestThreadSwitcher::deliver_decrementer(disp, ctx, m);
        mpt::rt::SdkHleManager::deliver_deferred_events(disp, ctx, m);
      });
  dispatcher.set_vi_tick_callback([&mmio, &guest_clock, &gx_feeder]() {
    if (guest_clock.vi_due(mpt::platform::now_ns())) {
      gx_feeder.retrace();
      mmio.trigger_vi_retrace_irq();
    }
  });
  const auto start_guest_clock = [&](bool realtime) {
    if (realtime) {
      const std::uint32_t bus_hz = mem.read_u32(0x800000F8u);
      guest_clock.start_realtime(ppc_ctx, mpt::platform::now_ns(), bus_hz != 0u ? bus_hz / 4u : 60750000u);
      mmio.set_ipc_clock(&mpt::platform::now_ns);
    } else {
      guest_clock.set_deterministic(ppc_ctx);
      mmio.set_ipc_clock({});
    }
    MPT_LOG_INFO(mpt::diag::LogCategory::OS, "Guest clock: {}",
                 realtime ? "real time (host clock)" : "deterministic (call count)");
  };

  std::uint32_t mem1_arena_lo = 0x80800000u;
  std::uint32_t loaded_dol_entry = 0;
  const std::filesystem::path dol_path =
      data_dir / "extracted" / dol_filename_for_module(game_module);
  if (std::filesystem::exists(dol_path)) {
    std::ifstream df(dol_path, std::ios::binary | std::ios::ate);
    if (df.is_open()) {
      const auto dsz = static_cast<std::size_t>(df.tellg());
      df.seekg(0);
      std::vector<std::uint8_t> dbytes(dsz);
      df.read(reinterpret_cast<char*>(dbytes.data()), static_cast<std::streamsize>(dsz));
      mpt::disc::DolImage dol;
      std::string derr;
      if (dol.parse(dbytes, &derr) && dol.load_into(mem, dbytes, &derr)) {
        loaded_dol_entry = dol.entry_point();
        const std::uint32_t bss_end = (dol.bss_address() + dol.bss_size() + 31u) & ~31u;
        // The SDK linker places the main stack after .bss; the arena starts above its top.
        const std::uint32_t stack_top = mpt::rt::WiiOsRuntime::find_dol_stack_top(mem, loaded_dol_entry);
        mem1_arena_lo = std::max<std::uint32_t>({bss_end, (stack_top + 31u) & ~31u, 0x80640000u});
        MPT_LOG_INFO(mpt::diag::LogCategory::Disc,
                     "Loaded DOL '{}' into GuestMemory (entry=0x{:08X}, stack_top=0x{:08X}, arena_lo=0x{:08X})",
                     dol_path.filename().string(), loaded_dol_entry, stack_top, mem1_arena_lo);
        // Static module symbol table shipped next to the RSOs (names of SDK functions they import).
        const std::filesystem::path sel_path =
            data_dir / "extracted" / "rso" / game_module / "selfile.sel";
        if (std::filesystem::is_regular_file(sel_path)) {
          std::string sel_err;
          auto symbols = mpt::disc::load_static_module_text_symbols(sel_path, dol, &sel_err);
          MPT_LOG_INFO(mpt::diag::LogCategory::Disc, "Static module symbols: {} from '{}'{}",
                       symbols.size(), sel_path.filename().string(),
                       sel_err.empty() ? std::string() : " (" + sel_err + ")");
          sdk_hle.set_static_symbols(std::move(symbols));
        }
      } else {
        MPT_LOG_ERROR(mpt::diag::LogCategory::Disc,
                      "Failed to load DOL '{}': {}", dol_path.string(), derr);
      }
    }
  }

  os_runtime.init_boot_memory(mem, "R3ME01", mem1_arena_lo);

  // The disc: the game partition extracted next to the executable (`<data>/game`, written by
  // `zebes-build files`). Reading the original image directly is only a fallback for older installs.
  mpt::disc::ExtractedDisc extracted_disc;
  std::unique_ptr<mpt::disc::DiscImage> disc_image;
  std::function<bool(std::uint64_t, std::uint8_t*, std::uint32_t)> disc_read;
  std::vector<std::uint8_t> disc_header;
  std::string disc_source = "none";
  const std::filesystem::path game_root = data_dir / "game";
  if (mpt::disc::ExtractedDisc::is_extracted(game_root)) {
    std::string derr;
    if (extracted_disc.open(game_root, &derr)) {
      disc_read = [&extracted_disc](std::uint64_t offset, std::uint8_t* dst, std::uint32_t size) {
        return extracted_disc.read(offset, dst, size);
      };
      const auto hdr = extracted_disc.disc_header();
      disc_header.assign(hdr.begin(), hdr.end());
      disc_source = "extracted";
      MPT_LOG_INFO(mpt::diag::LogCategory::Disc, "Disc: extracted game files in '{}' ({} files)",
                   game_root.string(), extracted_disc.file_count());
    } else {
      MPT_LOG_ERROR(mpt::diag::LogCategory::Disc, "Extracted disc in '{}' is unusable: {}", game_root.string(), derr);
    }
  }
  if (!disc_read) {
    const std::filesystem::path rvz_path = resolve_rvz_path(cli, data_dir);
    std::string rvz_err;
    if (!rvz_path.empty()) {
      mpt::disc::DiscOpenOptions disc_options;
      disc_options.key_search_dirs = {data_dir};
      disc_image = mpt::disc::open_disc_image(rvz_path, disc_options, &rvz_err);
    }
    if (disc_image && disc_image->partition_count() > 1) {
      const std::size_t game_partition = disc_image->game_partition_index();
      disc_read = [&disc_image, game_partition](std::uint64_t offset, std::uint8_t* dst, std::uint32_t size) {
        std::string err;
        return disc_image->read_partition_data(game_partition, offset, dst, size, &err);
      };
      disc_header.assign(disc_image->disc_header().begin(), disc_image->disc_header().end());
      disc_source = "image";
      MPT_LOG_WARN(mpt::diag::LogCategory::Disc,
                   "Disc: no extracted game files in '{}'; reading '{}' directly (run `zebes-build files` to extract)",
                   game_root.string(), rvz_path.string());
    } else if (!rvz_path.empty()) {
      MPT_LOG_WARN(mpt::diag::LogCategory::Disc, "Failed opening disc image '{}': {}", rvz_path.string(), rvz_err);
    } else {
      MPT_LOG_WARN(mpt::diag::LogCategory::Disc, "Disc: no extracted game files in '{}'", game_root.string());
    }
  }
  if (disc_read) {
    // The apploader leaves the FST at the top of MEM1 and publishes it in the boot globals.
    std::array<std::uint8_t, 0x440> boot_hdr{};
    if (disc_read(0, boot_hdr.data(), static_cast<std::uint32_t>(boot_hdr.size()))) {
      const std::uint64_t fst_offset = static_cast<std::uint64_t>(mpt::mem::read_be32(boot_hdr.data() + 0x424)) << 2;
      const std::uint32_t fst_size = mpt::mem::read_be32(boot_hdr.data() + 0x428) << 2;
      if (fst_size >= 12u && fst_size <= 8u * 1024u * 1024u) {
        std::vector<std::uint8_t> fst_bytes(fst_size);
        if (disc_read(fst_offset, fst_bytes.data(), fst_size)) {
          const std::uint32_t fst_va = (0x817FE000u - fst_size) & ~31u;
          mem.write_bytes(fst_va, fst_bytes.data(), fst_bytes.size());
          mem.write_u32(0x80000034u, fst_va);
          mem.write_u32(0x80003110u, fst_va);
          mem.write_u32(0x80000038u, fst_va);
          mem.write_u32(0x8000003Cu, fst_size);
          MPT_LOG_INFO(mpt::diag::LogCategory::Disc, "Loaded Wii FST into 0x{:08X} ({} bytes, disc_off=0x{:X})",
                       fst_va, fst_size, fst_offset);
        } else {
          MPT_LOG_WARN(mpt::diag::LogCategory::Disc, "Failed reading the Wii FST (disc_off=0x{:X})", fst_offset);
        }
      }
    }
    mmio.set_disc_backend(disc_header, disc_read);
  }
  if (have_exec_handoff) {
    mpt::rt::SdkHleManager::install_exec_params(mem, exec_handoff);
  }

  mpt::app::LoadedGameModule game_mod;
  const std::filesystem::path module_path =
      data_dir / "extracted" / game_module_filename(game_module);
  if (std::filesystem::exists(module_path)) {
    std::string mod_err;
    if (!game_mod.load(module_path, dispatcher, MPT_GAMELIB_ID, &mod_err)) {
      MPT_LOG_FATAL(mpt::diag::LogCategory::Core,
                    "Failed to load game module '{}': {}",
                    module_path.string(), mod_err);
      mpt::diag::shutdown_logging();
      return 20;
    }
    const std::uint32_t entry =
        loaded_dol_entry != 0u ? loaded_dol_entry : game_mod.tables()->dol_entry_point;
    os_runtime.init_context_defaults(ppc_ctx, entry);
    if (game_module == "mp1" || game_module == "mp2" || game_module == "mp3") {
      // PrimeHack-style controls; the windowed runtime enables them from the config.
      using Game = mpt::rt::PrimeControls::Game;
      const auto game = game_module == "mp1" ? Game::Mp1 : game_module == "mp2" ? Game::Mp2 : Game::Mp3;
      mpt::rt::PrimeControls::instance().attach(dispatcher, game, cli.trace_mp3_cockpit);
    }
  } else {
    MPT_LOG_WARN(mpt::diag::LogCategory::Core,
                 "Game module '{}' not found; starting Visor shell only.",
                 module_path.string());
  }

  if (cli.boot_test) {
    if (!game_mod.is_loaded() || loaded_dol_entry == 0u) {
      MPT_LOG_FATAL(mpt::diag::LogCategory::OS,
                    "Boot test requires both DOL '{}' and module '{}'.",
                    dol_path.string(), module_path.string());
      mpt::diag::shutdown_logging();
      return 1;
    }
    sdk_hle.scan_and_install(mem, dispatcher, os_runtime);
    dispatcher.reset_run_state();
    dispatcher.set_call_budget(cli.max_calls);
    dispatcher.set_trace_enabled(cli.trace_calls);
    dispatcher.set_profile_range(cli.profile_lo, cli.profile_hi);
    dispatcher.set_watch_u32(cli.watch_u32);
    mpt::rt::SdkHleManager::set_wpad_forced_buttons(cli.wpad_hold, cli.wpad_pulse);
    if (cli.wpad_ir) {
      mpt::rt::WpadHle pointer;
      mpt::rt::WpadKeyboardMouse km{};
      km.pointer_valid = true;
      km.pointer_x = cli.wpad_ir_x;
      km.pointer_y = cli.wpad_ir_y;
      pointer.apply_keyboard_mouse(km);
      mpt::rt::SdkHleManager::publish_wpad_input(pointer);
    }
    start_guest_clock(cli.realtime);
    if (!cli.dump_frames_dir.empty() || cli.max_frames > 0u || !cli.wpad_script.empty()) {
      gx_fifo.set_xfb_copy_callback([&cli, &dispatcher, &dump_frame,
                                     applied = std::vector<bool>(cli.wpad_script.size(), false),
                                     last_press = std::uint64_t{0}](mpt::gx::GxFrameSnapshot& snap) mutable {
        dump_frame(snap);
        const std::uint64_t presses = mpt::rt::SdkHleManager::wpad_pulse_presses();
        if (!cli.wpad_script.empty() && presses != last_press) {
          last_press = presses;
          MPT_LOG_INFO(mpt::diag::LogCategory::Input, "--wpad-script: press {} at frame {}", presses,
                       snap.frame_index);
        }
        for (std::size_t si = 0; si < cli.wpad_script.size(); ++si) {
          const auto& step = cli.wpad_script[si];
          bool due = step.by_press ? presses > step.frame : step.frame == snap.frame_index;
          if (step.by_texture) {
            due = std::any_of(snap.textures.begin(), snap.textures.end(),
                              [&](const mpt::gx::GxTexture& t) { return t.hash == step.frame; });
          }
          if (due && !applied[si] && !step.stick) {
            applied[si] = true;
            mpt::rt::WpadHle pointer;
            mpt::rt::WpadKeyboardMouse km{};
            km.pointer_valid = true;
            km.pointer_x = step.x;
            km.pointer_y = step.y;
            pointer.apply_keyboard_mouse(km);
            mpt::rt::SdkHleManager::publish_wpad_input(pointer);
            MPT_LOG_INFO(mpt::diag::LogCategory::Input, "--wpad-script: frame {} pointer ({}, {})", step.frame, step.x,
                         step.y);
          }
        }
        if (cli.max_frames > 0u && snap.frame_index == cli.max_frames) {
          dispatcher.request_halt("Frame budget (" + std::to_string(cli.max_frames) + " XFB copies)");
        }
      });
    }

    // Records the guest call stack at the first unmapped access (and optionally halts there).
    std::uint32_t first_unmapped_addr = 0;
    bool first_unmapped_write = false;
    std::vector<std::uint32_t> first_unmapped_stack;
    std::array<std::uint32_t, 32> first_unmapped_gprs{};
    std::uint32_t first_unmapped_lr = 0;
    mem.set_unmapped_access_hook([&](std::uint32_t addr, bool is_write) {
      if (!first_unmapped_stack.empty() || first_unmapped_addr != 0u) {
        return;
      }
      first_unmapped_addr = addr;
      first_unmapped_write = is_write;
      first_unmapped_stack = dispatcher.current_call_stack();
      std::copy(std::begin(ppc_ctx.gpr), std::end(ppc_ctx.gpr), first_unmapped_gprs.begin());
      first_unmapped_lr = ppc_ctx.lr;
      if (cli.halt_on_unmapped) {
        dispatcher.request_halt("Unmapped guest access");
      }
    });

    MPT_LOG_INFO(mpt::diag::LogCategory::OS,
                 "Starting guest boot bring-up at 0x{:08X} (max_calls={}, timeout_ms={})...",
                 loaded_dol_entry, cli.max_calls, cli.timeout_ms);
    std::atomic<bool> boot_done{false};
    std::thread watchdog_thread;
    if (cli.timeout_ms > 0u) {
      watchdog_thread = std::thread([&]() {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(cli.timeout_ms);
        while (!boot_done.load(std::memory_order_acquire)) {
          if (std::chrono::steady_clock::now() >= deadline) {
            dispatcher.request_halt("Wall-clock timeout (" + std::to_string(cli.timeout_ms) + " ms)");
            break;
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
      });
    }
    dispatcher.run(loaded_dol_entry, ppc_ctx, mem);
    boot_done.store(true, std::memory_order_release);
    if (watchdog_thread.joinable()) {
      watchdog_thread.join();
    }

    const auto mstats = mmio.stats();
    const auto& gstats = gx_fifo.stats();
    const auto trace = dispatcher.recent_trace();
    std::printf("\n=== MPT Boot Bring-Up Report ===\n");
    std::printf("TotalCalls=%llu Halted=%s HaltReason='%s' HaltPC=0x%08X MissingTargets=%zu\n",
                static_cast<unsigned long long>(dispatcher.total_calls()),
                dispatcher.is_halted() ? "YES" : "NO",
                dispatcher.halt_reason().c_str(),
                dispatcher.halt_pc(),
                dispatcher.missing_target_count());
    std::printf("MmioReads=%llu MmioWrites=%llu WgpBytes=%llu IpcRequests=%llu ViRetraces=%llu DiReads=%llu DiBytes=%llu UniqueMmioRegs=%zu\n",
                static_cast<unsigned long long>(mstats.reads),
                static_cast<unsigned long long>(mstats.writes),
                static_cast<unsigned long long>(mstats.wgp_bytes),
                static_cast<unsigned long long>(mstats.ipc_requests),
                static_cast<unsigned long long>(mstats.vi_retraces),
                static_cast<unsigned long long>(mstats.di_reads),
                static_cast<unsigned long long>(mstats.di_bytes_read),
                mstats.unique_registers);
    std::printf("GxStats: CP=%llu XF=%llu BP=%llu Draws=%llu Vertices=%llu XfbCopies=%llu Unknown=%llu\n",
                static_cast<unsigned long long>(gstats.cp_writes),
                static_cast<unsigned long long>(gstats.xf_writes),
                static_cast<unsigned long long>(gstats.bp_writes),
                static_cast<unsigned long long>(gstats.draw_calls),
                static_cast<unsigned long long>(gstats.vertices_submitted),
                static_cast<unsigned long long>(gstats.xfb_copies),
                static_cast<unsigned long long>(gstats.unknown_opcodes));
    std::printf("GxDetail: EfbTexCopies=%llu DisplayLists=%llu IndexedLoads=%llu ArrayReadFailures=%llu FramesDumped=%llu TexturesDecoded=%llu TextureCacheHits=%llu TlutLoads=%llu\n",
                static_cast<unsigned long long>(gstats.efb_texture_copies),
                static_cast<unsigned long long>(gstats.display_lists),
                static_cast<unsigned long long>(gstats.indexed_loads),
                static_cast<unsigned long long>(gstats.array_read_failures),
                static_cast<unsigned long long>(frames_dumped.load(std::memory_order_relaxed)),
                static_cast<unsigned long long>(gstats.textures_decoded),
                static_cast<unsigned long long>(gstats.texture_cache_hits),
                static_cast<unsigned long long>(gstats.tlut_loads));
    std::printf("Disc: Source=%s Files=%zu\n", disc_source.c_str(), extracted_disc.file_count());
    std::printf("Nand: Files=%zu Writes=%llu\n", mmio.nand_file_count(),
                static_cast<unsigned long long>(mmio.nand_writes()));
    std::printf("GuestThreads: Started=%llu Switches=%llu DspTasks=%llu\n",
                static_cast<unsigned long long>(
                    mpt::rt::GuestThreadSwitcher::instance().threads_started()),
                static_cast<unsigned long long>(mpt::rt::GuestThreadSwitcher::instance().switches()),
                static_cast<unsigned long long>(mmio.dsp_tasks_booted()));
    {
      const auto& binder = mpt::rt::RsoModuleBinder::instance();
      std::printf("RsoModules: Available=%zu Bound=%zu Veneers=%zu",
                  binder.module_count(), binder.bound_count(), binder.veneer_count());
      for (const auto& b : binder.bindings()) {
        if (b.link_base != 0u) {
          std::printf(" %s@0x%08X", b.module->prefix ? b.module->prefix : "?", b.link_base);
        }
      }
      std::printf("\n");
    }
    std::printf("Clock: Mode=%s ViFields=%llu CpBreakpoints=%llu WgpUnlinkedBytes=%llu DecExceptions=%llu PendingIrqs=0x%08X\n",
                guest_clock.mode() == mpt::rt::GuestClock::Mode::RealTime ? "realtime" : "deterministic",
                static_cast<unsigned long long>(guest_clock.retraces()),
                static_cast<unsigned long long>(mmio.cp_breakpoints()),
                static_cast<unsigned long long>(mmio.wgp_unlinked_bytes()),
                static_cast<unsigned long long>(dispatcher.decrementer_exceptions()),
                static_cast<unsigned>(mmio.pending_irqs()));
    if (const auto& exec = mpt::rt::SdkHleManager::exec_request(); exec.requested) {
      std::string args;
      for (const auto& a : exec.argv) {
        args += (args.empty() ? "" : " ") + a;
      }
      std::printf("Exec: Dol=%s Argv=[%s] SaveRegion=0x%08X-0x%08X (%zu bytes)\n",
                  exec.dol_name.empty() ? "?" : exec.dol_name.c_str(), args.c_str(), exec.save_start,
                  exec.save_end, exec.save_region.size());
    }
    {
      const auto& ax = mmio.ax_stats();
      std::printf("Audio: AiDmaBlocks=%llu AxCmdLists=%llu AxFrames=%llu AxVoices=%llu AxPbs=%llu AxMaxList=%u AxUnknown=%llu AxFormat=%d AxPeak=%d\n",
                  static_cast<unsigned long long>(mmio.ai_dma_blocks()),
                  static_cast<unsigned long long>(ax.command_lists),
                  static_cast<unsigned long long>(ax.frames_output),
                  static_cast<unsigned long long>(ax.voices_mixed),
                  static_cast<unsigned long long>(ax.pbs_walked), ax.max_pb_list,
                  static_cast<unsigned long long>(ax.unknown_lists), ax.format, ax.peak);
    }
    {
      const auto ws = mpt::rt::SdkHleManager::wpad_stats();
      std::printf("Wpad: ConnectCallbacks=%u ConnectDelivered=%u Connected=%d Samples=%u Reads=%u ExtensionDelivered=%u\n",
                  ws.connect_registrations, ws.connect_deliveries, ws.connected ? 1 : 0, ws.samples_delivered,
                  ws.reads, ws.extension_deliveries);
    }
    if (cli.profile_hi > cli.profile_lo) {
      std::vector<std::pair<std::uint32_t, std::uint64_t>> prof(dispatcher.profile_counts().begin(),
                                                                 dispatcher.profile_counts().end());
      std::sort(prof.begin(), prof.end());
      std::printf("CallProfile: %zu targets in [0x%08X, 0x%08X)\n", prof.size(), cli.profile_lo, cli.profile_hi);
      for (const auto& [addr, count] : prof) {
        std::printf("  Profile 0x%08X %llu\n", addr, static_cast<unsigned long long>(count));
      }
    }
    std::printf("FinalRegs: PC=0x%08X LR=0x%08X R1=0x%08X R2=0x%08X R13=0x%08X\n",
                ppc_ctx.pc, ppc_ctx.lr, ppc_ctx.gpr[1], ppc_ctx.gpr[2], ppc_ctx.gpr[13]);
    std::printf("FinalGprs: TB=%08X%08X MSR=%08X", ppc_ctx.tbu, ppc_ctx.tbl, ppc_ctx.msr);
    for (int r = 0; r < 32; ++r) {
      std::printf(" r%d=%08X", r, ppc_ctx.gpr[r]);
    }
    std::printf("\n");
    std::printf("LastCalls (%zu):", trace.size());
    for (std::uint32_t addr : trace) {
      std::printf(" 0x%08X", addr);
    }
    std::printf("\n");
    if (first_unmapped_addr != 0u) {
      std::printf("FirstUnmapped: %s 0x%08X Stack:", first_unmapped_write ? "write" : "read",
                  first_unmapped_addr);
      for (std::uint32_t addr : first_unmapped_stack) {
        std::printf(" 0x%08X", addr);
      }
      std::printf(" LR=0x%08X GPRs:", first_unmapped_lr);
      for (std::size_t r = 0; r < first_unmapped_gprs.size(); ++r) {
        std::printf(" r%zu=%08X", r, first_unmapped_gprs[r]);
      }
      std::printf("\n");
    }
    std::printf("GuestCallStack:");
    for (std::uint32_t addr : dispatcher.halt_call_stack()) {
      std::printf(" 0x%08X", addr);
    }
    std::printf("\n");
    for (const auto& [base, len] : cli.dump_ranges) {
      for (std::uint32_t off = 0; off < len; off += 16u) {
        std::printf("Mem %08X:", base + off);
        for (std::uint32_t k = 0; k < 16u && off + k < len; k += 4u) {
          std::printf(" %08X", mem.read_u32(base + off + k));
        }
        std::printf("\n");
      }
    }
    if (!cli.dump_ram_dir.empty()) {
      std::error_code ec;
      std::filesystem::create_directories(cli.dump_ram_dir, ec);
      const auto m1 = mem.mem1();
      const auto m2 = mem.mem2();
      const bool ok1 = mpt::platform::atomic_write_file(
          cli.dump_ram_dir / "mem1.bin", std::span<const std::uint8_t>(m1.data(), m1.size()));
      const bool ok2 = mpt::platform::atomic_write_file(
          cli.dump_ram_dir / "mem2.bin", std::span<const std::uint8_t>(m2.data(), m2.size()));
      std::printf("RamDump: %s (mem1=%s mem2=%s)\n", cli.dump_ram_dir.string().c_str(),
                  ok1 ? "ok" : "FAILED", ok2 ? "ok" : "FAILED");
    }
    mem.set_unmapped_access_hook({});
    wav.close(); // before a --follow-exec child opens the same file
    game_mod.unload();
    if (const auto& exec = mpt::rt::SdkHleManager::exec_request(); exec.requested) {
      std::string herr;
      const std::string mod = mpt::rt::SdkHleManager::module_for_dol(exec.dol_name);
      if (!mpt::rt::SdkHleManager::save_exec_request(exec, exec_handoff_path, &herr)) {
        MPT_LOG_ERROR(mpt::diag::LogCategory::OS, "OSExec hand-off not saved: {}", herr);
      } else if (cli.follow_exec && !mod.empty()) {
        mpt::diag::shutdown_logging();
        std::printf("=== OSExec: rebooting into %s ===\n", exec.dol_name.c_str());
        std::fflush(stdout);
        const auto out_line = [](std::string_view line) {
          std::fwrite(line.data(), 1, line.size(), stdout);
          std::fputc('\n', stdout);
        };
        const auto pr = mpt::platform::run_process(exec_relaunch_args(argc, argv, mod, exec_handoff_path), {},
                                                   out_line, out_line);
        std::fflush(stdout);
        return pr.launched ? pr.exit_code : 1;
      }
    }
    mpt::diag::shutdown_logging();
    return 0;
  }

  // Controllers keep working when the window is not focused (as after a relaunch into a game).
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  if (!host.sdl_up) {
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_AUDIO)) {
      MPT_LOG_FATAL(mpt::diag::LogCategory::Core, "SDL_Init failed: {}", SDL_GetError());
      mpt::diag::shutdown_logging();
      return 1;
    }
    host.sdl_up = true;
  }

  SDL_WindowFlags win_flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
  if (cli.smoke_test || cli.hidden_run > 0u) {
    win_flags |= SDL_WINDOW_HIDDEN;
  }

  if (host.window == nullptr) {
    host.window = SDL_CreateWindow("Zebes", cfg.window_width, cfg.window_height, win_flags);
  }
  SDL_Window* window = host.window;
  if (!window) {
    MPT_LOG_FATAL(mpt::diag::LogCategory::Core, "SDL_CreateWindow failed: {}", SDL_GetError());
    host.close();
    mpt::diag::shutdown_logging();
    return 1;
  }
  if (!cli.smoke_test && cli.hidden_run == 0u) {
    SDL_RaiseWindow(window); // take keyboard focus, also after a relaunch into a game
  }


  mpt::input::InputManager input;
  input.init();
  if (!cli.smoke_test && !cli.mute) {
    audio.init(32000);
  }

  mpt::vk::VkContext vk;
  // VR mode: the OpenXR runtime creates the Vulkan instance and device (it picks the GPU the
  // headset is on). Without a runtime or headset the game starts on the desktop as usual.
  mpt::vr::VrSession vr;
  bool vr_on = false;
  if (cli.vr) {
    std::string vr_err;
    if (vr.load(mpt::platform::get_executable_dir(), &vr_err) && vr.create_instance(&vr_err)) {
      vk.set_create_hooks(vr.vk_hooks());
      vr_on = true;
    } else {
      MPT_LOG_ERROR(mpt::diag::LogCategory::Vulkan, "VR mode is off: {}", vr_err);
    }
  }
  std::string vk_err;
  const bool vk_ok = vk.init(window, cfg, cache_dir, &vk_err);
  // The instance is created: drop the run-only overrides so nothing below saves them.
  cfg.vulkan_validation = saved_cfg.vulkan_validation;
  cfg.verbose_logging = saved_cfg.verbose_logging;
  cfg.log_level = saved_cfg.log_level;
  if (!vk_ok) {
    MPT_LOG_FATAL(mpt::diag::LogCategory::Vulkan, "Vulkan initialization failed: {}", vk_err);
    input.shutdown();
    host.close();
    mpt::diag::shutdown_logging();
    return 1;
  }

  if (vk_ok && vr_on) {
    std::string vr_err;
    if (vr.create_session(vk, &vr_err)) {
      MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "VR mode on ({}): put the headset on", vr.runtime_name());
      vk.set_vsync(false); // the headset paces the frames (xrWaitFrame), not the desktop window
    } else {
      MPT_LOG_ERROR(mpt::diag::LogCategory::Vulkan, "VR mode is off: {}", vr_err);
      vr.shutdown();
      vr_on = false;
    }
  }

  mpt::vk::GxVulkanRenderer gx_renderer;
  gx_renderer.set_internal_scale(static_cast<std::uint32_t>(cfg.internal_resolution));
  std::string gx_vk_err;
  if (!gx_renderer.init(vk, &gx_vk_err)) {
    MPT_LOG_FATAL(mpt::diag::LogCategory::Vulkan, "GX Vulkan renderer init failed: {}", gx_vk_err);
    vr.shutdown();
    vk.shutdown();
    audio.shutdown();
    input.shutdown();
    host.close();
    mpt::diag::shutdown_logging();
    return 1;
  }
  // The Vulkan renderer draws textures and TEV from the snapshot (decoded once, cached across
  // frames) and performs EFB -> texture copies itself.
  gx_fifo.set_decode_textures(true);
  gx_fifo.set_gpu_efb_copies(true);
  // EFB copies to RAM for the small copies games read back on the CPU (Metroid Prime 3 picks its
  // scan target from 32x32 copies around the reticle; PrimeHack's AutoEFB turns Dolphin's
  // "EFB copies to RAM" on in the Scan visor for it).
  gx_renderer.set_copy_writeback([&gx_fifo](const mpt::gx::GxEfbCopy& copy, const std::uint8_t* rows,
                                            std::uint32_t row_bytes, std::uint32_t block_rows) {
    gx_fifo.queue_copy_writeback(copy.dest, copy.stride, row_bytes, block_rows, rows);
    MPT_LOG_FIRST(mpt::diag::LogCategory::GX, mpt::diag::LogLevel::Info, "gx_efb_copy_to_ram", copy.dest,
                  "EFB copy to RAM: 0x{:08X} {}x{} format {} pixel format {}", copy.dest, copy.width, copy.height,
                  copy.format, copy.pixel_format);
  });
  // Vertex transform, lighting and texgens run in gx.vert, unless frames are dumped (the CPU
  // reference rasterizer needs transformed vertices) or --cpu-transform asks for the CPU path.
  gx_fifo.set_gpu_transform(cli.dump_frames_dir.empty() && !cli.cpu_transform);
  // HD texture packs (Dolphin/PrimeHack format) from <game folder>/texture-pack, and texture dumps
  // with the same names (--dump-textures) for making packs and finding textures.
  mpt::texpack::TexturePackManager texture_packs;
  texture_packs.set_bc_supported(vk.bc_textures());
  texture_packs.scan(data_dir / "texture-pack");
  texture_packs.set_enabled(cfg.texture_packs);
  bool texture_packs_on = cfg.texture_packs;
  std::unordered_set<std::string> dumped_textures; // GX thread only
  // Controller-matched button prompts: the games' Wii button icons drawn as the mapped button.
  mpt::texpack::ButtonPrompts button_prompts;
  if (!button_prompts.init(mpt::platform::get_system_bold_font())) {
    MPT_LOG_WARN(mpt::diag::LogCategory::Core, "Button prompts: no system font found; the games keep their Wii icons");
  }
  button_prompts.set_enabled(false); // switched on by the input loop when a controller is in use
  if (!texture_packs.empty() || !cli.dump_textures_dir.empty() || button_prompts.ready()) {
    if (!cli.dump_textures_dir.empty()) {
      std::error_code ec;
      std::filesystem::create_directories(cli.dump_textures_dir, ec);
    }
    gx_fifo.set_texture_replacer([&](const mpt::gx::GxTextureSource& src,
                                     mpt::gx::GxReplacement& out) -> mpt::gx::GxReplaceResult {
      mpt::texpack::TextureName name;
      if (!mpt::texpack::compute_texture_name(src.format, src.width, src.height, src.mipmaps, src.data, src.size,
                                              src.palette, src.palette_bytes, name)) {
        return mpt::gx::GxReplaceResult::None;
      }
      if (!cli.dump_textures_dir.empty() && dumped_textures.insert(name.full()).second) {
        std::vector<std::uint8_t> rgba;
        mpt::gx::gx_decode_texture(src.format, src.width, src.height, src.data, src.palette,
                                   static_cast<std::uint32_t>(src.palette_bytes / 2u), src.palette_format, rgba);
        mpt::texpack::write_png_rgba(cli.dump_textures_dir / (name.full() + ".png"), src.width, src.height,
                                     rgba.data());
      }
      if (auto icon = button_prompts.find(name)) {
        out.width = icon->width;
        out.height = icon->height;
        out.levels = icon->levels;
        out.pixel_format = static_cast<std::uint8_t>(icon->format);
        out.id = icon->id;
        out.pixels = std::shared_ptr<const std::vector<std::uint8_t>>(icon, &icon->rgba);
        return mpt::gx::GxReplaceResult::Ready;
      }
      if (!texture_packs.enabled()) {
        return mpt::gx::GxReplaceResult::None;
      }
      const std::string key = texture_packs.find(name);
      if (key.empty()) {
        return mpt::gx::GxReplaceResult::None;
      }
      auto img = texture_packs.get(key, src.levels);
      if (!img) {
        return mpt::gx::GxReplaceResult::Pending;
      }
      out.width = img->width;
      out.height = img->height;
      out.levels = img->levels;
      out.pixel_format = static_cast<std::uint8_t>(img->format);
      out.id = img->id;
      out.pixels = std::shared_ptr<const std::vector<std::uint8_t>>(img, &img->rgba);
      return mpt::gx::GxReplaceResult::Ready;
    });
  }
  // Guest XFB copies arrive on the guest thread; the renderer copies them under its own lock and
  // the main thread presents the latest one each host frame.
  std::atomic<std::uint64_t> guest_xfb_copies{0};
  // F12 / controller touchpad: problem report. The next guest frame is written as a CPU reference
  // render plus its draw list; the GPU image and a copy of the log follow a few host frames later.
  std::mutex report_mutex;
  std::filesystem::path report_cpu_dir;
  std::atomic<bool> report_cpu_pending{false};
  // Achievements: checked on guest frames, shown by the F1 menu (set up once the game is known).
  mpt::ach::Tracker achievements;
  gx_fifo.set_xfb_copy_callback([&achievements, &gx_renderer, &guest_xfb_copies, &dump_frame, &write_snapshot, &report_mutex,
                                 &report_cpu_dir, &report_cpu_pending, &gx_feeder, &mmio, &mem](mpt::gx::GxFrameSnapshot& snap) {
    dump_frame(snap);
    if (report_cpu_pending.exchange(false, std::memory_order_acq_rel)) {
      std::filesystem::path dir;
      {
        std::lock_guard lock(report_mutex);
        dir = report_cpu_dir;
      }
      mpt::gx::gx_expand_vertices(snap); // the CPU reference render needs transformed vertices
      write_snapshot(dir, snap);
      // Guest RAM at the same frame (game state for the investigation), as --dump-ram writes it.
      const auto m1 = mem.mem1();
      const auto m2 = mem.mem2();
      mpt::platform::atomic_write_file(dir / "mem1.bin", std::span<const std::uint8_t>(m1.data(), m1.size()));
      mpt::platform::atomic_write_file(dir / "mem2.bin", std::span<const std::uint8_t>(m2.data(), m2.size()));
      MPT_LOG_INFO(mpt::diag::LogCategory::Core, "Report: guest frame {} ({} draws) -> '{}'", snap.frame_index,
                   snap.batches.size(), dir.string());
    }
    achievements.on_guest_frame(mem);
    const std::uint64_t snap_frame = snap.frame_index;
    snap.host_tag = mpt::rt::PrimeControls::instance().vr_camera_tag(); // VR: the camera it was drawn with
    gx_renderer.submit_frame(std::move(snap)); // converted on the renderer's converter thread
    guest_xfb_copies.fetch_add(1, std::memory_order_relaxed);
    // Pacing: guest frame intervals (host clock), summarized every 300 guest frames.
    static std::uint64_t last_ns = 0;
    static std::uint64_t win_start = 0;
    static std::uint32_t n = 0, slow = 0, very_slow = 0;
    static std::uint64_t max_ns = 0;
    const std::uint64_t t = mpt::platform::now_ns();
    if (last_ns != 0u) {
      const std::uint64_t d = t - last_ns;
      max_ns = std::max(max_ns, d);
      slow += d > 20'000'000u ? 1u : 0u;
      very_slow += d > 40'000'000u ? 1u : 0u;
    } else {
      win_start = t;
    }
    last_ns = t;
    if (++n == 300u) {
      MPT_LOG_INFO(mpt::diag::LogCategory::Core,
                   "Pacing: guest frame {} {:.1f} fps, max {:.1f} ms, >20 ms {}, >40 ms {}, dropped {}, gx waits {}", snap_frame,
                   300.0 * 1e9 / static_cast<double>(t - win_start), static_cast<double>(max_ns) / 1e6, slow,
                   very_slow, gx_renderer.dropped_frames(), gx_feeder.retrace_waits());
      if (gx_renderer.smooth_motion()) {
        MPT_LOG_INFO(mpt::diag::LogCategory::Core,
                     "Smooth Motion: {} in-between frames, {} frames replaced before shown, {} cuts; host {:.2f} ms, "
                     "guest {:.2f} ms",
                     gx_renderer.interpolated_frames(), gx_renderer.smooth_replaced(), gx_renderer.interpolation_cuts(),
                     gx_renderer.host_period_ms(), gx_renderer.guest_period_ms());
      }
      // Each AI DMA plays one buffer the AX microcode wrote; fewer AX frames than DMAs in a
      // window means stale buffers were replayed (heard as stutter or a repeating fragment).
      static std::uint64_t last_ai = 0;
      static std::uint64_t last_ax = 0;
      const std::uint64_t ai = mmio.ai_dma_blocks();
      const std::uint64_t ax = mmio.ax_stats().frames_output;
      MPT_LOG_INFO(mpt::diag::LogCategory::Audio, "Audio: {} AI DMAs, {} AX frames, {} AX command lists", ai - last_ai,
                   ax - last_ax, mmio.ax_stats().command_lists);
      last_ai = ai;
      last_ax = ax;
      n = 0;
      slow = very_slow = 0;
      max_ns = 0;
      win_start = t;
    }
  });

  mpt::ui::ConfigMenu menu;
  if (!menu.init(window, vk)) {
    MPT_LOG_FATAL(mpt::diag::LogCategory::UI, "Visor UI initialization failed.");
    gx_renderer.shutdown(vk);
    vr.shutdown();
    vk.shutdown();
    audio.shutdown();
    input.shutdown();
    host.close();
    mpt::diag::shutdown_logging();
    return 1;
  }

  if (cli.smoke_test) {
    // Exercise the F1 menu overlay open & close during smoke test.
    menu.set_open(true, cfg, config_path);
  }

  // Windowed runtime: the recompiled guest runs on its own thread (dispatcher.run blocks until a
  // halt) while this thread pumps SDL events, publishes Wii Remote input and presents GX frames.
  const bool run_guest = game_mod.is_loaded() && loaded_dol_entry != 0u && !cli.no_guest &&
                         (!cli.smoke_test || cli.smoke_guest);
  menu.set_guest_running(run_guest);
  {
    // No unlocks from smoke tests or other automated runs.
    std::optional<mpt::ach::Game> ach_game;
    if (run_guest && !cli.smoke_test) {
      if (game_module == "mp1") ach_game = mpt::ach::Game::Mp1;
      if (game_module == "mp2") ach_game = mpt::ach::Game::Mp2;
      if (game_module == "mp3") ach_game = mpt::ach::Game::Mp3;
    }
    achievements.init(data_dir, ach_game ? &*ach_game : nullptr);
    menu.set_achievements(&achievements);
    if (cli.achievements_preview) {
      menu.set_open(true, cfg, config_path);
      menu.request_tab(3);
      achievements.preview_popup(0);
    }
  }
  // Back to the Trilogy menu from a game (F1 menu), in the same window like an OSExec.
  menu.set_trilogy_menu_available(run_guest && game_module != "fe" && !cli.smoke_test);
  std::atomic<bool> guest_finished{false};
  std::thread guest_thread;
  std::atomic<void*> profile_target{nullptr};
  std::atomic<void*> profile_target_gx{nullptr};
  std::atomic<bool> profile_stop{false};
  std::thread profile_thread;
  mpt::rt::WpadHle wpad_input;
  if (run_guest) {
    sdk_hle.scan_and_install(mem, dispatcher, os_runtime);
    dispatcher.reset_run_state();
    dispatcher.set_call_budget(0);
    dispatcher.set_trace_enabled(cli.trace_calls);
    dispatcher.set_profile_range(cli.profile_lo, cli.profile_hi);
    mpt::rt::SdkHleManager::set_wpad_forced_buttons(cli.wpad_hold, cli.wpad_pulse);
    start_guest_clock(!cli.deterministic);
    if (!cli.gx_sync && !cli.deterministic) {
      if (!cli.profile_path.empty()) {
        gx_feeder.set_worker_start_hook([&profile_target_gx]() {
          profile_target_gx.store(mpt::platform::open_current_thread(), std::memory_order_release);
        });
      }
      gx_feeder.set_max_lag_frames(static_cast<std::uint32_t>(std::max(0, cli.gx_max_lag)));
      gx_feeder.start();
    }
    MPT_LOG_INFO(mpt::diag::LogCategory::OS, "Starting guest at 0x{:08X} on the guest thread (GX on {}).",
                 loaded_dol_entry, gx_feeder.running() ? "its own thread" : "the guest thread");
    if (!cli.profile_path.empty()) {
      profile_thread = std::thread([&]() {
        // Raw samples: guest frame + up to 6 native return addresses (leaf first). Written as
        // module+rva on exit; tools/profile_report.py resolves them to functions.
        constexpr int kDepth = 6;
        std::vector<std::array<std::uintptr_t, kDepth + 1>> samples;
        std::vector<std::array<std::uintptr_t, kDepth + 1>> samples_gx;
        samples.reserve(1u << 20);
        while (!profile_stop.load(std::memory_order_acquire)) {
          mpt::platform::sleep_until_ns(mpt::platform::now_ns() + 1'000'000u);
          const auto take = [&](void* h, auto& out) {
            if (h == nullptr) {
              return;
            }
            std::array<std::uintptr_t, kDepth + 1> rec{};
            rec[0] = static_cast<std::uintptr_t>(guest_xfb_copies.load(std::memory_order_relaxed));
            if (mpt::platform::sample_thread_stack(h, rec.data() + 1, kDepth) > 0 && out.size() < (1u << 22)) {
              out.push_back(rec);
            }
          };
          take(profile_target.load(std::memory_order_acquire), samples);
          take(profile_target_gx.load(std::memory_order_acquire), samples_gx);
        }
        std::map<std::uintptr_t, std::pair<std::string, std::uintptr_t>> mod_cache;
        auto name_of = [&](std::uintptr_t pc) -> std::string {
          std::filesystem::path mod;
          std::uintptr_t base = 0;
          if (pc == 0u || !mpt::platform::module_from_address(pc, mod, base)) {
            return "?";
          }
          char buf[32];
          std::snprintf(buf, sizeof(buf), "+%llx", static_cast<unsigned long long>(pc - base));
          return mod.filename().string() + buf;
        };
        const auto write_samples = [&](const std::filesystem::path& path, const auto& recs) {
          std::FILE* f = std::fopen(path.string().c_str(), "w");
          if (f == nullptr) {
            return;
          }
          for (const auto& rec : recs) {
            std::fprintf(f, "%llu", static_cast<unsigned long long>(rec[0]));
            for (int k = 1; k <= kDepth && rec[static_cast<std::size_t>(k)] != 0u; ++k) {
              std::fprintf(f, " %s", name_of(rec[static_cast<std::size_t>(k)]).c_str());
            }
            std::fprintf(f, "\n");
          }
          std::fclose(f);
        };
        write_samples(cli.profile_path, samples);
        if (!samples_gx.empty()) {
          write_samples(std::filesystem::path(cli.profile_path.string() + ".gx"), samples_gx);
        }
        MPT_LOG_INFO(mpt::diag::LogCategory::Core, "Profile: {} guest / {} GX samples -> '{}'", samples.size(),
                     samples_gx.size(), cli.profile_path.string());
        mpt::platform::close_thread_handle(profile_target.exchange(nullptr));
        mpt::platform::close_thread_handle(profile_target_gx.exchange(nullptr));
      });
    }
    guest_thread = std::thread([&]() {
      if (!cli.profile_path.empty()) {
        profile_target.store(mpt::platform::open_current_thread(), std::memory_order_release);
      }
      try {
        dispatcher.run(loaded_dol_entry, ppc_ctx, mem);
      } catch (const std::exception& e) {
        MPT_LOG_ERROR(mpt::diag::LogCategory::OS, "Guest thread exception: {}", e.what());
      }
      guest_finished.store(true, std::memory_order_release);
    });
  }
  const auto stop_guest = [&]() {
    profile_stop.store(true, std::memory_order_release);
    if (profile_thread.joinable()) {
      profile_thread.join();
    }
    if (guest_thread.joinable()) {
      dispatcher.request_halt("Host shutdown");
      guest_thread.join();
      gx_feeder.stop();
      MPT_LOG_INFO(mpt::diag::LogCategory::OS,
                   "Guest stopped: calls={} halt='{}' xfb_copies={} missing_targets={}",
                   dispatcher.total_calls(), dispatcher.halt_reason(),
                   guest_xfb_copies.load(std::memory_order_relaxed), dispatcher.missing_target_count());
      if (cli.profile_hi > cli.profile_lo) {
        // --profile-range in a windowed or hidden run: per-target call counts for the whole run.
        std::vector<std::pair<std::uint32_t, std::uint64_t>> prof(dispatcher.profile_counts().begin(),
                                                                   dispatcher.profile_counts().end());
        std::sort(prof.begin(), prof.end());
        const std::filesystem::path out = data_dir / "call_profile.txt";
        if (std::FILE* f = std::fopen(out.string().c_str(), "w")) {
          for (const auto& [addr, count] : prof) {
            std::fprintf(f, "0x%08X %llu\n", addr, static_cast<unsigned long long>(count));
          }
          std::fclose(f);
        }
        MPT_LOG_INFO(mpt::diag::LogCategory::OS, "Call profile: {} targets written to {}", prof.size(),
                     out.string());
      }
    }
  };
  bool guest_end_logged = false;

  mpt::diag::FrameTimer timer;
  std::uint64_t last_ns = mpt::platform::now_ns();
  bool running = true;
  int rendered_frames = 0;
  // The mouse drives the pointer only after it moves (or a button is held), so a cursor resting
  // over the window does not pin the pointer the right stick is moving.
  float last_mouse_x = -1.0f;
  float last_mouse_y = -1.0f;
  bool mouse_pointer = false;
  // Keyboard and mouse play (PrimeHack's layout): the mouse is captured in first-person play and
  // its motion summed for mouse look; a wheel step picks the next or previous beam (visor with E).
  bool mouse_captured = false;
  double mouse_look_x = 0.0;
  double mouse_look_y = 0.0;
  int wheel_step = 0;             // +1 next, -1 previous, held until wheel_until_ns
  std::uint64_t wheel_until_ns = 0;
  mpt::input::KeyBindings key_bindings; // cfg.key_bindings, read again when changed
  int report_count = 0;
  int report_gpu_frame = -1; // host frame at which the requested GPU capture is read back
  std::filesystem::path report_gpu_dir;
  const auto start_report = [&]() {
    if (report_gpu_frame >= 0) {
      return; // one at a time
    }
    ++report_count;
    const std::time_t now_t = std::time(nullptr);
    std::tm tm_now{};
#if defined(_WIN32)
    localtime_s(&tm_now, &now_t);
#else
    localtime_r(&now_t, &tm_now);
#endif
    char stamp[64];
    std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &tm_now);
    const std::filesystem::path dir = data_dir / "reports" / (std::string(stamp) + "_" + std::to_string(report_count));
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
      MPT_LOG_WARN(mpt::diag::LogCategory::Core, "Report: cannot create '{}': {}", dir.string(), ec.message());
      menu.show_toast("Report failed: cannot create folder");
      return;
    }
    if (std::FILE* f = std::fopen((dir / "info.txt").string().c_str(), "w")) {
      std::fprintf(f, "game=%s\nhost_frame=%d\nguest_xfb_copies=%llu\nguest_calls=%llu\nmissing_targets=%llu\n",
                   game_module.c_str(), rendered_frames,
                   static_cast<unsigned long long>(guest_xfb_copies.load(std::memory_order_relaxed)),
                   static_cast<unsigned long long>(dispatcher.total_calls()),
                   static_cast<unsigned long long>(dispatcher.missing_target_count()));
      std::fprintf(f, "fps=%.1f avg_ms=%.2f\n", timer.stats().current_fps, timer.stats().avg_frame_ms);
      std::fclose(f);
    }
    if (run_guest) {
      std::lock_guard lock(report_mutex);
      report_cpu_dir = dir;
      report_cpu_pending.store(true, std::memory_order_release);
    }
    gx_renderer.request_capture();
    report_gpu_frame = rendered_frames + 3;
    report_gpu_dir = dir;
    MPT_LOG_INFO(mpt::diag::LogCategory::Core, "Report {} requested at host frame {} (guest xfb copies {}) -> '{}'",
                 report_count, rendered_frames, guest_xfb_copies.load(std::memory_order_relaxed), dir.string());
    menu.show_toast("Report " + std::to_string(report_count) + " saved: reports/" + dir.filename().string());
  };

  // VR state for the loop: this frame's head and controllers, snap turns, and --vr-preview's
  // eye images.
  mpt::vr::VrFrame vr_frame;
  bool vr_frame_begun = false;
  float vr_turn = 0.0f;           // smooth turning, radians to the right in total
  std::uint64_t vr_turn_ns = 0;   // when the turn was last advanced
  bool vr_menu_combo_held = false; // Y + menu: the F1 menu
  bool vr_recentre_held = false;
  std::array<mpt::vk::GxVulkanRenderer::EyeTarget, 2> vr_preview_targets{};
  const bool vr_preview = cli.vr_preview && !vr_on &&
                          gx_renderer.create_preview_targets(720u, 600u, vr_preview_targets);
  if (cli.vr_preview && !vr_preview) {
    MPT_LOG_ERROR(mpt::diag::LogCategory::Vulkan, "--vr-preview: could not create the eye images");
  }
  if (vr_preview) {
    // A headset-like eye view (wider than the game's, lopsided toward the nose side as a Quest's
    // is), so the preview places the game's view inside each eye image as VR mode does.
    vr_preview_targets[0].fov = {-1.00f, 0.85f, 0.95f, -1.10f};
    vr_preview_targets[1].fov = {-0.85f, 1.00f, 0.95f, -1.10f};
  }
  while (running) {
    achievements.on_host_frame();
    if (vr_on) {
      if (!vr.poll()) {
        MPT_LOG_WARN(mpt::diag::LogCategory::Vulkan, "VR session ended; continuing on the desktop");
        vr.shutdown();
        vr_on = false;
        gx_renderer.set_stereo(0u, {}, {});
      }
    }
    vr_frame = mpt::vr::VrFrame{};
    vr_frame_begun = vr_on && vr.running() && vr.begin_frame(vr_frame);
    if (vr_preview) {
      // A made-up head: looking around slowly, eyes 64 mm apart.
      const float t = static_cast<float>(rendered_frames) / 60.0f;
      vr_frame.head_yaw = 0.35f * std::sin(t * 0.8f);
      vr_frame.head_pitch = 0.15f * std::sin(t * 0.5f);
      vr_frame.head_valid = true;
      vr_frame.head.orientation = mpt::vr::quat_from_yaw_pitch(vr_frame.head_yaw, vr_frame.head_pitch);
      vr_frame.head.position = {0.0f, 0.0f, 0.0f};
      for (int e = 0; e < 2; ++e) {
        vr_frame.eyes[static_cast<std::size_t>(e)].orientation = vr_frame.head.orientation;
        vr_frame.eyes[static_cast<std::size_t>(e)].position =
            mpt::vr::quat_rotate(vr_frame.head.orientation, {e == 0 ? -0.032f : 0.032f, 0.0f, 0.0f});
      }
      vr_frame.render = true;
    }
    if (menu.quit_requested()) {
      MPT_LOG_INFO(mpt::diag::LogCategory::Core, "Quit Game chosen in the F1 menu.");
      break;
    }
    if (cli.trilogy_menu_at != 0u && static_cast<std::uint64_t>(rendered_frames) == cli.trilogy_menu_at &&
        game_module != "fe") {
      menu.request_trilogy_menu();
    }
    if (menu.trilogy_menu_requested()) {
      MPT_LOG_INFO(mpt::diag::LogCategory::Core, "Trilogy Menu chosen in the F1 menu.");
      break;
    }
    SDL_Event ev{};
    while (SDL_PollEvent(&ev)) {
      if (ev.type == SDL_EVENT_QUIT) {
        running = false;
        break;
      }
      if (ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED || ev.type == SDL_EVENT_WINDOW_RESIZED) {
        vk.request_swapchain_rebuild();
      }
      input.handle_event(ev);
      menu.handle_event(ev, cfg, config_path);
      if (mouse_captured && ev.type == SDL_EVENT_MOUSE_MOTION) {
        mouse_look_x += ev.motion.xrel;
        mouse_look_y += ev.motion.yrel;
      }
      if (mouse_captured && ev.type == SDL_EVENT_MOUSE_WHEEL && ev.wheel.y != 0.0f) {
        // Held long enough for the game's next input sample to see the press.
        wheel_step = (ev.wheel.y > 0.0f) != (ev.wheel.direction == SDL_MOUSEWHEEL_FLIPPED) ? 1 : -1;
        wheel_until_ns = mpt::platform::now_ns() + 100'000'000u;
      }
      if (!cli.smoke_test && ((ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat && ev.key.scancode == SDL_SCANCODE_F12) ||
                              (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && ev.gbutton.button == SDL_GAMEPAD_BUTTON_TOUCHPAD))) {
        start_report();
      }
    }

    if (!running) {
      break;
    }

    if (!cli.smoke_test) {
      menu.apply_window_requests(window, cfg, vk);
    }
    input.poll(cfg);
    if (run_guest) {
      mpt::input::GamepadSnapshot pad = input.snapshot();
      if (vr_frame.controllers.active) {
        // Touch controllers (docs/VR.md): left stick moves, triggers fire and lock on, A jumps,
        // B fires missiles, X morphs, Y opens the map, the left menu button pauses. The right
        // stick snap-turns in first-person play; with a grip held it picks visors (right grip,
        // D-pad) or beams (left grip, LB + D-pad); clicking it recentres the view.
        const auto& c = vr_frame.controllers;
        const bool first_person = mpt::rt::PrimeControls::instance().camera_active();
        // Y + menu (as Back + Start on a gamepad): the F1 menu. It shows in the desktop window.
        const bool combo = c.y && c.menu;
        if (combo && !vr_menu_combo_held && !cli.smoke_test) {
          menu.set_open(!menu.is_open(), cfg, config_path);
        }
        vr_menu_combo_held = combo;
        pad.left_stick = {c.move_x, -c.move_y};
        pad.right_trigger = std::max(pad.right_trigger, c.trigger_r);
        pad.left_trigger = std::max(pad.left_trigger, c.trigger_l);
        pad.a_south = pad.a_south || c.a;
        pad.y_north = pad.y_north || c.b;
        pad.x_west = pad.x_west || c.x;
        pad.back = pad.back || c.y;
        pad.start = pad.start || c.menu;
        pad.left_stick_click = pad.left_stick_click || c.stick_l;
        if (c.stick_r && !vr_recentre_held) {
          vr.recentre();
        }
        vr_recentre_held = c.stick_r;
        const bool grip = c.grip_l > 0.5f || c.grip_r > 0.5f;
        if (grip) {
          const bool horiz = std::abs(c.look_x) > std::abs(c.look_y);
          const bool push = std::max(std::abs(c.look_x), std::abs(c.look_y)) > 0.6f;
          pad.dpad_up = pad.dpad_up || (push && !horiz && c.look_y > 0.0f);
          pad.dpad_down = pad.dpad_down || (push && !horiz && c.look_y < 0.0f);
          pad.dpad_left = pad.dpad_left || (push && horiz && c.look_x < 0.0f);
          pad.dpad_right = pad.dpad_right || (push && horiz && c.look_x > 0.0f);
          pad.lb = pad.lb || (c.grip_l > 0.5f && c.grip_r <= 0.5f);
        } else if (first_person) {
          // Smooth turn: up to 150 degrees a second at full tilt, past a small dead zone, with a
          // gentle curve so small pushes turn slowly.
          constexpr float kDeadZone = 0.15f;
          constexpr float kTurnRate = 2.618f; // radians per second
          const float mag = std::abs(c.look_x);
          if (mag > kDeadZone && vr_turn_ns != 0u) {
            const float dt = std::min(static_cast<float>(mpt::platform::now_ns() - vr_turn_ns) * 1e-9f, 0.05f);
            const float t = (mag - kDeadZone) / (1.0f - kDeadZone);
            vr_turn += (c.look_x > 0.0f ? 1.0f : -1.0f) * t * t * kTurnRate * dt;
          }
          vr_turn_ns = mpt::platform::now_ns();
        } else {
          pad.right_stick = {c.look_x, -c.look_y}; // menus: the stick moves the pointer
          if (game_module == "fe") {
            // The Trilogy menu: the right trigger selects where the controller points (Wii A),
            // as in the games, where it is already A.
            pad.a_south = pad.a_south || c.trigger_r > 0.5f;
          }
        }
      }
      std::uint32_t pad_buttons = 0;
      namespace pm = mpt::rt::pad_mask;
      pad_buttons |= pad.a_south ? pm::kA : 0u;
      pad_buttons |= pad.b_east ? pm::kB : 0u;
      pad_buttons |= pad.x_west ? pm::kX : 0u;
      pad_buttons |= pad.y_north ? pm::kY : 0u;
      pad_buttons |= pad.lb ? pm::kLb : 0u;
      pad_buttons |= pad.rb ? pm::kRb : 0u;
      pad_buttons |= pad.left_trigger > 0.5f ? pm::kLt : 0u;
      pad_buttons |= pad.right_trigger > 0.5f ? pm::kRt : 0u;
      pad_buttons |= pad.back ? pm::kBack : 0u;
      pad_buttons |= pad.start ? pm::kStart : 0u;
      pad_buttons |= pad.guide ? pm::kGuide : 0u;
      pad_buttons |= pad.dpad_up ? pm::kDpadUp : 0u;
      pad_buttons |= pad.dpad_down ? pm::kDpadDown : 0u;
      pad_buttons |= pad.dpad_left ? pm::kDpadLeft : 0u;
      pad_buttons |= pad.dpad_right ? pm::kDpadRight : 0u;
      pad_buttons |= pad.left_stick_click ? pm::kLs : 0u;
      pad_buttons |= pad.right_stick_click ? pm::kRs : 0u;
      if (!cli.wpad_script.empty()) {
        // Scripted controller buttons (",g" steps) for headless runs of the controller layouts.
        const std::uint64_t guest_frame = guest_xfb_copies.load(std::memory_order_relaxed);
        std::uint32_t scripted = 0;
        for (const auto& step : cli.wpad_script) {
          if (step.has_pad && !step.by_texture && !step.by_press && step.frame <= guest_frame) {
            scripted = step.pad;
          }
        }
        pad_buttons |= scripted;
      }
      auto& prime = mpt::rt::PrimeControls::instance();
      const bool prime_mp3 = game_module == "mp3";
      const bool prime_layout =
          cfg.dual_stick_controls && (game_module == "mp1" || game_module == "mp2" || prime_mp3);
      // Keyboard and mouse in first-person play: mouse look, and the player's bindings
      // (cfg.key_bindings, PrimeHack's layout by default) for fire, lock-on, missile, moving, jump,
      // morph ball, map, pause, beams, visors (Visor held with a beam key; alone, Combat) and the
      // grapple lasso (Corruption); the wheel picks the next/previous beam (visor with Visor held).
      // They act as the gamepad's buttons, so every dual-stick feature works the same. Menus keep
      // the Wii mapping and the pointer.
      std::uint8_t kbm_beam_ctl = 0;
      std::uint8_t kbm_visor_ctl = 0;
      {
        const bool focused = SDL_GetKeyboardFocus() == window && !vr_on && !cli.smoke_test &&
                             (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0u;
        const bool kbm_play = prime_layout && focused && !menu.is_open() && prime.camera_active();
        if (kbm_play != mouse_captured) {
          SDL_SetWindowRelativeMouseMode(window, kbm_play);
          mouse_captured = kbm_play;
          last_mouse_x = -1.0f; // the pointer waits for the mouse to move again
          last_mouse_y = -1.0f;
          mouse_pointer = false;
        }
        if (wheel_step != 0 && mpt::platform::now_ns() > wheel_until_ns) {
          wheel_step = 0;
        }
        if (kbm_play) {
          // The player's bindings (F1 > Controls > Keyboard & Mouse).
          using KA = mpt::config::KeyAction;
          key_bindings.update(cfg.key_bindings);
          const bool* keys = SDL_GetKeyboardState(nullptr);
          const SDL_MouseButtonFlags mb = SDL_GetMouseState(nullptr, nullptr);
          const bool alt = (SDL_GetModState() & SDL_KMOD_ALT) != 0;
          const auto held = [&](KA a) { return key_bindings.down(a, keys, mb); };
          pad_buttons |= held(KA::Fire) ? pm::kRt : 0u;
          pad_buttons |= held(KA::LockOn) ? pm::kLt : 0u;
          pad_buttons |= held(KA::Missile) ? pm::kRb : 0u;
          pad_buttons |= held(KA::Jump) ? pm::kA : 0u;
          pad_buttons |= held(KA::MorphBall) ? pm::kX : 0u;
          pad_buttons |= held(KA::Map) && !alt ? pm::kBack : 0u; // not Alt + Tab
          pad_buttons |= held(KA::Pause) ? pm::kStart : 0u;
          if (prime_mp3) {
            pad_buttons |= held(KA::Grapple) ? pm::kY : 0u;
          }
          const float kx = (held(KA::MoveRight) ? 1.0f : 0.0f) - (held(KA::MoveLeft) ? 1.0f : 0.0f);
          const float ky = (held(KA::MoveBack) ? 1.0f : 0.0f) - (held(KA::MoveForward) ? 1.0f : 0.0f);
          if (kx != 0.0f || ky != 0.0f) {
            const float n = std::sqrt(kx * kx + ky * ky);
            pad.left_stick = {kx / n, ky / n}; // SDL stick Y grows downward
          }
          // Control order (PrimeControlInput): beams Power, Wave, Ice, Plasma (MP2: Power, Dark,
          // Light, Annihilator); visors Combat, Scan, Thermal, X-Ray (MP2: Combat, Scan, Dark, Echo;
          // MP3: Combat, Scan, Command, X-Ray). Bits 4/5 are next/previous.
          const bool e = held(KA::Visor);
          std::uint8_t digits = 0;
          digits |= held(KA::Beam1) ? 0x1u : 0u;
          digits |= held(KA::Beam2) ? 0x2u : 0u;
          digits |= held(KA::Beam3) ? 0x4u : 0u;
          digits |= held(KA::Beam4) ? 0x8u : 0u;
          const std::uint8_t wheel = wheel_step > 0 ? 0x10u : wheel_step < 0 ? 0x20u : 0u;
          if (e) {
            kbm_visor_ctl = static_cast<std::uint8_t>(digits | wheel | (digits == 0u && wheel == 0u ? 0x1u : 0u));
          } else {
            kbm_beam_ctl = static_cast<std::uint8_t>(digits | wheel);
          }
        }
      }
      {
        mpt::rt::PrimeControlSettings ps{prime_layout, cfg.camera_sensitivity, cfg.invert_x, cfg.invert_y};
        ps.mouse_sensitivity = cfg.mouse_sensitivity;
        ps.vr = vr_on || vr_preview; // the head turns the camera
        if (ps.vr) {
          // Widen the game camera's vertical view to cover the eyes' (PrimeHack's FOV setting), so
          // less of each eye is left black around the picture. The game's view is symmetric, so it
          // takes the larger of up and down.
          float half = 0.0f;
          for (std::size_t e = 0; e < 2u; ++e) {
            const auto& f = vr_on ? vr_frame.eye_fov[e] : vr_preview_targets[e].fov;
            half = std::max({half, f[2], -f[3]});
          }
          if (half > 0.0f) {
            ps.fov = std::clamp(2.0f * std::atan(half) * 57.29578f, 55.0f, 150.0f);
          }
        }
        prime.set_settings(ps);
      }
      {
        // Icons follow the controller in use and the layout the buttons are on right now.
        const bool use_pad = input.has_active_controller() &&
                             (input.last_input_was_gamepad() || cfg.button_prompt_style != mpt::config::ButtonPromptStyle::Auto);
        const bool icons_on = cfg.button_prompt_style != mpt::config::ButtonPromptStyle::Wii &&
                              (use_pad || cfg.button_prompt_style != mpt::config::ButtonPromptStyle::Auto);
        const auto fam = mpt::input::resolve_prompt_family(
            cfg.button_prompt_style,
            input.has_active_controller() ? input.active_controller().family : mpt::input::ControllerFamily::Generic);
        const auto pfam = fam == mpt::input::ControllerFamily::PlayStation ? mpt::texpack::PromptFamily::PlayStation
                          : fam == mpt::input::ControllerFamily::Nintendo  ? mpt::texpack::PromptFamily::Nintendo
                                                                           : mpt::texpack::PromptFamily::Xbox;
        const auto pmap = prime_layout ? mpt::texpack::prime_prompt_map(prime.menu_active())
                                       : mpt::texpack::standard_prompt_map();
        static bool icons_were_on = false;
        bool changed = button_prompts.set_mapping(pfam, pmap);
        if (icons_on != icons_were_on) {
          icons_were_on = icons_on;
          button_prompts.set_enabled(icons_on);
          changed = true;
        }
        if (changed && button_prompts.ready()) {
          gx_fifo.request_replacement_refresh();
        }
      }
      {
        // Menus move the pointer with the right stick (PrimeHack's menu cursor): the Trilogy menu,
        // and Metroid Prime menus with the dual-stick layout. Elsewhere the stick places it.
        static std::uint64_t pointer_ns = 0;
        const std::uint64_t t = mpt::platform::now_ns();
        const float dt = pointer_ns == 0u ? 0.0f
                                          : std::min(static_cast<float>(t - pointer_ns) * 1e-9f, 0.05f);
        pointer_ns = t;
        const bool menu_pointer = game_module == "fe" || (prime_layout && prime.menu_active());
        constexpr float kCursorUnitsPerSecond = 1.6f;
        wpad_input.set_pointer_motion(menu_pointer, kCursorUnitsPerSecond * cfg.cursor_speed, dt);
      }
      // SDL stick Y grows downward; WpadHle expects positive = up.
      mpt::rt::PrimeControlInput look{};
      if (prime_layout) {
        // Metroid Prime 3: Y throws and pulls the grapple lasso (PrimeHack's grapple bind) in play.
        const bool in_play = !menu.is_open() && !prime.menu_active();
        const bool grapple = prime_mp3 && in_play && (pad_buttons & pm::kY) != 0u;
        const std::uint32_t game_buttons =
            menu.is_open() ? 0u : (prime_mp3 && in_play ? pad_buttons & ~pm::kY : pad_buttons);
        const auto ctl = wpad_input.update_from_gamepad_prime(
            pad.left_stick.x, -pad.left_stick.y, pad.right_stick.x, -pad.right_stick.y, game_buttons,
            prime.menu_active(), prime.camera_active());
        if (!menu.is_open()) {
          look.look_x = pad.right_stick.x;
          look.look_y = -pad.right_stick.y;
          look.recentre_pitch = ctl.recentre_pitch;
          look.beam_ctl = static_cast<std::uint8_t>(ctl.beam_ctl | kbm_beam_ctl);
          look.visor_ctl = static_cast<std::uint8_t>(ctl.visor_ctl | kbm_visor_ctl);
          look.mouse_x = mouse_look_x;
          look.mouse_y = mouse_look_y;
          look.grapple = grapple;
          look.jump = in_play && (pad_buttons & pm::kA) != 0u;
          look.forward_back = std::abs(pad.left_stick.y) > 0.5f;
        }
      } else {
        wpad_input.update_from_gamepad(pad.left_stick.x, -pad.left_stick.y, pad.right_stick.x,
                                       -pad.right_stick.y, menu.is_open() ? 0u : pad_buttons, true);
      }
      // Keyboard/mouse fallback: Enter/Space/left click = A, Backspace/right click = B,
      // arrows = D-pad, Esc/H = HOME, 1/2, =/- = Plus/Minus, WASD = Nunchuk stick,
      // Shift = C, Ctrl = Z, mouse = IR pointer.
      if (!menu.is_open()) {
        mpt::rt::WpadKeyboardMouse km{};
        if (SDL_GetKeyboardFocus() == window && mouse_captured) {
          // First-person play: the keys act as the gamepad (above); Esc / H still go Home and
          // = / - are still Plus / Minus.
          const bool* keys = SDL_GetKeyboardState(nullptr);
          km.plus = keys[SDL_SCANCODE_EQUALS] || keys[SDL_SCANCODE_KP_PLUS];
          km.minus = keys[SDL_SCANCODE_MINUS] || keys[SDL_SCANCODE_KP_MINUS];
          km.home = keys[SDL_SCANCODE_ESCAPE] || keys[SDL_SCANCODE_H];
        } else if (SDL_GetKeyboardFocus() == window) {
          const bool* keys = SDL_GetKeyboardState(nullptr);
          const bool alt = (SDL_GetModState() & SDL_KMOD_ALT) != 0;
          km.a = (keys[SDL_SCANCODE_RETURN] && !alt) || keys[SDL_SCANCODE_SPACE];
          km.b = keys[SDL_SCANCODE_BACKSPACE];
          km.one = keys[SDL_SCANCODE_1];
          km.two = keys[SDL_SCANCODE_2];
          km.plus = keys[SDL_SCANCODE_EQUALS] || keys[SDL_SCANCODE_KP_PLUS];
          km.minus = keys[SDL_SCANCODE_MINUS] || keys[SDL_SCANCODE_KP_MINUS];
          km.home = keys[SDL_SCANCODE_ESCAPE] || keys[SDL_SCANCODE_H];
          km.up = keys[SDL_SCANCODE_UP];
          km.down = keys[SDL_SCANCODE_DOWN];
          km.left = keys[SDL_SCANCODE_LEFT];
          km.right = keys[SDL_SCANCODE_RIGHT];
          km.c = keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT];
          km.z = keys[SDL_SCANCODE_LCTRL] || keys[SDL_SCANCODE_RCTRL];
          km.stick_x = (keys[SDL_SCANCODE_D] ? 1.0f : 0.0f) - (keys[SDL_SCANCODE_A] ? 1.0f : 0.0f);
          km.stick_y = (keys[SDL_SCANCODE_W] ? 1.0f : 0.0f) - (keys[SDL_SCANCODE_S] ? 1.0f : 0.0f);
        }
        if (SDL_GetMouseFocus() == window && !mouse_captured) {
          float mx = 0.0f;
          float my = 0.0f;
          const SDL_MouseButtonFlags mb = SDL_GetMouseState(&mx, &my);
          int ww = 0;
          int wh = 0;
          SDL_GetWindowSize(window, &ww, &wh);
          // The frame's area inside the window (side bars excluded), from pixels to window units.
          int pw = 0;
          int ph = 0;
          SDL_GetWindowSizeInPixels(window, &pw, &ph);
          const auto dr = gx_renderer.display_rect();
          const float px_scale = pw > 0 && ww > 0 ? static_cast<float>(ww) / static_cast<float>(pw) : 1.0f;
          const float fx = dr[2] > 0.0f ? dr[0] * px_scale : 0.0f;
          const float fy = dr[3] > 0.0f ? dr[1] * px_scale : 0.0f;
          const float fw = dr[2] > 0.0f ? dr[2] * px_scale : static_cast<float>(ww);
          const float fh = dr[3] > 0.0f ? dr[3] * px_scale : static_cast<float>(wh);
          const bool moved = mx != last_mouse_x || my != last_mouse_y;
          last_mouse_x = mx;
          last_mouse_y = my;
          if (moved || (mb & (SDL_BUTTON_LMASK | SDL_BUTTON_RMASK)) != 0u) {
            mouse_pointer = true;
          }
          if (pad.right_stick.x != 0.0f || pad.right_stick.y != 0.0f) {
            mouse_pointer = false;
          }
          if (mouse_pointer && fw > 0.0f && fh > 0.0f && mx >= fx && my >= fy && mx < fx + fw && my < fy + fh) {
            km.pointer_valid = true;
            km.pointer_x = (mx - fx) / fw * 2.0f - 1.0f;
            km.pointer_y = 1.0f - (my - fy) / fh * 2.0f;
            km.a = km.a || (mb & SDL_BUTTON_LMASK) != 0u;
            km.b = km.b || (mb & SDL_BUTTON_RMASK) != 0u;
          }
        }
        if (cli.wpad_ir || !cli.wpad_script.empty()) {
          // Scripted pointer (headless smoke runs): --wpad-ir, then --wpad-script steps by guest frame.
          float px = cli.wpad_ir_x;
          float py = cli.wpad_ir_y;
          float sx = 0.0f;
          float sy = 0.0f;
          float lx = 0.0f;
          float ly = 0.0f;
          bool scripted_look = false;
          std::uint16_t held = 0;
          const std::uint64_t guest_frame = guest_xfb_copies.load(std::memory_order_relaxed);
          const std::uint64_t presses = mpt::rt::SdkHleManager::wpad_pulse_presses();
          if (cli.wpad_pulse && cli.wpad_pulse_until != 0u && guest_frame >= cli.wpad_pulse_until) {
            mpt::rt::SdkHleManager::set_wpad_forced_buttons(0u, false); // release, not hold
          }
          for (const auto& step : cli.wpad_script) {
            if (!step.by_texture && (step.by_press ? presses > step.frame : step.frame <= guest_frame)) {
              if (step.has_buttons) {
                held = step.buttons;
              }
              if (step.look) {
                lx = step.x;
                ly = step.y;
                scripted_look = true;
                continue;
              }
              (step.stick ? sx : px) = step.x;
              (step.stick ? sy : py) = step.y;
            }
          }
          if (sx != 0.0f || sy != 0.0f) {
            km.stick_x = sx;
            km.stick_y = sy;
          }
          namespace wb = mpt::rt::wpad_btn;
          km.a = km.a || (held & wb::kA) != 0u;
          km.b = km.b || (held & wb::kB) != 0u;
          km.one = km.one || (held & wb::kOne) != 0u;
          km.two = km.two || (held & wb::kTwo) != 0u;
          km.plus = km.plus || (held & wb::kPlus) != 0u;
          km.minus = km.minus || (held & wb::kMinus) != 0u;
          km.up = km.up || (held & wb::kUp) != 0u;
          km.down = km.down || (held & wb::kDown) != 0u;
          km.left = km.left || (held & wb::kLeft) != 0u;
          km.right = km.right || (held & wb::kRight) != 0u;
          km.pointer_valid = true;
          km.pointer_x = px;
          km.pointer_y = py;
          if (scripted_look && prime_layout) {
            look.look_x = lx;
            look.look_y = ly;
          }
        }
        if (vr_frame.controllers.aim_valid) {
          // VR: the right controller points like a Wii Remote. Menus, cutscenes and the Morph Ball
          // are on a screen ahead (where the ray meets it); first-person pointer scenes (the MP3
          // cockpit, scan pointers) take where it points within the view. Off-screen leaves the
          // stick pointer.
          const auto tag = gx_renderer.drawn_tag();
          const auto fov = gx_renderer.drawn_fov();
          float u = 0.0f;
          float v = 0.0f;
          bool hit = false;
          if (tag[2] > 0.5f) {
            hit = vr_frame.head_valid && !prime.camera_active() &&
                  mpt::vr::aim_in_view(vr_frame.controllers.aim, vr_frame.head, fov, u, v);
          } else {
            hit = mpt::vr::aim_on_screen(vr_frame.controllers.aim, mpt::vr::kScreenDistance, mpt::vr::kScreenWidth,
                                         mpt::vr::kScreenWidth / mpt::vr::screen_aspect(fov), u, v);
          }
          if (hit && std::abs(u) <= 1.0f && std::abs(v) <= 1.0f) {
            km.pointer_valid = true;
            km.pointer_x = u;
            km.pointer_y = v;
          }
        }
        wpad_input.apply_keyboard_mouse(km);
      }
      if (prime_layout && vr_frame.head_valid) {
        look.head_valid = true;
        look.head_yaw = vr_frame.head_yaw;
        look.head_pitch = vr_frame.head_pitch;
        look.turn = vr_turn;
      }
      if (prime_layout) {
        if (prime_mp3 && !menu.is_open()) {
          // The motion controls use the same movement input as the virtual Nunchuk.
          look.move_x = static_cast<float>(wpad_input.state().stick_x) / 127.0f;
          look.move_y = static_cast<float>(wpad_input.state().stick_y) / 127.0f;
        }
        prime.publish_input(look);
      }
      mpt::rt::SdkHleManager::publish_wpad_input(wpad_input);
      if (!guest_end_logged && guest_finished.load(std::memory_order_acquire)) {
        guest_end_logged = true;
        MPT_LOG_WARN(mpt::diag::LogCategory::OS, "Guest halted: '{}' (calls={})",
                     dispatcher.halt_reason(), dispatcher.total_calls());
        if (mpt::rt::SdkHleManager::exec_request().requested && !cli.smoke_test) {
          running = false; // OSExec: reboot into the requested game below
        }
      }
    }

    // Present once per new guest frame, once the converter thread has built it (even pacing on
    // variable-refresh displays, no duplicate redraws). Time out so the UI keeps running while the
    // guest is idle; smoke tests keep a fixed host-frame count.
    // Off in VR: every headset refresh is drawn with the newest head pose instead.
    gx_renderer.set_smooth_motion((cfg.smooth_motion || cli.smooth_motion) && !vr_on && !vr_preview);
    gx_renderer.set_capture_interpolated(cli.smooth_capture);
    if (gx_renderer.smooth_motion()) {
      const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
      if (mode != nullptr && mode->refresh_rate > 1.0f) {
        gx_renderer.set_display_period_ns(1e9 / static_cast<double>(mode->refresh_rate));
      }
    }
    // VR: no waiting for the next guest frame: xrWaitFrame paces the loop at the headset's rate and
    // a refresh without a new frame draws the last one again (waiting here lost headset frames).
    if (run_guest && !cli.smoke_test && !menu.is_open() && !gx_renderer.smooth_pending() && !vr_on) {
      const std::uint64_t deadline = mpt::platform::now_ns() + 50'000'000u;
      while (gx_renderer.ready_frames() == 0u && !guest_finished.load(std::memory_order_acquire) &&
             mpt::platform::now_ns() < deadline) {
        mpt::platform::sleep_until_ns(mpt::platform::now_ns() + 250'000u);
      }
    }
    if (cfg.texture_packs != texture_packs_on) {
      texture_packs_on = cfg.texture_packs;
      texture_packs.set_enabled(texture_packs_on);
      gx_fifo.request_replacement_refresh();
    }
    mpt::diag::FrameStats stats = timer.stats();
    {
      // Game frame rate: finished guest frames (XFB copies) over half-second windows.
      static std::uint64_t fps_t0 = 0;
      static std::uint64_t fps_c0 = 0;
      static double game_fps = -1.0;
      const std::uint64_t t = mpt::platform::now_ns();
      const std::uint64_t c = guest_xfb_copies.load(std::memory_order_relaxed);
      if (fps_t0 == 0u) {
        fps_t0 = t;
        fps_c0 = c;
      } else if (t - fps_t0 >= 500'000'000u) {
        game_fps = run_guest ? static_cast<double>(c - fps_c0) * 1e9 / static_cast<double>(t - fps_t0) : -1.0;
        fps_t0 = t;
        fps_c0 = c;
      }
      stats.game_fps = game_fps;
    }
    if (vr_frame.render) {
      // Each eye sees the frame from its own pose, relative to the camera the game drew it with
      // (GxFrameSnapshot::host_tag). Outside first-person play the frame goes on a screen.
      const mpt::vr::VrFrame vf = vr_frame;
      std::array<mpt::vk::GxVulkanRenderer::EyeTarget, 2> targets = vr_preview_targets;
      if (!vr_preview) {
        for (std::size_t e = 0; e < 2u; ++e) {
          const auto& im = vf.images[e];
          targets[e] = {im.image, im.view, im.format, im.width, im.height, vf.eye_fov[e]};
        }
      }
      gx_renderer.set_stereo(2u, targets, [vf](const std::array<float, 4>& tag, std::array<std::array<float, 16>, 2>& eye) {
        if (tag[2] < 0.5f) {
          return; // virtual screen: both eyes get the game's own view
        }
        for (std::size_t e = 0; e < 2u; ++e) {
          eye[e] = mpt::vr::eye_view_matrix(vf.eyes[e], vf.head.position, tag[0], tag[1], 1.0f);
        }
      });
    } else if (vr_on || vr_preview) {
      gx_renderer.set_stereo(0u, {}, {});
    }
    const bool frame_ok = vk.render_frame(
        [&](VkCommandBuffer cmd, std::uint32_t slot) { gx_renderer.prepare(cmd, slot); },
        [&](VkCommandBuffer cmd, VkExtent2D extent) {
      if (cli.rescale_to > 0 && guest_xfb_copies.load(std::memory_order_relaxed) >= cli.rescale_at) {
        cfg.internal_resolution = cli.rescale_to;
      }
      gx_renderer.set_internal_scale(static_cast<std::uint32_t>(cfg.internal_resolution));
      gx_renderer.set_display_aspect(cfg.aspect_ratio == mpt::config::AspectRatio::Stretch
                                         ? 0.0f
                                         : (boot_widescreen ? 16.0f / 9.0f : 4.0f / 3.0f));
      gx_renderer.render(cmd, extent);
      menu.render(cmd, extent, cfg, config_path, vk, input, stats);
    });

    if (vr_frame_begun) {
      mpt::vr::VrSubmit submit;
      submit.first_person = gx_renderer.drawn_tag()[2] > 0.5f;
      submit.fov = gx_renderer.drawn_fov();
      vr.end_frame(submit);
    }
    if (!frame_ok) {
      MPT_LOG_ERROR(mpt::diag::LogCategory::Vulkan, "render_frame returned false; exiting.");
      break;
    }

    const std::uint64_t now = mpt::platform::now_ns();
    timer.record_frame(now - last_ns);
    last_ns = now;
    ++rendered_frames;
    if (cli.hidden_run > 0u && static_cast<std::uint64_t>(rendered_frames) >= cli.hidden_run) {
      running = false;
    }
    if (cli.report_at > 0 && (rendered_frames == cli.report_at ||
                              (cli.report_every > 0 && rendered_frames > cli.report_at &&
                               (rendered_frames - cli.report_at) % cli.report_every == 0))) {
      start_report();
    }
    // The renderer captures the next guest frame it draws; wait for it (up to ~4 s of host frames).
    mpt::gx::GxRasterImage shot;
    if (report_gpu_frame >= 0 && rendered_frames >= report_gpu_frame &&
        (gx_renderer.take_capture(shot.rgb, shot.width, shot.height) || rendered_frames >= report_gpu_frame + 240)) {
      report_gpu_frame = -1;
      if (shot.width != 0u) {
        mpt::gx::write_ppm((report_gpu_dir / "gpu.ppm").string(), shot);
      }
      MPT_LOG_INFO(mpt::diag::LogCategory::Core, "Report: GPU image {}x{} -> '{}'", shot.width, shot.height,
                   report_gpu_dir.string());
      std::error_code ec;
      std::filesystem::copy_file(log_path, report_gpu_dir / "zebes.log",
                                 std::filesystem::copy_options::overwrite_existing, ec);
    }

    // --screenshot-every: smoke tests and hidden runs.
    if (!cli.screenshot.empty() && cli.screenshot_every > 0 && (cli.smoke_test || cli.hidden_run != 0u) &&
        guest_xfb_copies.load(std::memory_order_relaxed) >= cli.screenshot_from) {
      // Capture requested at frame N is read back at N+3, once its frame slot's fence has signalled.
      if (rendered_frames % cli.screenshot_every == 0) {
        if (vr_preview) {
          gx_renderer.request_stereo_capture();
        } else {
          gx_renderer.request_capture();
        }
      } else if (rendered_frames % cli.screenshot_every == 3) {
        mpt::gx::GxRasterImage shot;
        if (vr_preview ? gx_renderer.take_stereo_capture(shot.rgb, shot.width, shot.height)
                       : gx_renderer.take_capture(shot.rgb, shot.width, shot.height)) {
          std::error_code ec;
          std::filesystem::create_directories(cli.screenshot, ec);
          char name[48];
          std::snprintf(name, sizeof(name), "shot_%06llu.ppm",
                        static_cast<unsigned long long>(guest_xfb_copies.load(std::memory_order_relaxed)));
          mpt::gx::write_ppm((cli.screenshot / name).string(), shot);
        }
      }
    }
    if (cli.smoke_test) {
      if (rendered_frames == cli.smoke_frames / 2) {
        menu.set_open(false, cfg, config_path);
      }
      if (!cli.screenshot.empty() && cli.screenshot_every == 0 && rendered_frames == cli.smoke_frames - 3) {
        gx_renderer.request_capture();
      }
      if (rendered_frames >= cli.smoke_frames) {
        running = false;
      }
    } else if (!cfg.vsync && ((cfg.frame_rate_limit != mpt::config::FrameRateLimit::Uncapped &&
                                !(run_guest && !menu.is_open())) ||
                               gx_renderer.smooth_pending())) {
      // (Smooth Motion's in-between frames are paced like the menus, at the display's refresh rate.)
      // Frame cap for the shell and menus (60, or the display's refresh rate), on a fixed
      // start-to-start schedule. While the game runs the loop already presents once per guest
      // frame, paced by the guest's own video interrupt (60 a second); capping on top of that (it
      // used to sleep a whole 16.7 ms after each rendered frame) made every frame cost its render
      // time plus 16.7 ms (~40 fps at 4x internal resolution).
      std::uint64_t period = 16'666'667ULL;
      if (cfg.frame_rate_limit == mpt::config::FrameRateLimit::MonitorRefresh || gx_renderer.smooth_pending()) {
        const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
        if (mode != nullptr && mode->refresh_rate > 1.0f) {
          period = static_cast<std::uint64_t>(1e9 / static_cast<double>(mode->refresh_rate));
        }
      }
      static std::uint64_t next_frame_ns = 0;
      next_frame_ns = next_frame_ns + period < last_ns ? last_ns : next_frame_ns + period;
      mpt::platform::sleep_until_ns(next_frame_ns);
    }
  }

  stop_guest();
  if (!cli.screenshot.empty() && cli.screenshot_every == 0) {
    vkDeviceWaitIdle(vk.device());
    mpt::gx::GxRasterImage shot;
    if (gx_renderer.take_capture(shot.rgb, shot.width, shot.height) &&
        mpt::gx::write_ppm(cli.screenshot.string(), shot)) {
      MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "Screenshot {}x{} -> '{}'", shot.width, shot.height,
                   cli.screenshot.string());
    } else {
      MPT_LOG_WARN(mpt::diag::LogCategory::Vulkan, "--screenshot: no GPU frame was captured");
    }
  }
  const std::uint32_t val_errors = vk.validation_error_count();
  MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan,
               "GxVulkan: RenderedFrames={} InterpolatedFrames={} InterpolationCuts={} Draws={} TexturesUploaded={} "
               "EfbCopies={}",
               gx_renderer.rendered_frames(), gx_renderer.interpolated_frames(), gx_renderer.interpolation_cuts(),
               gx_renderer.rendered_draws(), gx_renderer.textures_uploaded(), gx_renderer.efb_copies());
  achievements.shutdown();
  vk.shutdown_imgui_vulkan();
  menu.shutdown();
  gx_renderer.shutdown(vk);
  // The OpenXR swapchains and session live on this Vulkan device: end them before it goes
  // (destroying them afterwards crashed the runtime on the menu's OSExec into a game).
  vr.shutdown();
  vk.shutdown();
  input.shutdown();
  audio.shutdown();
  wav.close(); // before an OSExec reboot opens the same file
  game_mod.unload();
  // An OSExec from the windowed runtime boots the requested game in this window (below); anything
  // else closes it.
  const auto& exec_req = mpt::rt::SdkHleManager::exec_request();
  const bool to_trilogy_menu = menu.trilogy_menu_requested();
  if (!to_trilogy_menu &&
      (!exec_req.requested || cli.smoke_test || mpt::rt::SdkHleManager::module_for_dol(exec_req.dol_name).empty())) {
    host.close();
  }
  // Run-only command-line overrides are not saved.
  if (cli.internal_resolution > 0 || cli.rescale_to > 0) {
    cfg.internal_resolution = saved_cfg.internal_resolution;
  }
  if (cli.aspect_ratio >= 0) {
    cfg.aspect_ratio = saved_cfg.aspect_ratio;
  }
  if (cli.button_prompts >= 0) {
    cfg.button_prompt_style = saved_cfg.button_prompt_style;
  }
  if (cli.texture_packs >= 0) {
    cfg.texture_packs = saved_cfg.texture_packs;
  }
  if (cli.dual_stick >= 0) {
    cfg.dual_stick_controls = saved_cfg.dual_stick_controls;
  }
  mpt::config::save_config(config_path, cfg);

  if (texture_packs.size() != 0u) {
    MPT_LOG_INFO(mpt::diag::LogCategory::Vulkan, "Texture packs: {} guest textures replaced this run",
                 gx_fifo.stats().textures_replaced);
  }
  MPT_LOG_INFO(mpt::diag::LogCategory::Core,
               "Shutdown clean. Frames={}, GuestXfbCopies={}, VulkanValidationErrors={}",
               rendered_frames, guest_xfb_copies.load(std::memory_order_relaxed), val_errors);
  if (cli.smoke_test && run_guest) {
    std::printf("SmokeGuest: Frames=%d GuestXfbCopies=%llu GuestCalls=%llu MissingTargets=%zu\n",
                rendered_frames,
                static_cast<unsigned long long>(guest_xfb_copies.load(std::memory_order_relaxed)),
                static_cast<unsigned long long>(dispatcher.total_calls()),
                dispatcher.missing_target_count());
  }
  mpt::diag::shutdown_logging();

  if (cli.smoke_test && (rendered_frames < cli.smoke_frames || val_errors > 0)) {
    return 1;
  }
  if (to_trilogy_menu) {
    // Boot the Trilogy menu (no hand-off), keeping every other option.
    host.next_args.clear();
    host.next_args.push_back(argv[0]);
    for (int i = 1; i < argc; ++i) {
      if ((std::strcmp(argv[i], "--game") == 0 || std::strcmp(argv[i], "--exec-handoff") == 0) && i + 1 < argc) {
        ++i;
        continue;
      }
      host.next_args.emplace_back(argv[i]);
    }
    host.next_args.emplace_back("--game");
    host.next_args.emplace_back("fe");
    mpt::rt::SdkHleManager::reset_exec_request();
    return kRebootSession;
  }
  if (const auto& exec = mpt::rt::SdkHleManager::exec_request(); exec.requested && !cli.smoke_test) {
    const std::string mod = mpt::rt::SdkHleManager::module_for_dol(exec.dol_name);
    std::string herr;
    if (mod.empty() || !mpt::rt::SdkHleManager::save_exec_request(exec, exec_handoff_path, &herr)) {
      std::fprintf(stderr, "OSExec reboot into '%s' failed: %s\n", exec.dol_name.c_str(), herr.c_str());
      host.close();
      return 1;
    }
    // Boot the requested game in this process and window, as the console reboots (main() below).
    host.next_args = exec_relaunch_args(argc, argv, mod, exec_handoff_path);
    mpt::rt::SdkHleManager::reset_exec_request();
    return kRebootSession;
  }
  return 0;
}

} // namespace

int main(int argc, char** argv) {
  HostSession host;
  int rc = run_session(argc, argv, host);
  while (rc == kRebootSession) {
    const std::vector<std::string> args = std::move(host.next_args);
    std::vector<char*> ptrs;
    ptrs.reserve(args.size() + 1u);
    for (const std::string& a : args) {
      ptrs.push_back(const_cast<char*>(a.c_str()));
    }
    ptrs.push_back(nullptr);
    // State a new process would start without: the Wii Remote emulation and the guest thread table.
    mpt::rt::SdkHleManager::reset_wpad_emulation();
    mpt::rt::GuestThreadSwitcher::instance().reset();
    rc = run_session(static_cast<int>(args.size()), ptrs.data(), host);
  }
  host.close();
  return rc;
}
