#pragma once

#include "mpt/disc/dol_image.hpp"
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

struct AnalysisResult {
  std::uint32_t entry_point = 0;
  std::vector<TextSectionData> text_sections;
  std::vector<FunctionInfo> functions;
  std::unordered_map<std::uint32_t, std::size_t> addr_to_func_index;
  CensusReport census;

  bool is_in_text(std::uint32_t addr) const noexcept;
  std::optional<std::uint32_t> read_word(std::uint32_t addr) const noexcept;
  const FunctionInfo* find_function(std::uint32_t addr) const noexcept;
};

AnalysisResult analyze_dol(const mpt::disc::DolImage& dol,
                           std::span<const std::uint8_t> dol_bytes);

} // namespace mpt::recomp
