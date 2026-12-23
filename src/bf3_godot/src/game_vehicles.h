#pragma once

#include "bf3/core/result.h"
#include "bf3/fx/simulator.h"
#include "bf3/host/client_session.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/present/vehicle_damage_fx.h"
#include "bf3/present/vehicle_parts.h"
#include "bf3/present/vehicle_turrets.h"
#include "bf3/present/vehicle_zoom.h"
#include "bf3/render/probe_slots.h"
#include "bf3/render/vehicle_meshes.h"
#include "death_camera.h"
#include "game_frame.h"
#include "tree_sources.h"

#include <godot_cpp/classes/array_mesh.hpp>
#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/variant/transform3d.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace bf3::godot_side {

class DynamicProbes;

class Bf3GameFx;

struct GameVehiclesStats {
	uint32_t kinds = 0;
	uint32_t parts = 0;
	uint32_t wheel_parts = 0;
	uint32_t glass_surfaces = 0;
	uint32_t turret_parts = 0;
	uint32_t unheld_parts = 0;
	uint32_t shown = 0;
	uint32_t unknown = 0;
	uint64_t created = 0;
	uint64_t freed = 0;
	uint64_t wrecks = 0;
	uint32_t wreck_kinds = 0;
	uint64_t damage_starts = 0;
	uint64_t damage_stops = 0;
	uint32_t damage_live = 0;
	uint64_t engine_starts = 0;
	uint64_t engine_stops = 0;
	uint32_t engine_live = 0;
	uint64_t husks = 0;
	uint64_t husk_effects = 0;
	uint32_t husks_live = 0;
	uint64_t fx_failures = 0;
	uint32_t program_materials = 0;
	uint32_t look_materials = 0;
	uint32_t lit_surfaces = 0;
	uint32_t light_pass_surfaces = 0;
	uint32_t object_probe_surfaces = 0;
	uint32_t blended_surfaces = 0;
	uint32_t forward_surfaces = 0;
	uint32_t skinned_parts = 0;
	uint32_t skeleton_bones = 0;
	uint64_t skinned_steps = 0;
	uint64_t track_scroll_steps = 0;
	float track_phase = 0;
};

struct OwnVehicleSeat {
	uint16_t spawner = 0;
	uint8_t seat = 0;
	uint16_t kind = 0;
	godot::Transform3D body;
	float heading = 0.0f;
	godot::Vector3 velocity;
	std::vector<godot::Transform3D> turrets;
};

struct SeatedSoldierRoot {
	uint8_t slot = 0;
	godot::Transform3D root;
};

struct VehicleSeatView {
	godot::Transform3D camera;
	float fov_deg = 0.0f;
	bool zoomed = false;
	float black = 0.0f;
	bool first_person = true;
	uint32_t camera_instance = core::gameplay::kNoVehicleCamera;
	int hud_camera = -1;
	float left_yaw = 0.0f, right_yaw = 0.0f, up_pitch = 0.0f, down_pitch = 0.0f;
	float look_centre = 0.0f;
	float shadow_view_distance_scale = 1.0f;
};

struct GameVehicleTurretPart {
	int turret = -1;
	godot::Transform3D rest;
	godot::Transform3D drawn;
	bool visible = true;
};

struct GameVehicleView {
	bool in_tree = false;
	bool visible = false;
	int32_t parts = 0;
	godot::Transform3D body;
	std::vector<godot::Transform3D> wheels;
	std::vector<GameVehicleTurretPart> turret_parts;
};

class GameVehicles {
public:
	GameVehicles() = default;
	GameVehicles(const GameVehicles &) = delete;
	GameVehicles &operator=(const GameVehicles &) = delete;
	~GameVehicles();
	core::Status load(const GameLoadInputs &p_in);
	bool loaded() const { return set_ != nullptr; }
	bool build(godot::Node3D *p_parent, std::string *r_error);
	bool built() const { return root_ != nullptr; }
	void set_probes(DynamicProbes *p_probes) { probes_ = p_probes; }
	void step(const host::PresentationFrame &p_frame, uint64_t p_now_ns, uint8_t p_own_slot, Bf3GameFx *p_fx);
	std::optional<OwnVehicleSeat> own_seat() const { return own_; }
	std::span<const SeatedSoldierRoot> seated_roots() const { return seated_; }
	std::span<const render::TreeInfluence> wreck_sources() const { return wreck_sources_; }
	const host::LevelVehicles *level() const { return level_.get(); }
	const GameVehiclesStats &stats() const { return stats_; }
	std::optional<GameVehicleView> view(uint16_t p_spawner) const;
	uint32_t engine_effects(uint16_t p_spawner) const;
	VehicleSeatView seat_view(const OwnVehicleSeat &p_seat, uint32_t p_camera, float p_yaw, float p_pitch,
			float p_fov_deg, bool p_zoom, double p_dt, const sim::CollisionWorld *p_world);

private:
	void show_parts(uint16_t p_spawner);
	void present_damage(std::span<const present::VehicleFxSight> p_sights,
			const std::map<uint16_t, std::pair<godot::Transform3D, godot::Vector3>> &p_placed, double p_now_s,
			Bf3GameFx &r_fx);

	struct Part {
		godot::Ref<godot::ArrayMesh> mesh;
		int8_t wheel = -1;
		godot::Transform3D rest;
		int8_t turret = -1;
		bool skinned = false;
	};
	struct SkinnedKind {
		uint32_t mesh_index = 0;
		bool track = false;
		core::gameplay::VehicleSkinnedMeshDef def;
		core::gameplay::VehicleSkeletonDef skeleton_def;
		anim::Skeleton rig;
		anim::SkinBinds binds;
		godot::Ref<godot::ArrayMesh> mesh;
		uint32_t scroll_surfaces = 0;
	};
	struct SkinnedRuntime {
		core::gameplay::VehicleSkinnedMeshDef def;
		bool track = false;
		uint64_t skeleton_id = 0;
		uint64_t mesh_id = 0;
		uint64_t last_ns = 0;
		present::VehicleBoneRig bone_rig;
		present::VehicleTrackRig track_rig;
		std::vector<godot::Ref<godot::ShaderMaterial>> scroll_materials;
	};
	struct Kind {
		std::vector<Part> parts;
		std::vector<SkinnedKind> skinned;
	};
	struct DamageEffect {
		fx::EffectHandle handle;
		godot::Transform3D local;
	};
	struct Husk {
		uint16_t spawner = 0;
		uint8_t generation = 0;
		uint64_t node_id = 0;
		godot::Transform3D at;
		std::vector<fx::EffectHandle> effects;
		render::ProbeSlotHandle probe = render::kNoProbeSlot;
	};
	struct Shown {
		uint64_t node_id = 0;
		uint16_t kind = 0;
		uint8_t generation = 0;
		std::vector<uint64_t> part_ids;
		std::vector<SkinnedRuntime> skinned;
		uint64_t last_ns = 0;
		render::ProbeSlotHandle probe = render::kNoProbeSlot;
		godot::Transform3D probe_at;
	};
	void probe_parts(render::ProbeSlotHandle p_slot, const godot::Node3D &p_node);
	void step_skinned(Shown &r_shown, const host::PresentedVehicle &p_vehicle, const host::PresentedVehiclePose &p_pose,
			const godot::Transform3D &p_body, uint64_t p_now_ns);
	void release_probe(render::ProbeSlotHandle &r_slot);

	std::shared_ptr<const host::LevelVehicles> level_;
	std::unique_ptr<render::VehicleMeshSet> set_;
	std::vector<Kind> kinds_;
	std::map<uint16_t, Shown> shown_;
	std::map<std::string, std::vector<Part>> wrecks_;
	std::optional<present::VehicleDamageFx> damage_fx_;
	std::map<std::pair<uint16_t, uint16_t>, DamageEffect> damage_effects_;
	std::map<std::pair<uint16_t, uint16_t>, DamageEffect> engine_effects_;
	std::vector<Husk> husks_;
	DynamicProbes *probes_ = nullptr;
	host::VehicleWrecks wrecked_;
	std::optional<OwnVehicleSeat> own_;
	std::optional<std::pair<uint16_t, int>> own_camera_;
	std::vector<SeatedSoldierRoot> seated_;
	std::vector<render::TreeInfluence> wreck_sources_;
	ChaseCamera chase_;
	std::optional<std::array<uint32_t, 3>> chase_key_;
	present::VehicleZoom zoom_;
	std::optional<std::array<uint32_t, 3>> zoom_key_;
	godot::Node3D *root_ = nullptr;
	uint64_t root_id_ = 0;
	GameVehiclesStats stats_;
};

godot::Transform3D vehicle_body_transform(const sim::VehicleModel &p_model, const host::PresentedVehiclePose &p_pose);

godot::Transform3D vehicle_wheel_transform(const sim::VehicleWheelModel &p_wheel,
		const host::PresentedVehiclePose &p_pose, size_t p_index, const godot::Transform3D &p_rest);

}
