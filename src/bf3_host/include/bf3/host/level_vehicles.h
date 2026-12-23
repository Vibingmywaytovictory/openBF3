#pragma once

#include "bf3/core/gameplay/logic_graph.h"
#include "bf3/core/gameplay/unlock_rules.h"
#include "bf3/core/gameplay/vehicle_def.h"
#include "bf3/core/gameplay/weapon_def.h"
#include "bf3/core/result.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/spotting.h"
#include "bf3/sim/vehicle_model.h"
#include "bf3/sim/vehicle_world.h"
#include "bf3/sim/vehicles/run_over_rules.h"
#include "bf3/sim/vehicles/vehicle_armament.h"
#include "bf3/sim/vehicles/vehicle_damage.h"
#include "bf3/sim/weapons/gadgets.h"
#include "bf3/sim/weapons/locking.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bf3::core::level {
struct LevelTransform;
}
namespace bf3::core::gameplay {
struct VehicleDef;
}

namespace bf3::host {

struct LevelDatabase;

struct LevelRadarSweep {
	int8_t seat = -1;
	sim::weapons::RadarSweepDef sweep;
	bool sweep_for_mines = false;
	float mine_radius = 0;
	float mine_interval = 0;
};

struct LevelVehicleKind {
	std::string blueprint;
	std::string mesh;
	std::shared_ptr<const sim::VehicleModel> model;
	uint8_t seats = 0;
	float entry_radius = 0;
	uint8_t default_team = 0;
	bool reset_team_on_last_exit = false;
	int max_players = -1;
	std::vector<core::gameplay::VehicleSeatDef> seat_defs;
	std::vector<core::Transform> exit_points;
	std::vector<std::pair<std::string, core::Transform>> component_meshes;
	std::vector<int> component_mesh_turrets;
	std::vector<core::gameplay::VehicleSkinnedMeshDef> skinned_meshes;
	std::vector<core::gameplay::VehiclePartTurretDef> part_turrets;
	std::vector<uint16_t> unheld_parts;
	std::vector<core::gameplay::VehicleCameraTurretSwitch> camera_turret_switches;
	std::shared_ptr<const sim::vehicles::VehicleArmament> armament;
	std::vector<uint16_t> weapon_defs;
	sim::vehicles::VehicleDamageRule damage;
	sim::vehicles::HullBox box;
	core::gameplay::MaterialPairRef material;
	std::array<bool, net::kMaxVehicleSeats> exposed{};
	float min_speed_for_mine = 0;
	bool warning_present = false;
	int32_t warning_player_type = -1;
	sim::vehicles::RunOverRule run_over;
	sim::weapons::LockCandidate lock;
	core::gameplay::Explosion explosion;
	std::string explosion_effect;
	std::vector<core::gameplay::VehicleInputModifierDef> disabled_input;
	core::gameplay::VehicleDamageVisualsDef damage_visuals;
	core::gameplay::VehicleHudDef hud;
	std::vector<core::gameplay::VehicleWeaponDef> weapons;
	std::string name_sid;
	std::string minimap_icon;
	core::Vec3 interaction_offset{};
	uint32_t item_hash = 0;
	std::vector<LevelRadarSweep> radar_sweeps;
	std::optional<sim::spotting::TargetDef> spot_target;
};

struct LevelVehicleSpawner {
	uint32_t object = 0;
	uint16_t kind = 0;
	sim::VehiclePlacement placement;
	uint8_t team = 0;
	bool set_team_on_spawn = false;
	bool only_primary_entry = false;
	bool enabled = true;
	bool auto_spawn = true;
	uint32_t logic_node = core::gameplay::kNoLogicIndex;
	float initial_spawn_delay = 0;
	float spawn_delay = 0;
	bool apply_damage_to_abandoned = false;
	float time_until_abandoned = 0;
	float time_until_abandoned_is_destroyed = 0;
	float keep_alive_radius = 0;
	float respawn_range = 0;
	float wreck_duration = 0;
};

struct LevelVehicles {
	std::vector<LevelVehicleKind> kinds;
	std::vector<LevelVehicleSpawner> spawners;
	std::vector<std::string> notes;
	sim::VehicleTuning tuning;
	std::vector<core::gameplay::WeaponDef> weapons;
	std::shared_ptr<const core::gameplay::UnlockGrants> unlocks;
};

// STAND-IN: a vehicle spawns 0.1 m above its spawner; hand-picked. Settle: the spawner's own placement rule.
inline constexpr float kVehicleSpawnLift = 0.1f;

sim::VehiclePlacement vehicle_spawn_placement(const core::level::LevelTransform &p_transform, float p_lift);

bool land_jeep(const sim::VehicleModel &p_model);

std::vector<core::Vec3> vehicle_exit_order(const LevelVehicleKind &p_kind, uint8_t p_seat);
std::optional<core::Vec3> vehicle_exit_point(const LevelVehicleKind &p_kind, uint8_t p_seat);

sim::Vec3 vehicle_seat_point(const LevelVehicleKind &p_kind, uint8_t p_seat, const std::array<float, 4> &p_rotation,
		const sim::Vec3 &p_origin);

sim::Vec3 vehicle_body_origin(const sim::VehicleModel &p_model, const sim::VehicleBodyState &p_body);

bool land_tracked(const sim::VehicleModel &p_model);

sim::vehicles::VehicleDamageRule vehicle_damage_rule(const core::gameplay::VehicleDef &p_def);

inline constexpr uint16_t kNoVehicleWeapon = 0xFFFF;

// SOURCE: notes R10-E-entry (EntryEnterRestriction_OnlyPrimaryEntry 1, EntryClass ecPrimary 0).
inline constexpr int kOnlyPrimaryEntry = 1;
inline constexpr int kPrimaryEntryClass = 0;

core::Result<std::shared_ptr<const LevelVehicles>> load_level_vehicles(const LevelDatabase &p_db,
		const sim::VehicleTuning &p_tuning, const core::gameplay::LogicGraph *p_graph = nullptr,
		const core::gameplay::ServerUnlockSettings &p_unlocks = {});

}
