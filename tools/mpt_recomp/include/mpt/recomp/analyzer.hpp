#pragma once

#include "mpt/disc/dol_image.hpp"
#include "mpt/disc/rso_image.hpp"
#include "mpt/recomp/ppc_decode.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace mpt::recomp {

struct TextSectionData {
  std::uint32_t base_addr = 0;
  std::uint32_t size = 0;
  std::vector<std::uint32_t> words; // host-endian instruction words
};

struct UnknownInsnSample {
  std::uint32_t address = 0;
  std::uint32_t raw = 0;
  std::uint8_t primary = 0;
  std::uint16_t xo = 0;
};

struct CensusReport {
  std::uint64_t total_words = 0;
  std::uint64_t decoded_insns = 0;
  std::uint64_t zero_padding_words = 0;
  std::uint64_t unknown_words = 0;
  std::uint64_t paired_single_insns = 0;
  std::uint64_t psq_insns = 0;
  std::uint64_t branch_insns = 0;
  std::uint64_t switch_table_entries = 0; // jump-table entries kept internal to their function
  std::vector<UnknownInsnSample> unknown_samples;
};

struct SwitchTableInfo {
  std::uint32_t bctr_addr = 0;
  std::uint32_t table_addr = 0;
  std::vector<std::uint32_t> targets;
};

struct FunctionInfo {
  std::uint32_t entry_addr = 0;
  std::uint32_t end_addr = 0; // exclusive
  std::string name;
  std::vector<std::uint32_t> internal_branch_targets;
  std::vector<std::uint32_t> direct_callees;
  std::vector<std::uint32_t> switch_targets;
  std::vector<SwitchTableInfo> switch_tables;
  bool falls_through_to_next = false;
  bool has_indirect_branch = false;
};

// Instruction sites inside a relocatable (RSO) module whose operand is only known once the guest
// RSO linker has patched the module in memory.
enum class RelocSiteKind : std::uint8_t {
  Imm16 = 1,     // ADDR16_LO / ADDR16_HI / ADDR16_HA: read the patched 16-bit immediate at runtime
  ExtBranch = 2, // REL24 to an imported symbol: read the patched branch word at runtime
};

// Position-independent emission of a dynamically linked module. Generated addresses are
// `fake_base + file_offset`; at runtime `bias = link_base - fake_base` is added to every
// module-internal address (sections stay in place relative to the module header).
struct RelocatableModuleInfo {
  bool enabled = false;
  std::uint32_t fake_base = 0;
  std::uint32_t image_size = 0;
  std::uint32_t section_count = 0;
  std::uint32_t name_offset = 0;
  std::string name;
  std::unordered_map<std::uint32_t, RelocSiteKind> sites; // keyed by fake address

  bool contains(std::uint32_t addr) const noexcept {
    return enabled && addr >= fake_base && addr - fake_base < image_size;
  }
};

struct AnalysisResult {
  std::uint32_t entry_point = 0;
  RelocatableModuleInfo reloc;
  std::vector<TextSectionData> text_sections;
  std::vector<FunctionInfo> functions;
  std::unordered_map<std::uint32_t, std::size_t> addr_to_func_index;
  CensusReport census;

  bool is_in_text(std::uint32_t addr) const noexcept;
  std::optional<std::uint32_t> read_word(std::uint32_t addr) const noexcept;
  const FunctionInfo* find_function(std::uint32_t addr) const noexcept;
};

// `seed_starts`: known function entry points (e.g. the static module's `.sel` exports, which
// include leaf functions only ever called from RSO modules).
AnalysisResult analyze_dol(const mpt::disc::DolImage& dol,
                           std::span<const std::uint8_t> dol_bytes,
                           std::span<const std::uint32_t> seed_starts = {});

// Analyzes an `.rso` module's text section at `fake_base + file_offset`. Internal REL24 branches
// are resolved section-relative; imported branches and 16-bit address immediates are recorded in
// `AnalysisResult::reloc.sites` for runtime resolution.
AnalysisResult analyze_rso(const mpt::disc::RsoImage& rso,
                           std::span<const std::uint8_t> rso_bytes,
                           std::uint32_t fake_base);

} // namespace mpt::recomp
