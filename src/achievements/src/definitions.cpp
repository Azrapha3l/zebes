// Zebes's own achievement set (original names and descriptions, not taken from any other set).
//
// Item numbers are each game's CPlayerState item enum:
// - Prime 1 and Prime 2: the item ids of randovania's logic databases
//   (randovania/games/prime{1,2}/logic_database/header.json, "item_id"), which its trackers read
//   from game memory; Prime 2's starting inventory checked against a Zebes report.
// - Prime 3: the name table in the Trilogy rs5mp3_p.dol (PowerBeam .. Stat_TinCanCurrentScore,
//   70 names), which matches the 70 records in memory and two Zebes reports.
// Achievements for items a game gives at the start (or takes away early) have from_save = false:
// they unlock only when the item is picked up live, never from the starting inventory.

#include "mpt/achievements/achievements.hpp"

namespace mpt::ach {
namespace {

namespace p1 {
enum : std::int16_t {
  PowerBeam = 0, IceBeam = 1, WaveBeam = 2, PlasmaBeam = 3, Missile = 4, ScanVisor = 5, Bomb = 6,
  PowerBomb = 7, Flamethrower = 8, ThermalVisor = 9, ChargeBeam = 10, SuperMissile = 11, Grapple = 12,
  XRayVisor = 13, IceSpreader = 14, SpaceJump = 15, MorphBall = 16, CombatVisor = 17, BoostBall = 18,
  SpiderBall = 19, GravitySuit = 21, VariaSuit = 22, PhazonSuit = 23, EnergyTank = 24, Wavebuster = 28,
  ArtifactFirst = 29 // 12 artifacts: 29 .. 40
};
}
namespace p2 {
enum : std::int16_t {
  PowerBeam = 0, DarkBeam = 1, LightBeam = 2, AnnihilatorBeam = 3, SuperMissile = 4, Darkburst = 5,
  Sunburst = 6, SonicBoom = 7, CombatVisor = 8, ScanVisor = 9, DarkVisor = 10, EchoVisor = 11,
  VariaSuit = 12, DarkSuit = 13, LightSuit = 14, MorphBall = 15, BoostBall = 16, SpiderBall = 17,
  Bomb = 18, ChargeBeam = 22, Grapple = 23, SpaceJump = 24, GravityBoost = 25, SeekerLauncher = 26,
  ScrewAttack = 27, SkyKey1 = 29, SkyKey2 = 30, SkyKey3 = 31, AgonKey1 = 32, TorvusKey1 = 35,
  HiveKey1 = 38, EnergyTank = 42, PowerBomb = 43, Missile = 44, VioletTranslator = 97,
  AmberTranslator = 98, EmeraldTranslator = 99, CobaltTranslator = 100, SkyKey4 = 101, SkyKey9 = 106
};
}
namespace p3 {
enum : std::int16_t {
  PowerBeam = 0, PlasmaBeam = 1, NovaBeam = 2, ChargeUpgrade = 3, Missile = 4, IceMissile = 5,
  SeekerMissile = 6, GrapplePull = 7, GrappleSwing = 8, GrappleVoltage = 9, Bomb = 10, CombatVisor = 11,
  ScanVisor = 12, CommandVisor = 13, XRayVisor = 14, DoubleJump = 15, ScrewAttack = 16, EnergyTank = 20,
  ItemPercentage = 21, Fuse1 = 23, MorphBall = 32, BoostBall = 33, SpiderBall = 34, HyperModeTank = 35,
  HyperModeBeam = 36, HyperModeMissile = 37, HyperModeBall = 38, HyperModeGrapple = 39, ShipGrapple = 44,
  ShipMissile = 45, Fuse1Used = 53, EnemiesKilled = 62, ShotsFired = 63, DamageReceived = 64,
  DataSaves = 65, HypermodeUses = 66
};
}

using enum Icon;
using enum Rule;

Achievement have(const char* id, Game g, const char* name, const char* desc, std::uint8_t pts, Icon icon,
                 std::uint32_t color, std::int16_t item, bool from_save = true) {
  return Achievement{id, g, name, desc, pts, icon, color, Have, item, 0, 1, from_save, {}};
}
Achievement cap(const char* id, Game g, const char* name, const char* desc, std::uint8_t pts, Icon icon,
                std::uint32_t color, std::int16_t item, std::uint32_t target, bool from_save = true) {
  return Achievement{id, g, name, desc, pts, icon, color, Capacity, item, 0, target, from_save, {}};
}
Achievement amount(const char* id, Game g, const char* name, const char* desc, std::uint8_t pts, Icon icon,
                   std::uint32_t color, std::int16_t item, std::uint32_t target) {
  return Achievement{id, g, name, desc, pts, icon, color, Amount, item, 0, target, true, {}};
}
Achievement count(const char* id, Game g, const char* name, const char* desc, std::uint8_t pts, Icon icon,
                  std::uint32_t color, std::vector<std::int16_t> items, std::uint32_t target) {
  return Achievement{id, g, name, desc, pts, icon, color, CountHave, 0, 0, target, true, std::move(items)};
}
std::vector<std::int16_t> range(std::int16_t first, std::int16_t n) {
  std::vector<std::int16_t> v;
  for (std::int16_t i = 0; i < n; ++i) {
    v.push_back(static_cast<std::int16_t>(first + i));
  }
  return v;
}
std::vector<std::int16_t> join(std::vector<std::int16_t> a, const std::vector<std::int16_t>& b) {
  a.insert(a.end(), b.begin(), b.end());
  return a;
}

std::vector<Achievement> build() {
  std::vector<Achievement> v;
  constexpr Game M1 = Game::Mp1, M2 = Game::Mp2, M3 = Game::Mp3;

  // ---- Metroid Prime ----
  v.push_back(have("mp1_missile_launcher", M1, "Rearmed", "Recover the Missile Launcher on Tallon IV.", 5, Missile, 0xE05A3C, p1::Missile, false));
  v.push_back(have("mp1_morph_ball", M1, "Tuck and Roll", "Recover the Morph Ball.", 5, Ball, 0xF2B233, p1::MorphBall, false));
  v.push_back(have("mp1_bombs", M1, "Small Charges", "Recover the Morph Ball Bombs.", 5, Bomb, 0xF28A33, p1::Bomb, false));
  v.push_back(have("mp1_charge_beam", M1, "Hold the Trigger", "Recover the Charge Beam.", 5, Beam, 0xF2E6A0, p1::ChargeBeam, false));
  v.push_back(have("mp1_space_jump", M1, "Second Step", "Recover the Space Jump Boots.", 10, Jump, 0x7FD3F0, p1::SpaceJump, false));
  v.push_back(have("mp1_varia_suit", M1, "Heat Shield", "Recover the Varia Suit.", 10, Suit, 0xF29233, p1::VariaSuit, false));
  v.push_back(have("mp1_boost_ball", M1, "Rolling Thunder", "Recover the Boost Ball.", 10, Ball, 0xF2D033, p1::BoostBall, false));
  v.push_back(have("mp1_spider_ball", M1, "Rail Rider", "Recover the Spider Ball.", 10, Ball, 0xB06AE0, p1::SpiderBall, false));
  v.push_back(have("mp1_grapple", M1, "Hooked", "Recover the Grapple Beam.", 10, Grapple, 0x6FE08A, p1::Grapple, false));
  v.push_back(have("mp1_wave_beam", M1, "Charged Atmosphere", "Find the Wave Beam.", 10, Beam, 0xB46AF2, p1::WaveBeam));
  v.push_back(have("mp1_ice_beam", M1, "Cold Snap", "Find the Ice Beam.", 10, Beam, 0x9AE6FF, p1::IceBeam));
  v.push_back(have("mp1_plasma_beam", M1, "Molten Core", "Find the Plasma Beam.", 25, Beam, 0xFF5A2A, p1::PlasmaBeam));
  v.push_back(have("mp1_thermal_visor", M1, "Heat Signature", "Find the Thermal Visor.", 10, Visor, 0xFF7A2A, p1::ThermalVisor));
  v.push_back(have("mp1_xray_visor", M1, "Seeing Through It", "Find the X-Ray Visor.", 25, Visor, 0xDDE8F2, p1::XRayVisor));
  v.push_back(have("mp1_gravity_suit", M1, "Deep End", "Find the Gravity Suit.", 25, Suit, 0x8A6AF2, p1::GravitySuit));
  v.push_back(have("mp1_phazon_suit", M1, "Glowing Red", "Find the Phazon Suit.", 25, Suit, 0xE0303A, p1::PhazonSuit));
  v.push_back(have("mp1_power_bomb", M1, "Clean Sweep", "Find the Power Bomb.", 10, Bomb, 0xF2E033, p1::PowerBomb));
  v.push_back(have("mp1_super_missile", M1, "Heavy Ordnance", "Find the Super Missile.", 10, Missile, 0xF2A033, p1::SuperMissile));
  v.push_back(have("mp1_wavebuster", M1, "Chain Lightning", "Find the Wavebuster.", 10, Beam, 0xC88AF2, p1::Wavebuster));
  v.push_back(have("mp1_ice_spreader", M1, "Frost Bloom", "Find the Ice Spreader.", 10, Missile, 0xB8F0FF, p1::IceSpreader));
  v.push_back(have("mp1_flamethrower", M1, "Open Flame", "Find the Flamethrower.", 10, Beam, 0xFF8A3A, p1::Flamethrower));
  v.push_back(count("mp1_all_beams", M1, "Four Colours", "Have all four beams.", 25, Beam, 0x5AD8F5, range(p1::PowerBeam, 4), 4));
  v.push_back(count("mp1_all_combos", M1, "Combination Lock", "Have all four Charge Combos.", 25, Missile, 0xF25AB0,
                    {p1::SuperMissile, p1::Wavebuster, p1::IceSpreader, p1::Flamethrower}, 4));
  v.push_back(count("mp1_artifact_1", M1, "Chozo Legacy", "Find a Chozo Artifact.", 10, Relic, 0xE6C27A, range(p1::ArtifactFirst, 12), 1));
  v.push_back(count("mp1_artifact_6", M1, "Half the Prophecy", "Find six Chozo Artifacts.", 25, Relic, 0xD0A050, range(p1::ArtifactFirst, 12), 6));
  v.push_back(count("mp1_artifact_12", M1, "The Seal Is Broken", "Find all twelve Chozo Artifacts.", 50, Relic, 0xFFD24A, range(p1::ArtifactFirst, 12), 12));
  v.push_back(cap("mp1_energy_tank_1", M1, "Spare Tank", "Find an Energy Tank.", 5, Tank, 0xF2A0C0, p1::EnergyTank, 1, false));
  v.push_back(cap("mp1_energy_tank_7", M1, "Seven Lives", "Carry seven Energy Tanks.", 10, Tank, 0xF27AA8, p1::EnergyTank, 7));
  v.push_back(cap("mp1_energy_tank_14", M1, "Topped Off", "Carry all fourteen Energy Tanks.", 25, Tank, 0xF2508A, p1::EnergyTank, 14));
  v.push_back(cap("mp1_missiles_50", M1, "Stockpile", "Carry 50 Missiles.", 10, Missile, 0xE07A5A, p1::Missile, 50));
  v.push_back(cap("mp1_missiles_250", M1, "Arsenal", "Carry 250 Missiles.", 25, Missile, 0xC0402A, p1::Missile, 250));
  v.push_back(cap("mp1_power_bombs_8", M1, "Demolition Crew", "Carry 8 Power Bombs.", 25, Bomb, 0xE0C020, p1::PowerBomb, 8));
  v.push_back(count("mp1_all_upgrades", M1, "Hunter Restored", "Have every beam, visor, suit and Morph Ball upgrade.", 50, Star, 0xFFE08A,
                    {p1::PowerBeam, p1::IceBeam, p1::WaveBeam, p1::PlasmaBeam, p1::Missile, p1::ScanVisor, p1::Bomb,
                     p1::PowerBomb, p1::Flamethrower, p1::ThermalVisor, p1::ChargeBeam, p1::SuperMissile, p1::Grapple,
                     p1::XRayVisor, p1::IceSpreader, p1::SpaceJump, p1::MorphBall, p1::CombatVisor, p1::BoostBall,
                     p1::SpiderBall, p1::GravitySuit, p1::VariaSuit, p1::PhazonSuit, p1::Wavebuster}, 24));

  // ---- Metroid Prime 2: Echoes ----
  v.push_back(have("mp2_charge_beam", M2, "Recharged", "Get the Charge Beam back from the Ing.", 5, Beam, 0xF2E6A0, p2::ChargeBeam, false));
  v.push_back(have("mp2_bombs", M2, "Back to Basics", "Get the Morph Ball Bombs back from the Ing.", 5, Bomb, 0xF28A33, p2::Bomb, false));
  v.push_back(have("mp2_missile_launcher", M2, "Reloaded", "Get the Missile Launcher back from the Ing.", 5, Missile, 0xE05A3C, p2::Missile, false));
  v.push_back(have("mp2_space_jump", M2, "Off the Ground", "Get the Space Jump Boots back from the Ing.", 10, Jump, 0x7FD3F0, p2::SpaceJump, false));
  v.push_back(have("mp2_boost_ball", M2, "Burst of Speed", "Get the Boost Ball back from the Ing.", 10, Ball, 0xF2D033, p2::BoostBall, false));
  v.push_back(have("mp2_spider_ball", M2, "Magnetic Personality", "Get the Spider Ball back from the Ing.", 10, Ball, 0xB06AE0, p2::SpiderBall, false));
  v.push_back(have("mp2_dark_beam", M2, "Shadow Play", "Find the Dark Beam.", 10, Beam, 0x6A4AB0, p2::DarkBeam));
  v.push_back(have("mp2_light_beam", M2, "Bright Idea", "Find the Light Beam.", 10, Beam, 0xF2F2D0, p2::LightBeam));
  v.push_back(have("mp2_annihilator_beam", M2, "Grey Area", "Find the Annihilator Beam.", 25, Beam, 0xA8A8B8, p2::AnnihilatorBeam));
  v.push_back(have("mp2_dark_visor", M2, "Other Side", "Find the Dark Visor.", 10, Visor, 0x8A5AD0, p2::DarkVisor));
  v.push_back(have("mp2_echo_visor", M2, "Sound Thinking", "Find the Echo Visor.", 10, Visor, 0x5AD0D0, p2::EchoVisor));
  v.push_back(have("mp2_dark_suit", M2, "Dressed for the Dark", "Find the Dark Suit.", 10, Suit, 0x5A4A8A, p2::DarkSuit));
  v.push_back(have("mp2_light_suit", M2, "Clothed in Light", "Find the Light Suit.", 25, Suit, 0xF2F2FF, p2::LightSuit));
  v.push_back(have("mp2_gravity_boost", M2, "Lift Off the Bottom", "Find the Gravity Boost.", 10, Jump, 0x5A8AF2, p2::GravityBoost));
  v.push_back(have("mp2_grapple", M2, "Tethered", "Find the Grapple Beam.", 10, Grapple, 0x6FE08A, p2::Grapple));
  v.push_back(have("mp2_seeker", M2, "Five at Once", "Find the Seeker Launcher.", 10, Missile, 0xD05AE0, p2::SeekerLauncher));
  v.push_back(have("mp2_screw_attack", M2, "Spin Cycle", "Find the Screw Attack.", 25, Jump, 0x5AF2C8, p2::ScrewAttack));
  v.push_back(have("mp2_super_missile", M2, "Heavy Payload", "Find the Super Missile.", 10, Missile, 0xF2A033, p2::SuperMissile));
  v.push_back(have("mp2_darkburst", M2, "Singularity", "Find the Darkburst.", 10, Missile, 0x4A2A8A, p2::Darkburst));
  v.push_back(have("mp2_sunburst", M2, "Solar Flare", "Find the Sunburst.", 10, Missile, 0xF2D05A, p2::Sunburst));
  v.push_back(have("mp2_sonic_boom", M2, "Grey Thunder", "Find the Sonic Boom.", 10, Missile, 0xB8B8C8, p2::SonicBoom));
  v.push_back(have("mp2_power_bomb", M2, "Clearing the Air", "Find a Power Bomb.", 10, Bomb, 0xF2E033, p2::PowerBomb));
  v.push_back(count("mp2_translators", M2, "Polyglot", "Have all four Translator upgrades.", 25, Visor, 0x5AF28A,
                    range(p2::VioletTranslator, 4), 4));
  v.push_back(count("mp2_agon_keys", M2, "Dunes Unlocked", "Find the three Dark Agon Temple Keys.", 10, Key, 0xD0A050, range(p2::AgonKey1, 3), 3));
  v.push_back(count("mp2_torvus_keys", M2, "Bog Unlocked", "Find the three Dark Torvus Temple Keys.", 10, Key, 0x5AA05A, range(p2::TorvusKey1, 3), 3));
  v.push_back(count("mp2_hive_keys", M2, "Hive Unlocked", "Find the three Ing Hive Temple Keys.", 10, Key, 0xA05AA0, range(p2::HiveKey1, 3), 3));
  v.push_back(count("mp2_sky_key_1", M2, "Skyward", "Find a Sky Temple Key.", 10, Key, 0x9AE6FF,
                    join(range(p2::SkyKey1, 3), range(p2::SkyKey4, 6)), 1));
  v.push_back(count("mp2_sky_keys_9", M2, "Gate to the Sky", "Find all nine Sky Temple Keys.", 50, Key, 0x5AC8FF,
                    join(range(p2::SkyKey1, 3), range(p2::SkyKey4, 6)), 9));
  v.push_back(cap("mp2_energy_tank_1", M2, "Reserve Power", "Find an Energy Tank.", 5, Tank, 0xF2A0C0, p2::EnergyTank, 1));
  v.push_back(cap("mp2_energy_tank_7", M2, "Hard to Kill", "Carry seven Energy Tanks.", 10, Tank, 0xF27AA8, p2::EnergyTank, 7));
  v.push_back(cap("mp2_energy_tank_14", M2, "Unbreakable", "Carry all fourteen Energy Tanks.", 25, Tank, 0xF2508A, p2::EnergyTank, 14));
  v.push_back(cap("mp2_missiles_100", M2, "Ammunition Depot", "Carry 100 Missiles.", 10, Missile, 0xE07A5A, p2::Missile, 100));
  v.push_back(cap("mp2_missiles_250", M2, "Missile Hoard", "Carry 250 Missiles.", 25, Missile, 0xC0402A, p2::Missile, 250));
  v.push_back(count("mp2_all_upgrades", M2, "Light and Dark", "Have every beam, visor, suit and Morph Ball upgrade.", 50, Star, 0xFFE08A,
                    {p2::PowerBeam, p2::DarkBeam, p2::LightBeam, p2::AnnihilatorBeam, p2::SuperMissile, p2::Darkburst,
                     p2::Sunburst, p2::SonicBoom, p2::CombatVisor, p2::ScanVisor, p2::DarkVisor, p2::EchoVisor,
                     p2::VariaSuit, p2::DarkSuit, p2::LightSuit, p2::MorphBall, p2::BoostBall, p2::SpiderBall, p2::Bomb,
                     p2::ChargeBeam, p2::Grapple, p2::SpaceJump, p2::GravityBoost, p2::SeekerLauncher, p2::ScrewAttack,
                     p2::PowerBomb, p2::Missile}, 27));

  // ---- Metroid Prime 3: Corruption ----
  v.push_back(have("mp3_missile_launcher", M3, "Locked and Loaded", "Find the Missile Launcher.", 5, Missile, 0xE05A3C, p3::Missile, false));
  v.push_back(have("mp3_grapple_lasso", M3, "Pull Your Weight", "Find the Grapple Lasso.", 10, Grapple, 0x6FE08A, p3::GrapplePull));
  v.push_back(have("mp3_grapple_swing", M3, "Swing Shift", "Find the Grapple Swing.", 10, Grapple, 0x5AC87A, p3::GrappleSwing));
  v.push_back(have("mp3_grapple_voltage", M3, "Live Wire", "Find the Grapple Voltage.", 25, Grapple, 0xF2E05A, p3::GrappleVoltage));
  v.push_back(have("mp3_plasma_beam", M3, "Welder", "Find the Plasma Beam.", 10, Beam, 0xFF5A2A, p3::PlasmaBeam));
  v.push_back(have("mp3_nova_beam", M3, "Phazon Piercer", "Find the Nova Beam.", 25, Beam, 0x8AF25A, p3::NovaBeam));
  v.push_back(have("mp3_ice_missile", M3, "Cold Storage", "Find the Ice Missile.", 10, Missile, 0x9AE6FF, p3::IceMissile));
  v.push_back(have("mp3_seeker_missile", M3, "Target Rich", "Find the Seeker Missile.", 10, Missile, 0xD05AE0, p3::SeekerMissile));
  v.push_back(have("mp3_command_visor", M3, "At Your Command", "Find the Command Visor.", 10, Visor, 0xF2A033, p3::CommandVisor));
  v.push_back(have("mp3_xray_visor", M3, "Bare Bones", "Find the X-Ray Visor.", 25, Visor, 0xDDE8F2, p3::XRayVisor));
  v.push_back(have("mp3_screw_attack", M3, "Somersault", "Find the Screw Attack.", 25, Jump, 0x5AF2C8, p3::ScrewAttack));
  v.push_back(have("mp3_boost_ball", M3, "Ramp Up", "Find the Boost Ball.", 10, Ball, 0xF2D033, p3::BoostBall));
  v.push_back(have("mp3_spider_ball", M3, "Stick Around", "Find the Spider Ball.", 10, Ball, 0xB06AE0, p3::SpiderBall));
  v.push_back(have("mp3_hyper_ball", M3, "Overcharged Sphere", "Find the Hyper Ball.", 25, Ball, 0x3AE0A0, p3::HyperModeBall));
  v.push_back(have("mp3_hyper_missile", M3, "Overcharged Payload", "Find the Hyper Missile.", 25, Missile, 0x3AE0A0, p3::HyperModeMissile));
  v.push_back(have("mp3_hyper_grapple", M3, "Overcharged Grip", "Find the Hyper Grapple.", 25, Grapple, 0x3AE0A0, p3::HyperModeGrapple));
  v.push_back(have("mp3_ship_missile", M3, "Air Support", "Find the Ship Missile upgrade.", 10, Ship, 0xF2A033, p3::ShipMissile));
  v.push_back(have("mp3_ship_grapple", M3, "Heavy Lifting", "Find the Ship Grapple.", 10, Ship, 0x6FE08A, p3::ShipGrapple));
  Achievement cells1 = count("mp3_energy_cell_1", M3, "Spark of Power", "Find an Energy Cell.", 10, Cell, 0x5AF2F2, {}, 1);
  cells1.rule = CountEither;
  cells1.a = p3::Fuse1;
  cells1.b = p3::Fuse1Used;
  cells1.items = range(0, 9);
  v.push_back(cells1);
  Achievement cells9 = cells1;
  cells9.id = "mp3_energy_cell_9";
  cells9.name = "Full Charge";
  cells9.description = "Find all nine Energy Cells.";
  cells9.points = 25;
  cells9.color = 0x3AC8E0;
  cells9.target = 9;
  v.push_back(cells9);
  v.push_back(cap("mp3_energy_tank_1", M3, "Extra Margin", "Find an Energy Tank.", 5, Tank, 0xF2A0C0, p3::EnergyTank, 1));
  v.push_back(cap("mp3_energy_tank_7", M3, "Steady Hands", "Carry seven Energy Tanks.", 10, Tank, 0xF27AA8, p3::EnergyTank, 7));
  v.push_back(cap("mp3_energy_tank_14", M3, "Iron Constitution", "Carry fourteen Energy Tanks.", 25, Tank, 0xF2508A, p3::EnergyTank, 14));
  v.push_back(cap("mp3_missiles_100", M3, "Ammo Belt", "Carry 100 Missiles.", 10, Missile, 0xE07A5A, p3::Missile, 100));
  v.push_back(amount("mp3_items_50", M3, "Halfway There", "Reach 50% items.", 10, Stat, 0x5AD8F5, p3::ItemPercentage, 50));
  v.push_back(amount("mp3_items_100", M3, "Completionist", "Reach 100% items.", 50, Star, 0xFFE08A, p3::ItemPercentage, 100));
  v.push_back(amount("mp3_hypermode_1", M3, "Corruption Within", "Enter Hypermode.", 5, Star, 0x3AE0A0, p3::HypermodeUses, 1));
  v.push_back(amount("mp3_hypermode_100", M3, "Living Dangerously", "Enter Hypermode 100 times.", 25, Star, 0x1AA070, p3::HypermodeUses, 100));
  v.push_back(amount("mp3_enemies_100", M3, "Exterminator", "Defeat 100 enemies.", 10, Stat, 0xE05A5A, p3::EnemiesKilled, 100));
  v.push_back(amount("mp3_enemies_1000", M3, "Pest Control", "Defeat 1,000 enemies.", 25, Stat, 0xB03A3A, p3::EnemiesKilled, 1000));
  v.push_back(amount("mp3_shots_10000", M3, "Trigger Happy", "Fire 10,000 shots.", 10, Beam, 0xF2B233, p3::ShotsFired, 10000));
  v.push_back(amount("mp3_saves_25", M3, "Backed Up", "Save your game 25 times.", 5, Stat, 0x8AA0B8, p3::DataSaves, 25));
  v.push_back(count("mp3_all_upgrades", M3, "Fully Corrupted", "Have every beam, missile, visor, grapple and Morph Ball upgrade.", 50, Star, 0xFFE08A,
                    {p3::PlasmaBeam, p3::NovaBeam, p3::Missile, p3::IceMissile, p3::SeekerMissile, p3::GrapplePull,
                     p3::GrappleSwing, p3::GrappleVoltage, p3::CommandVisor, p3::XRayVisor, p3::ScrewAttack,
                     p3::BoostBall, p3::SpiderBall, p3::HyperModeBall, p3::HyperModeMissile, p3::HyperModeGrapple}, 16));
  return v;
}

} // namespace

std::span<const Achievement> all_achievements() {
  static const std::vector<Achievement> list = build();
  return list;
}

const char* game_title(Game g) noexcept {
  switch (g) {
  case Game::Mp1: return "Metroid Prime";
  case Game::Mp2: return "Metroid Prime 2: Echoes";
  case Game::Mp3: return "Metroid Prime 3: Corruption";
  }
  return "";
}

} // namespace mpt::ach
