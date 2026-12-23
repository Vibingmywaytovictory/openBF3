#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/soldier_camera.h"
#include "bf3/core/gameplay/vehicle_damage_visuals.h"
#include "bf3/core/gameplay/vehicle_hud.h"
#include "bf3/core/gameplay/vehicle_parts.h"
#include "bf3/core/gameplay/weapon_def.h"
#include "bf3/core/gameplay/work_budget.h"
#include "bf3/core/math.h"
#include "bf3/core/result.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bf3::core::gameplay {

struct VehicleHealthZoneDef {
	float max_health = 0;
	float max_shield_health = 0;
	float min_damage_angle = 0;
	float damage_angle_multiplier = 1;
	bool use_damage_angle = false;
};

struct VehicleAngleOfImpactDef {
	bool enabled = false;
	float zone12_delimiter = 0;
	float zone23_delimiter = 0;
	std::array<float, 3> multiplier{ 1, 1, 1 };
};

inline constexpr uint32_t kNoVehicleCamera = 0xFFFFFFFFu;

struct VehicleCameraDef {
	uint32_t instance = kNoVehicleCamera;
	std::string camera_type;
	std::string camera;
	float shadow_view_distance_scale = 1.0f;
	float field_of_view = 0;
	float regular_field_of_view = 0;
	bool first_person = false;
	float sound_occlusion = 0;
	core::Transform transform;
	int turret = -1;

	float left_yaw = 0, right_yaw = 0, up_pitch = 0, down_pitch = 0;
	std::optional<ChaseCameraDef> chase;
	std::optional<float> zoom_field_of_view;
	float zoom_fov_transition_time = 0;
	bool zoom_fade_to_black = false;
	float zoom_fade_out = 0, zoom_black = 0, zoom_fade_in = 0;
	int hud_camera = -1;
	VehicleHudCameraFlags hud;
	std::optional<VehicleHudCameraFlags> zoom_hud;
};

struct VehicleTurretDef {
	int parent = -1;
	int seat = -1;
	int rotation_axis = 1;
	std::string rotation_input;
	bool constrained = false;
	float min_angle = 0, max_angle = 0;
	float world_space_lock_efficiency = 0;
	float angular_momentum_multiplier = 0;
	float angular_momentum_threshold = 0;
	float angular_momentum_damping = 0;
	float mass = 0, inertia = 0;

	float force_modifier = 0;
	float reset_force_modifier = 0, reset_force_input_threshold = 0;
	float damping_acc = 1, damping_deacc = 1;
	bool use_linear_input = false, use_threshold = false, use_damping = false, post_satisfy = false;
	bool extended = false;
	float extended_heading = 0, extended_width = 0, extended_falloff = 0;
	float extended_min_angle = 0, extended_max_angle = 0;
	std::string align_action;
	float align_speed = 0, align_stop_tolerance = 0;
	int frame_turret = -1;
	core::Transform frame;
	std::string sound;
	float sound_start_rpm = 0, sound_stop_rpm = 0;
};

struct VehicleSmokeJammingDef {
	bool enabled = false;
	float jamming_time = 0;
	float min_radius = 0;
	float max_radius = 0;
	bool report_on_start_position = false;
};

struct VehicleWeaponDef {
	std::string damage_giver_name;
	std::string firing;
	std::string classification;
	int seat = -1;
	int turret = -1;
	float damage_multiplier = 1;
	float explosion_damage_multiplier = 1;

	int frame_turret = -1;
	core::Transform frame;
	std::vector<core::Transform> child_barrels;
	core::Vec3 projectile_spawn_offset{};
	float impulse_strength = 0;
	float reload_time_multiplier = 1;
	float overheat_drop_multiplier = 1;
	std::vector<int> stances;
	uint32_t item_hash = 0;
	std::string fire_input_action;
	LockingWeapon painter;
	VehicleSmokeJammingDef smoke_jamming;
};

struct VehicleSeatDef {
	int entry_order = 0;
	std::string seat_type;
	std::string component_type;
	float entry_radius = 0;
	bool forbidden_for_human = false;
	int entry_class = 0;
	bool shows_soldier = false;
	bool own_weapon = false;
	core::Transform transform;
	int stance_count = 1;
	std::vector<int> weapons;
	std::vector<VehicleCameraDef> cameras;
	std::vector<std::pair<std::string, double>> spotting;
};

struct VehicleRadarSweepDef {
	int seat = -1;
	float radius = 0;
	float interval = 0;
	float speed_threshold = 0;
	bool sweep_for_mines = false;
	float mine_radius = 0;
	float mine_interval = 0;
};

struct VehicleCameraTurretSwitch {
	int camera = -1;
	int turret = -1;
	bool hidden_while_active = false;
};

struct VehiclePartTurretDef {
	uint16_t part = 0;
	int turret = -1;
};

struct VehicleInputModifierDef {
	std::string action;
	float scale = 1;
	float offset = 0;
};

struct VehicleDef {
	std::string blueprint;
	std::string name_sid;
	std::string minimap_icon;
	std::string controllable_type;
	core::Vec3 interaction_offset{};
	uint32_t item_hash = 0;
	std::string mesh;

	float body_mass = 0;
	float gravity_modifier = 1;
	core::Vec3 center_of_mass{};
	core::Vec3 inertia_modifier{ 1, 1, 1 };

	VehicleHealthZoneDef front, rear, left, right;
	bool health_zones_share_damage = false;
	float disabled_damage_threshold = 0;
	float pre_destruction_damage_threshold = 0;
	float emergency_repair_health = 0;
	float regeneration_delay = 0;
	float regeneration_rate = 0;
	float regeneration_delay_multiplier = 1;
	float regeneration_rate_multiplier = 1;
	float critical_damage_time = 0;
	float pre_explosion_time = 0;
	VehicleAngleOfImpactDef angle_of_impact;
	MaterialPairRef material;
	float decay_delay = 0;
	float decay_rate = 0;
	float armor_multiplier = 1;
	float low_health_threshold = 0;
	// SOURCE: notes R22-SS-drivers2 Rule 4c and data (WarningSystemComponentData.PlayerType: WPTVictim 0,
	// WPTInflictor 1); -1 when there is no warning component or another value.
	int32_t warning_player_type = -1;
	bool warning_present = false;
	float velocity_damage_threshold = 0;
	float velocity_damage_magnifier = 0;
	float water_damage = 0;
	float water_damage_offset = 0;
	float below_water_damage_delay = 0;
	bool throw_out_on_water_damage = false;
	float upside_down_angle = 0;
	float upside_down_damage = 0;
	float upside_down_damage_delay = 0;
	float kill_soldier_collision_speed_threshold = 0;
	bool ignore_soldier_collision_normal = false;
	float min_speed_for_mine_activation = 0;
	bool lockable = false;
	float radar_signature = 0;
	float heat_signature = 0;
	float locking_time_multiplier = 1;
	bool never_report_empty = false;
	bool use_prediction = false;
	int default_team = 0;
	bool reset_team_on_last_exit = false;
	int max_players = -1;
	Explosion explosion;
	std::string explosion_effect;
	std::vector<VehicleInputModifierDef> disabled_input;
	VehicleDamageVisualsDef damage_visuals;
	VehicleHudDef hud;

	std::vector<VehicleSeatDef> seats;
	std::vector<core::Transform> exit_points;
	std::vector<std::pair<std::string, core::Transform>> component_meshes;
	std::vector<int> component_mesh_turrets;
	std::vector<VehicleSkinnedMeshDef> skinned_meshes;
	std::vector<VehicleTurretDef> turrets;
	std::vector<VehiclePartTurretDef> part_turrets;
	std::vector<VehicleCameraTurretSwitch> camera_turret_switches;
	std::vector<uint16_t> unheld_parts;
	std::vector<VehicleWeaponDef> weapons;
	std::vector<VehicleRadarSweepDef> radar_sweeps;
	std::vector<std::pair<std::string, double>> spotting_target;
	size_t components = 0;

	float max_zone_health() const;
	const VehicleSeatDef *driver() const;
};

class UnlockGrants;

Result<VehicleDef> read_vehicle_def(const EbxResolver &p_db, std::string_view p_blueprint,
		WorkBudget *p_budget = nullptr, const UnlockGrants *p_unlocks = nullptr);

Result<std::vector<VehicleInputModifierDef>> read_disabled_input(
		const EbxResolver &p_db, const EbxInstance &p_blueprint, const EbxInstance &p_entity, WorkBudget &r_budget);

float apply_input_modifiers(
		std::span<const VehicleInputModifierDef> p_modifiers, std::string_view p_action, float p_level);
}
