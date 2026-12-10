#pragma once

#include "bf3/render/level_scene.h"

#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace godot {
class CameraAttributesPractical;
class Compositor;
class Cubemap;
class DirectionalLight3D;
class Environment;
class ImageTexture3D;
class Node;
class ShaderMaterial;
class Sky;
class WorldEnvironment;
}

namespace bf3::godot_side {

class Bf3ExposureEffect;
class LevelUpload;

class LookBridge {
public:
	LookBridge();
	~LookBridge();
	LookBridge(const LookBridge &) = delete;
	LookBridge &operator=(const LookBridge &) = delete;

	void build(godot::Node *p_parent, std::shared_ptr<const bf3::render::LevelScenePlan> p_plan);
	bool built() const { return plan_ != nullptr; }
	const std::shared_ptr<const bf3::render::LevelScenePlan> &plan() const { return plan_; }
	const std::optional<bf3::render::LookFrame> &frame() const { return applied_; }

	void update(const LevelUpload &p_upload, const godot::Vector3 &p_camera);
	void cut();
	void set_logic_environment(std::string_view p_name, float p_weight);
	float view_distance(float p_unset) const;

	std::string describe() const;

private:
	void apply(const bf3::render::LookFrame &p_frame, bool p_force);

	std::shared_ptr<const bf3::render::LevelScenePlan> plan_;
	godot::DirectionalLight3D *sun_ = nullptr;
	godot::WorldEnvironment *world_ = nullptr;
	godot::Ref<godot::Environment> environment_;
	godot::Ref<godot::ShaderMaterial> sky_material_;
	godot::Ref<godot::Sky> sky_;
	godot::Ref<godot::CameraAttributesPractical> attributes_;
	godot::Ref<godot::Compositor> compositor_;
	godot::Ref<Bf3ExposureEffect> exposure_effect_;
	std::vector<godot::Ref<godot::ImageTexture3D>> luts_;
	std::array<bool, 3> sky_bound_{};
	std::optional<bf3::render::LookFrame> applied_;
	std::optional<bf3::render::LookFrame> sent_;
	std::optional<std::string> sky_envmap_;
	godot::Ref<godot::Cubemap> unset_envmap_;
	std::vector<bf3::render::LookLogicWeight> logic_;
	bool cut_pending_ = false;
	bool sky_full_ = false;
};

float sun_shadow_distance(const bf3::render::LookFrame &p_f);

}
