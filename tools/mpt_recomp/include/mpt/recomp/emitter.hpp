#pragma once

#include "mpt/recomp/analyzer.hpp"
#include "mpt/recomp/patches.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace mpt::recomp {

struct EmitOptions {
  std::string module_prefix = "mpt_module";
  std::string gamelib_id = "dev";
  std::filesystem::path output_dir;
  std::size_t functions_per_chunk = 500;
  std::uint32_t single_func_addr = 0; // if non-zero, emit only this function + callees
  std::size_t max_functions = 0;      // 0 = unlimited
  bool emit_comments = true;
  std::vector<CodePatch> patches; // recompile-time code patches (patches.hpp)
};

struct EmitStats {
  std::size_t emitted_functions = 0;
  std::size_t chunk_files = 0;
  std::size_t fallback_insns = 0;
  std::size_t patches_applied = 0;
  std::size_t patches_rejected = 0;
};

bool emit_cpp_module(const AnalysisResult& analysis,
                     const EmitOptions& opts,
                     EmitStats& out_stats,
                     std::string* error_out = nullptr);

} // namespace mpt::recomp
