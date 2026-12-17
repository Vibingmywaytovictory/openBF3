#include "look_material.h"

#include "godot_util.h"
#include "level_upload.h"

#include "bf3/render/light_pass.h"
#include "bf3/render/look_materials.h"
#include "bf3/render/surface_light.h"

#include <godot_cpp/classes/base_material3d.hpp>

using namespace godot;

namespace bf3::godot_side {

Ref<Shader> LookShaders::shader(int p_alpha_mode, bool p_double_sided, bool p_viewmodel) {
	const int key = (p_alpha_mode * 2 + (p_double_sided ? 1 : 0)) * 2 + (p_viewmodel ? 1 : 0);
	Ref<Shader> &shader = shaders_[key];
	if (shader.is_null()) {
		register_light_pass_globals();
		shader.instantiate();
		shader->set_code(to_godot(level_shader_code(look_shader_code(p_alpha_mode, p_double_sided, p_viewmodel))));
	}
	return shader;
}

Ref<ShaderMaterial> make_slot_look_material(LookShaders &r_shaders, const render::MaterialSlot &p_slot,
		bool p_has_tangents, const std::function<Ref<Texture2D>(const std::string &)> &p_find_texture,
		const SlotLook &p_look) {
	Ref<ShaderMaterial> m;
	m.instantiate();
	m->set_shader(r_shaders.shader(p_look.alpha_mode, p_look.double_sided, p_look.viewmodel));
	const Ref<Texture2D> albedo = p_find_texture(p_slot.texture("Diffuse"));
	m->set_shader_parameter("has_albedo", albedo.is_valid());
	if (albedo.is_valid()) {
		m->set_shader_parameter("albedo_tex", albedo);
	}
	const Ref<Texture2D> normal = p_has_tangents ? p_find_texture(p_slot.texture("Normal")) : Ref<Texture2D>();
	m->set_shader_parameter("has_normal", normal.is_valid());
	if (normal.is_valid()) {
		m->set_shader_parameter("normal_tex", normal);
	}
	set_look_params(m->get_rid(), p_slot, albedo.is_valid(), false, std::nullopt, false);
	m->set_shader_parameter("alpha_cut", p_look.alpha_cut);
	m->set_shader_parameter(
			to_godot(std::string(render::kSubsurfaceUniform)), render::shader_writes_subsurface(p_slot.shader));
	if (p_look.no_specular) {
		m->set_shader_parameter("specular_value", 0.0f);
	}
	if (p_look.viewmodel) {
		m->set_shader_parameter("fov_override", p_look.fov_override);
		m->set_shader_parameter("z_clip_scale", p_look.z_clip_scale);
	}
	return m;
}

bool carries_light_pass(const Ref<Material> &p_material) {
	const Ref<ShaderMaterial> m = p_material;
	if (m.is_null() || m->get_shader().is_null()) {
		return false;
	}
	const std::string code = to_std(m->get_shader()->get_code());
	return render::uses_light_pass(code) && code.find(render::light_pass_hemisphere()) != std::string::npos;
}

bool takes_object_probe(const Ref<Material> &p_material) {
	const Ref<ShaderMaterial> m = p_material;
	if (m.is_null() || m->get_shader().is_null()) {
		return false;
	}
	const std::string code = to_std(m->get_shader()->get_code());
	return render::replaces_sky_ambient(code) &&
			code.find("instance uniform vec4 " + std::string(render::kObjectProbeInstance[0])) != std::string::npos;
}

// WHY: of the shaders made here, only the translator's transparent-list programs draw with fog disabled.
bool draws_forward_program(const Ref<Material> &p_material) {
	const Ref<ShaderMaterial> m = p_material;
	return m.is_valid() && m->get_shader().is_valid() &&
			to_std(m->get_shader()->get_code()).find(", fog_disabled") != std::string::npos;
}

float fov_override_of(const Ref<Material> &p_material) {
	if (const Ref<BaseMaterial3D> base = p_material; base.is_valid()) {
		return base->get_flag(BaseMaterial3D::FLAG_USE_FOV_OVERRIDE) ? float(base->get_fov_override()) : 0.0f;
	}
	const Ref<ShaderMaterial> m = p_material;
	if (m.is_null()) {
		return 0.0f;
	}
	const Variant fov = m->get_shader_parameter("fov_override");
	return fov.get_type() == Variant::FLOAT ? float(double(fov)) : 0.0f;
}

void set_fov_override(const Ref<Material> &p_material, float p_fov) {
	if (const Ref<BaseMaterial3D> base = p_material; base.is_valid()) {
		base->set_fov_override(p_fov);
	} else if (const Ref<ShaderMaterial> m = p_material; m.is_valid()) {
		m->set_shader_parameter("fov_override", p_fov);
	}
}

void set_z_clip_scale(const Ref<Material> &p_material, float p_scale) {
	if (const Ref<BaseMaterial3D> base = p_material; base.is_valid()) {
		base->set_z_clip_scale(p_scale);
	} else if (const Ref<ShaderMaterial> m = p_material; m.is_valid()) {
		m->set_shader_parameter("z_clip_scale", p_scale);
	}
}

bool alpha_scissored(const Ref<Material> &p_material) {
	if (const Ref<BaseMaterial3D> base = p_material; base.is_valid()) {
		return base->get_transparency() == BaseMaterial3D::TRANSPARENCY_ALPHA_SCISSOR;
	}
	const Ref<ShaderMaterial> m = p_material;
	return m.is_valid() && m->get_shader().is_valid() &&
			to_std(m->get_shader()->get_code()).find("ALPHA_SCISSOR_THRESHOLD") != std::string::npos;
}
}
