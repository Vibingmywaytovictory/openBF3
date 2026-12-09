#pragma once

#include "bf3/sim/sim_types.h"
#include "bf3/sim/vehicles/vehicle_obstacles.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>

namespace bf3::sim {
struct Curve;
}

namespace bf3::sim::vehicles {

// SOURCE: notes R16-RQ-roadkill 3 and its checker (+1000 above the threshold, the 1e-6 gates, the 0.5 s exit grace).
inline constexpr float kRunOverKillDamage = 1000.0f;
inline constexpr float kRunOverEpsilon = 1e-6f;
inline constexpr float kRunOverExitGraceSeconds = 0.5f;

struct RunOverRule {
	float kill_speed = 0;
	bool ignore_normal = false;
};

struct SoldierCollisionCurves {
	const Curve *vertical = nullptr;
	const Curve *horizontal = nullptr;
};

float run_over_contact_damage(const RunOverRule &p_rule, const ObstacleContact &p_contact,
		const SoldierCollisionCurves &p_curves, bool p_exit_grace);

float run_over_damage(float p_damage, float p_collision_multiplier, float p_collision_threshold);

struct RunOverHull {
	RunOverRule rule;
	float collision_multiplier = 0;
	float collision_threshold = 0;
};

struct RunOverTotal {
	float damage = 0;
	std::optional<uint32_t> heaviest;
};

RunOverTotal run_over_total(std::span<const ObstacleContact> p_contacts, const SoldierCollisionCurves &p_curves,
		bool p_exit_grace, const std::function<std::optional<RunOverHull>(uint32_t)> &p_hull_of);
}
