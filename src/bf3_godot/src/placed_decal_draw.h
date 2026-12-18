#pragma once

#include "bf3/render/level_scene.h"

#include <godot_cpp/variant/rid.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace bf3::godot_side {

struct PlacedDecalDrawStats {
	size_t pieces = 0;
	size_t triangles = 0;
	size_t materials = 0;
	size_t refused_materials = 0;
	size_t back_facing = 0;
};

class PlacedDecalDraw {
public:
	using MaterialFactory = std::function<godot::RID(uint32_t p_decal_material, uint32_t p_receiver_material)>;

	void begin(const bf3::render::LevelScenePlan &p_plan);
	void collect(const bf3::render::LevelScenePlan &p_plan, const bf3::render::PreparedSceneMesh &p_mesh);
	void create(const bf3::render::LevelScenePlan &p_plan, const godot::RID &p_scenario,
			const std::vector<uint8_t> &p_instance_visible, const MaterialFactory &p_material);
	void set_instance_visible(uint32_t p_instance, bool p_visible);
	void free_all();
	bool pending() const;
	PlacedDecalDrawStats stats() const;
	std::string describe() const;

private:
	struct Piece {
		uint32_t decal = 0;
		uint32_t instance = 0;
		uint32_t receiver_material = 0;
		uint8_t sorting_priority = 0;
		bf3::render::PreparedSurface surface;
	};

	struct Group {
		uint32_t material = 0;
		uint32_t receiver_material = 0;
		uint32_t light_base = 0;
		godot::RID material_rid;
		godot::RID mesh;
		godot::RID inst;
		std::vector<Piece> pieces;
	};

	bf3::render::PreparedSurface merged_surface(const Group &p_group) const;
	void update_group(const Group &p_group);

	std::vector<std::vector<std::pair<uint32_t, uint32_t>>> by_mesh_;
	mutable std::mutex mutex_;
	std::vector<Piece> pending_;
	bool materials_made_ = false;
	std::vector<godot::RID> rids_;
	godot::RID decal_light_texture_;
	std::vector<Group> groups_;
	std::map<uint32_t, std::vector<size_t>> groups_by_instance_;
	std::map<uint32_t, bool> instance_visible_;
	PlacedDecalDrawStats stats_;
};

}
