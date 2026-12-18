#pragma once

#include "look_screen_pass.h"

#include "bf3/fx/simulator.h"
#include "bf3/render/level_scene.h"
#include "bf3/render/view_cull.h"

#include <godot_cpp/classes/ref.hpp>
#include <godot_cpp/variant/rid.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace godot {
class Camera3D;
class CameraAttributesPractical;
class Compositor;
class Cubemap;
class DirectionalLight3D;
class Environment;
class ImageTexture;
class ImageTexture3D;
class Node;
class ShaderMaterial;
class Sky;
class SubViewport;
class TextureCubemapRD;
class WorldEnvironment;
}

namespace bf3::godot_side {

class Bf3AoEffect;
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

	void update(const LevelUpload &p_upload, const godot::Camera3D *p_camera, float p_camera_shadow_scale = 1.0f);
	const std::vector<bf3::render::SunCascade> &sun_cascades() const { return cascades_; }
	void cut();
	void set_logic_environment(uint32_t p_node, std::string_view p_name, float p_weight);
	void set_area_drive(std::string_view p_name, std::optional<float> p_visibility, bool p_excluded);
	void set_effect_environment(std::string_view p_source, std::string_view p_environment, float p_visibility);
	void sync_effect_environments(const std::vector<bf3::fx::EffectEnvironmentVisibility> &p_active);
	float view_distance(float p_unset) const;
	void hide_screen_pass(bool p_hidden) { screen_pass_.set_hidden(p_hidden); }
	void set_screen_grain_off(bool p_off) { screen_pass_.set_grain_off(p_off); }

	std::string describe() const;

private:
	void apply(const bf3::render::LookFrame &p_frame, bool p_force);
	void apply_shadows(
			const bf3::render::LookFrame &p_frame, const godot::Camera3D *p_camera, float p_camera_shadow_scale);
	void ensure_luts();
	void release_luts();
	godot::RID look_texture(const std::string &p_name) const;
	void apply_sky(const bf3::render::LookSkyPass &p_pass, bool p_first);
	bool configure_capture_material();
	bool settle_sky_envmap();
	void bind_sky_textures(const std::array<std::string, 3> &p_names);
	bool frame_textures_changed() const;
	std::shared_ptr<const bf3::render::LevelScenePlan> plan_;
	godot::DirectionalLight3D *sun_ = nullptr;
	godot::WorldEnvironment *world_ = nullptr;
	godot::Ref<godot::Environment> environment_;
	godot::Ref<godot::ShaderMaterial> sky_material_;
	godot::Ref<godot::Sky> sky_;
	godot::Ref<godot::CameraAttributesPractical> attributes_;
	godot::Ref<godot::Compositor> compositor_;
	godot::Ref<Bf3ExposureEffect> exposure_effect_;
	godot::Ref<Bf3AoEffect> ao_effect_;
	LookScreenPass screen_pass_;
	ScreenEffectPass screen_effect_;
	godot::Node *parent_ = nullptr;
	std::chrono::steady_clock::time_point screen_epoch_ = std::chrono::steady_clock::now();
	std::vector<godot::Ref<godot::ImageTexture3D>> luts_;
	std::vector<std::string> lut_keys_;
	godot::Ref<godot::ImageTexture3D> applied_lut_;
	uint64_t lut_textures_created_ = 0;
	uint64_t lut_textures_freed_ = 0;
	uint64_t lut_texture_evictions_ = 0;
	std::array<bool, 3> sky_bound_{};
	bool custom_envmap_bound_ = false;
	bool custom_envmap_srgb_ = false;
	godot::RID custom_envmap_rid_;
	bool envmap_dirty_ = false;
	std::array<std::string, 3> sky_names_;
	const LevelUpload *upload_ = nullptr;
	godot::RID cloud_texture_;
	std::array<godot::RID, 2> sky_cloud_rids_{};
	godot::RID sky_mask_rid_;
	bf3::render::LookVec3 cloud_light_{};
	bf3::render::LookSkyPass sky_pass_;
	int32_t sky_layers_ = -1;
	bool sky_sun_ = false;
	godot::RID sky_mask_;
	std::chrono::steady_clock::time_point sky_epoch_ = std::chrono::steady_clock::now();
	std::optional<bf3::render::LookFrame> applied_;
	std::optional<bf3::render::LookFrame> sent_;
	std::optional<bf3::render::LookFrame> built_frame_;
	std::array<float, 3> built_position_{};
	bool built_position_valid_ = false;
	bool frame_dirty_ = true;
	godot::Ref<godot::Cubemap> unset_envmap_;
	godot::Ref<godot::Sky> capture_sky_;
	godot::Ref<godot::ShaderMaterial> capture_material_;
	godot::SubViewport *capture_viewport_ = nullptr;
	godot::WorldEnvironment *capture_world_ = nullptr;
	godot::Camera3D *capture_camera_ = nullptr;
	godot::Ref<godot::TextureCubemapRD> captured_envmap_;
	godot::RID captured_envmap_rd_;
	struct RetiredEnvmapRd {
		godot::RID rid;
		int32_t frames_left = 0;
	};
	std::vector<RetiredEnvmapRd> retired_envmap_rd_;
	std::optional<bf3::render::LookFrame> capture_source_;
	int32_t capture_stage_ = 0;
	bool capture_requested_ = false;
	bool custom_envmap_dirty_ = true;
	bool custom_envmap_waiting_ = false;
	bool cloud_scroll_sent_ = false;
	bool cloud_globals_sent_ = false;
	float cloud_sent_on_ = -1.0f;
	float sun_present_sent_ = -1.0f;
	bf3::render::LookVec3 cloud_light_sent_{};
	std::array<float, 2> cloud_shape_sent_{};
	std::array<float, 3> cloud_scroll_sent{};
	std::vector<bf3::render::LookLogicWeight> logic_;
	std::vector<uint32_t> logic_nodes_;
	std::vector<bf3::render::LookAreaDrive> area_drives_;
	std::map<std::pair<std::string, std::string>, float> effect_weights_;
	std::vector<size_t> effect_shown_;
	std::string screen_effect_shown_;
	std::vector<std::string> shader_param_names_;
	std::map<std::string, std::array<float, 4>> shader_param_sent_;
	bool cut_pending_ = false;
	bool sky_full_ = false;
	bf3::render::WorldShadowSettings shadow_settings_;
	std::vector<bf3::render::SunCascade> cascades_;
	std::vector<float> shadow_splits_;
	bf3::render::ViewCamera shadow_view_;
	bf3::core::Vec3 shadow_direction_{};
	bool shadow_view_valid_ = false;
	float shadow_distance_ = 0.0f;
	bool shadows_on_ = false;
	bool shadows_sent_ = false;
};

bf3::render::ViewCamera view_camera(const godot::Camera3D &p_camera);
}
