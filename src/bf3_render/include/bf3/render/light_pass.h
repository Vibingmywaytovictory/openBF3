#pragma once

#include "bf3/core/result.h"
#include "bf3/render/dxbc.h"

#include <array>
#include <string>
#include <string_view>

namespace bf3::render {

// SOURCE: bf3dump programs, kOutdoorLightProgram below: power exp2(10 x smoothness + 1), (power + 8) x 0.125, sky envmap
// mip (1 - smoothness) x 10; the five constants below.
inline constexpr float kSpecularPowerScale = 10.0f;
inline constexpr float kSpecularPowerBias = 1.0f;
inline constexpr float kSpecularNormAdd = 8.0f;
inline constexpr float kSpecularNormScale = 0.125f;
inline constexpr float kEnvmapMipScale = 10.0f;
// STAND-IN: specular 0.04 where no program gives the specular lane. Settle: the material programs' lanes translated.
inline constexpr float kLookSpecular = 0.04f;
inline constexpr std::string_view kSunSpecularScaleGlobal = "bf3_sun_specular_scale";
inline constexpr std::string_view kTranslucencyGlobal = "bf3_translucency";
inline constexpr std::string_view kSubsurfaceUniform = "bf3_subsurface";
inline constexpr std::array<std::string_view, 3> kShProbeGlobals{ "bf3_sh_probe_r", "bf3_sh_probe_g",
	"bf3_sh_probe_b" };
inline constexpr std::string_view kHemisphereTopGlobal = "bf3_hemisphere_top";
inline constexpr std::string_view kHemisphereBottomGlobal = "bf3_hemisphere_bottom";
inline constexpr std::string_view kHemisphereDirectionGlobal = "bf3_hemisphere_direction";
inline constexpr std::string_view kCloudTextureGlobal = "bf3_cloud_texture";
inline constexpr std::string_view kCloudScrollGlobal = "bf3_cloud_scroll";
inline constexpr std::string_view kCloudShapeGlobal = "bf3_cloud_shape";
inline constexpr std::string_view kCloudLightGlobal = "bf3_cloud_light";
inline constexpr std::string_view kOutdoorLightProgram =
		"Dx11/DeferredOutdoorLight_shadow=0,trans=0,shadowQuality=0,transShadow=0,cloud=0,skyVis=0,msaa=1,gbLayout=0";
// SOURCE: notes R17-EN-skyvis L3, checker-confirmed: the light pass's envmap term takes no factor from the ambient E.
// WHY: Godot otherwise scales a surface's reflection by its ambient light's luminance, zero under a zero IRRADIANCE.
inline constexpr std::string_view kLightPassRenderMode = "specular_occlusion_disabled";

struct LightPassLobe {
	float power_scale = 0.0f;
	float power_bias = 0.0f;
	float norm_add = 0.0f;
	float norm_scale = 0.0f;
	float envmap_mip_scale = 0.0f;
};

core::Result<LightPassLobe> measure_light_pass(const dxbc::Program &p_program);

std::string light_pass_head();

std::string light_pass_gloss(std::string_view p_smoothness, std::string_view p_specular);

std::string light_pass_code();

std::string light_pass_translucency_head();

std::string light_pass_translucency(std::string_view p_amount);

std::string light_pass_probe_head();

std::string light_pass_probe();

std::string light_pass_probe_sky(std::string_view p_target0_alpha);

std::string light_pass_hemisphere();

std::string light_pass_cloud();

bool uses_light_pass(std::string_view p_code);

bool unshaded(std::string_view p_code);
}
