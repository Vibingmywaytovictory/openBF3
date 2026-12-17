#include "placed_decal_draw.h"

#include "level_upload.h"
#include "surface_light_bridge.h"

#include "bf3/render/placed_decals.h"

#include <godot_cpp/classes/rendering_server.hpp>

#include <cstdio>

namespace bf3::godot_side {

using godot::RenderingServer;
using godot::RID;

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
	for (Piece &p : pieces) {
		const uint32_t material = p.surface.material_index;
		if (material >= p_plan.placed_decals.materials.size()) {
			continue;
		}
		const auto key = std::make_pair(material, p.receiver_material);
		auto known = materials_.find(key);
		if (known == materials_.end()) {
			known = materials_.emplace(key, p_material(material, p.receiver_material)).first;
			if (known->second.is_valid()) {
				std::lock_guard lock(mutex_);
				++stats_.materials;
			}
		}
		if (!known->second.is_valid()) {
			continue;
		}
		const RID mesh = rs->mesh_create();
		rs->mesh_add_surface(mesh, encode_rs_surface(p.surface, known->second));
		const RID inst = rs->instance_create2(mesh, p_scenario);
		set_instance_surface_light(inst, p_plan, p_plan.instances[p.instance]);
		rs->instance_geometry_set_cast_shadows_setting(inst, RenderingServer::SHADOW_CASTING_SETTING_OFF);
		if (p.instance < p_instance_visible.size() && p_instance_visible[p.instance] == 0) {
			rs->instance_set_visible(inst, false);
		}
		rids_.push_back(inst);
		rids_.push_back(mesh);
		by_instance_.emplace(p.instance, inst);
		std::lock_guard lock(mutex_);
		++stats_.pieces;
		stats_.triangles += p.surface.indices.size() / 3;
	}
}

void PlacedDecalDraw::set_instance_visible(uint32_t p_instance, bool p_visible) {
	RenderingServer *rs = RenderingServer::get_singleton();
	const auto [first, last] = by_instance_.equal_range(p_instance);
	for (auto it = first; it != last; ++it) {
		rs->instance_set_visible(it->second, p_visible);
	}
}

void PlacedDecalDraw::free_all() {
	RenderingServer *rs = RenderingServer::get_singleton();
	for (const RID &r : rids_) {
		rs->free_rid(r);
	}
	rids_.clear();
	by_instance_.clear();
	materials_.clear();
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
