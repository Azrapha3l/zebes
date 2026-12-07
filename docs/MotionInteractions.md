# Wii Motion Control Replacement Inventory

Every Wii Remote IR pointer, accelerometer, shake, swing, push/pull, twist, and pump interaction across *Metroid Prime Trilogy* must be replaced with intuitive standard controller inputs. No mandatory gameplay interaction may remain dependent on physical motion controls.

Status Legend: `Catalogued` (identified from research) | `In Progress` | `Implemented` | `Verified`

## 1. Trilogy Frontend Launcher (`rs5fe_p.dol`)

| Interaction | Original Wii Input | Planned Controller Replacement | Status |
|---|---|---|---|
| Main menu / profile / gallery navigation | Wii Remote IR pointer + A/B | Left Stick / D-Pad cursor + focus-snapping UI navigation, A confirm, B back | Catalogued |
| File name / Mii / profile text entry | IR pointer on-screen keyboard | Native controller-navigable OSK / D-Pad grid (TriRod `osk` pattern) | Catalogued |
| Sound / option sliders | IR drag | Left/Right D-Pad or Stick stepping | Catalogued |

## 2. Metroid Prime (`rs5mp1_p.dol`)

| Interaction | Original Wii Input | Planned Controller Replacement | Status |
|---|---|---|---|
| Free Aim & Turning | IR pointer toward bounding box | Right Stick direct FPS camera look (Modern) + optional Lock-On free-aim offset | Catalogued |
| Visor / Beam Quick Menu | Hold `-` / `+` + IR point | D-Pad direct hotkeys + optional Left-Stick radial selection | Catalogued |
| Morph Ball Spring Ball | Shake / flick Wii Remote upward | Dedicated Jump button (`A` / South) while morphed | Catalogued |
| Map / Pause / Logbook cursor & pan | IR pointer + B drag | Left Stick pan/cursor, Right Stick rotate/zoom, triggers zoom | Catalogued |
| Title screen / Save slot selection | IR pointer | D-Pad / Left Stick cursor + focus navigation | Catalogued |

## 3. Metroid Prime 2: Echoes (`rs5mp2_p.dol`)

| Interaction | Original Wii Input | Planned Controller Replacement | Status |
|---|---|---|---|
| Free Aim & Turning | IR pointer toward bounding box | Right Stick direct FPS camera look | Catalogued |
| Visor / Beam Quick Menu | Hold `-` / `+` + IR point | D-Pad direct hotkeys + optional Left-Stick radial selection | Catalogued |
| Morph Ball Spring Ball | Shake / flick Wii Remote upward | Dedicated Jump button while morphed | Catalogued |
| Map / Pause / Logbook cursor & pan | IR pointer + B drag | Left Stick pan/cursor, Right Stick rotate/zoom | Catalogued |
| Screw Attack / Seeker Missile lock | IR sweep across targets + fire | Right Stick / Lock-on sweep + Charge release | Catalogued |

## 4. Metroid Prime 3: Corruption (`rs5mp3_p.dol`)

*Metroid Prime 3* contains the highest density of motion-gated interactions. PrimeHack's `ContextSensitiveControls.cpp` and `FpsControls.cpp` confirm the underlying state machines (`motion_vf`, `dna_scanner_vftable`, `puzzle_state`, `ORBIT_STATE_GRAPPLE`).

| Interaction | Original Wii Input | Planned Controller Replacement | Status |
|---|---|---|---|
| Free Aim & Turning | IR pointer | Right Stick direct FPS camera look | Catalogued |
| Visor Selection | Hold `-` + IR point | D-Pad / Visor radial with Left Stick | Catalogued |
| Hypermode Toggle | Hold `+` | Dedicated Hypermode button / chord | Catalogued |
| Morph Ball Spring Ball | Shake Wii Remote | Dedicated Jump button while morphed | Catalogued |
| **Grapple Lasso (latch & yank)** | Thrust Nunchuk forward, then pull Nunchuk back | Lock-On + Grapple button to latch; press/hold Grapple or Pull Back (`LS Down` / button) to yank | Catalogued |
| **Grapple Swing** | Point + Grapple | Lock-On + Grapple button | Catalogued |
| **Grapple Voltage (drain/overload)** | Thrust Nunchuk | Lock-On + Grapple button | Catalogued |
| **Push / Pull Levers & Pistons** (e.g., power cells, energy plugs, GFS Valhalla/Bryyo mechanisms) | Push/pull Wii Remote along Z axis (`puzzle_state == 3`) | Left Stick Up/Down (or contextual prompt buttons) driving push/pull step directly | Catalogued |
| **Twist / Rotary Switches & Combination Locks** (`motion_vf + 0x38`) | Twist Wii Remote wrist roll | Left Stick Left/Right (or LB/RB) driving `rotary_velocity` | Catalogued |
| **DNA / Hand / Command Visor Scanners** (`dna_scanner_vftable`) | Twist/align Wii Remote | Left Stick Left/Right + contextual confirm | Catalogued |
| **Pump Handles / Welding / Fuel Gel Pumps** | Repeated push-pull pumping | Hold or rhythmic tap button / Left Stick Up-Down | Catalogued |
| **Ship Command Visor / Landing Pad Dials** | IR point at cockpit switches + pull/push/twist | D-Pad / Left Stick switch cycling + `A` activate + stick twist | Catalogued |
| **Pedal / Ship Radio Tuners** | IR point + twist | Auto-aligned camera + Left Stick dial tuning | Catalogued |
| **Boss/Enemy Shake-Off** (e.g., Metroids / Phazon) | Shake Wii Remote & Nunchuk | Tap/Mash contextual button (or Jump/Fire) | Catalogued |
| **Thermal / X-Ray / Command Visor UI** | IR pointer targeting | Center reticle / Right Stick + Lock-On | Catalogued |
| **Phazon / Ridley Free-Fall Sequence** | Tilt / IR aim | Right Stick / Left Stick aiming | Catalogued |
