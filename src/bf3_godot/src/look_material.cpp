#include "look_material.h"

#include "godot_util.h"
#include "level_upload.h"

#include "bf3/render/light_pass.h"

using namespace godot;

namespace bf3::godot_side {

Ref<Shader> LookShaders::shader(int p_alpha_mode, bool p_double_sided) {
	const int key = p_alpha_mode * 2 + (p_double_sided ? 1 : 0);
	Ref<Shader> &shader = shaders_[key];
	if (shader.is_null()) {
		register_light_pass_globals();
		shader.instantiate();
		shader->set_code(to_godot(look_shader_code(p_alpha_mode, p_double_sided)));
	}
	return shader;
}

Ref<ShaderMaterial> make_slot_look_material(LookShaders &r_shaders, const render::MaterialSlot &p_slot,
		bool p_has_tangents, const std::function<Ref<Texture2D>(const std::string &)> &p_find_texture,
		const SlotLook &p_look) {
	Ref<ShaderMaterial> m;
	m.instantiate();
	m->set_shader(r_shaders.shader(p_look.alpha_mode, p_look.double_sided));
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

}
