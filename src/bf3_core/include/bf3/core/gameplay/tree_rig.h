#pragma once

#include "bf3/core/ebx.h"
#include "bf3/core/level/level_transform.h"
#include "bf3/core/math.h"
#include "bf3/core/result.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::core {
class EbxResolver;
}

namespace bf3::core::level {
class World;
struct PlacedObject;
}

namespace bf3::core::gameplay {

// SOURCE: notes R6-VG2-bones S1 and S2: the 0.01 degenerate bone, at most 10 children a node.
inline constexpr float kTreeDegenerateBone = 0.01f;
inline constexpr size_t kTreeMaxChildren = 10;

struct TreeRig {
	std::vector<int32_t> parents;
	std::vector<std::vector<uint32_t>> children;
	std::vector<uint32_t> tips;
	std::vector<Transform> rest;
	std::vector<Transform> rest_frames;
	std::vector<Transform> rest_frames_inverse;
	std::vector<Vec3> offsets;
	std::vector<Vec3> rest_directions;
	std::vector<Vec3> sides;
	std::vector<float> stiffness;
	std::vector<float> wind;
	std::vector<float> height;
	std::vector<float> length;
	std::vector<uint8_t> stem;
	std::vector<uint8_t> rigid;
	std::vector<uint8_t> short_base;
	std::vector<uint32_t> driven;
	std::vector<std::vector<uint32_t>> descendants;
	uint32_t stem_bones = 0;
	float ground = 0.0f;

	size_t bones() const { return parents.size(); }
};

struct TreeRigData {
	std::vector<int32_t> parents;
	std::vector<Transform> locals;
	std::vector<Vec3> translations;
	uint32_t stem_bones = 0;
	float stem_stiffness = 0.0f, stem_stiffness_spread = 0.0f, branch_stiffness = 0.0f, branch_stiffness_l2 = 0.0f;
	float wind_stem = 0.0f, wind_branch = 0.0f, wind_branch_l2 = 0.0f;
	float joint_threshold = 0.0f, ground = 0.0f;
};

Result<float> tree_field_number(const EbxInstance &p_tree, std::string_view p_field);

Result<TreeRig> build_tree_rig(const TreeRigData &p_data);

Result<TreeRig> read_tree_rig(const EbxInstance &p_tree);

struct TreeBreakData {
	float stem_hitpoints = 0.0f;
	float branch_hitpoints = 0.0f;
	float branch_l2_hitpoints = 0.0f;
	float collision_impact_multiplier = 1.0f;
	float stem_physics_width = 0.0f;
	float parts_time_to_live = 0.0f;
	float fall_direction_start = 0.0f;
	float fall_direction_end = 0.0f;
	bool constraint_stem_b1 = false;
	bool use_physics_shapes = false;
};

Result<TreeBreakData> read_tree_break_data(const EbxInstance &p_tree);

struct TreeEffects {
	std::string collision;
	std::string bullet_impact;
	std::string splash_near;
	std::string splash_distant;
	std::string local_wind;
	std::string stem_rip;
	std::string tree_fall;
	std::string ground_impact;
};

TreeEffects read_tree_effects(const EbxResolver &p_db, const EbxInstance &p_tree);

struct TreePlacement {
	uint32_t rig = 0;
	level::LevelTransform transform;
	bool casts_sun_shadow = true;
};

struct LevelTrees {
	std::vector<std::shared_ptr<const TreeRig>> rigs;
	std::vector<EbxInstance> entities;
	std::vector<std::optional<TreeBreakData>> breaks;
	std::vector<TreeEffects> effects;
	std::vector<TreePlacement> trees;
	std::vector<size_t> objects;
	std::vector<std::string> failures;
};

std::optional<uint32_t> add_level_tree(LevelTrees &r_trees, const level::PlacedObject &p_object,
		const level::LevelTransform &p_transform, size_t p_object_index);

LevelTrees level_trees(const level::World &p_world);

void read_level_tree_effects(LevelTrees &r_trees, const EbxResolver &p_db);
}
