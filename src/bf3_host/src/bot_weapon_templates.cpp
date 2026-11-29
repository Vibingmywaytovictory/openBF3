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

float primary_magazines(const GunplayLevel &p_gunplay, const sw::WeaponTable &p_table) {
	float sum = 0.0f;
	int count = 0;
	for (const auto &team : p_gunplay.kits.loadouts) {
		for (const KitLoadout &kit : team) {
			const uint16_t d = kit.defs[kKitSlots[0]];
			if (d < p_table.defs.size() && p_table.defs[d].magazines > 0) {
				sum += float(p_table.defs[d].magazines);
				++count;
			}
		}
	}
	return count > 0 ? sum / float(count) : 0.0f;
}

float class_mean(const TemplateSource &p_source, ai::CombatStrengthType p_type,
		float (*p_per_target)(const TemplateSource &, uint16_t, const sw::WeaponSimDef &, const StrengthTarget &),
		uint16_t p_def, const sw::WeaponSimDef &p_weapon) {
	float sum = 0.0f;
	int count = 0;
	for (const StrengthTarget &t : p_source.targets) {
		if (t.type == p_type) {
			sum += p_per_target(p_source, p_def, p_weapon, t);
			++count;
		}
	}
	return count > 0 ? sum / float(count) : 0.0f;
}

float kills_per_minute(const TemplateSource &p_source, uint16_t p_def, const sw::WeaponSimDef &p_weapon,
		const StrengthTarget &p_target) {
	if (!(p_target.health > 0.0f)) {
		return 0.0f;
	}
	const float share = std::min(hit_damage(p_source, p_def, p_weapon, p_target) / p_target.health, 1.0f);
	return kStrengthSeconds * rounds_per_second(p_weapon) * share;
}

float repairs_per_minute(const TemplateSource &p_source, uint16_t p_def, const sw::WeaponSimDef &p_weapon,
		const StrengthTarget &p_target) {
	if (p_target.soldier || !(p_target.health > 0.0f)) {
		return 0.0f;
	}
	return kStrengthSeconds * rounds_per_second(p_weapon) * p_source.vehicle_damage.repair(p_def) / p_target.health;
}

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

// INFERRED: a unit's basic strength is its full health over a soldier's, as BF3 data has no basicTemp.
// Settle: BF2's basicTemp values against its vehicles' health.
float vehicle_basic_strength(const LevelVehicleKind &p_kind, float p_soldier_health) {
	return p_soldier_health > 0.0f ? sim::vehicles::full_vehicle_health(p_kind.damage) / p_soldier_health : 0.0f;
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
	out.primary_magazines = primary_magazines(p_gunplay, *out.table);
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

ai::WeaponTemplate derive_template(const TemplateSource &p_source, uint16_t p_def, const sw::WeaponSimDef &p_weapon,
		const sw::GadgetDef *p_gadget, ai::WeaponType p_type) {
	ai::WeaponTemplate w;
	const sw::ProjectileSimDef &p = p_weapon.projectile;
	if (p.kind == core::gameplay::ProjectileKind::None) {
		return w;
	}
	const GunplayLevel &level = *p_source.gunplay;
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
	const size_t infantry = size_t(ai::CombatStrengthType::Infantry);
	const ai::WeaponType type = p_type;
	std::array<float, ai::kCombatStrengthTypeCount> per_minute{};
	// STAND-IN: a defibrillator, medkit or ammo bag rates Infantry as revives, full heals or primary magazine refills
	// per minute. Settle: BF2's shipped templates for its support kits.
	if (type == ai::WeaponType::Resurrect) {
		per_minute[infantry] = kStrengthSeconds * rounds_per_second(p_weapon);
	} else if (type == ai::WeaponType::Heal && gadget != nullptr) {
		per_minute[infantry] =
				level.max_health > 0.0f ? kStrengthSeconds * gadget->healing.inc_speed / level.max_health : 0.0f;
	} else if (type == ai::WeaponType::Ammo && gadget != nullptr) {
		per_minute[infantry] = p_source.primary_magazines > 0.0f
				? kStrengthSeconds * gadget->ammo.inc_speed / p_source.primary_magazines
				: 0.0f;
	} else {
		const auto per_target = type == ai::WeaponType::Heal ? repairs_per_minute : kills_per_minute;
		for (size_t c = 0; c < ai::kCombatStrengthTypeCount; ++c) {
			per_minute[c] = class_mean(p_source, ai::CombatStrengthType(c), per_target, p_def, p_weapon);
		}
	}
	for (size_t c = 0; c < ai::kCombatStrengthTypeCount; ++c) {
		w.strengths[c] = int32_t(std::lround(per_minute[c]));
	}
	return w;
}

}

ai::WeaponTemplate derive_weapon_template(
		const TemplateSource &p_source, uint16_t p_def, const sw::WeaponSimDef &p_weapon) {
	const GunplayLevel &level = *p_source.gunplay;
	return derive_template(
			p_source, p_def, p_weapon, gadget_def(level, p_def), weapon_type_of(level, p_source.defib_def, p_def));
}

ai::WeaponTemplate derive_vehicle_weapon_template(
		const TemplateSource &p_source, uint16_t p_def, const sw::WeaponSimDef &p_weapon) {
	return derive_template(p_source, p_def, p_weapon, nullptr, ai::WeaponType::Default);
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

core::Result<VehicleWeaponTemplates> derive_vehicle_weapon_templates(
		const GunplayLevel &p_gunplay, const LevelVehicles &p_vehicles) {
	VehicleWeaponTemplates out(p_vehicles.kinds.size());
	for (size_t k = 0; k < p_vehicles.kinds.size(); ++k) {
		const LevelVehicleKind &kind = p_vehicles.kinds[k];
		out[k].resize(kind.armament != nullptr ? kind.armament->weapons.size() : 0);
	}
	core::Result<TemplateSource> made = template_source(p_gunplay, &p_vehicles);
	if (!made) {
		return made.error();
	}
	if (p_vehicles.weapons.empty()) {
		return out;
	}
	TemplateSource source = std::move(*made);
	core::Result<std::shared_ptr<const sw::WeaponTable>> table =
			make_vehicle_weapon_table(p_vehicles, p_gunplay.materials, sw::Mechanics{});
	if (!table) {
		return core::error_at("seat weapons", table.error());
	}
	source.table = *table;
	source.vehicle_damage = VehicleDamageSource{};
	source.vehicle_damage.configure(*source.table, p_vehicles.weapons);
	for (size_t k = 0; k < p_vehicles.kinds.size(); ++k) {
		const LevelVehicleKind &kind = p_vehicles.kinds[k];
		for (size_t w = 0; w < out[k].size() && w < kind.weapon_defs.size(); ++w) {
			const uint16_t def = kind.weapon_defs[w];
			if (def == kNoVehicleWeapon || def >= source.table->defs.size() ||
					!sim::vehicles::weapon_in_stance(kind.armament->weapons[w], 0)) {
				continue;
			}
			const sw::WeaponSimDef &weapon = source.table->defs[def];
			if (weapon.projectile.kind == core::gameplay::ProjectileKind::None || !(rounds_per_second(weapon) > 0.0f)) {
				continue;
			}
			out[k][w] = derive_vehicle_weapon_template(source, def, weapon);
		}
	}
	return out;
}

VehicleSeatArms seat_arms_of(const VehicleWeaponTemplates &p_weapons, const LevelVehicles &p_vehicles) {
	VehicleSeatArms out(p_vehicles.kinds.size());
	for (size_t k = 0; k < p_vehicles.kinds.size(); ++k) {
		const LevelVehicleKind &kind = p_vehicles.kinds[k];
		std::vector<SeatArms> &seats = out[k];
		seats.resize(kind.seats);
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
	core::Result<VehicleWeaponTemplates> weapons = derive_vehicle_weapon_templates(p_gunplay, p_vehicles);
	if (!weapons) {
		return weapons.error();
	}
	return seat_arms_of(*weapons, p_vehicles);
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
		out->seats_ = seat_arms_of(*weapons, *p_vehicles);
		out->seat_weapons_ = std::move(*weapons);
	}
	out->fit_authored_to_template(p_gunplay, p_vehicles);
	return std::shared_ptr<const BotWeaponTemplates>(std::move(out));
}

float authored_strength(const core::gameplay::AiWeaponStrengths &p_ai, ai::CombatStrengthType p_type) {
	switch (p_type) {
		case ai::CombatStrengthType::Infantry:
			return p_ai.infantry;
		case ai::CombatStrengthType::LightArmour:
			return p_ai.light_armour;
		case ai::CombatStrengthType::HeavyArmour:
			return p_ai.heavy_armour;
		case ai::CombatStrengthType::Helicopter:
			return p_ai.helicopter;
		default:
			return 0.0f;
	}
}

// INFERRED: an authored AIWeaponData row is in the templates' unit times one factor per type, the ratio of the
// template rows' sum to the authored rows' sum over every weapon with both. Settle: how BF3's AI scales Strengths.
// STAND-IN: a type no template rates, or no profile rates, takes Infantry's factor. Settle: as above.
void BotWeaponTemplates::fit_authored_to_template(const GunplayLevel &p_gunplay, const LevelVehicles *p_vehicles) {
	std::array<double, ai::kCombatStrengthTypeCount> authored{};
	std::array<double, ai::kCombatStrengthTypeCount> templates{};
	const auto add = [&](const core::gameplay::AiWeaponStrengths &p_ai, const ai::WeaponTemplate &p_template) {
		if (!p_ai.authored) {
			return;
		}
		for (size_t t = 0; t < authored.size(); ++t) {
			authored[t] += authored_strength(p_ai, ai::CombatStrengthType(t));
			templates[t] += p_template.strengths[t];
		}
	};
	for (size_t d = 0; d < defs_.size() && d < p_gunplay.defs.size(); ++d) {
		add(p_gunplay.defs[d].ai, *defs_[d].front());
	}
	for (size_t k = 0; p_vehicles != nullptr && k < p_vehicles->kinds.size() && k < seat_weapons_.size(); ++k) {
		const LevelVehicleKind &kind = p_vehicles->kinds[k];
		for (size_t w = 0; kind.armament != nullptr && w < kind.armament->weapons.size(); ++w) {
			if (const ai::WeaponTemplate *t = seat_weapon(uint16_t(k), w)) {
				add(kind.armament->weapons[w].ai, *t);
			}
		}
	}
	const auto ratio = [&](size_t p_type) {
		return authored[p_type] > 0.0 && templates[p_type] > 0.0 ? float(templates[p_type] / authored[p_type]) : 0.0f;
	};
	const float infantry = ratio(size_t(ai::CombatStrengthType::Infantry));
	for (size_t t = 0; t < authored_to_template_.size(); ++t) {
		const float own = ratio(t);
		authored_to_template_[t] = own > 0.0f ? own : infantry;
	}
}

float BotWeaponTemplates::authored_to_template(ai::CombatStrengthType p_type) const {
	return size_t(p_type) < authored_to_template_.size() ? authored_to_template_[size_t(p_type)] : 0.0f;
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
