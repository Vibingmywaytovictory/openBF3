#include "bot_weapon_relations.h"

#include "bf3/host/gunplay.h"
#include "bf3/host/kits.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/sim/weapons/locking.h"
#include "bot_weapon_templates.h"
#include "vehicles/vehicle_hits.h"

#include <algorithm>
#include <string_view>

namespace bf3::host {

namespace {

namespace sw = sim::weapons;
using core::gameplay::ProjectileKind;

struct ClassRow {
	StrengthClass type;
	const char *name;
	StrengthRelation relation;
};

// STAND-IN: a class's row per strength type in rifles against infantry, calculated from how vanilla BF2's Weapons.ai
// templates relate the counterpart weapons. Settle: BF3 multiplayer AI strengths, which the install does not ship.
// SOURCE: OpenBF2 Code/BF2/AI/AIInterface/Module/BFConsole.cpp @c47317b (weaponTemplate.setStrength takes an int).
// INFERRED: the console converts a template's "0.5" to 0. Settle: BF2's console argument conversion.
constexpr std::array<ClassRow, kStrengthClassCount> kClassRows{ {
		{ StrengthClass::None, "none", { 0, 0, 0, 0, 0, 0 } },
		{ StrengthClass::Rifle, "rifle", { 1.0f, 0.2f, 0, 0, 0, 0 } },
		{ StrengthClass::Smg, "smg", { 0.8f, 0, 0, 0, 0, 0 } },
		{ StrengthClass::Lmg, "lmg", { 1.4f, 0.2f, 0, 0, 0.2f, 0 } },
		{ StrengthClass::Sniper, "sniper", { 1.2f, 0, 0, 0, 0, 0 } },
		{ StrengthClass::Shotgun, "shotgun", { 1.2f, 0, 0, 0, 0, 0 } },
		{ StrengthClass::Pistol, "pistol", { 0.4f, 0, 0, 0, 0, 0 } },
		{ StrengthClass::Knife, "knife", { 0.6f, 0, 0, 0, 0, 0 } },
		{ StrengthClass::AtLauncher, "at-launcher", { 0, 1.6f, 0.8f, 0, 0.4f, 0.2f } },
		// INFERRED: a shoulder AA launcher relates as BF2's stationary Stinger and Igla, as no BF2 kit carries one.
		// Settle: a BF2 soldier AA template.
		{ StrengthClass::AaLauncher, "aa-launcher", { 0, 0, 0, 0, 4.0f, 3.0f } },
		{ StrengthClass::GrenadeLauncher, "grenade-launcher", { 0.4f, 0.8f, 0.2f, 0, 0.2f, 0 } },
		{ StrengthClass::HandGrenade, "hand-grenade", { 0.4f, 0.2f, 0.2f, 0, 0.2f, 0.2f } },
		{ StrengthClass::Explosive, "explosive", { 0, 3.0f, 3.0f, 1.0f, 1.0f, 1.0f } },
		{ StrengthClass::Medkit, "medkit", { 1.0f, 0, 0, 0, 0, 0 } },
		{ StrengthClass::AmmoKit, "ammo-kit", { 1.0f, 0, 0, 0, 0, 0 } },
		{ StrengthClass::Defibrillator, "defibrillator", { 1.0f, 0, 0, 0, 0, 0 } },
		{ StrengthClass::RepairTool, "repair-tool", { 0, 1.0f, 1.0f, 0.2f, 0.6f, 0.6f } },
		// INFERRED: a main gun's infantry row is the one vanilla MBT template that spells the type Infantry; the other
		// two spell it Infantery. Settle: BF2's reading of the misspelled type name.
		{ StrengthClass::TankCannon, "tank-cannon", { 0.4f, 1.4f, 0.4f, 0, 0.2f, 0 } },
		{ StrengthClass::Autocannon, "autocannon", { 2.0f, 0.8f, 0.2f, 0, 0.6f, 0.2f } },
		{ StrengthClass::HeavyMachineGun, "heavy-machine-gun", { 2.6f, 1.2f, 0, 0, 0.8f, 0.2f } },
		{ StrengthClass::CoaxialMachineGun, "coaxial-machine-gun", { 2.4f, 0.4f, 0, 0, 0.8f, 0 } },
		{ StrengthClass::AaCannon, "aa-cannon", { 1.6f, 1.0f, 0.4f, 0, 2.0f, 1.0f } },
		{ StrengthClass::VehicleMissile, "vehicle-missile", { 0, 1.2f, 0.6f, 0, 0, 0 } },
		{ StrengthClass::AaMissile, "aa-missile", { 0, 0, 0, 0, 3.0f, 2.0f } },
} };

constexpr std::string_view kKnifeClass = "wcKnife";
constexpr std::string_view kHandGrenadeClass = "wcHgr";
constexpr std::string_view kGrenadeLauncherClass = "wcUgl";
constexpr std::string_view kShotgunClass = "wc12gauge";
constexpr std::string_view kLauncherClass = "wcAt";
constexpr std::string_view kAaHullIcon = "UIHudIcon_TankAA";

// INFERRED: a launcher that only locks is an AA launcher when no hull of the level answers its lock types, a painted
// hull answering a laser lock (notes R2-G5 B signatures). Settle: a BF3 field that names a launcher's target class.
bool locks_air_only(const core::gameplay::LockingWeapon &p_locking, std::span<const LevelVehicleKind> p_kinds) {
	if (!p_locking.present || !p_locking.fire_only_when_locked) {
		return false;
	}
	bool locks = false;
	for (const core::gameplay::LockType type : p_locking.primary.zoom_locks) {
		if (type == core::gameplay::LockType::Never || type == core::gameplay::LockType::Count) {
			continue;
		}
		locks = true;
		for (const LevelVehicleKind &k : p_kinds) {
			sw::LockCandidate painted = k.lock;
			painted.painted = true;
			if (sw::lock_signature(painted, type) > 0.0f) {
				return false;
			}
		}
	}
	return locks;
}

struct KitSlots {
	std::array<bool, kKitCount> primary{};
	bool sidearm = false;
};

void add_slot(KitSlots &r_slots, uint8_t p_kit, size_t p_slot) {
	if (p_slot == size_t(core::gameplay::WeaponSlot::Primary) && p_kit < kKitCount) {
		r_slots.primary[p_kit] = true;
	}
	r_slots.sidearm = r_slots.sidearm || p_slot == size_t(core::gameplay::WeaponSlot::Sidearm);
}

// WHY: the loadout catalog lists every weapon a kit may pick; the default loadouts stand in when it is not loaded.
KitSlots kit_slots(const GunplayLevel &p_gunplay, uint16_t p_def) {
	KitSlots out;
	for (const auto &team : p_gunplay.loadouts.kits) {
		for (size_t k = 0; k < team.size(); ++k) {
			for (size_t s = 0; s < team[k].slots.size(); ++s) {
				for (const LoadoutItem &item : team[k].slots[s]) {
					if (item.def == p_def) {
						add_slot(out, uint8_t(k), s);
					}
				}
			}
		}
	}
	if (!p_gunplay.loadouts.empty()) {
		return out;
	}
	for (const auto &team : p_gunplay.kits.loadouts) {
		for (const KitLoadout &kit : team) {
			for (size_t s = 0; s < kit.defs.size(); ++s) {
				if (kit.defs[s] == p_def) {
					add_slot(out, kit.kit, s);
				}
			}
		}
	}
	return out;
}

// INFERRED: a kit's own primaries are BF2's counterparts of that kit (assault and engineer rifles, support LMGs, recon
// sniper rifles), a primary every kit may pick is BF2's SMG, a sidearm its pistol. Settle: BF3 multiplayer AI classes.
StrengthClass bullet_class(const KitSlots &p_slots) {
	const size_t kits = size_t(std::count(p_slots.primary.begin(), p_slots.primary.end(), true));
	if (kits > 1) {
		return StrengthClass::Smg;
	}
	if (kits == 1) {
		if (p_slots.primary[uint8_t(KitRole::Support)]) {
			return StrengthClass::Lmg;
		}
		return p_slots.primary[uint8_t(KitRole::Recon)] ? StrengthClass::Sniper : StrengthClass::Rifle;
	}
	return p_slots.sidearm ? StrengthClass::Pistol : StrengthClass::None;
}

bool damages(const sw::ProjectileSimDef &p_projectile) {
	return sw::fires_round(p_projectile) &&
			(p_projectile.start_damage > 0.0f || p_projectile.direct_damage > 0.0f ||
					(p_projectile.explosion.present && p_projectile.explosion.blast_damage > 0.0f));
}

}

const char *strength_class_name(StrengthClass p_class) {
	return size_t(p_class) < kClassRows.size() ? kClassRows[size_t(p_class)].name : "?";
}

const StrengthRelation &strength_relation(StrengthClass p_class) {
	return kClassRows[size_t(p_class) < kClassRows.size() ? size_t(p_class) : 0].relation;
}

StrengthClass soldier_strength_class(const GunplayLevel &p_gunplay, uint16_t p_def, const sw::WeaponSimDef &p_weapon,
		std::span<const LevelVehicleKind> p_kinds) {
	switch (weapon_type_of(p_gunplay, p_gunplay.kits.defib_def, p_def)) {
		case ai::WeaponType::Resurrect:
			return StrengthClass::Defibrillator;
		case ai::WeaponType::Heal:
			return p_weapon.weapon_class == kRepairToolClass ? StrengthClass::RepairTool : StrengthClass::Medkit;
		case ai::WeaponType::Ammo:
			return StrengthClass::AmmoKit;
		case ai::WeaponType::C4:
			return StrengthClass::Explosive;
		default:
			break;
	}
	// STAND-IN: mines, beacons, designators, sensors and the mortar have no BF2 kit template and rate 0.
	// Settle: BF3 multiplayer AI strengths for them.
	if (gadget_def(p_gunplay, p_def) != nullptr || p_weapon.projectile.kind == ProjectileKind::None ||
			p_weapon.projectile.kind == ProjectileKind::Other) {
		return StrengthClass::None;
	}
	if (p_weapon.weapon_class == kKnifeClass) {
		return StrengthClass::Knife;
	}
	if (p_weapon.weapon_class == kHandGrenadeClass) {
		return StrengthClass::HandGrenade;
	}
	if (p_weapon.weapon_class == kGrenadeLauncherClass) {
		return StrengthClass::GrenadeLauncher;
	}
	if (p_weapon.weapon_class == kShotgunClass) {
		return StrengthClass::Shotgun;
	}
	if (p_weapon.weapon_class == kLauncherClass || p_weapon.projectile.kind == ProjectileKind::Missile) {
		const bool air = p_def < p_gunplay.defs.size() && locks_air_only(p_gunplay.defs[p_def].locking, p_kinds);
		return air ? StrengthClass::AaLauncher : StrengthClass::AtLauncher;
	}
	// STAND-IN: a bullet weapon in a gadget slot (the crossbow) has no BF2 counterpart and rates 0. Settle: as above.
	return bullet_class(kit_slots(p_gunplay, p_def));
}

StrengthClass seat_strength_class(const LevelVehicleKind &p_kind, const core::gameplay::WeaponDef &p_def,
		const sw::WeaponSimDef &p_weapon, std::span<const LevelVehicleKind> p_kinds) {
	const sw::ProjectileSimDef &p = p_weapon.projectile;
	if (!damages(p)) {
		return StrengthClass::None;
	}
	if (p.kind == ProjectileKind::Missile) {
		return locks_air_only(p_def.locking, p_kinds) ? StrengthClass::AaMissile : StrengthClass::VehicleMissile;
	}
	// INFERRED: a gun on a hull with the AA tank's MinimapIcon is BF2's AA vehicle gun; elsewhere an exploding round
	// one per magazine is a main gun, more an autocannon, a bullet a heavy MG. Settle: BF3 AI vehicle classes.
	if (p_kind.minimap_icon == kAaHullIcon) {
		return StrengthClass::AaCannon;
	}
	if (p.explosion.present) {
		return p_weapon.magazine_capacity <= 1 ? StrengthClass::TankCannon : StrengthClass::Autocannon;
	}
	return StrengthClass::HeavyMachineGun;
}

// STAND-IN: a main gun's entry whose second stance the armament leaves out (its unlocked alternatives, notes R3-G2 D2)
// rates as BF2's MBT driver, main gun and coaxial MG. Settle: a vehicle loadout with the unlock test (gameplay_read.h).
StrengthClass unlocked_stance_class(
		const LevelVehicleKind &p_kind, size_t p_seat, std::span<const StrengthClass> p_weapon_classes) {
	if (p_kind.armament == nullptr || p_seat >= p_kind.seat_defs.size() || p_kind.seat_defs[p_seat].stance_count < 2) {
		return StrengthClass::None;
	}
	bool main_gun = false;
	for (size_t w = 0; w < p_kind.armament->weapons.size(); ++w) {
		const sim::vehicles::ArmamentWeapon &weapon = p_kind.armament->weapons[w];
		if (size_t(weapon.seat) != p_seat) {
			continue;
		}
		for (int s = 1; s < p_kind.seat_defs[p_seat].stance_count; ++s) {
			if (sim::vehicles::weapon_in_stance(weapon, uint8_t(s))) {
				return StrengthClass::None;
			}
		}
		main_gun = main_gun || (w < p_weapon_classes.size() && p_weapon_classes[w] == StrengthClass::TankCannon);
	}
	return main_gun ? StrengthClass::CoaxialMachineGun : StrengthClass::None;
}

}
