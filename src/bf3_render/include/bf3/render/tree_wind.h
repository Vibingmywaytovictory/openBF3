#pragma once

#include "bf3/core/gameplay/tree_rig.h"
#include "bf3/core/level/level_transform.h"
#include "bf3/core/math.h"
#include "bf3/core/result.h"
#include "bf3/core/worker_group.h"
#include "bf3/render/view_cull.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bf3::render {

// SOURCE: notes R6-VG2-rate rule 1: fixed 0.015 s steps, at most two steps of advance a frame.
inline constexpr float kTreeStep = 0.015f;
inline constexpr float kTreeMaxAdvance = 2.0f * kTreeStep;
// SOURCE: notes R6-VG2-rate and its checker: a 2.0 s pre-simulation, given at once after a camera jump over 5 m.
inline constexpr float kTreePreSimulation = 2.0f;
inline constexpr float kTreePreSimulationMove = 5.0f;
// SOURCE: notes R15-VG-cull R5 to R7 and its checker (K15 to K20): in counts of the updates that take a step, a tree
// set up is stamped 10 ahead, steps while the count is within 10 of its stamp and is freed past 20.
inline constexpr uint64_t kTreeIdleCounts = 10;
inline constexpr uint64_t kTreeSetUpGrace = 10;
inline constexpr uint64_t kTreeReleaseCounts = 20;
// SOURCE: notes R15-VG-cull checker (Not found, now answered): a tree's simulation takes 176 + 304 x nodes bytes.
inline constexpr size_t kTreeSimulationHeader = 176;
inline constexpr size_t kTreeSimulationPerNode = 304;
inline constexpr unsigned kTreeLanes = 4;
// SOURCE: notes R5-VG2 A4: gust height offset 0.1 m, travel 0.005 per metre, force scale 0.005 x 0.8.
inline constexpr float kTreeWindHeight = 0.1f;
inline constexpr float kTreeGustTravel = 0.005f;
inline constexpr float kTreeForceScale = 0.005f * 0.8f;
// SOURCE: notes R6-VG2-bones S1 and S2: the 0.2 pull past node 2, damping 1 / (dt + 1.06), restoring 200, the fixed
// 0.015 position factor, ground factor 0.4 and the 1e-6 gates.
inline constexpr float kTreeGravity = 0.2f;
inline constexpr float kTreeDampingBase = 1.06f;
inline constexpr float kTreeRestoring = 200.0f;
inline constexpr float kTreeRestoringStep = 0.015f;
inline constexpr float kTreeGroundFriction = 0.4f;
inline constexpr float kTreeThreshold = 1e-6f;
// SOURCE: notes R6-VG2-rate checker: up to 8 job calls a frame, each with its own pre-simulation budget.
inline constexpr uint32_t kTreeJobsPerFrame = 8;
// SOURCE: notes R5-VG2 A3: the wind direction without a visual environment.
inline constexpr core::Vec3 kTreeDefaultWindDirection{ 0.4f, 0.0f, 0.8434434f };
// SOURCE: notes R5-VG2 A4 and its checker: the four gust frequencies.
inline constexpr float kTreeGustFrequencies[4] = { 4.585867f, 1.485746f, 9.654985f, 31.567549f };

// SOURCE: notes R13-VG-nodes L1: the local-influence kinds, soldiers 0, helicopter rotors and missiles 2, explosions 4.
enum class TreeInfluenceKind : uint8_t { Soldier = 0, Rotor = 2, Missile = 2, Explosion = 4 };
// SOURCE: notes R13-VG-nodes L2 and L3: at most 2 records a tree a frame; the push's 500 cap and 0.1 factor, strength
// x 4 for kinds other than 2, the gust's u = 3.9 t with its three sines, and the 0.5 near-splash split.
inline constexpr size_t kTreeMaxInfluences = 2;
inline constexpr float kTreeInfluenceCap = 500.0f;
inline constexpr float kTreeInfluenceFactor = 0.1f;
inline constexpr float kTreeInfluenceSteady = 4.0f;
inline constexpr float kTreeInfluenceClock = 3.9f;
inline constexpr float kTreeInfluenceGustRates[3] = { 23.585867f, 11.485745f, 18.476854f };
inline constexpr float kTreeInfluenceGustWeights[3] = { 0.5f, 1.0f, 0.25f };
inline constexpr float kTreeInfluenceGustOffsets[3] = { 0.1f, 0.2f, 0.1f };
inline constexpr float kTreeInfluenceGustScale = 0.7f;
inline constexpr float kTreeSplashNear = 0.5f;
// SOURCE: notes R15-VG-split S5 and R17-VG-effects E9 with its checker: a tree with parts spawns its ground impact
// once, after more than 6 ground-clamp events counted at most 2 a step.
inline constexpr uint32_t kTreeGroundImpactClamps = 6;
inline constexpr uint32_t kTreeGroundClampsPerStep = 2;
// SOURCE: notes R13-VG-nodes L1: a soldier's sphere is 3 m around his position 1 m up at strength 1, a rotor's 45 r^2 m
// at strength r^2, an explosion's 2 x ShockwaveRadius + 10 m at ShockwaveImpulse / 40 + 0.3 for one frame.
inline constexpr float kTreeSoldierRadius = 3.0f;
inline constexpr float kTreeSoldierLift = 1.0f;
inline constexpr float kTreeRotorRadius = 45.0f;
inline constexpr float kTreeExplosionRadiusScale = 2.0f;
inline constexpr float kTreeExplosionRadiusAdd = 10.0f;
inline constexpr float kTreeExplosionImpulseScale = 1.0f / 40.0f;
inline constexpr float kTreeExplosionStrengthAdd = 0.3f;
// SOURCE: notes R18-VG-treerem H4 and its checker: the client missile's kind-2 record is created once with strength
// 1, radius 0 at the origin and never updated, so it is inert (notes R15-VG-missile M2 is refuted).
inline constexpr float kTreeMissileRadius = 0.0f;
inline constexpr float kTreeMissileStrength = 1.0f;

// SOURCE: notes R13-VG-nodes N3 and N4 with its checker: the bend's subtree share 0.5, and a stem break's K of 1 at the
// broken node before W and K scale by 0.85.
inline constexpr float kTreeBendShare = 0.5f;
inline constexpr float kTreeBreakStiffness = 1.0f;
inline constexpr float kTreeBreakScale = 0.85f;

// SOURCE: notes R13-VG-nodes N4 to N7: torn off, held in its own frame after an uproot, driven by a falling part after
// a stem break, and drawn with an all-zero skin.
enum TreeNodeState : uint8_t {
	kTreeNodeDetached = 1,
	kTreeNodeFrozen = 2,
	kTreeNodePhysics = 4,
	kTreeNodeHidden = 8,
};

struct TreeInfluence {
	TreeInfluenceKind kind = TreeInfluenceKind::Soldier;
	float strength = 0.0f;
	float radius = 0.0f;
	core::Vec3 centre;
};

enum class TreeInfluenceEvent : uint8_t { None, LocalWind, SplashNear, SplashDistant };

TreeInfluence soldier_influence(const core::Vec3 &p_position);
TreeInfluence rotor_influence(const core::Vec3 &p_position, float p_speed_ratio);
TreeInfluence explosion_influence(const core::Vec3 &p_position, float p_shockwave_radius, float p_shockwave_impulse);
TreeInfluence missile_influence();
float tree_influence_gust(float p_clock);
TreeInfluenceEvent tree_influence_event(const TreeInfluence &p_record, const core::Vec3 &p_tree_position);

// SOURCE: notes R5-VG2: the engine's VegetationSystemSettings defaults, as no bundle holds an instance.
struct VegetationSystemSettings {
	float wind_strength = 2.0f;
	float wind_variation = 1.1f;
	float wind_variation_rate = 0.1f;
	float time_scale = 1.0f;
	float max_active_distance = 250.0f;
	uint32_t max_pre_sims_per_job = 4;
	uint32_t job_count = 6;
	// SOURCE: notes R15-VG-cull data fields and K19: SimulationMemKbClient, in kilobytes of 1024 bytes.
	uint32_t simulation_mem_kb_client = 1024;
	bool draw = true;
	bool local_influences = true;
	// SOURCE: notes R20-VG-trees S7 and its checker: VegetationSystemSettings' code defaults for the shadow branch.
	bool shadow_mesh_enable = true;
	bool use_shadow_lod_offset = true;
	int32_t force_shadow_lod = -1;
};

using core::gameplay::build_tree_rig;
using core::gameplay::kTreeDegenerateBone;
using core::gameplay::kTreeMaxChildren;
using core::gameplay::read_tree_rig;
using core::gameplay::TreeRig;
using core::gameplay::TreeRigData;

struct TreeWind {
	core::Vec3 direction = kTreeDefaultWindDirection;
	float strength = 0.0f;
	float rate = 0.0f;
	float variation = 0.0f;
};

struct LevelWind {
	float direction_degrees = 0.0f;
	float strength = 0.0f;
};

TreeWind tree_wind(const VegetationSystemSettings &p_settings, const std::optional<LevelWind> &p_level);

core::Vec3 tree_gust(const TreeWind &p_wind, const core::Vec3 &p_tree_position, float p_clock);

core::Vec3 tree_local_force(const core::level::LevelTransform &p_tree, const core::Vec3 &p_force);

core::Transform tree_root_frame(const core::level::LevelTransform &p_tree);

class TreeSim {
public:
	explicit TreeSim(std::shared_ptr<const TreeRig> p_rig, const core::Transform &p_root = {});

	void step(const core::Vec3 &p_local_force, std::span<const TreeInfluence> p_influences = {}, float p_clock = 0.0f);
	void push_influences(std::span<const TreeInfluence> p_influences, float p_clock);
	void bend(uint32_t p_node, float p_magnitude, const core::Vec3 &p_direction, bool p_with_body);
	void break_stem(uint32_t p_node);
	void split(uint32_t p_base, uint32_t p_joint);
	void drive(uint32_t p_node, const core::Transform &p_frame);
	void uproot();
	void rip(uint32_t p_node);

	const TreeRig &rig() const { return *rig_; }
	const std::vector<uint8_t> &states() const { return states_; }
	const std::vector<float> &stiffness() const { return stiffness_; }
	const std::vector<float> &wind() const { return wind_; }
	const std::vector<uint8_t> &rigid() const { return rigid_; }
	const std::vector<core::Vec3> &positions() const { return positions_; }
	const std::vector<core::Vec3> &velocities() const { return velocities_; }
	const std::vector<core::Transform> &frames() const { return frames_; }
	uint32_t ground_clamps() const { return ground_clamps_; }

	std::vector<core::Transform> bone_offsets() const;
	void bone_offsets(std::vector<core::Transform> &r_offsets) const;

private:
	void rebuild(uint32_t p_parent);
	void restore(uint32_t p_bone, const core::Vec3 &p_direction, const core::Transform &p_parent);
	void hold_above_ground(uint32_t p_node);
	void bend_below(uint32_t p_node, float p_hit_height, const core::Vec3 &p_push, bool p_skip_stems);
	void scale_broken(uint32_t p_node);
	bool has(uint32_t p_node, uint8_t p_state) const { return (states_[p_node] & p_state) != 0; }

	std::shared_ptr<const TreeRig> rig_;
	std::vector<core::Vec3> positions_;
	std::vector<core::Vec3> velocities_;
	std::vector<core::Transform> frames_;
	std::vector<uint8_t> states_;
	std::vector<float> stiffness_;
	std::vector<float> wind_;
	std::vector<uint8_t> rigid_;
	uint32_t clamps_ = 0;
	uint32_t ground_clamps_ = 0;
};

std::vector<core::Transform> tree_bone_poses(const TreeSim &p_sim, const core::level::LevelTransform &p_tree);

void tree_bone_poses(
		const TreeSim &p_sim, const core::level::LevelTransform &p_tree, std::vector<core::Transform> &r_poses);

using core::gameplay::add_level_tree;
using core::gameplay::level_trees;
using core::gameplay::LevelTrees;
using core::gameplay::TreePlacement;

class TreeForest {
public:
	TreeForest(std::vector<std::shared_ptr<const TreeRig>> p_rigs, std::vector<TreePlacement> p_trees,
			const VegetationSystemSettings &p_settings = {},
			std::span<const std::optional<TreeLocalBox>> p_boxes = {});

	// WHY: p_posed runs on the step lanes for each tree whose poses that step set, so work on a tree's own poses
	// leaves the main thread; it must touch only that tree's data.
	void frame(float p_dt, const core::Vec3 &p_camera, const TreeWind &p_wind,
			const std::function<void(size_t)> &p_posed = {}, std::span<const TreeInfluence> p_sources = {});
	void keep_poses(bool p_keep) { keep_poses_ = p_keep; }
	// WHY: a forest given no views counts every tree in range as seen, for callers that have no camera.
	void set_views(std::optional<std::vector<TreeView>> p_views) { views_ = std::move(p_views); }
	void set_hold_rest(bool p_on) { hold_rest_ = p_on; }
	void set_cull_views(const ViewCamera &p_camera, std::span<const SunCascade> p_cascades);
	void set_screen(std::optional<ViewCamera> p_camera, float p_scale = 1.0f) {
		screen_camera_ = p_camera;
		screen_projection_ = p_camera ? std::optional<ScreenProjection>(screen_projection(*p_camera)) : std::nullopt;
		screen_scale_ = p_scale;
	}
	void set_screen_box(size_t p_tree, const core::Vec3 &p_low, const core::Vec3 &p_high, float p_minimum);
	void break_tree(size_t p_tree, uint32_t p_node);
	void rip_tree(size_t p_tree, uint32_t p_node);
	void split_tree(size_t p_tree, uint32_t p_base, uint32_t p_joint);
	void uproot_tree(size_t p_tree);
	void restore();
	void drive_tree(size_t p_tree, uint32_t p_node, const core::Transform &p_frame);
	void bend_tree(size_t p_tree, float p_magnitude, const core::Vec3 &p_direction, bool p_with_body = false);
	std::optional<size_t> tree_at(const core::Vec3 &p_point) const;

	size_t trees() const { return trees_.size(); }
	const TreePlacement &placement(size_t p_tree) const { return trees_[p_tree]; }
	const TreeLocalBox &local_box(size_t p_tree) const { return boxes_[p_tree]; }
	core::Vec3 cull_centre(size_t p_tree) const { return cull_[p_tree].centre; }
	float cull_radius(size_t p_tree) const { return cull_[p_tree].half_diagonal; }
	const TreeSim *sim(size_t p_tree) const { return states_[p_tree].sim.get(); }
	bool stepped(size_t p_tree) const { return states_[p_tree].stepped_frame == frames_; }
	bool moved(size_t p_tree) const { return states_[p_tree].moved_frame == frames_; }
	const std::vector<core::Transform> &poses(size_t p_tree) const { return states_[p_tree].poses; }
	bool posed(size_t p_tree) const { return states_[p_tree].posed; }
	bool stamped(size_t p_tree) const { return states_[p_tree].stamped_frame == frames_; }
	float clock() const { return clock_; }
	uint64_t steps() const { return steps_; }
	uint64_t counts() const { return count_; }
	uint64_t released() const { return released_; }
	uint64_t evicted() const { return evicted_; }
	size_t simulation_bytes() const { return simulation_bytes_; }
	size_t in_range() const { return in_range_; }
	size_t active() const;
	std::span<const TreeInfluence> influences(size_t p_tree) const {
		return { states_[p_tree].influences.data(), states_[p_tree].held };
	}
	const std::vector<std::pair<size_t, TreeInfluenceEvent>> &events() const { return events_; }
	const std::vector<size_t> &ground_impacts() const { return ground_impacts_; }
	uint64_t influenced_steps() const { return influenced_steps_; }
	std::optional<float> nearest_influence_gap() const { return nearest_gap_; }

private:
	struct State {
		std::unique_ptr<TreeSim> sim;
		float pre_simulation = 0.0f;
		bool wants_pre_simulation = false;
		bool posed = false;
		bool queued = false;
		bool queued_on_jump = false;
		uint64_t stamp = 0;
		uint64_t stamped_frame = 0;
		uint64_t stepped_frame = 0;
		uint64_t moved_frame = 0;
		std::vector<core::Transform> poses;
		std::array<TreeInfluence, kTreeMaxInfluences> influences{};
		size_t held = 0;
	};

	struct Bounds {
		core::Vec3 centre;
		float half_diagonal = 0.0f;
	};

	struct ScreenBox {
		core::Vec3 low;
		core::Vec3 high;
		ScreenCorners corners{};
		float minimum = 0.0f;
		bool set = false;
	};

	struct Drive {
		uint32_t node = 0;
		bool ripped = false;
		std::optional<uint32_t> split_from;
		std::optional<core::Transform> frame;
	};

	void replay(size_t p_tree);

	void take_influences(std::span<const TreeInfluence> p_sources);
	bool seen(size_t p_tree) const;
	bool broken(size_t p_tree) const;
	void free_simulation(State &r_state);

	std::vector<std::shared_ptr<const TreeRig>> rigs_;
	std::vector<TreePlacement> trees_;
	std::vector<State> states_;
	std::vector<Bounds> bounds_;
	std::vector<TreeLocalBox> boxes_;
	std::vector<Bounds> cull_;
	std::vector<ScreenBox> screen_;
	std::optional<ViewCamera> screen_camera_;
	std::optional<ScreenProjection> screen_projection_;
	float screen_scale_ = 1.0f;
	std::vector<std::vector<Drive>> drives_;
	std::vector<uint8_t> uprooted_;
	bool hold_rest_ = false;
	std::optional<std::vector<TreeView>> views_;
	std::vector<uint32_t> queue_;
	size_t simulation_bytes_ = 0;
	size_t in_range_ = 0;
	uint64_t count_ = 0;
	uint64_t released_ = 0;
	uint64_t evicted_ = 0;
	std::vector<std::pair<size_t, TreeInfluenceEvent>> events_;
	std::vector<size_t> ground_impacts_;
	std::vector<uint8_t> grounded_;
	uint64_t influenced_steps_ = 0;
	std::optional<float> nearest_gap_;
	VegetationSystemSettings settings_;
	std::optional<core::Vec3> last_camera_;
	float clock_ = 0.0f;
	float accumulator_ = 0.0f;
	uint64_t frames_ = 0;
	uint64_t steps_ = 0;
	bool keep_poses_ = false;
	std::unique_ptr<core::WorkerGroup> lanes_;
};

size_t tree_slots_without_pose(std::span<const int32_t> p_first_bone, const TreeForest &p_forest);
}
