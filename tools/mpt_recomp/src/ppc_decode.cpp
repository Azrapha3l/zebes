#include "mpt/recomp/ppc_decode.hpp"

namespace mpt::recomp {
namespace {

std::int32_t sign_ext(std::uint32_t val, int bits) noexcept {
  const std::uint32_t shift = 32u - static_cast<std::uint32_t>(bits);
  return static_cast<std::int32_t>(val << shift) >> shift;
}

std::uint16_t decode_spr_field(std::uint32_t raw) noexcept {
  const std::uint32_t lo = (raw >> 16) & 0x1Fu;
  const std::uint32_t hi = (raw >> 11) & 0x1Fu;
  return static_cast<std::uint16_t>((hi << 5) | lo);
}

} // namespace

PpcInsn decode_ppc(std::uint32_t raw) noexcept {
  PpcInsn insn{};
  insn.raw = raw;
  if (raw == 0u) {
    insn.op = PpcOp::ZeroPadding;
    return insn;
  }

  const std::uint8_t p = static_cast<std::uint8_t>(raw >> 26);
  insn.primary = p;
  insn.rd = static_cast<std::uint8_t>((raw >> 21) & 0x1Fu);
  insn.ra = static_cast<std::uint8_t>((raw >> 16) & 0x1Fu);
  insn.rb = static_cast<std::uint8_t>((raw >> 11) & 0x1Fu);
  insn.rc_reg = static_cast<std::uint8_t>((raw >> 6) & 0x1Fu);
  insn.sh = insn.rb;
  insn.mb = insn.rc_reg;
  insn.me = static_cast<std::uint8_t>((raw >> 1) & 0x1Fu);
  insn.bo = insn.rd;
  insn.bi = insn.ra;
  insn.crfd = static_cast<std::uint8_t>((raw >> 23) & 0x7u);
  insn.crfs = static_cast<std::uint8_t>((raw >> 18) & 0x7u);
  insn.uimm = static_cast<std::uint16_t>(raw & 0xFFFFu);
  insn.simm = static_cast<std::int16_t>(insn.uimm);
  insn.rc = (raw & 1u) != 0;
  insn.lk = (raw & 1u) != 0;
  insn.aa = (raw & 2u) != 0;
  insn.l_bit = ((raw >> 21) & 1u) != 0;
  insn.spr = decode_spr_field(raw);
  insn.fm = static_cast<std::uint8_t>((raw >> 17) & 0xFFu);

  switch (p) {
  case 3: insn.op = PpcOp::Twi; break;
  case 4: {
    // Broadway Paired Singles (and psq_lx / psq_stx / dcbz_l)
    const std::uint16_t xo5 = static_cast<std::uint16_t>((raw >> 1) & 0x1Fu);
    const std::uint16_t xo10 = static_cast<std::uint16_t>((raw >> 1) & 0x3FFu);
    const std::uint16_t xo6 = static_cast<std::uint16_t>((raw >> 1) & 0x3Fu);
    insn.xo = xo10;
    // A-form 5-bit extended opcodes
    switch (xo5) {
    case 10: insn.op = PpcOp::PsSum0; return insn;
    case 11: insn.op = PpcOp::PsSum1; return insn;
    case 12: insn.op = PpcOp::PsMuls0; return insn;
    case 13: insn.op = PpcOp::PsMuls1; return insn;
    case 14: insn.op = PpcOp::PsMadds0; return insn;
    case 15: insn.op = PpcOp::PsMadds1; return insn;
    case 18: insn.op = PpcOp::PsDiv; return insn;
    case 20: insn.op = PpcOp::PsSub; return insn;
    case 21: insn.op = PpcOp::PsAdd; return insn;
    case 23: insn.op = PpcOp::PsSel; return insn;
    case 24: insn.op = PpcOp::PsRes; return insn;
    case 25: insn.op = PpcOp::PsMul; return insn;
    case 26: insn.op = PpcOp::PsRsqrte; return insn;
    case 28: insn.op = PpcOp::PsMsub; return insn;
    case 29: insn.op = PpcOp::PsMadd; return insn;
    case 30: insn.op = PpcOp::PsNmsub; return insn;
    case 31: insn.op = PpcOp::PsNmadd; return insn;
    default: break;
    }
    // Quantized indexed load/store (xo6: 6, 7, 38, 39)
    if (xo6 == 6 || xo6 == 38 || xo6 == 7 || xo6 == 39) {
      insn.ps_w = ((raw >> 10) & 1u) != 0;
      insn.ps_i = static_cast<std::uint8_t>((raw >> 7) & 0x7u);
      switch (xo6) {
      case 6: insn.op = PpcOp::PsqLx; return insn;
      case 7: insn.op = PpcOp::PsqStx; return insn;
      case 38: insn.op = PpcOp::PsqLux; return insn;
      case 39: insn.op = PpcOp::PsqStux; return insn;
      default: break;
      }
    }
    // X-form 10-bit opcodes
    switch (xo10) {
    case 0: insn.op = PpcOp::PsCmpu0; break;
    case 32: insn.op = PpcOp::PsCmpo0; break;
    case 40: insn.op = PpcOp::PsNeg; break;
    case 64: insn.op = PpcOp::PsCmpu1; break;
    case 72: insn.op = PpcOp::PsMr; break;
    case 96: insn.op = PpcOp::PsCmpo1; break;
    case 136: insn.op = PpcOp::PsNabs; break;
    case 264: insn.op = PpcOp::PsAbs; break;
    case 528: insn.op = PpcOp::PsMerge00; break;
    case 560: insn.op = PpcOp::PsMerge01; break;
    case 592: insn.op = PpcOp::PsMerge10; break;
    case 624: insn.op = PpcOp::PsMerge11; break;
    case 1014: insn.op = PpcOp::DcbzL; break;
    default: break;
    }
    break;
  }
  case 7: insn.op = PpcOp::Mulli; break;
  case 8: insn.op = PpcOp::Subfic; break;
  case 10: insn.op = PpcOp::Cmpli; break;
  case 11: insn.op = PpcOp::Cmpi; break;
  case 12: insn.op = PpcOp::Addic; break;
  case 13: insn.op = PpcOp::AddicDot; break;
  case 14: insn.op = PpcOp::Addi; break;
  case 15: insn.op = PpcOp::Addis; break;
  case 16:
    insn.op = PpcOp::Bc;
    insn.bd = sign_ext(raw & 0xFFFCu, 16);
    break;
  case 17:
    if ((raw & 2u) != 0) {
      insn.op = PpcOp::Sc;
    }
    break;
  case 18:
    insn.op = PpcOp::B;
    insn.li = sign_ext(raw & 0x03FFFFFCu, 26);
    break;
  case 19: {
    const std::uint16_t xo = static_cast<std::uint16_t>((raw >> 1) & 0x3FFu);
    insn.xo = xo;
    switch (xo) {
    case 0: insn.op = PpcOp::Mcrf; break;
    case 16: insn.op = PpcOp::Bclr; break;
    case 33: insn.op = PpcOp::Crnor; break;
    case 50: insn.op = PpcOp::Rfi; break;
    case 129: insn.op = PpcOp::Crandc; break;
    case 150: insn.op = PpcOp::Isync; break;
    case 193: insn.op = PpcOp::Crxor; break;
    case 225: insn.op = PpcOp::Crnand; break;
    case 257: insn.op = PpcOp::Crand; break;
    case 289: insn.op = PpcOp::Creqv; break;
    case 417: insn.op = PpcOp::Crorc; break;
    case 449: insn.op = PpcOp::Cror; break;
    case 528: insn.op = PpcOp::Bcctr; break;
    default: break;
    }
    break;
  }
  case 20: insn.op = PpcOp::Rlwimi; break;
  case 21: insn.op = PpcOp::Rlwinm; break;
  case 23: insn.op = PpcOp::Rlwnm; break;
  case 24: insn.op = PpcOp::Ori; break;
  case 25: insn.op = PpcOp::Oris; break;
  case 26: insn.op = PpcOp::Xori; break;
  case 27: insn.op = PpcOp::Xoris; break;
  case 28: insn.op = PpcOp::AndiDot; break;
  case 29: insn.op = PpcOp::AndisDot; break;
  case 31: {
    const std::uint16_t xo10 = static_cast<std::uint16_t>((raw >> 1) & 0x3FFu);
    const std::uint16_t xo9 = static_cast<std::uint16_t>((raw >> 1) & 0x1FFu);
    insn.xo = xo10;
    // Check OE-flag arithmetic (xo9) first where OE=bit 21
    switch (xo9) {
    case 8:   insn.op = PpcOp::Subfc; insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    case 10:  insn.op = PpcOp::Addc;  insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    case 11:  insn.op = PpcOp::Mulhwu; return insn;
    case 40:  insn.op = PpcOp::Subf;  insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    case 75:  insn.op = PpcOp::Mulhw; return insn;
    case 104: insn.op = PpcOp::Neg;   insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    case 136: insn.op = PpcOp::Subfe; insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    case 138: insn.op = PpcOp::Adde;  insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    case 200: insn.op = PpcOp::Subfze; insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    case 202: insn.op = PpcOp::Addze; insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    case 232: insn.op = PpcOp::Subfme; insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    case 234: insn.op = PpcOp::Addme; insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    case 235: insn.op = PpcOp::Mullw; insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    case 266: insn.op = PpcOp::Add;   insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    case 459: insn.op = PpcOp::Divwu; insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    case 491: insn.op = PpcOp::Divw;  insn.oe = ((raw >> 10) & 1u) != 0; return insn;
    default: break;
    }
    switch (xo10) {
    case 0: insn.op = PpcOp::Cmp; break;
    case 4: insn.op = PpcOp::Tw; break;
    case 19: insn.op = PpcOp::Mfcr; break;
    case 20: insn.op = PpcOp::Lwarx; break;
    case 23: insn.op = PpcOp::Lwzx; break;
    case 24: insn.op = PpcOp::Slw; break;
    case 26: insn.op = PpcOp::Cntlzw; break;
    case 28: insn.op = PpcOp::And; break;
    case 32: insn.op = PpcOp::Cmpl; break;
    case 54: insn.op = PpcOp::Dcbst; break;
    case 55: insn.op = PpcOp::Lwzux; break;
    case 60: insn.op = PpcOp::Andc; break;
    case 83: insn.op = PpcOp::Mfmsr; break;
    case 86: insn.op = PpcOp::Dcbf; break;
    case 87: insn.op = PpcOp::Lbzx; break;
    case 119: insn.op = PpcOp::Lbzux; break;
    case 124: insn.op = PpcOp::Nor; break;
    case 144: insn.op = PpcOp::Mtcrf; break;
    case 146: insn.op = PpcOp::Mtmsr; break;
    case 150: insn.op = PpcOp::StwcxDot; break;
    case 151: insn.op = PpcOp::Stwx; break;
    case 183: insn.op = PpcOp::Stwux; break;
    case 210: insn.op = PpcOp::Mtsr; break;
    case 215: insn.op = PpcOp::Stbx; break;
    case 242: insn.op = PpcOp::Mtsrin; break;
    case 246: insn.op = PpcOp::Dcbtst; break;
    case 247: insn.op = PpcOp::Stbux; break;
    case 278: insn.op = PpcOp::Dcbt; break;
    case 279: insn.op = PpcOp::Lhzx; break;
    case 284: insn.op = PpcOp::Eqv; break;
    case 306: insn.op = PpcOp::Tlbie; break;
    case 311: insn.op = PpcOp::Lhzux; break;
    case 316: insn.op = PpcOp::Xor; break;
    case 339: insn.op = PpcOp::Mfspr; break;
    case 343: insn.op = PpcOp::Lhax; break;
    case 371: insn.op = PpcOp::Mftb; break;
    case 375: insn.op = PpcOp::Lhaux; break;
    case 407: insn.op = PpcOp::Sthx; break;
    case 412: insn.op = PpcOp::Orc; break;
    case 439: insn.op = PpcOp::Sthux; break;
    case 444: insn.op = PpcOp::Or; break;
    case 467: insn.op = PpcOp::Mtspr; break;
    case 470: insn.op = PpcOp::Dcbi; break;
    case 476: insn.op = PpcOp::Nand; break;
    case 512: insn.op = PpcOp::Mcrxr; break;
    case 533: insn.op = PpcOp::Lswx; break;
    case 534: insn.op = PpcOp::Lwbrx; break;
    case 535: insn.op = PpcOp::Lfsx; break;
    case 536: insn.op = PpcOp::Srw; break;
    case 566: insn.op = PpcOp::Tlbsync; break;
    case 567: insn.op = PpcOp::Lfsux; break;
    case 595: insn.op = PpcOp::Mfsr; break;
    case 597: insn.op = PpcOp::Lswi; break;
    case 598: insn.op = PpcOp::Sync; break;
    case 599: insn.op = PpcOp::Lfdx; break;
    case 631: insn.op = PpcOp::Lfdux; break;
    case 659: insn.op = PpcOp::Mfsrin; break;
    case 661: insn.op = PpcOp::Stswx; break;
    case 662: insn.op = PpcOp::Stwbrx; break;
    case 663: insn.op = PpcOp::Stfsx; break;
    case 695: insn.op = PpcOp::Stfsux; break;
    case 725: insn.op = PpcOp::Stswi; break;
    case 727: insn.op = PpcOp::Stfdx; break;
    case 759: insn.op = PpcOp::Stfdux; break;
    case 790: insn.op = PpcOp::Lhbrx; break;
    case 792: insn.op = PpcOp::Sraw; break;
    case 824: insn.op = PpcOp::Srawi; break;
    case 854: insn.op = PpcOp::Eieio; break;
    case 918: insn.op = PpcOp::Sthbrx; break;
    case 922: insn.op = PpcOp::Extsh; break;
    case 954: insn.op = PpcOp::Extsb; break;
    case 982: insn.op = PpcOp::Icbi; break;
    case 983: insn.op = PpcOp::Stfiwx; break;
    case 1014: insn.op = PpcOp::Dcbz; break;
    default: break;
    }
    break;
  }
  case 32: insn.op = PpcOp::Lwz; break;
  case 33: insn.op = PpcOp::Lwzu; break;
  case 34: insn.op = PpcOp::Lbz; break;
  case 35: insn.op = PpcOp::Lbzu; break;
  case 36: insn.op = PpcOp::Stw; break;
  case 37: insn.op = PpcOp::Stwu; break;
  case 38: insn.op = PpcOp::Stb; break;
  case 39: insn.op = PpcOp::Stbu; break;
  case 40: insn.op = PpcOp::Lhz; break;
  case 41: insn.op = PpcOp::Lhzu; break;
  case 42: insn.op = PpcOp::Lha; break;
  case 43: insn.op = PpcOp::Lhau; break;
  case 44: insn.op = PpcOp::Sth; break;
  case 45: insn.op = PpcOp::Sthu; break;
  case 46: insn.op = PpcOp::Lmw; break;
  case 47: insn.op = PpcOp::Stmw; break;
  case 48: insn.op = PpcOp::Lfs; break;
  case 49: insn.op = PpcOp::Lfsu; break;
  case 50: insn.op = PpcOp::Lfd; break;
  case 51: insn.op = PpcOp::Lfdu; break;
  case 52: insn.op = PpcOp::Stfs; break;
  case 53: insn.op = PpcOp::Stfsu; break;
  case 54: insn.op = PpcOp::Stfd; break;
  case 55: insn.op = PpcOp::Stfdu; break;
  case 56:
  case 57:
  case 60:
  case 61: {
    insn.ps_w = ((raw >> 15) & 1u) != 0;
    insn.ps_i = static_cast<std::uint8_t>((raw >> 12) & 0x7u);
    insn.simm = static_cast<std::int16_t>(sign_ext(raw & 0xFFFu, 12));
    if (p == 56) insn.op = PpcOp::PsqL;
    else if (p == 57) insn.op = PpcOp::PsqLu;
    else if (p == 60) insn.op = PpcOp::PsqSt;
    else insn.op = PpcOp::PsqStu;
    break;
  }
  case 59: {
    const std::uint16_t xo5 = static_cast<std::uint16_t>((raw >> 1) & 0x1Fu);
    insn.xo = xo5;
    switch (xo5) {
    case 18: insn.op = PpcOp::Fdivs; break;
    case 20: insn.op = PpcOp::Fsubs; break;
    case 21: insn.op = PpcOp::Fadds; break;
    case 24: insn.op = PpcOp::Fres; break;
    case 25: insn.op = PpcOp::Fmuls; break;
    case 28: insn.op = PpcOp::Fmsubs; break;
    case 29: insn.op = PpcOp::Fmadds; break;
    case 30: insn.op = PpcOp::Fnmsubs; break;
    case 31: insn.op = PpcOp::Fnmadds; break;
    default: break;
    }
    break;
  }
  case 63: {
    const std::uint16_t xo5 = static_cast<std::uint16_t>((raw >> 1) & 0x1Fu);
    const std::uint16_t xo10 = static_cast<std::uint16_t>((raw >> 1) & 0x3FFu);
    insn.xo = xo10;
    switch (xo5) {
    case 18: insn.op = PpcOp::Fdiv; return insn;
    case 20: insn.op = PpcOp::Fsub; return insn;
    case 21: insn.op = PpcOp::Fadd; return insn;
    case 23: insn.op = PpcOp::Fsel; return insn;
    case 25: insn.op = PpcOp::Fmul; return insn;
    case 26: insn.op = PpcOp::Frsqrte; return insn;
    case 28: insn.op = PpcOp::Fmsub; return insn;
    case 29: insn.op = PpcOp::Fmadd; return insn;
    case 30: insn.op = PpcOp::Fnmsub; return insn;
    case 31: insn.op = PpcOp::Fnmadd; return insn;
    default: break;
    }
    switch (xo10) {
    case 0: insn.op = PpcOp::Fcmpu; break;
    case 12: insn.op = PpcOp::Frsp; break;
    case 14: insn.op = PpcOp::Fctiw; break;
    case 15: insn.op = PpcOp::Fctiwz; break;
    case 32: insn.op = PpcOp::Fcmpo; break;
    case 38: insn.op = PpcOp::Mtfsb1; break;
    case 40: insn.op = PpcOp::Fneg; break;
    case 64: insn.op = PpcOp::Mcrfs; break;
    case 70: insn.op = PpcOp::Mtfsb0; break;
    case 72: insn.op = PpcOp::Fmr; break;
    case 134: insn.op = PpcOp::Mtfsfi; break;
    case 136: insn.op = PpcOp::Fnabs; break;
    case 264: insn.op = PpcOp::Fabs; break;
    case 583: insn.op = PpcOp::Mffs; break;
    case 711: insn.op = PpcOp::Mtfsf; break;
    default: break;
    }
    break;
  }
  default:
    break;
  }
  return insn;
}

const char* insn_mnemonic(PpcOp op) noexcept {
  switch (op) {
  case PpcOp::ZeroPadding: return ".zero";
  case PpcOp::Addi: return "addi";
  case PpcOp::Addis: return "addis";
  case PpcOp::Addic: return "addic";
  case PpcOp::AddicDot: return "addic.";
  case PpcOp::Subfic: return "subfic";
  case PpcOp::Mulli: return "mulli";
  case PpcOp::Cmpi: return "cmpi";
  case PpcOp::Cmpli: return "cmpli";
  case PpcOp::Cmp: return "cmp";
  case PpcOp::Cmpl: return "cmpl";
  case PpcOp::Add: return "add";
  case PpcOp::Addc: return "addc";
  case PpcOp::Adde: return "adde";
  case PpcOp::Addme: return "addme";
  case PpcOp::Addze: return "addze";
  case PpcOp::Subf: return "subf";
  case PpcOp::Subfc: return "subfc";
  case PpcOp::Subfe: return "subfe";
  case PpcOp::Subfme: return "subfme";
  case PpcOp::Subfze: return "subfze";
  case PpcOp::Neg: return "neg";
  case PpcOp::Mullw: return "mullw";
  case PpcOp::Mulhw: return "mulhw";
  case PpcOp::Mulhwu: return "mulhwu";
  case PpcOp::Divw: return "divw";
  case PpcOp::Divwu: return "divwu";
  case PpcOp::AndiDot: return "andi.";
  case PpcOp::AndisDot: return "andis.";
  case PpcOp::Ori: return "ori";
  case PpcOp::Oris: return "oris";
  case PpcOp::Xori: return "xori";
  case PpcOp::Xoris: return "xoris";
  case PpcOp::And: return "and";
  case PpcOp::Andc: return "andc";
  case PpcOp::Or: return "or";
  case PpcOp::Orc: return "orc";
  case PpcOp::Xor: return "xor";
  case PpcOp::Nand: return "nand";
  case PpcOp::Nor: return "nor";
  case PpcOp::Eqv: return "eqv";
  case PpcOp::Extsb: return "extsb";
  case PpcOp::Extsh: return "extsh";
  case PpcOp::Cntlzw: return "cntlzw";
  case PpcOp::Slw: return "slw";
  case PpcOp::Srw: return "srw";
  case PpcOp::Sraw: return "sraw";
  case PpcOp::Srawi: return "srawi";
  case PpcOp::Rlwinm: return "rlwinm";
  case PpcOp::Rlwimi: return "rlwimi";
  case PpcOp::Rlwnm: return "rlwnm";
  case PpcOp::Lbz: return "lbz";
  case PpcOp::Lbzu: return "lbzu";
  case PpcOp::Lbzx: return "lbzx";
  case PpcOp::Lbzux: return "lbzux";
  case PpcOp::Lhz: return "lhz";
  case PpcOp::Lhzu: return "lhzu";
  case PpcOp::Lhzx: return "lhzx";
  case PpcOp::Lhzux: return "lhzux";
  case PpcOp::Lha: return "lha";
  case PpcOp::Lhau: return "lhau";
  case PpcOp::Lhax: return "lhax";
  case PpcOp::Lhaux: return "lhaux";
  case PpcOp::Lwz: return "lwz";
  case PpcOp::Lwzu: return "lwzu";
  case PpcOp::Lwzx: return "lwzx";
  case PpcOp::Lwzux: return "lwzux";
  case PpcOp::Lhbrx: return "lhbrx";
  case PpcOp::Lwbrx: return "lwbrx";
  case PpcOp::Lmw: return "lmw";
  case PpcOp::Lswi: return "lswi";
  case PpcOp::Lswx: return "lswx";
  case PpcOp::Lwarx: return "lwarx";
  case PpcOp::Stb: return "stb";
  case PpcOp::Stbu: return "stbu";
  case PpcOp::Stbx: return "stbx";
  case PpcOp::Stbux: return "stbux";
  case PpcOp::Sth: return "sth";
  case PpcOp::Sthu: return "sthu";
  case PpcOp::Sthx: return "sthx";
  case PpcOp::Sthux: return "sthux";
  case PpcOp::Stw: return "stw";
  case PpcOp::Stwu: return "stwu";
  case PpcOp::Stwx: return "stwx";
  case PpcOp::Stwux: return "stwux";
  case PpcOp::Sthbrx: return "sthbrx";
  case PpcOp::Stwbrx: return "stwbrx";
  case PpcOp::Stmw: return "stmw";
  case PpcOp::Stswi: return "stswi";
  case PpcOp::Stswx: return "stswx";
  case PpcOp::StwcxDot: return "stwcx.";
  case PpcOp::Lfs: return "lfs";
  case PpcOp::Lfsu: return "lfsu";
  case PpcOp::Lfsx: return "lfsx";
  case PpcOp::Lfsux: return "lfsux";
  case PpcOp::Lfd: return "lfd";
  case PpcOp::Lfdu: return "lfdu";
  case PpcOp::Lfdx: return "lfdx";
  case PpcOp::Lfdux: return "lfdux";
  case PpcOp::Stfs: return "stfs";
  case PpcOp::Stfsu: return "stfsu";
  case PpcOp::Stfsx: return "stfsx";
  case PpcOp::Stfsux: return "stfsux";
  case PpcOp::Stfd: return "stfd";
  case PpcOp::Stfdu: return "stfdu";
  case PpcOp::Stfdx: return "stfdx";
  case PpcOp::Stfdux: return "stfdux";
  case PpcOp::Stfiwx: return "stfiwx";
  case PpcOp::PsqL: return "psq_l";
  case PpcOp::PsqLu: return "psq_lu";
  case PpcOp::PsqSt: return "psq_st";
  case PpcOp::PsqStu: return "psq_stu";
  case PpcOp::PsqLx: return "psq_lx";
  case PpcOp::PsqLux: return "psq_lux";
  case PpcOp::PsqStx: return "psq_stx";
  case PpcOp::PsqStux: return "psq_stux";
  case PpcOp::B: return "b";
  case PpcOp::Bc: return "bc";
  case PpcOp::Bclr: return "bclr";
  case PpcOp::Bcctr: return "bcctr";
  case PpcOp::Crand: return "crand";
  case PpcOp::Crandc: return "crandc";
  case PpcOp::Creqv: return "creqv";
  case PpcOp::Crnand: return "crnand";
  case PpcOp::Crnor: return "crnor";
  case PpcOp::Cror: return "cror";
  case PpcOp::Crorc: return "crorc";
  case PpcOp::Crxor: return "crxor";
  case PpcOp::Mcrf: return "mcrf";
  case PpcOp::Mfcr: return "mfcr";
  case PpcOp::Mtcrf: return "mtcrf";
  case PpcOp::Mcrxr: return "mcrxr";
  case PpcOp::Mfspr: return "mfspr";
  case PpcOp::Mtspr: return "mtspr";
  case PpcOp::Mftb: return "mftb";
  case PpcOp::Mfmsr: return "mfmsr";
  case PpcOp::Mtmsr: return "mtmsr";
  case PpcOp::Mfsr: return "mfsr";
  case PpcOp::Mtsr: return "mtsr";
  case PpcOp::Mfsrin: return "mfsrin";
  case PpcOp::Mtsrin: return "mtsrin";
  case PpcOp::Sc: return "sc";
  case PpcOp::Rfi: return "rfi";
  case PpcOp::Sync: return "sync";
  case PpcOp::Isync: return "isync";
  case PpcOp::Eieio: return "eieio";
  case PpcOp::Dcbf: return "dcbf";
  case PpcOp::Dcbi: return "dcbi";
  case PpcOp::Dcbst: return "dcbst";
  case PpcOp::Dcbt: return "dcbt";
  case PpcOp::Dcbtst: return "dcbtst";
  case PpcOp::Dcbz: return "dcbz";
  case PpcOp::DcbzL: return "dcbz_l";
  case PpcOp::Icbi: return "icbi";
  case PpcOp::Tw: return "tw";
  case PpcOp::Twi: return "twi";
  case PpcOp::Tlbie: return "tlbie";
  case PpcOp::Tlbsync: return "tlbsync";
  case PpcOp::Fadd: return "fadd";
  case PpcOp::Fadds: return "fadds";
  case PpcOp::Fsub: return "fsub";
  case PpcOp::Fsubs: return "fsubs";
  case PpcOp::Fmul: return "fmul";
  case PpcOp::Fmuls: return "fmuls";
  case PpcOp::Fdiv: return "fdiv";
  case PpcOp::Fdivs: return "fdivs";
  case PpcOp::Fmadd: return "fmadd";
  case PpcOp::Fmadds: return "fmadds";
  case PpcOp::Fmsub: return "fmsub";
  case PpcOp::Fmsubs: return "fmsubs";
  case PpcOp::Fnmadd: return "fnmadd";
  case PpcOp::Fnmadds: return "fnmadds";
  case PpcOp::Fnmsub: return "fnmsub";
  case PpcOp::Fnmsubs: return "fnmsubs";
  case PpcOp::Fmr: return "fmr";
  case PpcOp::Fneg: return "fneg";
  case PpcOp::Fabs: return "fabs";
  case PpcOp::Fnabs: return "fnabs";
  case PpcOp::Frsp: return "frsp";
  case PpcOp::Fctiw: return "fctiw";
  case PpcOp::Fctiwz: return "fctiwz";
  case PpcOp::Fres: return "fres";
  case PpcOp::Frsqrte: return "frsqrte";
  case PpcOp::Fsel: return "fsel";
  case PpcOp::Fcmpu: return "fcmpu";
  case PpcOp::Fcmpo: return "fcmpo";
  case PpcOp::Mffs: return "mffs";
  case PpcOp::Mcrfs: return "mcrfs";
  case PpcOp::Mtfsb0: return "mtfsb0";
  case PpcOp::Mtfsb1: return "mtfsb1";
  case PpcOp::Mtfsf: return "mtfsf";
  case PpcOp::Mtfsfi: return "mtfsfi";
  case PpcOp::PsAdd: return "ps_add";
  case PpcOp::PsSub: return "ps_sub";
  case PpcOp::PsMul: return "ps_mul";
  case PpcOp::PsDiv: return "ps_div";
  case PpcOp::PsMadd: return "ps_madd";
  case PpcOp::PsMsub: return "ps_msub";
  case PpcOp::PsNmadd: return "ps_nmadd";
  case PpcOp::PsNmsub: return "ps_nmsub";
  case PpcOp::PsMadds0: return "ps_madds0";
  case PpcOp::PsMadds1: return "ps_madds1";
  case PpcOp::PsMuls0: return "ps_muls0";
  case PpcOp::PsMuls1: return "ps_muls1";
  case PpcOp::PsSum0: return "ps_sum0";
  case PpcOp::PsSum1: return "ps_sum1";
  case PpcOp::PsMerge00: return "ps_merge00";
  case PpcOp::PsMerge01: return "ps_merge01";
  case PpcOp::PsMerge10: return "ps_merge10";
  case PpcOp::PsMerge11: return "ps_merge11";
  case PpcOp::PsMr: return "ps_mr";
  case PpcOp::PsNeg: return "ps_neg";
  case PpcOp::PsAbs: return "ps_abs";
  case PpcOp::PsNabs: return "ps_nabs";
  case PpcOp::PsSel: return "ps_sel";
  case PpcOp::PsRes: return "ps_res";
  case PpcOp::PsRsqrte: return "ps_rsqrte";
  case PpcOp::PsCmpu0: return "ps_cmpu0";
  case PpcOp::PsCmpo0: return "ps_cmpo0";
  case PpcOp::PsCmpu1: return "ps_cmpu1";
  case PpcOp::PsCmpo1: return "ps_cmpo1";
  default: return "unknown";
  }
}

} // namespace mpt::recomp
