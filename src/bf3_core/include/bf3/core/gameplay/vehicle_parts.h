#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/vehicle_damage_visuals.h"
#include "bf3/core/gameplay/work_budget.h"
#include "bf3/core/math.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::core::gameplay {

inline constexpr size_t kMaxFakePhysicsDepth = 8;

enum class VehicleWheelPhysics : uint8_t { Normal, Follow, Static, Other };

struct VehicleFakePhysicsDef {
	bool spring = true;
	bool child_fake_physics = false;
	float start_speed = 0;
	float gravity_modifier = 0;
	float start_dampening = 0;
	float end_dampening = 0;
	float min_speed = 0;
	float max_speed = 0;
	float mass = 0;
	float progressive_exponent = 0;
	core::Vec3 direction{};
	float length = 0;
	float acceleration = 0;
	float damping = 0;
	core::Vec3 pivot{};
	core::Vec3 rotation_axis{};
	core::Vec3 extension_axis{};
	float min_angle = 0;
	float max_angle = 0;
	float angular_dampening = 0;
	float pullback_acceleration = 0;
	float inertia_modifier = 1;
	std::vector<VehicleFakePhysicsDef> children;
};

struct VehicleBoneFakePhysicsDef {
	int32_t bone_id = -1;
	std::string bone_name;
	VehicleFakePhysicsDef physics;
};

struct VehicleSkeletonDef {
	std::vector<std::string> bone_names;
	std::vector<int32_t> parents;
	std::vector<core::Transform> local_pose;
	std::vector<core::Transform> model_pose;

	int32_t find(std::string_view p_name) const;
};

struct VehicleTrackWheelDef {
	VehicleWheelPhysics physics = VehicleWheelPhysics::Other;
	std::string bone_name;
	core::Transform transform;
	int32_t drive_wheel = -1;
	int32_t sim_wheel = -1;
};

struct VehicleSkinnedMeshDef {
	std::string mesh;
	std::string skeleton;
	core::Transform transform;
	core::Transform model_transform;
	bool track = false;
	float scroll_factor = 0;
	std::vector<VehicleBoneFakePhysicsDef> bone_fake_physics;
	std::vector<VehicleTrackWheelDef> track_wheels;
};

struct VehicleChildBarrelDef {
	core::Transform transform;
	int32_t weapon = -1;
};

struct VehiclePartHealthStateDef {
	uint32_t part_index = 0xFFFFFFFFu;
	float health = 0;
	bool physics_enabled = false;
	bool copy_damage_to_banger = false;
	std::string banger_blueprint;
};

struct VehiclePartDef {
	core::Transform transform;
	int32_t parent = -1;
	std::vector<VehiclePartHealthStateDef> health_states;
};

VehicleWheelPhysics wheel_physics_of(std::string_view p_name);

VehicleFakePhysicsDef read_fake_physics(const EbxResolver &p_db, const EbxInstance &p_instance, WorkBudget &r_budget,
		size_t p_depth = 0);

VehicleSkeletonDef read_vehicle_skeleton(const EbxResolver &p_db, std::string_view p_name, WorkBudget &r_budget);

VehicleSkinnedMeshDef read_skinned_mesh_component(const EbxResolver &p_db, const EbxInstance &p_component,
		WorkBudget &r_budget);

bool read_wreck_physics(const EbxResolver &p_db, const EbxInstance &p_banger, WorkBudget &r_budget,
		std::vector<VehicleWreckBodyDef> &r_bodies);

void read_vehicle_parts(const EbxResolver &p_db, const EbxInstance &p_entity, WorkBudget &r_budget,
		std::vector<VehiclePartDef> &r_parts);

void read_whole_object_health(const EbxResolver &p_db, const EbxInstance &p_entity, WorkBudget &r_budget,
		uint32_t &r_alive_part_index, bool &r_destroyed_copy_damage_to_banger);

}
