#include "gamelib_loader.hpp"

#include "mpt/config/config.hpp"
#include "mpt/diagnostics/frame_timer.hpp"
#include "mpt/diagnostics/log.hpp"
#include "mpt/gfx/vulkan/vk_context.hpp"
#include "mpt/input/input_manager.hpp"
#include "mpt/memory/guest_memory.hpp"
#include "mpt/platform/platform.hpp"
#include "mpt/runtime/dispatch.hpp"
#include "mpt/runtime/os_hle.hpp"
#include "mpt/runtime/ppc_context.hpp"
#include "mpt/ui/config_menu.hpp"

#include <SDL3/SDL.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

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
  bool smoke_test = false;
  bool version = false;
  int smoke_frames = 8;
  std::filesystem::path data_dir;
  std::string game_module = "fe";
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
    } else if (std::strcmp(argv[i], "--smoke-test") == 0) {
      opts.smoke_test = true;
    } else if (std::strcmp(argv[i], "--version") == 0) {
      opts.version = true;
    } else if (std::strcmp(argv[i], "--data") == 0 && i + 1 < argc) {
      opts.data_dir = argv[++i];
    } else if (std::strcmp(argv[i], "--game") == 0 && i + 1 < argc) {
      opts.game_module = argv[++i];
    }
  }
  return opts;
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

} // namespace

int main(int argc, char** argv) {
  const CliOptions cli = parse_cli(argc, argv);
  if (cli.version) {
    std::printf("MetroidPrimeTrilogy %s gamelib=%s gamebuild=%s\n",
                MPT_VERSION, MPT_GAMELIB_ID, MPT_GAMEBUILD_ID);
    return 0;
  }

  if (cli.console || cli.smoke_test) {
    mpt::platform::attach_or_open_console();
  }

  const std::filesystem::path data_dir =
      cli.data_dir.empty() ? mpt::platform::get_user_data_dir() : cli.data_dir;
  const std::filesystem::path log_path = data_dir / "mpt.log";
  const std::filesystem::path config_path = data_dir / "mpt.ini";
  const std::filesystem::path cache_dir = data_dir / "cache";

  mpt::platform::install_crash_handler(data_dir / "mpt_crash.log");

  mpt::config::AppConfig cfg{};
  mpt::config::load_config(config_path, cfg);

  if (cli.verbose) {
    cfg.verbose_logging = true;
    cfg.log_level = static_cast<int>(mpt::diag::LogLevel::Debug);
  }
  if (cli.vk_validation) {
    cfg.vulkan_validation = true;
  }

  mpt::diag::init_logging(
      log_path,
      static_cast<mpt::diag::LogLevel>(cfg.log_level),
      cli.console || cli.smoke_test);

  MPT_LOG_INFO(mpt::diag::LogCategory::Core,
               "Metroid Prime Trilogy Native Runtime {} (gamebuild={}, gamelib={}) starting...",
               MPT_VERSION, MPT_GAMEBUILD_ID, MPT_GAMELIB_ID);

  // Initialize guest memory, dispatcher, and attempt to load the recompiled game module DLL.
  mpt::mem::GuestMemory mem;
  mpt::rt::RuntimeDispatcher dispatcher;
  mpt::rt::WiiOsRuntime os_runtime;
  mpt::rt::PpcContext ppc_ctx;
  os_runtime.init_boot_memory(mem, "R3ME01");

  mpt::app::LoadedGameModule game_mod;
  const std::filesystem::path module_path =
      data_dir / "extracted" / game_module_filename(cli.game_module);
  if (std::filesystem::exists(module_path)) {
    std::string mod_err;
    if (!game_mod.load(module_path, dispatcher, MPT_GAMELIB_ID, &mod_err)) {
      MPT_LOG_FATAL(mpt::diag::LogCategory::Core,
                    "Failed to load game module '{}': {}",
                    module_path.string(), mod_err);
      mpt::diag::shutdown_logging();
      return 20;
    }
    os_runtime.init_context_defaults(ppc_ctx, game_mod.tables()->dol_entry_point);
  } else {
    MPT_LOG_WARN(mpt::diag::LogCategory::Core,
                 "Game module '{}' not found; starting Visor shell only.",
                 module_path.string());
  }

  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_AUDIO)) {
    MPT_LOG_FATAL(mpt::diag::LogCategory::Core, "SDL_Init failed: {}", SDL_GetError());
    mpt::diag::shutdown_logging();
    return 1;
  }

  SDL_WindowFlags win_flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
  if (cli.smoke_test) {
    win_flags |= SDL_WINDOW_HIDDEN;
  }

  SDL_Window* window = SDL_CreateWindow(
      "Metroid Prime Trilogy - Native Recompilation",
      cfg.window_width,
      cfg.window_height,
      win_flags);
  if (!window) {
    MPT_LOG_FATAL(mpt::diag::LogCategory::Core, "SDL_CreateWindow failed: {}", SDL_GetError());
    SDL_Quit();
    mpt::diag::shutdown_logging();
    return 1;
  }

  mpt::input::InputManager input;
  input.init();

  mpt::vk::VkContext vk;
  std::string vk_err;
  if (!vk.init(window, cfg, cache_dir, &vk_err)) {
    MPT_LOG_FATAL(mpt::diag::LogCategory::Vulkan, "Vulkan initialization failed: {}", vk_err);
    input.shutdown();
    SDL_DestroyWindow(window);
    SDL_Quit();
    mpt::diag::shutdown_logging();
    return 1;
  }

  mpt::ui::ConfigMenu menu;
  if (!menu.init(window, vk)) {
    MPT_LOG_FATAL(mpt::diag::LogCategory::UI, "Visor UI initialization failed.");
    vk.shutdown();
    input.shutdown();
    SDL_DestroyWindow(window);
    SDL_Quit();
    mpt::diag::shutdown_logging();
    return 1;
  }

  if (cli.smoke_test) {
    // Exercise the F1 menu overlay open & close during smoke test.
    menu.set_open(true, cfg, config_path);
  }

  mpt::diag::FrameTimer timer;
  std::uint64_t last_ns = mpt::platform::now_ns();
  bool running = true;
  int rendered_frames = 0;

  while (running) {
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
    }

    if (!running) {
      break;
    }

    if (!cli.smoke_test) {
      menu.apply_window_requests(window, cfg, vk);
    }
    input.poll(cfg);

    const mpt::diag::FrameStats stats = timer.stats();
    const bool frame_ok = vk.render_frame([&](VkCommandBuffer cmd, VkExtent2D extent) {
      menu.render(cmd, extent, cfg, config_path, vk, input, stats);
    });

    if (!frame_ok) {
      MPT_LOG_ERROR(mpt::diag::LogCategory::Vulkan, "render_frame returned false; exiting.");
      break;
    }

    const std::uint64_t now = mpt::platform::now_ns();
    timer.record_frame(now - last_ns);
    last_ns = now;
    ++rendered_frames;

    if (cli.smoke_test) {
      if (rendered_frames == cli.smoke_frames / 2) {
        menu.set_open(false, cfg, config_path);
      }
      if (rendered_frames >= cli.smoke_frames) {
        running = false;
      }
    } else if (cfg.frame_rate_limit == mpt::config::FrameRateLimit::Fps60 && !cfg.vsync) {
      mpt::platform::sleep_until_ns(last_ns + 16'666'667ULL);
    }
  }

  const std::uint32_t val_errors = vk.validation_error_count();
  vk.shutdown_imgui_vulkan();
  menu.shutdown();
  vk.shutdown();
  input.shutdown();
  game_mod.unload();
  SDL_DestroyWindow(window);
  SDL_Quit();
  mpt::config::save_config(config_path, cfg);

  MPT_LOG_INFO(mpt::diag::LogCategory::Core,
               "Shutdown clean. Frames={}, VulkanValidationErrors={}",
               rendered_frames, val_errors);
  mpt::diag::shutdown_logging();

  if (cli.smoke_test && (rendered_frames < cli.smoke_frames || val_errors > 0)) {
    return 1;
  }
  return 0;
}
