#include "mpt/disc/dol_image.hpp"
#include "mpt/disc/rso_image.hpp"
#include "mpt/disc/static_module.hpp"
#include "mpt/recomp/analyzer.hpp"
#include "mpt/recomp/emitter.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

namespace {

std::uint32_t parse_hex(const char* s) {
  return static_cast<std::uint32_t>(std::strtoul(s, nullptr, 16));
}

} // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr,
                 "Usage: mpt_recomp <input.dol> [--rso <fake_base_hex>] [--sel <selfile.sel>] [--census] [--analyze] [--all] [--func <hex>] [--out <dir>] [--prefix <name>] [--gamelib-id <id>] [--limit <n>]\n");
    return 2;
  }

  const std::filesystem::path dol_path = argv[1];
  bool do_census = false;
  bool do_analyze = false;
  bool do_all = false;
  bool rso_mode = false;
  std::uint32_t rso_fake_base = 0;
  std::filesystem::path sel_path;
  mpt::recomp::EmitOptions opts{};

  for (int i = 2; i < argc; ++i) {
    if (std::strcmp(argv[i], "--census") == 0) {
      do_census = true;
    } else if (std::strcmp(argv[i], "--analyze") == 0) {
      do_analyze = true;
    } else if (std::strcmp(argv[i], "--all") == 0) {
      do_all = true;
    } else if (std::strcmp(argv[i], "--rso") == 0 && i + 1 < argc) {
      rso_mode = true;
      rso_fake_base = parse_hex(argv[++i]);
    } else if (std::strcmp(argv[i], "--sel") == 0 && i + 1 < argc) {
      sel_path = argv[++i];
    } else if (std::strcmp(argv[i], "--func") == 0 && i + 1 < argc) {
      opts.single_func_addr = parse_hex(argv[++i]);
    } else if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
      opts.output_dir = argv[++i];
    } else if (std::strcmp(argv[i], "--prefix") == 0 && i + 1 < argc) {
      opts.module_prefix = argv[++i];
    } else if (std::strcmp(argv[i], "--gamelib-id") == 0 && i + 1 < argc) {
      opts.gamelib_id = argv[++i];
    } else if ((std::strcmp(argv[i], "--limit") == 0 || std::strcmp(argv[i], "--max-funcs") == 0) &&
               i + 1 < argc) {
      opts.max_functions = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
      do_all = true;
    } else {
      std::fprintf(stderr, "Unknown argument: %s\n", argv[i]);
      return 2;
    }
  }

  std::ifstream f(dol_path, std::ios::binary | std::ios::ate);
  if (!f.is_open()) {
    std::fprintf(stderr, "Failed to open DOL: %s\n", dol_path.string().c_str());
    return 1;
  }
  const auto sz = static_cast<std::size_t>(f.tellg());
  f.seekg(0);
  std::vector<std::uint8_t> dol_bytes(sz);
  f.read(reinterpret_cast<char*>(dol_bytes.data()), static_cast<std::streamsize>(sz));

  std::string err;
  mpt::recomp::AnalysisResult analysis;
  if (rso_mode) {
    mpt::disc::RsoImage rso;
    if (!rso.parse(dol_bytes, &err)) {
      std::fprintf(stderr, "RSO parse failed: %s\n", err.c_str());
      return 1;
    }
    analysis = mpt::recomp::analyze_rso(rso, dol_bytes, rso_fake_base);
    std::printf("RSO: %s fake_base=0x%08X relocation_sites=%zu\n", rso.name().c_str(), rso_fake_base,
                analysis.reloc.sites.size());
  } else {
    mpt::disc::DolImage dol;
    if (!dol.parse(dol_bytes, &err)) {
      std::fprintf(stderr, "DOL parse failed: %s\n", err.c_str());
      return 1;
    }
    // Static module symbol table (`selfile.sel`): exports are section-relative, with RSO section k
    // (1-based) naming the k-th DOL text section.
    std::vector<std::uint32_t> seeds;
    if (!sel_path.empty()) {
      const auto symbols = mpt::disc::load_static_module_text_symbols(sel_path, dol, &err);
      if (symbols.empty()) {
        std::fprintf(stderr, "SEL load failed: %s\n", err.c_str());
        return 1;
      }
      for (const auto& [name, addr] : symbols) {
        seeds.push_back(addr);
      }
      std::sort(seeds.begin(), seeds.end());
      std::printf("SEL: %zu text seeds\n", seeds.size());
    }
    analysis = mpt::recomp::analyze_dol(dol, dol_bytes, seeds);
  }
  const auto& c = analysis.census;

  if (do_census || do_analyze) {
    const std::uint64_t non_zero = c.decoded_insns + c.unknown_words;
    const double pct = non_zero > 0 ? (100.0 * static_cast<double>(c.decoded_insns) / static_cast<double>(non_zero)) : 0.0;
    std::printf("DOL: %s (entry=0x%08X)\n", dol_path.filename().string().c_str(), analysis.entry_point);
    std::printf("  Words: %llu total | %llu decoded (%.4f%% of non-zero) | %llu zero-pad | %llu unknown\n",
                static_cast<unsigned long long>(c.total_words),
                static_cast<unsigned long long>(c.decoded_insns),
                pct,
                static_cast<unsigned long long>(c.zero_padding_words),
                static_cast<unsigned long long>(c.unknown_words));
    std::printf("  Paired Singles (op4): %llu | Quantized (psq_*): %llu | Branches: %llu\n",
                static_cast<unsigned long long>(c.paired_single_insns),
                static_cast<unsigned long long>(c.psq_insns),
                static_cast<unsigned long long>(c.branch_insns));
    std::printf("  Functions discovered: %zu\n", analysis.functions.size());
    if (!c.unknown_samples.empty()) {
      std::printf("  First unknown word samples:\n");
      for (std::size_t i = 0; i < std::min<std::size_t>(16, c.unknown_samples.size()); ++i) {
        const auto& u = c.unknown_samples[i];
        std::printf("    0x%08X: 0x%08X (op=%u xo=%u)\n", u.address, u.raw, u.primary, u.xo);
      }
    }
  }

  if (do_all || opts.single_func_addr != 0) {
    if (opts.output_dir.empty()) {
      std::fprintf(stderr, "--out <dir> is required for code emission.\n");
      return 2;
    }
    mpt::recomp::EmitStats stats{};
    opts.patches = mpt::recomp::code_patches_for(opts.module_prefix);
    if (!mpt::recomp::emit_cpp_module(analysis, opts, stats, &err)) {
      std::fprintf(stderr, "Emit failed: %s\n", err.c_str());
      return 1;
    }
    std::printf("Emitted %zu functions across %zu chunk(s) to %s (fallback_insns=%zu)\n",
                stats.emitted_functions, stats.chunk_files,
                opts.output_dir.string().c_str(), stats.fallback_insns);
    if (!opts.patches.empty()) {
      std::printf("Code patches: %zu applied, %zu rejected\n", stats.patches_applied, stats.patches_rejected);
    }
  }

  return 0;
}
