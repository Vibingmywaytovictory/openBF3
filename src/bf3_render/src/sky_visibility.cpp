#include "bf3/render/sky_visibility.h"

#include "bf3/render/light_pass.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace bf3::render {

namespace {

// SOURCE: notes R17-EN-skyvis L3 and its checker: custom-envmap channel ids 0 to 3 / 255 select r, g, b, a; any other
// id selects no custom envmap.
constexpr float kChannelIds = 4.0f;
constexpr float kUnorm = 255.0f;

}

// INFERRED: target 2 is clamped to [0, 1] and rounded to the nearest 1/255 (notes R17-EN-skyvis W, a D3D rule).
// Settle: a captured target 2.
float target2_store(float p_v) {
	return std::round(std::clamp(p_v, 0.0f, 1.0f) * kUnorm) / kUnorm;
}

// SOURCE: notes R17-EN-skyvis W2 and its checker: a probe-lit surface writes O . (n, 1) with the probe's fourth row,
// unclamped in the shader.
float probe_sky_visibility(const core::res::EnlightenProbe &p_rows, const core::Vec3 &p_normal) {
	const core::res::Vec4 &o = p_rows[3];
	return o[0] * p_normal.x + o[1] * p_normal.y + o[2] * p_normal.z + o[3];
}

// SOURCE: notes R17-EN-skyvis L3, checker-confirmed: p = v ^ SkyVisibilityExponent, the sky envmap weighs
// p (SkyEnvmapShadowScale + (1 - SkyEnvmapShadowScale) shadow) / SkyEnvmap8BitTexScale and the custom envmap 1 - p.
SkyEnvmapWeights sky_envmap_weights(float p_stored, float p_shadow, const EnvmapParams &p_params) {
	const float p = p_stored > 0.0f ? std::exp2(p_params.exponent * std::log2(p_stored)) : 0.0f;
	const float f = p_params.shadow_scale + (1.0f - p_params.shadow_scale) * p_shadow;
	return { p * f / p_params.envmap_8bit_scale, 1.0f - p };
}

// SOURCE: notes R17-EN-skyvis C, checker-confirmed slots: g_envmapParams = (CustomEnvmapScale, CustomEnvmapAmbient,
// SkyVisibilityExponent, SkyEnvmapShadowScale).
std::array<float, 4> envmap_params_global(const EnvmapParams &p_params) {
	return { p_params.custom_scale, p_params.custom_ambient, p_params.exponent, p_params.shadow_scale };
}

std::string sky_visibility_head() {
	return "global uniform float " + std::string(kSkyVisibilityPassGlobal) + ";\nglobal uniform vec4 " +
			std::string(kEnvmapParamsGlobal) + ";\nglobal uniform samplerCube " + std::string(kCustomEnvmapGlobal) +
			" : filter_linear_mipmap;\nglobal uniform vec4 " + std::string(kShProbeSkyGlobal) + ";\n";
}

// SOURCE: notes R17-EN-skyvis L1 and L3, checker-confirmed: p = v ^ exponent weighs the sky envmap, 1 - p takes
// (target 3 + CustomEnvmapAmbient) x CustomEnvmapScale x custom envmap channel k at R, mip 10 (1 - gloss).
// STAND-IN: Godot's sky radiance stands for the sky envmap term without the shadow factor and the 8-bit scale.
// Settle: the runtime sky envmap drawn (notes R17-EN-skyvis Not found).
std::string sky_visibility_radiance(std::string_view p_visibility, std::string_view p_target3,
		std::string_view p_normal, std::string_view p_channel) {
	char mip[48];
	std::snprintf(mip, sizeof(mip), "%#.9g", double(kEnvmapMipScale));
	const std::string params(kEnvmapParamsGlobal);
	return "\tif (" + std::string(kSkyVisibilityPassGlobal) +
			" > 0.5) {\n"
			"\t\tfloat bf3_sv_v = round(clamp(" +
			std::string(p_visibility) +
			", 0.0, 1.0) * 255.0) / 255.0;\n"
			"\t\tfloat bf3_sv_p = bf3_sv_v > 0.0 ? exp2(" +
			params +
			".z * log2(bf3_sv_v)) : 0.0;\n"
			"\t\tvec3 bf3_sv_r = reflect(normalize((INV_VIEW_MATRIX * vec4(VERTEX, 1.0)).xyz - CAMERA_POSITION_WORLD), "
			"normalize(" +
			std::string(p_normal) + "));\n\t\tvec4 bf3_sv_c = textureLod(" + std::string(kCustomEnvmapGlobal) +
			", bf3_sv_r, " + mip +
			" * (1.0 - bf3_smoothness));\n"
			"\t\tfloat bf3_sv_k = round(clamp(" +
			std::string(p_channel) + ", 0.0, 1.0) * 255.0);\n\t\tfloat bf3_sv_ch = bf3_sv_k < " +
			std::to_string(int(kChannelIds)) +
			".0 ? bf3_sv_c[int(bf3_sv_k)] : 0.0;\n"
			"\t\tRADIANCE = vec4((" +
			std::string(p_target3) + " + " + params + ".y) * " + params +
			".x * bf3_sv_ch, 1.0 - bf3_sv_p);\n"
			"\t}\n";
}
}
