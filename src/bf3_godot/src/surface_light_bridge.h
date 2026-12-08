#pragma once

#include "bf3/render/level_scene.h"
#include "bf3/render/surface_light.h"

#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/variant/aabb.hpp>
#include <godot_cpp/variant/rid.hpp>

#include <optional>
#include <string>

namespace bf3::godot_side {

void register_surface_light_globals();

void set_instance_surface_light(const godot::RID &p_instance, const render::LevelScenePlan &p_plan,
		const render::SceneInstancePlan &p_entry, const std::optional<godot::AABB> &p_local_box);

class SurfaceLightBridge {
public:
	SurfaceLightBridge() = default;
	~SurfaceLightBridge();
	SurfaceLightBridge(const SurfaceLightBridge &) = delete;
	SurfaceLightBridge &operator=(const SurfaceLightBridge &) = delete;

	void build(const render::LevelScenePlan &p_plan, const render::LightMapImages *p_images);
	void clear();
	const std::string &describe() const { return line_; }

private:
	godot::Ref<godot::ImageTexture> luma_, chroma_, direction_, tiles_;
	std::string line_;
};

}
