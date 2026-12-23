#pragma once

#include "bf3/core/math.h"
#include "bf3/sim/sim_types.h"
#include "bf3/sim/vehicles/vehicle_damage.h"
#include "bf3/sim/weapons/locking.h"
#include "bf3/sim/weapons/sim_time.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace bf3::sim::weapons {

struct ProjectileSimDef;

using DVec3 = std::array<double, 3>;

enum class MissileState : uint8_t {
	PreIgnition = 0,
	Powered = 1,
	StaticPoint = 2,
	TargetOffset = 3,
	Homing = 4,
	BurntOut = 5,
	Proximity = 6,
};

// SOURCE: notes R2-G4 A and constants (1e-6 rad steering threshold, static point (0, 100, 0) for a vertical launch).
inline constexpr double kSteerThreshold = 1e-6;
// STAND-IN: a launch is vertical when its horizontal part is at most 1e-6. Settle: R2-G4's vertical launch test.
inline constexpr double kVerticalLaunchFloor = 1e-6;
inline constexpr DVec3 kVerticalStaticPoint{ 0.0, 100.0, 0.0 };

struct GuidanceTarget {
	Vec3 position{};
	Vec3 aim{};
};

class GuidanceTargets {
public:
	virtual ~GuidanceTargets() = default;
	virtual std::optional<GuidanceTarget> guidance_target(uint32_t p_id) const = 0;
	virtual bool runs_seekers() const { return false; }
	virtual std::span<const LockCandidate> seeker_candidates() const { return {}; }
};

struct MissileGuide {
	MissileState state = MissileState::PreIgnition;
	uint32_t target = kNoLockTarget;
	bool has_static = false;
	DVec3 static_point{};
	SimTime detonate_at = 0;
};

struct MissileStep {
	MissileGuide guide;
	DVec3 velocity{};
	bool engine = false;
	bool detonate = false;
};

// SOURCE: notes R22-SS-drivers2 Rule 4b and constants (a client guided missile warns after 0.25 s of accumulated
// flight: 0.5 on its lock target, else 1.5 x accumulated on the first vehicle hit by a 500 m forward ray).
inline constexpr double kMissileWarnDelay = 0.25;
inline constexpr float kMissileWarnLockedValue = 0.5f;
inline constexpr float kMissileWarnLookAheadScale = 1.5f;
inline constexpr float kMissileWarnLookAheadMeters = 500.0f;
inline constexpr uint8_t kWarningMissileType = 1;

enum class MissileWarnMode : uint8_t { None = 0, LockedTarget = 1, LookAhead = 2, Silent = 3 };

struct MissileWarningState {
	double accumulated = 0.0;
};

struct MissileWarningTarget {
	uint32_t id = kNoLockTarget;
	bool has_warning = false;
	vehicles::HullBox box{};
	core::Transform hull{};
};

struct MissileWarningRequest {
	uint8_t type = kWarningMissileType;
	uint32_t target = kNoLockTarget;
	float value = 0.0f;
	bool requested = false;
};

MissileWarnMode missile_warn_mode(const ProjectileSimDef &p_def, const MissileGuide &p_guide);
uint32_t missile_look_ahead_target(const DVec3 &p_position, const DVec3 &p_velocity,
		std::span<const MissileWarningTarget> p_targets);
MissileWarningRequest step_missile_warning(MissileWarnMode p_mode, uint32_t p_lock_target, const DVec3 &p_position,
		const DVec3 &p_velocity, MissileWarningState &r_state, double p_dt,
		std::span<const MissileWarningTarget> p_targets);

DVec3 missile_static_point(const DVec3 &p_origin, const DVec3 &p_direction, const std::array<float, 2> &p_static);

DVec3 steer_toward(const DVec3 &p_velocity, const DVec3 &p_position, const DVec3 &p_target, double p_max_turn_rad);

void seed_missile_seeker(
		const LockingControllerSimDef &p_def, LockState &r_state, uint32_t p_target, float p_time_multiplier);
uint32_t step_missile_seeker(const LockingControllerSimDef &p_def, LockState &r_state, uint32_t p_target,
		const DVec3 &p_position, const DVec3 &p_velocity, uint8_t p_team, SimTime p_dt,
		std::span<const LockCandidate> p_candidates, const CollisionWorld *p_world);

MissileStep step_guided_missile(const ProjectileSimDef &p_def, const MissileGuide &p_guide, const DVec3 &p_position,
		const DVec3 &p_velocity, double p_flight, double p_dt, SimTime p_now,
		const std::optional<GuidanceTarget> &p_target, uint64_t p_seed);

}
