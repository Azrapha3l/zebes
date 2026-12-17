#pragma once

// Identifiers shared by the recompiler (tools/mpt_recomp/src/patches.cpp) and the runtime for
// recompile-time code patches. The recompiler emits every patched instruction behind a test of its
// group (RuntimeDispatcher::patch_on), so a game runs unchanged until the runtime switches a group
// on; hooks run native code in place of a guest instruction range. Header-only, no dependencies.

namespace mpt::rt {

namespace patch_group {
inline constexpr unsigned kNone = 0;
// Metroid Prime (Trilogy, NTSC-U) first-person controls, from PrimeHack's FpsControls mod.
inline constexpr unsigned kMp1Fps = 1;        // pitch smoothing, floor pitch, reticle, cursor
inline constexpr unsigned kMp1GunMove = 2;    // arm cannon follows the camera without lag
inline constexpr unsigned kMp1BeamMenu = 3;   // no beam menu: beams are picked directly
inline constexpr unsigned kMp1VisorMenu = 4;  // no visor menu: visors are picked directly
inline constexpr unsigned kMp1BeamChange = 5; // beam selection from the runtime (hook)
// Metroid Prime 2: Echoes (Trilogy, NTSC-U), the same patches at its own addresses.
inline constexpr unsigned kMp2Fps = 6;
inline constexpr unsigned kMp2GunMove = 7;
inline constexpr unsigned kMp2BeamMenu = 8;
inline constexpr unsigned kMp2VisorMenu = 9;
inline constexpr unsigned kMp2BeamChange = 10;
// Metroid Prime 3: Corruption (Trilogy, NTSC-U).
inline constexpr unsigned kMp3Fps = 11;        // camera, reticle, control state, grapple slide
inline constexpr unsigned kMp3GunMove = 12;    // arm cannon follows the camera without lag
inline constexpr unsigned kMp3VisorMenu = 13;  // no visor menu: visors are picked directly
inline constexpr unsigned kMp3Lasso = 14;      // grapple lasso thrown and pulled from a button
inline constexpr unsigned kMp3LassoAnim = 15;  // lasso pull animation from the runtime
inline constexpr unsigned kMp3Rotary = 16;     // combination locks and DNA scanners turned from the stick
// A wider field of view (VR), from PrimeHack's ViewModifier: objects outside the game's own view
// are not culled, the game stops resetting the field of view, and (MP3) camera changes are seen.
inline constexpr unsigned kMp1Fov = 17;
inline constexpr unsigned kMp2Fov = 18;
inline constexpr unsigned kMp3Fov = 19;
inline constexpr unsigned kCount = 20;
} // namespace patch_group

namespace patch_hook {
inline constexpr unsigned kNone = 0;
inline constexpr unsigned kMp1BeamChange = 1;
inline constexpr unsigned kMp2BeamChange = 2;
inline constexpr unsigned kMp3ControlState = 3; // player control state left to the runtime
inline constexpr unsigned kMp3Shake = 4;        // Wii Remote shake from the jump button
inline constexpr unsigned kMp3LassoHand = 5;    // lasso tension (f2)
inline constexpr unsigned kMp3LassoState = 6;   // ProcessGrappleLasso result (r30)
inline constexpr unsigned kMp3LassoAnim = 7;    // pull animation (f0, f2)
inline constexpr unsigned kMp3TriggerGrapple = 8; // grapple throw (r3)
inline constexpr unsigned kMp3Rotary = 9;         // rotary turn speed (f1) instead of the Wii Remote twist
inline constexpr unsigned kMp3CameraChange = 10;  // the active camera changed (r0 = its id): set its FOV
inline constexpr unsigned kCount = 16;
} // namespace patch_hook

} // namespace mpt::rt
