#include "mpt/recomp/analyzer.hpp"
#include "mpt/memory/endian.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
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

namespace {

using DataReader = std::function<std::optional<std::uint32_t>(std::uint32_t)>;

// Finds the entries of compiler switch jump tables:
//   cmplwi rC, N ; bgt default ; lis rA, hi ; ... addi rA, rA, lo ; lwzx rT, rA, rI ; mtctr rT ; bctr
// The table holds N + 1 text addresses inside the switching function; they must not be taken for
// function starts (an entry right after a tail-call `b` otherwise looks like one).
// `imm_targets` (relocatable modules): instruction address -> full address its ADDR16 relocation
// materializes, since the unlinked `lis`/`addi` immediates are 0.
std::set<std::uint32_t> find_switch_table_entries(const AnalysisResult& res, const DataReader& read_data,
                                                  const std::map<std::uint32_t, std::uint32_t>* imm_targets) {
  std::set<std::uint32_t> entries;
  if (!read_data) {
    return entries;
  }
  constexpr int kWindow = 16;
  for (const auto& sec : res.text_sections) {
    for (std::size_t i = 2; i < sec.words.size(); ++i) {
      if (sec.words[i] != 0x4E800420u) { // bctr
        continue;
      }
      const std::uint32_t mtctr = sec.words[i - 1];
      if ((mtctr & 0xFC1FFFFFu) != 0x7C0903A6u) {
        continue;
      }
      const std::uint32_t rt = (mtctr >> 21) & 31u;
      int lwzx_at = -1;
      std::uint32_t ra = 0;
      for (int k = static_cast<int>(i) - 2; k >= 0 && k >= static_cast<int>(i) - kWindow; --k) {
        const PpcInsn insn = decode_ppc(sec.words[static_cast<std::size_t>(k)]);
        if (insn.op == PpcOp::Lwzx && insn.rd == rt) {
          lwzx_at = k;
          ra = insn.ra;
          break;
        }
      }
      if (lwzx_at < 0) {
        continue;
      }
      std::optional<std::uint32_t> lo;
      std::optional<std::uint32_t> hi;
      std::optional<std::uint32_t> bound;
      std::optional<std::uint32_t> reloc_table;
      for (int k = lwzx_at - 1; k >= 0 && k >= lwzx_at - kWindow; --k) {
        const PpcInsn insn = decode_ppc(sec.words[static_cast<std::size_t>(k)]);
        const std::uint32_t at = sec.base_addr + static_cast<std::uint32_t>(k) * 4u;
        if (imm_targets != nullptr && !reloc_table &&
            ((insn.op == PpcOp::Addi && insn.rd == ra && insn.ra == ra) ||
             (insn.op == PpcOp::Addis && insn.rd == ra && insn.ra == 0))) {
          if (const auto it = imm_targets->find(at); it != imm_targets->end()) {
            reloc_table = it->second;
          }
        }
        if (!lo && insn.op == PpcOp::Addi && insn.rd == ra && insn.ra == ra) {
          lo = static_cast<std::uint32_t>(insn.simm);
        } else if (!hi && insn.op == PpcOp::Addis && insn.rd == ra && insn.ra == 0) {
          hi = static_cast<std::uint32_t>(insn.simm) << 16;
        } else if (!bound && insn.op == PpcOp::Cmpli) {
          bound = insn.uimm;
        } else if (is_unconditional_terminator(insn)) {
          break;
        }
      }
      if (!hi && !reloc_table) {
        continue;
      }
      const std::uint32_t table = reloc_table ? *reloc_table : *hi + lo.value_or(0u);
      const std::uint32_t count = bound ? std::min<std::uint32_t>(*bound + 1u, 1024u) : 256u;
      const std::uint32_t bctr_addr = sec.base_addr + static_cast<std::uint32_t>(i * 4u);
      for (std::uint32_t e = 0; e < count; ++e) {
        const auto w = read_data(table + e * 4u);
        // Entries point into the switching function, close to the dispatch.
        if (!w || !res.is_in_text(*w) || *w + 0x10000u < bctr_addr || *w > bctr_addr + 0x10000u) {
          break;
        }
        entries.insert(*w);
      }
    }
  }
  return entries;
}

// Shared function discovery over `res.text_sections`. `raw_data_words` are candidate pointers
// (data-section words or relocation targets); only those landing on decodable text are used.
void analyze_core(AnalysisResult& res,
                  std::set<std::uint32_t> func_starts,
                  const std::vector<std::uint32_t>& raw_data_words,
                  const DataReader& read_data = {},
                  const std::map<std::uint32_t, std::uint32_t>* imm_targets = nullptr) {
  std::sort(res.text_sections.begin(), res.text_sections.end(),
            [](const TextSectionData& a, const TextSectionData& b) {
              return a.base_addr < b.base_addr;
            });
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

  const std::set<std::uint32_t> switch_entries = find_switch_table_entries(res, read_data, imm_targets);
  res.census.switch_table_entries = switch_entries.size();

  // Pass 2: Collect all .data pointers into .text and iteratively discover function starts
  // (including .ctors/vtable thunks preceded by terminator/zero padding or tail-call `b` to known functions).
  std::vector<std::uint32_t> data_text_ptrs;
  for (const std::uint32_t ptr : raw_data_words) {
    if (res.is_in_text(ptr)) {
      if (const auto w = res.read_word(ptr)) {
        const PpcInsn insn = decode_ppc(*w);
        if (insn.op != PpcOp::Unknown && insn.op != PpcOp::ZeroPadding) {
          data_text_ptrs.push_back(ptr);
        }
      }
    }
  }
  std::sort(data_text_ptrs.begin(), data_text_ptrs.end());
  data_text_ptrs.erase(std::unique(data_text_ptrs.begin(), data_text_ptrs.end()), data_text_ptrs.end());

  // Also collect code-materialized .text pointers via `lis + addi/ori` (used for leaf callbacks)
  std::vector<std::uint32_t> candidate_entry_ptrs = data_text_ptrs;
  for (const auto& sec : res.text_sections) {
    std::array<std::uint32_t, 32> hi_vals{};
    std::array<bool, 32> hi_valid{};
    for (std::size_t i = 0; i < sec.words.size(); ++i) {
      const PpcInsn insn = decode_ppc(sec.words[i]);
      if (insn.op == PpcOp::Addis && insn.ra == 0) {
        hi_vals[insn.rd] = static_cast<std::uint32_t>(insn.simm) << 16;
        hi_valid[insn.rd] = true;
      } else if (insn.op == PpcOp::Addi && insn.ra != 0 && hi_valid[insn.ra]) {
        const std::uint32_t ptr = hi_vals[insn.ra] + static_cast<std::uint32_t>(insn.simm);
        if (res.is_in_text(ptr)) {
          if (const auto w = res.read_word(ptr)) {
            const PpcInsn tgt = decode_ppc(*w);
            if (tgt.op != PpcOp::Unknown && tgt.op != PpcOp::ZeroPadding) {
              candidate_entry_ptrs.push_back(ptr);
            }
          }
        }
        hi_valid[insn.rd] = false;
      } else if (insn.op == PpcOp::Ori && hi_valid[insn.rd]) {
        const std::uint32_t ptr = hi_vals[insn.rd] | static_cast<std::uint32_t>(insn.uimm);
        if (res.is_in_text(ptr)) {
          if (const auto w = res.read_word(ptr)) {
            const PpcInsn tgt = decode_ppc(*w);
            if (tgt.op != PpcOp::Unknown && tgt.op != PpcOp::ZeroPadding) {
              candidate_entry_ptrs.push_back(ptr);
            }
          }
        }
        hi_valid[insn.ra] = false;
      } else if (insn.op == PpcOp::B && !insn.lk) {
        // A branch inside the function (e.g. to a loop's condition) keeps the halves loaded before
        // it: `lis r31, hi` ahead of a loop whose body does `addi rX, r31, lo`. Candidates still
        // need an entry boundary before them, so a stale half cannot invent a function.
      } else if (is_unconditional_terminator(insn)) {
        hi_valid.fill(false);
      } else {
        hi_valid[insn.rd] = false;
      }
    }
  }
  std::sort(candidate_entry_ptrs.begin(), candidate_entry_ptrs.end());
  candidate_entry_ptrs.erase(
      std::unique(candidate_entry_ptrs.begin(), candidate_entry_ptrs.end()),
      candidate_entry_ptrs.end());

  bool any_added = true;
  while (any_added) {
    any_added = false;
    for (std::uint32_t ptr : candidate_entry_ptrs) {
      if (func_starts.contains(ptr) || switch_entries.contains(ptr)) {
        continue;
      }
      const auto prev_w = res.read_word(ptr - 4u);
      bool is_entry = false;
      if (!prev_w || *prev_w == 0u) {
        is_entry = true;
      } else {
        const PpcInsn prev = decode_ppc(*prev_w);
        if (is_function_return_or_pad(prev)) {
          is_entry = true;
        } else if (*prev_w == 0x4E800420u) {
          const auto prev2_w = res.read_word(ptr - 8u);
          if (prev2_w && *prev2_w == 0x7D8903A6u) {
            is_entry = true; // mtctr r12; bctr tail-call thunk
          }
        } else if (prev.op == PpcOp::B && !prev.lk) {
          const std::uint32_t tail_target =
              prev.aa ? static_cast<std::uint32_t>(prev.li)
                      : ((ptr - 4u) + static_cast<std::uint32_t>(prev.li));
          if (func_starts.contains(tail_target)) {
            is_entry = true;
          }
          // Relocatable modules: an imported `b` (REL24 to another module) is a tail call out of
          // the module, so the word after it starts another function.
          if (const auto site = res.reloc.sites.find(ptr - 4u);
              res.reloc.enabled && site != res.reloc.sites.end() && site->second == RelocSiteKind::ExtBranch) {
            is_entry = true;
          }
        }
      }
      if (is_entry && func_starts.insert(ptr).second) {
        any_added = true;
      }
    }

    // Pass 2b: Recover standalone `b <known_fn>` trampolines placed immediately after blr/rfi/zero
    // (used as callback pointers loaded via arithmetic/lis+addi in SDK code such as SCInit).
    for (const auto& sec : res.text_sections) {
      for (std::size_t i = 1; i < sec.words.size(); ++i) {
        const std::uint32_t addr = sec.base_addr + static_cast<std::uint32_t>(i * 4u);
        if (func_starts.contains(addr)) {
          continue;
        }
        const PpcInsn insn = decode_ppc(sec.words[i]);
        if (insn.op != PpcOp::B || insn.lk) {
          continue;
        }
        const PpcInsn prev = decode_ppc(sec.words[i - 1]);
        if (!is_function_return_or_pad(prev)) {
          continue;
        }
        const std::uint32_t target = insn.aa ? static_cast<std::uint32_t>(insn.li)
                                             : (addr + static_cast<std::uint32_t>(insn.li));
        if (func_starts.contains(target) && func_starts.insert(addr).second) {
          any_added = true;
        }
      }
    }

    // Pass 2d: Branches that leave their function. Every `b`/`bc` (no link) target outside the
    // branching function's span is a tail call, so it must be a function entry: otherwise it is
    // emitted as a dispatcher call to an address nothing registers (e.g. the second of two adjacent
    // one-instruction `b` stubs, swallowed by the first stub's function, reached by a `beq`).
    for (const auto& sec : res.text_sections) {
      const std::uint32_t sec_end = sec.base_addr + sec.size;
      std::vector<std::uint32_t> sec_starts;
      for (std::uint32_t s : func_starts) {
        if (s >= sec.base_addr && s < sec_end) {
          sec_starts.push_back(s);
        }
      }
      for (std::size_t fi = 0; fi < sec_starts.size(); ++fi) {
        const std::uint32_t start = sec_starts[fi];
        const std::uint32_t next_start = (fi + 1 < sec_starts.size()) ? sec_starts[fi + 1] : sec_end;
        for (std::uint32_t addr = start; addr < next_start; addr += 4u) {
          const auto w = res.read_word(addr);
          if (!w) {
            continue;
          }
          const PpcInsn insn = decode_ppc(*w);
          if ((insn.op != PpcOp::Bc && insn.op != PpcOp::B) || insn.lk) {
            continue;
          }
          const std::int32_t disp = insn.op == PpcOp::Bc ? insn.bd : insn.li;
          const std::uint32_t target =
              insn.aa ? static_cast<std::uint32_t>(disp) : (addr + static_cast<std::uint32_t>(disp));
          if (!res.is_in_text(target) || (target >= start && target < next_start) ||
              func_starts.contains(target) || switch_entries.contains(target)) {
            continue;
          }
          // Only targets inside another function's body; gaps between functions are left to 2c.
          const auto owner = std::upper_bound(sec_starts.begin(), sec_starts.end(), target);
          if (owner == sec_starts.begin()) {
            continue;
          }
          if (func_starts.insert(target).second) {
            any_added = true;
          }
        }
      }
    }

    // Pass 2c: Recover inter-function tail-call targets (`b target`) positioned immediately
    // after blr/rfi/zero padding (such as small leaf helpers merged behind a preceding return).
    for (const auto& sec : res.text_sections) {
      const std::uint32_t sec_end = sec.base_addr + sec.size;
      std::vector<std::uint32_t> sec_starts;
      for (std::uint32_t s : func_starts) {
        if (s >= sec.base_addr && s < sec_end) {
          sec_starts.push_back(s);
        }
      }
      for (std::size_t fi = 0; fi < sec_starts.size(); ++fi) {
        const std::uint32_t start = sec_starts[fi];
        const std::uint32_t next_start = (fi + 1 < sec_starts.size()) ? sec_starts[fi + 1] : sec_end;
        for (std::uint32_t addr = start; addr < next_start; addr += 4u) {
          const auto w = res.read_word(addr);
          if (!w) {
            continue;
          }
          const PpcInsn insn = decode_ppc(*w);
          if (insn.op != PpcOp::B || insn.lk) {
            continue;
          }
          const std::uint32_t target =
              insn.aa ? static_cast<std::uint32_t>(insn.li)
                      : (addr + static_cast<std::uint32_t>(insn.li));
          if (!res.is_in_text(target) || (target >= start && target < next_start) ||
              func_starts.contains(target) || switch_entries.contains(target)) {
            continue;
          }
          const auto prev_w = res.read_word(target - 4u);
          bool is_after_boundary =
              !prev_w || *prev_w == 0u || is_function_return_or_pad(decode_ppc(*prev_w));
          if (!is_after_boundary) {
            const PpcInsn prev = decode_ppc(*prev_w);
            if (prev.op == PpcOp::B && !prev.lk) {
              const std::uint32_t prev_target =
                  prev.aa ? static_cast<std::uint32_t>(prev.li)
                          : ((target - 4u) + static_cast<std::uint32_t>(prev.li));
              is_after_boundary = func_starts.contains(prev_target);
            }
          }
          if (is_after_boundary) {
            if (func_starts.insert(target).second) {
              any_added = true;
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
        } else if (insn.op == PpcOp::Bcctr && !insn.lk) {
          fn.has_indirect_branch = true;
        }
      }

      if (fn.has_indirect_branch && !data_text_ptrs.empty()) {
        auto it = std::upper_bound(data_text_ptrs.begin(), data_text_ptrs.end(), fn.entry_addr);
        for (; it != data_text_ptrs.end() && *it < fn.end_addr; ++it) {
          branch_targets.insert(*it);
          fn.switch_targets.push_back(*it);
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
}

} // namespace

AnalysisResult analyze_dol(const mpt::disc::DolImage& dol,
                           std::span<const std::uint8_t> dol_bytes,
                           std::span<const std::uint32_t> seed_starts) {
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

  // Collect all .data words as pointer candidates (vtables, .ctors, callback tables).
  std::vector<std::uint32_t> raw_words;
  for (const auto& sec : dol.sections()) {
    if (sec.is_text || sec.size < 4) {
      continue;
    }
    for (std::uint32_t off = 0; off + 4 <= sec.size; off += 4) {
      raw_words.push_back(mpt::mem::read_be32(dol_bytes.data() + sec.file_offset + off));
    }
  }

  std::set<std::uint32_t> seeds;
  for (const std::uint32_t a : seed_starts) {
    if (res.is_in_text(a)) {
      seeds.insert(a);
    }
  }
  const DataReader read_data = [&dol, dol_bytes](std::uint32_t addr) -> std::optional<std::uint32_t> {
    for (const auto& sec : dol.sections()) {
      if (!sec.is_text && addr >= sec.load_address && addr + 4u <= sec.load_address + sec.size &&
          sec.file_offset + (addr - sec.load_address) + 4u <= dol_bytes.size()) {
        return mpt::mem::read_be32(dol_bytes.data() + sec.file_offset + (addr - sec.load_address));
      }
    }
    return std::nullopt;
  };
  analyze_core(res, std::move(seeds), raw_words, read_data);
  return res;
}

AnalysisResult analyze_rso(const mpt::disc::RsoImage& rso,
                           std::span<const std::uint8_t> rso_bytes,
                           std::uint32_t fake_base) {
  AnalysisResult res{};
  const auto& hdr = rso.header();
  const auto& secs = rso.sections();

  res.reloc.enabled = true;
  res.reloc.fake_base = fake_base;
  res.reloc.image_size = static_cast<std::uint32_t>(rso_bytes.size());
  res.reloc.section_count = hdr.section_count;
  res.reloc.name_offset = hdr.name_offset;
  res.reloc.name = rso.name();

  // Text sections: section 1 by convention, plus any section holding the prolog/epilog/unresolved
  // entry points. Sections live at `fake_base + file_offset` (the RSO linker keeps them in place).
  std::set<std::uint32_t> text_indices;
  for (const std::uint8_t idx : {static_cast<std::uint8_t>(1), hdr.prolog_section, hdr.epilog_section,
                                 hdr.unresolved_section}) {
    if (idx != 0 && idx < secs.size() && secs[idx].size > 0 && secs[idx].file_offset != 0) {
      text_indices.insert(idx);
    }
  }
  auto section_addr = [&](std::uint32_t idx, std::uint32_t addend) -> std::optional<std::uint32_t> {
    if (idx >= secs.size() || secs[idx].file_offset == 0) {
      return std::nullopt; // bss (allocated separately) or invalid
    }
    return fake_base + secs[idx].file_offset + addend;
  };

  for (const std::uint32_t idx : text_indices) {
    const auto& sec = secs[idx];
    if (static_cast<std::uint64_t>(sec.file_offset) + sec.size > rso_bytes.size()) {
      continue;
    }
    TextSectionData td{};
    td.base_addr = fake_base + sec.file_offset;
    td.size = sec.size & ~3u;
    td.words.resize(td.size / 4u);
    for (std::size_t i = 0; i < td.words.size(); ++i) {
      td.words[i] = mpt::mem::read_be32(rso_bytes.data() + sec.file_offset + i * 4u);
    }
    res.text_sections.push_back(std::move(td));
  }
  if (res.text_sections.empty()) {
    return res;
  }
  auto patch_word = [&](std::uint32_t addr, std::uint32_t word) {
    for (auto& sec : res.text_sections) {
      if (addr >= sec.base_addr && addr < sec.base_addr + sec.size) {
        sec.words[(addr - sec.base_addr) >> 2] = word;
      }
    }
  };

  std::set<std::uint32_t> func_starts;
  std::vector<std::uint32_t> raw_ptrs;
  std::map<std::uint32_t, std::uint32_t> imm_targets;  // lis/addi site -> materialized address
  std::map<std::uint32_t, std::uint32_t> addr32_words; // data word -> linked value (jump tables)
  for (const auto& [idx, off] : {std::pair{hdr.prolog_section, hdr.prolog_offset},
                                 std::pair{hdr.epilog_section, hdr.epilog_offset},
                                 std::pair{hdr.unresolved_section, hdr.unresolved_offset}}) {
    if (idx != 0 && text_indices.contains(idx)) {
      if (const auto a = section_addr(idx, off)) {
        func_starts.insert(*a);
      }
    }
  }
  for (const auto& e : rso.exports()) {
    if (text_indices.contains(e.section_index)) {
      if (const auto a = section_addr(e.section_index, e.offset)) {
        func_starts.insert(*a);
      }
    }
  }

  for (const auto& r : rso.internal_relocations()) {
    const std::uint32_t site = fake_base + r.offset;
    const bool site_in_text = res.is_in_text(site & ~3u);
    const auto target = section_addr(r.symbol, r.addend);
    switch (r.type) {
    case mpt::disc::kRsoRelRel24:
      if (site_in_text && target && res.is_in_text(*target)) {
        const std::uint32_t w = *res.read_word(site);
        patch_word(site, (w & 0xFC000003u) | ((*target - site) & 0x03FFFFFCu));
        if ((w & 1u) != 0u) {
          func_starts.insert(*target);
        }
      } else if (site_in_text) {
        res.reloc.sites[site] = RelocSiteKind::ExtBranch;
      }
      break;
    case mpt::disc::kRsoRelAddr16Lo:
    case mpt::disc::kRsoRelAddr16Hi:
    case mpt::disc::kRsoRelAddr16Ha:
      if (site_in_text || res.is_in_text((site - 2u) & ~3u)) {
        res.reloc.sites[(site - 2u) & ~3u] = RelocSiteKind::Imm16;
        if (target) {
          imm_targets[(site - 2u) & ~3u] = *target;
        }
      }
      if (r.type == mpt::disc::kRsoRelAddr16Lo && target && res.is_in_text(*target)) {
        raw_ptrs.push_back(*target); // address of a function materialized via lis/addi
      }
      break;
    case mpt::disc::kRsoRelAddr32:
      if (target) {
        addr32_words[site] = *target;
      }
      if (target && res.is_in_text(*target)) {
        raw_ptrs.push_back(*target); // vtables, callback tables, .ctors/.dtors, jump tables
      }
      break;
    default:
      break;
    }
  }
  for (const auto& r : rso.external_relocations()) {
    const std::uint32_t site = fake_base + r.offset;
    switch (r.type) {
    case mpt::disc::kRsoRelRel24:
      if (res.is_in_text(site)) {
        res.reloc.sites[site] = RelocSiteKind::ExtBranch;
      }
      break;
    case mpt::disc::kRsoRelAddr16Lo:
    case mpt::disc::kRsoRelAddr16Hi:
    case mpt::disc::kRsoRelAddr16Ha:
      if (res.is_in_text((site - 2u) & ~3u)) {
        res.reloc.sites[(site - 2u) & ~3u] = RelocSiteKind::Imm16;
      }
      break;
    default:
      break;
    }
  }
  // Imported branch sites hold `bl 0` until linked: point them outside the text so discovery
  // never mistakes them for self-calls (the emitter reads the linked word at runtime instead).
  for (const auto& [site, kind] : res.reloc.sites) {
    if (kind == RelocSiteKind::ExtBranch) {
      const std::uint32_t w = *res.read_word(site);
      patch_word(site, (w & 0xFC000003u) | 0x01FFFFFCu);
    }
  }

  res.entry_point = func_starts.empty() ? res.text_sections.front().base_addr : *func_starts.begin();
  // Jump tables: their entries are ADDR32-relocated data words, the table address an ADDR16 pair.
  const DataReader read_linked = [&addr32_words](std::uint32_t addr) -> std::optional<std::uint32_t> {
    if (const auto it = addr32_words.find(addr); it != addr32_words.end()) {
      return it->second;
    }
    return std::nullopt;
  };
  analyze_core(res, std::move(func_starts), raw_ptrs, read_linked, &imm_targets);
  return res;
}

} // namespace mpt::recomp
