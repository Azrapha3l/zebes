#include "tool_protocol.hpp"

#include "mpt/config/config.hpp"
#include "mpt/diagnostics/log.hpp"
#include "mpt/gfx/vulkan/vk_context.hpp"
#include "mpt/platform/platform.hpp"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#ifndef MPT_VERSION
#define MPT_VERSION "0.1.0"
#endif
#ifndef MPT_GAMEBUILD_ID
#define MPT_GAMEBUILD_ID "dev"
#endif

namespace {

struct CliOpts {
  std::filesystem::path data_dir;
  bool vk_validation = false;
  bool version = false;
};

CliOpts parse_cli(int argc, char** argv) {
  CliOpts o{};
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--data") == 0 && i + 1 < argc) {
      o.data_dir = argv[++i];
    } else if (std::strcmp(argv[i], "--vk-validation") == 0) {
      o.vk_validation = true;
    } else if (std::strcmp(argv[i], "--version") == 0) {
      o.version = true;
    }
  }
  return o;
}

std::size_t count_warm_recipes(const std::filesystem::path& warm_dir) {
  std::error_code ec;
  if (!std::filesystem::is_directory(warm_dir, ec)) {
    return 0;
  }
  std::size_t count = 0;
  for (const auto& entry : std::filesystem::directory_iterator(warm_dir, ec)) {
    if (entry.is_regular_file()) {
      ++count;
    }
  }
  return count;
}

} // namespace

int main(int argc, char** argv) {
  const CliOpts cli = parse_cli(argc, argv);
  if (cli.version) {
    std::printf("mpt-shaderprep %s gamebuild=%s\n", MPT_VERSION, MPT_GAMEBUILD_ID);
    return 0;
  }

  mpt::proto::emit_protocol("zebes-shaderprep", MPT_VERSION);
  mpt::proto::emit_stage("shaders", "Preparing shaders for the graphics device");

  const std::filesystem::path data_dir =
      cli.data_dir.empty() ? mpt::platform::get_user_data_dir() : cli.data_dir;
  const std::filesystem::path cache_dir = data_dir / "cache";
  const std::filesystem::path config_path = mpt::platform::renamed_data_file(data_dir, "zebes.ini", "mpt.ini");

  std::error_code ec;
  std::filesystem::create_directories(cache_dir, ec);
  mpt::diag::init_logging(data_dir / "logs" / "shaderprep.log", mpt::diag::LogLevel::Info, false);

  mpt::config::AppConfig cfg{};
  mpt::config::load_config(config_path, cfg);
  if (cli.vk_validation) {
    cfg.vulkan_validation = true;
  }

  mpt::proto::emit_progress(0.15, "Opening Vulkan 1.3 device");

  mpt::vk::VkContext vk;
  std::string vk_err;
  if (!vk.init_headless(cfg, cache_dir, &vk_err)) {
    mpt::proto::emit_skip(
        vk_err.empty() ? "No Vulkan 1.3 graphics device available" : vk_err);
    mpt::diag::shutdown_logging();
    return 3;
  }

  const auto* gpu = vk.active_gpu();
  const std::string gpu_name = gpu ? gpu->name : "Unknown GPU";
  const std::string gpu_uuid = gpu ? gpu->uuid_hex : "";

  mpt::proto::emit_progress(0.45, "Checking portable shader & pipeline catalog");
  const auto exe_dir = mpt::platform::get_executable_dir();
  const std::size_t packaged_recipes = count_warm_recipes(exe_dir / "tools" / "shader_catalog" / "warm");
  const std::size_t local_recipes = count_warm_recipes(cache_dir / "warm");

  mpt::proto::emit_progress(0.85, "Saving Vulkan pipeline cache");
  vk.save_pipeline_cache();
  vk.save_pipeline_cache_tag(true);
  const std::uint64_t cache_bytes = vk.pipeline_cache_bytes();

  // Write cache/shaderprep.json
  char json_buf[1024]{};
  std::snprintf(json_buf, sizeof(json_buf),
                "{\n"
                "  \"gamebuild_id\": \"%s\",\n"
                "  \"gpu_name\": \"%s\",\n"
                "  \"gpu_uuid\": \"%s\",\n"
                "  \"vendor_id\": \"0x%04X\",\n"
                "  \"device_id\": \"0x%04X\",\n"
                "  \"packaged_warm_files\": %zu,\n"
                "  \"local_warm_files\": %zu,\n"
                "  \"pipeline_cache_bytes\": %llu\n"
                "}\n",
                MPT_GAMEBUILD_ID,
                gpu_name.c_str(),
                gpu_uuid.c_str(),
                gpu ? gpu->vendor_id : 0u,
                gpu ? gpu->device_id : 0u,
                packaged_recipes,
                local_recipes,
                static_cast<unsigned long long>(cache_bytes));
  const std::string json_str(json_buf);
  std::string write_err;
  if (!mpt::platform::atomic_write_file(
          cache_dir / "shaderprep.json",
          std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(json_str.data()),
                                        json_str.size()),
          &write_err)) {
    mpt::proto::emit_error("Failed to write shaderprep.json: " + write_err);
    vk.shutdown();
    mpt::diag::shutdown_logging();
    return 1;
  }

  vk.shutdown();
  mpt::diag::shutdown_logging();

  mpt::proto::emit_progress(1.0, "Shader preparation complete");
  mpt::proto::emit_info("Prepared Vulkan pipeline cache for " + gpu_name +
                        " (" + std::to_string(cache_bytes) + " bytes)");
  mpt::proto::emit_done();
  return 0;
}
