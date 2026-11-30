#pragma once

#include "bf3/sim/sim_types.h"

#include <optional>

namespace bf3::core::res {
struct Shape;
}

namespace bf3::sim::vehicles {

// SOURCE: notes R8-G1-inertia rule 1 (the middleware body's damping defaults, kept by a negative RigidBodyData value).
inline constexpr float kBodyDefaultLinearDamping = 0.0f;
inline constexpr float kBodyDefaultAngularDamping = 0.05f;

struct ChassisVolume {
	float volume = 0;
	Vec3 centroid{};
	Vec3 unit_inertia{};
};

// SOURCE: notes R11-G1-bmp rules 1 to 3 (density-1 box, cylinder, sphere, capsule and convex-vertices leaves combined
// by mass with the parallel axis, overlaps kept; MOPP passes its child on, a compressed mesh adds nothing).
// STAND-IN: an extended mesh or an unread shape class yields no volume, and the body keeps Jolt's hull inertia.
// Settle: a note decoding shape types 22 and 28 and the triangle leaf's thickness rule.
std::optional<ChassisVolume> havok_chassis_volume(const core::res::Shape &p_shape);

// SOURCE: notes R8-G1-inertia rules 3 and 5 (the diagonal scaled to the mass, x RigidBodyData.InertiaModifier, then
// x VehicleConfigData.InertiaModifier).
Vec3 chassis_inertia(
		const ChassisVolume &p_volume, float p_mass, const Vec3 &p_body_modifier, const Vec3 &p_vehicle_modifier);

}
