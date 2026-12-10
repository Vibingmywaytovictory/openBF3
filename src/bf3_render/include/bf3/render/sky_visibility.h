#pragma once

#include "bf3/core/math.h"
#include "bf3/core/res/enlighten.h"

#include <array>
#include <string>
#include <string_view>

namespace bf3::render {

inline constexpr std::string_view kSkyVisibilityPassGlobal = "bf3_sky_visibility_pass";
inline constexpr std::string_view kEnvmapParamsGlobal = "bf3_envmap_params";
inline constexpr std::string_view kCustomEnvmapGlobal = "bf3_custom_envmap";
inline constexpr std::string_view kShProbeSkyGlobal = "bf3_sh_probe_o";
inline constexpr std::string_view kObjectProbeSkyInstance = "bf3_object_probe_o";
inline constexpr std::string_view kLightMapSkyGlobal = "bf3_light_map_sky_visibility";

// STAND-IN: no custom envmap, exponent 1 and unit scales until a level's constants are set.
// Settle: the engine defaults of g_envmapParams read.
struct EnvmapParams {
	float custom_scale = 0.0f;
	float custom_ambient = 0.0f;
	float exponent = 1.0f;
	float shadow_scale = 1.0f;
	float envmap_8bit_scale = 1.0f;
};

struct SkyEnvmapWeights {
	float sky = 0.0f;
	float custom = 0.0f;
};

float target2_store(float p_v);

float probe_sky_visibility(const core::res::EnlightenProbe &p_rows, const core::Vec3 &p_normal);

SkyEnvmapWeights sky_envmap_weights(float p_stored, float p_shadow, const EnvmapParams &p_params);

std::array<float, 4> envmap_params_global(const EnvmapParams &p_params);

std::string sky_visibility_head();

std::string sky_visibility_radiance(std::string_view p_visibility, std::string_view p_target3,
		std::string_view p_normal, std::string_view p_channel);
}
