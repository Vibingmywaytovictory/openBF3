#include "bf3/render/look_shader.h"

#include "bf3/render/level_scene.h"
#include "bf3/render/light_pass.h"
#include "bf3/render/sky_visibility.h"
#include "bf3/render/surface_light.h"

#include <string>

namespace bf3::render {

// STAND-IN: Godot's BaseMaterial3D defaults until the 1p projection sets the material's own.
// Settle: the projection passed when the material is made.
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

// INFERRED: UV set 3 is a world projection on the normal's dominant axis. Settle: a note or the shader database on
// projected texture coordinates.
// STAND-IN: the defaults where a material gives none: grey 0.55, roughness 0.6, alpha cut 0.5.
// Settle: the material data.
// SOURCE: notes R15-EN-surfaces S3, S5, S7 and checker C2: a level mesh's G-buffer draw writes target 3 from its
// light map or its object's probe, at the per-pixel normal after normal mapping.
// WHY: Godot maps NORMAL_MAP after fragment(), so the term forms the same mapped normal itself.
std::string look_shader_code(
		int p_alpha_mode, bool p_double_sided, bool p_viewmodel, bool p_surface_light, bool p_object_probe) {
	const bool target3 = p_surface_light || p_object_probe;
	std::string code = "shader_type spatial;\n";
	code += std::string("render_mode blend_mix, ") + (p_alpha_mode == 2 ? "depth_draw_never" : "depth_draw_opaque") +
			", diffuse_burley, specular_schlick_ggx, " + std::string(kLightPassRenderMode) + ", " +
			(p_double_sided ? "cull_disabled" : "cull_back") + ";\n";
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
uniform vec2 uv_offset = vec2(0.0);
)" + light_pass_head() +
			(p_surface_light
							? surface_light_head() + "uniform bool " + std::string(kLookLightMapVariant) + " = false;\n"
							: (p_object_probe ? surface_light_head() : std::string())) +
			R"(varying vec3 world_pos;
varying vec3 world_nrm;
void vertex() {
	world_pos = (MODEL_MATRIX * vec4(VERTEX, 1.0)).xyz;
	world_nrm = mat3(MODEL_MATRIX) * NORMAL;
)" + (p_surface_light ? surface_light_vertex() : std::string()) +
			(p_viewmodel ? viewmodel_projection() : std::string()) +
			R"(}
vec2 look_uv(int p_set, float p_scale, vec2 p_uv0, vec2 p_uv1) {
	if (p_set == 1) {
		return p_uv1 * p_scale + uv_offset;
	}
	if (p_set == 3) {
		vec3 n = abs(world_nrm);
		vec2 p = (n.y >= n.x && n.y >= n.z) ? world_pos.xz : (n.x >= n.z ? vec2(world_pos.z, -world_pos.y) : vec2(world_pos.x, -world_pos.y));
		return p * p_scale;
	}
	return p_uv0 * p_scale + uv_offset;
}
void fragment() {
)" + light_pass_cloud() + R"(	vec4 c = has_albedo ? texture(albedo_tex, look_uv(albedo_uv, albedo_scale, UV, UV2)) : vec4(1.0);
	ALBEDO = c.rgb * albedo_tint;
)" + light_pass_gloss("1.0 - roughness_value", "specular_value") +
			"\tEMISSION = emission_value;\n";
	const std::string sampled = "texture(normal_tex, look_uv(normal_uv, normal_scale, UV, UV2)).rg";
	if (!target3) {
		code += "\tif (has_normal) {\n\t\tNORMAL_MAP = vec3(" + sampled + ", 1.0);\n\t}\n";
	} else {
		const std::string n(kSurfaceLightNormal);
		code += "\tvec3 " + n + " = NORMAL;\n\tif (has_normal) {\n\t\tvec2 bf3_nm = " + sampled +
				";\n\t\tNORMAL_MAP = vec3(bf3_nm, 1.0);\n\t\tvec2 bf3_nm_xy = bf3_nm * 2.0 - 1.0;\n\t\t" + n +
				" = normalize(TANGENT * bf3_nm_xy.x + BINORMAL * bf3_nm_xy.y +\n\t\t\t\tNORMAL * sqrt(max(0.0, 1.0 - "
				"dot(bf3_nm_xy, bf3_nm_xy))));\n\t}\n";
	}
	if (p_alpha_mode == 1) {
		code += "\tALPHA = c.a;\n\tALPHA_SCISSOR_THRESHOLD = alpha_cut;\n";
	} else if (p_alpha_mode == 2) {
		code += "\tALPHA = glass_opacity > 0.0 ? glass_opacity : c.a;\n";
	}
	if (target3) {
		code += surface_light_fragment(kSurfaceLightNormal, p_surface_light, kLookLightMapVariant, p_object_probe);
	}
	code += light_pass_hemisphere() + (target3 ? light_pass_envmap_no_sun() : std::string()) + "}\n" +
			light_pass_code(target3);
	return code;
}

// SOURCE: notes R17-EN-dynprobe-shading short answer and S4: soldier, weapon, vehicle, gadget and mesh-particle draws
// carry only their object's probe, E = max(0, row . (n, 1)) through target 3, with no light-map variant.
// WHY: a blended draw goes to the forward pass, which writes no target 3.
std::string object_probe_look_code(int p_alpha_mode, bool p_double_sided, bool p_viewmodel) {
	return look_shader_code(p_alpha_mode, p_double_sided, p_viewmodel, false, p_alpha_mode != 2);
}

size_t look_generic_index(const SceneMaterialPlan &p_material, bool p_blend_off) {
	const int mode = p_material.blend && !p_blend_off ? 2 : (p_material.alpha_test ? 1 : 0);
	return size_t(2 * mode + (p_material.double_sided ? 1 : 0));
}

// SOURCE: notes R15-EN-surfaces S10 and checker C11: with Enlighten on, target 3 is the light pass's whole ambient.
// WHY: a blended level material draws in the forward pass, which writes no target 3.
std::string look_generic_code(size_t p_index) {
	const int mode = int(p_index / 2);
	return look_shader_code(mode, (p_index & 1) != 0, false, mode != 2);
}
}
