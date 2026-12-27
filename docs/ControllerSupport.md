# Controller Support & Input Architecture

## 1. Mandatory Requirement: 100% Controller-Only Playability

The player must be able to launch the application, open/navigate the F1 Visor configuration menu, navigate the Trilogy launcher (`rs5fe_p`), select any of the three games, play through the entire Trilogy, and complete every puzzle and boss without touching a keyboard, mouse, Wii Remote, or Nunchuk.

## 2. SDL3 Input Layer (`src/input/`)

Built on **SDL3 Gamepad API** (`SDL_Gamepad`):
- **Supported Controllers**: Xbox (One/Series/360), PlayStation (DualSense/DualShock 4), Nintendo Switch Pro, Steam Input virtual gamepads, and generic SDL-mapped controllers.
- **Hotplugging**: Automatic `SDL_EVENT_GAMEPAD_ADDED` / `SDL_EVENT_GAMEPAD_REMOVED` tracking without restarting.
- **Several controllers**: every connected controller drives player one (buttons combined, each stick and trigger
  from the controller pushing it furthest). Button prompts and rumble follow the controller used last (a button
  press or a clear stick/trigger push), so plugging in a PlayStation pad and pressing a button shows PlayStation icons.
- **Automatic Glyph Detection**: Queries `SDL_GetGamepadType()` to display matching button prompts (`Auto`, or overridden to `Xbox`, `PlayStation`, `Nintendo`, `Wii (original)`).
- **In-game button prompts (Stage 3T)**: the games' Wii button icon textures (A, B, 1, 2, +, -, C, Z and their highlighted versions; 39 textures of the shared Trilogy UI and MP3, `src/gfx/texpack/src/button_prompts.cpp`) are replaced through the texture replacement path by icons of the controller button they are mapped to right now: Xbox (coloured A/B/X/Y, LB/RB/LT/RT, View/Menu), PlayStation (Cross/Circle/Square/Triangle, L1/R1/L2/R2, Create/Options), Nintendo (B/A/Y/X by position, L/R/ZL/ZR, -/+). Icons are drawn at 128x128 from the system's bold font (Segoe UI Bold on Windows) with stb_truetype, inside the original icon's extent. They follow the layout: MP3 and the Trilogy menu use the standard mapping (A South, B East, 1 West, 2 North); MP1/MP2 with dual-stick controls show A as RT and B as South in play and A South / B East in menus, switching live. With `Auto` they appear while a controller is in use and the Wii icons return for keyboard and mouse. Run-only `--button-prompts N`. Checked on the Trilogy save-slot screen (`B Back` as an Xbox B and a PlayStation Circle); MP1/MP2/MP3 hint screens not yet seen in a run. The Nunchuk stick is drawn as the left stick, and wide legend images are redrawn at their own aspect: MP1's map legend shows Rotate as the left stick and Move as `LT + left stick` (`L2 + L` on PlayStation) instead of `Z + stick` (2026-12-13, textures found by dumping the map screen). Icons inside text fonts (inline glyphs in strings) are not replaced yet.
- **Analog Conditioning**: Configurable left/right radial deadzones (scaled radial clamping), sensitivity multiplier, and Y-axis inversion.
- **Vibration**: Mapped cleanly to `SDL_RumbleGamepad()` for Wii Remote rumble (`WPADControlMotor`) and UI feedback tests.
- **Gyro Aiming (Optional)**: Queries `SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO)` for future optional gyro-assisted fine aiming on DualSense / Switch Pro / Steam Deck.

## 3. Insights from PrimeHack (`references/primehack`)

PrimeHack's Trilogy implementation (GPL-2.0-or-later; since Stage 3T its MP1 FpsControls logic and code patches are ported, see `src/runtime/src/prime_controls.cpp`, `tools/mpt_recomp/src/patches.cpp` and section 5) clarifies why naive Wii Remote pointer mapping feels poor and how native dual-stick FPS control works in Retro's `rs5` engine:
- **Camera Decoupling**: In Wii Trilogy, turning the camera requires moving the IR cursor toward screen edges ("bounding box"). For modern dual-stick play, right-stick X/Y directly drives player yaw/pitch angles (`firstperson_pitch` and yaw velocity) while keeping the reticle centered (unlocked during free-aim/menu cursor states when appropriate).
- **Lock-On Behavior**: While locked onto a target (`lockon_state`), camera pitch/yaw tracks the target transform (`camera_xf`) so releasing lock-on never causes a 1-frame camera snap.
- **Direct Beam & Visor Selection**: Wii Trilogy holds `+`/`-` and points at a radial menu (`beamvisor_menu_state`). On a modern controller, D-pad or bumper+face-button chords can trigger direct beam/visor switching (or optional radial menu with left stick).
- **Spring Ball Button**: Wii Trilogy requires flicking the Wii Remote up (`wiimote_shake_override`). Replaced with a dedicated Morph Ball Jump button (e.g., `A`/`Cross` while morphed).

## 4. Control Schemes (Planned M4/M5)

1. **Modern Dual-Stick (Default)**:
   - Left Stick: Move / Strafe
   - Right Stick: Look / Turn (direct pitch + yaw)
   - Right Trigger: Fire Beam / Charge
   - Left Trigger: Lock-On / Morph Ball Boost
   - Left Bumper: Jump / Space Jump / Morph Spring Ball
   - Right Bumper: Missile / Hypermode / Grapple (contextual)
   - D-Pad: Visor / Beam quick select (with hold-to-open radial fallback)
   - `Back + Start` (or Guide/Home): Open/Close F1 Visor Configuration Menu
2. **Classic GameCube-Inspired Mode**:
   - Restores traditional single-stick movement + Lock-On + C-stick/D-pad beam/visor mapping where applicable, while keeping menu/cursor/motion actions accessible on standard buttons.

## 5. Implemented: PrimeHack Dual-Stick Controls (Stage 3T, MP1, MP2 and MP3)

`Dual-Stick Controls` in the F1 menu (on by default; `dual_stick_controls` in `zebes.ini`) turns on a port of PrimeHack's FpsControls for all three games (Trilogy NTSC-U addresses, which match `rs5mp1_p.dol`, `rs5mp2_p.dol` and `rs5mp3_p.dol`; 12, 15 and 32 patches):
- **Code patches at recompile time**: PrimeHack's instruction patches (pitch smoothing, floor pitch, reticle bounds, cursor, arm-cannon lag, beam/visor menus) are emitted by `zebes-recomp` behind runtime groups (`RuntimeDispatcher::patch_on`), with the beam-change assembly patch as a native hook. The game runs unpatched until the option is on, and boot tests never turn it on.
- **Camera**: the right stick turns yaw/pitch at PrimeHack's default controller rates (horizontal 45, vertical 35, camera sensitivity 15); the runtime writes the player rotation and first-person pitch each `WPADRead`. Lock-on follows the camera, morph ball keeps the facing, menus leave the camera alone. `Invert X-Axis` / `Invert Y-Axis` and the sensitivity apply.
- **Layout (play)**: RT fire (A), LT lock-on (Z), South jump (B), East fire (A), West morph ball (C), RB / North missile, D-pad visors (right Combat, up Scan, left Thermal, down X-Ray), LB + D-pad beams (up Power, right Wave, down Ice, left Plasma), Back map (1), Start pause (2), LB + Back/Start the -/+ menus, R3 recentres pitch, Guide Home.
- **MP2**: the same layout; beams up Power, right Dark, down Light, left Annihilator; visors right Combat, up Scan, left Dark, down Echo.
- **MP3 (Corruption)**: PrimeHack's `run_mod_mp3`/`init_mod_mp3` port. The same camera and layout (no beams to pick; D-pad visors right Combat, up Scan, left Command, down X-Ray); **Y throws the grapple lasso** while locked onto a grapple point and letting go pulls (PrimeHack's grapple bind, hold mode: the pull completes in about 23 frames), pushing the move stick forward/back while lassoed keeps the game's own voltage animation; the jump button also counts as the Wii Remote shake (spring ball). Menus with a cursor, the ship cockpit and other states without free first-person control give the stick back to the pointer (menu cursor), and the Ridley fall turns every patch off so the reticle aims with the pointer, as in PrimeHack. PrimeHack's guest variables (lasso tension/state, grapple trigger) and its two detours (control state, shake) are native hooks: no guest memory is taken (PrimeHack's free zone at `0x80676C00` is part of the GX FIFO in this runtime, see Status.md Stage 3P).
- **Layout (menus)**: South confirms (A), East cancels (B), D-pad moves, LB is - and RB is + (the map's zoom out / zoom in); the right stick moves the pointer again, like PrimeHack's menu cursor: it moves at a speed set by the tilt (square response, F1 > Controls > `Menu Cursor Speed`) and stays where it is let go. The Trilogy menu uses the same cursor with any layout.
- **MP3 motion controls (PrimeHack `ContextSensitiveControls`)**: point at a lever or the ship's thruster handle and press the Wii A action to grab it. Use the **move stick forward/back** (or **W/S**) for the push/pull gesture. For combination locks and DNA scanners, use **move stick left/right** (or **A/D**). The latter replaces the original twist reading at `0x801F807C` / `0x801FA294`. The cockpit radio uses the pointer and Wii A to select its symbols. The log prints `MP3 motion puzzle <id> state <n>` when a context action changes state.
- **Keyboard and mouse (all three games)**: with Dual-Stick Controls, first-person play takes PrimeHack's default
  keyboard/mouse layout. The mouse is captured and turns the camera (PrimeHack's mouse formula, `sensitivity x
  kTurnrateRatio / 60` radians per count; F1 > Controls > `Mouse Sensitivity`, default 15, and the invert options
  apply). Left click fires, right click locks on, F or middle click fires a missile, WASD moves, Space jumps, Ctrl
  morphs, Tab opens the map, the ` key pauses, 1-4 pick beams, E + 1-4 pick visors (E alone Combat), the wheel
  picks the next or previous beam (visor while E is held), and Shift throws the grapple lasso in Corruption. The
  keys act as the gamepad's buttons, so they reach the same features. Esc / H is Home and = / - are Plus / Minus.
  **Rebinding**: every key and mouse button above except the wheel, Esc / H and = / - can be changed in F1 >
  Controls > Keyboard & Mouse (select an action and press a key or mouse button; Shift-click adds a second key;
  Delete clears; Reset Keyboard & Mouse restores the defaults). They are saved in `[Keyboard]` in `zebes.ini` as
  SDL key names and `Mouse Left/Right/Middle/X1/X2` joined by ` | ` (`src/input/src/key_bindings.cpp`).
  Menus, cutscenes and the Morph Ball's map free the mouse and keep the Wii mapping: the mouse is the pointer,
  left click A, right click B, Enter/Space A, Backspace B, arrows the D-pad, 1 / 2 the Wii 1 / 2.
- **Still to do**: a Spring Ball button for MP1/MP2, PrimeHack's context-sensitive camera locks and lock-on reticle aiming (MP3), a hands-on check of the MP3 lasso and the motion controls.
