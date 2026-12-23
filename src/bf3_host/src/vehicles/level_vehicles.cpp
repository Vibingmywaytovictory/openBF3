#include "bf3/host/level_vehicles.h"

#include "bf3/core/gameplay/vehicle_def.h"
#include "bf3/core/gameplay/weapon_resolver.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/level_transform.h"
#include "bf3/core/level/vehicle_spawns.h"
#include "bf3/host/level_load.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/logic/conquest_data.h"
#include "bf3/sim/vehicles/vehicle_armament.h"
#include "bf3/sim/vehicles/vehicle_targets.h"
#include "bf3/sim/vehicles/vehicle_weapon_rules.h"

#include <algorithm>
#include <cmath>

namespace bf3::host {

sim::VehiclePlacement vehicle_spawn_placement(const core::level::LevelTransform &p_transform, float p_lift) {
	sim::VehiclePlacement p;
	p.position = { p_transform.trans[0], p_transform.trans[1] + p_lift, p_transform.trans[2] };
	// STAND-IN: a vehicle spawns upright at the spawner's heading; its pitch and roll are dropped.
	// Settle: spawn at the spawner's full rotation once the hull settles from it.
	const double heading = std::atan2(double(p_transform.forward[0]), double(p_transform.forward[2]));
	p.rotation = { 0.0f, float(std::sin(heading / 2.0)), 0.0f, float(std::cos(heading / 2.0)) };
	return p;
}

bool land_jeep(const sim::VehicleModel &p_model) {
	return p_model.wheel_count == 4;
}

// INFERRED: a leaving soldier tries the exit points nearest his seat first, as the notes give no exit rule.
// Settle: a note on BF3's exit point choice.
std::vector<core::Vec3> vehicle_exit_order(const LevelVehicleKind &p_kind, uint8_t p_seat) {
	std::vector<core::Vec3> order;
	if (p_seat >= p_kind.seat_defs.size()) {
		return order;
	}
	const core::Vec3 &seat = p_kind.seat_defs[p_seat].transform.trans;
	const auto away = [&](const core::Vec3 &p_at) {
		const float dx = p_at[0] - seat[0], dz = p_at[2] - seat[2];
		return dx * dx + dz * dz;
	};
	for (const core::Transform &e : p_kind.exit_points) {
		order.push_back(e.trans);
	}
	std::stable_sort(order.begin(), order.end(),
			[&](const core::Vec3 &p_a, const core::Vec3 &p_b) { return away(p_a) < away(p_b); });
	return order;
}

std::optional<core::Vec3> vehicle_exit_point(const LevelVehicleKind &p_kind, uint8_t p_seat) {
	const std::vector<core::Vec3> order = vehicle_exit_order(p_kind, p_seat);
	if (order.empty()) {
		return std::nullopt;
	}
	return order.front();
}

sim::Vec3 vehicle_seat_point(const LevelVehicleKind &p_kind, uint8_t p_seat, const std::array<float, 4> &p_rotation,
		const sim::Vec3 &p_origin) {
	const core::Vec3 at = p_seat < p_kind.seat_defs.size() ? p_kind.seat_defs[p_seat].transform.trans : core::Vec3{};
	return sim::vehicles::hull_transform(p_rotation, p_origin).transform_point(at);
}

sim::Vec3 vehicle_body_origin(const sim::VehicleModel &p_model, const sim::VehicleBodyState &p_body) {
	const sim::Vec3 com = sim::vehicles::hull_transform(p_body.rotation, {}).transform_point(p_model.center_of_mass);
	return { p_body.com_position[0] - com[0], p_body.com_position[1] - com[1], p_body.com_position[2] - com[2] };
}

bool land_tracked(const sim::VehicleModel &p_model) {
	for (size_t i = 0; i < p_model.wheel_count; ++i) {
		if (p_model.wheels[i].track_steer != 0) {
			return true;
		}
	}
	return false;
}

namespace {

sim::vehicles::HealthZoneRule zone_rule(const core::gameplay::VehicleHealthZoneDef &p_zone) {
	sim::vehicles::HealthZoneRule z;
	z.max_health = std::max(p_zone.max_health, 0.0f);
	z.max_shield = std::max(p_zone.max_shield_health, 0.0f);
	z.min_damage_angle = p_zone.min_damage_angle;
	z.damage_angle_multiplier = p_zone.damage_angle_multiplier;
	z.use_damage_angle = p_zone.use_damage_angle;
	return z;
}

struct WeaponKey {
	std::string firing;
	float reload = 1;
	float overheat = 1;
	bool painter = false;
	bool operator==(const WeaponKey &) const = default;
};

uint16_t vehicle_weapon(const LevelDatabase &p_db, const sim::vehicles::ArmamentWeapon &p_weapon,
		const core::gameplay::LockingWeapon &p_painter, std::vector<WeaponKey> &r_keys, LevelVehicles &r_out) {
	const WeaponKey key{ p_weapon.firing, p_weapon.reload_time_multiplier, p_weapon.overheat_drop_multiplier,
		p_painter.present };
	const auto known = std::find(r_keys.begin(), r_keys.end(), key);
	if (known != r_keys.end()) {
		return uint16_t(known - r_keys.begin());
	}
	core::Result<core::gameplay::WeaponDef> def =
			core::gameplay::resolve_vehicle_weapon(p_db.level->db(), p_weapon.firing);
	if (!def) {
		r_out.notes.push_back("vehicle weapon " + p_weapon.firing + " not read: " + def.error().message);
		return kNoVehicleWeapon;
	}
	core::gameplay::FireFunction &fire = def->fire;
	fire.reload_time = sim::vehicles::vehicle_reload_seconds(fire.reload_time, key.reload);
	fire.reload_time_bullets_left = sim::vehicles::vehicle_reload_seconds(fire.reload_time_bullets_left, key.reload);
	fire.heat_drop_per_second = sim::vehicles::vehicle_heat_drop_per_second(fire.heat_drop_per_second, key.overheat);
	if (p_painter.present) {
		def->locking = p_painter;
	}
	r_keys.push_back(key);
	r_out.weapons.push_back(std::move(*def));
	return uint16_t(r_out.weapons.size() - 1);
}

}

sim::vehicles::VehicleDamageRule vehicle_damage_rule(const core::gameplay::VehicleDef &p_def) {
	sim::vehicles::VehicleDamageRule r;
	r.zones = { zone_rule(p_def.front), zone_rule(p_def.rear), zone_rule(p_def.left), zone_rule(p_def.right) };
	r.share_damage = p_def.health_zones_share_damage;
	r.angle_of_impact.enabled = p_def.angle_of_impact.enabled;
	r.angle_of_impact.zone12_degrees = p_def.angle_of_impact.zone12_delimiter;
	r.angle_of_impact.zone23_degrees = p_def.angle_of_impact.zone23_delimiter;
	r.angle_of_impact.multiplier = p_def.angle_of_impact.multiplier;
	r.armor_multiplier = p_def.armor_multiplier;
	r.disabled_threshold = p_def.disabled_damage_threshold;
	r.regeneration_delay = p_def.regeneration_delay * p_def.regeneration_delay_multiplier;
	r.regeneration_rate = p_def.regeneration_rate * p_def.regeneration_rate_multiplier;
	r.decay_delay = p_def.decay_delay;
	r.decay_rate = p_def.decay_rate;
	r.critical_damage_time = p_def.critical_damage_time;
	r.pre_explosion_time = p_def.pre_explosion_time;
	r.pre_destruction_threshold = p_def.pre_destruction_damage_threshold;
	r.upside_down_degrees = p_def.upside_down_angle;
	r.upside_down_damage = p_def.upside_down_damage;
	r.upside_down_delay = p_def.upside_down_damage_delay;
	r.water_damage = p_def.water_damage;
	r.water_damage_offset = p_def.water_damage_offset;
	r.below_water_delay = p_def.below_water_damage_delay;
	r.water_throw_out = p_def.throw_out_on_water_damage;
	return r;
}

core::Result<std::shared_ptr<const LevelVehicles>> load_level_vehicles(const LevelDatabase &p_db,
		const sim::VehicleTuning &p_tuning, const core::gameplay::LogicGraph *p_graph,
		const core::gameplay::ServerUnlockSettings &p_unlocks) {
	if (p_db.level == nullptr || p_db.world == nullptr) {
		return core::make_error("level vehicles: no level database");
	}
	core::Result<core::gameplay::UnlockGrants> grants = core::gameplay::read_unlock_grants(p_db.level->db(), p_unlocks);
	if (!grants) {
		return core::error_at("level vehicles", grants.error());
	}
	core::Result<std::vector<core::level::VehicleSpawnerDef>> spawners =
			core::level::read_vehicle_spawners(*p_db.world);
	if (!spawners) {
		return core::error_at("level vehicles", spawners.error());
	}
	auto out = std::make_shared<LevelVehicles>();
	out->tuning = p_tuning;
	out->unlocks = std::make_shared<const core::gameplay::UnlockGrants>(std::move(*grants));
	std::vector<std::string> refused;
	std::vector<WeaponKey> weapon_keys;
	for (const core::level::VehicleSpawnerDef &s : *spawners) {
		if (s.blueprint.empty() || std::find(refused.begin(), refused.end(), s.blueprint) != refused.end()) {
			continue;
		}
		auto kind = std::find_if(out->kinds.begin(), out->kinds.end(),
				[&](const LevelVehicleKind &k) { return k.blueprint == s.blueprint; });
		if (kind == out->kinds.end()) {
			core::Result<std::shared_ptr<const sim::VehicleModel>> model = sim::load_vehicle_model(
					p_db.level->db(), p_db.level->mount(), s.blueprint, p_tuning, nullptr, out->unlocks.get());
			if (!model) {
				out->notes.push_back("vehicle " + s.blueprint + " not drivable: " + model.error().message);
				refused.push_back(s.blueprint);
				continue;
			}
			core::Result<core::gameplay::VehicleDef> def =
					core::gameplay::read_vehicle_def(p_db.level->db(), s.blueprint, nullptr, out->unlocks.get());
			if (!def) {
				out->notes.push_back("vehicle " + s.blueprint + " has no seats: " + def.error().message);
				refused.push_back(s.blueprint);
				continue;
			}
			LevelVehicleKind k;
			k.blueprint = s.blueprint;
			k.mesh = def->mesh;
			k.model = *model;
			k.seats = uint8_t(std::min(def->seats.size(), net::kMaxVehicleSeats));
			k.seat_defs.assign(def->seats.begin(), def->seats.begin() + k.seats);
			k.exit_points = def->exit_points;
			k.component_meshes = def->component_meshes;
			k.component_mesh_turrets = def->component_mesh_turrets;
			k.skinned_meshes = def->skinned_meshes;
			k.part_turrets = def->part_turrets;
			k.unheld_parts = def->unheld_parts;
			k.camera_turret_switches = def->camera_turret_switches;
			for (size_t seat = 0; seat < k.seats; ++seat) {
				k.exposed[seat] = def->seats[seat].shows_soldier;
			}
			k.damage = vehicle_damage_rule(*def);
			k.box = sim::vehicles::chassis_box(**model);
			k.material = def->material;
			k.min_speed_for_mine = def->min_speed_for_mine_activation;
			k.warning_present = def->warning_present;
			k.warning_player_type = def->warning_player_type;
			k.run_over = { def->kill_soldier_collision_speed_threshold, def->ignore_soldier_collision_normal };
			k.lock.lockable = def->lockable;
			k.lock.radar = def->radar_signature;
			k.lock.heat = def->heat_signature;
			k.lock.time_multiplier = def->locking_time_multiplier;
			k.lock.never_report_empty = def->never_report_empty;
			k.explosion = def->explosion;
			k.explosion_effect = def->explosion_effect;
			k.disabled_input = def->disabled_input;
			k.damage_visuals = def->damage_visuals;
			k.hud = def->hud;
			k.weapons = def->weapons;
			k.name_sid = def->name_sid;
			k.default_team = uint8_t(std::clamp(def->default_team, 0, int(net::kMaxTeam)));
			k.reset_team_on_last_exit = def->reset_team_on_last_exit;
			k.max_players = def->max_players;
			k.minimap_icon = def->minimap_icon;
			k.interaction_offset = def->interaction_offset;
			k.item_hash = def->item_hash;
			for (const core::gameplay::VehicleRadarSweepDef &r : def->radar_sweeps) {
				if (r.seat >= int(k.seats) || !std::isfinite(r.radius) || r.radius < 0.0f ||
						!std::isfinite(r.interval) || r.interval < 0.0f || !std::isfinite(r.speed_threshold) ||
						!std::isfinite(r.mine_radius) || r.mine_radius < 0.0f ||
						!std::isfinite(r.mine_interval) || r.mine_interval < 0.0f) {
					continue;
				}
				if (r.radius <= 0.0f && !r.sweep_for_mines) {
					continue;
				}
				k.radar_sweeps.push_back(LevelRadarSweep{ int8_t(r.seat),
						sim::weapons::RadarSweepDef{ r.radius, sim::weapons::seconds_to_units(double(r.interval)),
								r.speed_threshold },
						r.sweep_for_mines, r.mine_radius, r.mine_interval });
			}
			if (core::Result<std::optional<sim::spotting::TargetDef>> t =
							sim::spotting::make_target_def(def->spotting_target)) {
				k.spot_target = *t;
			} else {
				out->notes.push_back("vehicle " + s.blueprint + " unspottable: " + t.error().message);
			}
			// INFERRED: a vehicle can be entered within the largest of its seats' EntryRadius from its centre.
			// Settle: a note on the use key's entry test.
			for (const core::gameplay::VehicleSeatDef &seat : def->seats) {
				k.entry_radius = std::max(k.entry_radius, std::isfinite(seat.entry_radius) ? seat.entry_radius : 0.0f);
			}
			core::Result<sim::vehicles::VehicleArmament> armament = sim::vehicles::build_vehicle_armament(*def);
			if (!armament) {
				out->notes.push_back("vehicle " + s.blueprint + " unarmed: " + armament.error().message);
			} else {
				for (const sim::vehicles::ArmamentWeapon &w : armament->weapons) {
					k.weapon_defs.push_back(vehicle_weapon(p_db, w,
							w.source < def->weapons.size() ? def->weapons[w.source].painter
														   : core::gameplay::LockingWeapon{},
							weapon_keys, *out));
				}
				k.armament = std::make_shared<const sim::vehicles::VehicleArmament>(std::move(*armament));
			}
			if (k.seats == 0) {
				out->notes.push_back("vehicle " + s.blueprint + " has no seats");
				refused.push_back(s.blueprint);
				continue;
			}
			out->kinds.push_back(std::move(k));
			kind = out->kinds.end() - 1;
		}
		LevelVehicleSpawner sp;
		sp.object = s.object;
		sp.kind = uint16_t(kind - out->kinds.begin());
		sp.placement = vehicle_spawn_placement(s.transform, kVehicleSpawnLift);
		sp.team = uint8_t(std::clamp(s.team, 0, int(net::kMaxTeam)));
		sp.set_team_on_spawn = s.set_team_on_spawn;
		sp.only_primary_entry = s.enter_restriction == kOnlyPrimaryEntry;
		sp.enabled = s.enabled;
		sp.auto_spawn = s.auto_spawn;
		if (p_graph != nullptr) {
			sp.logic_node = sim::logic::placed_logic_node(
					*p_graph, *p_db.world, s.object, core::gameplay::LogicTypeId::VehicleSpawn)
									.value_or(core::gameplay::kNoLogicIndex);
		}
		sp.initial_spawn_delay = std::max(s.initial_spawn_delay, 0.0f);
		sp.spawn_delay = std::max(s.spawn_delay, 0.0f);
		sp.apply_damage_to_abandoned = s.apply_damage_to_abandoned;
		sp.time_until_abandoned = std::max(s.time_until_abandoned, 0.0f);
		sp.time_until_abandoned_is_destroyed = std::max(s.time_until_abandoned_is_destroyed, 0.0f);
		sp.keep_alive_radius = std::max(s.keep_alive_radius, 0.0f);
		sp.respawn_range = std::max(s.respawn_range, 0.0f);
		sp.wreck_duration = std::max(s.wreck_duration, 0.0f);
		out->spawners.push_back(sp);
	}
	return std::shared_ptr<const LevelVehicles>(std::move(out));
}

}
