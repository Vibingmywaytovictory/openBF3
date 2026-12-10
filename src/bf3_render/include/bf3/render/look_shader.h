#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace bf3::render {

struct SceneMaterialPlan;

inline constexpr std::string_view kLookLightMapVariant = "light_map_variant";
inline constexpr size_t kLookGenericShaders = 6;

std::string viewmodel_projection_uniforms();
std::string viewmodel_projection();

std::string look_shader_code(int p_alpha_mode, bool p_double_sided, bool p_viewmodel = false,
		bool p_surface_light = false, bool p_object_probe = false);

std::string object_probe_look_code(int p_alpha_mode, bool p_double_sided, bool p_viewmodel);

size_t look_generic_index(const SceneMaterialPlan &p_material, bool p_blend_off);

std::string look_generic_code(size_t p_index);
}
