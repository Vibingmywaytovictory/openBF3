#pragma once

#include "bf3/ai/main/ai_script.h"
#include "bf3/core/gameplay/weapon_def.h"
#include "bf3/sim/weapons/weapon_sim_def.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace bf3::host {

struct GunplayLevel;
struct LevelVehicleKind;

enum class StrengthClass : uint8_t {
	None,
	Rifle,
	Smg,
	Lmg,
	Sniper,
	Shotgun,
	Pistol,
	Knife,
	AtLauncher,
	AaLauncher,
	GrenadeLauncher,
	HandGrenade,
	Explosive,
	Medkit,
	AmmoKit,
	Defibrillator,
	RepairTool,
	TankCannon,
	Autocannon,
	HeavyMachineGun,
	CoaxialMachineGun,
	AaCannon,
	VehicleMissile,
	AaMissile,
};
inline constexpr size_t kStrengthClassCount = size_t(StrengthClass::AaMissile) + 1;

using StrengthRelation = std::array<float, ai::kCombatStrengthTypeCount>;

const char *strength_class_name(StrengthClass p_class);
const StrengthRelation &strength_relation(StrengthClass p_class);

StrengthClass soldier_strength_class(const GunplayLevel &p_gunplay, uint16_t p_def,
		const sim::weapons::WeaponSimDef &p_weapon, std::span<const LevelVehicleKind> p_kinds);
StrengthClass seat_strength_class(const LevelVehicleKind &p_kind, const core::gameplay::WeaponDef &p_def,
		const sim::weapons::WeaponSimDef &p_weapon, std::span<const LevelVehicleKind> p_kinds);
StrengthClass unlocked_stance_class(
		const LevelVehicleKind &p_kind, size_t p_seat, std::span<const StrengthClass> p_weapon_classes);
}
