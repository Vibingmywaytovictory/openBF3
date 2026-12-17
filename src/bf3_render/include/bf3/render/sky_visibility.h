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
// INFERRED: with the sun hidden (zero SunColor) sh is taken as 1, so the cloud-scaled env term is added in
// fragment(); Settle: a dusk frame of the outdoor light pass with the sun shadow map sampled.
inline constexpr std::string_view kSunPresentGlobal = "bf3_sun_present";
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

// SOURCE: notes R18-EN-skyenvmap E1.3, TV1 and its checker: the runtime sky cube is ReflectionEnvmapSize rounded up
// to a power of two (0 none); 8-bit is R8G8B8A8_UNORM linear else R16G16B16A16_FLOAT; mip parameter floor(log2(size)).
// SOURCE: notes R18-EN-skyenvmap Data fields: WorldRenderSettings' constructor defaults read (no data instance):
// ReflectionEnvmapSize 128, SkyEnvmapUse8BitTexture true, SkyEnvmapEnable true, CustomEnvmapEnable true.
inline constexpr int32_t kReflectionEnvmapSize = 128;
inline constexpr bool kSkyEnvmapUse8BitTexture = true;
inline constexpr bool kCustomEnvmapEnable = true;

struct SkyEnvmapDesc {
	int32_t size = 0;
	bool half_float = false;
	int32_t mip_descriptor = 0;
};

SkyEnvmapDesc sky_envmap_desc(int32_t p_reflection_size, bool p_use_8bit_texture);

// SOURCE: notes R18-EN-skyenvmap E1.2, E2.1-E2.5 and its checker: the settings setter resets the next face and sets
// the force flag; a forced update renders six faces for frame word 1 and calls the mip helper once (mips unknown).
struct SkyEnvmapUpdater {
	int32_t sides_per_frame = 1;
	int32_t frame_info_word = 1;
	bool mip_enable = true;
	bool force_update_enable = false;
	int32_t next_face = 0;
	bool force = false;
	int32_t counter = 0;

	void settings_changed();
	int32_t update(bool *r_mip_helper = nullptr);
};

// SOURCE: notes R18-EN-skyenvmap E4.4 and its checker: g_customEnvmap is the blended VE's CustomEnvmapTexture when
// Enlighten is active and CustomEnvmapEnable is set; otherwise the engine default cube is bound.
bool custom_envmap_bindable(bool p_enlighten_active, bool p_custom_envmap_enable, bool p_has_texture);

float target2_store(float p_v);

float probe_sky_visibility(const core::res::EnlightenProbe &p_rows, const core::Vec3 &p_normal);

// SOURCE: notes R18-EN-skyenvmap E5.1 and its checker: f = lerp(SkyEnvmapShadowScale, 1, sh x s_cloud), unclamped.
float sky_envmap_shadow_factor(float p_shadow, float p_cloud, float p_shadow_scale);

// SOURCE: notes R18-EN-skyenvmap E4.2, E5.1-E5.2 and its checker: the sky weight is p x f / SkyEnvmap8BitTexScale
// (f alone without skyVis) and the custom remainder weight is 1 - p, never shadowed; the inv scale is a double 1 / x.
SkyEnvmapWeights sky_envmap_weights(
		float p_stored, float p_shadow, const EnvmapParams &p_params, float p_cloud = 1.0f);
float sky_envmap_skyvis0_weight(float p_shadow, float p_cloud, const EnvmapParams &p_params);
float sky_envmap_inv_scale(float p_scale);

std::array<float, 4> envmap_params_global(const EnvmapParams &p_params);

std::string sky_visibility_head();

std::string sky_visibility_radiance(std::string_view p_visibility, std::string_view p_target3,
		std::string_view p_normal, std::string_view p_channel);
std::string terrain_sky_envmap_radiance(std::string_view p_normal);
}
