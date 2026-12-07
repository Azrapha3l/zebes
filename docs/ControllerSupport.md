# Controller Support & Input Architecture

## 1. Mandatory Requirement: 100% Controller-Only Playability

The player must be able to launch the application, open/navigate the F1 Visor configuration menu, navigate the Trilogy launcher (`rs5fe_p`), select any of the three games, play through the entire Trilogy, and complete every puzzle and boss without touching a keyboard, mouse, Wii Remote, or Nunchuk.

## 2. SDL3 Input Layer (`src/input/`)

Built on **SDL3 Gamepad API** (`SDL_Gamepad`):
- **Supported Controllers**: Xbox (One/Series/360), PlayStation (DualSense/DualShock 4), Nintendo Switch Pro, Steam Input virtual gamepads, and generic SDL-mapped controllers.
- **Hotplugging**: Automatic `SDL_EVENT_GAMEPAD_ADDED` / `SDL_EVENT_GAMEPAD_REMOVED` tracking without restarting.
- **Automatic Glyph Detection**: Queries `SDL_GetGamepadType()` to display matching button prompts (`Auto`, or overridden to `Xbox`, `PlayStation`, `Nintendo`).
- **Analog Conditioning**: Configurable left/right radial deadzones (scaled radial clamping), sensitivity multiplier, and Y-axis inversion.
- **Vibration**: Mapped cleanly to `SDL_RumbleGamepad()` for Wii Remote rumble (`WPADControlMotor`) and UI feedback tests.
- **Gyro Aiming (Optional)**: Queries `SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO)` for future optional gyro-assisted fine aiming on DualSense / Switch Pro / Steam Deck.

## 3. Insights from PrimeHack (`references/primehack`)

Studying PrimeHack's Trilogy implementation (GPLv2+, architectural reference only — zero code copied) clarifies why naive Wii Remote pointer mapping feels poor and how native dual-stick FPS control works in Retro's `rs5` engine:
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
