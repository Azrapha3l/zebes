# Achievements

Zebes has its own achievement set for the three games: original names and descriptions, not a copy of
RetroAchievements' (which has no set for the Trilogy) or anyone else's. Unlocks are kept in
`<data>/achievements.txt` (one line each: id, unix time, `1` when a loaded save already had it).

## Where they show

- **F1 menu, Achievements page**: every achievement of the three games with its badge (its own glyph and
  colour, grey with a lock while locked), points, unlock date, and progress for counting ones.
- **Unlock popups**: bottom centre, one at a time, about five seconds each. When a loaded save already
  has several, one popup says how many.
- **RecompLauncher**: when it starts Zebes with achievements on (`RL_SESSION` set), each unlock is sent
  as a Recomp Achievements event (the achievement's id; `earlier` when a save already had it) and the
  launcher shows its own toast; Zebes hides its popups once the launcher says it shows them (`quiet`).
  Unlocks made outside the launcher are passed on as `earlier` at the next start. The channel is Zebes's
  own code (`src/achievements/src/rl_channel.cpp`), written from the published channel description.
  The launcher shows nothing until Zebes's list is live on its hub: `docs/achievements-list.json` is that
  list, for the maintainer to paste into the developer hub (https://recompstore.com/hub) once Zebes is
  claimed there. Regenerate it with `python setup/achievements_list.py` after changing the set.

## How they are checked

Every 30 guest frames Zebes reads the running game's player inventory (CPlayerState's item records:
amount and capacity per item) and checks each rule. Item numbers and memory chains are in
`src/achievements/src/definitions.cpp` and `tracker.cpp`, with their sources.

- The record count must match the game's (41, 109, 70), so a wrong address reads as "no inventory" and
  unlocks nothing.
- The first inventory of a session (and any change of three or more items at once, which is a loaded
  save) is a baseline: what it already meets unlocks as "from the save", except items a game gives at
  the start or takes away early (`from_save = false`), which unlock only when picked up live.
- Smoke tests unlock nothing.
- `--achievements-preview` opens the Achievements page and shows one popup (for checking the UI).

Not yet: bosses, endings, scan logbook and other progress outside the inventory (a later stage).
Prime 1's inventory chain is from PrimeHack and not yet checked against a Zebes report.

## The list

<!-- achievements table -->
| Game | Event id | Name | Description | Points |
| --- | --- | --- | --- | --- |
| Prime | `mp1_missile_launcher` | Rearmed | Recover the Missile Launcher on Tallon IV. | 5 |
| Prime | `mp1_morph_ball` | Tuck and Roll | Recover the Morph Ball. | 5 |
| Prime | `mp1_bombs` | Small Charges | Recover the Morph Ball Bombs. | 5 |
| Prime | `mp1_charge_beam` | Hold the Trigger | Recover the Charge Beam. | 5 |
| Prime | `mp1_space_jump` | Second Step | Recover the Space Jump Boots. | 10 |
| Prime | `mp1_varia_suit` | Heat Shield | Recover the Varia Suit. | 10 |
| Prime | `mp1_boost_ball` | Rolling Thunder | Recover the Boost Ball. | 10 |
| Prime | `mp1_spider_ball` | Rail Rider | Recover the Spider Ball. | 10 |
| Prime | `mp1_grapple` | Hooked | Recover the Grapple Beam. | 10 |
| Prime | `mp1_wave_beam` | Charged Atmosphere | Find the Wave Beam. | 10 |
| Prime | `mp1_ice_beam` | Cold Snap | Find the Ice Beam. | 10 |
| Prime | `mp1_plasma_beam` | Molten Core | Find the Plasma Beam. | 25 |
| Prime | `mp1_thermal_visor` | Heat Signature | Find the Thermal Visor. | 10 |
| Prime | `mp1_xray_visor` | Seeing Through It | Find the X-Ray Visor. | 25 |
| Prime | `mp1_gravity_suit` | Deep End | Find the Gravity Suit. | 25 |
| Prime | `mp1_phazon_suit` | Glowing Red | Find the Phazon Suit. | 25 |
| Prime | `mp1_power_bomb` | Clean Sweep | Find the Power Bomb. | 10 |
| Prime | `mp1_super_missile` | Heavy Ordnance | Find the Super Missile. | 10 |
| Prime | `mp1_wavebuster` | Chain Lightning | Find the Wavebuster. | 10 |
| Prime | `mp1_ice_spreader` | Frost Bloom | Find the Ice Spreader. | 10 |
| Prime | `mp1_flamethrower` | Open Flame | Find the Flamethrower. | 10 |
| Prime | `mp1_all_beams` | Four Colours | Have all four beams. | 25 |
| Prime | `mp1_all_combos` | Combination Lock | Have all four Charge Combos. | 25 |
| Prime | `mp1_artifact_1` | Chozo Legacy | Find a Chozo Artifact. | 10 |
| Prime | `mp1_artifact_6` | Half the Prophecy | Find six Chozo Artifacts. | 25 |
| Prime | `mp1_artifact_12` | The Seal Is Broken | Find all twelve Chozo Artifacts. | 50 |
| Prime | `mp1_energy_tank_1` | Spare Tank | Find an Energy Tank. | 5 |
| Prime | `mp1_energy_tank_7` | Seven Lives | Carry seven Energy Tanks. | 10 |
| Prime | `mp1_energy_tank_14` | Topped Off | Carry all fourteen Energy Tanks. | 25 |
| Prime | `mp1_missiles_50` | Stockpile | Carry 50 Missiles. | 10 |
| Prime | `mp1_missiles_250` | Arsenal | Carry 250 Missiles. | 25 |
| Prime | `mp1_power_bombs_8` | Demolition Crew | Carry 8 Power Bombs. | 25 |
| Prime | `mp1_all_upgrades` | Hunter Restored | Have every beam, visor, suit and Morph Ball upgrade. | 50 |
| Prime 2 | `mp2_charge_beam` | Recharged | Get the Charge Beam back from the Ing. | 5 |
| Prime 2 | `mp2_bombs` | Back to Basics | Get the Morph Ball Bombs back from the Ing. | 5 |
| Prime 2 | `mp2_missile_launcher` | Reloaded | Get the Missile Launcher back from the Ing. | 5 |
| Prime 2 | `mp2_space_jump` | Off the Ground | Get the Space Jump Boots back from the Ing. | 10 |
| Prime 2 | `mp2_boost_ball` | Burst of Speed | Get the Boost Ball back from the Ing. | 10 |
| Prime 2 | `mp2_spider_ball` | Magnetic Personality | Get the Spider Ball back from the Ing. | 10 |
| Prime 2 | `mp2_dark_beam` | Shadow Play | Find the Dark Beam. | 10 |
| Prime 2 | `mp2_light_beam` | Bright Idea | Find the Light Beam. | 10 |
| Prime 2 | `mp2_annihilator_beam` | Grey Area | Find the Annihilator Beam. | 25 |
| Prime 2 | `mp2_dark_visor` | Other Side | Find the Dark Visor. | 10 |
| Prime 2 | `mp2_echo_visor` | Sound Thinking | Find the Echo Visor. | 10 |
| Prime 2 | `mp2_dark_suit` | Dressed for the Dark | Find the Dark Suit. | 10 |
| Prime 2 | `mp2_light_suit` | Clothed in Light | Find the Light Suit. | 25 |
| Prime 2 | `mp2_gravity_boost` | Lift Off the Bottom | Find the Gravity Boost. | 10 |
| Prime 2 | `mp2_grapple` | Tethered | Find the Grapple Beam. | 10 |
| Prime 2 | `mp2_seeker` | Five at Once | Find the Seeker Launcher. | 10 |
| Prime 2 | `mp2_screw_attack` | Spin Cycle | Find the Screw Attack. | 25 |
| Prime 2 | `mp2_super_missile` | Heavy Payload | Find the Super Missile. | 10 |
| Prime 2 | `mp2_darkburst` | Singularity | Find the Darkburst. | 10 |
| Prime 2 | `mp2_sunburst` | Solar Flare | Find the Sunburst. | 10 |
| Prime 2 | `mp2_sonic_boom` | Grey Thunder | Find the Sonic Boom. | 10 |
| Prime 2 | `mp2_power_bomb` | Clearing the Air | Find a Power Bomb. | 10 |
| Prime 2 | `mp2_translators` | Polyglot | Have all four Translator upgrades. | 25 |
| Prime 2 | `mp2_agon_keys` | Dunes Unlocked | Find the three Dark Agon Temple Keys. | 10 |
| Prime 2 | `mp2_torvus_keys` | Bog Unlocked | Find the three Dark Torvus Temple Keys. | 10 |
| Prime 2 | `mp2_hive_keys` | Hive Unlocked | Find the three Ing Hive Temple Keys. | 10 |
| Prime 2 | `mp2_sky_key_1` | Skyward | Find a Sky Temple Key. | 10 |
| Prime 2 | `mp2_sky_keys_9` | Gate to the Sky | Find all nine Sky Temple Keys. | 50 |
| Prime 2 | `mp2_energy_tank_1` | Reserve Power | Find an Energy Tank. | 5 |
| Prime 2 | `mp2_energy_tank_7` | Hard to Kill | Carry seven Energy Tanks. | 10 |
| Prime 2 | `mp2_energy_tank_14` | Unbreakable | Carry all fourteen Energy Tanks. | 25 |
| Prime 2 | `mp2_missiles_100` | Ammunition Depot | Carry 100 Missiles. | 10 |
| Prime 2 | `mp2_missiles_250` | Missile Hoard | Carry 250 Missiles. | 25 |
| Prime 2 | `mp2_all_upgrades` | Light and Dark | Have every beam, visor, suit and Morph Ball upgrade. | 50 |
| Prime 3 | `mp3_missile_launcher` | Locked and Loaded | Find the Missile Launcher. | 5 |
| Prime 3 | `mp3_grapple_lasso` | Pull Your Weight | Find the Grapple Lasso. | 10 |
| Prime 3 | `mp3_grapple_swing` | Swing Shift | Find the Grapple Swing. | 10 |
| Prime 3 | `mp3_grapple_voltage` | Live Wire | Find the Grapple Voltage. | 25 |
| Prime 3 | `mp3_plasma_beam` | Welder | Find the Plasma Beam. | 10 |
| Prime 3 | `mp3_nova_beam` | Phazon Piercer | Find the Nova Beam. | 25 |
| Prime 3 | `mp3_ice_missile` | Cold Storage | Find the Ice Missile. | 10 |
| Prime 3 | `mp3_seeker_missile` | Target Rich | Find the Seeker Missile. | 10 |
| Prime 3 | `mp3_command_visor` | At Your Command | Find the Command Visor. | 10 |
| Prime 3 | `mp3_xray_visor` | Bare Bones | Find the X-Ray Visor. | 25 |
| Prime 3 | `mp3_screw_attack` | Somersault | Find the Screw Attack. | 25 |
| Prime 3 | `mp3_boost_ball` | Ramp Up | Find the Boost Ball. | 10 |
| Prime 3 | `mp3_spider_ball` | Stick Around | Find the Spider Ball. | 10 |
| Prime 3 | `mp3_hyper_ball` | Overcharged Sphere | Find the Hyper Ball. | 25 |
| Prime 3 | `mp3_hyper_missile` | Overcharged Payload | Find the Hyper Missile. | 25 |
| Prime 3 | `mp3_hyper_grapple` | Overcharged Grip | Find the Hyper Grapple. | 25 |
| Prime 3 | `mp3_ship_missile` | Air Support | Find the Ship Missile upgrade. | 10 |
| Prime 3 | `mp3_ship_grapple` | Heavy Lifting | Find the Ship Grapple. | 10 |
| Prime 3 | `mp3_energy_cell_1` | Spark of Power | Find an Energy Cell. | 10 |
| Prime 3 | `mp3_energy_cell_9` | Full Charge | Find all nine Energy Cells. | 25 |
| Prime 3 | `mp3_energy_tank_1` | Extra Margin | Find an Energy Tank. | 5 |
| Prime 3 | `mp3_energy_tank_7` | Steady Hands | Carry seven Energy Tanks. | 10 |
| Prime 3 | `mp3_energy_tank_14` | Iron Constitution | Carry fourteen Energy Tanks. | 25 |
| Prime 3 | `mp3_missiles_100` | Ammo Belt | Carry 100 Missiles. | 10 |
| Prime 3 | `mp3_items_50` | Halfway There | Reach 50% items. | 10 |
| Prime 3 | `mp3_items_100` | Completionist | Reach 100% items. | 50 |
| Prime 3 | `mp3_hypermode_1` | Corruption Within | Enter Hypermode. | 5 |
| Prime 3 | `mp3_hypermode_100` | Living Dangerously | Enter Hypermode 100 times. | 25 |
| Prime 3 | `mp3_enemies_100` | Exterminator | Defeat 100 enemies. | 10 |
| Prime 3 | `mp3_enemies_1000` | Pest Control | Defeat 1,000 enemies. | 25 |
| Prime 3 | `mp3_shots_10000` | Trigger Happy | Fire 10,000 shots. | 10 |
| Prime 3 | `mp3_saves_25` | Backed Up | Save your game 25 times. | 5 |
| Prime 3 | `mp3_all_upgrades` | Fully Corrupted | Have every beam, missile, visor, grapple and Morph Ball upgrade. | 50 |
<!-- end achievements table -->
