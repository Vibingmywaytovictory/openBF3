#include "bf3/sim/weapons/weapon_sim_def.h"

#include "bf3/sim/weapons/surface_materials.h"
#include "weapons_internal.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <map>
#include <string>
#include <system_error>
#include <utility>

namespace bf3::sim::weapons {

namespace {

using core::gameplay::FireFunction;
using core::gameplay::ProjectileDef;
using core::gameplay::WeaponDef;

constexpr SimTime kMinInterval = kTimeUnitsPerTick / kMaxShotsPerTick;
constexpr float kMaxDistance = 100'000.0f;
constexpr float kMaxFactor = 10'000.0f;
constexpr float kMaxOffset = kMaxRadius;

// WHY: a data float is taken as its shortest decimal, so a time written as 0.1 s lands on whole sim time units.
double data_decimal(float p_value) {
	if (!std::isfinite(p_value)) {
		return double(p_value);
	}
	char buf[48];
	const std::to_chars_result w = std::to_chars(buf, buf + sizeof(buf), p_value);
	if (w.ec != std::errc()) {
		return double(p_value);
	}
	double out = 0;
	const std::from_chars_result r = std::from_chars(buf, w.ptr, out);
	return r.ec == std::errc() && r.ptr == w.ptr ? out : double(p_value);
}

class Checker {
public:
	explicit Checker(std::string p_variant) :
			variant_(std::move(p_variant)) {}

	bool ok() const { return error_.empty(); }
	core::Error error() const { return core::make_error(error_); }
	void fail(const std::string &p_field, const std::string &p_what) {
		if (error_.empty()) {
			error_ = (variant_.empty() ? std::string("(no variant)") : variant_) + ": " + p_field + " " + p_what;
		}
	}

	float range(float p_value, float p_lo, float p_hi, const std::string &p_field) {
		if (!std::isfinite(p_value)) {
			fail(p_field, "is not finite");
			return p_lo;
		}
		if (p_value < p_lo || p_value > p_hi) {
			fail(p_field, "= " + std::to_string(p_value) + " is outside [" + std::to_string(p_lo) + ", " + std::to_string(p_hi) + "]");
			return p_lo;
		}
		return p_value;
	}
	float finite(float p_value, const std::string &p_field) {
		if (!std::isfinite(p_value)) {
			fail(p_field, "is not finite");
			return 0;
		}
		return p_value;
	}

	SimTime time(float p_seconds, const std::string &p_field) {
		return seconds_to_units(data_decimal(range(p_seconds, 0.0f, float(units_to_seconds(kMaxDefTime)), p_field)));
	}

	SimTime time_saturating(float p_seconds, const std::string &p_field) {
		if (!std::isfinite(p_seconds) || p_seconds < 0) {
			fail(p_field, std::isfinite(p_seconds) ? "is negative" : "is not finite");
			return 0;
		}
		return seconds_to_units(data_decimal(std::min(p_seconds, float(units_to_seconds(kMaxDefTime)))));
	}
	float angle(float p_degrees, const std::string &p_field) { return range(p_degrees, 0.0f, kMaxAngle, p_field); }
	float signed_angle(float p_degrees, const std::string &p_field) { return range(p_degrees, -kMaxAngle, kMaxAngle, p_field); }
	float rate(float p_value, const std::string &p_field) { return range(p_value, 0.0f, kMaxRate, p_field); }
	float factor(float p_value, const std::string &p_field) { return range(p_value, 0.0f, kMaxFactor, p_field); }
	void dispersion(const Dispersion &p_d, const std::string &p_field) {
		angle(p_d.min_angle, p_field + ".MinAngle");
		angle(p_d.max_angle, p_field + ".MaxAngle");
		angle(p_d.increase_per_shot, p_field + ".IncreasePerShot");
		rate(p_d.decrease_per_second, p_field + ".DecreasePerSecond");
	}

	void modifier(const SwayModifier &p_m, const std::string &p_field) {
		range(p_m.min_angle, -kMaxFactor, kMaxFactor, p_field + ".MinAngleModifier");
		range(p_m.max_angle, -kMaxFactor, kMaxFactor, p_field + ".MaxAngleModifier");
		range(p_m.increase_per_shot, -kMaxFactor, kMaxFactor, p_field + ".IncreasePerShotModifier");
		range(p_m.decrease_per_second, -kMaxFactor, kMaxFactor, p_field + ".DecreasePerSecondModifier");
		range(p_m.recoil_magnitude, -kMaxFactor, kMaxFactor, p_field + ".RecoilMagnitudeModifier");
		range(p_m.recoil_angle, -kMaxFactor, kMaxFactor, p_field + ".RecoilAngleModifier");
		finite(p_m.lag_yaw, p_field + ".LagYawModifier");
		finite(p_m.lag_pitch, p_field + ".LagPitchModifier");
	}

private:
	std::string variant_;
	std::string error_;
};

const char *kStanceName[3] = { "stand", "crouch", "prone" };
const char *kZoomName[2] = { "hip", "ads" };
const char *kMoveName[size_t(SwayMove::Count)] = { "base", "moving", "jumping", "sprinting", "vault small", "vault medium" };

ExplosionSimDef make_explosion(Checker &r_c, const core::gameplay::Explosion &p_e, const SurfaceMaterialTable &p_materials, const std::string &p_field) {
	ExplosionSimDef x;
	if (!p_e.present) {
		return x;
	}
	x.present = true;
	x.blast_damage = r_c.range(p_e.blast_damage, 0.0f, kMaxDamage, p_field + ".BlastDamage");
	x.inner_radius = r_c.range(p_e.inner_blast_radius, 0.0f, kMaxRadius, p_field + ".InnerBlastRadius");
	x.radius = r_c.range(p_e.blast_radius, 0.0f, kMaxRadius, p_field + ".BlastRadius");
	x.impulse = r_c.range(p_e.blast_impulse, 0.0f, 1e9f, p_field + ".BlastImpulse");
	x.shockwave_damage = r_c.range(p_e.shockwave_damage, 0.0f, kMaxDamage, p_field + ".ShockwaveDamage");
	x.shockwave_radius = r_c.range(p_e.shockwave_radius, 0.0f, kMaxRadius, p_field + ".ShockwaveRadius");
	x.shockwave_impulse = r_c.range(p_e.shockwave_impulse, 0.0f, 1e9f, p_field + ".ShockwaveImpulse");
	x.spawn_delay = r_c.time(p_e.spawn_delay, p_field + ".SpawnDelay");
	x.max_occlusion_ray_radius = r_c.range(p_e.max_occlusion_raycast_radius, 0.0f, kMaxRadius, p_field + ".MaxOcclusionRaycastRadius");
	x.disable_occlusion = p_e.disable_occlusion;
	x.disable_static_entity_occlusion = p_e.disable_static_entity_occlusion;
	x.unspots = p_e.unspots_on_explode;
	x.spots = p_e.spots_on_explode;
	x.unspottable_time = r_c.range(p_e.unspottable_time, 0.0f, 3600.0f, p_field + ".UnspottableTime");
	if (p_e.material.present) {
		const SurfacePair pair = p_materials.pair_of(p_e.material);
		if (pair.resolved) {
			for (size_t z = 0; z < kHitZoneCount; ++z) {
				const core::gameplay::DamageRelation rel = p_materials.relation(pair.property, p_materials.zone_property(HitZone(z)));
				x.zone_multiplier[z] = rel.present ? r_c.range(rel.protection_multiplier, 0.0f, kMaxFactor, p_field + " zone cell") : 1.0f;
				x.zone_threshold[z] = rel.present
						? r_c.range(rel.protection_threshold, 0.0f, kMaxDamage, p_field + " zone threshold")
						: 0.0f;
			}
			x.zone_multiplier_from_data = true;
		}
	}
	return x;
}

LockingControllerSimDef make_lock_controller(
		Checker &r_c, const core::gameplay::LockingController &p_controller, const std::string &p_what) {
	LockingControllerSimDef o;
	if (!p_controller.present) {
		return o;
	}
	o.present = true;
	o.lock_time = r_c.time(p_controller.lock_time, p_what + ".LockTime");
	o.release_time = r_c.time(p_controller.release_time, p_what + ".ReleaseTime");
	o.release_on_new_target_time =
			r_c.time(p_controller.release_on_new_target_time, p_what + ".ReleaseOnNewTargetTime");
	o.sample_rate = r_c.time(p_controller.sample_rate, p_what + ".SampleRate");
	o.minimum_lock_time = r_c.time(p_controller.minimum_lock_time, p_what + ".MinimumLockTime");
	o.ray_length = r_c.range(p_controller.ray_length, 0.0f, kMaxDistance, p_what + ".RayLength");
	if (!(o.ray_length > 0.0f)) {
		r_c.fail(p_what + ".RayLength", "is not above 0");
	}
	o.acceptance_angle_deg = r_c.range(p_controller.acceptance_angle, 0.0f, 180.0f, p_what + ".AcceptanceAngle");
	o.angle_constant = r_c.range(p_controller.angle_constant, 0.0f, kMaxFactor, p_what + ".AngleConstant");
	o.distance_constant = r_c.range(p_controller.distance_constant, 0.0f, kMaxFactor, p_what + ".DistanceConstant");
	o.lock_on_empty_vehicles = p_controller.lock_on_empty_vehicles;
	o.visible_only = p_controller.lock_on_visible_targets_only;
	o.ignore_height = p_controller.ignore_height_lock_distance;
	o.position_only = p_controller.position_only;
	if (p_controller.zoom_locks.size() > kMaxZoomLocks) {
		r_c.fail(p_what + ".ZoomLevelLock",
				"has " + std::to_string(p_controller.zoom_locks.size()) + " levels (limit " +
						std::to_string(kMaxZoomLocks) + ")");
	}
	o.zoom_lock_count = uint8_t(std::min(p_controller.zoom_locks.size(), kMaxZoomLocks));
	std::copy_n(p_controller.zoom_locks.begin(), o.zoom_lock_count, o.zoom_locks.begin());
	return o;
}

LockingSimDef make_locking(Checker &r_c, const core::gameplay::LockingWeapon &p_locking) {
	LockingSimDef o;
	if (!p_locking.present) {
		return o;
	}
	o.present = true;
	o.fire_only_when_locked = p_locking.fire_only_when_locked;
	o.guided = p_locking.is_guided;
	o.guided_when_zoomed = p_locking.is_guided_when_zoomed;
	o.homing = p_locking.is_homing;
	o.painter = p_locking.laser_painter;
	o.painted_time = r_c.time(p_locking.time_object_is_painted, "LaserPainterData.TimeObjectIsPainted");
	// SOURCE: notes R16-GD-lock B checker (WarnLock picks vehicles, soldiers or both; wtWarnVehicle on the launchers).
	// INFERRED: every WarnLock value naming Vehicle warns vehicles. Settle: the WarnLock enum's values.
	o.warn_vehicles = p_locking.warn_lock.find("Vehicle") != std::string::npos;
	o.primary = make_lock_controller(r_c, p_locking.primary, "LockingController");
	o.secondary = make_lock_controller(r_c, p_locking.secondary, "SecondaryLockingController");
	return o;
}

GuidanceSimDef make_guidance(Checker &r_c, const ProjectileDef &p_projectile) {
	GuidanceSimDef o;
	if (p_projectile.kind != ProjectileKind::Missile) {
		return o;
	}
	const core::gameplay::MissileGuidance &g = p_projectile.guidance;
	o.present = g.use_static_position || g.use_target_position || g.detonate_near_target;
	o.max_turn_deg_per_s = r_c.range(p_projectile.max_turn_angle, 0.0f, kMaxRate, "MissileEntityData.MaxTurnAngle");
	o.activate = r_c.time(p_projectile.time_to_activate_guiding, "MissileEntityData.TimeToActivateGuidingSystem");
	for (size_t i = 0; i < 2; ++i) {
		o.static_position[i] =
				r_c.range(g.static_position[i], -kMaxDistance, kMaxDistance, "MissileUnguidedData.StaticPosition");
		o.target_offset[i] = r_c.range(
				g.target_position_offset[i], -kMaxDistance, kMaxDistance, "MissileUnguidedData.TargetPositionOffset");
	}
	o.use_static = g.use_static_position;
	o.use_target = g.use_target_position;
	o.warn_vehicles = g.warn_vehicles;
	o.near_target = g.detonate_near_target;
	o.near_radius = r_c.range(g.detonation_radius, 0.0f, kMaxDistance, "NearTargetDetonationData.DetonationRadius");
	o.near_min_delay = r_c.time(g.min_detonation_delay, "NearTargetDetonationData.MinDetonationDelay");
	o.near_max_delay = r_c.time(g.max_detonation_delay, "NearTargetDetonationData.MaxDetonationDelay");
	o.seeker = make_lock_controller(r_c, g.controller, "MissileEntityData.LockingController");
	if (o.near_min_delay > o.near_max_delay) {
		r_c.fail("NearTargetDetonationData.MinDetonationDelay", "is above MaxDetonationDelay");
	}
	return o;
}

ProjectileSimDef make_projectile(Checker &r_c, const WeaponDef &p_def, const SurfaceMaterialTable &p_materials) {
	const FireFunction &f = p_def.fire;
	const ProjectileDef &p = p_def.projectile;
	ProjectileSimDef out;
	out.kind = p.kind;
	for (size_t i = 0; i < 3; ++i) {
		out.launch_velocity[i] = r_c.range(f.initial_speed[i], -kMaxSpeed, kMaxSpeed, "ShotConfigData.InitialSpeed");
		out.launch_offset[i] = r_c.range(f.initial_position[i], -kMaxOffset, kMaxOffset, "ShotConfigData.InitialPosition");
	}
	const double speed = detail::length(detail::to_d(out.launch_velocity));
	if (speed > double(kMaxSpeed)) {
		r_c.fail("ShotConfigData.InitialSpeed", "length " + std::to_string(speed) + " is above " + std::to_string(kMaxSpeed) + " m/s");
	}
	out.muzzle_speed = float(speed);
	out.gravity = r_c.range(p.gravity, -kMaxGravity, kMaxGravity, "ProjectileData.Gravity");
	const SimTime ttl = r_c.time(p.time_to_live, "ProjectileData.TimeToLive");
	// STAND-IN: a TimeToLive of 0 flies 30 s, where notes R-A4 constants give a 1024 s fallback. Settle: R-A4's fallback.
	out.time_to_live = ttl > 0 ? ttl : kMaxFlightTime;
	out.instant_hit = p.instant_hit;
	// SOURCE: notes R16-RQ-impacttype 1 and 3 and its checker (only a bullet's HitReactionWeaponType reaches the
	// victim).
	if (p.kind == ProjectileKind::Bullet && p.hit_reaction_weapon_type >= 0 &&
			p.hit_reaction_weapon_type < kNoImpactType) {
		out.impact_type = uint8_t(p.hit_reaction_weapon_type);
	}
	out.start_damage = r_c.range(p.start_damage, 0.0f, kMaxDamage, "BulletEntityData.StartDamage");
	out.end_damage = r_c.range(p.end_damage, 0.0f, kMaxDamage, "BulletEntityData.EndDamage");
	out.impact_impulse = r_c.range(p.impact_impulse, 0.0f, kMaxDamage, "BulletEntityData.ImpactImpulse");
	out.falloff_start = r_c.range(p.damage_falloff_start, 0.0f, kMaxDistance, "BulletEntityData.DamageFalloffStartDistance");
	out.falloff_end = r_c.range(p.damage_falloff_end, 0.0f, kMaxDistance, "BulletEntityData.DamageFalloffEndDistance");
	if (p.kind == ProjectileKind::Missile) {
		out.time_to_arm = r_c.time(p.time_to_arm, "MissileEntityData.TimeToArm");
		out.direct_damage = r_c.range(p.missile_damage, 0.0f, kMaxDamage, "MissileEntityData.Damage");
		out.engine_acceleration = r_c.range(p.engine_strength, 0.0f, kMaxRate, "MissileEntityData.EngineStrength");
		out.max_speed = r_c.range(p.max_speed, 0.0f, kMaxSpeed, "MissileEntityData.MaxSpeed");
		out.engine_ignition = r_c.time(p.engine_time_to_ignition, "MissileEntityData.EngineTimeToIgnition");
		out.engine_time_to_live = r_c.time(p.engine_time_to_live, "MissileEntityData.EngineTimeToLive");
		out.drag = r_c.range(p.drag, 0.0f, kMaxRate, "MissileEntityData.Drag");
		out.gravity_when_guided = p.apply_gravity_when_guided;
		if (!(out.max_speed > 0.0f)) {
			r_c.fail("MissileEntityData.MaxSpeed", "is not above 0");
		}
	} else {
		out.time_to_arm = r_c.time(p.time_to_arm_explosion, "BulletEntityData.TimeToArmExplosion");
	}
	out.detonate_on_timeout = p.detonate_on_timeout;
	if (p.kind == ProjectileKind::Grenade) {
		out.bounce_speed_multiplier = r_c.range(p.collision_speed_multiplier, 0.0f, 10.0f, "GrenadeEntityData.CollisionSpeedMultiplier");
		out.min_bounce_speed = r_c.range(p.min_bounce_speed, 0.0f, kMaxSpeed, "GrenadeEntityData.MinBounceSpeed");
	}
	const SurfacePair pair = p_materials.pair_of(p.material);
	out.property = pair.property;
	out.physics_material = pair.physics_material;
	for (size_t z = 0; z < kHitZoneCount; ++z) {
		out.zone[z] = p_materials.relation(pair.property, p_materials.zone_property(HitZone(z)));
		if (out.zone[z].present) {
			r_c.range(out.zone[z].protection_multiplier, 0.0f, kMaxFactor, "zone cell DamageProtectionMultiplier");
			r_c.range(out.zone[z].penetration_multiplier, 0.0f, kMaxFactor, "zone cell DamagePenetrationMultiplier");
		}
	}

	if (pair.resolved && p_materials.has_grid()) {
		bool any = false;
		bool all_never = true;
		for (uint32_t t = 0; t < 256; ++t) {
			const core::gameplay::DamageRelation rel = p_materials.relation(pair.property, uint8_t(t));
			if (rel.has_penetration) {
				any = true;
				all_never = all_never && rel.never_penetrate;
			}
		}
		out.never_penetrate_any = any && all_never;
	}
	out.explosion = make_explosion(r_c, p.explosion, p_materials, "Explosion");
	out.dud = make_explosion(r_c, p.dud_explosion, p_materials, "DudExplosion");
	if (p.suppression.present) {
		out.suppression_min = r_c.range(p.suppression.min_multiplier, 0.0f, kMaxFactor, "WeaponSuppressionData.MinMultiplier");
		out.suppression_max = r_c.range(p.suppression.max_multiplier, 0.0f, kMaxFactor, "WeaponSuppressionData.MaxMultiplier");
		out.suppression_min_distance = r_c.range(p.suppression.min_distance, 0.0f, kMaxDistance, "WeaponSuppressionData.MinDistance");
		out.suppression_max_distance = r_c.range(p.suppression.max_distance, 0.0f, kMaxDistance, "WeaponSuppressionData.MaxDistance");
	}
	return out;
}

void hash_dispersion(detail::Fnv64 &r_h, const Dispersion &p_d) {
	r_h.add(p_d.min_angle);
	r_h.add(p_d.max_angle);
	r_h.add(p_d.increase_per_shot);
	r_h.add(p_d.decrease_per_second);
}
void hash_recoil(detail::Fnv64 &r_h, const Recoil &p_r) {
	r_h.add(p_r.up_per_shot);
	r_h.add(p_r.up_max);
	r_h.add(p_r.horizontal_min);
	r_h.add(p_r.horizontal_max);
	r_h.add(p_r.horizontal_amplitude_max);
	r_h.add(p_r.decrease_factor);
}
void hash_modifier(detail::Fnv64 &r_h, const SwayModifier &p_m) {
	r_h.add(p_m.min_angle);
	r_h.add(p_m.max_angle);
	r_h.add(p_m.increase_per_shot);
	r_h.add(p_m.decrease_per_second);
	r_h.add(p_m.recoil_magnitude);
	r_h.add(p_m.recoil_angle);
	r_h.add(p_m.lag_yaw);
	r_h.add(p_m.lag_pitch);
}
void hash_relation(detail::Fnv64 &r_h, const core::gameplay::DamageRelation &p_r) {
	r_h.add(p_r.present);
	r_h.add(p_r.protection_multiplier);
	r_h.add(p_r.protection_threshold);
	r_h.add(p_r.penetration_multiplier);
	r_h.add(p_r.collision_multiplier);
	r_h.add(p_r.collision_threshold);
	r_h.add(p_r.explosion_cover_modifier);
	r_h.add(p_r.inflicts_demolition);
	r_h.add(p_r.has_penetration);
	r_h.add(p_r.never_penetrate);
}
void hash_explosion(detail::Fnv64 &r_h, const ExplosionSimDef &p_e) {
	r_h.add(p_e.present);
	r_h.add(p_e.blast_damage);
	r_h.add(p_e.inner_radius);
	r_h.add(p_e.radius);
	r_h.add(p_e.impulse);
	r_h.add(p_e.shockwave_damage);
	r_h.add(p_e.shockwave_radius);
	r_h.add(p_e.shockwave_impulse);
	r_h.add(p_e.spawn_delay);
	r_h.add(p_e.max_occlusion_ray_radius);
	r_h.add(p_e.disable_occlusion);
	r_h.add(p_e.disable_static_entity_occlusion);
	for (const float m : p_e.zone_multiplier) {
		r_h.add(m);
	}
	for (const float t : p_e.zone_threshold) {
		r_h.add(t);
	}
	r_h.add(p_e.zone_multiplier_from_data);
}

template <class G> void def_groups(const WeaponSimDef &p_d, G &&r_group) {
	r_group("identity", [&](detail::Fnv64 &r_h) {
		r_h.add_str(p_d.variant);
		r_h.add(p_d.unlock_identifier);
		r_h.add_str(p_d.weapon_class);
	});
	r_group("modes", [&](detail::Fnv64 &r_h) {
		for (const FireModeDef &m : p_d.modes) {
			r_h.add(m.logic);
			r_h.add(m.interval);
			r_h.add(m.burst_interval);
			r_h.add(m.interval_seconds);
			r_h.add(m.burst_interval_seconds);
			r_h.add(m.bullets_per_burst);
		}
		r_h.add(p_d.mode_count);
	});
	r_group("bolt", [&](detail::Fnv64 &r_h) {
		r_h.add(p_d.bolt_cycle);
		r_h.add(p_d.bolt_hold_until_fire_release);
		r_h.add(p_d.bolt_hold_until_zoom_release);
		r_h.add(p_d.unzoom_on_bolt);
	});
	r_group("fire delays", [&](detail::Fnv64 &r_h) {
		r_h.add(p_d.pre_fire_delay);
		r_h.add(p_d.spawn_delay);
	});
	r_group("hold", [&](detail::Fnv64 &r_h) {
		r_h.add(p_d.hold_delay);
		r_h.add(p_d.hold_max_time);
		r_h.add(p_d.hold_min_power);
		r_h.add(p_d.hold_max_power);
		r_h.add(p_d.hold_power_per_second);
	});
	r_group("magazine_capacity", [&](detail::Fnv64 &r_h) { r_h.add(p_d.magazine_capacity); });
	r_group("magazines", [&](detail::Fnv64 &r_h) {
		r_h.add(p_d.magazines);
		r_h.add(p_d.unlimited_ammo);
		if (p_d.infinite_reserve) {
			r_h.add(p_d.infinite_reserve);
		}
	});
	r_group("pellets", [&](detail::Fnv64 &r_h) { r_h.add(p_d.pellets); });
	r_group("trace_frequency", [&](detail::Fnv64 &r_h) { r_h.add(p_d.trace_frequency); });
	r_group("reload", [&](detail::Fnv64 &r_h) {
		r_h.add(p_d.reload_type);
		r_h.add(p_d.reload_tactical);
		r_h.add(p_d.reload_empty);
		r_h.add(p_d.reload_delay);
		r_h.add(p_d.reload_threshold);
		r_h.add(p_d.reload_commit_tactical);
		r_h.add(p_d.reload_commit_empty);
		r_h.add(p_d.switch_cancels_reload);
		r_h.add(p_d.always_auto_reload);
		r_h.add(p_d.hold_off_reload_until_fire_release);
	});
	r_group("deploy", [&](detail::Fnv64 &r_h) {
		r_h.add(p_d.deploy_time);
		r_h.add(p_d.zoom_blocked_after_deploy);
	});
	r_group("alt deploy", [&](detail::Fnv64 &r_h) {
		r_h.add(p_d.alt_deploy_time);
		r_h.add(p_d.alt_deploy_id);
	});
	r_group("supported shooting", [&](detail::Fnv64 &r_h) {
		r_h.add(p_d.supported_shooting);
		r_h.add(p_d.support_delay_stand);
		r_h.add(p_d.support_delay_prone);
	});
	r_group("melee", [&](detail::Fnv64 &r_h) {
		r_h.add(p_d.melee_canned_animation);
		r_h.add(p_d.melee_sphere_damage);
	});
	r_group("scope sway", [&](detail::Fnv64 &r_h) {
		r_h.add(p_d.breath_control);
		r_h.add(p_d.aim_steadiness);
		r_h.add(p_d.has_scope_sway);
		const ScopeSwayLevel &z = p_d.scope_sway;
		for (const float v :
				{ z.sway_pitch, z.sway_yaw, z.supported_sway_pitch, z.supported_sway_yaw, z.time_pitch, z.time_yaw }) {
			r_h.add(v);
		}
	});
	r_group("sway", [&](detail::Fnv64 &r_h) {
		for (const auto &stance : p_d.sway) {
			for (const SwayState &s : stance) {
				for (const Dispersion &d : s.move) {
					hash_dispersion(r_h, d);
				}
				for (const bool b : s.has_move) {
					r_h.add(b);
				}
				hash_recoil(r_h, s.recoil);
			}
		}
	});
	r_group("suppression_modifier", [&](detail::Fnv64 &r_h) {
		for (const SwayModifier &m : p_d.suppression_modifier) {
			hash_modifier(r_h, m);
		}
	});
	r_group("conditional", [&](detail::Fnv64 &r_h) {
		r_h.add(uint64_t(p_d.conditional.size()));
		for (const WeaponSimDef::Conditional &c : p_d.conditional) {
			r_h.add(c.only_supported);
			r_h.add(c.only_light);
			for (const auto &stance : c.mod) {
				for (const SwayModifier &m : stance) {
					hash_modifier(r_h, m);
				}
			}
		}
	});
	r_group("recoil scales", [&](detail::Fnv64 &r_h) {
		r_h.add(p_d.first_shot_recoil_multiplier);
		r_h.add(p_d.shooting_recoil_decrease_scale);
	});
	r_group("deviation scales", [&](detail::Fnv64 &r_h) {
		for (size_t z = 0; z < 2; ++z) {
			r_h.add(p_d.deviation_scale[z]);
			r_h.add(p_d.gameplay_deviation_scale[z]);
		}
	});
	r_group("camera recoil", [&](detail::Fnv64 &r_h) {
		r_h.add(p_d.camera_spring_constant);
		r_h.add(p_d.camera_spring_damping);
		r_h.add(p_d.camera_spring_min_threshold_angle);
	});
	r_group("pellet_cone", [&](detail::Fnv64 &r_h) {
		for (const Dispersion &d : p_d.pellet_cone) {
			hash_dispersion(r_h, d);
		}
	});
	const ProjectileSimDef &p = p_d.projectile;
	r_group("projectile launch", [&](detail::Fnv64 &r_h) {
		r_h.add(p.kind);
		r_h.add3(p.launch_velocity);
		r_h.add3(p.launch_offset);
		r_h.add(p.muzzle_speed);
	});
	r_group("projectile flight", [&](detail::Fnv64 &r_h) {
		r_h.add(p.gravity);
		r_h.add(p.time_to_live);
		r_h.add(p.instant_hit);
		r_h.add(p.impact_type);
	});
	r_group("projectile damage", [&](detail::Fnv64 &r_h) {
		r_h.add(p.start_damage);
		r_h.add(p.end_damage);
		r_h.add(p.falloff_start);
		r_h.add(p.falloff_end);
	});
	r_group("projectile motion", [&](detail::Fnv64 &r_h) {
		r_h.add(p.time_to_arm);
		r_h.add(p.detonate_on_timeout);
		r_h.add(p.direct_damage);
		r_h.add(p.engine_acceleration);
		r_h.add(p.max_speed);
		r_h.add(p.engine_ignition);
		r_h.add(p.engine_time_to_live);
		r_h.add(p.drag);
		r_h.add(p.gravity_when_guided);
		r_h.add(p.bounce_speed_multiplier);
		r_h.add(p.min_bounce_speed);
	});
	r_group("projectile material", [&](detail::Fnv64 &r_h) {
		r_h.add(p.property);
		r_h.add(p.physics_material);
		r_h.add(p.never_penetrate_any);
		for (const core::gameplay::DamageRelation &r : p.zone) {
			hash_relation(r_h, r);
		}
	});
	r_group("projectile explosion", [&](detail::Fnv64 &r_h) {
		hash_explosion(r_h, p.explosion);
		hash_explosion(r_h, p.dud);
	});
	r_group("projectile suppression", [&](detail::Fnv64 &r_h) {
		r_h.add(p.suppression_min);
		r_h.add(p.suppression_max);
		r_h.add(p.suppression_min_distance);
		r_h.add(p.suppression_max_distance);
	});
	r_group("projectile guidance", [&](detail::Fnv64 &r_h) {
		if (!p.guidance.present) {
			return;
		}
		const GuidanceSimDef &g = p.guidance;
		r_h.add(g.max_turn_deg_per_s);
		r_h.add(g.activate);
		r_h.add(g.static_position);
		r_h.add(g.target_offset);
		r_h.add(g.use_static);
		r_h.add(g.use_target);
		r_h.add(g.warn_vehicles);
		r_h.add(g.near_target);
		r_h.add(g.near_radius);
		r_h.add(g.near_min_delay);
		r_h.add(g.near_max_delay);
	});
	r_group("locking", [&](detail::Fnv64 &r_h) {
		if (!p_d.locking.present) {
			return;
		}
		const LockingSimDef &l = p_d.locking;
		r_h.add(l.fire_only_when_locked);
		r_h.add(l.guided);
		r_h.add(l.guided_when_zoomed);
		r_h.add(l.homing);
		r_h.add(l.painter);
		r_h.add(l.painted_time);
		for (const LockingControllerSimDef *c : { &l.primary, &l.secondary }) {
			r_h.add(c->present);
			r_h.add(c->lock_time);
			r_h.add(c->release_time);
			r_h.add(c->release_on_new_target_time);
			r_h.add(c->sample_rate);
			r_h.add(c->minimum_lock_time);
			r_h.add(c->ray_length);
			r_h.add(c->acceptance_angle_deg);
			r_h.add(c->angle_constant);
			r_h.add(c->distance_constant);
			r_h.add(c->lock_on_empty_vehicles);
			r_h.add(c->visible_only);
			r_h.add(c->ignore_height);
			r_h.add(c->position_only);
			r_h.add(c->zoom_locks);
			r_h.add(c->zoom_lock_count);
		}
	});
}

void hash_def(detail::Fnv64 &r_h, const WeaponSimDef &p_d) {
	def_groups(p_d, [&](const char *, auto &&p_add) { p_add(r_h); });
}

void hash_mechanics(detail::Fnv64 &r_h, const Mechanics &p_m) {
	r_h.add(p_m.falloff);
	r_h.add(p_m.falloff_basis);
	r_h.add(p_m.blast_falloff);
	r_h.add(p_m.stance_transition_penalty);
	r_h.add(p_m.apply_protection_threshold);
	r_h.add(p_m.bullets_pass_soldiers);
	r_h.add(p_m.blast_occlusion);
	r_h.add(p_m.empty_reload_unchambered);
	r_h.add(p_m.sprint_blocks_fire);
	r_h.add(p_m.spawn_protection_blocks);
	r_h.add(p_m.bullet_damage_modifier);
	r_h.add(p_m.measured);
}

}

core::Result<ExplosionSimDef> make_explosion_sim_def(
		const core::gameplay::Explosion &p_explosion, const SurfaceMaterialTable &p_materials) {
	Checker c(p_explosion.partition);
	ExplosionSimDef x = make_explosion(c, p_explosion, p_materials, "Explosion");
	if (!c.ok()) {
		return c.error();
	}
	return x;
}

core::Result<LockingSimDef> make_locking_sim_def(
		const core::gameplay::LockingWeapon &p_locking, std::string_view p_where) {
	Checker c{ std::string(p_where) };
	LockingSimDef l = make_locking(c, p_locking);
	if (!c.ok()) {
		return c.error();
	}
	return l;
}

core::Result<WeaponSimDef> make_weapon_sim_def(const core::gameplay::WeaponDef &p_def, const SurfaceMaterialTable &p_materials) {
	Checker c(p_def.variant);
	const FireFunction &f = p_def.fire;
	WeaponSimDef d;
	d.variant = p_def.variant;
	d.unlock_identifier = p_def.unlock_identifier;
	d.weapon_class = p_def.weapon_class;

	std::vector<FireLogic> logics;
	logics.push_back(f.logic);
	for (const FireLogic l : f.extra_modes) {
		logics.push_back(l);
		if (logics.size() > d.modes.size()) {
			return core::make_error(p_def.variant + ": FireLogicTypeArray has " + std::to_string(f.extra_modes.size()) + " modes (limit " +
					std::to_string(d.modes.size() - 1) + ")");
		}
	}
	for (size_t i = 0; i < logics.size(); ++i) {
		FireModeDef &m = d.modes[i];
		m.logic = logics[i];
		if (m.logic == FireLogic::Unknown) {
			c.fail(i == 0 ? "FireLogicType" : "FireLogicTypeArray", "is not a known fire logic");
		}
		const float rof = c.range(f.rate_of_fire, 0.0f, 1e9f, "RateOfFire");
		if (!(rof > 0)) {
			c.fail("RateOfFire", "must be > 0");
		}
		m.interval = rpm_to_interval(data_decimal(rof));
		m.interval_seconds = rof > 0 ? 60.0f / rof : 0.0f;
		if (m.interval < kMinInterval) {
			c.fail("RateOfFire", "= " + std::to_string(rof) + " gives an interval below tick / " + std::to_string(kMaxShotsPerTick));
		}
		if (m.logic == FireLogic::Burst) {
			const float burst = c.range(f.rate_of_fire_for_burst, 0.0f, 1e9f, "RateOfFireForBurst");
			if (!(burst > 0)) {
				c.fail("RateOfFireForBurst", "must be > 0 for a burst mode");
			}
			m.burst_interval = rpm_to_interval(data_decimal(burst));
			m.burst_interval_seconds = burst > 0 ? 60.0f / burst : 0.0f;
			if (m.burst_interval < kMinInterval) {
				c.fail("RateOfFireForBurst", "= " + std::to_string(burst) + " gives an interval below tick / " + std::to_string(kMaxShotsPerTick));
			}
			if (f.bullets_per_burst < 1 || f.bullets_per_burst > kMaxBulletsPerBurst) {
				c.fail("NumberOfBulletsPerBurst", "= " + std::to_string(f.bullets_per_burst) + " is outside [1, " + std::to_string(kMaxBulletsPerBurst) + "]");
			}
			m.bullets_per_burst = std::clamp(f.bullets_per_burst, 1, kMaxBulletsPerBurst);
		} else {
			m.burst_interval = m.interval;
			m.burst_interval_seconds = m.interval_seconds;
			m.bullets_per_burst = 1;
		}
	}
	d.mode_count = uint8_t(logics.size());

	// SOURCE: notes R-A3 E (the bolt waits BoltActionDelay, then BoltActionTime).
	d.bolt_cycle = seconds_to_units(data_decimal(c.range(f.bolt_action_delay, 0.0f, 60.0f, "BoltActionDelay")) +
			data_decimal(c.range(f.bolt_action_time, 0.0f, 60.0f, "BoltActionTime")));
	if (d.bolt_cycle >= kMaxDefTime) {
		c.fail("BoltActionDelay + BoltActionTime", "is above 60 s");
	}
	d.bolt_hold_until_fire_release = f.hold_bolt_action_until_fire_release;
	d.bolt_hold_until_zoom_release = f.hold_bolt_action_until_zoom_release;
	d.unzoom_on_bolt = f.unzoom_on_bolt_action;
	d.pre_fire_delay = c.time(f.pre_fire_delay, "PreFireDelay");
	d.spawn_delay = c.time(f.spawn_delay, "ShotConfigData.SpawnDelay");
	d.hold_delay = c.time(f.hold_delay, "HoldAndReleaseData.Delay");
	d.hold_max_time = c.time_saturating(f.hold_max_time, "HoldAndReleaseData.MaxHoldTime");
	d.hold_min_power = c.range(f.hold_min_power, 0.0f, kMaxPower, "HoldAndReleaseData.MinPowerModifier");
	d.hold_max_power = c.range(f.hold_max_power, 0.0f, kMaxPower, "HoldAndReleaseData.MaxPowerModifier");
	if (d.hold_min_power > d.hold_max_power) {
		c.fail("HoldAndReleaseData.MinPowerModifier", "is above MaxPowerModifier");
	}
	d.hold_power_per_second = c.rate(f.hold_power_per_second, "HoldAndReleaseData.PowerIncreasePerSecond");

	// INFERRED: a MagazineCapacity of -1 (gadgets) is one round a throw with no reserve to spend.
	// Settle: a note on gadgets' MagazineCapacity -1.
	const bool gadget_without_magazine = f.magazine_capacity == -1;
	if ((f.magazine_capacity < 0 && !gadget_without_magazine) || f.magazine_capacity > kMaxMagazine) {
		c.fail("MagazineCapacity", "= " + std::to_string(f.magazine_capacity) + " is outside [0, " + std::to_string(kMaxMagazine) + "]");
	}
	d.magazine_capacity = gadget_without_magazine ? 1 : std::clamp(f.magazine_capacity, 0, kMaxMagazine);
	if (f.number_of_magazines > kMaxMagazines) {
		c.fail("NumberOfMagazines", "= " + std::to_string(f.number_of_magazines) + " is above " + std::to_string(kMaxMagazines));
	}
	d.unlimited_ammo = f.number_of_magazines < 0 || gadget_without_magazine;
	d.magazines = std::clamp(f.number_of_magazines, 0, kMaxMagazines);
	if (f.bullets_per_shell < 1 || f.bullets_per_shell > kMaxPellets) {
		c.fail("NumberOfBulletsPerShell", "= " + std::to_string(f.bullets_per_shell) + " is outside [1, " + std::to_string(kMaxPellets) + "]");
	}
	d.pellets = std::clamp(f.bullets_per_shell, 1, kMaxPellets);
	if (f.trace_frequency > kMaxTraceFrequency) {
		c.fail("TraceFrequency", "= " + std::to_string(f.trace_frequency) + " is above " + std::to_string(kMaxTraceFrequency));
	}
	d.trace_frequency = f.trace_frequency > 0 ? std::min(f.trace_frequency, kMaxTraceFrequency) : 0;

	d.reload_type = f.reload_type;
	d.reload_threshold = c.range(f.reload_threshold, 0.0f, 1.0f, "ReloadThreshold");
	// STAND-IN: ReloadDelay is read for rtSingleBullet only, where notes R-A3 F wait it before every empty-magazine
	// reload. Settle: R-A3 F for magazine reloads.
	switch (f.reload_type) {
		case ReloadType::MagazineWithPossibleShorterReload:
			d.reload_tactical = c.time(f.reload_time_bullets_left, "ReloadTimeBulletsLeft");
			d.reload_empty = c.time(f.reload_time, "ReloadTime");
			break;
		case ReloadType::Magazine:
			d.reload_empty = c.time(f.reload_time, "ReloadTime");
			d.reload_tactical = d.reload_empty;
			break;
		case ReloadType::SingleBullet:
			d.reload_empty = c.time(f.reload_time, "ReloadTime");
			d.reload_tactical = d.reload_empty;
			d.reload_delay = c.time(f.reload_delay, "ReloadDelay");
			if (d.reload_empty <= 0 && d.magazine_capacity > 0) {
				c.fail("ReloadTime", "must be > 0 for rtSingleBullet (one shell per ReloadTime)");
			}
			break;
		default:
			if (d.magazine_capacity > 0 && !d.unlimited_ammo) {
				c.fail("ReloadType", "is unknown for a weapon with a magazine");
			}
			break;
	}
	// SOURCE: notes R-A3 F (the ammo goes in at R x ReloadThreshold of the reload time R).
	d.reload_commit_tactical = scale_units(d.reload_tactical, data_decimal(d.reload_threshold));
	d.reload_commit_empty = scale_units(d.reload_empty, data_decimal(d.reload_threshold));
	d.switch_cancels_reload = f.reload_logic == "rlWeaponSwitchCancelsUnfinishedReload";
	d.always_auto_reload = f.always_auto_reload;
	d.hold_off_reload_until_fire_release = f.hold_off_reload_until_fire_release;

	d.deploy_time = c.time(p_def.deploy_time, "DeployTime");
	d.alt_deploy_time = c.time(p_def.alt_deploy_time, "AltDeployTime");
	d.alt_deploy_id = p_def.alt_deploy_id;
	d.zoom_blocked_after_deploy = c.time(p_def.disable_zoom_on_deploy_time, "DisableZoomOnDeployTime");
	d.supported_shooting = p_def.can_be_in_supported_shooting;
	d.support_delay_stand = c.range(p_def.support_delay_stand, 0.0f, 60.0f, "SupportDelayStand");
	d.support_delay_prone = c.range(p_def.support_delay_prone, 0.0f, 60.0f, "SupportDelayProne");
	d.breath_control = p_def.enable_breath_control;
	d.melee_canned_animation = p_def.melee_canned_animation;
	d.melee_sphere_damage = p_def.melee_sphere_damage;
	if (p_def.aiming.present) {
		for (size_t s = 0; s < 3; ++s) {
			d.aim_steadiness[s] =
					c.range(p_def.aiming.poses[s].aim_steadiness, 0.0f, 10.0f, "AimingPoseData.AimSteadiness");
		}
		// INFERRED: zoom level 1 is the aimed level, as the look rates read it; level 0 has no scope sway (notes R-C4
		// B3). Settle: a note on the zoom index while aimed with more than two levels.
		if (p_def.aiming.zoom_levels.size() > 1) {
			const core::gameplay::ZoomLook &z = p_def.aiming.zoom_levels[1];
			d.has_scope_sway = true;
			d.scope_sway = ScopeSwayLevel{ c.range(z.sway_pitch, -1.0f, 1.0f, "ZoomLevelData.SwayPitchMultiplier"),
				c.range(z.sway_yaw, -1.0f, 1.0f, "ZoomLevelData.SwayYawMultiplier"),
				c.range(z.supported_sway_pitch, -1.0f, 1.0f, "ZoomLevelData.SupportedSwayPitchMultiplier"),
				c.range(z.supported_sway_yaw, -1.0f, 1.0f, "ZoomLevelData.SupportedSwayYawMultiplier"),
				c.range(z.time_pitch, -10.0f, 10.0f, "ZoomLevelData.TimePitchMultiplier"),
				c.range(z.time_yaw, -10.0f, 10.0f, "ZoomLevelData.TimeYawMultiplier") };
		}
	}

	d.sway = p_def.sway.state;
	for (size_t s = 0; s < 3; ++s) {
		for (size_t z = 0; z < 2; ++z) {
			const std::string where = std::string("GunSway ") + kStanceName[s] + " " + kZoomName[z];
			const SwayState &st = d.sway[s][z];
			for (size_t m = 0; m < size_t(SwayMove::Count); ++m) {
				c.dispersion(st.move[m], where + " " + kMoveName[m]);
			}
			const Recoil &r = st.recoil;
			c.signed_angle(r.up_per_shot, where + " RecoilAmplitudeIncPerShot");
			c.angle(r.up_max, where + " RecoilAmplitudeMax");
			c.signed_angle(r.horizontal_min, where + " HorizontalRecoilAmplitudeIncPerShotMin");
			c.signed_angle(r.horizontal_max, where + " HorizontalRecoilAmplitudeIncPerShotMax");
			c.angle(r.horizontal_amplitude_max, where + " HorizontalRecoilAmplitudeMax");
			c.rate(r.decrease_factor, where + " RecoilAmplitudeDecreaseFactor");
		}
	}
	for (size_t z = 0; z < 2; ++z) {
		d.suppression_modifier[z] = p_def.sway.suppression[z];
		c.modifier(d.suppression_modifier[z], std::string("GunSway suppression ") + kZoomName[z]);
	}
	if (p_def.sway.conditional.size() > 64) {
		c.fail("GunSwayData.Modifiers", "has " + std::to_string(p_def.sway.conditional.size()) + " conditional modifiers (limit 64)");
	}
	for (size_t i = 0; i < p_def.sway.conditional.size() && i < 64; ++i) {
		const core::gameplay::SwayGatedModifier &g = p_def.sway.conditional[i];
		WeaponSimDef::Conditional cm;
		cm.only_supported = g.only_in_supported_shooting;
		cm.only_light = g.only_on_weapon_light_enabled;
		cm.mod = g.mod;
		for (size_t s = 0; s < 3; ++s) {
			for (size_t z = 0; z < 2; ++z) {
				c.modifier(cm.mod[s][z], "GunSway conditional modifier " + g.unlock);
			}
		}
		d.conditional.push_back(cm);
	}
	d.first_shot_recoil_multiplier = c.factor(p_def.sway.first_shot_recoil_multiplier, "FirstShotRecoilMultiplier");
	d.shooting_recoil_decrease_scale = c.factor(p_def.sway.shooting_recoil_decrease_scale, "ShootingRecoilDecreaseScale");
	for (size_t z = 0; z < 2; ++z) {
		d.deviation_scale[z] =
				c.factor(p_def.sway.deviation_scale[z], std::string("DeviationScaleFactor") + kZoomName[z]);
		d.gameplay_deviation_scale[z] = c.factor(
				p_def.sway.gameplay_deviation_scale[z], std::string("GameplayDeviationScaleFactor") + kZoomName[z]);
	}
	d.camera_spring_constant = c.factor(p_def.sway.camera_spring_constant, "CameraRecoilData.SpringConstant");
	d.camera_spring_damping = c.range(p_def.sway.camera_spring_damping, 0.0f, 1.0f, "CameraRecoilData.SpringDamping");
	d.camera_spring_min_threshold_angle =
			c.angle(p_def.sway.camera_spring_min_threshold_angle, "CameraRecoilData.SpringMinThresholdAngle");
	for (size_t s = 0; s < 3; ++s) {
		d.pellet_cone[s] = f.weapon_dispersion[s];
		c.dispersion(d.pellet_cone[s], std::string("SoldierWeaponDispersion ") + kStanceName[s]);
	}

	d.projectile = make_projectile(c, p_def, p_materials);
	d.muzzle = make_explosion(c, p_def.muzzle_explosion, p_materials, "ShotConfigData.MuzzleExplosion");
	d.projectile.guidance = make_guidance(c, p_def.projectile);
	d.locking = make_locking(c, p_def.locking);
	d.projectile.guidance.present =
			d.projectile.guidance.present || (d.locking.present && d.projectile.kind == ProjectileKind::Missile);
	if (!c.ok()) {
		return c.error();
	}
	return d;
}

core::Result<std::shared_ptr<const WeaponTable>> make_weapon_table(std::span<const core::gameplay::WeaponDef> p_defs,
		std::shared_ptr<const SurfaceMaterialTable> p_materials, const WeaponTableOptions &p_options) {
	if (p_materials == nullptr) {
		return core::make_error("make_weapon_table: no SurfaceMaterialTable");
	}
	if (p_defs.size() >= size_t(kNoWeapon)) {
		return core::make_error("make_weapon_table: " + std::to_string(p_defs.size()) + " defs (limit " + std::to_string(kNoWeapon - 1) + ")");
	}
	if (!std::isfinite(p_options.sprint_recover_seconds) || p_options.sprint_recover_seconds < 0 || p_options.sprint_recover_seconds > 60) {
		return core::make_error("make_weapon_table: sprint recover time " + std::to_string(p_options.sprint_recover_seconds) + " s is outside [0, 60]");
	}
	if (!std::isfinite(p_options.mechanics.bullet_damage_modifier) || p_options.mechanics.bullet_damage_modifier < 0 ||
			p_options.mechanics.bullet_damage_modifier > kMaxFactor) {
		return core::make_error("make_weapon_table: Mechanics bullet damage modifier out of range");
	}
	auto table = std::make_shared<WeaponTable>();
	table->defs.reserve(p_defs.size());
	for (const core::gameplay::WeaponDef &w : p_defs) {
		core::Result<WeaponSimDef> d = make_weapon_sim_def(w, *p_materials);
		if (!d) {
			return d.error();
		}
		table->defs.push_back(std::move(*d));
	}
	if (p_options.variants.size() > table->defs.size()) {
		return core::make_error("make_weapon_table: variants for " + std::to_string(p_options.variants.size()) +
				" defs, the table has " + std::to_string(table->defs.size()));
	}
	for (size_t d = 0; d < p_options.variants.size(); ++d) {
		if (p_options.variants[d].size() > kMaxWeaponVariants) {
			return core::make_error("make_weapon_table: " + table->defs[d].variant + " has " +
					std::to_string(p_options.variants[d].size()) + " variants (limit " +
					std::to_string(kMaxWeaponVariants) + ")");
		}
	}
	table->variants.assign(p_options.variants.begin(), p_options.variants.end());
	table->materials = std::move(p_materials);
	table->mechanics = p_options.mechanics;
	table->infinite_magazine = p_options.infinite_magazine;
	table->exact_aim = p_options.exact_aim;
	table->sprint_recover_time = seconds_to_units(data_decimal(p_options.sprint_recover_seconds));
	table->supported_shooting = p_options.supported_shooting;
	table->hash = weapon_table_hash(*table);
	return std::shared_ptr<const WeaponTable>(std::move(table));
}

uint64_t weapon_table_hash(const WeaponTable &p_table) {
	detail::Fnv64 h;
	h.add(uint64_t(p_table.defs.size()));
	for (const WeaponSimDef &d : p_table.defs) {
		hash_def(h, d);
	}
	if (p_table.materials != nullptr) {
		for (size_t z = 0; z < kHitZoneCount; ++z) {
			h.add(p_table.materials->zone_property(HitZone(z)));
		}
	}
	hash_mechanics(h, p_table.mechanics);
	h.add(p_table.infinite_magazine);
	if (p_table.exact_aim) {
		h.add(p_table.exact_aim);
	}
	h.add(p_table.sprint_recover_time);
	if (p_table.supported_shooting.present) {
		for (const SupportRays &r : { p_table.supported_shooting.stand, p_table.supported_shooting.crouch }) {
			h.add(r.above_offset);
			h.add(r.above_length);
			h.add(r.below_offset);
			h.add(r.below_length);
		}
		h.add(p_table.supported_shooting.max_yaw_deg);
		h.add(p_table.supported_shooting.disable_firing_while_deploying);
	}
	if (!p_table.variants.empty()) {
		h.add(uint64_t(p_table.variants.size()));
		for (const std::vector<WeaponSimDef> &v : p_table.variants) {
			h.add(uint64_t(v.size()));
			for (const WeaponSimDef &d : v) {
				hash_def(h, d);
			}
		}
	}
	return h.value();
}

uint64_t weapon_sim_def_hash(const WeaponSimDef &p_def) {
	detail::Fnv64 h;
	hash_def(h, p_def);
	return h.value();
}

std::vector<std::string> weapon_sim_def_diff(const WeaponSimDef &p_a, const WeaponSimDef &p_b) {
	std::vector<std::pair<const char *, uint64_t>> a;
	def_groups(p_a, [&](const char *p_name, auto &&p_add) {
		detail::Fnv64 h;
		p_add(h);
		a.emplace_back(p_name, h.value());
	});
	std::vector<std::string> out;
	size_t i = 0;
	def_groups(p_b, [&](const char *p_name, auto &&p_add) {
		detail::Fnv64 h;
		p_add(h);
		if (a[i++].second != h.value()) {
			out.emplace_back(p_name);
		}
	});
	return out;
}

core::Result<WeaponVariants> make_weapon_variants(const WeaponSimDef &p_plain,
		std::span<const WeaponVariantPart> p_parts, const WeaponVariantResolve &p_resolve,
		const SurfaceMaterialTable &p_materials) {
	WeaponVariants out;
	const std::string where = "make_weapon_variants " + p_plain.variant;
	const size_t parts = p_parts.size();
	std::vector<size_t> base(parts);
	for (size_t p = 0; p < parts; ++p) {
		const WeaponVariantPart &part = p_parts[p];
		if (part.unlocks.size() > kMaxWeaponVariants ||
				(part.base != kNoVariantOption && part.base >= part.unlocks.size())) {
			return core::make_error(where + ": part " + std::to_string(p) + " has " +
					std::to_string(part.unlocks.size()) + " options and base " + std::to_string(part.base));
		}
		base[p] = part.base;
	}
	std::map<std::vector<size_t>, WeaponSimDef> known;
	const auto sim_of = [&](const std::vector<size_t> &p_options) -> core::Result<WeaponSimDef> {
		if (const auto it = known.find(p_options); it != known.end()) {
			return it->second;
		}
		std::vector<std::string> unlocks;
		for (size_t p = 0; p < parts; ++p) {
			if (p_options[p] != kNoVariantOption) {
				unlocks.push_back(p_parts[p].unlocks[p_options[p]]);
			}
		}
		++out.resolves;
		core::Result<core::gameplay::WeaponDef> def = p_resolve(unlocks);
		if (!def) {
			return core::error_at(where, def.error());
		}
		core::Result<WeaponSimDef> sim = make_weapon_sim_def(*def, p_materials);
		if (!sim) {
			return core::error_at(where, sim.error());
		}
		known.emplace(p_options, *sim);
		return sim;
	};
	core::Result<WeaponSimDef> unpicked = sim_of(base);
	if (!unpicked) {
		return unpicked.error();
	}
	const uint64_t unpicked_hash = weapon_sim_def_hash(*unpicked);
	std::vector<std::vector<size_t>> reps(parts);
	out.map.classes.resize(parts);
	out.map.radix.resize(parts);
	size_t combos = 1;
	for (size_t p = 0; p < parts; ++p) {
		std::vector<uint64_t> hashes{ unpicked_hash };
		out.map.classes[p].assign(p_parts[p].unlocks.size(), 0);
		for (size_t o = 0; o < p_parts[p].unlocks.size(); ++o) {
			std::vector<size_t> options = base;
			options[p] = o;
			core::Result<WeaponSimDef> d = sim_of(options);
			if (!d) {
				return d.error();
			}
			const uint64_t h = weapon_sim_def_hash(*d);
			const size_t at = size_t(std::find(hashes.begin(), hashes.end(), h) - hashes.begin());
			if (at == hashes.size()) {
				hashes.push_back(h);
				reps[p].push_back(o);
			}
			out.map.classes[p][o] = uint8_t(at);
		}
		out.map.radix[p] = uint8_t(hashes.size());
		combos *= hashes.size();
		if (combos > kMaxWeaponVariantCombos) {
			return core::make_error(
					where + ": more than " + std::to_string(kMaxWeaponVariantCombos) + " accessory combinations");
		}
	}
	const uint64_t plain_hash = weapon_sim_def_hash(p_plain);
	std::vector<uint64_t> variant_hashes;
	out.map.combo_variant.resize(combos);
	for (size_t c = 0; c < combos; ++c) {
		std::vector<size_t> options = base;
		size_t rest = c;
		for (size_t p = 0; p < parts; ++p) {
			const size_t cls = rest % out.map.radix[p];
			rest /= out.map.radix[p];
			if (cls != 0) {
				options[p] = reps[p][cls - 1];
			}
		}
		core::Result<WeaponSimDef> d = sim_of(options);
		if (!d) {
			return d.error();
		}
		const uint64_t h = weapon_sim_def_hash(*d);
		if (h == plain_hash) {
			out.map.combo_variant[c] = 0;
			continue;
		}
		const size_t at = size_t(std::find(variant_hashes.begin(), variant_hashes.end(), h) - variant_hashes.begin());
		if (at == variant_hashes.size()) {
			if (variant_hashes.size() >= kMaxWeaponVariants) {
				return core::make_error(
						where + ": more than " + std::to_string(kMaxWeaponVariants) + " distinct variants");
			}
			variant_hashes.push_back(h);
			out.defs.push_back(std::move(*d));
		}
		out.map.combo_variant[c] = uint8_t(at + 1);
	}
	return out;
}

uint8_t weapon_variant(const WeaponVariantMap &p_map, std::span<const size_t> p_options) {
	size_t combo = 0, stride = 1;
	for (size_t p = 0; p < p_map.radix.size(); ++p) {
		const size_t o = p < p_options.size() ? p_options[p] : kNoVariantOption;
		const size_t cls = o < p_map.classes[p].size() ? p_map.classes[p][o] : 0u;
		combo += cls * stride;
		stride *= p_map.radix[p];
	}
	return combo < p_map.combo_variant.size() ? p_map.combo_variant[combo] : uint8_t(0);
}

double sim_shot_interval_seconds(const WeaponSimDef &p_def, uint8_t p_mode) {
	if (p_mode >= p_def.mode_count) {
		return 0;
	}
	const FireModeDef &m = p_def.modes[p_mode];
	SimTime t = m.interval;
	if (m.logic == FireLogic::SingleWithBoltAction) {
		t = std::max(t, p_def.bolt_cycle);
	}
	return units_to_seconds(t);
}

double sim_effective_rpm(const WeaponSimDef &p_def, uint8_t p_mode) {
	const double t = sim_shot_interval_seconds(p_def, p_mode);
	return t > 0 ? 60.0 / t : 0.0;
}

}
