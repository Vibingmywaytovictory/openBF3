#include "placed_decal_draw.h"

#include "level_upload.h"

#include "bf3/render/placed_decals.h"
#include "bf3/render/surface_light.h"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/string_name.hpp>

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace bf3::godot_side {

using godot::RenderingServer;
using godot::RID;

namespace {

constexpr size_t kLightColumns = 8;
constexpr size_t kLightBlocks = 64;
constexpr size_t kLightWidth = kLightColumns * kLightBlocks;
constexpr size_t kMaxGroupPieces = 256;

godot::StringName global_name(std::string_view p_name) {
	return godot::StringName(std::string(p_name).c_str());
}

void append_surface(render::PreparedSurface &r_dst, const render::PreparedSurface &p_src, uint8_t p_light_index) {
	const int32_t base = int32_t(r_dst.positions.size() / 3);
	const size_t count = p_src.vertex_count();
	r_dst.positions.insert(r_dst.positions.end(), p_src.positions.begin(), p_src.positions.end());
	r_dst.normals.insert(r_dst.normals.end(), p_src.normals.begin(), p_src.normals.end());
	r_dst.tangents.insert(r_dst.tangents.end(), p_src.tangents.begin(), p_src.tangents.end());
	r_dst.uv0.insert(r_dst.uv0.end(), p_src.uv0.begin(), p_src.uv0.end());
	r_dst.uv1.insert(r_dst.uv1.end(), p_src.uv1.begin(), p_src.uv1.end());
	r_dst.uv2.insert(r_dst.uv2.end(), p_src.uv2.begin(), p_src.uv2.end());
	r_dst.uv_radiosity.insert(r_dst.uv_radiosity.end(), p_src.uv_radiosity.begin(), p_src.uv_radiosity.end());
	r_dst.receiver_uv2.insert(r_dst.receiver_uv2.end(), p_src.receiver_uv2.begin(), p_src.receiver_uv2.end());
	r_dst.receiver_tangent.insert(
			r_dst.receiver_tangent.end(), p_src.receiver_tangent.begin(), p_src.receiver_tangent.end());
	const size_t color_start = r_dst.colors.size();
	if (p_src.colors.size() == count * 4) {
		r_dst.colors.insert(r_dst.colors.end(), p_src.colors.begin(), p_src.colors.end());
	} else {
		r_dst.colors.resize(color_start + count * 4, 255);
	}
	// WHY: merged pieces take one material per pair, so each source piece's surface-light row index rides in
	// COLOR.a while the receiver's colour RGB stays intact; receiver gloss code reads colour RGB only.
	for (size_t v = 0; v < count; ++v) {
		r_dst.colors[color_start + v * 4 + 3] = p_light_index;
	}
	r_dst.indices.reserve(r_dst.indices.size() + p_src.indices.size());
	for (const int32_t index : p_src.indices) {
		r_dst.indices.push_back(base + index);
	}
}

}

void PlacedDecalDraw::begin(const render::LevelScenePlan &p_plan) {
	by_mesh_.assign(p_plan.meshes.size(), {});
	const render::PlacedDecalPlan &decals = p_plan.placed_decals;
	for (uint32_t d = 0; d < decals.decals.size(); ++d) {
		const render::PlacedDecal &decal = decals.decals[d];
		if (decal.material < 0 || size_t(decal.material) >= decals.materials.size()) {
			continue;
		}
		for (uint32_t i : decal.instances) {
			if (i < p_plan.instances.size() && p_plan.instances[i].mesh < by_mesh_.size()) {
				by_mesh_[p_plan.instances[i].mesh].emplace_back(d, i);
			}
		}
	}
}

void PlacedDecalDraw::collect(const render::LevelScenePlan &p_plan, const render::PreparedSceneMesh &p_mesh) {
	if (p_mesh.mesh >= by_mesh_.size() || by_mesh_[p_mesh.mesh].empty()) {
		return;
	}
	const std::vector<bool> receives = render::decal_receivers(p_plan, p_mesh.mesh, p_mesh.lod0);
	const std::vector<uint32_t> &slots = p_plan.meshes[p_mesh.mesh].surface_materials;
	std::map<uint32_t, std::vector<bool>> by_receiver;
	for (size_t s = 0; s < p_mesh.lod0.surfaces.size() && s < receives.size(); ++s) {
		if (!receives[s]) {
			continue;
		}
		const uint32_t slot = p_mesh.lod0.surfaces[s].material_index;
		if (slot >= slots.size() || slots[slot] >= p_plan.materials.size()) {
			continue;
		}
		by_receiver[slots[slot]].resize(p_mesh.lod0.surfaces.size(), false);
		by_receiver[slots[slot]][s] = true;
	}
	std::vector<Piece> made;
	size_t back_facing = 0;
	for (const auto &[d, i] : by_mesh_[p_mesh.mesh]) {
		for (const auto &[receiver, mask] : by_receiver) {
			Piece piece;
			piece.decal = d;
			piece.instance = i;
			piece.receiver_material = receiver;
			const render::DecalClipStats clip = render::clip_decal(
					p_plan.placed_decals.decals[d], p_mesh.lod0, p_plan.instances[i].transform, mask, piece.surface);
			back_facing += clip.back_facing;
			if (!piece.surface.indices.empty()) {
				piece.surface.material_index = uint32_t(p_plan.placed_decals.decals[d].material);
				made.push_back(std::move(piece));
			}
		}
	}
	std::lock_guard lock(mutex_);
	stats_.back_facing += back_facing;
	for (Piece &p : made) {
		pending_.push_back(std::move(p));
	}
}

render::PreparedSurface PlacedDecalDraw::merged_surface(const Group &p_group) const {
	render::PreparedSurface out;
	out.material_index = p_group.material;
	for (size_t i = 0; i < p_group.pieces.size(); ++i) {
		const Piece &piece = p_group.pieces[i];
		const auto visible = instance_visible_.find(piece.instance);
		if (visible != instance_visible_.end() && !visible->second) {
			continue;
		}
		append_surface(out, piece.surface, uint8_t(i));
	}
	return out;
}

void PlacedDecalDraw::update_group(const Group &p_group) {
	RenderingServer *rs = RenderingServer::get_singleton();
	rs->mesh_clear(p_group.mesh);
	const render::PreparedSurface surface = merged_surface(p_group);
	if (surface.indices.empty()) {
		rs->instance_set_visible(p_group.inst, false);
		return;
	}
	rs->mesh_add_surface(p_group.mesh, encode_rs_surface(surface, p_group.material_rid));
	rs->instance_set_visible(p_group.inst, true);
}

void PlacedDecalDraw::create(const render::LevelScenePlan &p_plan, const RID &p_scenario,
		const std::vector<uint8_t> &p_instance_visible, const MaterialFactory &p_material) {
	RenderingServer *rs = RenderingServer::get_singleton();
	if (!materials_made_) {
		materials_made_ = true;
		std::lock_guard lock(mutex_);
		stats_.refused_materials = p_plan.placed_decals.refused.size();
	}
	std::vector<Piece> pieces;
	{
		std::lock_guard lock(mutex_);
		pieces.swap(pending_);
	}
	if (pieces.empty()) {
		return;
	}
	std::map<std::pair<uint32_t, uint32_t>, size_t> current;
	std::vector<Group> made;
	for (Piece &p : pieces) {
		const uint32_t material = p.surface.material_index;
		if (material >= p_plan.placed_decals.materials.size()) {
			continue;
		}
		instance_visible_.try_emplace(
				p.instance, p.instance >= p_instance_visible.size() || p_instance_visible[p.instance] != 0);
		const auto key = std::make_pair(material, p.receiver_material);
		auto found = current.find(key);
		if (found == current.end() || made[found->second].pieces.size() >= kMaxGroupPieces) {
			Group group;
			group.material = material;
			group.receiver_material = p.receiver_material;
			made.push_back(std::move(group));
			found = current.insert_or_assign(key, made.size() - 1).first;
		}
		Group &group = made[found->second];
		std::lock_guard lock(mutex_);
		stats_.triangles += p.surface.indices.size() / 3;
		group.pieces.push_back(std::move(p));
	}
	uint32_t light_slots = 0;
	for (Group &group : made) {
		group.light_base = light_slots;
		light_slots += uint32_t(group.pieces.size());
	}
	// SOURCE: notes R17-EN-lm-decals D1 and its checker: a decal pixel keeps the target 3 under it, so the merged
	// draws carry each source instance's probe and light-map rows in a global texel grid indexed per group.
	if (light_slots > 0) {
		const size_t height = std::max<size_t>(1, (size_t(light_slots) + kLightBlocks - 1) / kLightBlocks);
		godot::PackedByteArray bytes;
		bytes.resize(int64_t(kLightWidth * height * 16));
		uint8_t *w = bytes.ptrw();
		std::memset(w, 0, size_t(bytes.size()));
		const auto put = [&](uint32_t p_slot, size_t p_column, const float p_value[4]) {
			const size_t block = p_slot % kLightBlocks;
			const size_t row = p_slot / kLightBlocks;
			std::memcpy(w + (row * kLightWidth + block * kLightColumns + p_column) * 16, p_value, 16);
		};
		std::map<uint32_t, render::ObjectSurfaceLight> lights;
		for (const Group &group : made) {
			for (size_t k = 0; k < group.pieces.size(); ++k) {
				const uint32_t instance = group.pieces[k].instance;
				auto found = lights.find(instance);
				if (found == lights.end()) {
					found = lights.emplace(instance, render::instance_surface_light(p_plan, p_plan.instances[instance])).first;
				}
				const render::ObjectSurfaceLight &light = found->second;
				const uint32_t slot = group.light_base + uint32_t(k);
				float value[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
				if (light.probe) {
					for (size_t c = 0; c < 4; ++c) {
						for (size_t lane = 0; lane < 4; ++lane) {
							value[lane] = light.rows[c][lane];
						}
						put(slot, c, value);
					}
				}
				if (light.light_map) {
					for (size_t lane = 0; lane < 4; ++lane) {
						value[lane] = light.uv_transform[lane];
					}
					put(slot, 4, value);
					value[0] = light.uv_translation[0];
					value[1] = light.uv_translation[1];
					value[2] = 1.0f;
					value[3] = 0.0f;
					put(slot, 5, value);
					for (size_t lane = 0; lane < 4; ++lane) {
						value[lane] = light.uv_clamp[lane];
					}
					put(slot, 6, value);
				}
			}
		}
		const godot::Ref<godot::Image> image =
				godot::Image::create_from_data(int32_t(kLightWidth), int32_t(height), false, godot::Image::FORMAT_RGBAF, bytes);
		if (decal_light_texture_.is_valid()) {
			rs->free_rid(decal_light_texture_);
			decal_light_texture_ = RID();
		}
		if (image.is_valid()) {
			decal_light_texture_ = rs->texture_2d_create(image);
		}
		rs->global_shader_parameter_set(global_name(render::kDecalSurfaceLightGlobal),
				decal_light_texture_.is_valid() ? decal_light_texture_ : RID());
	}
	for (Group &group : made) {
		const RID material = p_material(group.material, group.receiver_material);
		if (!material.is_valid()) {
			continue;
		}
		group.material_rid = material;
		rs->material_set_param(material, global_name(render::kDecalSurfaceLightBase), float(group.light_base));
		group.mesh = rs->mesh_create();
		group.inst = rs->instance_create2(group.mesh, p_scenario);
		rs->instance_geometry_set_cast_shadows_setting(group.inst, RenderingServer::SHADOW_CASTING_SETTING_OFF);
		rids_.push_back(group.inst);
		rids_.push_back(group.mesh);
		const size_t index = groups_.size();
		for (const Piece &piece : group.pieces) {
			std::vector<size_t> &users = groups_by_instance_[piece.instance];
			if (std::find(users.begin(), users.end(), index) == users.end()) {
				users.push_back(index);
			}
		}
		const render::PreparedSurface surface = merged_surface(group);
		if (!surface.indices.empty()) {
			rs->mesh_add_surface(group.mesh, encode_rs_surface(surface, group.material_rid));
		} else {
			rs->instance_set_visible(group.inst, false);
		}
		groups_.push_back(std::move(group));
		std::lock_guard lock(mutex_);
		++stats_.materials;
		++stats_.pieces;
	}
}

void PlacedDecalDraw::set_instance_visible(uint32_t p_instance, bool p_visible) {
	auto state = instance_visible_.find(p_instance);
	if (state != instance_visible_.end()) {
		if (state->second == p_visible) {
			return;
		}
		state->second = p_visible;
	} else {
		instance_visible_[p_instance] = p_visible;
	}
	const auto groups = groups_by_instance_.find(p_instance);
	if (groups == groups_by_instance_.end()) {
		return;
	}
	for (const size_t index : groups->second) {
		if (index < groups_.size()) {
			update_group(groups_[index]);
		}
	}
}

void PlacedDecalDraw::free_all() {
	RenderingServer *rs = RenderingServer::get_singleton();
	for (const RID &r : rids_) {
		rs->free_rid(r);
	}
	rids_.clear();
	if (decal_light_texture_.is_valid()) {
		rs->global_shader_parameter_set(global_name(render::kDecalSurfaceLightGlobal), RID());
		rs->free_rid(decal_light_texture_);
		decal_light_texture_ = RID();
	}
	groups_.clear();
	groups_by_instance_.clear();
	instance_visible_.clear();
	materials_made_ = false;
	std::lock_guard lock(mutex_);
	pending_.clear();
	stats_ = PlacedDecalDrawStats{};
}

bool PlacedDecalDraw::pending() const {
	std::lock_guard lock(mutex_);
	return !pending_.empty();
}

PlacedDecalDrawStats PlacedDecalDraw::stats() const {
	std::lock_guard lock(mutex_);
	return stats_;
}

std::string PlacedDecalDraw::describe() const {
	const PlacedDecalDrawStats s = stats();
	char line[256];
	std::snprintf(line, sizeof(line),
			"placed decals: %zu pieces, %zu triangles, %zu materials (%zu shaders refused), %zu back-facing "
			"triangles skipped",
			s.pieces, s.triangles, s.materials, s.refused_materials, s.back_facing);
	return line;
}

}
