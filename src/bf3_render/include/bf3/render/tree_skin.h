#pragma once

#include "bf3/core/math.h"
#include "bf3/core/result.h"
#include "bf3/render/mesh_prep.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bf3::render {

inline constexpr std::string_view kTreeBonesGlobal = "bf3_tree_bones";
inline constexpr std::string_view kTreeBoneParam = "bf3_tree_bone";
inline constexpr uint32_t kTreeBoneTexels = 3;
inline constexpr uint32_t kTreeBoneFloats = kTreeBoneTexels * 4;
// WHY: a bone's three texels stay on one texture row, so a row holds a whole number of bones.
inline constexpr uint32_t kTreeBonesPerRow = 512;
inline constexpr uint32_t kTreeBoneTextureWidth = kTreeBonesPerRow * kTreeBoneTexels;

core::Result<std::string> tree_skin_shader(std::string_view p_code);

void tree_bone_texels(const std::vector<core::Transform> &p_poses, float *r_texels);

struct TreeBoneBox {
	core::Vec3 lo{};
	core::Vec3 hi{};
	bool used = false;
};

void add_tree_bone_boxes(const PreparedSurface &p_surface, std::vector<TreeBoneBox> &r_boxes);

std::optional<std::pair<core::Vec3, core::Vec3>> tree_posed_bounds(
		const std::vector<TreeBoneBox> &p_boxes, const std::vector<core::Transform> &p_poses);

}
