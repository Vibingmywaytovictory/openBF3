#include "bf3/sim/weapons/ballistics.h"

#include "bf3/core/level/collision_soup.h"
#include "bf3/sim/vehicles/vehicle_damage.h"
#include "bf3/sim/vehicles/vehicle_targets.h"
#include "bf3/sim/weapons/spread_recoil.h"
#include "bf3/sim/weapons/surface_materials.h"
#include "bf3/sim/weapons/weapon_rng.h"
#include "weapons_internal.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace bf3::sim::weapons {

// SOURCE: notes R-A4 4 (the penetrable bit, NeverPenetrate's veto, later hits x DamagePenetrationMultiplier).
bool passes_static_surface(const SurfaceMaterialTable *p_materials, const ProjectileSimDef &p_projectile,
		uint32_t p_material, float &r_factor) {
	if (p_materials == nullptr || p_projectile.never_penetrate_any) {
		return false;
	}
	const SurfacePair pair = p_materials->static_pair(p_material);
	if (!pair.resolved || !pair.penetrable) {
		return false;
	}
	const core::gameplay::DamageRelation rel = p_materials->relation(p_projectile.property, pair.property);
	if (rel.has_penetration && rel.never_penetrate) {
		return false;
	}
	r_factor = rel.present ? rel.penetration_multiplier : 1.0f;
	return true;
}

namespace {

using core::gameplay::WorkBudget;
using namespace detail;

constexpr int kMaxSegmentsPerStep = 64;
constexpr double kRecastSkip = 1e-3;
constexpr double kBounceLift = 1e-2;
constexpr float kRaycastBehind = 0.1f;

struct Env {
	const WeaponTable &table;
	const BallisticsLimits &limits;
	const CollisionWorld &world;
	const HitTargetProvider &targets;
	TargetQueryKind kind;
	WorkBudget &budget;
	ProjectileStepOutput &out;
	const GuidanceTargets *guidance = nullptr;
	DVec3 lo{};
	DVec3 hi{};
	bool exhausted = false;

	bool charge(size_t p_units) {
		if (exhausted || !budget.charge(p_units).ok()) {
			exhausted = true;
			out.budget_exhausted = true;
			return false;
		}
		return true;
	}
	const SurfaceMaterialTable *materials() const { return table.materials.get(); }
};

void free_state(const Projectile &p_p, double p_gravity, SimTime p_time, DVec3 &r_pos, DVec3 &r_vel) {
	const double tau = units_to_seconds(p_time - p_p.base_time);
	r_pos = { p_p.base_position[0] + p_p.base_velocity[0] * tau, p_p.base_position[1] + p_p.base_velocity[1] * tau + 0.5 * p_gravity * tau * tau,
		p_p.base_position[2] + p_p.base_velocity[2] * tau };
	r_vel = { p_p.base_velocity[0], p_p.base_velocity[1] + p_gravity * tau, p_p.base_velocity[2] };
}

void rebase(Projectile &r_p, SimTime p_time, const DVec3 &p_pos, const DVec3 &p_vel) {
	r_p.time = p_time;
	r_p.base_time = p_time;
	r_p.base_position = p_pos;
	r_p.base_velocity = p_vel;
	r_p.position = p_pos;
	r_p.velocity = p_vel;
}

struct SegmentEnd {
	SimTime time = 0;
	DVec3 position{};
	DVec3 velocity{};
	bool rebase = false;
	bool engine = false;
	MissileGuide guide{};
	bool detonate = false;
};

bool guided(const Projectile &p_p, const ProjectileSimDef &p_d) {
	return p_d.kind == ProjectileKind::Missile && p_d.guidance.present &&
			(p_p.guide.target != kNoLockTarget || p_p.guide.has_static);
}

SegmentEnd guided_update(
		const Projectile &p_p, const ProjectileSimDef &p_d, SimTime p_until, const GuidanceTargets *p_targets) {
	SegmentEnd e;
	e.time = p_until;
	e.rebase = true;
	const double dt = units_to_seconds(p_until - p_p.time);
	const double flight = units_to_seconds(p_until - p_p.spawn_time);
	std::optional<GuidanceTarget> target;
	if (p_p.guide.target != kNoLockTarget && p_targets != nullptr) {
		target = p_targets->guidance_target(p_p.guide.target);
	}
	const MissileStep s =
			step_guided_missile(p_d, p_p.guide, p_p.position, p_p.velocity, flight, dt, p_until, target, p_p.seed);
	e.velocity = s.velocity;
	e.position = add(p_p.position, scale(s.velocity, dt));
	e.engine = s.engine;
	e.guide = s.guide;
	e.detonate = s.detonate;
	return e;
}

// SOURCE: notes R2-G4 A unguided (gravity before burnout only with ApplyGravityWhenGuided, thrust to MaxSpeed from
// EngineTimeToIgnition for EngineTimeToLive, then |v| - Drag and gravity).
// INFERRED: one step per 30 Hz update (Drag is per update), as R2-G4 A infers. Settle: a note on the missile update rate.
SegmentEnd missile_update(const Projectile &p_p, const ProjectileSimDef &p_d, SimTime p_until) {
	SegmentEnd e;
	e.time = p_until;
	e.rebase = true;
	const double dt = units_to_seconds(p_until - p_p.time);
	const double flight = units_to_seconds(p_until - p_p.spawn_time);
	const double ignition = units_to_seconds(p_d.engine_ignition);
	const double burnout = ignition + units_to_seconds(p_d.engine_time_to_live);
	const double gravity = double(p_d.gravity);
	DVec3 v = p_p.velocity;
	if (flight > burnout) {
		v = with_speed(v, std::max(length(v) - double(p_d.drag), 0.0));
		v[1] += gravity * dt;
	} else {
		if (p_d.gravity_when_guided) {
			v[1] += gravity * dt;
		}
		if (flight >= ignition) {
			e.engine = true;
			v = with_speed(v, std::min(length(v) + double(p_d.engine_acceleration) * dt, double(p_d.max_speed)));
		}
	}
	if (length(v) > double(p_d.max_speed)) {
		v = with_speed(v, p_d.max_speed);
	}
	e.velocity = v;
	e.position = add(p_p.position, scale(v, dt));
	return e;
}

SegmentEnd next_segment(const Projectile &p_p, const ProjectileSimDef &p_d, SimTime p_limit,
		const GuidanceTargets *p_targets = nullptr) {
	if (guided(p_p, p_d)) {
		return guided_update(p_p, p_d, p_limit, p_targets);
	}
	if (p_d.kind == ProjectileKind::Missile) {
		return missile_update(p_p, p_d, p_limit);
	}
	SegmentEnd e;
	e.time = p_limit;
	free_state(p_p, double(p_d.gravity), e.time, e.position, e.velocity);
	return e;
}

struct SegResult {
	enum class Kind : uint8_t { None, Static, Target } kind = Kind::None;
	double fraction = 2.0;
	StaticHit stat;
	TargetHit target;
};

ImpactEvent impact_of(const Projectile &p_p, ImpactKind p_kind, SimTime p_time, const DVec3 &p_pos, const Vec3 &p_normal, const DVec3 &p_vel) {
	ImpactEvent e;
	e.time = p_time;
	e.position = to_f(p_pos);
	e.normal = p_normal;
	e.velocity = to_f(p_vel);
	e.player_slot = p_p.player_slot;
	e.shot_index = p_p.shot_index;
	e.def = p_p.def;
	e.pellet = p_p.pellet;
	e.kind = p_kind;
	return e;
}

void describe_static(const Env &p_env, const Projectile &p_p, const StaticHit &p_h, ImpactEvent &r_e) {
	const DVec3 at{ double(r_e.position[0]), double(r_e.position[1]), double(r_e.position[2]) };
	r_e.distance = float(p_env.table.mechanics.falloff_basis == FalloffBasis::PathLength ? p_p.path_length
																						 : length(sub(at, p_p.origin)));
	r_e.penetration = p_p.damage_scale;
	r_e.grid_pair = p_h.tag.material & core::level::kMaterialPairMask;
	r_e.material_value = p_h.tag.material;
	r_e.surface = p_h.tag.surface;
	r_e.layer = p_h.layer;
	r_e.object = p_h.object;
	if (const SurfaceMaterialTable *m = p_env.materials()) {
		const SurfacePair pair = m->static_pair(p_h.tag.material);
		r_e.physics_material = pair.physics_material;
		r_e.physics_property = pair.property;
	}
}

bool passes_surface(const Env &p_env, const ProjectileSimDef &p_d, const StaticHit &p_h, float &r_factor) {
	return passes_static_surface(p_env.materials(), p_d, p_h.tag.material, r_factor);
}

bool first_target(Env &r_env, const Projectile &p_p, const Vec3 &p_a, const Vec3 &p_b, SimTime p_t0, SimTime p_t1, TargetHit &r_hit) {
	TargetQuery q;
	q.time_start = p_t0;
	q.time_end = p_t1;
	q.player_slot = p_p.player_slot;
	q.shot_index = p_p.shot_index;
	q.def = p_p.def;
	q.pellet = p_p.pellet;
	q.kind = r_env.kind;

	q.from = p_a;
	q.to = p_b;
	q.radius = 0.0f;
	q.has_segment = true;
	const std::span<const HitTarget> list = r_env.targets.targets_for(q);
	bool any = false;
	float best = 2.0f;
	for (const HitTarget &t : list) {
		if (!r_env.charge(1 + size_t(std::min<uint8_t>(t.capsule_count, kMaxZoneCapsules)))) {
			return false;
		}
		TargetHit h;
		if (!segment_target(p_a, p_b, t, h)) {
			continue;
		}
		// INFERRED: a DeactivateIfBehindWall capsule is skipped when the static world lies between the shot origin and the
		// hit. Settle: a note on that capsule flag.
		if ((h.capsule_flags & zone_capsule_flags::kDeactivateIfBehindWall) != 0) {
			const Vec3 o = to_f(p_p.origin);
			const Vec3 d{ h.position[0] - o[0], h.position[1] - o[1], h.position[2] - o[2] };
			StaticHit blocker;
			if (r_env.charge(1) && r_env.world.ray(o, d, query_mask::kProjectile, &blocker) && blocker.fraction < 0.999f) {

				HitTarget rest = t;
				uint8_t n = 0;
				for (uint8_t i = 0; i < t.capsule_count && i < kMaxZoneCapsules; ++i) {
					if ((t.capsules[i].flags & zone_capsule_flags::kDeactivateIfBehindWall) == 0) {
						rest.capsules[n++] = t.capsules[i];
					}
				}
				rest.capsule_count = n;
				if (!segment_target(p_a, p_b, rest, h)) {
					continue;
				}
			}
		}
		if (h.fraction < best) {
			best = h.fraction;
			r_hit = h;
			any = true;
		}
	}
	return any;
}

SegResult test_segment(Env &r_env, Projectile &r_p, const ProjectileSimDef &p_d, const DVec3 &p_a, const DVec3 &p_b, SimTime p_t0, SimTime p_t1,
		uint8_t &r_recasts) {
	SegResult r;
	const Vec3 af = to_f(p_a);
	const Vec3 bf = to_f(p_b);
	const DVec3 seg = sub(p_b, p_a);
	const double seg_len = length(seg);
	TargetHit th;
	double target_fraction = 2.0;
	if (first_target(r_env, r_p, af, bf, p_t0, p_t1, th)) {
		target_fraction = th.fraction;
	}
	if (r_env.exhausted) {
		return r;
	}
	if (seg_len <= 0) {
		if (target_fraction <= 1.0) {
			r.kind = SegResult::Kind::Target;
			r.fraction = target_fraction;
			r.target = th;
		}
		return r;
	}
	double base = 0.0;
	for (;;) {
		const DVec3 from = add(p_a, scale(seg, base));
		const Vec3 fromf = to_f(from);
		const Vec3 delta = to_f(sub(p_b, from));
		StaticHit h;
		if (!r_env.world.ray(fromf, delta, query_mask::kProjectile, &h)) {
			break;
		}
		const double f = base + double(h.fraction) * (1.0 - base);
		if (f >= target_fraction) {
			break;
		}
		const bool invisible = (h.tag.flags & core::level::kSoupInvisible) != 0;
		float factor = 1.0f;
		const bool penetrate = !invisible && passes_surface(r_env, p_d, h, factor);
		if ((invisible || penetrate) && r_recasts < r_env.limits.max_recasts) {
			if (!r_env.charge(1)) {
				return r;
			}
			++r_recasts;
			if (invisible) {
				++r_env.out.invisible_passes;
			} else {
				++r_env.out.penetrations;
				++r_p.passes;
				const SimTime t = p_t0 + SimTime(std::llround(f * double(p_t1 - p_t0)));
				ImpactEvent e = impact_of(r_p, ImpactKind::Static, t, add(p_a, scale(seg, f)), h.normal, r_p.velocity);
				describe_static(r_env, r_p, h, e);
				e.penetrated = true;
				r_env.out.impacts.push_back(e);
				// SOURCE: notes R-A4 3 and TV4: a hit uses the running scale, and its multiplier scales the next hit.
				r_p.damage_scale *= factor;
			}
			base = std::min(1.0, f + kRecastSkip / seg_len);
			if (base >= 1.0) {
				break;
			}
			continue;
		}
		r.kind = SegResult::Kind::Static;
		r.fraction = f;
		r.stat = h;
		return r;
	}
	if (target_fraction <= 1.0) {
		r.kind = SegResult::Kind::Target;
		r.fraction = target_fraction;
		r.target = th;
	}
	return r;
}

void blast(Env &r_env, const Projectile &p_p, const ExplosionSimDef &p_x, bool p_dud, const DVec3 &p_pos, const Vec3 &p_normal, SimTime p_time) {
	if (!p_x.present) {
		return;
	}
	TargetQuery q;
	q.time_start = p_time;
	q.time_end = p_time;
	q.player_slot = p_p.player_slot;
	q.shot_index = p_p.shot_index;
	q.def = p_p.def;
	q.pellet = p_p.pellet;
	q.kind = TargetQueryKind::Blast;

	q.from = to_f(p_pos);
	q.to = q.from;
	q.radius = p_x.gather_radius();
	q.has_segment = true;
	const std::span<const HitTarget> list = r_env.targets.targets_for(q);
	const Mechanics &mech = r_env.table.mechanics;
	const DVec3 eye = add(p_pos, scale(to_d(p_normal), 0.05));
	for (const HitTarget &t : list) {
		const uint8_t n = std::min<uint8_t>(t.capsule_count, kMaxZoneCapsules);
		if (!r_env.charge(1 + size_t(n))) {
			return;
		}
		// INFERRED: the blast distance is to the nearest capsule surface (R-G4 1 names the entity's reference point).
		// Settle: a note on the explosion's reference point.
		double best = 1e300;
		HitZone zone = HitZone::Body;
		uint8_t capsule = 0;
		for (uint8_t i = 0; i < n; ++i) {
			const ZoneCapsule &c = t.capsules[i];
			const DVec3 a = to_d(c.a), b = to_d(c.b);
			const DVec3 ab = sub(b, a);
			const double l2 = dot(ab, ab);
			const double s = l2 > 0 ? std::clamp(dot(sub(p_pos, a), ab) / l2, 0.0, 1.0) : 0.0;
			const double d = std::max(0.0, length(sub(p_pos, add(a, scale(ab, s)))) - double(c.radius));
			if (d < best) {
				best = d;
				zone = c.zone;
				capsule = c.capsule;
			}
		}
		// INFERRED: the unspot rule's affected list (notes R16-GD-smoke B3) is the targets this blast gathers.
		// Settle: notes R16-GD-smoke B5 (unconfirmed).
		if ((p_x.unspots || p_x.spots) && best <= double(p_x.gather_radius())) {
			r_env.out.spot_reach.push_back(BlastReachEvent{ p_p.player_slot, p_p.shot_index, p_p.def, p_p.variant,
					p_dud, t.id, p_x.unspots, p_x.spots, p_x.unspottable_time });
		}
		const double base = blast_damage(p_x, best, mech.blast_falloff);
		if (!(base > 0) || (t.spawn_protected && mech.spawn_protection_blocks)) {
			continue;
		}
		// STAND-IN: blocked when no ray from 0.05 m off the surface reaches a capsule centre. Settle: a note on the
		// explosion occlusion query.
		if (mech.blast_occlusion && !p_x.disable_occlusion) {
			bool visible = false;
			for (uint8_t i = 0; i < n && !visible; ++i) {
				if (!r_env.charge(1)) {
					return;
				}
				const ZoneCapsule &c = t.capsules[i];
				const DVec3 centre = scale(add(to_d(c.a), to_d(c.b)), 0.5);
				visible = !r_env.world.ray(to_f(eye), to_f(sub(centre, eye)), query_mask::kCollision, nullptr);
			}
			if (!visible) {
				continue;
			}
		}
		DamageEvent e;
		e.time = p_time;
		e.attacker_slot = p_p.player_slot;
		e.target = t.id;
		e.shot_index = p_p.shot_index;
		e.def = p_p.def;
		e.pellet = p_p.pellet;
		e.kind = p_dud ? DamageKind::DudBlast : DamageKind::Blast;
		e.zone = zone;
		e.capsule = capsule;
		e.distance = float(best);
		e.base = float(base);
		e.multiplier = p_x.zone_multiplier[size_t(zone)];
		e.penetration = 1.0f;
		// SOURCE: notes R-G4 1 material and its checker (D x DamageProtectionMultiplier, 0 below DamageProtectionThreshold).
		e.amount = vehicles::material_relation_damage(float(base), e.multiplier, p_x.zone_threshold[size_t(zone)]);
		if (e.amount > 0.0f || t.id >= vehicles::kVehicleTargetIdBase) {
			r_env.out.damage.push_back(e);
		}
	}
}

void detonate(Env &r_env, const Projectile &p_p, const ProjectileSimDef &p_d, const DVec3 &p_pos, const Vec3 &p_normal, SimTime p_time, bool p_timeout) {
	// SOURCE: notes R2-G4 A (the Explosion once TimeToArm has run, else the DudExplosion).
	const bool armed = p_time - p_p.spawn_time >= p_d.time_to_arm;
	DetonationEvent e;
	e.time = p_time;
	e.position = to_f(p_pos);
	e.normal = p_normal;
	e.player_slot = p_p.player_slot;
	e.shot_index = p_p.shot_index;
	e.def = p_p.def;
	e.variant = p_p.variant;
	e.dud = !armed;
	e.timeout = p_timeout;
	r_env.out.detonations.push_back(e);
	blast(r_env, p_p, armed ? p_d.explosion : p_d.dud, !armed, p_pos, p_normal, p_time);
}

void damage_on_target(Env &r_env, const Projectile &p_p, const ProjectileSimDef &p_d, const TargetHit &p_h, const DVec3 &p_pos, SimTime p_time) {
	const Mechanics &mech = r_env.table.mechanics;
	const bool explosive = p_d.kind == ProjectileKind::Missile || p_d.explosion.present;
	DamageEvent e;
	e.time = p_time;
	e.attacker_slot = p_p.player_slot;
	e.target = p_h.target;
	e.shot_index = p_p.shot_index;
	e.def = p_p.def;
	e.pellet = p_p.pellet;
	e.kind = explosive ? DamageKind::Direct : DamageKind::Bullet;
	e.impact_type = p_d.impact_type;
	e.zone = p_h.zone;
	e.capsule = p_h.capsule;
	const double dist = mech.falloff_basis == FalloffBasis::PathLength ? p_p.path_length : length(sub(p_pos, p_p.origin));
	e.distance = float(dist);
	e.base = float(p_d.kind == ProjectileKind::Missile ? double(p_d.direct_damage) : falloff_damage(p_d, dist));
	e.multiplier = p_d.zone[size_t(p_h.zone)].protection_multiplier * mech.bullet_damage_modifier;
	e.penetration = p_p.damage_scale;
	e.amount = e.base * e.multiplier * e.penetration;
	if (e.amount > 0) {
		r_env.out.damage.push_back(e);
	}
}

bool outside(const Env &p_env, const DVec3 &p_pos) {
	for (size_t k = 0; k < 3; ++k) {
		if (!(p_pos[k] >= p_env.lo[k] && p_pos[k] <= p_env.hi[k])) {
			return true;
		}
	}
	return false;
}

bool fly(Env &r_env, Projectile &r_p, SimTime p_t_end) {
	if (r_p.def >= r_env.table.defs.size()) {
		return false;
	}
	const ProjectileSimDef &d = r_env.table.def(r_p.def, r_p.variant).projectile;
	if (r_p.time >= p_t_end) {
		return true;
	}
	const SimTime expiry = r_p.spawn_time + d.time_to_live;
	if (d.instant_hit) {

		if (!r_env.charge(1)) {
			return true;
		}
		const DVec3 b = add(r_p.position, scale(r_p.velocity, units_to_seconds(d.time_to_live)));
		uint8_t recasts = 0;
		const SegResult r = test_segment(r_env, r_p, d, r_p.position, b, r_p.time, r_p.time, recasts);
		if (r_env.exhausted) {
			return true;
		}
		const DVec3 pos = add(r_p.position, scale(sub(b, r_p.position), r.fraction <= 1.0 ? r.fraction : 1.0));
		if (r.kind == SegResult::Kind::Target) {
			ImpactEvent e = impact_of(r_p, ImpactKind::Target, r_p.time, pos, r.target.normal, r_p.velocity);
			e.target = r.target.target;
			e.zone = r.target.zone;
			e.physics_property = r.target.property;
			r_env.out.impacts.push_back(e);
			damage_on_target(r_env, r_p, d, r.target, pos, r_p.time);
		} else if (r.kind == SegResult::Kind::Static) {
			ImpactEvent e = impact_of(r_p, ImpactKind::Static, r_p.time, pos, r.stat.normal, r_p.velocity);
			describe_static(r_env, r_p, r.stat, e);
			r_env.out.impacts.push_back(e);
		}
		return false;
	}
	const SimTime limit = std::min(p_t_end, expiry);
	uint8_t recasts = 0;
	uint8_t bounces = 0;
	for (int seg = 0; seg < kMaxSegmentsPerStep && r_p.time < limit; ++seg) {
		if ((r_p.flags & projectile_flags::kResting) != 0) {
			r_p.time = limit;
			break;
		}
		SimTime segment_end = std::min(limit, tick_end(tick_containing(r_p.time)));
		if (d.kind == ProjectileKind::Missile) {
			segment_end = std::min(expiry, sway_tick_end(sway_tick(r_p.time)));
			if (segment_end > p_t_end) {
				break;
			}
		}
		if (d.kind == ProjectileKind::Missile && d.guidance.seeker.present && r_env.guidance != nullptr &&
				r_env.guidance->runs_seekers() && r_p.seeker.created) {
			// STAND-IN: the missile keeps its spawn target when its own controller drops it; run as read (R2-G4 A 2)
			// the 8 deg seeker also drops a top-attack target in the climb. Settle: R16-GD-lock D3 re-checked.
			step_missile_seeker(d.guidance.seeker, r_p.seeker, r_p.guide.target, r_p.position, r_p.velocity, r_p.team,
					segment_end - r_p.time, r_env.guidance->seeker_candidates(), &r_env.world);
		}
		const SegmentEnd e = next_segment(r_p, d, segment_end, r_env.guidance);
		if (!r_env.charge(1)) {
			return true;
		}
		if (!finite(e.position) || !finite(e.velocity)) {
			return false;
		}
		const SegResult r = test_segment(r_env, r_p, d, r_p.position, e.position, r_p.time, e.time, recasts);
		if (r_env.exhausted) {
			return true;
		}
		if (e.engine) {
			r_p.flags = uint8_t(r_p.flags | projectile_flags::kEngineOn);
		} else {
			r_p.flags = uint8_t(r_p.flags & ~projectile_flags::kEngineOn);
		}
		if (r.kind == SegResult::Kind::None) {
			r_p.path_length += length(sub(e.position, r_p.position));
			if (e.rebase) {
				rebase(r_p, e.time, e.position, e.velocity);
			} else {
				r_p.time = e.time;
				r_p.position = e.position;
				r_p.velocity = e.velocity;
			}
			if (guided(r_p, d)) {
				r_p.guide = e.guide;
			}
			if (e.detonate) {
				detonate(r_env, r_p, d, r_p.position, { 0, 1, 0 }, r_p.time, false);
				return false;
			}
			if (r_p.time - r_p.spawn_time >= d.time_to_arm) {
				r_p.flags = uint8_t(r_p.flags | projectile_flags::kArmed);
			}
			if (outside(r_env, r_p.position)) {
				return false;
			}
			continue;
		}
		const double f = std::clamp(r.fraction, 0.0, 1.0);
		const SimTime t_hit = std::clamp(r_p.time + SimTime(std::llround(f * double(e.time - r_p.time))), r_p.time, e.time);
		const DVec3 pos = add(r_p.position, scale(sub(e.position, r_p.position), f));
		const DVec3 vel = add(r_p.velocity, scale(sub(e.velocity, r_p.velocity), f));
		r_p.path_length += length(sub(pos, r_p.position));
		const Vec3 normal = r.kind == SegResult::Kind::Static ? r.stat.normal : r.target.normal;
		// INFERRED: a bounce reflects v x CollisionSpeedMultiplier and rests below MinBounceSpeed. Settle: a note on grenades.
		// STAND-IN: a grenade rests after max_bounces (4). Settle: a note on the grenade's bounce limit.
		if (d.kind == ProjectileKind::Grenade) {

			const DVec3 n = normalize(to_d(normal), { 0, 1, 0 });
			const DVec3 reflected = sub(vel, scale(n, 2.0 * dot(vel, n)));
			const DVec3 v2 = scale(reflected, double(d.bounce_speed_multiplier));
			ImpactEvent ie = impact_of(r_p, ImpactKind::Bounce, t_hit, pos, normal, vel);
			if (r.kind == SegResult::Kind::Static) {
				describe_static(r_env, r_p, r.stat, ie);
			} else {
				ie.target = r.target.target;
				ie.zone = r.target.zone;
			}
			r_env.out.impacts.push_back(ie);
			++r_p.bounces;
			++bounces;
			const DVec3 lifted = add(pos, scale(n, kBounceLift));
			if (bounces >= r_env.limits.max_bounces || length(v2) < double(d.min_bounce_speed)) {
				rebase(r_p, t_hit, lifted, { 0, 0, 0 });
				r_p.flags = uint8_t(r_p.flags | projectile_flags::kResting);
			} else {
				rebase(r_p, t_hit, lifted, v2);
			}
			continue;
		}
		if (r.kind == SegResult::Kind::Target) {
			ImpactEvent ie = impact_of(r_p, ImpactKind::Target, t_hit, pos, normal, vel);
			ie.target = r.target.target;
			ie.zone = r.target.zone;
			ie.physics_property = r.target.property;
			r_env.out.impacts.push_back(ie);
			damage_on_target(r_env, r_p, d, r.target, pos, t_hit);
		} else {
			ImpactEvent ie = impact_of(r_p, ImpactKind::Static, t_hit, pos, normal, vel);
			describe_static(r_env, r_p, r.stat, ie);
			r_env.out.impacts.push_back(ie);
			if (r.stat.layer == StaticLayer::Collision && r_env.charge(1)) {
				const DVec3 dir = normalize(sub(e.position, r_p.position));
				StaticHit behind;
				if (r_env.world.ray(to_f(pos), to_f(scale(dir, double(kRaycastBehind))), query_mask::kRaycast, &behind)) {
					++r_env.out.collision_before_raycast;
				}
			}
		}
		if (d.kind == ProjectileKind::Missile || d.explosion.present || d.dud.present) {
			detonate(r_env, r_p, d, pos, normal, t_hit, false);
		}
		r_p.time = t_hit;
		return false;
	}
	if (r_p.time >= expiry) {
		// STAND-IN: an unarmed timeout detonates the DudExplosion, where notes R-A4 2i explode only an armed projectile.
		// Settle: R-A4 2i.
		if (d.detonate_on_timeout) {
			detonate(r_env, r_p, d, r_p.position, { 0, 1, 0 }, expiry, true);
		} else {
			r_env.out.impacts.push_back(impact_of(r_p, ImpactKind::Expired, expiry, r_p.position, { 0, 0, 0 }, r_p.velocity));
		}
		return false;
	}
	return true;
}

Projectile make_projectile(const WeaponTable &p_table, const ShotEvent &p_shot, uint8_t p_pellet) {
	const WeaponSimDef &wd = p_table.def(p_shot.def, p_shot.variant);
	Vec3 dir = p_shot.direction;
	if (p_shot.pellets > 1 && p_shot.pellet_cone > 0) {
		dir = sample_cone(p_shot.direction, p_shot.pellet_cone,
				unit_float(shot_random(p_shot.seed, RngPurpose::PelletRadius, p_pellet)),
				unit_float(shot_random(p_shot.seed, RngPurpose::PelletAngle, p_pellet)));
	}
	const DVec3 v = frame_apply(frame_of(normalize(to_d(dir))), wd.projectile.launch_velocity);
	Projectile p;
	p.spawn_time = p_shot.spawn_time;
	rebase(p, p_shot.spawn_time, to_d(p_shot.origin), v);
	p.origin = p.position;
	p.seed = p_shot.seed;
	p.player_slot = p_shot.player_slot;
	p.shot_index = p_shot.shot_index;
	p.def = p_shot.def;
	p.variant = p_shot.variant;
	p.pellet = p_pellet;
	p.damage_scale = 1.0f;
	if (wd.projectile.time_to_arm <= 0) {
		p.flags = projectile_flags::kArmed;
	}
	const GuidanceSimDef &g = wd.projectile.guidance;
	if (wd.projectile.kind == ProjectileKind::Missile && g.present) {
		p.guide.target = p_shot.lock_target;
		p.guide.has_static = g.use_static;
		if (g.use_static) {
			p.guide.static_point = missile_static_point(p.origin, to_d(p_shot.direction), g.static_position);
		}
	}
	return p;
}

Env make_env(const WeaponTable &p_table, const BallisticsLimits &p_limits, const CollisionWorld &p_world, const HitTargetProvider &p_targets,
		TargetQueryKind p_kind, WorkBudget &r_budget, ProjectileStepOutput &r_out) {
	Env env{ p_table, p_limits, p_world, p_targets, p_kind, r_budget, r_out };
	const Vec3 lo = p_world.shapes()->min();
	const Vec3 hi = p_world.shapes()->max();
	const double m = double(p_limits.world_margin);
	env.lo = { double(lo[0]) - m, double(lo[1]) - m, double(lo[2]) - m };
	env.hi = { double(hi[0]) + m, double(hi[1]) + m, double(hi[2]) + m };
	return env;
}

}

ProjectileWorld::ProjectileWorld(std::shared_ptr<const WeaponTable> p_table, const BallisticsLimits &p_limits) :
		table_(std::move(p_table)), limits_(p_limits) {}

core::Status ProjectileWorld::spawn(const ShotEvent &p_shot, uint8_t p_team) {
	if (table_ == nullptr || p_shot.def >= table_->defs.size()) {
		++refused_;
		return core::make_error("ProjectileWorld::spawn: def " + std::to_string(p_shot.def) + " is not in the table");
	}
	const ProjectileSimDef &d = table_->def(p_shot.def, p_shot.variant).projectile;
	if (!fires_round(d)) {
		++refused_;
		return core::make_error("ProjectileWorld::spawn: " + table_->defs[p_shot.def].variant + " fires no simulated projectile");
	}
	if (!finite(p_shot.origin) || !finite(p_shot.direction) || !std::isfinite(p_shot.pellet_cone)) {
		++refused_;
		return core::make_error("ProjectileWorld::spawn: a non-finite shot");
	}
	const uint8_t pellets = uint8_t(std::clamp<int>(p_shot.pellets, 1, kMaxPellets));
	if (live_.size() + pellets > limits_.max_projectiles) {
		refused_ += pellets;
		return core::make_error("ProjectileWorld::spawn: " + std::to_string(limits_.max_projectiles) + " projectiles alive");
	}
	for (uint8_t k = 0; k < pellets; ++k) {
		Projectile p = make_projectile(*table_, p_shot, k);
		p.team = p_team;
		if (d.kind == ProjectileKind::Missile && d.guidance.seeker.present && guidance_ != nullptr &&
				guidance_->runs_seekers()) {
			float multiplier = 1.0f;
			for (const LockCandidate &c : guidance_->seeker_candidates()) {
				multiplier = c.id == p_shot.lock_target ? c.time_multiplier : multiplier;
			}
			seed_missile_seeker(d.guidance.seeker, p.seeker, p_shot.lock_target, multiplier);
		}
		live_.push_back(p);
	}
	return core::Status::success();
}

void ProjectileWorld::step(Tick p_tick, const CollisionWorld &p_world, const HitTargetProvider &p_targets, ProjectileStepOutput &r_out) {
	WorkBudget budget(limits_.budget_per_step);
	Env env = make_env(*table_, limits_, p_world, p_targets, TargetQueryKind::Flight, budget, r_out);
	env.guidance = guidance_;
	const SimTime t_end = tick_end(p_tick);
	size_t w = 0;
	for (size_t i = 0; i < live_.size(); ++i) {
		Projectile &p = live_[i];
		const bool keep = env.exhausted ? true : fly(env, p, t_end);
		if (keep) {
			live_[w++] = p;
		} else {
			++r_out.removed;
		}
	}
	live_.resize(w);
	r_out.budget_used = budget.used();
}

void explode(const WeaponTable &p_table, const CollisionWorld &p_world, const HitTargetProvider &p_targets,
		const DetonationEvent &p_detonation, WorkBudget &r_budget, ProjectileStepOutput &r_out) {
	if (p_detonation.def >= p_table.defs.size()) {
		return;
	}
	const ProjectileSimDef &d = p_table.def(p_detonation.def, p_detonation.variant).projectile;
	explode(p_table, p_detonation.dud ? d.dud : d.explosion, p_world, p_targets, p_detonation, r_budget, r_out);
}

void explode(const WeaponTable &p_table, const ExplosionSimDef &p_explosion, const CollisionWorld &p_world,
		const HitTargetProvider &p_targets, const DetonationEvent &p_detonation, WorkBudget &r_budget,
		ProjectileStepOutput &r_out) {
	if (!finite(p_detonation.position)) {
		return;
	}
	const BallisticsLimits limits;
	Env env = make_env(p_table, limits, p_world, p_targets, TargetQueryKind::Blast, r_budget, r_out);
	Projectile p;
	p.player_slot = p_detonation.player_slot;
	p.shot_index = p_detonation.shot_index;
	p.def = p_detonation.def;
	p.variant = p_detonation.variant;
	r_out.detonations.push_back(p_detonation);
	blast(env, p, p_explosion, p_detonation.dud, to_d(p_detonation.position), p_detonation.normal, p_detonation.time);
}

DVec3 ballistic_position(const DVec3 &p_origin, const DVec3 &p_velocity, double p_gravity, double p_seconds) {
	return { p_origin[0] + p_velocity[0] * p_seconds, p_origin[1] + p_velocity[1] * p_seconds + 0.5 * p_gravity * p_seconds * p_seconds,
		p_origin[2] + p_velocity[2] * p_seconds };
}

Projectile fly_free(const WeaponSimDef &p_def, const Projectile &p_start, SimTime p_until) {
	Projectile p = p_start;
	const ProjectileSimDef &d = p_def.projectile;
	for (int i = 0; i < 4 * 60 * int(kSimHz) + 8 && p.time < p_until; ++i) {
		const SegmentEnd e = next_segment(p, d,
				d.kind == ProjectileKind::Missile ? std::min(p_until, sway_tick_end(sway_tick(p.time))) : p_until);
		if (e.rebase) {
			rebase(p, e.time, e.position, e.velocity);
		} else {
			p.time = e.time;
			p.position = e.position;
			p.velocity = e.velocity;
		}
	}
	return p;
}

bool refly_projectile(const WeaponTable &p_table, const ShotEvent &p_shot, uint8_t p_pellet, SimTime p_until, const CollisionWorld &p_world,
		const HitTargetProvider &p_targets, core::gameplay::WorkBudget &p_budget, ImpactEvent &r_hit, core::Status &r_status) {
	r_status = core::Status::success();
	if (p_shot.def >= p_table.defs.size() || p_pellet >= std::max<uint8_t>(p_shot.pellets, 1)) {
		r_status = core::make_error("refly_projectile: no such def or pellet");
		return false;
	}
	const ProjectileSimDef &d = p_table.def(p_shot.def, p_shot.variant).projectile;
	if (!fires_round(d)) {
		r_status = core::make_error("refly_projectile: the def fires no simulated projectile");
		return false;
	}
	Projectile p = make_projectile(p_table, p_shot, p_pellet);
	BallisticsLimits limits;
	ProjectileStepOutput out;
	Env env = make_env(p_table, limits, p_world, p_targets, TargetQueryKind::Refly, p_budget, out);
	const SimTime limit = std::min(p_until, p.spawn_time + d.time_to_live);
	bool alive = true;
	for (Tick t = tick_containing(std::max<SimTime>(0, p.time)); alive && !env.exhausted && tick_start(t) < limit; ++t) {
		alive = fly(env, p, std::min(tick_end(t), limit));
		for (const ImpactEvent &e : out.impacts) {
			if (e.kind == ImpactKind::Target) {
				r_hit = e;
				return true;
			}
		}
	}
	if (env.exhausted) {
		r_status = p_budget.status();
	}
	return false;
}

}
