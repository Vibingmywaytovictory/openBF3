#include "bf3/sim/weapons/locking.h"

#include "bf3/core/math.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/static_world.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>

namespace bf3::sim::weapons {

namespace {

double squared_reach(const LockingControllerSimDef &p_def, const Vec3 &p_from, const Vec3 &p_to) {
	const double dx = double(p_to[0]) - double(p_from[0]);
	const double dy = p_def.ignore_height ? 0.0 : double(p_to[1]) - double(p_from[1]);
	const double dz = double(p_to[2]) - double(p_from[2]);
	return dx * dx + dy * dy + dz * dz;
}

bool visible(const CollisionWorld &p_world, const Vec3 &p_from, const Vec3 &p_aim, LockStepStats *r_stats) {
	const Vec3 to_aim = core::vec::sub(p_aim, p_from);
	const float reach = core::vec::length(to_aim);
	if (!(reach > 0.0f)) {
		return true;
	}
	const Vec3 ray = core::vec::scale(to_aim, (reach + kLockVisibilityBeyond) / reach);
	if (r_stats != nullptr) {
		++r_stats->rays;
	}
	StaticHit hit;
	if (!p_world.ray(p_from, ray, query_mask::kProjectile, &hit)) {
		return true;
	}
	return hit.fraction * (reach + kLockVisibilityBeyond) >= reach;
}

}

// SOURCE: notes R2-G5 B signatures (LockAlways 1, Radar and Heat signatures, LockOnLaserPainted 1 while painted).
float lock_signature(const LockCandidate &p_candidate, LockType p_type) {
	if (!p_candidate.lockable) {
		return 0.0f;
	}
	switch (p_type) {
		case LockType::Always:
			return 1.0f;
		case LockType::Radar:
			return p_candidate.radar;
		case LockType::Heat:
			return p_candidate.heat;
		case LockType::LaserPainted:
			return p_candidate.painted ? 1.0f : 0.0f;
		case LockType::Never:
		case LockType::Count:
			return 0.0f;
	}
	return 0.0f;
}

// SOURCE: notes R2-G5 B and R-G5 (signature floor, RayLength, 10 m floor, in front, AcceptanceAngle cone, nearest at 0,
// the DistanceConstant and AngleConstant score x the signature).
const LockCandidate *pick_lock_candidate(const LockingControllerSimDef &p_def, LockType p_type, const LockAim &p_aim,
		std::span<const LockCandidate> p_candidates, const CollisionWorld *p_world, LockStepStats *r_stats) {
	const double ray2 = double(p_def.ray_length) * double(p_def.ray_length);
	const double cone = double(p_def.acceptance_angle_deg) * std::numbers::pi / 180.0;
	const bool nearest = cone <= double(kLockConeFloor);
	const double min2 = double(kLockMinDistance) * double(kLockMinDistance);
	const LockCandidate *best = nullptr;
	double best_score = -1.0;
	for (const LockCandidate &c : p_candidates) {
		const float signature = lock_signature(c, p_type);
		if (signature < kLockSignatureFloor) {
			continue;
		}
		if (!c.occupied && !p_def.lock_on_empty_vehicles && !c.never_report_empty) {
			continue;
		}
		// INFERRED: a vehicle of the locker's team is no candidate (R2-G5 B states it for missiles only).
		// Settle: a note on the team filter for vehicle candidates.
		if (p_aim.team != 0 && c.team == p_aim.team) {
			continue;
		}
		const double d2 = squared_reach(p_def, p_aim.origin, c.position);
		if (!(d2 < ray2) || d2 < min2) {
			continue;
		}
		const Vec3 toward = core::vec::sub(c.aim, p_aim.origin);
		const float along = core::vec::dot(toward, p_aim.forward);
		if (!(along > 0.0f)) {
			continue;
		}
		if (r_stats != nullptr) {
			++r_stats->candidates;
		}
		const double cosine = std::clamp(double(along) / std::max(double(core::vec::length(toward)), 1e-9), -1.0, 1.0);
		const double angle = std::acos(cosine);
		double score = 0.0;
		if (nearest) {
			score = ray2 - d2;
		} else {
			if (angle > cone) {
				continue;
			}
			score = (double(p_def.distance_constant) * (1.0 - d2 / ray2) +
							double(p_def.angle_constant) * (1.0 - angle / std::numbers::pi)) *
					double(signature);
		}
		if (!(score > best_score)) {
			continue;
		}
		if (p_def.visible_only && p_world != nullptr && !visible(*p_world, p_aim.origin, c.aim, r_stats)) {
			continue;
		}
		best = &c;
		best_score = score;
	}
	return best;
}

// SOURCE: notes R2-G5 B (SampleRate gating, MinimumLockTime hold, the same-target timer, ReleaseTime and
// ReleaseOnNewTargetTime switch, the decay, locked above 0.999999).
void step_lock(const LockingControllerSimDef &p_def, LockState &r_state, const LockAim &p_aim, SimTime p_dt,
		std::span<const LockCandidate> p_candidates, const CollisionWorld *p_world, LockStepStats *r_stats) {
	const LockType type = p_def.lock_type(p_aim.zoom);
	if (!p_def.present || type == LockType::Never) {
		r_state = LockState();
		return;
	}
	// SOURCE: notes R16-GD-lock D2 and its checker (a new controller's elapsed counter starts at SampleRate, so its
	// first update samples).
	// INFERRED: a controller reset by LockNever starts again as a new one. Settle: a note on the LockNever release.
	if (!r_state.created) {
		r_state.created = true;
		r_state.elapsed = p_def.sample_rate;
	}
	r_state.elapsed += p_dt;
	r_state.hold -= p_dt;
	if (r_state.elapsed < p_def.sample_rate || r_state.hold > 0) {
		return;
	}
	const SimTime elapsed = r_state.elapsed;
	r_state.elapsed = 0;
	++r_state.samples;
	if (r_stats != nullptr) {
		++r_stats->samples;
	}
	const SimTime full = scale_units(p_def.lock_time, double(r_state.time_multiplier));
	const LockCandidate *pick = pick_lock_candidate(p_def, type, p_aim, p_candidates, p_world, r_stats);
	if (pick != nullptr && pick->id == r_state.target) {
		if (r_state.timer >= full) {
			r_state.release = p_def.release_time;
		}
		r_state.timer = std::min(r_state.timer + elapsed, full);
		r_state.time_multiplier = pick->time_multiplier;
	} else if (pick != nullptr) {
		r_state.release -= elapsed;
		if (r_state.release < p_def.release_time - p_def.release_on_new_target_time) {
			r_state.target = pick->id;
			r_state.timer = 0;
			r_state.time_multiplier = pick->time_multiplier;
		}
	} else {
		r_state.release -= elapsed;
		if (r_state.release < 0) {
			r_state.timer -= elapsed;
			if (r_state.timer < 0) {
				r_state.target = kNoLockTarget;
				r_state.timer = 0;
				r_state.time_multiplier = 1;
			}
		}
	}
	const SimTime lock_time = scale_units(p_def.lock_time, double(r_state.time_multiplier));
	r_state.amount = lock_time <= 0 ? 1.0f : float(double(r_state.timer) / double(lock_time));
	if (r_state.target != kNoLockTarget && r_state.amount > kLockedAmount) {
		r_state.amount = 1.0f;
		r_state.locked = true;
		r_state.hold = p_def.minimum_lock_time;
	} else {
		r_state.locked = false;
	}
}

// SOURCE: notes R16-GD-lock B checker (controller state 0 idle, 1 locking, 2 locked).
uint8_t lock_code(const LockState &p_state) {
	return p_state.target == kNoLockTarget ? 0 : (p_state.locked ? 2 : 1);
}

namespace {

std::optional<LockWarningEvent> warning_of(const LockState &p_before, const LockState &p_after) {
	const uint8_t now = lock_code(p_after), was = lock_code(p_before);
	// INFERRED: a controller that dropped its target warns the target it held before (Lost events need one).
	// Settle: notes R16-GD-lock B (which target the hook names when the controller has none).
	const uint32_t target = p_after.target != kNoLockTarget ? p_after.target : p_before.target;
	if (target == kNoLockTarget) {
		return std::nullopt;
	}
	if (now == 1) {
		return LockWarningEvent{ target, LockWarning::Locking };
	}
	if (now == 2) {
		return LockWarningEvent{ target, LockWarning::Locked };
	}
	if (was == 1) {
		return LockWarningEvent{ target, LockWarning::LockingLost };
	}
	if (was == 2) {
		return LockWarningEvent{ target, LockWarning::LockedLost };
	}
	return std::nullopt;
}

}

// SOURCE: notes R16-GD-lock B checker (each update, per controller on a WarnLock-class target: 1 Locking, 2 Locked,
// 1 or 2 to 0 the Lost events; primary skipped idle beside an active secondary, secondary on a shared target).
size_t lock_warnings(const LockingSimDef &p_def, const WeaponLockState &p_before, const WeaponLockState &p_after,
		std::span<LockWarningEvent, 2> r_out) {
	if (!p_def.present || !p_def.warn_vehicles) {
		return 0;
	}
	size_t n = 0;
	const bool primary_idle = lock_code(p_after.primary) == 0;
	const bool secondary_active = lock_code(p_after.secondary) != 0;
	const bool primary_skipped =
			primary_idle && secondary_active && p_before.primary.target == p_after.secondary.target;
	const bool secondary_skipped =
			p_after.primary.target != kNoLockTarget && p_after.primary.target == p_after.secondary.target;
	if (!primary_skipped) {
		if (const std::optional<LockWarningEvent> e = warning_of(p_before.primary, p_after.primary)) {
			r_out[n++] = *e;
		}
	}
	if (!secondary_skipped) {
		if (const std::optional<LockWarningEvent> e = warning_of(p_before.secondary, p_after.secondary)) {
			r_out[n++] = *e;
		}
	}
	return n;
}

// INFERRED: the weapon is locked when its LockingController or its SecondaryLockingController is.
// Settle: a note on how a weapon pairs its two controllers.
void step_weapon_lock(const LockingSimDef &p_def, WeaponLockState &r_state, const LockAim &p_aim, SimTime p_dt,
		std::span<const LockCandidate> p_candidates, const CollisionWorld *p_world, LockStepStats *r_stats) {
	step_lock(p_def.primary, r_state.primary, p_aim, p_dt, p_candidates, p_world, r_stats);
	step_lock(p_def.secondary, r_state.secondary, p_aim, p_dt, p_candidates, p_world, r_stats);
}

}
