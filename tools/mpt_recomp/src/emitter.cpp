#include "mpt/recomp/emitter.hpp"
#include "mpt/platform/platform.hpp"

#include <algorithm>
#include <cstdio>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace mpt::recomp {
namespace {

std::string hex32(std::uint32_t v) {
  char buf[16]{};
  std::snprintf(buf, sizeof(buf), "0x%08Xu", v);
  return std::string(buf);
}

std::string hex32_bare(std::uint32_t v) {
  char buf[16]{};
  std::snprintf(buf, sizeof(buf), "%08X", v);
  return std::string(buf);
}

// Relocatable (RSO) emission state for the module being emitted (single-threaded emitter).
const RelocatableModuleInfo* g_rel = nullptr;
std::string g_bias_expr;
// True while emitting an instruction whose 16-bit immediate is patched by the guest RSO linker:
// the immediate is then the local `rimm`, read from guest memory at runtime.
bool g_imm_rt = false;

// Address constant inside the module being emitted, as a runtime expression when relocatable.
std::string addr_expr(std::uint32_t a) {
  if (g_rel != nullptr && g_rel->contains(a)) {
    return "(" + g_bias_expr + " + " + hex32(a) + ")";
  }
  return hex32(a);
}

constexpr const char* kRimmS32 = "static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(rimm)))";

// Sign-extended D-form immediate as `int` source text.
std::string simm_s(std::int16_t simm) {
  if (g_imm_rt) {
    return "static_cast<int>(static_cast<std::int16_t>(rimm))";
  }
  return std::to_string(static_cast<int>(simm));
}

// Sign-extended D-form immediate as a 32-bit unsigned source expression.
std::string simm_u32(std::int16_t simm) {
  if (g_imm_rt) {
    return kRimmS32;
  }
  return hex32(static_cast<std::uint32_t>(static_cast<std::int32_t>(simm)));
}

std::string uimm_s(std::uint16_t uimm) {
  if (g_imm_rt) {
    return "static_cast<std::uint32_t>(rimm)";
  }
  return hex32(uimm);
}

std::string uimm_hi_s(std::uint16_t uimm) {
  if (g_imm_rt) {
    return "(static_cast<std::uint32_t>(rimm) << 16)";
  }
  return hex32(static_cast<std::uint32_t>(uimm) << 16);
}

std::string ea_d(std::uint8_t ra, std::int16_t simm) {
  if (ra == 0) {
    return simm_u32(simm);
  }
  if (g_imm_rt) {
    return "(ctx.gpr[" + std::to_string(ra) + "] + " + kRimmS32 + ")";
  }
  if (simm == 0) {
    return "ctx.gpr[" + std::to_string(ra) + "]";
  }
  return "(ctx.gpr[" + std::to_string(ra) + "] + static_cast<std::uint32_t>(" +
         std::to_string(static_cast<int>(simm)) + "))";
}

std::string ea_x(std::uint8_t ra, std::uint8_t rb) {
  if (ra == 0) {
    return "ctx.gpr[" + std::to_string(rb) + "]";
  }
  return "(ctx.gpr[" + std::to_string(ra) + "] + ctx.gpr[" + std::to_string(rb) + "])";
}

void emit_branch_cond(std::ostringstream& out, const PpcInsn& insn) {
  const bool check_ctr = (insn.bo & 4u) == 0;
  const bool ctr_zero = (insn.bo & 2u) != 0;
  const bool check_cr = (insn.bo & 16u) == 0;
  const bool cr_true = (insn.bo & 8u) != 0;

  if (check_ctr) {
    out << "    --ctx.ctr;\n";
  }
  if (!check_ctr && !check_cr) {
    out << "    if (true) {\n";
    return;
  }
  out << "    if (";
  bool need_and = false;
  if (check_ctr) {
    out << (ctr_zero ? "(ctx.ctr == 0u)" : "(ctx.ctr != 0u)");
    need_and = true;
  }
  if (check_cr) {
    if (need_and) {
      out << " && ";
    }
    out << (cr_true ? "" : "!") << "cr_get_bit(ctx, " << static_cast<int>(insn.bi) << "u)";
  }
  out << ") {\n";
}

bool emit_instruction(std::ostringstream& out,
                      std::uint32_t addr,
                      const PpcInsn& insn,
                      const FunctionInfo& fn,
                      const AnalysisResult& analysis,
                      const std::unordered_set<std::uint32_t>& emitted_set,
                      bool emit_comments,
                      std::size_t& fallback_count) {
  if (emit_comments) {
    out << "    // " << hex32_bare(addr) << ": " << insn_mnemonic(insn.op)
        << " (" << hex32(insn.raw) << ")\n";
  }

  if (g_rel != nullptr) {
    if (auto it = g_rel->sites.find(addr); it != g_rel->sites.end()) {
      if (it->second == RelocSiteKind::ExtBranch && insn.op == PpcOp::B) {
        // Imported symbol: the guest RSO linker patched this branch (usually to a far-call veneer).
        out << "    { const std::uint32_t site = " << addr_expr(addr) << ";\n"
            << "      const std::uint32_t w = mem.read_u32(site);\n"
            << "      const std::uint32_t li = static_cast<std::uint32_t>(static_cast<std::int32_t>(w << 6) >> 6) & ~3u;\n"
            << "      const std::uint32_t target = (w & 2u) ? li : site + li;\n";
        if (insn.lk) {
          out << "      ctx.lr = site + 4u;\n"
              << "      if (disp) disp->call(target, ctx, mem); }\n";
        } else {
          out << "      if (disp) disp->call(target, ctx, mem);\n"
              << "      return; }\n";
        }
        return true;
      }
      if (it->second == RelocSiteKind::Imm16) {
        out << "    { const std::uint16_t rimm = mem.read_u16(" << addr_expr(addr) << " + 2u);\n";
        g_imm_rt = true;
        const bool ok = [&] {
          struct Reset {
            ~Reset() { g_imm_rt = false; }
          } reset;
          const RelocatableModuleInfo* saved = g_rel;
          g_rel = nullptr; // avoid re-entering the site lookup for the same instruction
          struct Restore {
            const RelocatableModuleInfo* p;
            ~Restore() { g_rel = p; }
          } restore{saved};
          return emit_instruction(out, addr, insn, fn, analysis, emitted_set, false, fallback_count);
        }();
        out << "    (void)rimm; }\n";
        return ok;
      }
    }
  }

  auto call_or_dispatch = [&](std::uint32_t target, bool tail_call) {
    if (emitted_set.contains(target) && analysis.find_function(target) != nullptr) {
      out << "    if (disp) disp->call(" << addr_expr(target) << ", ctx, mem); else fn_"
          << hex32_bare(target) << "(ctx, mem);\n";
    } else {
      out << "    if (disp) disp->call(" << addr_expr(target) << ", ctx, mem);\n";
    }
    if (tail_call) {
      out << "    return;\n";
    }
  };

  const std::string rd = "ctx.gpr[" + std::to_string(insn.rd) + "]";
  const std::string rs = rd;
  const std::string ra = "ctx.gpr[" + std::to_string(insn.ra) + "]";
  const std::string rb = "ctx.gpr[" + std::to_string(insn.rb) + "]";
  const std::string frd = "ctx.fpr[" + std::to_string(insn.rd) + "]";
  const std::string frs = frd;
  const std::string fra = "ctx.fpr[" + std::to_string(insn.ra) + "]";
  const std::string frb = "ctx.fpr[" + std::to_string(insn.rb) + "]";
  const std::string frc = "ctx.fpr[" + std::to_string(insn.rc_reg) + "]";

  switch (insn.op) {
  case PpcOp::ZeroPadding:
    return true;

  // ---- Integer D-form / arithmetic ----
  case PpcOp::Addi:
    out << "    " << rd << " = "
        << (insn.ra == 0 ? simm_u32(insn.simm)
                         : "(" + ra + " + static_cast<std::uint32_t>(" + simm_s(insn.simm) + "))")
        << ";\n";
    return true;
  case PpcOp::Addis: {
    const std::string hi = uimm_hi_s(static_cast<std::uint16_t>(insn.simm));
    out << "    " << rd << " = " << (insn.ra == 0 ? hi : "(" + ra + " + " + hi + ")") << ";\n";
    return true;
  }
  case PpcOp::Addic:
    out << "    " << rd << " = add_carry(ctx, " << ra << ", static_cast<std::uint32_t>("
        << simm_s(insn.simm) << "));\n";
    return true;
  case PpcOp::AddicDot:
    out << "    " << rd << " = add_carry(ctx, " << ra << ", static_cast<std::uint32_t>("
        << simm_s(insn.simm) << ")); cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Subfic:
    out << "    " << rd << " = subf_carry(ctx, " << ra << ", static_cast<std::uint32_t>("
        << simm_s(insn.simm) << "));\n";
    return true;
  case PpcOp::Mulli:
    out << "    " << rd << " = static_cast<std::uint32_t>(static_cast<std::int32_t>(" << ra
        << ") * " << simm_s(insn.simm) << ");\n";
    return true;

  case PpcOp::Cmpi:
    out << "    cr_set_s32(ctx, " << static_cast<int>(insn.crfd) << "u, static_cast<std::int32_t>("
        << ra << "), " << simm_s(insn.simm) << ");\n";
    return true;
  case PpcOp::Cmpli:
    out << "    cr_set_u32(ctx, " << static_cast<int>(insn.crfd) << "u, " << ra << ", "
        << uimm_s(insn.uimm) << ");\n";
    return true;
  case PpcOp::Cmp:
    out << "    cr_set_s32(ctx, " << static_cast<int>(insn.crfd) << "u, static_cast<std::int32_t>("
        << ra << "), static_cast<std::int32_t>(" << rb << "));\n";
    return true;
  case PpcOp::Cmpl:
    out << "    cr_set_u32(ctx, " << static_cast<int>(insn.crfd) << "u, " << ra << ", " << rb << ");\n";
    return true;

  // ---- Integer X/XO-form ----
  case PpcOp::Add:
    out << "    " << rd << " = " << ra << " + " << rb << ";\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Addc:
    out << "    " << rd << " = add_carry(ctx, " << ra << ", " << rb << ");\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Adde:
    out << "    " << rd << " = add_carry(ctx, " << ra << ", " << rb << ", xer_ca(ctx) ? 1u : 0u);\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Addme:
    out << "    " << rd << " = add_carry(ctx, " << ra << ", 0xFFFFFFFFu, xer_ca(ctx) ? 1u : 0u);\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Addze:
    out << "    " << rd << " = add_carry(ctx, " << ra << ", 0u, xer_ca(ctx) ? 1u : 0u);\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Subf:
    out << "    " << rd << " = " << rb << " - " << ra << ";\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Subfc:
    out << "    " << rd << " = subf_carry(ctx, " << ra << ", " << rb << ");\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Subfe:
    out << "    " << rd << " = subf_carry(ctx, " << ra << ", " << rb << ", xer_ca(ctx) ? 1u : 0u);\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Subfme:
    out << "    " << rd << " = subf_carry(ctx, " << ra << ", 0xFFFFFFFFu, xer_ca(ctx) ? 1u : 0u);\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Subfze:
    out << "    " << rd << " = subf_carry(ctx, " << ra << ", 0u, xer_ca(ctx) ? 1u : 0u);\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Neg:
    out << "    " << rd << " = static_cast<std::uint32_t>(-static_cast<std::int32_t>(" << ra << "));\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Mullw:
    out << "    " << rd << " = static_cast<std::uint32_t>(static_cast<std::int32_t>(" << ra
        << ") * static_cast<std::int32_t>(" << rb << "));\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Mulhw:
    out << "    " << rd << " = mulhw_u32(" << ra << ", " << rb << ");\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Mulhwu:
    out << "    " << rd << " = mulhwu_u32(" << ra << ", " << rb << ");\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Divw:
    out << "    " << rd << " = divw_u32(" << ra << ", " << rb << ");\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;
  case PpcOp::Divwu:
    out << "    " << rd << " = divwu_u32(" << ra << ", " << rb << ");\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << rd << ");\n";
    return true;

  // ---- Logical & Shifts & Rotates ----
  case PpcOp::AndiDot:
    out << "    " << ra << " = " << rs << " & " << uimm_s(insn.uimm) << "; cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::AndisDot:
    out << "    " << ra << " = " << rs << " & " << uimm_hi_s(insn.uimm)
        << "; cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Ori:
    if (insn.raw != 0x60000000u) {
      out << "    " << ra << " = " << rs << " | " << uimm_s(insn.uimm) << ";\n";
    }
    return true;
  case PpcOp::Oris:
    out << "    " << ra << " = " << rs << " | " << uimm_hi_s(insn.uimm) << ";\n";
    return true;
  case PpcOp::Xori:
    out << "    " << ra << " = " << rs << " ^ " << uimm_s(insn.uimm) << ";\n";
    return true;
  case PpcOp::Xoris:
    out << "    " << ra << " = " << rs << " ^ " << uimm_hi_s(insn.uimm) << ";\n";
    return true;
  case PpcOp::And:
    out << "    " << ra << " = " << rs << " & " << rb << ";\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Andc:
    out << "    " << ra << " = " << rs << " & ~" << rb << ";\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Or:
    out << "    " << ra << " = " << rs << " | " << rb << ";\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Orc:
    out << "    " << ra << " = " << rs << " | ~" << rb << ";\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Xor:
    out << "    " << ra << " = " << rs << " ^ " << rb << ";\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Nand:
    out << "    " << ra << " = ~(" << rs << " & " << rb << ");\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Nor:
    out << "    " << ra << " = ~(" << rs << " | " << rb << ");\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Eqv:
    out << "    " << ra << " = ~(" << rs << " ^ " << rb << ");\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Extsb:
    out << "    " << ra << " = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int8_t>(" << rs << " & 0xFFu)));\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Extsh:
    out << "    " << ra << " = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(" << rs << " & 0xFFFFu)));\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Cntlzw:
    out << "    " << ra << " = cntlzw_u32(" << rs << ");\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Slw:
    out << "    { const std::uint32_t sh = " << rb << " & 0x3Fu; " << ra
        << " = (sh < 32u) ? (" << rs << " << sh) : 0u; }\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Srw:
    out << "    { const std::uint32_t sh = " << rb << " & 0x3Fu; " << ra
        << " = (sh < 32u) ? (" << rs << " >> sh) : 0u; }\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Sraw:
    out << "    " << ra << " = sraw_u32(ctx, " << rs << ", " << rb << " & 0x3Fu);\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Srawi:
    out << "    " << ra << " = sraw_u32(ctx, " << rs << ", " << static_cast<int>(insn.sh) << "u);\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Rlwinm:
    out << "    " << ra << " = rlwinm(" << rs << ", " << static_cast<int>(insn.sh) << "u, "
        << static_cast<int>(insn.mb) << "u, " << static_cast<int>(insn.me) << "u);\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Rlwimi:
    out << "    " << ra << " = rlwimi(" << ra << ", " << rs << ", " << static_cast<int>(insn.sh) << "u, "
        << static_cast<int>(insn.mb) << "u, " << static_cast<int>(insn.me) << "u);\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;
  case PpcOp::Rlwnm:
    out << "    " << ra << " = rlwinm(" << rs << ", " << rb << " & 0x1Fu, "
        << static_cast<int>(insn.mb) << "u, " << static_cast<int>(insn.me) << "u);\n";
    if (insn.rc) out << "    cr_update_cr0(ctx, " << ra << ");\n";
    return true;

  // ---- Integer Loads & Stores ----
  case PpcOp::Lbz:  out << "    " << rd << " = mem.read_u8(" << ea_d(insn.ra, insn.simm) << ");\n"; return true;
  case PpcOp::Lbzu: out << "    { const std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; " << rd << " = mem.read_u8(ea); " << ra << " = ea; }\n"; return true;
  case PpcOp::Lbzx: out << "    " << rd << " = mem.read_u8(" << ea_x(insn.ra, insn.rb) << ");\n"; return true;
  case PpcOp::Lbzux:out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; " << rd << " = mem.read_u8(ea); " << ra << " = ea; }\n"; return true;

  case PpcOp::Lhz:  out << "    " << rd << " = mem.read_u16(" << ea_d(insn.ra, insn.simm) << ");\n"; return true;
  case PpcOp::Lhzu: out << "    { const std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; " << rd << " = mem.read_u16(ea); " << ra << " = ea; }\n"; return true;
  case PpcOp::Lhzx: out << "    " << rd << " = mem.read_u16(" << ea_x(insn.ra, insn.rb) << ");\n"; return true;
  case PpcOp::Lhzux:out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; " << rd << " = mem.read_u16(ea); " << ra << " = ea; }\n"; return true;

  case PpcOp::Lha:  out << "    " << rd << " = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(mem.read_u16(" << ea_d(insn.ra, insn.simm) << "))));\n"; return true;
  case PpcOp::Lhau: out << "    { const std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; " << rd << " = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(mem.read_u16(ea)))); " << ra << " = ea; }\n"; return true;
  case PpcOp::Lhax: out << "    " << rd << " = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(mem.read_u16(" << ea_x(insn.ra, insn.rb) << "))));\n"; return true;
  case PpcOp::Lhaux:out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; " << rd << " = static_cast<std::uint32_t>(static_cast<std::int32_t>(static_cast<std::int16_t>(mem.read_u16(ea)))); " << ra << " = ea; }\n"; return true;

  case PpcOp::Lwz:  out << "    " << rd << " = mem.read_u32(" << ea_d(insn.ra, insn.simm) << ");\n"; return true;
  case PpcOp::Lwzu: out << "    { const std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; " << rd << " = mem.read_u32(ea); " << ra << " = ea; }\n"; return true;
  case PpcOp::Lwzx: out << "    " << rd << " = mem.read_u32(" << ea_x(insn.ra, insn.rb) << ");\n"; return true;
  case PpcOp::Lwzux:out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; " << rd << " = mem.read_u32(ea); " << ra << " = ea; }\n"; return true;

  case PpcOp::Lhbrx:out << "    " << rd << " = std::byteswap(mem.read_u16(" << ea_x(insn.ra, insn.rb) << "));\n"; return true;
  case PpcOp::Lwbrx:out << "    " << rd << " = std::byteswap(mem.read_u32(" << ea_x(insn.ra, insn.rb) << "));\n"; return true;
  case PpcOp::Lmw:
    out << "    { std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; for (int r = "
        << static_cast<int>(insn.rd) << "; r <= 31; ++r, ea += 4u) ctx.gpr[r] = mem.read_u32(ea); }\n";
    return true;
  case PpcOp::Lwarx:
    out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; " << rd
        << " = mem.read_u32(ea); ctx.reserve_addr = ea; ctx.reserve_valid = true; }\n";
    return true;

  case PpcOp::Stb:  out << "    mem.write_u8(" << ea_d(insn.ra, insn.simm) << ", static_cast<std::uint8_t>(" << rs << "));\n"; return true;
  case PpcOp::Stbu: out << "    { const std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; mem.write_u8(ea, static_cast<std::uint8_t>(" << rs << ")); " << ra << " = ea; }\n"; return true;
  case PpcOp::Stbx: out << "    mem.write_u8(" << ea_x(insn.ra, insn.rb) << ", static_cast<std::uint8_t>(" << rs << "));\n"; return true;
  case PpcOp::Stbux:out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; mem.write_u8(ea, static_cast<std::uint8_t>(" << rs << ")); " << ra << " = ea; }\n"; return true;

  case PpcOp::Sth:  out << "    mem.write_u16(" << ea_d(insn.ra, insn.simm) << ", static_cast<std::uint16_t>(" << rs << "));\n"; return true;
  case PpcOp::Sthu: out << "    { const std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; mem.write_u16(ea, static_cast<std::uint16_t>(" << rs << ")); " << ra << " = ea; }\n"; return true;
  case PpcOp::Sthx: out << "    mem.write_u16(" << ea_x(insn.ra, insn.rb) << ", static_cast<std::uint16_t>(" << rs << "));\n"; return true;
  case PpcOp::Sthux:out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; mem.write_u16(ea, static_cast<std::uint16_t>(" << rs << ")); " << ra << " = ea; }\n"; return true;

  case PpcOp::Stw:  out << "    mem.write_u32(" << ea_d(insn.ra, insn.simm) << ", " << rs << ");\n"; return true;
  case PpcOp::Stwu: out << "    { const std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; mem.write_u32(ea, " << rs << "); " << ra << " = ea; }\n"; return true;
  case PpcOp::Stwx: out << "    mem.write_u32(" << ea_x(insn.ra, insn.rb) << ", " << rs << ");\n"; return true;
  case PpcOp::Stwux:out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; mem.write_u32(ea, " << rs << "); " << ra << " = ea; }\n"; return true;

  case PpcOp::Sthbrx:out << "    mem.write_u16(" << ea_x(insn.ra, insn.rb) << ", std::byteswap(static_cast<std::uint16_t>(" << rs << ")));\n"; return true;
  case PpcOp::Stwbrx:out << "    mem.write_u32(" << ea_x(insn.ra, insn.rb) << ", std::byteswap(" << rs << "));\n"; return true;
  case PpcOp::Stmw:
    out << "    { std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; for (int r = "
        << static_cast<int>(insn.rd) << "; r <= 31; ++r, ea += 4u) mem.write_u32(ea, ctx.gpr[r]); }\n";
    return true;
  case PpcOp::StwcxDot:
    out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb)
        << "; const bool ok = ctx.reserve_valid && (ctx.reserve_addr == ea); if (ok) mem.write_u32(ea, "
        << rs << "); ctx.reserve_valid = false; cr_set_field(ctx, 0, (ok ? 2u : 0u) | (xer_so(ctx) ? 1u : 0u)); }\n";
    return true;

  // ---- Floating-point Loads & Stores ----
  case PpcOp::Lfs:  out << "    " << frd << ".set_s(mem.read_f32(" << ea_d(insn.ra, insn.simm) << "));\n"; return true;
  case PpcOp::Lfsu: out << "    { const std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; " << frd << ".set_s(mem.read_f32(ea)); " << ra << " = ea; }\n"; return true;
  case PpcOp::Lfsx: out << "    " << frd << ".set_s(mem.read_f32(" << ea_x(insn.ra, insn.rb) << "));\n"; return true;
  case PpcOp::Lfsux:out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; " << frd << ".set_s(mem.read_f32(ea)); " << ra << " = ea; }\n"; return true;

  case PpcOp::Lfd:  out << "    " << frd << ".set_d(mem.read_f64(" << ea_d(insn.ra, insn.simm) << "));\n"; return true;
  case PpcOp::Lfdu: out << "    { const std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; " << frd << ".set_d(mem.read_f64(ea)); " << ra << " = ea; }\n"; return true;
  case PpcOp::Lfdx: out << "    " << frd << ".set_d(mem.read_f64(" << ea_x(insn.ra, insn.rb) << "));\n"; return true;
  case PpcOp::Lfdux:out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; " << frd << ".set_d(mem.read_f64(ea)); " << ra << " = ea; }\n"; return true;

  case PpcOp::Stfs:  out << "    mem.write_f32(" << ea_d(insn.ra, insn.simm) << ", static_cast<float>(" << frs << ".d()));\n"; return true;
  case PpcOp::Stfsu: out << "    { const std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; mem.write_f32(ea, static_cast<float>(" << frs << ".d())); " << ra << " = ea; }\n"; return true;
  case PpcOp::Stfsx: out << "    mem.write_f32(" << ea_x(insn.ra, insn.rb) << ", static_cast<float>(" << frs << ".d()));\n"; return true;
  case PpcOp::Stfsux:out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; mem.write_f32(ea, static_cast<float>(" << frs << ".d())); " << ra << " = ea; }\n"; return true;

  case PpcOp::Stfd:  out << "    mem.write_f64(" << ea_d(insn.ra, insn.simm) << ", " << frs << ".d());\n"; return true;
  case PpcOp::Stfdu: out << "    { const std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; mem.write_f64(ea, " << frs << ".d()); " << ra << " = ea; }\n"; return true;
  case PpcOp::Stfdx: out << "    mem.write_f64(" << ea_x(insn.ra, insn.rb) << ", " << frs << ".d());\n"; return true;
  case PpcOp::Stfdux:out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; mem.write_f64(ea, " << frs << ".d()); " << ra << " = ea; }\n"; return true;
  case PpcOp::Stfiwx:out << "    mem.write_u32(" << ea_x(insn.ra, insn.rb) << ", static_cast<std::uint32_t>(" << frs << ".ps0_u64() & 0xFFFFFFFFULL));\n"; return true;

  // ---- Paired-Single Quantized Loads & Stores ----
  case PpcOp::PsqL:
    out << "    psq_load(ctx, mem, " << static_cast<int>(insn.rd) << "u, " << ea_d(insn.ra, insn.simm)
        << ", " << (insn.ps_w ? "true" : "false") << ", " << static_cast<int>(insn.ps_i) << "u);\n";
    return true;
  case PpcOp::PsqLu:
    out << "    { const std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; psq_load(ctx, mem, "
        << static_cast<int>(insn.rd) << "u, ea, " << (insn.ps_w ? "true" : "false") << ", "
        << static_cast<int>(insn.ps_i) << "u); " << ra << " = ea; }\n";
    return true;
  case PpcOp::PsqLx:
    out << "    psq_load(ctx, mem, " << static_cast<int>(insn.rd) << "u, " << ea_x(insn.ra, insn.rb)
        << ", " << (insn.ps_w ? "true" : "false") << ", " << static_cast<int>(insn.ps_i) << "u);\n";
    return true;
  case PpcOp::PsqLux:
    out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; psq_load(ctx, mem, "
        << static_cast<int>(insn.rd) << "u, ea, " << (insn.ps_w ? "true" : "false") << ", "
        << static_cast<int>(insn.ps_i) << "u); " << ra << " = ea; }\n";
    return true;
  case PpcOp::PsqSt:
    out << "    psq_store(ctx, mem, " << static_cast<int>(insn.rd) << "u, " << ea_d(insn.ra, insn.simm)
        << ", " << (insn.ps_w ? "true" : "false") << ", " << static_cast<int>(insn.ps_i) << "u);\n";
    return true;
  case PpcOp::PsqStu:
    out << "    { const std::uint32_t ea = " << ea_d(insn.ra, insn.simm) << "; psq_store(ctx, mem, "
        << static_cast<int>(insn.rd) << "u, ea, " << (insn.ps_w ? "true" : "false") << ", "
        << static_cast<int>(insn.ps_i) << "u); " << ra << " = ea; }\n";
    return true;
  case PpcOp::PsqStx:
    out << "    psq_store(ctx, mem, " << static_cast<int>(insn.rd) << "u, " << ea_x(insn.ra, insn.rb)
        << ", " << (insn.ps_w ? "true" : "false") << ", " << static_cast<int>(insn.ps_i) << "u);\n";
    return true;
  case PpcOp::PsqStux:
    out << "    { const std::uint32_t ea = " << ea_x(insn.ra, insn.rb) << "; psq_store(ctx, mem, "
        << static_cast<int>(insn.rd) << "u, ea, " << (insn.ps_w ? "true" : "false") << ", "
        << static_cast<int>(insn.ps_i) << "u); " << ra << " = ea; }\n";
    return true;

  // ---- Branches & CR ----
  case PpcOp::B: {
    const std::uint32_t target = insn.aa ? static_cast<std::uint32_t>(insn.li)
                                         : (addr + static_cast<std::uint32_t>(insn.li));
    if (insn.lk) {
      out << "    ctx.lr = " << addr_expr(addr + 4u) << ";\n";
      call_or_dispatch(target, false);
    } else if (target == addr) {
      out << "    if (disp) disp->halt_now(\"Guest infinite self-loop at 0x" << hex32_bare(addr) << "\");\n"
          << "    return;\n";
    } else if (target >= fn.entry_addr && target < fn.end_addr) {
      if (target <= addr) {
        out << "    if (disp && disp->poll_watchdog(" << addr_expr(addr) << ")) return;\n";
      }
      out << "    goto L_" << hex32_bare(target) << ";\n";
    } else {
      call_or_dispatch(target, true);
    }
    return true;
  }
  case PpcOp::Bc: {
    const std::uint32_t target = insn.aa ? static_cast<std::uint32_t>(insn.bd)
                                         : (addr + static_cast<std::uint32_t>(insn.bd));
    emit_branch_cond(out, insn);
    if (insn.lk) {
      out << "      ctx.lr = " << addr_expr(addr + 4u) << ";\n";
      out << "  ";
      call_or_dispatch(target, false);
    } else if (target >= fn.entry_addr && target < fn.end_addr) {
      if (target <= addr) {
        out << "      if (disp && disp->poll_watchdog(" << addr_expr(addr) << ")) return;\n";
      }
      out << "      goto L_" << hex32_bare(target) << ";\n";
    } else {
      out << "  ";
      call_or_dispatch(target, true);
    }
    out << "    }\n";
    return true;
  }
  case PpcOp::Bclr: {
    if (!insn.lk && (insn.bo & 0x14u) == 0x14u) {
      out << "    return;\n";
      return true;
    }
    emit_branch_cond(out, insn);
    if (insn.lk) {
      out << "      const std::uint32_t target = ctx.lr & ~3u;\n";
      out << "      ctx.lr = " << addr_expr(addr + 4u) << ";\n";
      out << "      if (disp) disp->call(target, ctx, mem);\n";
    } else {
      out << "      return;\n";
    }
    out << "    }\n";
    return true;
  }
  case PpcOp::Bcctr: {
    emit_branch_cond(out, insn);
    if (insn.lk) {
      out << "      ctx.lr = " << addr_expr(addr + 4u) << ";\n";
      out << "      if (disp) disp->call(ctx.ctr & ~3u, ctx, mem);\n";
    } else if (!fn.switch_targets.empty()) {
      out << "      switch (" << (g_rel != nullptr ? "(ctx.ctr & ~3u) - " + g_bias_expr : std::string("ctx.ctr & ~3u")) << ") {\n";
      for (std::uint32_t t : fn.switch_targets) {
        out << "      case " << hex32(t) << ": goto L_" << hex32_bare(t) << ";\n";
      }
      out << "      default:\n";
      out << "        if (disp) disp->call(ctx.ctr & ~3u, ctx, mem);\n";
      out << "        return;\n";
      out << "      }\n";
    } else {
      out << "      if (disp) disp->call(ctx.ctr & ~3u, ctx, mem);\n";
      out << "      return;\n";
    }
    out << "    }\n";
    return true;
  }
  case PpcOp::Crand:  out << "    cr_set_bit(ctx, " << int(insn.rd) << "u, cr_get_bit(ctx, " << int(insn.ra) << "u) && cr_get_bit(ctx, " << int(insn.rb) << "u));\n"; return true;
  case PpcOp::Crandc: out << "    cr_set_bit(ctx, " << int(insn.rd) << "u, cr_get_bit(ctx, " << int(insn.ra) << "u) && !cr_get_bit(ctx, " << int(insn.rb) << "u));\n"; return true;
  case PpcOp::Creqv:  out << "    cr_set_bit(ctx, " << int(insn.rd) << "u, cr_get_bit(ctx, " << int(insn.ra) << "u) == cr_get_bit(ctx, " << int(insn.rb) << "u));\n"; return true;
  case PpcOp::Crnand: out << "    cr_set_bit(ctx, " << int(insn.rd) << "u, !(cr_get_bit(ctx, " << int(insn.ra) << "u) && cr_get_bit(ctx, " << int(insn.rb) << "u)));\n"; return true;
  case PpcOp::Crnor:  out << "    cr_set_bit(ctx, " << int(insn.rd) << "u, !(cr_get_bit(ctx, " << int(insn.ra) << "u) || cr_get_bit(ctx, " << int(insn.rb) << "u)));\n"; return true;
  case PpcOp::Cror:   out << "    cr_set_bit(ctx, " << int(insn.rd) << "u, cr_get_bit(ctx, " << int(insn.ra) << "u) || cr_get_bit(ctx, " << int(insn.rb) << "u));\n"; return true;
  case PpcOp::Crorc:  out << "    cr_set_bit(ctx, " << int(insn.rd) << "u, cr_get_bit(ctx, " << int(insn.ra) << "u) || !cr_get_bit(ctx, " << int(insn.rb) << "u));\n"; return true;
  case PpcOp::Crxor:  out << "    cr_set_bit(ctx, " << int(insn.rd) << "u, cr_get_bit(ctx, " << int(insn.ra) << "u) != cr_get_bit(ctx, " << int(insn.rb) << "u));\n"; return true;
  case PpcOp::Mcrf:   out << "    cr_set_field(ctx, " << int(insn.crfd) << "u, cr_get_field(ctx, " << int(insn.crfs) << "u));\n"; return true;
  case PpcOp::Mfcr:   out << "    " << rd << " = ctx.cr;\n"; return true;
  case PpcOp::Mtcrf:
    out << "    { const std::uint32_t fxm = " << static_cast<int>(insn.fm) << "u; for (std::uint32_t f = 0; f < 8u; ++f) if ((fxm >> (7u - f)) & 1u) cr_set_field(ctx, f, (" << rs << " >> ((7u - f) * 4u)) & 0xFu); }\n";
    return true;
  case PpcOp::Mcrxr:
    out << "    cr_set_field(ctx, " << int(insn.crfd) << "u, (ctx.xer >> 28) & 0xFu); ctx.xer &= 0x0FFFFFFFu;\n";
    return true;

  // ---- SPR / System / Cache ----
  case PpcOp::Mfspr:
    if (insn.spr == 1) out << "    " << rd << " = ctx.xer;\n";
    else if (insn.spr == 8) out << "    " << rd << " = ctx.lr;\n";
    else if (insn.spr == 9) out << "    " << rd << " = ctx.ctr;\n";
    else if (insn.spr == 22) out << "    " << rd << " = disp ? disp->mfdec(ctx) : ctx.dec;\n";
    else if (insn.spr == 26) out << "    " << rd << " = ctx.srr0;\n";
    else if (insn.spr == 27) out << "    " << rd << " = ctx.srr1;\n";
    else if (insn.spr >= 272 && insn.spr <= 275) out << "    " << rd << " = ctx.sprg[" << (insn.spr - 272) << "];\n";
    else if (insn.spr >= 912 && insn.spr <= 919) out << "    " << rd << " = ctx.gqr[" << (insn.spr - 912) << "];\n";
    else if (insn.spr == 920) out << "    " << rd << " = ctx.hid2 & ~0xF0u;\n"; // DMAQL: queue always empty
    else if (insn.spr == 922) out << "    " << rd << " = ctx.dma_u;\n";
    else if (insn.spr == 923) out << "    " << rd << " = ctx.dma_l;\n";
    else out << "    " << rd << " = 0u; /* spr " << insn.spr << " */\n";
    return true;
  case PpcOp::Mtspr:
    if (insn.spr == 1) out << "    ctx.xer = " << rs << ";\n";
    else if (insn.spr == 8) out << "    ctx.lr = " << rs << ";\n";
    else if (insn.spr == 9) out << "    ctx.ctr = " << rs << ";\n";
    else if (insn.spr == 22) out << "    ctx.dec = " << rs << "; if (disp) disp->mtdec(ctx, ctx.dec);\n";
    else if (insn.spr == 26) out << "    ctx.srr0 = " << rs << ";\n";
    else if (insn.spr == 27) out << "    ctx.srr1 = " << rs << ";\n";
    else if (insn.spr >= 272 && insn.spr <= 275) out << "    ctx.sprg[" << (insn.spr - 272) << "] = " << rs << ";\n";
    else if (insn.spr >= 912 && insn.spr <= 919) out << "    ctx.gqr[" << (insn.spr - 912) << "] = " << rs << ";\n";
    else if (insn.spr == 920) out << "    ctx.hid2 = " << rs << ";\n";
    else if (insn.spr == 922) out << "    ctx.dma_u = " << rs << ";\n";
    else if (insn.spr == 923) out << "    ppc_cache_dma(ctx, mem, " << rs << ");\n";
    else out << "    /* mtspr " << insn.spr << " */;\n";
    return true;
  case PpcOp::Mftb:
    if (insn.spr == 269) out << "    " << rd << " = ppc_read_tbu(ctx);\n";
    else out << "    " << rd << " = ppc_read_tbl(ctx);\n";
    return true;
  case PpcOp::Mfmsr: out << "    " << rd << " = ctx.msr;\n"; return true;
  case PpcOp::Mtmsr:
    out << "    ctx.msr = " << rs << "; if ((ctx.msr & 0x8000u) != 0u && disp) disp->check_interrupts(ctx, mem);\n";
    return true;
  case PpcOp::Dcbz:
  case PpcOp::DcbzL:
    out << "    { const std::uint32_t ea = (" << ea_x(insn.ra, insn.rb) << ") & ~31u; std::uint8_t z[32]{}; mem.write_bytes(ea, z, 32); }\n";
    return true;
  case PpcOp::Sync:
  case PpcOp::Isync:
  case PpcOp::Eieio:
  case PpcOp::Dcbf:
  case PpcOp::Dcbi:
  case PpcOp::Dcbst:
  case PpcOp::Dcbt:
  case PpcOp::Dcbtst:
  case PpcOp::Icbi:
  case PpcOp::Mfsr:
  case PpcOp::Mtsr:
  case PpcOp::Mfsrin:
  case PpcOp::Mtsrin:
  case PpcOp::Tlbie:
  case PpcOp::Tlbsync:
  case PpcOp::Sc:
  case PpcOp::Rfi:
  case PpcOp::Tw:
  case PpcOp::Twi:
    out << "    /* " << insn_mnemonic(insn.op) << " */;\n";
    return true;

  // ---- Floating-point arithmetic ----
  case PpcOp::Fadd:   out << "    " << frd << ".set_d(" << fra << ".d() + " << frb << ".d());\n"; return true;
  case PpcOp::Fadds:  out << "    " << frd << ".set_s(static_cast<float>(" << fra << ".d() + " << frb << ".d()));\n"; return true;
  case PpcOp::Fsub:   out << "    " << frd << ".set_d(" << fra << ".d() - " << frb << ".d());\n"; return true;
  case PpcOp::Fsubs:  out << "    " << frd << ".set_s(static_cast<float>(" << fra << ".d() - " << frb << ".d()));\n"; return true;
  case PpcOp::Fmul:   out << "    " << frd << ".set_d(" << fra << ".d() * " << frc << ".d());\n"; return true;
  case PpcOp::Fmuls:  out << "    " << frd << ".set_s(static_cast<float>(" << fra << ".d() * " << frc << ".d()));\n"; return true;
  case PpcOp::Fdiv:   out << "    " << frd << ".set_d(" << fra << ".d() / " << frb << ".d());\n"; return true;
  case PpcOp::Fdivs:  out << "    " << frd << ".set_s(static_cast<float>(" << fra << ".d() / " << frb << ".d()));\n"; return true;
  case PpcOp::Fmadd:  out << "    " << frd << ".set_d(std::fma(" << fra << ".d(), " << frc << ".d(), " << frb << ".d()));\n"; return true;
  case PpcOp::Fmadds: out << "    " << frd << ".set_s(static_cast<float>(std::fma(" << fra << ".d(), " << frc << ".d(), " << frb << ".d())));\n"; return true;
  case PpcOp::Fmsub:  out << "    " << frd << ".set_d(std::fma(" << fra << ".d(), " << frc << ".d(), -" << frb << ".d()));\n"; return true;
  case PpcOp::Fmsubs: out << "    " << frd << ".set_s(static_cast<float>(std::fma(" << fra << ".d(), " << frc << ".d(), -" << frb << ".d())));\n"; return true;
  case PpcOp::Fnmadd: out << "    " << frd << ".set_d(-std::fma(" << fra << ".d(), " << frc << ".d(), " << frb << ".d()));\n"; return true;
  case PpcOp::Fnmadds:out << "    " << frd << ".set_s(static_cast<float>(-std::fma(" << fra << ".d(), " << frc << ".d(), " << frb << ".d())));\n"; return true;
  case PpcOp::Fnmsub: out << "    " << frd << ".set_d(-std::fma(" << fra << ".d(), " << frc << ".d(), -" << frb << ".d()));\n"; return true;
  case PpcOp::Fnmsubs:out << "    " << frd << ".set_s(static_cast<float>(-std::fma(" << fra << ".d(), " << frc << ".d(), -" << frb << ".d())));\n"; return true;
  case PpcOp::Fmr:    out << "    " << frd << ".set_d(" << frb << ".d());\n"; return true;
  case PpcOp::Fneg:   out << "    " << frd << ".set_d(-" << frb << ".d());\n"; return true;
  case PpcOp::Fabs:   out << "    " << frd << ".set_d(std::fabs(" << frb << ".d()));\n"; return true;
  case PpcOp::Fnabs:  out << "    " << frd << ".set_d(-std::fabs(" << frb << ".d()));\n"; return true;
  case PpcOp::Frsp:   out << "    " << frd << ".set_s(static_cast<float>(" << frb << ".d()));\n"; return true;
  case PpcOp::Fctiw:  out << "    " << frd << ".set_ps0_u64(ppc_fctiw(" << frb << ".d()));\n"; return true;
  case PpcOp::Fctiwz: out << "    " << frd << ".set_ps0_u64(ppc_fctiwz(" << frb << ".d()));\n"; return true;
  case PpcOp::Fres:   out << "    " << frd << ".set_s(static_cast<float>(ppc_fres(" << frb << ".d())));\n"; return true;
  case PpcOp::Frsqrte:out << "    " << frd << ".set_d(ppc_frsqrte(" << frb << ".d()));\n"; return true;
  case PpcOp::Fsel:   out << "    " << frd << ".set_d(ppc_fsel(" << fra << ".d(), " << frc << ".d(), " << frb << ".d()));\n"; return true;
  case PpcOp::Fcmpu:
  case PpcOp::Fcmpo:  out << "    cr_set_f64(ctx, " << int(insn.crfd) << "u, " << fra << ".d(), " << frb << ".d());\n"; return true;
  case PpcOp::Mffs:   out << "    " << frd << ".set_ps0_u64(static_cast<std::uint64_t>(ctx.fpscr));\n"; return true;
  case PpcOp::Mcrfs:  out << "    cr_set_field(ctx, " << int(insn.crfd) << "u, (ctx.fpscr >> ((7u - " << int(insn.crfs) << "u) * 4u)) & 0xFu);\n"; return true;
  case PpcOp::Mtfsb0: out << "    ctx.fpscr &= ~(1u << (31u - " << int(insn.rd) << "u));\n"; return true;
  case PpcOp::Mtfsb1: out << "    ctx.fpscr |= (1u << (31u - " << int(insn.rd) << "u));\n"; return true;
  case PpcOp::Mtfsf:  out << "    ctx.fpscr = static_cast<std::uint32_t>(" << frb << ".ps0_u64() & 0xFFFFFFFFULL);\n"; return true;
  case PpcOp::Mtfsfi: out << "    { const std::uint32_t sh = (7u - " << int(insn.crfd) << "u) * 4u; ctx.fpscr = (ctx.fpscr & ~(0xFu << sh)) | (" << int(insn.rb & 0xFu) << "u << sh); }\n"; return true;

  // ---- Broadway Paired Singles (op 4) ----
  case PpcOp::PsAdd:
    out << "    " << frd << ".set_ps(ppc_frsp(" << fra << ".ps0 + " << frb << ".ps0), ppc_frsp(" << fra << ".ps1 + " << frb << ".ps1));\n";
    return true;
  case PpcOp::PsSub:
    out << "    " << frd << ".set_ps(ppc_frsp(" << fra << ".ps0 - " << frb << ".ps0), ppc_frsp(" << fra << ".ps1 - " << frb << ".ps1));\n";
    return true;
  case PpcOp::PsMul:
    out << "    " << frd << ".set_ps(ppc_frsp(" << fra << ".ps0 * " << frc << ".ps0), ppc_frsp(" << fra << ".ps1 * " << frc << ".ps1));\n";
    return true;
  case PpcOp::PsDiv:
    out << "    " << frd << ".set_ps(ppc_frsp(" << fra << ".ps0 / " << frb << ".ps0), ppc_frsp(" << fra << ".ps1 / " << frb << ".ps1));\n";
    return true;
  case PpcOp::PsMadd:
    out << "    " << frd << ".set_ps(ppc_frsp(std::fma(" << fra << ".ps0, " << frc << ".ps0, " << frb << ".ps0)), ppc_frsp(std::fma(" << fra << ".ps1, " << frc << ".ps1, " << frb << ".ps1)));\n";
    return true;
  case PpcOp::PsMsub:
    out << "    " << frd << ".set_ps(ppc_frsp(std::fma(" << fra << ".ps0, " << frc << ".ps0, -" << frb << ".ps0)), ppc_frsp(std::fma(" << fra << ".ps1, " << frc << ".ps1, -" << frb << ".ps1)));\n";
    return true;
  case PpcOp::PsNmadd:
    out << "    " << frd << ".set_ps(ppc_frsp(-std::fma(" << fra << ".ps0, " << frc << ".ps0, " << frb << ".ps0)), ppc_frsp(-std::fma(" << fra << ".ps1, " << frc << ".ps1, " << frb << ".ps1)));\n";
    return true;
  case PpcOp::PsNmsub:
    out << "    " << frd << ".set_ps(ppc_frsp(-std::fma(" << fra << ".ps0, " << frc << ".ps0, -" << frb << ".ps0)), ppc_frsp(-std::fma(" << fra << ".ps1, " << frc << ".ps1, -" << frb << ".ps1)));\n";
    return true;
  case PpcOp::PsMadds0:
    out << "    { const double c0 = " << frc << ".ps0; " << frd << ".set_ps(ppc_frsp(std::fma(" << fra << ".ps0, c0, " << frb << ".ps0)), ppc_frsp(std::fma(" << fra << ".ps1, c0, " << frb << ".ps1))); }\n";
    return true;
  case PpcOp::PsMadds1:
    out << "    { const double c1 = " << frc << ".ps1; " << frd << ".set_ps(ppc_frsp(std::fma(" << fra << ".ps0, c1, " << frb << ".ps0)), ppc_frsp(std::fma(" << fra << ".ps1, c1, " << frb << ".ps1))); }\n";
    return true;
  case PpcOp::PsMuls0:
    out << "    { const double c0 = " << frc << ".ps0; " << frd << ".set_ps(ppc_frsp(" << fra << ".ps0 * c0), ppc_frsp(" << fra << ".ps1 * c0)); }\n";
    return true;
  case PpcOp::PsMuls1:
    out << "    { const double c1 = " << frc << ".ps1; " << frd << ".set_ps(ppc_frsp(" << fra << ".ps0 * c1), ppc_frsp(" << fra << ".ps1 * c1)); }\n";
    return true;
  case PpcOp::PsSum0:
    out << "    " << frd << ".set_ps(ppc_frsp(" << fra << ".ps0 + " << frb << ".ps1), " << frc << ".ps1);\n";
    return true;
  case PpcOp::PsSum1:
    out << "    " << frd << ".set_ps(" << frc << ".ps0, ppc_frsp(" << fra << ".ps0 + " << frb << ".ps1));\n";
    return true;
  case PpcOp::PsMerge00:
    out << "    " << frd << ".set_ps(" << fra << ".ps0, " << frb << ".ps0);\n";
    return true;
  case PpcOp::PsMerge01:
    out << "    " << frd << ".set_ps(" << fra << ".ps0, " << frb << ".ps1);\n";
    return true;
  case PpcOp::PsMerge10:
    out << "    " << frd << ".set_ps(" << fra << ".ps1, " << frb << ".ps0);\n";
    return true;
  case PpcOp::PsMerge11:
    out << "    " << frd << ".set_ps(" << fra << ".ps1, " << frb << ".ps1);\n";
    return true;
  case PpcOp::PsMr:
    out << "    " << frd << " = " << frb << ";\n";
    return true;
  case PpcOp::PsNeg:
    out << "    " << frd << ".set_ps(-" << frb << ".ps0, -" << frb << ".ps1);\n";
    return true;
  case PpcOp::PsAbs:
    out << "    " << frd << ".set_ps(std::fabs(" << frb << ".ps0), std::fabs(" << frb << ".ps1));\n";
    return true;
  case PpcOp::PsNabs:
    out << "    " << frd << ".set_ps(-std::fabs(" << frb << ".ps0), -std::fabs(" << frb << ".ps1));\n";
    return true;
  case PpcOp::PsSel:
    out << "    " << frd << ".set_ps(ppc_fsel(" << fra << ".ps0, " << frc << ".ps0, " << frb << ".ps0), ppc_fsel(" << fra << ".ps1, " << frc << ".ps1, " << frb << ".ps1));\n";
    return true;
  case PpcOp::PsRes:
    out << "    " << frd << ".set_ps(ppc_frsp(ppc_fres(" << frb << ".ps0)), ppc_frsp(ppc_fres(" << frb << ".ps1)));\n";
    return true;
  case PpcOp::PsRsqrte:
    out << "    " << frd << ".set_ps(ppc_frsp(ppc_frsqrte(" << frb << ".ps0)), ppc_frsp(ppc_frsqrte(" << frb << ".ps1)));\n";
    return true;
  case PpcOp::PsCmpu0:
  case PpcOp::PsCmpo0:
    out << "    cr_set_f64(ctx, " << int(insn.crfd) << "u, " << fra << ".ps0, " << frb << ".ps0);\n";
    return true;
  case PpcOp::PsCmpu1:
  case PpcOp::PsCmpo1:
    out << "    cr_set_f64(ctx, " << int(insn.crfd) << "u, " << fra << ".ps1, " << frb << ".ps1);\n";
    return true;

  default:
    ++fallback_count;
    out << "    /* UNIMPLEMENTED " << insn_mnemonic(insn.op) << " raw=" << hex32(insn.raw) << " */;\n";
    return false;
  }
}

} // namespace

bool emit_cpp_module(const AnalysisResult& analysis,
                     const EmitOptions& opts,
                     EmitStats& out_stats,
                     std::string* error_out) {
  out_stats = EmitStats{};
  const bool relocatable = analysis.reloc.enabled;
  g_rel = relocatable ? &analysis.reloc : nullptr;
  g_bias_expr = "mpt::generated::" + opts.module_prefix + "::g_rso_bias";
  struct ClearRel {
    ~ClearRel() { g_rel = nullptr; }
  } clear_rel;
  std::vector<const FunctionInfo*> selected;

  if (opts.single_func_addr != 0) {
    const FunctionInfo* root = analysis.find_function(opts.single_func_addr);
    if (!root) {
      if (error_out) {
        *error_out = "Requested function address not found in analyzed DOL: " + hex32(opts.single_func_addr);
      }
      return false;
    }
    std::unordered_set<std::uint32_t> visited;
    std::queue<const FunctionInfo*> q;
    q.push(root);
    visited.insert(root->entry_addr);
    while (!q.empty()) {
      const FunctionInfo* cur = q.front();
      q.pop();
      selected.push_back(cur);
      if (opts.max_functions > 0 && selected.size() >= opts.max_functions) {
        break;
      }
      for (std::uint32_t callee : cur->direct_callees) {
        if (!visited.contains(callee)) {
          if (const FunctionInfo* cf = analysis.find_function(callee)) {
            visited.insert(callee);
            q.push(cf);
          }
        }
      }
    }
  } else {
    selected.reserve(analysis.functions.size());
    for (const auto& f : analysis.functions) {
      selected.push_back(&f);
      if (opts.max_functions > 0 && selected.size() >= opts.max_functions) {
        break;
      }
    }
  }

  std::sort(selected.begin(), selected.end(), [](const FunctionInfo* a, const FunctionInfo* b) {
    return a->entry_addr < b->entry_addr;
  });

  std::unordered_set<std::uint32_t> emitted_set;
  emitted_set.reserve(selected.size());
  for (const auto* f : selected) {
    emitted_set.insert(f->entry_addr);
  }

  // Write shared header `<prefix>_decls.hpp`
  {
    std::ostringstream hdr;
    hdr << "#pragma once\n"
        << "#include \"mpt/memory/guest_memory.hpp\"\n"
        << "#include \"mpt/runtime/dispatch.hpp\"\n"
        << "#include \"mpt/runtime/gamelib_abi.hpp\"\n"
        << "#include \"mpt/runtime/ppc_context.hpp\"\n"
        << "#include \"mpt/runtime/ppc_helpers.hpp\"\n"
        << "#include <span>\n\n"
        << "#if defined(__clang__) || defined(__GNUC__)\n"
        << "#define MPT_WEAK_FUNC __attribute__((weak))\n"
        << "#else\n"
        << "#define MPT_WEAK_FUNC\n"
        << "#endif\n\n"
        << "namespace mpt::generated::" << opts.module_prefix << " {\n"
        << "inline mpt::rt::RuntimeDispatcher* g_dispatcher = nullptr;\n"
        << "inline void set_dispatcher(mpt::rt::RuntimeDispatcher* d) { g_dispatcher = d; }\n"
        << "std::span<const mpt::rt::GuestFunctionEntry> function_table();\n";
    if (relocatable) {
      hdr << "// Runtime bias of this relocatable module: guest link base - " << hex32(analysis.reloc.fake_base) << "\n"
          << "inline std::uint32_t g_rso_bias = 0;\n"
          << "extern const mpt::rt::MptRsoModule kRsoModule;\n";
    }
    hdr << "} // namespace\n\n";

    for (const auto* f : selected) {
      hdr << "void " << f->name << "(mpt::rt::PpcContext& ctx, mpt::mem::GuestMemory& mem);\n";
    }
    const std::string s = hdr.str();
    if (!mpt::platform::atomic_write_file(
            opts.output_dir / (opts.module_prefix + "_decls.hpp"),
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()),
            error_out)) {
      return false;
    }
  }

  // Emit function chunks
  const std::size_t per_chunk = std::max<std::size_t>(1, opts.functions_per_chunk);
  std::size_t chunk_idx = 0;
  for (std::size_t start = 0; start < selected.size(); start += per_chunk, ++chunk_idx) {
    const std::size_t end = std::min(selected.size(), start + per_chunk);
    std::ostringstream cpp;
    cpp << "#include \"" << opts.module_prefix << "_decls.hpp\"\n"
        << "#include <bit>\n"
        << "#include <cmath>\n\n"
        << "using namespace mpt::rt;\n"
        << "namespace { inline mpt::rt::RuntimeDispatcher* get_disp() { return mpt::generated::"
        << opts.module_prefix << "::g_dispatcher; } }\n\n";

    for (std::size_t fi = start; fi < end; ++fi) {
      const FunctionInfo* fn = selected[fi];
      std::unordered_set<std::uint32_t> label_set(
          fn->internal_branch_targets.begin(), fn->internal_branch_targets.end());
      // Code patches in this function: the original word must match, and every jump a patch adds
      // must stay inside the function (it becomes a label).
      std::unordered_map<std::uint32_t, const CodePatch*> fn_patches;
      for (const CodePatch& p : opts.patches) {
        if (p.addr < fn->entry_addr || p.addr >= fn->end_addr) {
          continue;
        }
        const auto word = analysis.read_word(p.addr);
        std::uint32_t jump = 0;
        if (p.kind == CodePatch::Kind::Hook) {
          jump = p.resume;
        } else {
          const PpcInsn r = decode_ppc(p.replacement);
          if (r.op == PpcOp::B) {
            jump = (r.lk || r.aa) ? 0xFFFFFFFFu : p.addr + static_cast<std::uint32_t>(r.li);
          } else if (r.op == PpcOp::Bc && !r.lk) {
            jump = r.aa ? 0xFFFFFFFFu : p.addr + static_cast<std::uint32_t>(r.bd);
          }
        }
        const bool jump_ok = jump == 0u || (jump >= fn->entry_addr && jump < fn->end_addr && (jump & 3u) == 0u);
        if (!word || *word != p.original || !jump_ok) {
          std::fprintf(stderr, "mpt_recomp: code patch at 0x%08X rejected (word 0x%08X, expected 0x%08X%s)\n",
                       p.addr, word ? *word : 0u, p.original, jump_ok ? "" : ", jump leaves the function");
          ++out_stats.patches_rejected;
          continue;
        }
        if (jump != 0u) {
          label_set.insert(jump);
        }
        fn_patches.emplace(p.addr, &p);
        ++out_stats.patches_applied;
      }

      cpp << "MPT_WEAK_FUNC void " << fn->name << "(PpcContext& ctx, mpt::mem::GuestMemory& mem) {\n"
          << "  (void)ctx;\n"
          << "  (void)mem;\n"
          << "  [[maybe_unused]] RuntimeDispatcher* disp = get_disp();\n";

      for (std::uint32_t addr = fn->entry_addr; addr < fn->end_addr; addr += 4u) {
        if (label_set.contains(addr)) {
          cpp << "  L_" << hex32_bare(addr) << ":\n";
        }
        const auto word = analysis.read_word(addr);
        if (!word) {
          break;
        }
        const PpcInsn insn = decode_ppc(*word);
        if (const auto pit = fn_patches.find(addr); pit != fn_patches.end()) {
          const CodePatch& p = *pit->second;
          const std::string on = "disp && disp->patch_on(" + std::to_string(p.group) + "u)";
          if (p.kind == CodePatch::Kind::Hook) {
            cpp << "    if (" << on << ") { disp->run_patch_hook(" << p.hook << "u, ctx, mem); goto L_"
                << hex32_bare(p.resume) << "; } // code patch: hook\n";
          } else if (const PpcInsn r = decode_ppc(p.replacement); r.op == PpcOp::B) {
            cpp << "    if (" << on << ") goto L_" << hex32_bare(addr + static_cast<std::uint32_t>(r.li))
                << "; // code patch: " << hex32(p.replacement) << "\n";
          } else {
            cpp << "    if (" << on << ") { // code patch: " << hex32(p.replacement) << "\n";
            emit_instruction(cpp, addr, r, *fn, analysis, emitted_set, false, out_stats.fallback_insns);
            cpp << "    } else {\n";
            emit_instruction(cpp, addr, insn, *fn, analysis, emitted_set, opts.emit_comments,
                             out_stats.fallback_insns);
            cpp << "    }\n";
            continue;
          }
        }
        emit_instruction(cpp, addr, insn, *fn, analysis, emitted_set,
                         opts.emit_comments, out_stats.fallback_insns);
      }

      if (fn->falls_through_to_next) {
        if (emitted_set.contains(fn->end_addr)) {
          cpp << "  fn_" << hex32_bare(fn->end_addr) << "(ctx, mem);\n";
        } else {
          cpp << "  if (disp) disp->call(" << addr_expr(fn->end_addr) << ", ctx, mem);\n";
        }
      }
      cpp << "}\n\n";
    }

    char chunk_name[64]{};
    std::snprintf(chunk_name, sizeof(chunk_name), "%s_%03zu.cpp", opts.module_prefix.c_str(), chunk_idx);
    const std::string s = cpp.str();
    if (!mpt::platform::atomic_write_file(
            opts.output_dir / chunk_name,
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()),
            error_out)) {
      return false;
    }
  }

  // Emit function table `<prefix>_table.cpp`
  {
    std::ostringstream tbl;
    tbl << "#include \"" << opts.module_prefix << "_decls.hpp\"\n\n"
        << "namespace mpt::generated::" << opts.module_prefix << " {\n"
        << "static constexpr mpt::rt::GuestFunctionEntry kTable[] = {\n";
    for (const auto* f : selected) {
      tbl << "  {" << hex32(f->entry_addr) << ", &" << f->name << "},\n";
    }
    tbl << "};\n"
        << "std::span<const mpt::rt::GuestFunctionEntry> function_table() {\n"
        << "  return kTable;\n"
        << "}\n"
        << "} // namespace\n\n";
    if (relocatable) {
      std::string escaped;
      for (const char c : analysis.reloc.name) {
        if (c == '\\' || c == '"') {
          escaped += '\\';
        }
        escaped += c;
      }
      const std::string ns = "mpt::generated::" + opts.module_prefix;
      tbl << "namespace " << ns << " {\n"
          << "const mpt::rt::MptRsoModule kRsoModule{\n"
          << "    \"" << escaped << "\",\n"
          << "    \"" << opts.module_prefix << "\",\n"
          << "    " << hex32(analysis.reloc.fake_base) << ","
          << " " << hex32(analysis.reloc.image_size) << ","
          << " " << analysis.reloc.section_count << "u,"
          << " " << hex32(analysis.reloc.name_offset) << ",\n"
          << "    kTable, sizeof(kTable) / sizeof(mpt::rt::GuestFunctionEntry),\n"
          << "    &g_rso_bias, &set_dispatcher,\n"
          << "};\n"
          << "} // namespace\n";
    } else {
      tbl << "#ifndef MPT_STATIC_MODULE\n"
        << "extern \"C\" MPT_GAMELIB_EXPORT const mpt::rt::MptGameLibTables* mpt_gamelib_tables() {\n"
        << "  static constexpr mpt::rt::MptGameLibTables kAbi{\n"
        << "      mpt::rt::kGameLibAbiVersion,\n"
        << "      \"" << opts.gamelib_id << "\",\n"
        << "      \"" << opts.module_prefix << "\",\n"
        << "      " << hex32(analysis.entry_point) << ",\n"
        << "      mpt::generated::" << opts.module_prefix << "::kTable,\n"
        << "      sizeof(mpt::generated::" << opts.module_prefix << "::kTable) / sizeof(mpt::rt::GuestFunctionEntry),\n"
        << "      &mpt::generated::" << opts.module_prefix << "::set_dispatcher,\n"
        << "  };\n"
        << "  return &kAbi;\n"
        << "}\n"
        << "#endif\n";
    }
    const std::string s = tbl.str();
    if (!mpt::platform::atomic_write_file(
            opts.output_dir / (opts.module_prefix + "_table.cpp"),
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(s.data()), s.size()),
            error_out)) {
      return false;
    }
  }

  out_stats.emitted_functions = selected.size();
  out_stats.chunk_files = chunk_idx;
  return true;
}

} // namespace mpt::recomp
