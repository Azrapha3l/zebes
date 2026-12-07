#include "mpt/recomp/analyzer.hpp"
#include "mpt/memory/endian.hpp"

#include <algorithm>
#include <cstdio>
#include <queue>
#include <set>
#include <unordered_set>

namespace mpt::recomp {
namespace {

bool is_function_return_or_pad(const PpcInsn& insn) noexcept {
  if (insn.op == PpcOp::ZeroPadding || insn.op == PpcOp::Rfi) {
    return true;
  }
  if (insn.op == PpcOp::Bclr && !insn.lk && (insn.bo & 0x14u) == 0x14u) {
    return true; // blr
  }
  return false;
}

bool is_unconditional_terminator(const PpcInsn& insn) noexcept {
  if (insn.op == PpcOp::B && !insn.lk) {
    return true;
  }
  if (insn.op == PpcOp::Bclr && !insn.lk && (insn.bo & 0x14u) == 0x14u) {
    return true; // blr
  }
  if (insn.op == PpcOp::Bcctr && !insn.lk && (insn.bo & 0x14u) == 0x14u) {
    return true; // bctr
  }
  if (insn.op == PpcOp::Rfi) {
    return true;
  }
  return false;
}

bool is_paired_single_op(PpcOp op) noexcept {
  switch (op) {
  case PpcOp::PsAdd:
  case PpcOp::PsSub:
  case PpcOp::PsMul:
  case PpcOp::PsDiv:
  case PpcOp::PsMadd:
  case PpcOp::PsMsub:
  case PpcOp::PsNmadd:
  case PpcOp::PsNmsub:
  case PpcOp::PsMadds0:
  case PpcOp::PsMadds1:
  case PpcOp::PsMuls0:
  case PpcOp::PsMuls1:
  case PpcOp::PsSum0:
  case PpcOp::PsSum1:
  case PpcOp::PsMerge00:
  case PpcOp::PsMerge01:
  case PpcOp::PsMerge10:
  case PpcOp::PsMerge11:
  case PpcOp::PsMr:
  case PpcOp::PsNeg:
  case PpcOp::PsAbs:
  case PpcOp::PsNabs:
  case PpcOp::PsSel:
  case PpcOp::PsRes:
  case PpcOp::PsRsqrte:
  case PpcOp::PsCmpu0:
  case PpcOp::PsCmpo0:
  case PpcOp::PsCmpu1:
  case PpcOp::PsCmpo1:
    return true;
  default:
    return false;
  }
}

bool is_psq_op(PpcOp op) noexcept {
  switch (op) {
  case PpcOp::PsqL:
  case PpcOp::PsqLu:
  case PpcOp::PsqSt:
  case PpcOp::PsqStu:
  case PpcOp::PsqLx:
  case PpcOp::PsqLux:
  case PpcOp::PsqStx:
  case PpcOp::PsqStux:
    return true;
  default:
    return false;
  }
}

std::string format_fn_name(std::uint32_t addr) {
  char buf[24]{};
  std::snprintf(buf, sizeof(buf), "fn_%08X", addr);
  return std::string(buf);
}

} // namespace

bool AnalysisResult::is_in_text(std::uint32_t addr) const noexcept {
  if ((addr & 3u) != 0u) {
    return false;
  }
  for (const auto& sec : text_sections) {
    if (addr >= sec.base_addr && addr < sec.base_addr + sec.size) {
      return true;
    }
  }
  return false;
}

std::optional<std::uint32_t> AnalysisResult::read_word(std::uint32_t addr) const noexcept {
  if ((addr & 3u) != 0u) {
    return std::nullopt;
  }
  for (const auto& sec : text_sections) {
    if (addr >= sec.base_addr && addr < sec.base_addr + sec.size) {
      const std::size_t idx = (addr - sec.base_addr) >> 2;
      return sec.words[idx];
    }
  }
  return std::nullopt;
}

const FunctionInfo* AnalysisResult::find_function(std::uint32_t addr) const noexcept {
  if (auto it = addr_to_func_index.find(addr); it != addr_to_func_index.end()) {
    return &functions[it->second];
  }
  return nullptr;
}

AnalysisResult analyze_dol(const mpt::disc::DolImage& dol,
                           std::span<const std::uint8_t> dol_bytes) {
  AnalysisResult res{};
  res.entry_point = dol.entry_point();

  for (const auto& sec : dol.sections()) {
    if (!sec.is_text || sec.size == 0) {
      continue;
    }
    TextSectionData td{};
    td.base_addr = sec.load_address;
    td.size = sec.size;
    const std::size_t count = sec.size / 4u;
    td.words.resize(count);
    for (std::size_t i = 0; i < count; ++i) {
      td.words[i] = mpt::mem::read_be32(dol_bytes.data() + sec.file_offset + i * 4u);
    }
    res.text_sections.push_back(std::move(td));
  }

  std::sort(res.text_sections.begin(), res.text_sections.end(),
            [](const TextSectionData& a, const TextSectionData& b) {
              return a.base_addr < b.base_addr;
            });

  std::set<std::uint32_t> func_starts;
  if (res.is_in_text(res.entry_point)) {
    func_starts.insert(res.entry_point);
  }

  // Pass 1: Opcode census + direct BL targets + classic CodeWarrior prologues
  for (const auto& sec : res.text_sections) {
    for (std::size_t i = 0; i < sec.words.size(); ++i) {
      const std::uint32_t addr = sec.base_addr + static_cast<std::uint32_t>(i * 4u);
      const std::uint32_t raw = sec.words[i];
      const PpcInsn insn = decode_ppc(raw);

      ++res.census.total_words;
      if (insn.op == PpcOp::ZeroPadding) {
        ++res.census.zero_padding_words;
        continue;
      }
      if (insn.op == PpcOp::Unknown) {
        ++res.census.unknown_words;
        if (res.census.unknown_samples.size() < 64) {
          res.census.unknown_samples.push_back(
              UnknownInsnSample{addr, raw, insn.primary, insn.xo});
        }
        continue;
      }

      ++res.census.decoded_insns;
      if (is_paired_single_op(insn.op)) {
        ++res.census.paired_single_insns;
      } else if (is_psq_op(insn.op)) {
        ++res.census.psq_insns;
      }

      if (insn.op == PpcOp::B || insn.op == PpcOp::Bc ||
          insn.op == PpcOp::Bclr || insn.op == PpcOp::Bcctr) {
        ++res.census.branch_insns;
      }

      if (insn.op == PpcOp::B && insn.lk && !insn.aa) {
        const std::uint32_t target = addr + static_cast<std::uint32_t>(insn.li);
        if (res.is_in_text(target)) {
          func_starts.insert(target);
        }
      }

      // Heuristic: mflr r0 (0x7C0802A6) or stwu r1, -N(r1) (0x9421FF..) right after blr/zero
      if (i > 0 && (raw == 0x7C0802A6u || (raw & 0xFFFF8000u) == 0x94218000u)) {
        const std::uint32_t prev_raw = sec.words[i - 1];
        const PpcInsn prev = decode_ppc(prev_raw);
        if (prev.op == PpcOp::ZeroPadding || is_unconditional_terminator(prev)) {
          func_starts.insert(addr);
        }
      }
    }
  }

  // Pass 2: Build candidate function spans bounded by next function start or section end.
  // Also scan .data sections for aligned 32-bit pointers into .text that land on non-zero decoded insns
  // if preceded by terminator/zero.
  for (const auto& sec : dol.sections()) {
    if (sec.is_text || sec.size < 4) {
      continue;
    }
    for (std::uint32_t off = 0; off + 4 <= sec.size; off += 4) {
      const std::uint32_t ptr = mpt::mem::read_be32(dol_bytes.data() + sec.file_offset + off);
      if (res.is_in_text(ptr)) {
        if (const auto w = res.read_word(ptr)) {
          const PpcInsn insn = decode_ppc(*w);
          if (insn.op != PpcOp::Unknown && insn.op != PpcOp::ZeroPadding) {
            // Only treat .data pointer as a function entry if preceded by padding/blr (not bctr switch dispatch).
            const auto prev_w = res.read_word(ptr - 4u);
            if (!prev_w || *prev_w == 0u || is_function_return_or_pad(decode_ppc(*prev_w))) {
              func_starts.insert(ptr);
            }
          }
        }
      }
    }
  }

  // Pass 3: Refine function spans per text section and discover internal branches & callees.
  for (const auto& sec : res.text_sections) {
    const std::uint32_t sec_end = sec.base_addr + sec.size;
    std::vector<std::uint32_t> sec_starts;
    for (std::uint32_t s : func_starts) {
      if (s >= sec.base_addr && s < sec_end) {
        sec_starts.push_back(s);
      }
    }
    if (sec_starts.empty()) {
      continue;
    }

    for (std::size_t fi = 0; fi < sec_starts.size(); ++fi) {
      const std::uint32_t start = sec_starts[fi];
      const std::uint32_t limit = (fi + 1 < sec_starts.size()) ? sec_starts[fi + 1] : sec_end;

      // Trim trailing 0x00000000 padding at end of [start, limit)
      std::uint32_t end = limit;
      while (end > start) {
        const auto w = res.read_word(end - 4u);
        if (w && *w == 0u) {
          end -= 4u;
        } else {
          break;
        }
      }
      if (end <= start) {
        continue;
      }

      FunctionInfo fn{};
      fn.entry_addr = start;
      fn.end_addr = end;
      fn.name = format_fn_name(start);

      std::set<std::uint32_t> branch_targets;
      std::set<std::uint32_t> callees;

      for (std::uint32_t addr = start; addr < end; addr += 4u) {
        const std::uint32_t raw = *res.read_word(addr);
        const PpcInsn insn = decode_ppc(raw);

        if (insn.op == PpcOp::B) {
          const std::uint32_t target = insn.aa
                                           ? static_cast<std::uint32_t>(insn.li)
                                           : (addr + static_cast<std::uint32_t>(insn.li));
          if (insn.lk) {
            callees.insert(target);
          } else if (target >= start && target < end) {
            branch_targets.insert(target);
          } else {
            callees.insert(target);
          }
        } else if (insn.op == PpcOp::Bc) {
          const std::uint32_t target = insn.aa
                                           ? static_cast<std::uint32_t>(insn.bd)
                                           : (addr + static_cast<std::uint32_t>(insn.bd));
          if (!insn.lk && target >= start && target < end) {
            branch_targets.insert(target);
          } else if (insn.lk) {
            callees.insert(target);
          }
        } else if (insn.op == PpcOp::Bcctr) {
          fn.has_indirect_branch = true;
        }
      }

      const auto last_w = res.read_word(end - 4u);
      if (last_w && !is_unconditional_terminator(decode_ppc(*last_w)) &&
          fi + 1 < sec_starts.size() && end == sec_starts[fi + 1]) {
        fn.falls_through_to_next = true;
        callees.insert(sec_starts[fi + 1]);
      }

      fn.internal_branch_targets.assign(branch_targets.begin(), branch_targets.end());
      fn.direct_callees.assign(callees.begin(), callees.end());

      res.addr_to_func_index[fn.entry_addr] = res.functions.size();
      res.functions.push_back(std::move(fn));
    }
  }

  return res;
}

} // namespace mpt::recomp
