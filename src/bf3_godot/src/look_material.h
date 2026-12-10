#pragma once

#include "bf3/render/material_lookup.h"

#include <godot_cpp/classes/material.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/texture2d.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <string>

namespace bf3::godot_side {

class LookShaders {
public:
	godot::Ref<godot::Shader> shader(int p_alpha_mode, bool p_double_sided, bool p_viewmodel = false);

private:
	std::map<int, godot::Ref<godot::Shader>> shaders_;
};

struct SlotLook {
	int alpha_mode = 0;
	bool double_sided = false;
	bool viewmodel = false;
	// STAND-IN: Godot's BaseMaterial3D defaults until the 1p projection sets the material's own.
	// Settle: the projection passed when the material is made.
	float fov_override = 75.0f;
	float z_clip_scale = 1.0f;
	float alpha_cut = 0.5f;
	bool no_specular = false;
};

godot::Ref<godot::ShaderMaterial> make_slot_look_material(LookShaders &r_shaders, const render::MaterialSlot &p_slot,
		bool p_has_tangents, const std::function<godot::Ref<godot::Texture2D>(const std::string &)> &p_find_texture,
		const SlotLook &p_look = SlotLook{});

bool carries_light_pass(const godot::Ref<godot::Material> &p_material);

bool takes_object_probe(const godot::Ref<godot::Material> &p_material);

bool draws_forward_program(const godot::Ref<godot::Material> &p_material);

struct SurfaceLighting {
	uint32_t surfaces = 0;
	uint32_t light_pass = 0;
	uint32_t object_probe = 0;
};

float fov_override_of(const godot::Ref<godot::Material> &p_material);

void set_fov_override(const godot::Ref<godot::Material> &p_material, float p_fov);

void set_z_clip_scale(const godot::Ref<godot::Material> &p_material, float p_scale);

bool alpha_scissored(const godot::Ref<godot::Material> &p_material);
}
