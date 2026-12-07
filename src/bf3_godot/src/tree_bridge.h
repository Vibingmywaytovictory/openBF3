#pragma once

#include "bf3/render/level_scene.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/tree_wind.h"
#include "tree_sources.h"

#include <godot_cpp/variant/aabb.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bf3::godot_side {

class LevelUpload;

class TreeBridge {
public:
	TreeBridge() = default;
	~TreeBridge();
	TreeBridge(const TreeBridge &) = delete;
	TreeBridge &operator=(const TreeBridge &) = delete;

	void update(const LevelUpload &p_upload, const std::shared_ptr<const bf3::render::LevelScenePlan> &p_plan,
			const bf3::render::LookFrame *p_look, const godot::Vector3 &p_camera, double p_delta,
			std::span<const bf3::render::TreeInfluence> p_sources = {});
	void add_one_frame_sources(std::span<const bf3::render::TreeInfluence> p_sources);
	void free_all();

	std::string describe() const;

private:
	uint32_t place_bones(size_t p_bones);
	void upload_bones();
	void pose(const LevelUpload &p_upload, size_t p_tree);

	std::shared_ptr<const bf3::render::LevelScenePlan> plan_;
	std::unique_ptr<bf3::render::TreeForest> forest_;
	std::vector<uint32_t> instance_of_tree_;
	std::vector<int32_t> first_bone_;
	std::vector<std::optional<godot::AABB>> bounds_;
	std::vector<uint8_t> grew_;
	godot::PackedByteArray texels_;
	float *texel_data_ = nullptr;
	uint32_t bones_placed_ = 0;
	uint32_t rows_ = 0;
	uint32_t texture_rows_ = 0;
	godot::RID texture_;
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
};

}
