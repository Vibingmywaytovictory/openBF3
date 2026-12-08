#pragma once

#include "bf3/core/ebx.h"
#include "bf3/core/level/level_transform.h"
#include "bf3/core/math.h"
#include "bf3/core/result.h"
#include "bf3/core/worker_group.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bf3::core::level {
class World;
struct PlacedObject;
}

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
// 0.015 position factor, ground factor 0.4, the 1e-6 gates, the 0.01 degenerate bone, at most 10 children a node.
inline constexpr float kTreeGravity = 0.2f;
inline constexpr float kTreeDampingBase = 1.06f;
inline constexpr float kTreeRestoring = 200.0f;
inline constexpr float kTreeRestoringStep = 0.015f;
inline constexpr float kTreeGroundFriction = 0.4f;
inline constexpr float kTreeThreshold = 1e-6f;
inline constexpr float kTreeDegenerateBone = 0.01f;
inline constexpr size_t kTreeMaxChildren = 10;
// SOURCE: notes R6-VG2-rate checker: up to 8 job calls a frame, each with its own pre-simulation budget.
inline constexpr uint32_t kTreeJobsPerFrame = 8;
// SOURCE: notes R5-VG2 A3: the wind direction without a visual environment.
inline constexpr core::Vec3 kTreeDefaultWindDirection{ 0.4f, 0.0f, 0.8434434f };
// SOURCE: notes R5-VG2 A4 and its checker: the four gust frequencies.
inline constexpr float kTreeGustFrequencies[4] = { 4.585867f, 1.485746f, 9.654985f, 31.567549f };

// SOURCE: notes R13-VG-nodes L1: the local-influence kinds, soldiers 0, helicopter rotors and missiles 2, explosions 4.
enum class TreeInfluenceKind : uint8_t { Soldier = 0, Rotor = 2, Explosion = 4 };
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
// SOURCE: notes R13-VG-nodes L1: a soldier's sphere is 3 m around his position 1 m up at strength 1, a rotor's 45 r^2 m
// at strength r^2, an explosion's 2 x ShockwaveRadius + 10 m at ShockwaveImpulse / 40 + 0.3 for one frame.
inline constexpr float kTreeSoldierRadius = 3.0f;
inline constexpr float kTreeSoldierLift = 1.0f;
inline constexpr float kTreeRotorRadius = 45.0f;
inline constexpr float kTreeExplosionRadiusScale = 2.0f;
inline constexpr float kTreeExplosionRadiusAdd = 10.0f;
inline constexpr float kTreeExplosionImpulseScale = 1.0f / 40.0f;
inline constexpr float kTreeExplosionStrengthAdd = 0.3f;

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
};

struct TreeRig {
	std::vector<int32_t> parents;
	std::vector<std::vector<uint32_t>> children;
	std::vector<uint32_t> tips;
	std::vector<core::Transform> rest;
	std::vector<core::Transform> rest_frames;
	std::vector<core::Transform> rest_frames_inverse;
	std::vector<core::Vec3> offsets;
	std::vector<core::Vec3> rest_directions;
	std::vector<core::Vec3> sides;
	std::vector<float> stiffness;
	std::vector<float> wind;
	std::vector<float> height;
	std::vector<float> length;
	std::vector<uint8_t> stem;
	std::vector<uint8_t> rigid;
	std::vector<uint32_t> driven;
	std::vector<std::vector<uint32_t>> descendants;
	uint32_t stem_bones = 0;
	float ground = 0.0f;

	size_t bones() const { return parents.size(); }
};

struct TreeRigData {
	std::vector<int32_t> parents;
	std::vector<core::Transform> locals;
	std::vector<core::Vec3> translations;
	uint32_t stem_bones = 0;
	float stem_stiffness = 0.0f, stem_stiffness_spread = 0.0f, branch_stiffness = 0.0f, branch_stiffness_l2 = 0.0f;
	float wind_stem = 0.0f, wind_branch = 0.0f, wind_branch_l2 = 0.0f;
	float joint_threshold = 0.0f, ground = 0.0f;
};

core::Result<TreeRig> build_tree_rig(const TreeRigData &p_data);

core::Result<TreeRig> read_tree_rig(const core::EbxInstance &p_tree);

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
	void drive(uint32_t p_node, const core::Transform &p_frame);
	void uproot();
	void rip(uint32_t p_node);

	const TreeRig &rig() const { return *rig_; }
	const std::vector<uint8_t> &states() const { return states_; }
	const std::vector<float> &stiffness() const { return stiffness_; }
	const std::vector<float> &wind() const { return wind_; }
	const std::vector<core::Vec3> &positions() const { return positions_; }
	const std::vector<core::Vec3> &velocities() const { return velocities_; }
	const std::vector<core::Transform> &frames() const { return frames_; }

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
};

std::vector<core::Transform> tree_bone_poses(const TreeSim &p_sim, const core::level::LevelTransform &p_tree);

void tree_bone_poses(
		const TreeSim &p_sim, const core::level::LevelTransform &p_tree, std::vector<core::Transform> &r_poses);

struct TreePlacement {
	uint32_t rig = 0;
	core::level::LevelTransform transform;
};

struct LevelTrees {
	std::vector<std::shared_ptr<const TreeRig>> rigs;
	std::vector<core::EbxInstance> entities;
	std::vector<TreePlacement> trees;
	std::vector<size_t> objects;
	std::vector<std::string> failures;
};

std::optional<uint32_t> add_level_tree(LevelTrees &r_trees, const core::level::PlacedObject &p_object,
		const core::level::LevelTransform &p_transform, size_t p_object_index);

LevelTrees level_trees(const core::level::World &p_world);

struct TreePlane {
	core::Vec3 normal;
	float distance = 0.0f;
};

struct TreeView {
	std::array<TreePlane, 6> planes{};
	core::Vec3 sweep{};
};

bool tree_view_sees(const TreeView &p_view, const core::Vec3 &p_centre, float p_radius);

class TreeForest {
public:
	TreeForest(std::vector<std::shared_ptr<const TreeRig>> p_rigs, std::vector<TreePlacement> p_trees,
			const VegetationSystemSettings &p_settings = {});

	// WHY: p_posed runs on the step lanes for each tree whose poses that step set, so work on a tree's own poses
	// leaves the main thread; it must touch only that tree's data.
	void frame(float p_dt, const core::Vec3 &p_camera, const TreeWind &p_wind,
			const std::function<void(size_t)> &p_posed = {}, std::span<const TreeInfluence> p_sources = {});
	void keep_poses(bool p_keep) { keep_poses_ = p_keep; }
	// WHY: a forest given no views counts every tree in range as seen, for callers that have no camera.
	void set_views(std::optional<std::vector<TreeView>> p_views) { views_ = std::move(p_views); }
	void set_cull_box(size_t p_tree, const core::Vec3 &p_low, const core::Vec3 &p_high);

	size_t trees() const { return trees_.size(); }
	const TreePlacement &placement(size_t p_tree) const { return trees_[p_tree]; }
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

	void take_influences(std::span<const TreeInfluence> p_sources);
	bool seen(size_t p_tree) const;
	void free_simulation(State &r_state);

	std::vector<std::shared_ptr<const TreeRig>> rigs_;
	std::vector<TreePlacement> trees_;
	std::vector<State> states_;
	std::vector<Bounds> bounds_;
	std::vector<Bounds> cull_;
	std::optional<std::vector<TreeView>> views_;
	std::vector<uint32_t> queue_;
	size_t simulation_bytes_ = 0;
	size_t in_range_ = 0;
	uint64_t count_ = 0;
	uint64_t released_ = 0;
	uint64_t evicted_ = 0;
	std::vector<std::pair<size_t, TreeInfluenceEvent>> events_;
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

}
