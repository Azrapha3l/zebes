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
      // Wider field of view (PrimeHack ViewModifier::init_mod_mp1): the view culling test always
      // passes (li r3, 1; blr).
      replace(0x802C7DBCu, 0xC003000Cu, 0x38600001u, pg::kMp1Fov),
      replace(0x802C7DC0u, 0xC0230000u, 0x4E800020u, pg::kMp1Fov),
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
      // Wider field of view (ViewModifier::init_mod_mp2): the camera's FOV is not reset by the
      // game, and the view culling test always passes.
      replace(0x800A10B8u, 0xD02301E8u, kNop, pg::kMp2Fov),
      replace(0x800A10F8u, 0xD02301E8u, kNop, pg::kMp2Fov),
      replace(0x800A02DCu, 0xD0A30010u, kNop, pg::kMp2Fov),
      replace(0x802C8114u, 0xC003000Cu, 0x38600001u, pg::kMp2Fov),
      replace(0x802C8118u, 0xC0230000u, 0x4E800020u, pg::kMp2Fov),
  };
}

// Metroid Prime Trilogy (R3ME01) rs5mp3_p.dol, from PrimeHack FpsControls::init_mod_mp3 (NTSC-U;
// GPL-2.0-or-later); the original words were checked against the DOL. PrimeHack's guest variables
// (grapple_hand_x/y, grapple_lasso_state, trigger_grapple) and its two VMCALL-style detours are
// native hooks here, so no guest memory is taken.
std::vector<CodePatch> mp3_trilogy_patches() {
  return {
      // Player camera pitch interpolation: fmuls f0, f0, f1 -> fmuls f0, f1, f1.
      replace(0x80080AC0u, 0xEC000072u, 0xEC010072u, pg::kMp3Fps),
      // First-person pitch from the floor angle and other writers of the camera pitch.
      replace(0x8014E094u, 0xD01E0784u, kNop, pg::kMp3Fps),
      replace(0x8014E06Cu, 0xD01E0784u, kNop, pg::kMp3Fps),
      replace(0x80134328u, 0x901F0174u, kNop, pg::kMp3Fps),
      replace(0x80133970u, 0x901F0174u, kNop, pg::kMp3Fps),
      replace(0x80080D44u, 0x4BFFE9A5u, kNop, pg::kMp3Fps),
      replace(0x8007FDC8u, 0x418200E4u, 0x480000E4u, pg::kMp3Fps),
      replace(0x8017F88Cu, 0x4BE8C4E5u, kNop, pg::kMp3Fps),
      // The player's control state is not overwritten (add_control_state_hook_mp3; PrimeHack's
      // `bl 0x80005880` at 0x8000AB58).
      hook(0x8000AB58u, 0x90C30078u, 0x8000AB5Cu, ph::kMp3ControlState, pg::kMp3Fps),
      // Steps over the reticle bounds check.
      replace(0x80016F48u, 0x40810018u, 0x48000120u, pg::kMp3Fps),
      // Grapple slide: the player is moved along the new origin itself (add_grapple_slide_code_mp3
      // at 0x8017F2A0).
      replace(0x8017F2A0u, 0x3861010Cu, kNop, pg::kMp3Fps),
      replace(0x8017F2A4u, 0x38810240u, kNop, pg::kMp3Fps),
      replace(0x8017F2A8u, 0x38A10228u, kNop, pg::kMp3Fps),
      replace(0x8017F2ACu, 0x4BED45C1u, 0xC0010240u, pg::kMp3Fps), // lfs f0, 0x240(r1)
      replace(0x8017F2B0u, 0x7FC6F378u, 0xD01F0048u, pg::kMp3Fps), // stfs f0, 0x48(r31)
      replace(0x8017F2B4u, 0x386102D0u, 0xC0010244u, pg::kMp3Fps), // lfs f0, 0x244(r1)
      replace(0x8017F2B8u, 0x38810240u, 0xD01F0058u, pg::kMp3Fps), // stfs f0, 0x58(r31)
      replace(0x8017F2BCu, 0x38A1010Cu, 0xC0010248u, pg::kMp3Fps), // lfs f0, 0x248(r1)
      replace(0x8017F2C0u, 0x4825D601u, 0xD01F0068u, pg::kMp3Fps), // stfs f0, 0x68(r31)
      replace(0x8017F2C8u, 0x388102D0u, 0x389F003Cu, pg::kMp3Fps), // addi r4, r31, 0x3c
      // Wii Remote shake (spring ball) from the jump button (PrimeHack's wiimote_shake_override).
      hook(0x800A8FC0u, 0x3B400000u, 0x800A8FC4u, ph::kMp3Shake, pg::kMp3Fps),
      // The arm cannon XF update behaves as in orbit mode, and shots go where the camera aims.
      replace(0x80183734u, 0x41820010u, 0x48000498u, pg::kMp3GunMove),
      replace(0x80184E98u, 0x40800014u, kNop, pg::kMp3GunMove),
      // Visor menu (held -) off: visors are picked directly.
      replace(0x800614D0u, 0x40810014u, kNop, pg::kMp3VisorMenu),
      // Grapple lasso (add_grapple_lasso_code_mp3: 0x800DDE64, 0x80170CF0, 0x80171AD8). The game's
      // pull checks are skipped and the runtime sets the tension, the result and the throw.
      replace(0x800DDE6Cu, 0x40800050u, 0x40800158u, pg::kMp3Lasso),
      hook(0x800DDE70u, 0xC043000Cu, 0x800DDE74u, ph::kMp3LassoHand, pg::kMp3Lasso),
      replace(0x800DDE7Cu, 0x40810040u, 0x40810148u, pg::kMp3Lasso),
      replace(0x800DDEB8u, 0x48000050u, 0x4800010Cu, pg::kMp3Lasso),
      hook(0x800DDFC4u, 0x881F0004u, 0x800DDFD0u, ph::kMp3LassoState, pg::kMp3Lasso),
      hook(0x80170CF0u, 0xEC432028u, 0x80170D0Cu, ph::kMp3LassoAnim, pg::kMp3LassoAnim),
      hook(0x80171AD8u, 0x80840028u, 0x80171ADCu, ph::kMp3TriggerGrapple, pg::kMp3Lasso),
      replace(0x80171ADCu, 0x7C651B78u, 0x4E800020u, pg::kMp3Lasso), // blr
      // Combination locks and DNA scanners (ContextSensitiveControls::init_mod: 0x801F806C,
      // 0x801FA28C): the virtual call that reads the turn speed from the Wii Remote twist is
      // replaced by the runtime's speed from the stick (PrimeHack loads its rotary_velocity there).
      hook(0x801F807Cu, 0x4E800421u, 0x801F8080u, ph::kMp3Rotary, pg::kMp3Rotary),
      hook(0x801FA294u, 0x4E800421u, 0x801FA298u, ph::kMp3Rotary, pg::kMp3Rotary),
      // Wider field of view (ViewModifier::init_mod_mp3): four calls that reset the camera's FOV
      // skipped, the view culling test always passes, and the store of a new active camera id
      // (stw r0, 0x14(r6)) also sets that camera's FOV (PrimeHack's on_camera_change VMCALL).
      replace(0x8007F3DCu, 0x4BFFFBA9u, kNop, pg::kMp3Fov),
      replace(0x800DBF50u, 0x4BFC10D5u, kNop, pg::kMp3Fov),
      replace(0x800DB584u, 0x4BFC1AA1u, kNop, pg::kMp3Fov),
      replace(0x80179860u, 0x4BF237C5u, kNop, pg::kMp3Fov),
      replace(0x8031490Cu, 0xC003000Cu, 0x38600001u, pg::kMp3Fov),
      replace(0x80314910u, 0xC0230000u, 0x4E800020u, pg::kMp3Fov),
      hook(0x802B1CE4u, 0x90060014u, 0x802B1CE8u, ph::kMp3CameraChange, pg::kMp3Fov),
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
  if (module_prefix == "mpt_mp3") {
    return mp3_trilogy_patches();
  }
  return {};
}

} // namespace mpt::recomp
