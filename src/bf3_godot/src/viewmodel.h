#pragma once

#include "look_material.h"

#include "bf3/anim/viewmodel_anim.h"
#include "bf3/render/viewmodel_set.h"
#include "bf3/render/view_cull.h"

#include <godot_cpp/classes/node3d.hpp>
#include <godot_cpp/classes/skin.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/variant/transform3d.hpp>
#include <godot_cpp/variant/vector2.hpp>
#include <godot_cpp/variant/vector3.hpp>

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace godot {
class Camera3D;
class MeshInstance3D;
class Skeleton3D;
class SpotLight3D;
}

namespace bf3::host {
struct PresentedWeapon;
}

namespace bf3::present {
struct PresentEvent;
}

namespace bf3::godot_side {

struct ViewmodelFrame {
	double time_s = 0;
	float dt = 0;
	uint8_t phase = 0;
	double phase_start_s = 0, phase_end_s = 0;
	int32_t magazine = 0;
	bool zoomed = false;
	bool sprinting = false;
	bool grounded = true;
	float speed = 0;
	float recoil_pitch_deg = 0, recoil_yaw_deg = 0;
	float shake_pitch_rad = 0, shake_yaw_rad = 0, shake_roll_rad = 0;
	godot::Vector3 eye;
	double yaw = 0, pitch = 0;
	float view_yaw_rate = 0, view_pitch_rate = 0;
	bool supported = false;
	bool switch_back = false;
	uint8_t vault = bf3::anim::kNoVaultAnim;
	float vault_seconds = 0;
};

struct SightSurfaces {
	size_t reticles = 0;
	size_t reticles_textured = 0;
	size_t reticle_programs = 0;
	size_t lenses = 0;
	size_t lens_programs = 0;
};

struct ViewmodelLightNodes {
	uint32_t lights = 0, lights_shown = 0, lights_shadowed = 0;
	uint32_t toggled = 0, toggled_shown = 0;
};

struct SightMark {
	std::string mesh;
	godot::Vector2 centre;
	float inner_px = 0, outer_px = 0;
	std::array<float, 4> tint{};
	bf3::render::ViewmodelBlend blend = bf3::render::ViewmodelBlend::Mix;
	bool vertex_colour = false;
	float colour_inner = 1.0f, colour_outer = 1.0f;
};

ViewmodelFrame viewmodel_frame_from(const bf3::host::PresentedWeapon &p_weapon, const godot::Vector3 &p_eye, double p_yaw, double p_pitch, float p_dt,
		bool p_sprinting, float p_speed, float p_view_yaw_rate, float p_view_pitch_rate);

void viewmodel_cues_from(std::span<const bf3::present::PresentEvent> p_events, int32_t p_magazine, std::vector<bf3::anim::VmCue> &r_cues);

class Bf3Viewmodel : public godot::Node3D {
	GDCLASS(Bf3Viewmodel, godot::Node3D)

public:
	Bf3Viewmodel();
	~Bf3Viewmodel() override;

	bool build(const bf3::render::ViewmodelSet &p_set, const bf3::anim::ViewmodelTuning &p_tuning);
	int add_items(const bf3::render::ViewmodelSet &p_set);
	bool built() const { return set_ != nullptr; }
	size_t item_count() const;

	void select_item(int p_index);
	void refresh_vault();
	int item() const { return item_; }

	void set_tuning(const bf3::anim::ViewmodelTuning &p_tuning);
	const bf3::anim::ViewmodelTuning &tuning() const { return tuning_; }
	const bf3::render::ViewmodelItem *current_item() const;
	std::vector<std::string> visible_attachments() const;
	ViewmodelLightNodes light_nodes() const;
	std::optional<godot::Vector2> sight_offset_px(const godot::Camera3D *p_camera) const;
	SightSurfaces sight_surfaces() const;
	std::vector<SightMark> sight_marks(const godot::Camera3D *p_camera) const;

	void present(const ViewmodelFrame &p_frame, std::span<const bf3::anim::VmCue> p_cues, godot::Camera3D *p_camera);

	const bf3::anim::AdsFrame &ads() const { return ads_frame_; }
	bool scope_only() const { return scope_only_; }
	bool optic_hides_weapon() const;
	bool weapon_drawn() const;
	const bf3::anim::AdsParams &ads_params() const { return ads_params_; }
	bool ads_allowed() const { return ads_allowed_; }
	const bf3::anim::ViewmodelOutput &output() const { return output_; }
	const bf3::anim::LocalPose &pose() const { return pose_; }
	const std::vector<bf3::anim::Xform> &model() const { return model_; }
	float look_scale() const { return ads_frame_.look_scale; }
	void set_hip_fov(float p_hip_fov_deg) { hip_fov_deg_ = p_hip_fov_deg; }
	void set_weapon_light(bool p_on) { weapon_light_ = p_on; }
	bool weapon_light() const { return weapon_light_; }
	void set_shadow_settings(const bf3::render::WorldShadowSettings &p_settings) { shadow_settings_ = p_settings; }
	float world_fov() const { return ads_frame_.world_fov; }

	float applied_weapon_fov() const;
	float applied_arms_fov() const;
	godot::Skeleton3D *skeleton() const { return skeleton_; }
	int32_t camera_joint() const { return camera_joint_; }
	godot::RID current_weapon_instance() const;
	const bf3::anim::ViewmodelAnimator *animator() const { return animator_.get(); }
	double last_present_us() const { return last_present_us_; }

	size_t alpha_scissor_materials(int p_item) const;

	SurfaceLighting surface_lighting() const;

protected:
	static void _bind_methods();

private:
	struct ItemNodes {
		const bf3::render::ViewmodelItem *item = nullptr;
		const bf3::render::ViewmodelSet *set = nullptr;
		godot::MeshInstance3D *weapon = nullptr;
		godot::Ref<godot::Skin> skin;
		std::vector<godot::Ref<godot::Material>> materials;
		std::array<bf3::anim::VmClipRef, bf3::anim::kVmClips> refs{};
		struct Attachment {
			godot::MeshInstance3D *mesh = nullptr;
			int32_t bone = -1;
			godot::Transform3D xform;
			bool hip = true, zoom = true;
			bool skinned = false;
			bool scope = false;
			bool light_toggle = false;
			std::string name;
		};
		std::vector<Attachment> attachments;
		struct Light {
			godot::SpotLight3D *node = nullptr;
			int32_t bone = -1;
			godot::Transform3D xform;
			const bf3::core::level::SpotLight *light = nullptr;
		};
		std::vector<Light> lights;
	};

	void set_viewmodel_fov(float p_fov);
	void add_item_nodes(const bf3::render::ViewmodelSet &p_set);

	const bf3::render::ViewmodelSet *set_ = nullptr;
	bf3::anim::ViewmodelTuning tuning_;
	godot::Skeleton3D *skeleton_ = nullptr;
	godot::MeshInstance3D *arms_ = nullptr;
	std::vector<godot::Ref<godot::Material>> arms_materials_;
	LookShaders look_shaders_;
	std::vector<ItemNodes> items_;
	int item_ = -1;
	int32_t camera_joint_ = -1;
	std::unique_ptr<bf3::anim::ViewmodelAnimator> animator_;
	bf3::anim::AdsCamera ads_;
	bf3::anim::AdsParams ads_params_;
	bf3::anim::AdsFrame ads_frame_;
	bool zoom_mesh_ = false;
	bool scope_only_ = false;
	bool ads_allowed_ = true;
	bf3::anim::ViewmodelOutput output_;
	bf3::anim::LocalPose pose_;
	std::vector<bf3::anim::Xform> model_;
	float viewmodel_fov_ = -1;
	float hip_fov_deg_ = 0.0f;
	// INFERRED: the own weapon light is on at the spawn. Settle: retail footage of a fresh spawn with a flashlight.
	bool weapon_light_ = true;
	bf3::render::WorldShadowSettings shadow_settings_;
	double last_present_us_ = 0;
};

}
