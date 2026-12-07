#pragma once

#include <cstdint>

namespace mpt::recomp {

enum class PpcOp : std::uint16_t {
  Unknown = 0,
  ZeroPadding,

  // Integer arithmetic & compare
  Addi, Addis, Addic, AddicDot, Subfic, Mulli,
  Cmpi, Cmpli, Cmp, Cmpl,
  Add, Addc, Adde, Addme, Addze,
  Subf, Subfc, Subfe, Subfme, Subfze, Neg,
  Mullw, Mulhw, Mulhwu, Divw, Divwu,

  // Logical & shifts & rotates
  AndiDot, AndisDot, Ori, Oris, Xori, Xoris,
  And, Andc, Or, Orc, Xor, Nand, Nor, Eqv,
  Extsb, Extsh, Cntlzw,
  Slw, Srw, Sraw, Srawi,
  Rlwinm, Rlwimi, Rlwnm,

  // Integer loads & stores
  Lbz, Lbzu, Lbzx, Lbzux,
  Lhz, Lhzu, Lhzx, Lhzux,
  Lha, Lhau, Lhax, Lhaux,
  Lwz, Lwzu, Lwzx, Lwzux,
  Lhbrx, Lwbrx,
  Lmw, Lswi, Lswx, Lwarx,
  Stb, Stbu, Stbx, Stbux,
  Sth, Sthu, Sthx, Sthux,
  Stw, Stwu, Stwx, Stwux,
  Sthbrx, Stwbrx,
  Stmw, Stswi, Stswx, StwcxDot,

  // Floating-point loads & stores
  Lfs, Lfsu, Lfsx, Lfsux,
  Lfd, Lfdu, Lfdx, Lfdux,
  Stfs, Stfsu, Stfsx, Stfsux,
  Stfd, Stfdu, Stfdx, Stfdux,
  Stfiwx,

  // Paired-single quantized loads & stores
  PsqL, PsqLu, PsqSt, PsqStu,
  PsqLx, PsqLux, PsqStx, PsqStux,

  // Branches & CR
  B, Bc, Bclr, Bcctr,
  Crand, Crandc, Creqv, Crnand, Crnor, Cror, Crorc, Crxor,
  Mcrf, Mfcr, Mtcrf, Mcrxr,

  // SPR / System / Cache
  Mfspr, Mtspr, Mftb, Mfmsr, Mtmsr, Mfsr, Mtsr, Mfsrin, Mtsrin,
  Sc, Rfi, Sync, Isync, Eieio,
  Dcbf, Dcbi, Dcbst, Dcbt, Dcbtst, Dcbz, DcbzL, Icbi,
  Tw, Twi, Tlbie, Tlbsync,

  // Floating-point arithmetic (single & double)
  Fadd, Fadds, Fsub, Fsubs, Fmul, Fmuls, Fdiv, Fdivs,
  Fmadd, Fmadds, Fmsub, Fmsubs, Fnmadd, Fnmadds, Fnmsub, Fnmsubs,
  Fmr, Fneg, Fabs, Fnabs, Frsp, Fctiw, Fctiwz, Fres, Frsqrte, Fsel,
  Fcmpu, Fcmpo,
  Mffs, Mcrfs, Mtfsb0, Mtfsb1, Mtfsf, Mtfsfi,

  // Broadway Paired Singles (op 4)
  PsAdd, PsSub, PsMul, PsDiv,
  PsMadd, PsMsub, PsNmadd, PsNmsub,
  PsMadds0, PsMadds1, PsMuls0, PsMuls1,
  PsSum0, PsSum1,
  PsMerge00, PsMerge01, PsMerge10, PsMerge11,
  PsMr, PsNeg, PsAbs, PsNabs, PsSel, PsRes, PsRsqrte,
  PsCmpu0, PsCmpo0, PsCmpu1, PsCmpo1,
};

struct PpcInsn {
  std::uint32_t raw = 0;
  PpcOp op = PpcOp::Unknown;
  std::uint8_t primary = 0;
  std::uint16_t xo = 0;

  std::uint8_t rd = 0;  // also rs / frd / frs
  std::uint8_t ra = 0;
  std::uint8_t rb = 0;
  std::uint8_t rc_reg = 0; // frC
  std::uint8_t sh = 0;
  std::uint8_t mb = 0;
  std::uint8_t me = 0;
  std::uint8_t bo = 0;
  std::uint8_t bi = 0;
  std::uint8_t crfd = 0;
  std::uint8_t crfs = 0;
  std::uint8_t ps_i = 0;
  std::uint8_t fm = 0;
  bool ps_w = false;

  std::int16_t simm = 0;
  std::uint16_t uimm = 0;
  std::int32_t li = 0; // sign-extended 26-bit branch offset
  std::int32_t bd = 0; // sign-extended 16-bit branch offset
  std::uint16_t spr = 0;

  bool rc = false;
  bool oe = false;
  bool lk = false;
  bool aa = false;
  bool l_bit = false; // cmp L bit
};

PpcInsn decode_ppc(std::uint32_t raw) noexcept;
const char* insn_mnemonic(PpcOp op) noexcept;

} // namespace mpt::recomp
