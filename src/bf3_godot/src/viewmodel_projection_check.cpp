#include "viewmodel_projection_check.h"

#include "godot_util.h"

#include "bf3/core/util/format.h"

#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/quad_mesh.hpp>
#include <godot_cpp/classes/scene_tree.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/classes/world_environment.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <array>
#include <cmath>

namespace bf3::godot_side {

using namespace godot;
using bf3::core::fmt;

namespace {

constexpr float kCameraFov = 75.0f;
constexpr float kFovOverride = 55.0f;
constexpr float kZClipScale = 0.25f;
constexpr float kNear = 0.05f;
constexpr float kMarkerAngle = 0.012f;
constexpr uint32_t kFramesPerCase = 4;
constexpr int kOccluderSteps = 24;
constexpr float kCentroidTolerancePx = 1.0f;

MeshInstance3D *quad(Node3D *p_parent, float p_size, const Ref<Material> &p_material) {
	Ref<QuadMesh> q;
	q.instantiate();
	q->set_size(Vector2(p_size, p_size));
	MeshInstance3D *mi = memnew(MeshInstance3D);
	mi->set_mesh(q);
	mi->set_material_override(p_material);
	mi->set_cast_shadows_setting(GeometryInstance3D::SHADOW_CASTING_SETTING_OFF);
	mi->set_visible(false);
	p_parent->add_child(mi);
	return mi;
}

Ref<StandardMaterial3D> flat(const Color &p_color) {
	Ref<StandardMaterial3D> m;
	m.instantiate();
	m->set_shading_mode(BaseMaterial3D::SHADING_MODE_UNSHADED);
	m->set_albedo(p_color);
	m->set_cull_mode(BaseMaterial3D::CULL_DISABLED);
	return m;
}

}

void Bf3ViewmodelProjectionCheck::_bind_methods() {}

void Bf3ViewmodelProjectionCheck::_ready() {
	if (Engine::get_singleton()->is_editor_hint()) {
		return;
	}
	camera_ = memnew(Camera3D);
	camera_->set_keep_aspect_mode(Camera3D::KEEP_HEIGHT);
	camera_->set_fov(kCameraFov);
	camera_->set_near(kNear);
	add_child(camera_);
	camera_->make_current();
	Ref<Environment> env;
	env.instantiate();
	env->set_background(Environment::BG_COLOR);
	env->set_bg_color(Color(0, 0, 0));
	env->set_ambient_source(Environment::AMBIENT_SOURCE_DISABLED);
	env->set_reflection_source(Environment::REFLECTION_SOURCE_DISABLED);
	WorldEnvironment *world = memnew(WorldEnvironment);
	world->set_environment(env);
	add_child(world);

	const Ref<StandardMaterial3D> standard = flat(Color(1, 0, 0));
	standard->set_flag(BaseMaterial3D::FLAG_USE_FOV_OVERRIDE, true);
	standard->set_fov_override(kFovOverride);
	standard->set_flag(BaseMaterial3D::FLAG_USE_Z_CLIP_SCALE, true);
	standard->set_z_clip_scale(kZClipScale);
	Ref<ShaderMaterial> look;
	look.instantiate();
	look->set_shader(shaders_.shader(0, true, true));
	look->set_shader_parameter("albedo_tint", Color(0, 0, 0));
	look->set_shader_parameter("specular_value", 0.0f);
	look->set_shader_parameter("emission_value", Vector3(0, 1, 0));
	look->set_shader_parameter("fov_override", kFovOverride);
	look->set_shader_parameter("z_clip_scale", kZClipScale);
	standard_ = quad(this, kMarkerAngle, standard);
	look_ = quad(this, kMarkerAngle, look);
	occluder_ = quad(this, 10.0f, flat(Color(0, 0, 1)));

	const std::array<Vector3, 4> spots = { Vector3(0.15f, 0.1f, -0.5f), Vector3(-0.1f, -0.08f, -0.3f),
		Vector3(0.04f, -0.05f, -0.12f), Vector3(-0.2f, 0.12f, -0.8f) };
	for (const Vector3 &p : spots) {
		cases_.push_back({ p, 0.0f, false });
		cases_.push_back({ p, 0.0f, true });
	}
	for (const float z : { 0.12f, 0.3f, 0.5f }) {
		for (const bool kind : { false, true }) {
			for (int k = 0; k < kOccluderSteps; ++k) {
				cases_.push_back({ Vector3(0, 0, -z), kNear * (1.04f + 0.02f * float(k)), kind });
			}
		}
	}
	set_process(true);
}

Bf3ViewmodelProjectionCheck::Seen Bf3ViewmodelProjectionCheck::measure() const {
	const Ref<Image> img = get_viewport()->get_texture()->get_image();
	Seen s;
	if (img.is_null()) {
		return s;
	}
	const bool look = cases_[at_].look;
	const int32_t w = img->get_width(), h = img->get_height();
	double sx = 0.0, sy = 0.0;
	for (int32_t y = 0; y < h; ++y) {
		for (int32_t x = 0; x < w; ++x) {
			const Color c = img->get_pixel(x, y);
			const bool hit = look ? (c.g > 0.5f && c.r < 0.3f && c.b < 0.3f) : (c.r > 0.5f && c.g < 0.3f && c.b < 0.3f);
			if (hit) {
				++s.pixels;
				sx += x;
				sy += y;
			}
		}
	}
	if (s.pixels > 0) {
		s.x = float(sx / s.pixels) - float(w) * 0.5f;
		s.y = float(sy / s.pixels) - float(h) * 0.5f;
	}
	return s;
}

void Bf3ViewmodelProjectionCheck::_process(double p_delta) {
	(void)p_delta;
	if (done_) {
		return;
	}
	if (at_ >= cases_.size()) {
		finish();
		return;
	}
	const Case &c = cases_[at_];
	if (frame_ == 0) {
		MeshInstance3D *marker = c.look ? look_ : standard_;
		(c.look ? standard_ : look_)->set_visible(false);
		marker->set_position(c.at);
		const float depth = -c.at.z;
		marker->set_scale(Vector3(depth, depth, 1.0f));
		marker->set_visible(true);
		occluder_->set_visible(c.occluder > 0.0f);
		occluder_->set_position(Vector3(0, 0, -c.occluder));
	}
	if (++frame_ < kFramesPerCase) {
		return;
	}
	seen_.push_back(measure());
	frame_ = 0;
	++at_;
}

void Bf3ViewmodelProjectionCheck::finish() {
	done_ = true;
	set_process(false);
	bool xy_ok = true;
	std::string xy;
	size_t i = 0;
	for (; i < cases_.size() && cases_[i].occluder == 0.0f; i += 2) {
		const Seen &a = seen_[i], &b = seen_[i + 1];
		const bool ok = a.pixels > 0 && b.pixels > 0 && std::fabs(a.x - b.x) <= kCentroidTolerancePx &&
				std::fabs(a.y - b.y) <= kCentroidTolerancePx;
		xy_ok = xy_ok && ok;
		xy += fmt(" (%.2f %.2f %.2f): StandardMaterial3D (%.1f, %.1f) look (%.1f, %.1f);", double(cases_[i].at.x),
				double(cases_[i].at.y), double(cases_[i].at.z), double(a.x), double(a.y), double(b.x), double(b.y));
	}
	bool depth_ok = true;
	std::string depth;
	for (; i + 2 * kOccluderSteps <= cases_.size(); i += 2 * kOccluderSteps) {
		int first[2] = { -1, -1 };
		for (int kind = 0; kind < 2; ++kind) {
			for (int k = 0; k < kOccluderSteps && first[kind] < 0; ++k) {
				first[kind] = seen_[i + size_t(kind * kOccluderSteps + k)].pixels > 0 ? k : -1;
			}
		}
		const bool ok = first[0] > 0 && first[0] == first[1];
		depth_ok = depth_ok && ok;
		const auto occluder = [&](int p_k) { return p_k < 0 ? -1.0 : double(cases_[i + size_t(p_k)].occluder); };
		depth +=
				fmt(" marker %.2f m: drawn in front of an occluder from %.4f m (StandardMaterial3D) and %.4f m (look);",
						double(-cases_[i].at.z), occluder(first[0]), occluder(first[1]));
	}
	UtilityFunctions::print(to_godot(fmt("  %-4s projection.xy %s", xy_ok ? "PASS" : "FAIL", xy.c_str())));
	UtilityFunctions::print(to_godot(fmt("  %-4s projection.depth %s", depth_ok ? "PASS" : "FAIL", depth.c_str())));
	const bool ok = xy_ok && depth_ok && seen_.size() == cases_.size();
	UtilityFunctions::print(to_godot(fmt("VIEWMODEL PROJECTION CHECK: %s", ok ? "PASS" : "FAIL")));
	get_tree()->quit(ok ? 0 : 1);
}

}
