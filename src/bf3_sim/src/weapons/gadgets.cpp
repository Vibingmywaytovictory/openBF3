#include "bf3/sim/weapons/gadgets.h"

#include "bf3/core/ebx.h"
#include "bf3/core/gameplay/vehicle_def.h"
#include "bf3/core/gameplay/weapon_resolver.h"
#include "bf3/core/math.h"
#include "bf3/core/util/finite.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/static_world.h"
#include "bf3/sim/weapons/damage.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <utility>

namespace bf3::sim::weapons {

namespace {

core::Error gadget_error(std::string_view p_weapon, const std::string &p_what) {
	return core::make_error("gadget " + std::string(p_weapon) + ": " + p_what);
}

std::optional<float> f32_of(const core::EbxStruct &p_s, std::string_view p_field) {
	const std::optional<core::EbxValue> v = p_s.get(p_field);
	return v ? v->as_f32() : std::nullopt;
}

std::optional<bool> bool_of(const core::EbxStruct &p_s, std::string_view p_field) {
	const std::optional<core::EbxValue> v = p_s.get(p_field);
	return v ? v->as_bool() : std::nullopt;
}

std::optional<int32_t> i32_of(const core::EbxStruct &p_s, std::string_view p_field) {
	const std::optional<core::EbxValue> v = p_s.get(p_field);
	return v ? v->as_i32() : std::nullopt;
}

std::optional<core::EbxStruct> struct_of(const core::EbxStruct &p_s, std::string_view p_field) {
	const std::optional<core::EbxValue> v = p_s.get(p_field);
	return v ? v->as_struct() : std::nullopt;
}

bool finite_in(float p_v, float p_lo, float p_hi) {
	return std::isfinite(p_v) && p_v >= p_lo && p_v <= p_hi;
}

core::Result<core::EbxInstance> weapon_data(const core::EbxResolver &p_db, std::string_view p_weapon) {
	const core::EbxPartition *part = p_db.partition_by_name(p_weapon);
	if (part == nullptr) {
		return gadget_error(p_weapon, "no such partition");
	}
	const core::EbxInstance blueprint = part->primary();
	if (!blueprint.is_a("SoldierWeaponBlueprint")) {
		return gadget_error(p_weapon, "the primary instance is " + std::string(blueprint.type_name()));
	}
	const std::optional<core::EbxInstance> data = p_db.follow(blueprint.data(), "Object");
	if (!data || !data->is_a("SoldierWeaponData")) {
		return gadget_error(p_weapon, "no SoldierWeaponData");
	}
	return *data;
}

core::Result<core::EbxInstance> firing_function(const core::EbxResolver &p_db, std::string_view p_weapon) {
	core::Result<core::EbxInstance> data = weapon_data(p_db, p_weapon);
	if (!data) {
		return data.error();
	}
	const std::optional<core::EbxInstance> firing = p_db.follow(data->data(), "WeaponFiring");
	if (!firing || !firing->is_a("WeaponFiringData")) {
		return gadget_error(p_weapon, "no WeaponFiringData");
	}
	const std::optional<core::EbxInstance> fire = p_db.follow(firing->data(), "PrimaryFire");
	if (!fire || !fire->is_a("FiringFunctionData")) {
		return gadget_error(p_weapon, "no PrimaryFire FiringFunctionData");
	}
	return *fire;
}

core::Result<SupplyUnitDef> read_supply_unit(
		std::string_view p_weapon, const core::EbxStruct &p_supply, std::string_view p_unit) {
	const std::optional<core::EbxStruct> u = struct_of(p_supply, p_unit);
	if (!u) {
		return gadget_error(p_weapon, "SupplyData has no " + std::string(p_unit));
	}
	SupplyUnitDef d;
	const std::optional<float> radius = f32_of(*u, "Radius");
	const std::optional<float> inc = f32_of(*u, "SupplyIncSpeed");
	const std::optional<float> capacity = f32_of(*u, "SupplyPointsCapacity");
	const std::optional<float> refill = f32_of(*u, "SupplyPointsRefillSpeed");
	const std::optional<bool> infinite = bool_of(*u, "InfiniteCapacity");
	if (!radius || !inc || !capacity || !refill || !infinite) {
		return gadget_error(p_weapon, std::string(p_unit) + " misses a SupplyUnitSphereData field");
	}
	if (!finite_in(*radius, 0.0f, 100.0f) || !finite_in(*inc, 0.0f, 1000.0f) || !finite_in(*capacity, 0.0f, 1e6f) ||
			!finite_in(*refill, 0.0f, 1e6f)) {
		return gadget_error(p_weapon, std::string(p_unit) + " has a value out of range");
	}
	d.radius = *radius;
	d.inc_speed = *inc;
	d.capacity = *capacity;
	d.refill_speed = *refill;
	d.infinite = *infinite;
	return d;
}

bool has_mobile_spawn(const core::EbxResolver &p_db, const core::EbxInstance &p_projectile) {
	const std::optional<core::EbxInstance> vehicle = p_db.follow(p_projectile.data(), "Vehicle");
	return vehicle && !vehicle->partition().instances_of("MobileSpawnComponentData").empty();
}

std::optional<core::EbxInstance> laser_painter_of(const core::EbxResolver &p_db, const core::EbxInstance &p_vehicle) {
	for (const core::EbxInstance &w : p_vehicle.partition().instances_of("WeaponComponentData")) {
		const std::optional<core::EbxInstance> custom = p_db.follow(w.data(), "CustomWeaponType");
		if (custom && custom->is_a("LaserPainterData")) {
			return custom;
		}
	}
	return std::nullopt;
}

std::optional<core::EbxInstance> radar_sweep_of(const core::EbxInstance &p_vehicle) {
	for (const core::EbxInstance &s : p_vehicle.partition().instances_of("RadarSweepComponentData")) {
		const std::optional<bool> excluded = bool_of(s.data(), "Excluded");
		const std::optional<bool> controllables = bool_of(s.data(), "SweepForControllables");
		if (excluded == std::optional<bool>(false) && controllables == std::optional<bool>(true)) {
			return s;
		}
	}
	return std::nullopt;
}

core::Status read_placed_vehicle(
		const core::EbxResolver &p_db, std::string_view p_weapon, const core::EbxStruct &p_projectile, GadgetDef &r_g) {
	core::Result<core::EbxInstance> data = weapon_data(p_db, p_weapon);
	if (!data) {
		return data.error();
	}
	const std::optional<core::EbxInstance> custom = p_db.follow(data->data(), "CustomWeaponType");
	if (!custom || !custom->is_a("VehicleDeployWeaponData")) {
		return gadget_error(p_weapon, "a vehicle projectile with no VehicleDeployWeaponData");
	}
	const std::optional<float> ray = f32_of(custom->data(), "DeployAreaGroundRayLength");
	const std::optional<float> flat = f32_of(custom->data(), "DeployAreaGroundFlatness");
	const std::optional<int32_t> count = i32_of(p_projectile, "MaxCount");
	if (!ray || !flat || !count) {
		return gadget_error(p_weapon, "the deployed vehicle misses a field");
	}
	if (!finite_in(*ray, 0.0f, 100.0f) || !finite_in(*flat, 0.0f, 1.0f) || *count < 1 || *count > 255) {
		return gadget_error(p_weapon, "the deployed vehicle has a value out of range");
	}
	r_g.ground_ray_m = *ray;
	r_g.ground_flatness = *flat;
	r_g.max_count = uint8_t(*count);
	return core::Status::success();
}

core::Result<Vec3> painter_origin(
		const core::EbxResolver &p_db, std::string_view p_weapon, const core::EbxInstance &p_vehicle) {
	const std::optional<std::string_view> name = p_db.name_of(p_vehicle.partition().guid());
	if (!name) {
		return gadget_error(p_weapon, "the laser designator's vehicle partition has no name");
	}
	core::Result<core::gameplay::VehicleDef> v = core::gameplay::read_vehicle_def(p_db, *name);
	if (!v) {
		return gadget_error(p_weapon, v.error().message);
	}
	if (v->weapons.size() != 1) {
		return gadget_error(p_weapon,
				"the laser designator's vehicle has " + std::to_string(v->weapons.size()) + " weapons, not 1");
	}
	const core::gameplay::VehicleWeaponDef &w = v->weapons.front();
	Vec3 at = w.frame.trans;
	int turret = w.frame_turret;
	for (size_t guard = 0; turret >= 0 && size_t(turret) < v->turrets.size() && guard <= v->turrets.size(); ++guard) {
		at = v->turrets[size_t(turret)].frame.transform_point(at);
		turret = v->turrets[size_t(turret)].frame_turret;
	}
	if (turret >= 0 || !core::finite(at)) {
		return gadget_error(p_weapon, "the laser designator's turret chain does not end at the vehicle");
	}
	return at;
}

core::Status read_laser_painter(const core::EbxResolver &p_db, std::string_view p_weapon,
		const core::EbxInstance &p_vehicle, const core::EbxInstance &p_painter, GadgetDef &r_g) {
	core::Result<core::gameplay::LockingWeapon> locking = core::gameplay::read_locking_weapon_data(p_db, p_painter);
	if (!locking) {
		return gadget_error(p_weapon, locking.error().message);
	}
	core::Result<LockingSimDef> sim = make_locking_sim_def(*locking, p_weapon);
	if (!sim) {
		return sim.error();
	}
	if (!sim->painter || !sim->primary.present) {
		return gadget_error(p_weapon, "the LaserPainterData has no LockingController");
	}
	const std::optional<bool> always_active = bool_of(p_painter.data(), "IsAlwaysActive");
	if (!always_active) {
		return gadget_error(p_weapon, "the LaserPainterData has no IsAlwaysActive");
	}
	core::Result<Vec3> origin = painter_origin(p_db, p_weapon, p_vehicle);
	if (!origin) {
		return origin.error();
	}
	r_g.kind = GadgetKind::LaserDesignator;
	r_g.painter.controller = sim->primary;
	r_g.painter.painted_time = sim->painted_time;
	r_g.painter.origin = *origin;
	r_g.painter.always_active = *always_active;
	return core::Status::success();
}

core::Status read_radar_sweep(std::string_view p_weapon, const core::EbxInstance &p_sweep, GadgetDef &r_g) {
	const std::optional<float> radius = f32_of(p_sweep.data(), "ControllableSweepRadius");
	const std::optional<float> interval = f32_of(p_sweep.data(), "ControllableSweepInterval");
	const std::optional<float> speed = f32_of(p_sweep.data(), "ControllableSpeedThreshold");
	if (!radius || !interval || !speed) {
		return gadget_error(p_weapon, "RadarSweepComponentData misses a field");
	}
	if (!finite_in(*radius, 0.0f, 1000.0f) || !finite_in(*interval, kTickSeconds, 3600.0f) ||
			!finite_in(*speed, 0.0f, 1000.0f)) {
		return gadget_error(p_weapon, "RadarSweepComponentData has a value out of range");
	}
	r_g.kind = GadgetKind::RadarSweep;
	r_g.sweep.radius = *radius;
	r_g.sweep.interval = seconds_to_units(double(*interval));
	r_g.sweep.speed_threshold = *speed;
	return core::Status::success();
}

core::Result<GadgetDef> read_explosion_pack(std::string_view p_weapon, const core::EbxStruct &p_p, GadgetDef p_g) {
	const std::optional<core::EbxStruct> soldier = struct_of(p_p, "SoldierDetonationData");
	if (!soldier) {
		return gadget_error(p_weapon, "ExplosionPackEntityData has no SoldierDetonationData");
	}
	const std::optional<bool> remote = bool_of(p_p, "HasRemoteDetonator");
	const std::optional<bool> vehicle = bool_of(p_p, "HasVehicleDetonation");
	const std::optional<float> vehicle_radius = f32_of(p_p, "VehicleDetonationRadius");
	const std::optional<float> vehicle_delay = f32_of(p_p, "VehicleDetonationActivationDelay");
	const std::optional<bool> on_soldiers = bool_of(*soldier, "HasSoldierDetonation");
	const std::optional<float> soldier_radius = f32_of(*soldier, "Radius");
	const std::optional<float> angle = f32_of(*soldier, "Angle");
	const std::optional<float> min_speed = f32_of(*soldier, "MinSpeedForActivation");
	const std::optional<float> soldier_delay = f32_of(*soldier, "SoldierDetonationActivationDelay");
	const std::optional<bool> use_angle = bool_of(*soldier, "UseAngle");
	const std::optional<int32_t> count = i32_of(p_p, "MaxCount");
	const std::optional<float> incline = f32_of(p_p, "MaxAttachableInclination");
	const std::optional<float> health = f32_of(p_p, "Health");
	const std::optional<bool> destructible = bool_of(p_p, "IsDestructible");
	const std::optional<bool> explosion = bool_of(p_p, "ReceivesExplosionDamage");
	const std::optional<float> ttl = f32_of(p_p, "TimeToLive");
	const std::optional<float> ttl_gone = f32_of(p_p, "TimeToLiveOnPlayerDeath");
	if (!remote || !vehicle || !vehicle_radius || !vehicle_delay || !on_soldiers || !soldier_radius || !angle ||
			!min_speed || !soldier_delay || !use_angle || !count || !incline || !health || !destructible ||
			!explosion || !ttl || !ttl_gone) {
		return gadget_error(p_weapon, "ExplosionPackEntityData misses a field");
	}
	if (!finite_in(*vehicle_radius, 0.0f, 100.0f) || !finite_in(*vehicle_delay, 0.0f, 3600.0f) ||
			!finite_in(*soldier_radius, 0.0f, 100.0f) || !finite_in(*angle, 0.0f, 180.0f) ||
			!finite_in(*min_speed, 0.0f, 1000.0f) || !finite_in(*soldier_delay, 0.0f, 3600.0f) || *count < 1 ||
			*count > 255 || !finite_in(*incline, 0.0f, 180.0f) || !finite_in(*health, 0.0f, 1e6f) ||
			!finite_in(*ttl, 0.0f, 86400.0f) || !finite_in(*ttl_gone, 0.0f, 86400.0f)) {
		return gadget_error(p_weapon, "ExplosionPackEntityData has a value out of range");
	}
	p_g.kind = GadgetKind::ExplosionPack;
	p_g.pack.remote_detonator = *remote;
	p_g.pack.vehicle_detonation = *vehicle;
	p_g.pack.vehicle_radius = *vehicle_radius;
	p_g.pack.vehicle_delay_s = *vehicle_delay;
	p_g.pack.soldier_detonation = *on_soldiers;
	p_g.pack.soldier_radius = *soldier_radius;
	p_g.pack.soldier_angle_deg = *angle;
	p_g.pack.soldier_min_speed = *min_speed;
	p_g.pack.soldier_delay_s = *soldier_delay;
	p_g.pack.use_angle = *use_angle;
	p_g.max_count = uint8_t(*count);
	p_g.max_attach_inclination_deg = *incline;
	p_g.health = *health;
	p_g.destructible = *destructible;
	p_g.receives_explosion_damage = *explosion;
	p_g.time_to_live_s = *ttl;
	p_g.time_to_live_on_owner_gone_s = *ttl_gone;
	return p_g;
}
}

const char *gadget_kind_name(GadgetKind p_kind) {
	switch (p_kind) {
		case GadgetKind::None:
			return "none";
		case GadgetKind::Supply:
			return "supply";
		case GadgetKind::SpawnBeacon:
			return "spawn beacon";
		case GadgetKind::ExplosionPack:
			return "explosion pack";
		case GadgetKind::LaserDesignator:
			return "laser designator";
		case GadgetKind::RadarSweep:
			return "radar sweep";
	}
	return "?";
}

bool placed_on_ground(GadgetKind p_kind) {
	return p_kind == GadgetKind::SpawnBeacon || p_kind == GadgetKind::LaserDesignator ||
			p_kind == GadgetKind::RadarSweep;
}

core::Result<AmmoPickupDef> read_ammo_pickup(const core::EbxResolver &p_db, std::string_view p_weapon) {
	core::Result<core::EbxInstance> fire = firing_function(p_db, p_weapon);
	if (!fire) {
		return fire.error();
	}
	const std::optional<core::EbxStruct> ammo = struct_of(fire->data(), "Ammo");
	if (!ammo) {
		return gadget_error(p_weapon, "FiringFunctionData has no Ammo");
	}
	const std::optional<int32_t> amount = i32_of(*ammo, "AmmoBagPickupAmount");
	const std::optional<float> multiplier = f32_of(*ammo, "AmmoBagPickupDelayMultiplier");
	const std::optional<bool> replenish = bool_of(*ammo, "AutoReplenishMagazine");
	const std::optional<float> delay = f32_of(*ammo, "AutoReplenishDelay");
	if (!amount || !multiplier || !replenish || !delay) {
		return gadget_error(p_weapon, "AmmoConfigData misses a pickup field");
	}
	if (*amount < -1 || *amount > 10000 || !finite_in(*multiplier, 0.0f, 1000.0f) ||
			!finite_in(*delay, 0.0f, 3600.0f)) {
		return gadget_error(p_weapon, "AmmoConfigData has a pickup value out of range");
	}
	AmmoPickupDef d;
	d.amount = *amount;
	d.delay_multiplier = *multiplier;
	d.auto_replenish = *replenish;
	d.auto_replenish_delay = *delay;
	return d;
}

core::Result<GadgetDef> read_gadget_def(const core::EbxResolver &p_db, std::string_view p_weapon) {
	core::Result<core::EbxInstance> fire = firing_function(p_db, p_weapon);
	if (!fire) {
		return fire.error();
	}
	GadgetDef g;
	g.weapon = std::string(p_weapon);
	const std::optional<core::EbxStruct> shot = struct_of(fire->data(), "Shot");
	if (!shot) {
		return gadget_error(p_weapon, "FiringFunctionData has no Shot");
	}
	const std::optional<core::EbxInstance> projectile = p_db.follow(*shot, "ProjectileData");
	if (!projectile) {
		return g;
	}
	g.projectile_type = std::string(projectile->type_name());
	const core::EbxStruct p = projectile->data();
	if (projectile->is_a("SupplySphereEntityData")) {
		const std::optional<core::EbxStruct> supply = struct_of(p, "SupplyData");
		if (!supply) {
			return gadget_error(p_weapon, "SupplySphereEntityData has no SupplyData");
		}
		core::Result<SupplyUnitDef> healing = read_supply_unit(p_weapon, *supply, "Healing");
		if (!healing) {
			return healing.error();
		}
		core::Result<SupplyUnitDef> ammo = read_supply_unit(p_weapon, *supply, "Ammo");
		if (!ammo) {
			return ammo.error();
		}
		const std::optional<bool> team = bool_of(*supply, "TeamSpecific");
		const std::optional<bool> self = bool_of(*supply, "ExcludeSelf");
		const std::optional<bool> soldiers = bool_of(*supply, "SupplySoldiers");
		const std::optional<int32_t> count = i32_of(p, "MaxCount");
		const std::optional<float> incline = f32_of(p, "MaxAttachableInclination");
		const std::optional<float> health = f32_of(p, "Health");
		const std::optional<bool> destructible = bool_of(p, "IsDestructible");
		const std::optional<bool> explosion = bool_of(p, "ReceivesExplosionDamage");
		const std::optional<float> ttl = f32_of(p, "TimeToLive");
		const std::optional<float> ttl_gone = f32_of(p, "TimeToLiveOnPlayerDeath");
		if (!team || !self || !soldiers || !count || !incline || !health || !destructible || !explosion || !ttl ||
				!ttl_gone) {
			return gadget_error(p_weapon, "SupplySphereEntityData misses a field");
		}
		if (*count < 1 || *count > 255 || !finite_in(*incline, 0.0f, 90.0f) || !finite_in(*health, 0.0f, 1e6f) ||
				!finite_in(*ttl, 0.0f, 86400.0f) || !finite_in(*ttl_gone, 0.0f, 86400.0f)) {
			return gadget_error(p_weapon, "SupplySphereEntityData has a value out of range");
		}
		g.kind = GadgetKind::Supply;
		g.healing = *healing;
		g.ammo = *ammo;
		g.team_specific = *team;
		g.exclude_self = *self;
		g.supply_soldiers = *soldiers;
		g.max_count = uint8_t(*count);
		g.max_attach_inclination_deg = *incline;
		g.health = *health;
		g.destructible = *destructible;
		g.receives_explosion_damage = *explosion;
		g.time_to_live_s = *ttl;
		g.time_to_live_on_owner_gone_s = *ttl_gone;
		return g;
	}
	if (projectile->is_a("VehicleProjectileEntityData")) {
		const std::optional<core::EbxInstance> vehicle = p_db.follow(p, "Vehicle");
		if (!vehicle) {
			return g;
		}
		const std::optional<core::EbxInstance> painter = laser_painter_of(p_db, *vehicle);
		const std::optional<core::EbxInstance> sweep = radar_sweep_of(*vehicle);
		const bool beacon = has_mobile_spawn(p_db, *projectile);
		if (!beacon && !painter && !sweep) {
			return g;
		}
		BF3_TRY(read_placed_vehicle(p_db, p_weapon, p, g));
		if (beacon) {
			g.kind = GadgetKind::SpawnBeacon;
		} else if (painter) {
			BF3_TRY(read_laser_painter(p_db, p_weapon, *vehicle, *painter, g));
		} else {
			BF3_TRY(read_radar_sweep(p_weapon, *sweep, g));
		}
		return g;
	}
	if (projectile->is_a("ExplosionPackEntityData")) {
		return read_explosion_pack(p_weapon, p, std::move(g));
	}
	return g;
}

// INFERRED: a shot's launch vector is in the aim frame (z along the aim, y from world up, x across).
// Settle: a note on the ShotConfigData velocity frame.
Vec3 shot_frame_vector(const Vec3 &p_direction, const Vec3 &p_local) {
	const Vec3 forward = core::vec::normalize_or(p_direction, Vec3{ 0.0f, 0.0f, 1.0f });
	const Vec3 right =
			core::vec::normalize_or(core::vec::cross(Vec3{ 0.0f, 1.0f, 0.0f }, forward), Vec3{ 1.0f, 0.0f, 0.0f });
	const Vec3 up = core::vec::cross(forward, right);
	Vec3 out{};
	for (size_t i = 0; i < 3; ++i) {
		out[i] = right[i] * p_local[0] + up[i] * p_local[1] + forward[i] * p_local[2];
	}
	return out;
}

GadgetField::GadgetField(std::vector<GadgetDef> p_defs) : defs_(std::move(p_defs)) {}

const GadgetDef *GadgetField::gadget_of(uint16_t p_def) const {
	if (p_def == kNoWeapon) {
		return nullptr;
	}
	for (const GadgetDef &g : defs_) {
		if (g.def == p_def && g.kind != GadgetKind::None) {
			return &g;
		}
	}
	return nullptr;
}

const Deployable *GadgetField::find(uint16_t p_id) const {
	for (const Deployable &d : live_) {
		if (d.id == p_id) {
			return &d;
		}
	}
	return nullptr;
}

uint16_t GadgetField::next_id() {
	for (;;) {
		const uint16_t id = next_id_;
		next_id_ = uint16_t(next_id_ == 0xFFFEu ? 1u : next_id_ + 1u);
		if (find(id) == nullptr) {
			return id;
		}
	}
}

void GadgetField::erase_at(size_t p_index) {
	live_.erase(live_.begin() + std::ptrdiff_t(p_index));
	++stats_.removed;
	++revision_;
}

DeployOutcome GadgetField::deploy(const GadgetThrow &p_throw, const CollisionWorld *p_world, uint16_t *r_id) {
	const GadgetDef *g = gadget_of(p_throw.def);
	if (g == nullptr || !core::finite(p_throw.origin) || !core::finite(p_throw.direction)) {
		return DeployOutcome::NotGadget;
	}
	Deployable d;
	d.def = p_throw.def;
	d.gadget = uint8_t(g - defs_.data());
	d.owner = p_throw.owner;
	d.team = p_throw.team;
	d.deployed = p_throw.tick;
	d.position = p_throw.origin;
	d.healing_points = g->healing.capacity;
	d.ammo_points = g->ammo.capacity;
	d.health = g->health;
	// INFERRED: placed where a DeployAreaGroundRayLength ray down from the shot origin meets ground at least
	// DeployAreaGroundFlatness up, else refused and the round spent. Settle: a note on VehicleDeployWeaponData.
	if (placed_on_ground(g->kind)) {
		StaticHit hit;
		if (p_world == nullptr ||
				!p_world->ray(d.position, Vec3{ 0.0f, -g->ground_ray_m, 0.0f }, query_mask::kProjectile, &hit)) {
			++stats_.no_ground;
			return DeployOutcome::NoGround;
		}
		if (hit.normal[1] < g->ground_flatness) {
			++stats_.steep;
			return DeployOutcome::Steep;
		}
		d.position = hit.position;
		d.resting = true;
		if (g->kind != GadgetKind::SpawnBeacon) {
			d.normal = hit.normal;
			d.facing = core::vec::normalize_or(
					Vec3{ p_throw.direction[0], 0.0f, p_throw.direction[2] }, Vec3{ 0.0f, 0.0f, 1.0f });
		}
	} else {
		d.velocity = shot_frame_vector(p_throw.direction, p_throw.launch_velocity);
		d.facing = core::vec::normalize_or(
				Vec3{ p_throw.direction[0], 0.0f, p_throw.direction[2] }, Vec3{ 0.0f, 0.0f, 1.0f });
	}
	if (live_.size() >= kMaxDeployables) {
		++stats_.full;
		return DeployOutcome::Full;
	}
	size_t owned = 0;
	for (const Deployable &o : live_) {
		owned += o.owner == d.owner && o.def == d.def && !o.owner_left ? 1u : 0u;
	}
	// STAND-IN: past MaxCount per owner and def the oldest goes. Settle: a note on the gadget MaxCount rule.
	for (size_t i = 0; owned >= g->max_count && i < live_.size();) {
		if (live_[i].owner == d.owner && live_[i].def == d.def && !live_[i].owner_left) {
			erase_at(i);
			--owned;
			++stats_.replaced;
		} else {
			++i;
		}
	}
	d.id = next_id();
	live_.push_back(d);
	++revision_;
	if (r_id != nullptr) {
		*r_id = d.id;
	}
	if (d.resting) {
		++stats_.placed;
		return DeployOutcome::Placed;
	}
	++stats_.thrown;
	return DeployOutcome::Thrown;
}

void GadgetField::step(const CollisionWorld &p_world) {
	for (size_t i = 0; i < live_.size();) {
		Deployable &d = live_[i];
		if (d.resting) {
			++i;
			continue;
		}
		const GadgetDef &g = defs_[d.gadget];
		const float attach_cos = std::cos(g.max_attach_inclination_deg * std::numbers::pi_v<float> / 180.0f);
		const float dt = kTickSeconds;
		const Vec3 next{ d.position[0] + d.velocity[0] * dt,
			d.position[1] + d.velocity[1] * dt - 0.5f * kGadgetGravity * dt * dt, d.position[2] + d.velocity[2] * dt };
		const Vec3 delta{ next[0] - d.position[0], next[1] - d.position[1], next[2] - d.position[2] };
		d.velocity[1] -= kGadgetGravity * dt;
		StaticHit hit;
		if (p_world.ray(d.position, delta, query_mask::kProjectile, &hit)) {
			// STAND-IN: a bag rests on a contact within MaxAttachableInclination of up and slides on a steeper one.
			// Settle: a note on the bag's landing (R3-A8 found no caller of the inclination test).
			if (hit.normal[1] >= attach_cos) {
				d.position = hit.position;
				d.normal = hit.normal;
				d.velocity = {};
				d.resting = true;
				++stats_.landed;
				++revision_;
			} else {
				d.position = core::vec::add(hit.position, core::vec::scale(hit.normal, kGadgetSlideLift));
				d.velocity = core::vec::sub(
						d.velocity, core::vec::scale(hit.normal, core::vec::dot(d.velocity, hit.normal)));
				++stats_.slides;
			}
		} else {
			d.position = next;
		}
		d.flight = d.resting ? d.flight : uint16_t(std::min<uint32_t>(d.flight + 1u, 0xFFFFu));
		++i;
	}
	for (size_t i = 0; i < live_.size();) {
		const Deployable &d = live_[i];
		if (!d.resting && (!core::finite(d.position) || d.flight >= kGadgetFlightTicks)) {
			++stats_.lost;
			erase_at(i);
		} else {
			++i;
		}
	}
}

// SOURCE: notes R3-E3 A2 3 (within Radius, SupplySoldiers, the TeamSpecific and ExcludeSelf filters).
// INFERRED: the receiver's feet stand for its bounding position. Settle: a note on the candidate's position.
bool supplies(const GadgetDef &p_gadget, const Deployable &p_bag, const SupplyReceiver &p_receiver, bool p_healing) {
	const SupplyUnitDef &u = p_healing ? p_gadget.healing : p_gadget.ammo;
	const float points = p_healing ? p_bag.healing_points : p_bag.ammo_points;
	return p_gadget.kind == GadgetKind::Supply && p_bag.resting && p_gadget.supply_soldiers && u.active() &&
			!(p_gadget.team_specific && p_bag.team != p_receiver.team) &&
			!(p_gadget.exclude_self && !p_bag.owner_gone && p_bag.owner == p_receiver.slot) &&
			(u.infinite || points > 0.0f) &&
			core::vec::length(core::vec::sub(p_bag.position, p_receiver.position)) <= u.radius;
}

void GadgetField::supply(
		std::span<const SupplyReceiver> p_receivers, float p_seconds, std::span<SupplyGrant> r_grants) {
	const size_t n = std::min(p_receivers.size(), r_grants.size());
	for (size_t i = 0; i < n; ++i) {
		r_grants[i] = SupplyGrant();
	}
	if (!(p_seconds > 0.0f) || !std::isfinite(p_seconds)) {
		return;
	}
	// SOURCE: notes R3-E3 A2 1 (points refill at SupplyPointsRefillSpeed up to SupplyPointsCapacity).
	for (Deployable &d : live_) {
		const GadgetDef &g = defs_[d.gadget];
		for (SupplyUnitDef const *u : { &g.healing, &g.ammo }) {
			float &points = u == &g.healing ? d.healing_points : d.ammo_points;
			if (!u->infinite && u->refill_speed > 0.0f) {
				points = std::min(u->capacity, points + u->refill_speed * p_seconds);
			}
		}
	}
	for (size_t i = 0; i < n; ++i) {
		const SupplyReceiver &r = p_receivers[i];
		if (!r.alive || !core::finite(r.position)) {
			continue;
		}
		// STAND-IN: one bag, the highest SupplyIncSpeed, serves a receiver and spends what it gives, where R3-E3 A2 runs
		// every sphere and spends 1 point a pickup. Settle: R3-E3 A2 per sphere.
		for (const bool healing : { true, false }) {
			Deployable *best = nullptr;
			float best_rate = 0;
			for (Deployable &d : live_) {
				const GadgetDef &g = defs_[d.gadget];
				const SupplyUnitDef &u = healing ? g.healing : g.ammo;
				if (!supplies(g, d, r, healing)) {
					continue;
				}
				if (u.inc_speed > best_rate) {
					best_rate = u.inc_speed;
					best = &d;
				}
			}
			if (best == nullptr) {
				continue;
			}
			const GadgetDef &g = defs_[best->gadget];
			const SupplyUnitDef &u = healing ? g.healing : g.ammo;
			float amount = best_rate * p_seconds;
			if (!u.infinite) {
				float &points = healing ? best->healing_points : best->ammo_points;
				amount = std::min(amount, points);
				points -= amount;
			}
			(healing ? r_grants[i].health : r_grants[i].ammo) += amount;
		}
	}
}

size_t GadgetField::remove_owner(uint8_t p_owner) {
	size_t removed = 0;
	for (size_t i = 0; i < live_.size();) {
		if (live_[i].owner == p_owner && !live_[i].owner_gone) {
			erase_at(i);
			++removed;
		} else {
			++i;
		}
	}
	return removed;
}

size_t GadgetField::owner_gone(uint8_t p_owner, Tick p_tick) {
	size_t removed = 0;
	for (size_t i = 0; i < live_.size();) {
		Deployable &d = live_[i];
		if (d.owner != p_owner) {
			++i;
		} else if (d.owner_gone) {
			d.owner_left = true;
			++i;
		// INFERRED: a leaving owner's beacon, SOFLAM, T-UGS and MAV go at once. Settle: a note on placed vehicles' owner.
		} else if (placed_on_ground(defs_[d.gadget].kind)) {
			erase_at(i);
			++removed;
		} else {
			d.owner_gone = true;
			d.owner_left = true;
			d.owner_gone_tick = p_tick;
			++stats_.orphaned;
			++i;
		}
	}
	return removed;
}

// INFERRED: a death leaves the owner no longer valid, so his packs orphan and a revive does not give them
// back. Settle: a note on the pack owner's validity after a death (R2-G4 C).
size_t GadgetField::orphan_packs(uint8_t p_owner, Tick p_tick) {
	size_t orphaned = 0;
	for (Deployable &d : live_) {
		if (d.owner == p_owner && !d.owner_gone && defs_[d.gadget].kind == GadgetKind::ExplosionPack) {
			d.owner_gone = true;
			d.owner_gone_tick = p_tick;
			++stats_.orphaned;
			++orphaned;
		}
	}
	return orphaned;
}

// SOURCE: notes R2-G4 C (TimeToLiveOnPlayerDeath counted from the owner's loss, 0 never expires).
// INFERRED: a TimeToLive of 0 never expires and an expired gadget goes without detonating. Settle: R2-G4 C.
size_t GadgetField::expire(Tick p_tick) {
	size_t expired = 0;
	for (size_t i = 0; i < live_.size();) {
		const Deployable &d = live_[i];
		const GadgetDef &g = defs_[d.gadget];
		const bool aged = g.time_to_live_s > 0.0f && float(p_tick - d.deployed) * kTickSeconds > g.time_to_live_s;
		const bool orphaned = d.owner_gone && g.time_to_live_on_owner_gone_s > 0.0f &&
				float(p_tick - d.owner_gone_tick) * kTickSeconds > g.time_to_live_on_owner_gone_s;
		if (p_tick >= d.deployed && (aged || orphaned)) {
			erase_at(i);
			++stats_.expired;
			++expired;
		} else {
			++i;
		}
	}
	return expired;
}

// SOURCE: notes R2-G4 C damage (IsDestructible and, for a blast, ReceivesExplosionDamage; a pack at 0 detonates).
bool GadgetField::damage(uint16_t p_id, float p_amount, bool p_explosion) {
	for (size_t i = 0; i < live_.size(); ++i) {
		Deployable &d = live_[i];
		if (d.id != p_id) {
			continue;
		}
		const GadgetDef &g = defs_[d.gadget];
		if (!g.destructible || (p_explosion && !g.receives_explosion_damage) || !(p_amount > 0.0f) ||
				!std::isfinite(p_amount)) {
			return false;
		}
		if (d.detonating) {
			return false;
		}
		d.health -= p_amount;
		++stats_.damaged;
		if (d.health > 0.0f) {
			return false;
		}
		++stats_.destroyed;
		if (g.kind == GadgetKind::ExplosionPack) {
			d.detonating = true;
		} else {
			erase_at(i);
		}
		return true;
	}
	return false;
}

size_t GadgetField::blast(const ExplosionSimDef &p_explosion, BlastFalloff p_falloff, const Vec3 &p_at,
		const Vec3 &p_normal, const CollisionWorld *p_occluders, uint8_t p_spared_team) {
	if (!p_explosion.present || !core::finite(p_at)) {
		return 0;
	}
	const Vec3 eye = core::vec::add(p_at, core::vec::scale(p_normal, kBlastEyeLift));
	std::vector<std::pair<uint16_t, float>> hits;
	for (const Deployable &d : live_) {
		if (p_spared_team != 0 && d.team == p_spared_team) {
			continue;
		}
		const float amount =
				float(blast_damage(p_explosion, core::vec::length(core::vec::sub(d.position, p_at)), p_falloff));
		if (!(amount > 0.0f)) {
			continue;
		}
		const Vec3 centre = core::vec::add(d.position, Vec3{ 0.0f, kGadgetSlideLift, 0.0f });
		if (p_occluders != nullptr && !p_explosion.disable_occlusion &&
				p_occluders->ray(eye, core::vec::sub(centre, eye), query_mask::kCollision, nullptr)) {
			continue;
		}
		hits.emplace_back(d.id, amount);
	}
	size_t destroyed = 0;
	for (const auto &[id, amount] : hits) {
		destroyed += damage(id, amount, true) ? 1u : 0u;
	}
	return destroyed;
}

// SOURCE: notes R2-G4 C claymore (owner's team skipped, speed > MinSpeedForActivation, Angle a half-angle about
// the facing with y zeroed).
// INFERRED: the facing axis has y zeroed (the R2-G4 checker leaves it unconfirmed). Settle: R2-G4 C.
bool soldier_trips(const ExplosionPackDef &p_pack, const Deployable &p_mine, const PackSoldier &p_soldier) {
	if (p_soldier.team == p_mine.team || !(p_soldier.speed > p_pack.soldier_min_speed)) {
		return false;
	}
	const Vec3 offset = core::vec::sub(p_soldier.position, p_mine.position);
	const float distance = core::vec::length(offset);
	if (!(distance <= p_pack.soldier_radius)) {
		return false;
	}
	if (!p_pack.use_angle || distance < kPackCloseTrigger) {
		return true;
	}
	const Vec3 axis =
			core::vec::normalize_or(Vec3{ p_mine.facing[0], 0.0f, p_mine.facing[2] }, Vec3{ 0.0f, 0.0f, 1.0f });
	const float cosine = std::clamp(core::vec::dot(core::vec::scale(offset, 1.0f / distance), axis), -1.0f, 1.0f);
	return std::acos(cosine) < p_pack.soldier_angle_deg * std::numbers::pi_v<float> / 180.0f;
}

// SOURCE: notes R2-G4 C AT mine (driver of the mine's team skipped, box centre within VehicleDetonationRadius,
// faster than MinSpeedForMineActivation, moving toward the mine).
bool vehicle_trips(const ExplosionPackDef &p_pack, const Deployable &p_mine, const PackVehicle &p_vehicle) {
	if (p_vehicle.driver_team != 0 && p_vehicle.driver_team == p_mine.team) {
		return false;
	}
	if (!(core::vec::length(core::vec::sub(p_mine.position, p_vehicle.centre)) <= p_pack.vehicle_radius)) {
		return false;
	}
	const float speed = core::vec::length(p_vehicle.velocity);
	if (!(speed > p_vehicle.min_speed_for_mine)) {
		return false;
	}
	const Vec3 toward = core::vec::normalize_or(core::vec::sub(p_mine.position, p_vehicle.position), Vec3{});
	return core::vec::dot(core::vec::scale(p_vehicle.velocity, 1.0f / speed), toward) > 0.0f;
}

void GadgetField::arm_packs(
		std::span<const PackSoldier> p_soldiers, std::span<const PackVehicle> p_vehicles, float p_dt) {
	for (Deployable &d : live_) {
		const GadgetDef &g = defs_[d.gadget];
		if (g.kind != GadgetKind::ExplosionPack || !d.resting || d.detonating) {
			continue;
		}
		d.armed_s += p_dt;
		d.vehicle_check_s += p_dt;
		d.soldier_check_s += p_dt;
		const ExplosionPackDef &k = g.pack;
		if (double(d.vehicle_check_s) > kPackCheckInterval) {
			d.vehicle_check_s = 0.0f;
			if (k.vehicle_detonation && k.vehicle_delay_s < d.armed_s && k.vehicle_radius > 0.0f) {
				for (const PackVehicle &v : p_vehicles) {
					if (vehicle_trips(k, d, v)) {
						d.detonating = true;
						++stats_.vehicle_trips;
						break;
					}
				}
			}
		}
		if (double(d.soldier_check_s) > kPackCheckInterval) {
			d.soldier_check_s = 0.0f;
			if (!d.detonating && k.soldier_detonation && k.soldier_delay_s < d.armed_s && k.soldier_radius > 0.0f) {
				for (const PackSoldier &s : p_soldiers) {
					if (soldier_trips(k, d, s)) {
						d.detonating = true;
						++stats_.soldier_trips;
						break;
					}
				}
			}
		}
	}
}

size_t GadgetField::remote_detonate(uint8_t p_owner, uint16_t p_def) {
	size_t n = 0;
	for (Deployable &d : live_) {
		const GadgetDef &g = defs_[d.gadget];
		if (g.kind == GadgetKind::ExplosionPack && g.pack.remote_detonator && d.def == p_def && d.owner == p_owner &&
				!d.owner_gone && !d.detonating) {
			d.detonating = true;
			++n;
		}
	}
	stats_.remote += n;
	return n;
}

std::vector<Deployable> GadgetField::take_detonating() {
	std::vector<Deployable> out;
	for (size_t i = 0; i < live_.size();) {
		if (live_[i].detonating) {
			out.push_back(live_[i]);
			erase_at(i);
			++stats_.detonated;
		} else {
			++i;
		}
	}
	return out;
}

bool GadgetField::remove(uint16_t p_id) {
	for (size_t i = 0; i < live_.size(); ++i) {
		if (live_[i].id == p_id) {
			erase_at(i);
			return true;
		}
	}
	return false;
}

void GadgetField::clear() {
	if (!live_.empty()) {
		stats_.removed += live_.size();
		live_.clear();
		++revision_;
	}
}

LockAim painter_aim(const LaserPainterDef &p_painter, const Deployable &p_designator) {
	LockAim aim;
	aim.origin = core::vec::add(p_designator.position, shot_frame_vector(p_designator.facing, p_painter.origin));
	aim.forward = core::vec::normalize_or(p_designator.facing, Vec3{ 0.0f, 0.0f, 1.0f });
	aim.team = p_designator.team;
	aim.zoom = 0;
	return aim;
}

void LaserPainters::step(std::span<const GadgetDef> p_defs, std::span<const Deployable> p_live,
		std::span<const LockCandidate> p_candidates, const CollisionWorld *p_world, SimTime p_now,
		LockStepStats *r_stats) {
	step(p_defs, p_live, {}, p_candidates, p_world, p_now, r_stats);
}

// SOURCE: notes R2-G4 B laser and R12-U-seat B1 (a painter holding a lock paints its vehicle for TimeObjectIsPainted,
// renewed while the lock holds).
// INFERRED: only an IsAlwaysActive designator steps, from its placed facing. Settle: a note on the SOFLAM's operator.
void LaserPainters::step(std::span<const GadgetDef> p_defs, std::span<const Deployable> p_live,
		std::span<const PainterSource> p_seats, std::span<const LockCandidate> p_candidates,
		const CollisionWorld *p_world, SimTime p_now, LockStepStats *r_stats) {
	sources_.clear();
	for (const Deployable &d : p_live) {
		if (d.gadget >= p_defs.size() || p_defs[d.gadget].kind != GadgetKind::LaserDesignator || !d.resting ||
				!p_defs[d.gadget].painter.always_active) {
			continue;
		}
		const LaserPainterDef &painter = p_defs[d.gadget].painter;
		sources_.push_back(PainterSource{ d.id, painter, painter_aim(painter, d) });
	}
	sources_.insert(sources_.end(), p_seats.begin(), p_seats.end());
	std::erase_if(designators_, [&](const Designator &p_d) {
		return std::none_of(
				sources_.begin(), sources_.end(), [&](const PainterSource &p_s) { return p_s.key == p_d.id; });
	});
	for (const PainterSource &source : sources_) {
		const LaserPainterDef &painter = source.painter;
		auto it = std::find_if(
				designators_.begin(), designators_.end(), [&](const Designator &p_d) { return p_d.id == source.key; });
		if (it == designators_.end()) {
			designators_.push_back(Designator{ source.key, LockState() });
			it = designators_.end() - 1;
		}
		step_lock(painter.controller, it->lock, source.aim, kTimeUnitsPerTick, p_candidates, p_world, r_stats);
		if (!it->lock.locked || it->lock.target == kNoLockTarget) {
			continue;
		}
		const SimTime until = p_now + painter.painted_time;
		auto paint = std::find_if(
				painted_.begin(), painted_.end(), [&](const PaintedTarget &p_t) { return p_t.id == it->lock.target; });
		if (paint == painted_.end()) {
			painted_.push_back(PaintedTarget{ it->lock.target, until });
		} else {
			paint->until = std::max(paint->until, until);
		}
	}
	std::erase_if(painted_, [&](const PaintedTarget &p_t) { return p_t.until <= p_now; });
}

bool LaserPainters::painted(uint32_t p_id, SimTime p_now) const {
	return std::any_of(painted_.begin(), painted_.end(),
			[&](const PaintedTarget &p_t) { return p_t.id == p_id && p_t.until > p_now; });
}

void LaserPainters::mark(std::span<LockCandidate> r_candidates, SimTime p_now) const {
	for (LockCandidate &c : r_candidates) {
		c.painted = c.painted || painted(c.id, p_now);
	}
}

const LockState *LaserPainters::lock_of(uint32_t p_designator) const {
	for (const Designator &d : designators_) {
		if (d.id == p_designator) {
			return &d.lock;
		}
	}
	return nullptr;
}

void LaserPainters::clear() {
	designators_.clear();
	painted_.clear();
	sources_.clear();
}

// SOURCE: notes R2-E1 radar sweep (team not 0 and not the sweeper's, within ControllableSweepRadius, at least
// ControllableSpeedThreshold).
// STAND-IN: a MAV sweeps from where it was placed. Settle: a flown MAV (notes R16-GD-mav A and C).
bool sweeps(const RadarSweepDef &p_sweep, const Deployable &p_sensor, const SweepSubject &p_subject) {
	return sweeps(p_sweep, p_sensor.position, p_sensor.team, p_subject);
}

// SOURCE: notes R16-GD-tugs B2 and its checker (the candidate's height is set to the sweeper's, so the distance is
// horizontal, compared in double precision and inclusive).
bool sweeps(const RadarSweepDef &p_sweep, const Vec3 &p_position, uint8_t p_team, const SweepSubject &p_subject) {
	const double dx = double(p_subject.position[0]) - double(p_position[0]);
	const double dz = double(p_subject.position[2]) - double(p_position[2]);
	return p_team != 0 && p_subject.team != 0 && p_subject.team != p_team &&
			p_subject.speed >= p_sweep.speed_threshold &&
			dx * dx + dz * dz <= double(p_sweep.radius) * double(p_sweep.radius);
}

void RadarSweeps::step(std::span<const GadgetDef> p_defs, std::span<const Deployable> p_live,
		std::span<const SweepSubject> p_subjects, std::vector<SweepHit> &r_hits) {
	step(p_defs, p_live, {}, p_subjects, r_hits);
}

void RadarSweeps::step(std::span<const GadgetDef> p_defs, std::span<const Deployable> p_live,
		std::span<const SweepSource> p_seats, std::span<const SweepSubject> p_subjects, std::vector<SweepHit> &r_hits) {
	r_hits.clear();
	sources_.clear();
	for (const Deployable &d : p_live) {
		if (d.gadget >= p_defs.size() || p_defs[d.gadget].kind != GadgetKind::RadarSweep || !d.resting) {
			continue;
		}
		sources_.push_back(SweepSource{ d.id, p_defs[d.gadget].sweep, d.position, d.team, d.owner });
	}
	sources_.insert(sources_.end(), p_seats.begin(), p_seats.end());
	std::erase_if(sensors_, [&](const Sensor &p_s) {
		return std::none_of(
				sources_.begin(), sources_.end(), [&](const SweepSource &p_l) { return p_l.key == p_s.id; });
	});
	for (const SweepSource &source : sources_) {
		const RadarSweepDef &sweep = source.sweep;
		auto it =
				std::find_if(sensors_.begin(), sensors_.end(), [&](const Sensor &p_s) { return p_s.id == source.key; });
		if (it == sensors_.end()) {
			sensors_.push_back(Sensor{ source.key, 0 });
			it = sensors_.end() - 1;
		}
		it->timer += kTimeUnitsPerTick;
		if (sweep.interval <= 0 || it->timer < sweep.interval) {
			continue;
		}
		it->timer -= sweep.interval;
		++sweeps_;
		for (const SweepSubject &s : p_subjects) {
			if (sweeps(sweep, source.position, source.team, s)) {
				r_hits.push_back(SweepHit{ s.slot, source.owner, source.key, s.kind, s.vehicle });
			}
		}
	}
}

void arm_ammo_refill(AmmoRefillState &r_state, const SoldierWeaponsState &p_weapons) {
	r_state = AmmoRefillState();
	for (size_t s = 0; s < kMaxWeaponSlots; ++s) {
		r_state.caps[s] = p_weapons.slots[s].def != kNoWeapon ? p_weapons.slots[s].reserve : 0;
	}
}

// STAND-IN: every slot gains the points and refills to its spawn reserve, where R3-E3 A2 5 serves one weapon a
// pickup, the current one first. Settle: R3-E3 A2 5.
int32_t refill_ammo(SoldierWeaponsState &r_weapons, const WeaponTable &p_table,
		std::span<const AmmoPickupDef> p_pickups, float p_points, AmmoRefillState &r_state) {
	int32_t added = 0;
	for (size_t s = 0; s < kMaxWeaponSlots; ++s) {
		WeaponSlotState &x = r_weapons.slots[s];
		const int32_t cap = r_state.caps[s];
		if (x.def == kNoWeapon || x.def >= p_table.defs.size() || x.def >= p_pickups.size() || x.reserve >= cap) {
			r_state.progress[s] = 0;
			continue;
		}
		const WeaponSimDef &d = p_table.def(x.def, x.variant);
		const AmmoPickupDef &pick = p_pickups[x.def];
		if (d.unlimited_ammo || !(pick.delay_multiplier > 0.0f) || !(p_points > 0.0f)) {
			continue;
		}
		const int32_t amount = pick.amount < 0 ? d.magazine_capacity : pick.amount;
		if (amount <= 0) {
			continue;
		}
		r_state.progress[s] += p_points;
		while (r_state.progress[s] >= pick.delay_multiplier && x.reserve < cap) {
			const int32_t take = std::min(amount, cap - x.reserve);
			x.reserve += take;
			added += take;
			r_state.progress[s] -= pick.delay_multiplier;
		}
		if (x.reserve >= cap) {
			r_state.progress[s] = 0;
		}
	}
	return added;
}

// STAND-IN: AutoReplenishMagazine gives the spawn reserve back AutoReplenishDelay after it dropped (notes R3-G2 E
// found no reader). Settle: a note on AutoReplenishMagazine.
int32_t replenish_ammo(SoldierWeaponsState &r_weapons, const WeaponTable &p_table,
		std::span<const AmmoPickupDef> p_pickups, Tick p_tick, AmmoRefillState &r_state) {
	int32_t added = 0;
	for (size_t s = 0; s < kMaxWeaponSlots; ++s) {
		WeaponSlotState &x = r_weapons.slots[s];
		const int32_t cap = r_state.caps[s];
		if (x.def == kNoWeapon || x.def >= p_table.defs.size() || x.def >= p_pickups.size() ||
				!p_pickups[x.def].auto_replenish || x.reserve >= cap) {
			r_state.low_since[s] = 0;
			continue;
		}
		if (r_state.low_since[s] == 0) {
			r_state.low_since[s] = std::max<Tick>(p_tick, 1u);
			continue;
		}
		if (p_tick - r_state.low_since[s] >= seconds_to_ticks(p_pickups[x.def].auto_replenish_delay)) {
			added += cap - x.reserve;
			x.reserve = cap;
			r_state.low_since[s] = 0;
		}
	}
	return added;
}

}
