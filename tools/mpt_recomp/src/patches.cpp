#include "mpt/recomp/patches.hpp"

#include "mpt/runtime/code_patches.hpp"

namespace mpt::recomp {

namespace {

namespace pg = mpt::rt::patch_group;
namespace ph = mpt::rt::patch_hook;

constexpr std::uint32_t kNop = 0x60000000u;

CodePatch replace(std::uint32_t addr, std::uint32_t original, std::uint32_t replacement, unsigned group) {
  CodePatch p;
  p.addr = addr;
  p.original = original;
  p.kind = CodePatch::Kind::Replace;
  p.group = group;
  p.replacement = replacement;
  return p;
}

CodePatch hook(std::uint32_t addr, std::uint32_t original, std::uint32_t resume, unsigned hook_id, unsigned group) {
  CodePatch p;
  p.addr = addr;
  p.original = original;
  p.kind = CodePatch::Kind::Hook;
  p.group = group;
  p.hook = hook_id;
  p.resume = resume;
  return p;
}

// Metroid Prime Trilogy (R3ME01) rs5mp1_p.dol. Sites and replacement words are from PrimeHack
// Source/Core/Core/PrimeHack/Mods/FpsControls.cpp (FpsControls::init_mod_mp1, NTSC-U;
// GPL-2.0-or-later); the original words were checked against the DOL.
std::vector<CodePatch> mp1_trilogy_patches() {
  return {
      // Player camera pitch interpolation: fmuls f0, f0, f1 -> fmuls f0, f1, f1.
      replace(0x80098EE4u, 0xEC000072u, 0xEC010072u, pg::kMp1Fps),
      // First-person pitch from the floor angle.
      replace(0x80099138u, 0x4BFFE6DDu, kNop, pg::kMp1Fps),
      replace(0x80183A8Cu, 0xD03F03DCu, kNop, pg::kMp1Fps),
      replace(0x80183A64u, 0xD03F03DCu, kNop, pg::kMp1Fps),
      replace(0x8017661Cu, 0x901F0118u, kNop, pg::kMp1Fps),
      // Cursor location stored from f17 (always 0) instead of the pointer.
      replace(0x802FB5B4u, 0xD03F009Cu, 0xD23F009Cu, pg::kMp1Fps),
      replace(0x8019FBCCu, 0x4BEA3CA9u, kNop, pg::kMp1Fps),
      // Steps over the reticle bounds check.
      replace(0x80015164u, 0x40810014u, 0x4800010Cu, pg::kMp1Fps),
      // The arm cannon XF update behaves as in orbit mode: no lag behind the camera.
      replace(0x8018B8D4u, 0x41820014u, 0x48000354u, pg::kMp1GunMove),
      // Beam and visor menus (held +/-) off: beams and visors are picked directly.
      replace(0x80075F24u, 0x4BFFFCBDu, kNop, pg::kMp1BeamMenu),
      replace(0x80075F0Cu, 0x4BFFFCD5u, kNop, pg::kMp1VisorMenu),
      // Beam change from the runtime (PrimeHack's add_beam_change_code_mp1 at 0x8018E544, which
      // replaces the 0x68 bytes up to 0x8018E5AC).
      hook(0x8018E544u, 0x809B0004u, 0x8018E5ACu, ph::kMp1BeamChange, pg::kMp1BeamChange),
  };
}

// Metroid Prime Trilogy (R3ME01) rs5mp2_p.dol, from PrimeHack FpsControls::init_mod_mp2 (NTSC-U;
// GPL-2.0-or-later); the original words were checked against the DOL.
std::vector<CodePatch> mp2_trilogy_patches() {
  return {
      // Player camera pitch interpolation: fmuls f2, f3, f2 -> lfs f2, 0x184(r3).
      replace(0x8008CCC8u, 0xEC4300B2u, 0xC0430184u, pg::kMp2Fps),
      replace(0x8008CD1Cu, 0x40800084u, kNop, pg::kMp2Fps),
      // First-person pitch from the floor angle.
      replace(0x80147F70u, 0xD01F05F0u, kNop, pg::kMp2Fps),
      replace(0x80147F98u, 0xD01F05F0u, kNop, pg::kMp2Fps),
      replace(0x80135B20u, 0x901F0178u, kNop, pg::kMp2Fps),
      replace(0x8008BB48u, 0xC05C022Cu, kNop, pg::kMp2Fps),
      replace(0x8008BB18u, 0xC05C022Cu, kNop, pg::kMp2Fps),
      // Cursor location stored from f17 (always 0) instead of the pointer.
      replace(0x803054A0u, 0xD03F009Cu, 0xD23F009Cu, pg::kMp2Fps),
      replace(0x80169DBCu, 0x4BEA44F5u, kNop, pg::kMp2Fps),
      replace(0x80143D00u, 0x41820050u, 0x48000050u, pg::kMp2Fps),
      // Steps over the reticle bounds check.
      replace(0x80018528u, 0x40810020u, 0x48000144u, pg::kMp2Fps),
      // The arm cannon XF update behaves as in orbit mode: no lag behind the camera.
      replace(0x8018A7ECu, 0x41820010u, 0x48000468u, pg::kMp2GunMove),
      // Beam and visor menus off: beams and visors are picked directly.
      replace(0x8006FDE0u, 0x4BFFFC7Du, kNop, pg::kMp2BeamMenu),
      replace(0x8006FDC4u, 0x4BFFFC99u, kNop, pg::kMp2VisorMenu),
      // Beam change from the runtime (add_beam_change_code_mp2 at 0x8018CC88, 0x6C bytes).
      hook(0x8018CC88u, 0x809A0004u, 0x8018CCF4u, ph::kMp2BeamChange, pg::kMp2BeamChange),
  };
}

} // namespace

std::vector<CodePatch> code_patches_for(std::string_view module_prefix) {
  if (module_prefix == "mpt_mp1") {
    return mp1_trilogy_patches();
  }
  if (module_prefix == "mpt_mp2") {
    return mp2_trilogy_patches();
  }
  return {};
}

} // namespace mpt::recomp
