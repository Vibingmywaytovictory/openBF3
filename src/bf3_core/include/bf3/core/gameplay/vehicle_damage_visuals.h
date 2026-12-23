#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/work_budget.h"
#include "bf3/core/math.h"
#include "bf3/core/result.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::core::gameplay {

enum class HealthCompare : uint8_t { Equal, NotEqual, Less, LessOrEqual, Greater, GreaterOrEqual };

bool health_compare(HealthCompare p_op, float p_health, float p_threshold);

struct VehicleDamageEffectDef {
	std::string effect;
	core::Transform transform;
	HealthCompare compare = HealthCompare::LessOrEqual;
	float threshold = 0;
};

enum class VehicleEngineEvent : uint8_t { Running, Boost };

struct VehicleEngineEffectDef {
	std::string effect;
	core::Transform transform;
	VehicleEngineEvent on = VehicleEngineEvent::Running;
	bool stops = false;
};

struct VehicleWreckGateDef {
	float probability = 0;
	int parent = -1;
	bool on_success = true;
};

struct VehicleWreckEffectDef {
	std::string effect;
	core::Transform transform;
	int gate = -1;
	bool on_success = true;
};

struct VehicleWreckBodyDef {
	std::string body_type;
	std::string motion_type;
	float mass = 0;
	float friction = 0;
	float restitution = 0;
	float linear_damping = 0;
	float angular_damping = 0;
	core::Vec3 inertia_modifier{ 1, 1, 1 };
};

struct VehicleWreckDef {
	std::string blueprint;
	std::string mesh;
	core::Transform transform;
	float time_to_live = 0;
	uint32_t alive_part_index = 0xFFFFFFFFu;
	bool copy_damage_to_banger = false;
	float health = 0;
	std::vector<VehicleWreckBodyDef> bodies;
	std::vector<VehicleWreckGateDef> gates;
	std::vector<VehicleWreckEffectDef> effects;
};

struct VehicleDamageVisualsDef {
	std::vector<VehicleDamageEffectDef> damage;
	std::vector<VehicleEngineEffectDef> engine;
	std::optional<VehicleWreckDef> wreck;
	size_t unresolved = 0;
};

class UnlockGrants;

Result<VehicleDamageVisualsDef> read_vehicle_damage_visuals(const EbxResolver &p_db, const EbxInstance &p_blueprint,
		const EbxInstance &p_entity, WorkBudget &r_budget, const UnlockGrants *p_unlocks = nullptr);

std::vector<bool> roll_wreck_effects(const VehicleWreckDef &p_wreck, uint64_t p_seed);

// SOURCE: notes R23-VG-parts D2 and its checker C29/C31: WreckDuration > 0 overrides the banger's TimeToLive.
float effective_wreck_lifetime(const VehicleWreckDef &p_wreck, float p_spawner_wreck_duration);

// SOURCE: notes R23-VG-parts D2 and its checker C31: wreck-flagged parts break at explosion; others roll U(0,100) > 70.
bool wreck_part_breaks(bool p_wreck_flagged, uint32_t p_roll_0_100);

}
