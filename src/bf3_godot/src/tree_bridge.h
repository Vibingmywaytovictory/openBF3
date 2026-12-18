#pragma once

#include "bf3/render/level_scene.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/tree_skin.h"
#include "bf3/render/tree_wind.h"
#include "tree_breaks.h"
#include "tree_sources.h"

#include <godot_cpp/variant/aabb.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace godot {
class Camera3D;
}

namespace bf3::godot_side {

class LevelUpload;

class TreeBridge {
public:
	TreeBridge() = default;
	~TreeBridge();
	TreeBridge(const TreeBridge &) = delete;
	TreeBridge &operator=(const TreeBridge &) = delete;

	void update(const LevelUpload &p_upload, const std::shared_ptr<const bf3::render::LevelScenePlan> &p_plan,
			const bf3::render::LookFrame *p_look, std::span<const bf3::render::SunCascade> p_cascades,
			const godot::Camera3D *p_camera, double p_delta,
			std::span<const bf3::render::TreeInfluence> p_sources = {});
	void add_one_frame_sources(std::span<const bf3::render::TreeInfluence> p_sources);
	bool take_breaks(const bf3::host::PresentationFrame *p_frame);
	void bend(std::span<const bf3::present::PresentEvent> p_events,
			std::span<const bf3::core::gameplay::WeaponDef> p_defs,
			std::span<const bf3::core::gameplay::WeaponDef> p_vehicle_defs);
	const TreeBreaks &breaks() const { return breaks_; }
	std::span<const TreeEffect> effects() const { return breaks_.effects(); }
	void clear_effects() { breaks_.clear_effects(); }
	void drain_effects(const std::function<bool(const TreeEffect &)> &p_in_range,
			const std::function<void(const TreeEffect &)> &p_spawn) {
		breaks_.drain_effects(p_in_range, p_spawn);
	}
	void clear_pending_effects() { breaks_.clear_pending_effects(); }
	void effect_started(const TreeEffect &p_effect, bool p_ok) { breaks_.started(p_effect, p_ok); }
	void free_all();

	std::string describe() const;

private:
	void set_views(std::span<const bf3::render::SunCascade> p_cascades, const godot::Camera3D *p_camera);
	void set_cull_boxes(const LevelUpload &p_upload);
	bool place_bones(const LevelUpload &p_upload, size_t p_tree);
	void drop_bones(const LevelUpload &p_upload, size_t p_tree);
	void upload_bones();
	void pose(const LevelUpload &p_upload, size_t p_tree);
	float *bone_texels(size_t p_tree) const;

	std::shared_ptr<const bf3::render::LevelScenePlan> plan_;
	std::unique_ptr<bf3::render::TreeForest> forest_;
	std::vector<uint32_t> instance_of_tree_;
	std::vector<int32_t> first_bone_;
	std::vector<std::optional<godot::AABB>> bounds_;
	std::vector<uint8_t> grew_;
	std::vector<uint32_t> unboxed_;
	bf3::render::TreeBoneSlots slots_;
	std::vector<godot::PackedByteArray> layers_;
	std::vector<float *> layer_data_;
	std::vector<uint8_t> dirty_;
	godot::RID texture_;
	uint64_t no_room_ = 0;
	uint64_t layers_sent_ = 0;
	uint64_t slots_given_back_ = 0;
	std::vector<float> layers_per_step_;
	std::vector<std::vector<bf3::core::Vec3>> first_pose_;
	std::vector<float> travel_;
	bf3::render::LevelWind fed_{};
	bool fed_level_ = false;
	uint64_t posed_ = 0;
	uint64_t bounds_set_ = 0;
	std::vector<float> step_us_;
	std::vector<float> upload_us_;
	uint64_t step_frames_ = 0;
	uint64_t sources_fed_ = 0;
	uint64_t records_taken_ = 0;
	std::vector<bf3::render::TreeInfluence> one_frame_;
	std::vector<bf3::render::TreeInfluence> fed_now_;
	uint64_t one_frame_fed_ = 0;
	TreeBreaks breaks_;
};

}
