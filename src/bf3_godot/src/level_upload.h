#pragma once

#include "bf3/core/level/level_transform.h"
#include "bf3/host/level_load.h"
#include "bf3/render/level_scene.h"
#include "bf3/render/tree_skin.h"
#include "placed_decal_draw.h"
#include "terrain_detail.h"
#include "terrain_page.h"
#include "terrain_scatter.h"

#include <godot_cpp/variant/aabb.hpp>
#include <godot_cpp/variant/callable.hpp>
#include <godot_cpp/variant/dictionary.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/transform3d.hpp>

#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace bf3::godot_side {

godot::Transform3D instance_transform(const bf3::core::level::LevelTransform &p_t);

godot::Dictionary encode_rs_surface(const bf3::render::PreparedSurface &p_surface, const godot::RID &p_material);

std::string look_shader_code(int p_alpha_mode, bool p_double_sided, bool p_viewmodel = false);

int64_t look_uv(uint8_t p_channel);

std::string level_shader_code(const std::string &p_code);

void register_light_pass_globals();
void register_shader_param_globals(const std::vector<std::string> &p_names);

void set_look_params(const godot::RID &p_material, const bf3::render::MaterialSlot &p_slot, bool p_has_albedo,
		bool p_glass, const std::optional<std::array<float, 3>> &p_flat, bool p_flat_unlit);

struct UploadStats {

	uint64_t tasks = 0;
	double c1_work_seconds = 0.0;
	double c1_max_task_ms = 0.0;
	uint64_t meshes = 0;
	uint64_t terrains = 0;
	uint64_t textures = 0;
	uint64_t surfaces = 0;
	uint64_t vertices = 0;
	uint64_t triangles = 0;
	uint64_t mesh_bytes = 0;
	uint64_t texture_bytes = 0;
	uint64_t empty_meshes = 0;

	double c2_work_seconds = 0.0;
	uint64_t c2_frames = 0;
	double c2_max_frame_ms = 0.0;
	uint64_t materials = 0;
	uint64_t terrain_layer_materials = 0;
	uint64_t texture_bindings = 0;
	uint64_t instances = 0;
	uint64_t double_sided_casters = 0;
	uint64_t non_casters = 0;
	uint64_t lod_meshes = 0;
	uint64_t lod_vertices = 0;
	uint64_t lod_switches = 0;
	uint64_t tree_lod_switches = 0;
	uint64_t screen_dropped = 0;
	uint64_t screen_shadows_only = 0;
	uint64_t shadow_cut = 0;
	uint64_t empty_lod = 0;
	double view_us = 0.0;
	double view_us_max = 0.0;
	uint64_t program_materials = 0;
	uint64_t program_instances = 0;
	uint64_t lit_materials = 0;
	uint64_t target3_materials = 0;
	uint64_t blended_lit_materials = 0;
	uint64_t gloss_materials = 0;
	uint64_t gbuffer_materials = 0;
	uint64_t glow_materials = 0;
	uint64_t level_materials = 0;
	uint64_t terrain_lit = 0;
	uint64_t terrain_materials = 0;

	uint64_t failures = 0;
	uint64_t queued_peak = 0;
	uint64_t edge_buildings = 0;
	uint64_t edge_meshes = 0;
	uint64_t edge_groups = 0;
	uint64_t edge_slots = 0;
	uint64_t edge_light_mapped = 0;
	uint64_t edge_visible_buildings = 0;
	uint64_t edge_visible_groups = 0;
	uint64_t edge_visible_slots = 0;
	uint64_t edge_lod_switches = 0;

	uint64_t first_item_us = 0;
	uint64_t last_c1_us = 0;
	uint64_t last_c2_us = 0;
};

class LevelUpload final : public bf3::render::SceneSink {
public:
	struct Options {
		unsigned max_tasks = 3;
		double task_budget_ms = 4.0;
	};

	LevelUpload();
	~LevelUpload() override;
	LevelUpload(const LevelUpload &) = delete;
	LevelUpload &operator=(const LevelUpload &) = delete;

	void set_lanes(bf3::render::SceneLanes *p_lanes) { lanes_ = p_lanes; }

	void begin(std::shared_ptr<const bf3::render::LevelScenePlan> p_plan, const godot::RID &p_scenario, bf3::host::LoadProgress *p_progress,
			const Options &p_options);
	bool begun() const { return plan_ != nullptr; }

	void lanes_finished();
	bool lanes_done() const { return lanes_done_.load(std::memory_order_acquire); }

	void mesh(bf3::render::PreparedSceneMesh &&p_mesh, uint64_t p_bytes) override;
	void texture(uint32_t p_texture, bf3::render::PreparedTexture &&p_data, uint64_t p_bytes) override;
	void terrain(uint32_t p_terrain, bf3::render::PreparedTerrain &&p_terrain_data, uint64_t p_bytes) override;
	void failure(const std::string &p_item, const std::string &p_error) override;

	double pump(const godot::Callable &p_task, double p_budget_ms);

	void run_task();

	bool finished() const;
	bool terrain_settled() const;

	void wait_tasks();

	void free_all();

	UploadStats stats() const;
	std::vector<std::pair<std::string, std::string>> failures() const;
	size_t mesh_rids() const;
	const std::vector<godot::RID> &instances() const { return instances_; }
	const std::optional<godot::AABB> &world_bounds() const { return world_bounds_; }
	void set_instance_visible(uint32_t p_instance, bool p_visible);
	void view(const bf3::render::ViewCamera &p_camera);
	uint32_t instance_lod(uint32_t p_instance) const {
		return p_instance < instance_lod_.size() ? instance_lod_[p_instance] : 0;
	}
	bool instance_visible(uint32_t p_instance) const {
		return p_instance < instance_visible_.size() && instance_visible_[p_instance] != 0;
	}
	godot::RID mesh_rid(uint32_t p_mesh) const;
	godot::RID plan_instance(uint32_t p_instance) const {
		return p_instance < plan_instances_.size() ? plan_instances_[p_instance] : godot::RID();
	}
	godot::RID material_rid(uint32_t p_material) const;
	const std::vector<bf3::render::TreeBoneBox> &bone_boxes(uint32_t p_mesh) const {
		static const std::vector<bf3::render::TreeBoneBox> kNone;
		return p_mesh < mesh_bone_boxes_.size() ? mesh_bone_boxes_[p_mesh] : kNone;
	}
	godot::RID texture_rid(uint32_t p_texture) const;
	ScatterDrawStats scatter_stats() const;
	const PlacedDecalDraw &placed_decals() const { return placed_decals_; }

private:
	enum class Kind : uint8_t { Mesh, Texture, Terrain };
	struct Item {
		Kind kind = Kind::Mesh;
		uint32_t index = 0;
		uint64_t bytes = 0;
		std::unique_ptr<bf3::render::PreparedSceneMesh> mesh;
		std::unique_ptr<bf3::render::PreparedTexture> texture;
		std::unique_ptr<bf3::render::PreparedTerrain> terrain;
	};
	struct Done {
		Kind kind = Kind::Mesh;
		uint32_t index = 0;
		godot::RID rid;
		std::shared_ptr<const bf3::render::TerrainLook> look;
		std::shared_ptr<const bf3::render::TerrainDetailSource> detail;
		std::vector<godot::RID> images;
		std::vector<uint32_t> surface_materials;
		std::vector<uint32_t> surface_decal_materials;
		std::optional<godot::AABB> bounds;
		std::vector<bf3::render::TreeBoneBox> bone_boxes;
		uint32_t lod0_index = 0;
		std::vector<std::pair<uint32_t, godot::RID>> lods;
	};

	void push(Item &&p_item);
	void create_materials(double p_deadline_us);
	void apply_done(double p_deadline_us);
	void create_instances(double p_deadline_us);
	void build_edges();
	void update_edges(const bf3::render::ViewCamera &p_camera);
	void create_terrain_look(const Done &p_done);
	godot::RID terrain_material_rid(const bf3::render::TerrainMaterial &p_material,
			const std::vector<godot::RID> &p_images, const std::string &p_code);
	void update_scatter();
	void update_detail();
	void update_pages();
	size_t generic_index(const bf3::render::SceneMaterialPlan &p_material) const;
	godot::RID generic_shader(const bf3::render::SceneMaterialPlan &p_material) const;
	godot::RID material_shader(size_t p_material, size_t p_shader);
	void add_world_bounds(const std::optional<godot::AABB> &p_bounds, const godot::Transform3D &p_transform);
	void show_instance(uint32_t p_instance);

	std::shared_ptr<const bf3::render::LevelScenePlan> plan_;
	bf3::render::SceneLanes *lanes_ = nullptr;
	bf3::host::LoadProgress *progress_ = nullptr;
	Options options_;
	godot::RID scenario_;

	mutable std::mutex queue_mutex_;
	std::deque<Item> queue_;
	std::vector<std::pair<std::string, std::string>> failures_;
	std::atomic<bool> lanes_done_{ false };

	mutable std::mutex done_mutex_;
	std::vector<Done> done_;
	std::atomic<uint32_t> in_flight_{ 0 };
	std::vector<int64_t> task_ids_;

	std::atomic<bool> materials_ready_{ false };
	std::vector<godot::RID> shaders_;
	std::vector<godot::RID> materials_;
	std::vector<godot::RID> glow_materials_;
	std::vector<godot::RID> terrain_materials_;
	size_t next_material_ = 0;
	std::vector<godot::RID> textures_;
	std::vector<godot::RID> meshes_;
	std::vector<std::vector<uint32_t>> mesh_surface_slots_;
	std::vector<godot::RID> terrain_meshes_;
	std::vector<std::optional<godot::AABB>> mesh_bounds_;
	std::vector<std::optional<godot::AABB>> terrain_bounds_;
	std::optional<godot::AABB> world_bounds_;
	std::vector<std::vector<uint32_t>> instances_by_mesh_;
	std::vector<std::vector<std::pair<uint32_t, std::string>>> texture_users_;
	std::vector<std::vector<std::pair<uint32_t, std::string>>> glow_texture_users_;
	std::vector<std::vector<std::pair<godot::RID, std::string>>> terrain_texture_users_;
	std::vector<godot::RID> terrain_look_rids_;
	size_t program_shaders_ = 0;
	std::vector<uint8_t> mesh_programs_;
	std::vector<uint8_t> tree_materials_;
	std::vector<uint8_t> tree_meshes_;
	std::map<size_t, godot::RID> tree_shaders_;
	std::vector<std::vector<bf3::render::TreeBoneBox>> mesh_bone_boxes_;
	std::deque<std::pair<uint32_t, size_t>> pending_instances_;
	std::deque<uint32_t> pending_terrains_;
	std::vector<std::pair<uint32_t, std::shared_ptr<const bf3::render::TerrainScatter>>> scatters_;
	std::vector<std::unique_ptr<TerrainScatterDraw>> scatter_draws_;
	bool scatter_checked_ = false;
	std::vector<std::unique_ptr<TerrainDetailDraw>> detail_draws_;
	std::vector<std::unique_ptr<TerrainPageDraw>> page_draws_;
	std::optional<std::pair<uint32_t, float>> page_terrain_;
	bool pages_checked_ = false;
	struct ViewItem {
		godot::RID rid;
		const std::vector<godot::RID> *lods = nullptr;
		uint32_t lod_valid_mask = 0;
		uint32_t lod_count = 0;
		uint32_t instance = 0;
		uint32_t lod = 0;
		uint8_t drawn = 1;
		uint8_t cast = 0;
		bool tree = false;
	};
	std::vector<godot::RID> instances_;
	std::vector<godot::RID> plan_instances_;
	std::vector<uint8_t> instance_visible_;
	std::vector<std::vector<godot::RID>> lod_meshes_;
	std::vector<uint32_t> lod0_of_;
	std::vector<godot::RID> extra_lods_;
	std::vector<bf3::render::MeshLodView> mesh_lod_views_;
	std::vector<ViewItem> view_items_;
	std::vector<bf3::render::InstanceViewData> view_data_;
	std::vector<bf3::render::InstanceView> view_results_;
	std::vector<uint32_t> instance_lod_;
	std::vector<uint8_t> instance_drawn_;
	std::vector<uint8_t> instance_cast_;
	size_t meshes_done_ = 0;
	size_t textures_done_ = 0;
	struct EdgeDrawGroup {
		uint32_t mesh = 0;
		uint32_t active_count = 0;
		uint32_t lod = 0;
		godot::RID multimesh;
		godot::RID node;
		bool visible = false;
	};
	struct EdgeDrawBuilding {
		uint32_t placement = 0;
		uint32_t asset = 0;
		std::vector<EdgeDrawGroup> groups;
	};
	std::vector<EdgeDrawBuilding> edge_buildings_;
	bool edges_built_ = false;
	bool edges_logged_ = false;
	bool edges_view_logged_ = false;
	uint64_t edge_visible_buildings_ = 0;
	uint64_t edge_visible_groups_ = 0;
	uint64_t edge_visible_slots_ = 0;
	uint64_t edge_lod_switches_ = 0;

	PlacedDecalDraw placed_decals_;
	bool placed_decals_on_ = true;
	bool edges_on_ = true;

	mutable std::mutex stats_mutex_;
	UploadStats stats_;
};

}
