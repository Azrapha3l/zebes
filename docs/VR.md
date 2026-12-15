# VR mode (design, not started)

Playing the Trilogy in a VR headset, starting with the Meta Quest 3 streamed from the PC. This is a design
document: nothing here is built yet. Status and results go in [Status.md](Status.md) once work starts.

The games suit VR well. Samus sees the world through her visor, so the HUD already reads as the inside of a
helmet, and the Wii versions aim by pointing the Wii Remote at the screen, which a tracked VR controller does
naturally. Real hand motion can also take the place of the Wii's motion gestures (levers, twists, the MP3
grapple lasso) instead of the stick stand-ins the flat-screen modes use.

## 1. Platform

**PC VR through OpenXR (first).** Zebes keeps running on the PC and renders to the headset through OpenXR's
Vulkan binding. The Quest 3 connects with Quest Link (cable), Air Link, Virtual Desktop or Steam Link, as for
any PC VR game. Any other OpenXR headset (Index, Pico, WMR) works the same way. No separate installer: VR is
a mode of the normal build (`--vr`, and a "Play in VR" button in Zebes-Launcher).

- OpenXR loader: Apache-2.0, compatible with GPL-3.0-or-later; add it to [ThirdParty.md](ThirdParty.md).
- Dolphin's VR fork may serve as a reference for stereo replay of GX draw lists (Dolphin is
  GPL-2.0-or-later); credit it in ThirdParty.md if any code is taken.

**Standalone Quest (later, maybe).** An Android ARM64 build sideloaded as an APK. The recompiled game code is
C++ and not tied to x86, but the runtime, audio, input and Vulkan paths need an Android port, zebes-build
needs an Android NDK cross toolchain to build the game modules from the player's disc on the PC, and the
Quest's mobile GPU has far less headroom for stereo rendering. Only worth trying once PC VR works.

## 2. Rendering

The Vulkan renderer already records each guest frame's draws and can replay them with changed matrices:
Smooth Motion draws in-between frames that way (`GxVulkanRenderer`, per-draw projection and Xf records). VR
reuses that replay.

- **Two eyes.** Each guest frame is drawn once per eye into the OpenXR swapchain images, with the view matrix
  offset by that eye's pose (half the IPD) and the eye's own projection (OpenXR field of view). Only draws with
  a perspective GX projection get the eye transform.
- **HUD on a helmet panel.** Orthographic draws (visor HUD, text, scan window) go to a separate layer drawn on
  a curved panel at a fixed distance in front of the eyes, head-locked like a helmet. HUD distance and size are
  settings. Draws that are perspective but HUD-like (MP1/MP2 visor frame geometry, the arm cannon) may need a
  per-game list; to be found by dumping a frame (`--dump-batches`).
- **Head tracking is render-only.** Head rotation turns the rendered view; the game's camera and aim do not
  move with it (see section 5). This keeps latency low and the game unchanged.
- **Virtual screen for non-first-person scenes.** Cutscenes, the Morph Ball, the map, menus, the Trilogy
  frontend, the ship cockpit views and anything else with a camera outside Samus's head are shown flat on a
  large virtual screen, to avoid motion sickness. Detection: the game's camera mode or player state (per game,
  from the same memory the PrimeHack camera patches read), with a manual toggle as a fallback.
- **Frame rate.** The games run at 60 fps; the Quest 3 runs at 72, 90 or 120 Hz. Head pose is applied at
  presentation time from the newest frame, Smooth Motion supplies in-between frames, and the runtime's own
  reprojection covers the rest.
- **EFB effects.** Screen-space effects built from EFB copies (Scan visor tint, Thermal and X-Ray visors,
  bloom, the Echo visor) are copied per eye. The copy-image sizing fixed for the MP2 scan tint (one image per
  address, sized for its largest copy) must hold per eye.
- **Cost.** Two views at roughly 2064x2208 per eye (Quest 3 default) is about 3.5x the pixels of a 1080p
  frame; internal resolution in VR is set per eye.

## 3. Control mode

VR is its own control mode, beside the standard and dual-stick (PrimeHack) modes, and is switched on with VR
mode. The flat-screen workarounds are runtime groups already (`RuntimeDispatcher::patch_on`, the context
controls in [ControllerSupport.md](ControllerSupport.md)), so VR mode turns them off rather than removing
anything:

| Flat-screen feature | In VR mode | Why |
|---|---|---|
| PrimeHack camera patches (stick aims the reticle, pitch, cursor) | Off, except possibly turning | The controller points, as on the Wii |
| Stick stand-ins for push/pull, twist, DNA scanners, pumps | Off | Real hand motion does these |
| MP3 lasso on Y with hold-to-pull | Off | Real Nunchuk-style yank |
| Jump button as Wii Remote shake (spring ball) | Off | Real shake |
| D-pad direct visor and beam hotkeys | Optional | The game's own hold-and-point wheel works again |
| Button prompt replacement | Quest icon set | Prompts show Quest buttons |

## 4. Mapping

The right controller is the Wii Remote and the left is the Nunchuk; a left-handed option swaps them.

| Quest | Wii | Action |
|---|---|---|
| Right controller pointing | IR pointer | Aim, menu cursor |
| Right trigger | A | Fire, confirm |
| Right A | B | Jump |
| Right B | 1 | Map |
| Right grip | Missile input | Missile |
| Right stick | (none) | Turn (snap or smooth) |
| Right stick click | (none) | Recentre the view |
| Left stick | Nunchuk stick | Move |
| Left trigger | Z | Lock-on |
| Left grip | C | Morph Ball |
| Left X | `-` | Visor wheel (hold and point) |
| Left Y | `+` | Beam wheel / Hypermode (hold) |
| Left menu | 2 | Pause |
| Shake right controller | Wii Remote shake | Spring Ball, shake-offs |
| Thrust / yank left controller | Nunchuk thrust / pull | Grapple lasso, voltage |
| Push, pull, twist right controller | Wii Remote motion | Levers, pistons, rotary switches, locks, scanners |
| Long press left menu | Home | F1 menu |

The exact missile input differs between games (MP1/MP2 vs MP3); the table entry stands for "whatever the game
uses for missiles". Each game gets a pass through the [motion inventory](MotionInteractions.md) to confirm
every row.

### Pointer

The Wii pointer is a 2D position on the TV. In VR the right controller's ray is intersected with the plane the
game image is projected on (the eye-centre projection plane of the current frame) and converted to the
pointer's screen coordinates, so the reticle sits where the controller points in the world. On the virtual
screen the ray is intersected with the screen quad instead (menus, map, cockpit).

### Motion

Controller pose and velocity from OpenXR become accelerometer readings for the emulated Wii Remote and
Nunchuk (gravity plus linear acceleration in the controller's frame, in the WPAD units and calibration the
runtime already reports). Gesture thresholds stay the game's own. Twist uses the controller's roll.

## 5. Open questions

- **Turning.** On the Wii, pointing at the screen edge turns Samus; with head tracking that feels wrong.
  Right-stick turning likely needs the turn part of the camera patch kept on in VR, or a direct write of the
  player's yaw. Snap turn by default, smooth turn as an option.
- **Head versus aim.** Render-only head tracking (above) is the starting point; an option could let the head
  nudge the game's look direction.
- **Pointer plane.** Whether aim lines up well enough near the edges of the field of view, given the game's own
  bounding box for free aim.
- **HUD-like 3D draws.** Which perspective draws belong on the helmet layer in each game.
- **Seated or standing**, and a height setting for standing play.
- **F1 menu** on a floating panel used with a laser pointer.
- **Quest prompt icons** as a fourth family beside Xbox, PlayStation and Nintendo in the prompt replacer.

## 6. Plan

1. **Stereo MP3.** OpenXR session, per-eye replay, head-locked HUD panel, virtual screen for cutscenes and
   menus. Check: the opening cockpit and first room seen in the headset through Quest Link, with no Vulkan
   validation errors.
2. **Controllers.** Pointer from the right controller, button mapping, VR control mode toggling the flat-screen
   workarounds off. Check: shoot, lock on, scan and use the visor wheel in MP3.
3. **Motion.** Accelerometer synthesis; the MP3 lasso, levers, rotary switches and DNA scanners by hand. Check
   each MP3 row of the motion inventory.
4. **MP1 and MP2.** HUD-like draw lists, spring ball, the MP2 Echo and Dark visors in stereo.
5. **Comfort and polish.** Snap/smooth turn, HUD distance, height, the F1 menu panel, Quest prompts.
6. **Standalone Quest** (optional, separate project): Android port and cross-compiling installer.
