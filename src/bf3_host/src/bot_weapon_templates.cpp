#include "bot_weapon_templates.h"

#include "bf3/core/cache/cache_key.h"
#include "bf3/core/util/text.h"
#include "bf3/host/gunplay.h"
#include "bf3/host/kits.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/sim/vehicles/vehicle_armament.h"
#include "bf3/sim/vehicles/vehicle_damage.h"
#include "bf3/sim/weapons/surface_materials.h"
#include "vehicles/vehicle_gunnery.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <utility>

namespace bf3::host {

namespace {

namespace sw = sim::weapons;

constexpr std::string_view kScriptBreak = "\n\n";

float direct_damage(const sw::ProjectileSimDef &p_projectile) {
	if (!sw::fires_round(p_projectile)) {
		return 0.0f;
	}
	return p_projectile.kind == core::gameplay::ProjectileKind::Missile ? p_projectile.direct_damage
																		: p_projectile.start_damage;
}

}

// STAND-IN: a rifle's Infantry strength is the soldier's AI max speed (his stand run speed) in m/s, as vanilla BF2's
// rifle templates rate infantry at its soldier template's maxSpeed. Settle: BF3 multiplayer AI strengths and speeds.
float rifle_strength(const GunplayLevel &p_gunplay) {
	return p_gunplay.soldier.ground_speed(core::gameplay::SoldierPose::Stand).value_or(0.0f);
}

const sw::GadgetDef *gadget_def(const GunplayLevel &p_gunplay, uint16_t p_def) {
	if (p_def == sw::kNoWeapon) {
		return nullptr;
	}
	for (const sw::GadgetDef &g : p_gunplay.gadgets) {
		if (g.def == p_def) {
			return &g;
		}
	}
	return nullptr;
}

ai::WeaponType weapon_type_of(const GunplayLevel &p_gunplay, uint16_t p_defib_def, uint16_t p_def) {
	if (p_def == sw::kNoWeapon) {
		return ai::WeaponType::Default;
	}
	if (p_def == p_defib_def) {
		return ai::WeaponType::Resurrect;
	}
	if (p_def < p_gunplay.defs.size() && p_gunplay.defs[p_def].weapon_class == kRepairToolClass) {
		return ai::WeaponType::Heal;
	}
	const sw::GadgetDef *g = gadget_def(p_gunplay, p_def);
	if (g == nullptr) {
		return ai::WeaponType::Default;
	}
	if (g->kind == sw::GadgetKind::ExplosionPack && g->pack.remote_detonator) {
		return ai::WeaponType::C4;
	}
	if (g->kind == sw::GadgetKind::Supply) {
		return g->healing.active() ? ai::WeaponType::Heal : ai::WeaponType::Ammo;
	}
	return ai::WeaponType::Default;
}

// STAND-IN: a hull's basic strength is its full health over a soldier's; vanilla BF2's basicTemp does not follow its
// hulls' health (every land hull 1000). Settle: BF3 multiplayer AI basic strengths, not in the install.
float vehicle_basic_strength(const LevelVehicleKind &p_kind, float p_soldier_health) {
	return p_soldier_health > 0.0f ? sim::vehicles::full_vehicle_health(p_kind.damage) / p_soldier_health : 0.0f;
}

// STAND-IN: a crew seat's basic over its hull's, the mean over vanilla BF2's land hulls of that strength type of their
// seats' mean basicTemp over the hull's (light 6 hulls, heavy 9). Settle: BF3 multiplayer AI seat templates.
float seat_basic_relation(ai::CombatStrengthType p_hull_type) {
	return p_hull_type == ai::CombatStrengthType::HeavyArmour ? 0.38333f : 0.75893f;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIKnowledge/InformationReal.cpp @c47317b (each object, every seat its own, holds
// its own template's basicTemp).
float seat_basic_strength(const LevelVehicleKind &p_kind, size_t p_seat, float p_soldier_health) {
	const float hull = vehicle_basic_strength(p_kind, p_soldier_health);
	return p_seat == 0 ? hull : hull * seat_basic_relation(vehicle_strength_type(p_kind));
}

// STAND-IN: a tracked hull is HeavyArmour and a wheeled one LightArmour; openBF3's own split.
// Settle: a BF3 data field that classes vehicles.
ai::CombatStrengthType vehicle_strength_type(const LevelVehicleKind &p_kind) {
	return p_kind.model != nullptr && land_tracked(*p_kind.model) ? ai::CombatStrengthType::HeavyArmour
																  : ai::CombatStrengthType::LightArmour;
}

core::Result<TemplateSource> template_source(const GunplayLevel &p_gunplay, const LevelVehicles *p_vehicles) {
	if (p_gunplay.materials == nullptr) {
		return core::make_error("weapon templates: the level has no surface materials");
	}
	core::Result<std::shared_ptr<const sw::WeaponTable>> table =
			make_match_table(p_gunplay, sw::Mechanics{}, false, false);
	if (!table) {
		return core::error_at("weapon templates", table.error());
	}
	TemplateSource out;
	out.gunplay = &p_gunplay;
	out.table = *table;
	out.defib_def = p_gunplay.kits.defib_def;
	if (p_vehicles != nullptr) {
		out.kinds = p_vehicles->kinds;
	}
	out.vehicle_damage.configure(*out.table, p_gunplay.defs);
	const sw::SurfaceMaterialTable &materials = *p_gunplay.materials;
	StrengthTarget soldier;
	soldier.soldier = true;
	soldier.property = materials.zone_property(sw::HitZone::Chest);
	soldier.health = p_gunplay.max_health;
	out.targets.push_back(soldier);
	if (p_vehicles != nullptr) {
		for (const LevelVehicleKind &k : p_vehicles->kinds) {
			const sw::SurfacePair pair = materials.pair_of(k.material);
			if (!pair.resolved) {
				continue;
			}
			StrengthTarget t;
			t.property = pair.property;
			t.health = sim::vehicles::full_vehicle_health(k.damage);
			t.armor = k.damage.armor_multiplier;
			t.type = vehicle_strength_type(k);
			out.targets.push_back(t);
		}
	}
	out.rifle_strength = rifle_strength(p_gunplay);
	return out;
}

float hit_damage(const TemplateSource &p_source, uint16_t p_def, const sw::WeaponSimDef &p_weapon,
		const StrengthTarget &p_target) {
	const sw::ProjectileSimDef &p = p_weapon.projectile;
	const sw::HitZone chest = sw::HitZone::Chest;
	// STAND-IN: one hit on a soldier is a chest hit at the start damage, with the blast at its centre.
	// Settle: weigh the hit zones and the damage falloff by the weapon's range.
	float direct = direct_damage(p);
	if (p_target.soldier) {
		direct *= p.zone[size_t(chest)].protection_multiplier;
	} else {
		sw::DamageEvent e;
		e.def = p_def;
		e.kind = p.kind == core::gameplay::ProjectileKind::Missile || p.explosion.present ? sw::DamageKind::Direct
																						  : sw::DamageKind::Bullet;
		e.base = direct;
		direct = p_source.vehicle_damage.amount(e, p_target.property);
	}
	direct *= float(std::max(p_weapon.pellets, 1));
	float blast = 0.0f;
	if (p.kind != core::gameplay::ProjectileKind::None && p.explosion.present) {
		const sw::ExplosionSimDef &x = p.explosion;
		if (p_target.soldier) {
			blast = sim::vehicles::material_relation_damage(
					x.blast_damage, x.zone_multiplier[size_t(chest)], x.zone_threshold[size_t(chest)]);
		} else {
			sw::DamageEvent e;
			e.def = p_def;
			e.kind = sw::DamageKind::Blast;
			e.base = x.blast_damage;
			blast = p_source.vehicle_damage.amount(e, p_target.property);
		}
	}
	const float damage = direct + blast;
	return p_target.armor > 0.0f ? damage / p_target.armor : 0.0f;
}

float rounds_per_second(const sw::WeaponSimDef &p_weapon) {
	float period = 0.0f;
	for (uint8_t m = 0; m < p_weapon.mode_count && m < p_weapon.modes.size(); ++m) {
		const float s = float(sw::sim_shot_interval_seconds(p_weapon, m));
		if (s > 0.0f && (period == 0.0f || s < period)) {
			period = s;
		}
	}
	const float magazine = float(std::max(p_weapon.magazine_capacity, 1));
	const float reload = p_weapon.unlimited_ammo ? 0.0f : float(sw::units_to_seconds(p_weapon.reload_empty));
	const float cycle = magazine * period + reload;
	return cycle > 0.0f ? magazine / cycle : 0.0f;
}

float weapon_reach(const sw::WeaponSimDef &p_weapon, bool p_gadget) {
	const sw::ProjectileSimDef &p = p_weapon.projectile;
	const float speed = std::max(p.muzzle_speed, p.max_speed);
	float reach = float(sw::units_to_seconds(p.time_to_live)) * speed;
	const float gravity = p_gadget ? sw::kGadgetGravity : std::fabs(p.gravity);
	// STAND-IN: an unpowered round reaches at most its flat-ground ballistic range v^2 / g.
	// Settle: a BF3 AI range field per weapon.
	if (p.engine_acceleration == 0.0f && gravity > 0.0f) {
		reach = std::min(reach, p.muzzle_speed * p.muzzle_speed / gravity);
	}
	return reach;
}

namespace {

ai::WeaponTemplate derive_template(const TemplateSource &p_source, const sw::WeaponSimDef &p_weapon,
		const sw::GadgetDef *p_gadget, StrengthClass p_class) {
	ai::WeaponTemplate w;
	const sw::ProjectileSimDef &p = p_weapon.projectile;
	if (p.kind == core::gameplay::ProjectileKind::None) {
		return w;
	}
	const sw::GadgetDef *gadget = p_gadget;
	w.drag = p.drag;
	w.exit_velocity = p.muzzle_speed;
	w.is_thrown = p_weapon.mode_count > 0 && p_weapon.modes[0].logic == core::gameplay::FireLogic::HoldAndRelease;
	w.max_range = weapon_reach(p_weapon, gadget != nullptr);
	if (p.explosion.present) {
		w.explosion_radius = p.explosion.radius;
		// STAND-IN: the minimum range is the arming distance or the blast radius, the larger. Settle: BF2's minRange rule.
		const float arming = float(sw::units_to_seconds(p.time_to_arm)) * p.muzzle_speed;
		w.min_range = std::min(std::max(arming, p.explosion.radius), w.max_range);
	}
	const StrengthRelation &relation = strength_relation(p_class);
	for (size_t c = 0; c < ai::kCombatStrengthTypeCount; ++c) {
		w.strengths[c] = int32_t(std::lround(relation[c] * p_source.rifle_strength));
	}
	return w;
}
}

ai::WeaponTemplate derive_weapon_template(
		const TemplateSource &p_source, uint16_t p_def, const sw::WeaponSimDef &p_weapon) {
	const GunplayLevel &level = *p_source.gunplay;
	return derive_template(p_source, p_weapon, gadget_def(level, p_def),
			soldier_strength_class(level, p_def, p_weapon, p_source.kinds));
}

ai::WeaponTemplate derive_vehicle_weapon_template(
		const TemplateSource &p_source, const sw::WeaponSimDef &p_weapon, StrengthClass p_class) {
	return derive_template(p_source, p_weapon, nullptr, p_class);
}

core::Result<WeaponTemplates> derive_weapon_templates(const GunplayLevel &p_gunplay, const LevelVehicles *p_vehicles) {
	core::Result<TemplateSource> source = template_source(p_gunplay, p_vehicles);
	if (!source) {
		return source.error();
	}
	const sw::WeaponTable &t = *source->table;
	WeaponTemplates out;
	const auto add = [&](uint16_t p_def, const sw::WeaponSimDef &p_weapon) {
		if (!p_weapon.variant.empty() && out.find(p_weapon.variant) == out.end()) {
			out.emplace(p_weapon.variant, derive_weapon_template(*source, p_def, p_weapon));
		}
	};
	for (size_t d = 0; d < t.defs.size() && d < size_t(sw::kNoWeapon); ++d) {
		add(uint16_t(d), t.defs[d]);
		if (d < t.variants.size()) {
			for (const sw::WeaponSimDef &v : t.variants[d]) {
				add(uint16_t(d), v);
			}
		}
	}
	if (p_vehicles != nullptr && p_gunplay.materials != nullptr) {
		core::Result<VehicleWeaponTemplates> seats = derive_vehicle_weapon_templates(p_gunplay, *p_vehicles);
		if (!seats) {
			return seats.error();
		}
		for (size_t k = 0; k < seats->size(); ++k) {
			for (size_t w = 0; w < (*seats)[k].size(); ++w) {
				if ((*seats)[k][w]) {
					out.emplace(vehicle_weapon_template_name(p_vehicles->kinds[k].blueprint, w), *(*seats)[k][w]);
				}
			}
		}
	}
	return out;
}

std::string vehicle_weapon_template_name(std::string_view p_blueprint, size_t p_weapon) {
	return "vehicle:" + std::string(p_blueprint) + ":" + std::to_string(p_weapon);
}

std::optional<VehicleWeaponTemplates> named_vehicle_weapon_templates(
		const WeaponTemplates &p_templates, const LevelVehicles &p_vehicles) {
	VehicleWeaponTemplates out(p_vehicles.kinds.size());
	bool named = false;
	for (size_t k = 0; k < p_vehicles.kinds.size(); ++k) {
		const LevelVehicleKind &kind = p_vehicles.kinds[k];
		out[k].resize(kind.armament != nullptr ? kind.armament->weapons.size() : 0);
		for (size_t w = 0; w < out[k].size(); ++w) {
			const auto found = p_templates.find(vehicle_weapon_template_name(kind.blueprint, w));
			if (found != p_templates.end()) {
				out[k][w] = found->second;
				named = true;
			}
		}
	}
	// WHY: a map that names no vehicle weapon was not made by derive_weapon_templates (a hand-written or empty
	// config), so the caller derives the seat weapons itself.
	return named ? std::optional<VehicleWeaponTemplates>(std::move(out)) : std::nullopt;
}

namespace {

struct SeatWeapons {
	VehicleWeaponTemplates templates;
	VehicleWeaponClasses classes;
};

core::Result<SeatWeapons> derive_seat_weapons(
		const GunplayLevel &p_gunplay, const LevelVehicles &p_vehicles, bool p_templates) {
	SeatWeapons out;
	out.templates.resize(p_vehicles.kinds.size());
	out.classes.resize(p_vehicles.kinds.size());
	for (size_t k = 0; k < p_vehicles.kinds.size(); ++k) {
		const LevelVehicleKind &kind = p_vehicles.kinds[k];
		out.templates[k].resize(kind.armament != nullptr ? kind.armament->weapons.size() : 0);
		out.classes[k].resize(out.templates[k].size(), StrengthClass::None);
	}
	if (p_vehicles.weapons.empty() || p_gunplay.materials == nullptr) {
		return out;
	}
	std::optional<TemplateSource> source;
	if (p_templates) {
		core::Result<TemplateSource> made = template_source(p_gunplay, &p_vehicles);
		if (!made) {
			return made.error();
		}
		source = std::move(*made);
	}
	core::Result<std::shared_ptr<const sw::WeaponTable>> table =
			make_vehicle_weapon_table(p_vehicles, p_gunplay.materials, sw::Mechanics{});
	if (!table) {
		return core::error_at("seat weapons", table.error());
	}
	if (source) {
		source->table = *table;
		source->vehicle_damage = VehicleDamageSource{};
		source->vehicle_damage.configure(*source->table, p_vehicles.weapons);
	}
	for (size_t k = 0; k < p_vehicles.kinds.size(); ++k) {
		const LevelVehicleKind &kind = p_vehicles.kinds[k];
		for (size_t w = 0; w < out.templates[k].size() && w < kind.weapon_defs.size(); ++w) {
			const uint16_t def = kind.weapon_defs[w];
			if (def == kNoVehicleWeapon || def >= (*table)->defs.size() || def >= p_vehicles.weapons.size() ||
					!sim::vehicles::weapon_in_stance(kind.armament->weapons[w], 0)) {
				continue;
			}
			const sw::WeaponSimDef &weapon = (*table)->defs[def];
			if (weapon.projectile.kind == core::gameplay::ProjectileKind::None || !(rounds_per_second(weapon) > 0.0f)) {
				continue;
			}
			out.classes[k][w] = seat_strength_class(kind, p_vehicles.weapons[def], weapon, p_vehicles.kinds);
			if (source) {
				out.templates[k][w] = derive_vehicle_weapon_template(*source, weapon, out.classes[k][w]);
			}
		}
	}
	return out;
}

}

core::Result<VehicleWeaponTemplates> derive_vehicle_weapon_templates(
		const GunplayLevel &p_gunplay, const LevelVehicles &p_vehicles) {
	core::Result<SeatWeapons> made = derive_seat_weapons(p_gunplay, p_vehicles, true);
	if (!made) {
		return made.error();
	}
	return std::move(made->templates);
}

core::Result<VehicleWeaponClasses> vehicle_weapon_classes(
		const GunplayLevel &p_gunplay, const LevelVehicles &p_vehicles) {
	core::Result<SeatWeapons> made = derive_seat_weapons(p_gunplay, p_vehicles, false);
	if (!made) {
		return made.error();
	}
	return std::move(made->classes);
}

VehicleSeatArms seat_arms_of(const VehicleWeaponTemplates &p_weapons, const VehicleWeaponClasses &p_classes,
		const LevelVehicles &p_vehicles, float p_rifle_row) {
	VehicleSeatArms out(p_vehicles.kinds.size());
	for (size_t k = 0; k < p_vehicles.kinds.size(); ++k) {
		const LevelVehicleKind &kind = p_vehicles.kinds[k];
		std::vector<SeatArms> &seats = out[k];
		seats.resize(kind.seats);
		for (size_t s = 0; s < seats.size() && k < p_classes.size(); ++s) {
			const StrengthRelation &extra = strength_relation(unlocked_stance_class(kind, s, p_classes[k]));
			for (size_t c = 0; c < ai::kCombatStrengthTypeCount; ++c) {
				seats[s].strengths[c] = float(std::lround(extra[c] * p_rifle_row));
			}
		}
		for (size_t w = 0; k < p_weapons.size() && w < p_weapons[k].size(); ++w) {
			const std::optional<ai::WeaponTemplate> &weapon = p_weapons[k][w];
			const size_t seat = size_t(kind.armament->weapons[w].seat);
			if (!weapon || seat >= seats.size() ||
					std::all_of(
							weapon->strengths.begin(), weapon->strengths.end(), [](int32_t p_s) { return p_s <= 0; })) {
				continue;
			}
			// STAND-IN: a seat's arms take the best of its weapons in stance 0, as BF2's per-seat templates are not
			// derived. Settle: per-seat templates.
			SeatArms &arms = seats[seat];
			arms.min_range = arms.armed ? std::min(arms.min_range, weapon->min_range) : weapon->min_range;
			arms.max_range = std::max(arms.max_range, weapon->max_range);
			arms.armed = true;
			for (size_t c = 0; c < ai::kCombatStrengthTypeCount; ++c) {
				arms.strengths[c] = std::max(arms.strengths[c], float(weapon->strengths[c]));
			}
		}
	}
	return out;
}

core::Result<VehicleSeatArms> derive_seat_arms(const GunplayLevel &p_gunplay, const LevelVehicles &p_vehicles) {
	core::Result<SeatWeapons> weapons = derive_seat_weapons(p_gunplay, p_vehicles, true);
	if (!weapons) {
		return weapons.error();
	}
	return seat_arms_of(weapons->templates, weapons->classes, p_vehicles, rifle_strength(p_gunplay));
}

std::string format_weapon_templates(const WeaponTemplates &p_templates) {
	std::string out;
	for (const auto &[name, w] : p_templates) {
		out += ai::format_weapon_template(name, w);
		out += "\n";
	}
	return out;
}

core::Result<WeaponTemplates> read_weapon_templates(std::string_view p_text, std::string_view p_name) {
	ai::AiConfig config;
	size_t at = 0;
	while (at < p_text.size()) {
		const size_t end = std::min(p_text.find(kScriptBreak, at), p_text.size());
		BF3_TRY(ai::run_ai_script(p_text.substr(at, end - at), std::string(p_name), config));
		at = end + kScriptBreak.size();
	}
	return config.weapon_templates;
}

core::Result<CachedWeaponTemplates> cached_weapon_templates(core::Cache *p_cache, const core::Sha256Digest &p_install,
		std::string_view p_level, std::string_view p_mode, const GunplayLevel &p_gunplay,
		const LevelVehicles *p_vehicles) {
	core::CacheKeyInputs in;
	in.kind = kAiWeaponsCacheKind;
	in.converter_version = kAiWeaponsConverterVersion;
	in.engine = std::string(core::cache_engine_id());
	in.format_version = kAiWeaponsConverterVersion;
	in.params = "install=" + p_install.hex() + ";level=" + core::to_lower_ascii(p_level) +
			";mode=" + core::to_lower_ascii(p_mode);
	const std::optional<core::CacheKey> key = core::make_cache_key(in);
	if (!key) {
		return core::make_error("ai weapons: no cache key for " + std::string(p_level));
	}
	CachedWeaponTemplates out;
	const auto accept = [&](std::span<const uint8_t> p_payload) -> core::Status {
		const std::string text(p_payload.begin(), p_payload.end());
		core::Result<WeaponTemplates> read = read_weapon_templates(text, kAiWeaponsCacheKind);
		if (!read) {
			return read.error();
		}
		out.templates = std::move(*read);
		return core::Status::success();
	};
	const auto produce = [&]() -> core::Result<std::vector<uint8_t>> {
		core::Result<WeaponTemplates> derived = derive_weapon_templates(p_gunplay, p_vehicles);
		if (!derived) {
			return derived.error();
		}
		out.templates = std::move(*derived);
		const std::string text = format_weapon_templates(out.templates);
		return std::vector<uint8_t>(text.begin(), text.end());
	};
	core::Result<core::CachedItem> item = core::cached_convert(p_cache, *key, accept, produce);
	if (!item) {
		return core::error_at("ai weapons", item.error());
	}
	out.outcome = item->outcome;
	return out;
}

core::Result<std::shared_ptr<const BotWeaponTemplates>> BotWeaponTemplates::create(const sw::WeaponTable &p_table,
		const GunplayLevel &p_gunplay, const WeaponTemplates &p_templates, const LevelVehicles *p_vehicles) {
	auto out = std::make_shared<BotWeaponTemplates>();
	std::optional<TemplateSource> source;
	const auto resolve = [&](uint16_t p_def,
								 const sw::WeaponSimDef &p_weapon) -> core::Result<const ai::WeaponTemplate *> {
		if (const ai::WeaponTemplate *given = ai::named_weapon_template(p_templates, p_weapon.variant)) {
			return given;
		}
		const auto kept = out->owned_.find(p_weapon.variant);
		if (kept != out->owned_.end()) {
			return &kept->second;
		}
		if (!source) {
			core::Result<TemplateSource> made = template_source(p_gunplay, p_vehicles);
			if (!made) {
				return made.error();
			}
			source = std::move(*made);
		}
		return &out->owned_.emplace(p_weapon.variant, derive_weapon_template(*source, p_def, p_weapon)).first->second;
	};
	out->defs_.resize(std::min(p_table.defs.size(), size_t(sw::kNoWeapon)));
	for (size_t d = 0; d < out->defs_.size(); ++d) {
		core::Result<const ai::WeaponTemplate *> base = resolve(uint16_t(d), p_table.defs[d]);
		if (!base) {
			return base.error();
		}
		out->defs_[d].push_back(*base);
		if (d < p_table.variants.size()) {
			for (const sw::WeaponSimDef &v : p_table.variants[d]) {
				core::Result<const ai::WeaponTemplate *> variant = resolve(uint16_t(d), v);
				if (!variant) {
					return variant.error();
				}
				out->defs_[d].push_back(*variant);
			}
		}
	}
	if (p_vehicles != nullptr && p_gunplay.materials != nullptr) {
		for (const LevelVehicleKind &k : p_vehicles->kinds) {
			const sw::SurfacePair pair = p_gunplay.materials->pair_of(k.material);
			if (pair.resolved) {
				out->vehicle_types_.push_back({ pair.property, vehicle_strength_type(k) });
			}
		}
	}
	if (p_vehicles != nullptr && p_gunplay.materials != nullptr) {
		std::optional<VehicleWeaponTemplates> named = named_vehicle_weapon_templates(p_templates, *p_vehicles);
		core::Result<VehicleWeaponTemplates> weapons = named ? core::Result<VehicleWeaponTemplates>(std::move(*named))
															 : derive_vehicle_weapon_templates(p_gunplay, *p_vehicles);
		if (!weapons) {
			return weapons.error();
		}
		core::Result<VehicleWeaponClasses> classes = vehicle_weapon_classes(p_gunplay, *p_vehicles);
		if (!classes) {
			return classes.error();
		}
		out->seats_ = seat_arms_of(*weapons, *classes, *p_vehicles, rifle_strength(p_gunplay));
		out->seat_weapons_ = std::move(*weapons);
	}
	return std::shared_ptr<const BotWeaponTemplates>(std::move(out));
}

const SeatArms &BotWeaponTemplates::seat(uint16_t p_kind, uint8_t p_seat) const {
	static const SeatArms kNone;
	return p_kind < seats_.size() && p_seat < seats_[p_kind].size() ? seats_[p_kind][p_seat] : kNone;
}

const ai::WeaponTemplate *BotWeaponTemplates::seat_weapon(uint16_t p_kind, size_t p_weapon) const {
	if (p_kind >= seat_weapons_.size() || p_weapon >= seat_weapons_[p_kind].size()) {
		return nullptr;
	}
	const std::optional<ai::WeaponTemplate> &w = seat_weapons_[p_kind][p_weapon];
	return w ? &*w : nullptr;
}

const ai::WeaponTemplate &BotWeaponTemplates::of(uint16_t p_def, uint8_t p_variant) const {
	static const ai::WeaponTemplate kNone;
	if (p_def >= defs_.size()) {
		return kNone;
	}
	const std::vector<const ai::WeaponTemplate *> &d = defs_[p_def];
	return p_variant < d.size() ? *d[p_variant] : *d.front();
}

ai::CombatStrengthType BotWeaponTemplates::vehicle_type(uint8_t p_property) const {
	for (const auto &[property, type] : vehicle_types_) {
		if (property == p_property) {
			return type;
		}
	}
	// STAND-IN: a hull material with no level kind rates as LightArmour. Settle: a class for every hull material.
	return ai::CombatStrengthType::LightArmour;
}

bool fires_at(const GunplayLevel &p_gunplay, uint16_t p_def, const ai::WeaponTemplate &p_template, bool p_vehicle) {
	if (p_template.is_thrown) {
		return false;
	}
	const sw::GadgetDef *g = gadget_def(p_gunplay, p_def);
	return g == nullptr || (p_vehicle && g->kind == sw::GadgetKind::ExplosionPack && g->pack.remote_detonator);
}

ai::WeaponChoice template_choice(const ai::WeaponTemplate &p_template, ai::CombatStrengthType p_type,
		ai::WeaponType p_weapon_type, int32_t p_ammo) {
	ai::WeaponChoice c;
	c.type = p_weapon_type;
	c.indirect = p_template.indirect;
	c.ammo = p_ammo;
	c.strength = p_template.strength(p_type);
	c.min_range = p_template.min_range;
	c.max_range = p_template.max_range;
	return c;
}
}
