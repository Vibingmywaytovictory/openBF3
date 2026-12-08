#pragma once

#include "bf3/core/math.h"
#include "bf3/core/result.h"
#include "bf3/render/mesh_prep.h"

#include <cstdint>
#include <optional>
#include <set>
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
inline constexpr size_t kTreeBoneLayerBytes = size_t(kTreeBoneTextureWidth) * 4 * sizeof(float);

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

// WHY: the bone texture is one row a layer, sized once for every tree of the level, and a set-up tree takes the lowest
// free slot, so the trees stepping crowd into few layers and a step frame sends only the layers they touched.
class TreeBoneSlots {
public:
	TreeBoneSlots() = default;
	TreeBoneSlots(size_t p_trees, uint32_t p_slot_bones);

	uint32_t layers() const { return layers_; }
	uint32_t slot_bones() const { return slot_bones_; }
	size_t taken() const { return taken_; }
	std::optional<uint32_t> take();
	void give_back(uint32_t p_first_bone);

	static uint32_t layer_of(uint32_t p_first_bone) { return p_first_bone / kTreeBonesPerRow; }

private:
	uint32_t slot_bones_ = 0;
	uint32_t per_layer_ = 0;
	uint32_t layers_ = 0;
	size_t taken_ = 0;
	std::set<uint32_t> free_;
};
}
