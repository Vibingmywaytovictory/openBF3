#include "bf3/render/tree_skin.h"

#include <algorithm>

namespace bf3::render {

namespace {

using core::Transform;
using core::Vec3;

constexpr std::string_view kShaderType = "shader_type spatial;\n";
constexpr std::string_view kRenderMode = "render_mode ";
constexpr std::string_view kVertex = "void vertex() {\n";
constexpr std::string_view kFragment = "void fragment()";

std::string skin_head() {
	return "instance uniform int " + std::string(kTreeBoneParam) + " = -1;\nglobal uniform sampler2DArray " +
			std::string(kTreeBonesGlobal) + ";\n";
}

// WHY: the same blend of bone rows Godot's skeleton pass applies before the vertex program, so a tree draws as it did
// with a skeleton while its instances share one mesh.
std::string skin_body() {
	const std::string bone(kTreeBoneParam), bones(kTreeBonesGlobal);
	const std::string per_row = std::to_string(kTreeBonesPerRow);
	return "\tif (" + bone +
			" >= 0) {\n"
			"\t\tvec4 bf3_r0 = vec4(0.0), bf3_r1 = vec4(0.0), bf3_r2 = vec4(0.0);\n"
			"\t\tfor (int bf3_k = 0; bf3_k < 4; ++bf3_k) {\n"
			"\t\t\tint bf3_b = " +
			bone +
			" + int(BONE_INDICES[bf3_k]);\n"
			"\t\t\tivec3 bf3_at = ivec3((bf3_b % " +
			per_row + ") * " + std::to_string(kTreeBoneTexels) + ", 0, bf3_b / " + per_row +
			");\n"
			"\t\t\tbf3_r0 += BONE_WEIGHTS[bf3_k] * texelFetch(" +
			bones +
			", bf3_at, 0);\n"
			"\t\t\tbf3_r1 += BONE_WEIGHTS[bf3_k] * texelFetch(" +
			bones +
			", bf3_at + ivec3(1, 0, 0), 0);\n"
			"\t\t\tbf3_r2 += BONE_WEIGHTS[bf3_k] * texelFetch(" +
			bones +
			", bf3_at + ivec3(2, 0, 0), 0);\n"
			"\t\t}\n"
			"\t\tvec4 bf3_p = vec4(VERTEX, 1.0);\n"
			"\t\tVERTEX = vec3(dot(bf3_r0, bf3_p), dot(bf3_r1, bf3_p), dot(bf3_r2, bf3_p));\n"
			"\t\tNORMAL = normalize(vec3(dot(bf3_r0.xyz, NORMAL), dot(bf3_r1.xyz, NORMAL), dot(bf3_r2.xyz, NORMAL)));\n"
			"\t\tTANGENT = normalize(vec3(dot(bf3_r0.xyz, TANGENT), dot(bf3_r1.xyz, TANGENT), dot(bf3_r2.xyz, "
			"TANGENT)));\n"
			"\t\tBINORMAL = normalize(vec3(dot(bf3_r0.xyz, BINORMAL), dot(bf3_r1.xyz, BINORMAL), dot(bf3_r2.xyz, "
			"BINORMAL)));\n"
			"\t}\n";
}

void grow(TreeBoneBox &r_box, const Vec3 &p_p) {
	if (!r_box.used) {
		r_box = { p_p, p_p, true };
		return;
	}
	for (size_t i = 0; i < 3; ++i) {
		r_box.lo[i] = std::min(r_box.lo[i], p_p[i]);
		r_box.hi[i] = std::max(r_box.hi[i], p_p[i]);
	}
}

}

core::Result<std::string> tree_skin_shader(std::string_view p_code) {
	if (p_code.find(kShaderType) != 0) {
		return core::make_error("the tree skin needs a spatial shader");
	}
	if (p_code.find(skin_head()) != std::string_view::npos) {
		return core::make_error("the shader already carries the tree skin");
	}
	const size_t mode = p_code.find(kRenderMode);
	const size_t mode_end = mode == std::string_view::npos ? std::string_view::npos : p_code.find(";\n", mode);
	const std::string_view modes =
			mode_end == std::string_view::npos ? std::string_view() : p_code.substr(mode, mode_end - mode);
	if (modes.find("world_vertex_coords") != std::string_view::npos ||
			modes.find("skip_vertex_transform") != std::string_view::npos) {
		return core::make_error("the shader's vertices are not in model space");
	}
	std::string code(p_code);
	const size_t head_at = mode_end == std::string_view::npos ? kShaderType.size() : mode_end + 2;
	code.insert(head_at, skin_head());
	const size_t vertex = code.find(kVertex);
	if (vertex != std::string::npos) {
		code.insert(vertex + kVertex.size(), skin_body());
		return code;
	}
	const size_t fragment = code.find(kFragment);
	if (fragment == std::string::npos) {
		return core::make_error("the shader has neither a vertex nor a fragment function");
	}
	code.insert(fragment, std::string(kVertex) + skin_body() + "}\n");
	return code;
}

void tree_bone_texels(const std::vector<Transform> &p_poses, float *r_texels) {
	for (size_t b = 0; b < p_poses.size(); ++b) {
		const Transform &t = p_poses[b];
		float *row = r_texels + b * kTreeBoneFloats;
		for (size_t i = 0; i < 3; ++i) {
			row[i * 4 + 0] = t.right[i];
			row[i * 4 + 1] = t.up[i];
			row[i * 4 + 2] = t.forward[i];
			row[i * 4 + 3] = t.trans[i];
		}
	}
}

// WHY: Godot bounds a skinned instance by each bone's box of the vertices it weighs, moved by the bone's pose.
void add_tree_bone_boxes(const PreparedSurface &p_surface, std::vector<TreeBoneBox> &r_boxes) {
	const size_t n = p_surface.vertex_count();
	if (p_surface.bones.size() != n * 4 || p_surface.weights.size() != n * 4) {
		return;
	}
	for (size_t v = 0; v < n; ++v) {
		const Vec3 p{ p_surface.positions[v * 3], p_surface.positions[v * 3 + 1], p_surface.positions[v * 3 + 2] };
		for (size_t l = 0; l < 4; ++l) {
			const int32_t bone = p_surface.bones[v * 4 + l];
			if (bone < 0 || !(p_surface.weights[v * 4 + l] > 0.0f)) {
				continue;
			}
			if (size_t(bone) >= r_boxes.size()) {
				r_boxes.resize(size_t(bone) + 1);
			}
			grow(r_boxes[size_t(bone)], p);
		}
	}
}

std::optional<std::pair<Vec3, Vec3>> tree_posed_bounds(
		const std::vector<TreeBoneBox> &p_boxes, const std::vector<Transform> &p_poses) {
	TreeBoneBox out;
	for (size_t b = 0; b < p_boxes.size(); ++b) {
		const TreeBoneBox &box = p_boxes[b];
		if (!box.used) {
			continue;
		}
		const Transform rest_pose;
		const Transform &pose = b < p_poses.size() ? p_poses[b] : rest_pose;
		const Vec3 mid{ 0.5f * (box.lo.x + box.hi.x), 0.5f * (box.lo.y + box.hi.y), 0.5f * (box.lo.z + box.hi.z) };
		const Vec3 half{ 0.5f * (box.hi.x - box.lo.x), 0.5f * (box.hi.y - box.lo.y), 0.5f * (box.hi.z - box.lo.z) };
		const Vec3 centre{ pose.right.x * mid.x + pose.up.x * mid.y + pose.forward.x * mid.z + pose.trans.x,
			pose.right.y * mid.x + pose.up.y * mid.y + pose.forward.y * mid.z + pose.trans.y,
			pose.right.z * mid.x + pose.up.z * mid.y + pose.forward.z * mid.z + pose.trans.z };
		const Vec3 extent{ std::fabs(pose.right.x) * half.x + std::fabs(pose.up.x) * half.y +
								   std::fabs(pose.forward.x) * half.z,
			std::fabs(pose.right.y) * half.x + std::fabs(pose.up.y) * half.y + std::fabs(pose.forward.y) * half.z,
			std::fabs(pose.right.z) * half.x + std::fabs(pose.up.z) * half.y + std::fabs(pose.forward.z) * half.z };
		if (!out.used) {
			out.used = true;
			out.lo = { centre.x - extent.x, centre.y - extent.y, centre.z - extent.z };
			out.hi = { centre.x + extent.x, centre.y + extent.y, centre.z + extent.z };
		} else {
			out.lo = { std::min(out.lo.x, centre.x - extent.x), std::min(out.lo.y, centre.y - extent.y),
				std::min(out.lo.z, centre.z - extent.z) };
			out.hi = { std::max(out.hi.x, centre.x + extent.x), std::max(out.hi.y, centre.y + extent.y),
				std::max(out.hi.z, centre.z + extent.z) };
		}
	}
	if (!out.used) {
		return std::nullopt;
	}
	return std::make_pair(out.lo, out.hi);
}

TreeBoneSlots::TreeBoneSlots(size_t p_trees, uint32_t p_slot_bones) :
		slot_bones_(std::clamp<uint32_t>(p_slot_bones, 1, kTreeBonesPerRow)),
		per_layer_(kTreeBonesPerRow / slot_bones_) {
	layers_ = uint32_t((p_trees + per_layer_ - 1) / per_layer_);
	for (uint32_t s = 0; s < p_trees; ++s) {
		free_.insert(s);
	}
}

std::optional<uint32_t> TreeBoneSlots::take() {
	if (free_.empty()) {
		return std::nullopt;
	}
	const uint32_t slot = *free_.begin();
	free_.erase(free_.begin());
	++taken_;
	return (slot / per_layer_) * kTreeBonesPerRow + (slot % per_layer_) * slot_bones_;
}

void TreeBoneSlots::give_back(uint32_t p_first_bone) {
	const uint32_t slot = layer_of(p_first_bone) * per_layer_ + (p_first_bone % kTreeBonesPerRow) / slot_bones_;
	if (free_.insert(slot).second) {
		--taken_;
	}
}
}
