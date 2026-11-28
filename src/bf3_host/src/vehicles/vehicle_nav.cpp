#include "vehicle_nav.h"

#include "bot_crew.h"

#include "bf3/ai/vehicle/car_control.h"
#include "bf3/host/level_vehicles.h"

#include <algorithm>
#include <cmath>

namespace bf3::host {

namespace {

// STAND-IN: the vehicle meshes are baked on 0.4 m cells, twice the infantry mesh's, to keep the extra bakes inside the
// load budget. Settle: the bot drive rows at the infantry cell size against the load budget.
constexpr float kVehicleCellSize = 0.4f;

}

bool land_vehicle_kind(const LevelVehicleKind &p_kind) {
	return p_kind.model != nullptr && p_kind.model->wheel_count > 0 && p_kind.model->land.forward_gears > 0;
}

// STAND-IN: two hull classes, four-wheeled cars and the rest (tracked hulls and the 8x8s), as their trace clearances
// differ about twofold. Settle: BF2's vehicle map assignment per vehicle type.
HullClass hull_class(const LevelVehicleKind &p_kind) {
	const bool tracked = p_kind.model != nullptr && land_tracked(*p_kind.model);
	return !tracked && p_kind.model != nullptr && p_kind.model->wheel_count <= 4 ? HullClass::Light : HullClass::Heavy;
}

// WHY: the move-to machine backs off when a front-corner trace from the hull centre meets the trace mesh's edge inside
// the space radius; this is how far sideways that edge must lie for the corner traces to clear it.
float hull_trace_clearance(const LevelVehicleKind &p_kind) {
	const float half_width = p_kind.box.half[0];
	const float half_length = p_kind.box.half[2];
	const float corner = std::hypot(half_width, half_length);
	if (!(corner > 0.0f)) {
		return 0.0f;
	}
	return ai::car_space_radius(change_vehicle_radius(p_kind)) * half_width / corner;
}

std::optional<sim::NavParams> vehicle_nav_params(
		const sim::NavParams &p_soldier, const LevelVehicles &p_vehicles, HullClass p_class) {
	float clearance = 0.0f;
	float height = 0.0f;
	float wheel = 0.0f;
	for (const LevelVehicleKind &kind : p_vehicles.kinds) {
		if (!land_vehicle_kind(kind) || hull_class(kind) != p_class) {
			continue;
		}
		clearance = std::max(clearance, hull_trace_clearance(kind));
		height = std::max(height, kind.box.centre[1] + kind.box.half[1]);
		for (size_t w = 0; w < kind.model->wheel_count; ++w) {
			const float r = kind.model->wheels[w].radius;
			if (r > 0.0f) {
				wheel = wheel > 0.0f ? std::min(wheel, r) : r;
			}
		}
	}
	if (!(clearance > 0.0f) || !(height > 0.0f)) {
		return std::nullopt;
	}
	sim::NavParams p = p_soldier;
	p.cell_size = kVehicleCellSize;
	// STAND-IN: a class's mesh is eroded so its widest hull's corner traces clear the infantry trace mesh, and cleared
	// for its tallest hull box. Settle: BF2's vehicle map clearance rule.
	// WHY: the caps are check_nav_params' limits for a bake.
	p.agent_radius = std::min(p_soldier.agent_radius + clearance, 8.0f);
	p.agent_height = std::min(height, 16.0f);
	p.crouch_height = p.agent_height;
	// STAND-IN: a hull climbs a step up to its smallest wheel radius, whole cells down. Settle: a measured step a BF3
	// tank and jeep drive over.
	const float wheel_climb = std::floor(std::min(wheel, 4.0f) / p.cell_height + 1e-3f) * p.cell_height;
	// WHY: the space traces run on the infantry mesh, so a vehicle mesh that climbed higher steps would route hulls
	// over kerbs where those traces end.
	p.agent_climb = std::min(wheel_climb, p_soldier.agent_climb);
	// STAND-IN: no drop or vault links, as a hull neither vaults nor is routed off ledges. Settle: BF2's vehicle mesh
	// links.
	p.drop_links = false;
	p.vault_links = false;
	return p;
}

// WHY: the AI's one vehicle map is the most eroded mesh baked, whose points every land hull can reach.
int ai_vehicle_mesh(const BotLevel &p_level) {
	int best = -1;
	for (size_t c = 0; c < kHullClasses; ++c) {
		const sim::NavWorld *nav = p_level.vehicle_navs[c].get();
		if (nav != nullptr &&
				(best < 0 || nav->params().agent_radius > p_level.vehicle_navs[size_t(best)]->params().agent_radius)) {
			best = int(c);
		}
	}
	return best;
}

}
