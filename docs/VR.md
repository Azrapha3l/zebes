# VR mode

Play the Trilogy in a VR headset, streamed from the PC. The first target is the Meta Quest 3S (and Quest 3,
Quest 2, Quest Pro the same way). Stage 1 is built: stereo, head-driven camera and Touch controllers. It has
not yet been checked in a headset. Status and results go in [Status.md](Status.md).

The games suit VR well. Samus sees the world through her visor, so the HUD already reads as the inside of a
helmet, and the Wii versions aim by pointing the Wii Remote at the screen, which a tracked VR controller can
do. Real hand motion can also take the place of the Wii's motion gestures (levers, twists, the MP3 grapple
lasso), replacing the stick stand-ins the flat-screen modes use.

## Playing on a Meta Quest 3S

Zebes runs on the PC and sends the picture to the headset, like any PC VR game. Nothing is installed on the
headset.

### What you need

- A Windows PC with a graphics card that supports Vulkan 1.3, and the game already built with Zebes-Launcher
  (Play works on the desktop).
- The **Meta Horizon Link** app for Windows (formerly "Oculus" / Quest Link), from meta.com. This is the PC
  side of Quest Link and Air Link, and the OpenXR runtime Zebes talks to.
- One of:
  - a **USB-C cable** (USB 3, 3 m or longer is comfortable). This is Quest Link.
  - **Air Link** over Wi-Fi: the PC wired to the router by Ethernet and the headset on 5 GHz or 6 GHz Wi-Fi
    in the same room.
- A Touch Plus controller in each hand.

### One-time setup

1. Install Meta Horizon Link on the PC and sign in with the same Meta account as the headset.
2. In the Link app, go to **Settings > General** and click **Set Meta Horizon Link as active** next to
   *OpenXR Runtime*. Skip this if it says Link is already the active runtime. If SteamVR was installed
   later, it may have taken this over; set it back here.
3. Still in **Settings > General**, turn on **Unknown Sources**. Zebes is not from the Meta store.
4. For Air Link: in **Settings > Beta**, turn on **Air Link**. Older versions show it there; newer versions
   have it on by default.
5. On the headset, open **Settings > Advanced** (or **Settings > System > Quest Link**) and turn on
   **Quest Link**.

### Each time you play

1. Start the Meta Horizon Link app on the PC.
2. Connect the headset:
   - **Cable:** plug the cable into the headset and a USB 3 port on the PC. In the headset, accept
     *Enable Quest Link?* or open **Quick Settings > Quest Link** and click **Launch**.
   - **Air Link:** in the headset, open **Quick Settings > Quest Link**, turn on **Use Air Link**, pick the PC
     and click **Launch**.

   You are now in the grey Link home inside the headset.
3. On the PC, start Zebes in VR, either way:
   - **Zebes-Launcher > Play in VR**, or
   - from a terminal in the game folder: `.\Zebes.exe --vr`. Add `--game mp1`, `mp2` or `mp3` to go
     straight to one game.
4. Put the headset on. The game appears in front of you. Menus, the Trilogy menu, cutscenes and the Morph
   Ball show on a large flat screen ahead (this is expected, not a fullscreen problem); once you play in
   first person you are inside Samus's visor and the view follows your head. Point the right controller at
   the screen to move the Wii Remote pointer and pull the right trigger (or press A) to select.
5. Sit or stand facing the way you want to play and click the **right stick** to recentre.

The desktop window keeps showing the game (one eye), so others can watch. Closing the game, or quitting the
Link home, ends VR mode. If the headset is not connected when Zebes starts, the game starts on the desktop
and the log (`zebes.log`, or F12 report) says why, for example *No headset found* or *No OpenXR runtime is
active*.

**Other ways to connect** work the same way. Each one is its own OpenXR runtime, so set it as active:
Virtual Desktop (its *VDXR* runtime), Steam Link (SteamVR), or ALVR (SteamVR).

### Controls (Touch controllers)

| Touch | Game |
|---|---|
| Head | Look and aim: the camera follows your head, and the reticle stays at the centre of your view |
| Left stick | Move |
| Right stick left/right | Turn (smoothly; push further to turn faster) |
| Right stick click | Recentre the view |
| Right controller (pointing) | The Wii Remote pointer in menus and pointer scenes (the MP3 cockpit) |
| Right trigger | Fire; select in the Trilogy menu |
| Left trigger | Lock on |
| A | Jump |
| B | Missile |
| X | Morph Ball |
| Y | Map |
| Left menu button | Pause |
| Y + left menu button | The F1 menu (it shows in the desktop window for now) |
| Right grip + right stick | Visors (up, down, left, right as the D-pad) |
| Left grip + right stick | Beams (as LB + D-pad) |
| Left stick click | The gamepad's left stick click |

These go through the dual-stick (PrimeHack-style) layout, so they need **Dual-stick controls** on in the F1
menu (the default). A gamepad still works alongside the Touch controllers; its right stick still turns.

**Comfort.** Turning is smooth; if it makes you queasy, turn your body instead and take breaks. In first-person play the game's field of view is
widened to cover the headset's (top to bottom); a little of the sides may stay dark. Take a break if you feel unwell.

### Testing without a headset

`Zebes.exe --vr-preview --hidden-run N --screenshot DIR --screenshot-every K` draws both eyes as VR mode does,
with a made-up head motion, and saves them side by side (left | right) as `shot_*.ppm`. It needs no OpenXR
runtime.

## 1. Platform

**PC VR through OpenXR.** Zebes renders to the headset through OpenXR's Vulkan binding
(`XR_KHR_vulkan_enable2`): the runtime creates the Vulkan instance and device (`VkCreateHooks` in
`VkContext`), so the game renders on the GPU the headset is connected to. The OpenXR loader
(`libopenxr_loader.dll`, Apache-2.0, from MSYS2's `openxr-sdk`) ships beside Zebes.exe and is loaded only
when VR mode starts. Builds and runs without `--vr` do not need it. No separate installer: VR is a mode of
the normal build.

**Standalone Quest (later, maybe).** An Android ARM64 build sideloaded as an APK. The recompiled game code is
C++ and not tied to x86, but the runtime, audio, input and Vulkan paths need an Android port, zebes-build
needs an Android NDK cross toolchain to build the game modules from the player's disc on the PC, and the
Quest's mobile GPU has far less headroom for stereo rendering. Only worth trying once PC VR works.

## 2. Rendering (stage 1, built)

- **Head-driven camera.** The headset's yaw and pitch drive the game's camera through the dual-stick camera
  code (`PrimeControls`): in free look, camera yaw = body yaw + head yaw, and camera pitch = head pitch. The
  right stick's smooth turning changes the body yaw. So you look and aim with your head, the reticle sits at the
  centre of the view, and the game draws what you look at.
- **Two eyes, latency hidden.** The guest renders 60 frames a second; the headset refreshes at 72 to 120 Hz.
  Each headset frame, `GxVulkanRenderer` redraws the newest guest frame once per eye with the eye's pose
  relative to the camera the game drew it with. The camera yaw and pitch travel with the frame in
  `GxFrameSnapshot::host_tag`. The difference (the head moved since the guest sampled it, and each eye's
  offset from the head centre) is applied as a view matrix to every draw with a perspective projection
  (`apply_eye_view`). Orthographic draws (HUD, text) stay as they are, at infinity. Readbacks of EFB copies
  run for the first eye of a new frame only.
- **Projection layer.** The eye images keep the game's own projection. The OpenXR projection layer gives the
  compositor each eye's pose and the field of view taken from that projection (`drawn_fov`), and the
  compositor places the image. The headset's wider view outside it stays dark.
- **Virtual screen.** When the frame is not the first-person view (menus, Trilogy menu, map, cutscenes,
  Morph Ball, cockpit, loading), it is drawn once, unchanged, and shown on a quad layer 2.5 m ahead and 3 m
  wide. The detection is `PrimeControls::vr_camera_tag()`, the same states the dual-stick mode uses.
- **Smooth Motion** is off in VR. Every headset refresh is already drawn with the newest head pose.
- **sRGB eye images.** The runtime's eye images are sRGB; the eye blit (`blit.frag`, mode bit 10) writes
  linear values so the compositor shows the same colours as the desktop.

### Later rendering work

- **HUD on a helmet panel.** Orthographic draws on a curved, head-locked panel at a set distance (the stage 1
  HUD is at infinity). Draws that are perspective but HUD-like (MP1/MP2 visor frame geometry, the arm cannon)
  may need a per-game list.
- **Wider field of view** (built). In VR the game camera's vertical field of view is set from the eyes'
  views (twice the arctangent of the larger of up and down, 55 to 150 degrees), as PrimeHack's FOV setting
  does it (`ViewModifier`): the camera's FOV each input sample, the game's own FOV resets and view culling
  patched out (`patch_group::kMp1Fov`/`kMp2Fov`/`kMp3Fov`), the arm cannon moved in, and MP3's camera
  changes hooked. The same pixels then cover more of the scene, so a higher internal resolution helps.
- **Internal resolution per eye**, and the copy-image sizing of EFB effects checked per eye.

## 3. Control mode

VR is its own control mode, beside the standard and dual-stick modes. Stage 1 uses the dual-stick layout with
the head in place of the right stick. The flat-screen workarounds are runtime groups already
(`RuntimeDispatcher::patch_on`, the context controls in [ControllerSupport.md](ControllerSupport.md)), so
later stages turn them off in VR mode rather than removing anything:

| Flat-screen feature | In VR mode | Why |
|---|---|---|
| PrimeHack camera patches | On (stage 1): the head drives them | The game camera follows the head |
| Stick stand-ins for push/pull, twist, DNA scanners, pumps | On until stage 3, then off | Real hand motion does these |
| MP3 lasso on Y with hold-to-pull | On until stage 3, then off | Real Nunchuk-style yank |
| Jump button as Wii Remote shake (spring ball) | On until stage 3, then off | Real shake |
| D-pad direct visor and beam hotkeys | On (grip + right stick) | No pointing wheel yet |
| Button prompt replacement | Quest icon set (later) | Prompts show Quest buttons |

### Pointer aim (later option)

On the Wii, the reticle follows the pointer. As an option, the right controller's ray can be intersected
with the plane the game image is projected on and converted to the pointer's screen coordinates, so the
reticle sits where the controller points (aim with the hand, look with the head). On the virtual screen the
ray is intersected with the screen quad instead (menus, map, cockpit).

### Motion (later)

Controller pose and velocity from OpenXR become accelerometer readings for the emulated Wii Remote and
Nunchuk (gravity plus linear acceleration in the controller's frame, in the WPAD units and calibration the
runtime already reports). Gesture thresholds stay the game's own. Twist uses the controller's roll.

## 4. Open questions

- **World scale.** Eye offsets are applied at 1 game unit per metre (`eye_view_matrix`'s `world_scale`).
  To check in the headset; may become a setting.
- **Lock-on.** While locked on, the game turns the camera; the frame shows where it points relative to the
  body, which can differ from the head. To check for comfort.
- **Pointer plane.** Whether pointer aim lines up well enough near the edges of the field of view.
- **HUD-like 3D draws.** Which perspective draws belong on the helmet layer in each game.
- **Seated or standing**, and a height setting for standing play.
- **F1 menu** on a floating panel used with a laser pointer.
- **Quest prompt icons** as a fourth family beside Xbox, PlayStation and Nintendo in the prompt replacer.

## 5. Plan

1. **Stereo and head tracking** (built). OpenXR session, per-eye redraw, head-driven camera, smooth turn, Touch
   controls, virtual screen for menus and cutscenes, `--vr-preview`. Check: the MP3 opening and first rooms
   in the headset through Quest Link, with no Vulkan validation errors.
2. **Pointer and HUD.** Optional pointer aim from the right controller, the head-locked HUD panel, a wider
   field of view.
3. **Motion.** Accelerometer synthesis; the MP3 lasso, levers, rotary switches and DNA scanners by hand.
   Check each MP3 row of the motion inventory.
4. **MP1 and MP2.** HUD-like draw lists, spring ball, the MP2 Echo and Dark visors in stereo.
5. **Comfort and polish.** Smooth turn option, HUD distance, height, the F1 menu panel, Quest prompts.
6. **Standalone Quest** (optional, separate project): Android port and cross-compiling installer.
