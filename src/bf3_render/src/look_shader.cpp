#include "bf3/render/look_shader.h"

#include "bf3/render/light_pass.h"

#include <string>

namespace bf3::render {

namespace {

std::string viewmodel_projection_uniforms() {
	return "uniform float fov_override = 75.0;\nuniform float z_clip_scale = 1.0;\n";
}

// INFERRED: the 1p pass draws as Godot's fov_override and z_clip_scale do: vertical field of view replaced, aspect
// kept, reversed clip depth pulled toward the near plane by the scale. Settle: Godot's BaseMaterial3D code compared.
std::string viewmodel_projection() {
	return "\tfloat bf3_focal = 1.0 / tan(radians(fov_override) * 0.5);\n"
		   "\tmat4 bf3_projection = PROJECTION_MATRIX;\n"
		   "\tbf3_projection[0][0] = bf3_focal * PROJECTION_MATRIX[0][0] / abs(PROJECTION_MATRIX[1][1]);\n"
		   "\tbf3_projection[1][1] = bf3_focal * sign(PROJECTION_MATRIX[1][1]);\n"
		   "\tPOSITION = bf3_projection * (MODELVIEW_MATRIX * vec4(VERTEX, 1.0));\n"
		   "\tPOSITION.z = mix(POSITION.w, POSITION.z, z_clip_scale);\n";
}

}

// INFERRED: UV set 3 is a world projection on the normal's dominant axis. Settle: a note or the shader database on
// projected texture coordinates.
// STAND-IN: the defaults where a material gives none: grey 0.55, roughness 0.6, alpha cut 0.5.
// Settle: the material data.
std::string look_shader_code(int p_alpha_mode, bool p_double_sided, bool p_viewmodel) {
	std::string code = "shader_type spatial;\n";
	code += std::string("render_mode blend_mix, ") + (p_alpha_mode == 2 ? "depth_draw_never" : "depth_draw_opaque") +
			", diffuse_burley, specular_schlick_ggx, " + (p_double_sided ? "cull_disabled" : "cull_back") + ";\n";
	if (p_viewmodel) {
		code += viewmodel_projection_uniforms();
	}
	code += R"(uniform sampler2D albedo_tex : source_color, filter_linear_mipmap_anisotropic, repeat_enable;
uniform sampler2D normal_tex : hint_normal, filter_linear_mipmap_anisotropic, repeat_enable;
uniform bool has_albedo = false;
uniform bool has_normal = false;
uniform int albedo_uv = 0;
uniform float albedo_scale = 1.0;
uniform int normal_uv = 0;
uniform float normal_scale = 1.0;
uniform vec3 albedo_tint : source_color = vec3(0.55);
uniform float roughness_value = 0.6;
uniform float specular_value = )" +
			std::to_string(kLookSpecular) + R"(;
uniform vec3 emission_value = vec3(0.0);
uniform float glass_opacity = 0.0;
uniform float alpha_cut = 0.5;
)" + light_pass_head() +
			R"(varying vec3 world_pos;
varying vec3 world_nrm;
void vertex() {
	world_pos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	world_nrm = mat3(MODEL_MATRIX) * NORMAL;
)" + (p_viewmodel ? viewmodel_projection() : std::string()) +
			R"(}
vec2 look_uv(int p_set, float p_scale, vec2 p_uv0, vec2 p_uv1) {
	if (p_set == 1) {
		return p_uv1 * p_scale;
	}
	if (p_set == 3) {
		vec3 n = abs(world_nrm);
		vec2 p = (n.y >= n.x && n.y >= n.z) ? world_pos.xz : (n.x >= n.z ? vec2(world_pos.z, -world_pos.y) : vec2(world_pos.x, -world_pos.y));
		return p * p_scale;
	}
	return p_uv0 * p_scale;
}
void fragment() {
	vec4 c = has_albedo ? texture(albedo_tex, look_uv(albedo_uv, albedo_scale, UV, UV2)) : vec4(1.0);
	ALBEDO = c.rgb * albedo_tint;
)" + light_pass_gloss("1.0 - roughness_value", "specular_value") +
			R"(	EMISSION = emission_value;
	if (has_normal) {
		NORMAL_MAP = vec3(texture(normal_tex, look_uv(normal_uv, normal_scale, UV, UV2)).rg, 1.0);
	}
)";
	if (p_alpha_mode == 1) {
		code += "\tALPHA = c.a;\n\tALPHA_SCISSOR_THRESHOLD = alpha_cut;\n";
	} else if (p_alpha_mode == 2) {
		code += "\tALPHA = glass_opacity > 0.0 ? glass_opacity : c.a;\n";
	}
	code += light_pass_hemisphere() + "}\n" + light_pass_code();
	return code;
}

}
