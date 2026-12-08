#pragma once

#include "bf3/render/material_lookup.h"

#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/texture2d.hpp>

#include <functional>
#include <map>
#include <string>

namespace bf3::godot_side {

class LookShaders {
public:
	godot::Ref<godot::Shader> shader(int p_alpha_mode, bool p_double_sided);

private:
	std::map<int, godot::Ref<godot::Shader>> shaders_;
};

struct SlotLook {
	int alpha_mode = 0;
	bool double_sided = false;
};

godot::Ref<godot::ShaderMaterial> make_slot_look_material(LookShaders &r_shaders, const render::MaterialSlot &p_slot,
		bool p_has_tangents, const std::function<godot::Ref<godot::Texture2D>(const std::string &)> &p_find_texture,
		const SlotLook &p_look = SlotLook{});

bool carries_light_pass(const godot::Ref<godot::Material> &p_material);

}
