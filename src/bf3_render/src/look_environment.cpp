#include "bf3/render/look_environment.h"

#include "bf3/core/ebx.h"
#include "bf3/core/level/connections.h"
#include "bf3/core/level/world.h"
#include "bf3/core/res/dx_texture.h"
#include "bf3/core/res/res_loader.h"
#include "bf3/core/util/finite.h"
#include "bf3/core/util/text.h"
#include "bf3/render/look_materials.h"
#include "bf3/render/sky_visibility.h"
#include "bf3/render/texture_prep.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>

namespace bf3::render {

using core::EbxInstance;
using core::EbxPartition;
using core::EbxResolver;
using core::EbxStruct;
using core::EbxValue;
using core::level::LevelTransform;
using core::level::ObjectKind;
using core::level::PlacedObject;
using core::level::World;

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr size_t kMaxComponents = 256;
constexpr uint32_t kFogFitSamples = 48;
constexpr uint32_t kFogFitSteps = 128;
// STAND-IN: the fog fit weighs the first 1500 m past Start, where a level's views lie. Settle: BF3's fog shader read.
constexpr float kFogFitReach = 1500.0f;
// STAND-IN: the sky's horizon colour is the mean of the panorama's bottom 15 % of rows. Settle: a retail horizon.
constexpr float kHorizonRows = 0.15f;
constexpr float kLobeMinWidth = 1e-4f;
// SOURCE: notes R17-VE-blend R4 c and its checker: an environment at visibility 1e-6 or less is skipped.
constexpr float kBlendSkip = 1e-6f;
// SOURCE: notes R17-VE-blend R4 c: floats lerp, so a partial weight can need a LUT no single environment has.
constexpr int32_t kLookLutNeedsBuild = -2;
// SOURCE: notes R17-VE-blend R4 d and its checker: the blended SunRotationY is clamped to [0, 180] degrees.
constexpr float kSunRotationYMax = 180.0f;
// SOURCE: notes R17-VE-bloom-ao and its checker: the constructor value of GlobalPostProcessSettings'
// BloomPyramidLevelCount, as no bundle holds an instance of it.
constexpr size_t kBloomPyramidLevels = 6;
static_assert(kBloomPyramidLevels <= kLookGlowLevels);
// SOURCE: notes R17-VE-bloom-ao A2 and its checker: GlobalPostProcessSettings' constructor values,
// HbaoMaxFootprintRadius 0.05, HbaoDirCount 6, HbaoStepCount 3 and HbaoRandomTextureWidth 4.
constexpr float kHbaoGlobalFootprint = 0.05f;
// SOURCE: notes R17-VE-post P2 checker: GlobalPostProcessSettings.FilmGrainColorScale's constructor value, per channel.
constexpr float kGlobalGrainColor = 0.005f;
constexpr uint32_t kHbaoDirections = 6;
constexpr uint32_t kHbaoSteps = 3;
constexpr uint32_t kHbaoRandomWidth = 4;

using bf3::core::to_lower_ascii;

float max3(const LookVec3 &p_v) {
	return std::fmax(std::fmax(p_v[0], p_v[1]), p_v[2]);
}

using bf3::core::finite;

LookVec3 scaled(const LookVec3 &p_v, float p_s) {
	return { p_v[0] * p_s, p_v[1] * p_s, p_v[2] * p_s };
}

LookVec3 added(const LookVec3 &p_a, const LookVec3 &p_b) {
	return { p_a[0] + p_b[0], p_a[1] + p_b[1], p_a[2] + p_b[2] };
}

LookVec3 lerp3(const LookVec3 &p_a, const LookVec3 &p_b, float p_t) {
	return { p_a[0] + (p_b[0] - p_a[0]) * p_t, p_a[1] + (p_b[1] - p_a[1]) * p_t, p_a[2] + (p_b[2] - p_a[2]) * p_t };
}

float lerp1(float p_a, float p_b, float p_t) {
	return p_a + (p_b - p_a) * p_t;
}

std::optional<float> number(const EbxInstance &p_c, std::string_view p_field) {
	const std::optional<EbxValue> v = p_c.get(p_field);
	const std::optional<float> f = v ? v->as_f32() : std::nullopt;
	return f && std::isfinite(*f) ? f : std::nullopt;
}

std::optional<LookVec3> vec3(const EbxInstance &p_c, std::string_view p_field) {
	const std::optional<EbxValue> v = p_c.get(p_field);
	std::optional<core::Vec3> out = v ? v->as_vec3() : std::nullopt;
	return out && finite(*out) ? out : std::nullopt;
}

std::optional<std::array<float, 2>> vec2(const EbxInstance &p_c, std::string_view p_field) {
	const std::optional<EbxValue> v = p_c.get(p_field);
	const std::optional<EbxValue> x = v ? v->get("x") : std::nullopt, y = v ? v->get("y") : std::nullopt;
	const std::optional<float> fx = x ? x->as_f32() : std::nullopt, fy = y ? y->as_f32() : std::nullopt;
	if (!fx || !fy || !std::isfinite(*fx) || !std::isfinite(*fy)) {
		return std::nullopt;
	}
	return std::array<float, 2>{ *fx, *fy };
}

std::optional<LookCubic> cubic(const EbxInstance &p_c, std::string_view p_field) {
	const std::optional<EbxValue> v = p_c.get(p_field);
	if (!v) {
		return std::nullopt;
	}
	LookCubic out{};
	const char *axes[4] = { "x", "y", "z", "w" };
	for (size_t a = 0; a < 4; ++a) {
		const std::optional<EbxValue> c = v->get(axes[a]);
		const std::optional<float> f = c ? c->as_f32() : std::nullopt;
		if (!f || !std::isfinite(*f)) {
			return std::nullopt;
		}
		out[a] = *f;
	}
	return out;
}

std::optional<LookTonemap> tonemap_of(const EbxInstance &p_c) {
	const std::optional<EbxValue> v = p_c.get("TonemapMethod");
	const std::optional<std::string_view> name = v ? v->enum_name() : std::nullopt;
	if (name == "TonemapMethod_Filmic") {
		return LookTonemap::Filmic;
	}
	if (name == "TonemapMethod_FilmicNeutral") {
		return LookTonemap::FilmicNeutral;
	}
	return std::nullopt;
}

bool flag(const EbxInstance &p_c, std::string_view p_field, bool p_default) {
	const std::optional<EbxValue> v = p_c.get(p_field);
	const std::optional<bool> b = v ? v->as_bool() : std::nullopt;
	return b.value_or(p_default);
}

std::string partition_name(const EbxResolver &p_db, const EbxInstance &p_instance) {
	const std::optional<std::string_view> n = p_db.name_of(p_instance.partition().guid());
	return n ? to_lower_ascii(*n) : std::string();
}

std::string texture_name(const EbxResolver &p_db, const EbxInstance &p_c, std::string_view p_field) {
	const std::optional<EbxInstance> t = p_db.follow(p_c.data(), p_field);
	return t ? partition_name(p_db, *t) : std::string();
}

bool read_component(const EbxResolver &p_db, const EbxInstance &p_c, const std::string &p_source, LookEnvState &r_state) {
	// SOURCE: notes R17-VE-blend R4 c and its checker: the Enable of Vignette, FilmGrain and Dof is a field of the
	// block.
	if (p_c.is_a("VignetteComponentData") || p_c.is_a("FilmGrainComponentData") || p_c.is_a("DofComponentData")) {
		LookPostBlocks &post = r_state.post;
		if (p_c.is_a("VignetteComponentData")) {
			if (r_state.vignette) {
				return false;
			}
			r_state.vignette = true;
			post.vignette = flag(p_c, "Enable", post.vignette);
			post.vignette_scale = vec2(p_c, "Scale").value_or(post.vignette_scale);
			post.vignette_exponent = number(p_c, "Exponent").value_or(post.vignette_exponent);
			post.vignette_opacity = number(p_c, "Opacity").value_or(post.vignette_opacity);
			post.vignette_color = vec3(p_c, "Color").value_or(post.vignette_color);
		} else if (p_c.is_a("FilmGrainComponentData")) {
			if (r_state.grain) {
				return false;
			}
			r_state.grain = true;
			post.grain = flag(p_c, "Enable", post.grain);
			post.grain_texture = texture_name(p_db, p_c, "Texture");
			post.grain_texture_scale = vec2(p_c, "TextureScale").value_or(post.grain_texture_scale);
			post.grain_color = vec3(p_c, "ColorScale").value_or(post.grain_color);
			post.grain_random = flag(p_c, "RandomEnable", post.grain_random);
			post.grain_linear = flag(p_c, "LinearFilteringEnable", post.grain_linear);
		} else {
			if (r_state.dof) {
				return false;
			}
			r_state.dof = true;
			post.dof_blur_add = number(p_c, "BlurAdd").value_or(post.dof_blur_add);
		}
		r_state.source += (r_state.source.empty() ? "" : " ") + std::string(p_c.type_name()) + "<" + p_source;
		return true;
	}
	// SOURCE: notes R17-VE-blend R4 c and its checker: DynamicAO's Enable is a field of its block, taken like any flag.
	if (p_c.is_a("DynamicAOComponentData")) {
		if (r_state.ao) {
			return false;
		}
		r_state.ao = true;
		LookDynamicAo &a = r_state.dynamic_ao;
		a.enable = flag(p_c, "Enable", a.enable);
		a.hbao_radius = number(p_c, "HbaoRadius").value_or(a.hbao_radius);
		a.hbao_attenuation = number(p_c, "HbaoAttenuation").value_or(a.hbao_attenuation);
		a.hbao_angle_bias = number(p_c, "HbaoAngleBias").value_or(a.hbao_angle_bias);
		a.hbao_power = number(p_c, "HbaoPowerExponent").value_or(a.hbao_power);
		a.hbao_contrast = number(p_c, "HbaoContrast").value_or(a.hbao_contrast);
		a.hbao_footprint = number(p_c, "HbaoMaxFootprintRadius").value_or(a.hbao_footprint);
		a.ssao_fade = number(p_c, "SsaoFade").value_or(a.ssao_fade);
		a.ssao_radius = number(p_c, "SsaoRadius").value_or(a.ssao_radius);
		a.ssao_max_distance_inner = number(p_c, "SsaoMaxDistanceInner").value_or(a.ssao_max_distance_inner);
		a.ssao_max_distance_outer = number(p_c, "SsaoMaxDistanceOuter").value_or(a.ssao_max_distance_outer);
		r_state.source += (r_state.source.empty() ? "" : " ") + std::string(p_c.type_name()) + "<" + p_source;
		return true;
	}
	if (p_c.is_a("ScreenEffectComponentData")) {
		// SOURCE: notes R17-VE-post P6 and its checker: not blended, the last visible VE with a ScreenEffect supplies
		// the shader, the frame block, the component's own position and its visibility w.
		if (r_state.screen) {
			return false;
		}
		r_state.screen = true;
		LookScreenEffect &s = r_state.screen_effect;
		s.shader = texture_name(p_db, p_c, "Shader");
		const std::optional<EbxValue> type = p_c.get("FrameType");
		const std::optional<std::string_view> type_name = type ? type->enum_name() : std::nullopt;
		if (type_name == "ScreenEffectFrameType_SingleFramePart") {
			s.frame_type = 1;
		} else if (type_name == "ScreenEffectFrameType_SingleSquareFramePart") {
			s.frame_type = 2;
		} else {
			s.frame_type = 0;
		}
		s.frame_width = std::clamp(number(p_c, "FrameWidth").value_or(s.frame_width), 0.0f, 1.0f);
		s.outer_opacity = number(p_c, "OuterFrameOpacity").value_or(s.outer_opacity);
		s.inner_opacity = number(p_c, "InnerFrameOpacity").value_or(s.inner_opacity);
		s.angle = number(p_c, "Angle").value_or(s.angle);
		s.params = cubic(p_c, "ScreenEffectParams").value_or(s.params);
		// INFERRED: the component's own Transform.Trans is the screen effect's projected position.
		// Settle: the VE entity Transform read (notes R17-VE-post P6 does not say which).
		const std::optional<EbxValue> rows = p_c.get("Transform");
		if (rows && rows->as_transform()) {
			s.position = LevelTransform::from_rows(*rows->as_transform()).trans;
		}
		r_state.source += (r_state.source.empty() ? "" : " ") + std::string(p_c.type_name()) + "<" + p_source;
		return true;
	}
	// INFERRED: a component with Enable false is dropped whole, with ColorCorrection's grading cube even where
	// ColorGradingEnable is true. Settle: a retail frame of such a level.
	if (!flag(p_c, "Enable", true)) {
		return false;
	}
	if (p_c.is_a("OutdoorLightComponentData")) {
		if (r_state.light) {
			return false;
		}
		r_state.light = true;
		r_state.sun_color = vec3(p_c, "SunColor").value_or(r_state.sun_color);
		r_state.sun_rotation_x = number(p_c, "SunRotationX").value_or(r_state.sun_rotation_x);
		r_state.sun_rotation_y = number(p_c, "SunRotationY").value_or(r_state.sun_rotation_y);
		r_state.outdoor_sky = vec3(p_c, "SkyColor").value_or(r_state.outdoor_sky);
		r_state.outdoor_ground = vec3(p_c, "GroundColor").value_or(r_state.outdoor_ground);
		r_state.sky_light_angle_factor = number(p_c, "SkyLightAngleFactor").value_or(r_state.sky_light_angle_factor);
		r_state.sun_specular_scale = number(p_c, "SunSpecularScale").value_or(r_state.sun_specular_scale);
		r_state.translucency_ambient = number(p_c, "TranslucencyAmbient").value_or(r_state.translucency_ambient);
		r_state.sun_shadow_height_scale = number(p_c, "SunShadowHeightScale").value_or(r_state.sun_shadow_height_scale);
		r_state.sky_envmap_shadow_scale = number(p_c, "SkyEnvmapShadowScale").value_or(r_state.sky_envmap_shadow_scale);
		LookCloudShadow &cloud = r_state.cloud_shadow;
		cloud.enable = flag(p_c, "CloudShadowEnable", cloud.enable);
		cloud.texture = texture_name(p_db, p_c, "CloudShadowTexture");
		cloud.speed = vec2(p_c, "CloudShadowSpeed").value_or(cloud.speed);
		cloud.size = number(p_c, "CloudShadowSize").value_or(cloud.size);
		cloud.coverage = number(p_c, "CloudShadowCoverage").value_or(cloud.coverage);
		cloud.exponent = number(p_c, "CloudShadowExponent").value_or(cloud.exponent);
	} else if (p_c.is_a("EnlightenComponentData")) {
		if (r_state.enlighten || !flag(p_c, "SkyBoxEnable", true)) {
			return false;
		}
		r_state.enlighten = true;
		r_state.sky_color = vec3(p_c, "SkyBoxSkyColor").value_or(r_state.sky_color);
		r_state.ground_color = vec3(p_c, "SkyBoxGroundColor").value_or(r_state.ground_color);
		r_state.enlighten_sun_scale = number(p_c, "SunScale").value_or(1.0f);
		r_state.skybox_sun = vec3(p_c, "SkyBoxSunLightColor").value_or(LookVec3{});
		r_state.skybox_sun_size = std::clamp(number(p_c, "SkyBoxSunLightColorSize").value_or(0.0f), 0.0f, kPi * 0.5f);
		r_state.skybox_back = vec3(p_c, "SkyBoxBackLightColor").value_or(LookVec3{});
		r_state.skybox_back_size = std::clamp(number(p_c, "SkyBoxBackLightColorSize").value_or(0.0f), 0.0f, kPi * 0.5f);
		r_state.back_rotation_x = number(p_c, "SkyBoxBackLightRotationX").value_or(0.0f);
		r_state.back_rotation_y = number(p_c, "SkyBoxBackLightRotationY").value_or(0.0f);
	} else if (p_c.is_a("SkyComponentData")) {
		if (r_state.sky) {
			return false;
		}
		r_state.sky = true;
		r_state.panorama = texture_name(p_db, p_c, "PanoramicTexture");
		r_state.panorama_alpha = texture_name(p_db, p_c, "PanoramicAlphaTexture");
		r_state.gradient = texture_name(p_db, p_c, "SkyGradientTexture");
		r_state.static_envmap = texture_name(p_db, p_c, "StaticEnvmapTexture");
		r_state.static_envmap_scale = number(p_c, "StaticEnvmapScale").value_or(r_state.static_envmap_scale);
		r_state.custom_envmap = texture_name(p_db, p_c, "CustomEnvmapTexture");
		r_state.custom_envmap_scale = number(p_c, "CustomEnvmapScale").value_or(r_state.custom_envmap_scale);
		r_state.custom_envmap_ambient = number(p_c, "CustomEnvmapAmbient").value_or(r_state.custom_envmap_ambient);
		r_state.sky_visibility_exponent =
				number(p_c, "SkyVisibilityExponent").value_or(r_state.sky_visibility_exponent);
		r_state.sky_envmap_8bit_scale = number(p_c, "SkyEnvmap8BitTexScale").value_or(r_state.sky_envmap_8bit_scale);
		r_state.sky_brightness = number(p_c, "BrightnessScale").value_or(1.0f);
		r_state.sky_rotation = number(p_c, "PanoramicRotation").value_or(0.0f);
		LookSkyClouds &clouds = r_state.sky_clouds;
		clouds.sun_size = number(p_c, "SunSize").value_or(clouds.sun_size);
		clouds.sun_scale = number(p_c, "SunScale").value_or(clouds.sun_scale);
		clouds.sun_color = vec3(p_c, "CloudLayerSunColor").value_or(clouds.sun_color);
		clouds.mask = texture_name(p_db, p_c, "CloudLayerMaskTexture");
		for (size_t k = 0; k < clouds.layers.size(); ++k) {
			const std::string field = "CloudLayer" + std::to_string(k + 1);
			LookCloudLayer &layer = clouds.layers[k];
			layer.texture = texture_name(p_db, p_c, field + "Texture");
			layer.alpha_mul = number(p_c, field + "AlphaMul").value_or(layer.alpha_mul);
			layer.altitude = number(p_c, field + "Altitude").value_or(layer.altitude);
			layer.tile = number(p_c, field + "TileFactor").value_or(layer.tile);
			layer.rotation = number(p_c, field + "Rotation").value_or(layer.rotation);
			layer.speed = number(p_c, field + "Speed").value_or(layer.speed);
			layer.sun_intensity = number(p_c, field + "SunLightIntensity").value_or(layer.sun_intensity);
			layer.sun_power = number(p_c, field + "SunLightPower").value_or(layer.sun_power);
			layer.ambient = number(p_c, field + "AmbientLightIntensity").value_or(layer.ambient);
			layer.color = vec3(p_c, field + "Color").value_or(layer.color);
		}
		r_state.uv_min_x = number(p_c, "PanoramicUVMinX").value_or(0.0f);
		r_state.uv_max_x = number(p_c, "PanoramicUVMaxX").value_or(1.0f);
		r_state.uv_min_y = number(p_c, "PanoramicUVMinY").value_or(0.0f);
		r_state.uv_max_y = number(p_c, "PanoramicUVMaxY").value_or(1.0f);
		r_state.panoramic_tile = number(p_c, "PanoramicTileFactor").value_or(1.0f);
		if (!(r_state.uv_max_x > r_state.uv_min_x + 1e-3f)) {
			r_state.uv_min_x = 0.0f;
			r_state.uv_max_x = 1.0f;
		}
		if (!(r_state.uv_max_y > r_state.uv_min_y + 1e-3f)) {
			r_state.uv_min_y = 0.0f;
			r_state.uv_max_y = 1.0f;
		}
	} else if (p_c.is_a("CharacterLightingComponentData")) {
		if (r_state.character) {
			return false;
		}
		r_state.character = true;
		CharacterLighting &l = r_state.character_lighting;
		l.character_light_enable = flag(p_c, "CharacterLightEnable", l.character_light_enable);
		l.first_person_enable = flag(p_c, "FirstPersonEnable", l.first_person_enable);
		const std::optional<EbxValue> mode = p_c.get("CharacterLightingMode");
		const std::optional<std::string_view> mode_name = mode ? mode->enum_name() : std::nullopt;
		l.mode = mode_name == "CharacterLightingMode_Blend" ? CharacterLightingMode::Blend : CharacterLightingMode::Add;
		l.blend_factor = number(p_c, "BlendFactor").value_or(l.blend_factor);
		l.top_light = vec3(p_c, "TopLight").value_or(l.top_light);
		l.bottom_light = vec3(p_c, "BottomLight").value_or(l.bottom_light);
		l.lock_to_camera_direction = flag(p_c, "LockToCameraDirection", l.lock_to_camera_direction);
		l.camera_up_rotation = number(p_c, "CameraUpRotation").value_or(l.camera_up_rotation);
		l.top_light_dir_x = number(p_c, "TopLightDirX").value_or(l.top_light_dir_x);
		l.top_light_dir_y = number(p_c, "TopLightDirY").value_or(l.top_light_dir_y);
	} else if (p_c.is_a("WindComponentData")) {
		if (r_state.wind) {
			return false;
		}
		r_state.wind = true;
		r_state.wind_direction = number(p_c, "WindDirection").value_or(0.0f);
		r_state.wind_strength = number(p_c, "WindStrength").value_or(0.0f);
	} else if (p_c.is_a("FogComponentData")) {
		if (r_state.fog) {
			return false;
		}
		const std::optional<float> start = number(p_c, "Start"), end = number(p_c, "End");
		const float multiplier = number(p_c, "FogDistanceMultiplier").value_or(1.0f);
		if (!start || !end || !(*end > *start) || *start < 0.0f || !(multiplier > 0.0f)) {
			return false;
		}
		r_state.fog = true;
		r_state.fog_start = *start;
		r_state.fog_end = *end;
		r_state.fog_multiplier = multiplier;
		r_state.fog_curve = cubic(p_c, "Curve").value_or(LookCubic{ 0.0f, 0.0f, 1.0f, 0.0f });
		r_state.fog_color = vec3(p_c, "FogColor").value_or(LookVec3{});
		r_state.fog_color_enable = flag(p_c, "FogColorEnable", false);
		r_state.fog_color_curve = cubic(p_c, "FogColorCurve").value_or(LookCubic{});
		r_state.fog_enable = flag(p_c, "Enable", true);
		r_state.transparency_fade = { number(p_c, "TransparencyFadeStart").value_or(0.0f),
			number(p_c, "TransparencyFadeEnd").value_or(0.0f), number(p_c, "TransparencyFadeClamp").value_or(0.0f) };
		fog_fit(r_state.fog_curve, kFogFitReach / (*end - *start), r_state.fog_peak, r_state.fog_exponent, r_state.fog_fit_end);
		// STAND-IN: FogColor's share of the fog colour is the peak of FogColorCurve over 0..1. Settle: BF3's fog shader read.
		float tint = 0.0f;
		if (r_state.fog_color_enable && max3(r_state.fog_color) > 1e-6f) {
			for (uint32_t s = 0; s <= 256; ++s) {
				tint = std::fmax(tint, look_cubic(r_state.fog_color_curve, float(s) / 256.0f));
			}
		}
		r_state.fog_tint = std::clamp(tint, 0.0f, 1.0f);
	} else if (p_c.is_a("TonemapComponentData")) {
		if (r_state.tonemap) {
			return false;
		}
		r_state.tonemap = true;
		r_state.middle_gray = std::clamp(number(p_c, "MiddleGray").value_or(r_state.middle_gray), 0.001f, 10.0f);
		r_state.min_exposure = std::clamp(number(p_c, "MinExposure").value_or(r_state.min_exposure), 0.001f, 1000.0f);
		r_state.max_exposure =
				std::clamp(number(p_c, "MaxExposure").value_or(r_state.max_exposure), r_state.min_exposure, 1000.0f);
		r_state.exposure_time =
				std::clamp(number(p_c, "ExposureAdjustTime").value_or(r_state.exposure_time), 0.01f, 60.0f);
		r_state.tonemap_method = tonemap_of(p_c).value_or(r_state.tonemap_method);
		r_state.bloom = vec3(p_c, "BloomScale").value_or(r_state.bloom);
	} else if (p_c.is_a("CameraParamsComponentData")) {
		const float distance = number(p_c, "SunShadowmapViewDistance").value_or(0.0f);
		const std::optional<float> view = number(p_c, "ViewDistance");
		const bool has_shadow = !r_state.camera && distance > 0.0f;
		const bool has_view = !r_state.view && view && *view > 0.0f && std::isfinite(*view);
		if (!has_shadow && !has_view) {
			return false;
		}
		if (has_shadow) {
			r_state.camera = true;
			r_state.sun_shadow_distance = distance;
		}
		if (has_view) {
			r_state.view = true;
			r_state.view_distance = *view;
			r_state.view_share = 1.0f;
		}
	} else if (p_c.is_a("ShaderParamsComponentData")) {
		const std::optional<EbxValue> name = p_c.get("ParameterName");
		const std::optional<std::string_view> text = name ? name->as_str() : std::nullopt;
		const std::optional<LookCubic> value = cubic(p_c, "Value");
		if (!text || text->empty() || !value) {
			return false;
		}
		r_state.shader_params.push_back(LookShaderParam{ std::string(*text), *value });
	} else if (p_c.is_a("ColorCorrectionComponentData")) {
		if (r_state.correction) {
			return false;
		}
		r_state.correction = true;
		r_state.brightness = vec3(p_c, "Brightness").value_or(LookVec3{ 1.0f, 1.0f, 1.0f });
		r_state.contrast = vec3(p_c, "Contrast").value_or(LookVec3{ 1.0f, 1.0f, 1.0f });
		r_state.saturation = vec3(p_c, "Saturation").value_or(LookVec3{ 1.0f, 1.0f, 1.0f });
		// SOURCE: notes R18-VE-effectve R8 and its checker: ColorGradingEnable gates the grading pair list, and
		// ColorGradingTexture is a take field read by any visible VE's ColorCorrection block.
		r_state.grading_enable = flag(p_c, "ColorGradingEnable", false);
		r_state.grade_cube = texture_name(p_db, p_c, "ColorGradingTexture");
	} else {
		return false;
	}
	r_state.source += (r_state.source.empty() ? "" : " ") + std::string(p_c.type_name()) + "<" + p_source;
	return true;
}

struct Ve {
	const PlacedObject *object = nullptr;
	EbxInstance reference;
	int64_t priority = 0;
	bool override_visibility = false;
	std::string name;
	std::optional<EbxInstance> proximity;
	bool logic = false;
};

std::optional<LookArea> area_shape(const World &p_world, uint32_t p_scope, const EbxInstance &p_proximity) {
	const core::level::Connections &connections = p_world.scopes.connections(p_scope);
	std::optional<EbxInstance> polygon, box;
	for (const core::level::Connection &link : connections.link) {
		if (!(link.source == p_proximity)) {
			continue;
		}
		if (!polygon && link.target.is_a("VolumeVectorShapeData")) {
			polygon = link.target;
		} else if (!box && link.target.is_a("OBBData")) {
			box = link.target;
		}
	}
	LookArea out;
	out.fade = std::clamp(number(p_proximity, "ProximityDistance").value_or(0.0f), 0.0f, 1000.0f);
	if (polygon) {
		const PlacedObject *placed = p_world.placed(p_scope, *polygon);
		core::Result<core::level::AreaVolume> v = core::level::read_area_volume(
				*polygon, placed != nullptr ? placed->transform : LevelTransform::identity());
		if (v && v->height > 0.0f) {
			out.volume = std::move(*v);
			return out;
		}
	}
	if (box) {
		const PlacedObject *placed = p_world.placed(p_scope, *box);
		LevelTransform t;
		if (placed != nullptr) {
			t = placed->transform;
		} else if (const std::optional<EbxValue> rows = box->get("Transform"); rows && rows->as_transform()) {
			t = LevelTransform::from_rows(*rows->as_transform());
		}
		core::Result<core::level::AreaVolume> v = core::level::read_area_volume(*box, t);
		if (!v || !(v->half[0] > 0.0f && v->half[1] > 0.0f && v->half[2] > 0.0f)) {
			return std::nullopt;
		}
		out.volume = std::move(*v);
		return out;
	}
	return std::nullopt;
}

std::optional<LookVec3> horizon_of(const core::LevelMount &p_mount, const std::string &p_name, std::string &r_note) {
	core::Result<core::res::LoadedTexture> t = core::res::load_texture(p_mount, p_name);
	if (!t) {
		r_note = p_name + ": " + t.error().message;
		return std::nullopt;
	}
	std::vector<core::res::MipSlice> mips;
	if (const core::res::ResError e = t->mips(mips); !e.ok()) {
		r_note = p_name + ": " + e.message();
		return std::nullopt;
	}
	const core::res::MipSlice *pick = nullptr;
	for (const core::res::MipSlice &m : mips) {
		if (m.face == 0 && m.width <= kHorizonWidth && m.width >= 4 && m.height >= 4 && (pick == nullptr || m.width > pick->width)) {
			pick = &m;
		}
	}
	std::vector<std::array<float, 4>> texels;
	if (pick == nullptr || !pick->texels(t->texture.format, texels) || texels.size() != size_t(pick->width) * pick->height) {
		r_note = p_name + ": no decodable mip of at most " + std::to_string(kHorizonWidth) + " texels across";
		return std::nullopt;
	}
	const bool srgb = t->texture.is_srgb();
	const uint32_t rows = std::max<uint32_t>(1, uint32_t(float(pick->height) * kHorizonRows));
	double sum[3] = { 0, 0, 0 };
	size_t n = 0;
	for (uint32_t y = pick->height - rows; y < pick->height; ++y) {
		for (uint32_t x = 0; x < pick->width; ++x) {
			const std::array<float, 4> &c = texels[size_t(y) * pick->width + x];
			for (int k = 0; k < 3; ++k) {
				sum[k] += srgb ? srgb_to_linear(double(c[size_t(k)])) : double(c[size_t(k)]);
			}
			++n;
		}
	}
	return LookVec3{ float(sum[0] / double(n)), float(sum[1] / double(n)), float(sum[2] / double(n)) };
}

std::vector<uint8_t> grade_cube_of(const core::LevelMount &p_mount, const std::string &p_name, std::string &r_note) {
	core::Result<core::res::LoadedTexture> t = core::res::load_texture(p_mount, p_name);
	if (!t) {
		r_note = p_name + ": " + t.error().message;
		return {};
	}
	const core::res::DxTexture &h = t->texture;
	if (h.kind != core::res::TextureKind::Volume || h.format != core::res::TextureFormat::Argb8888 || h.width != kGradeLutSide ||
			h.height != kGradeLutSide || h.depth != kGradeLutSide) {
		r_note = p_name + ": not a " + std::to_string(kGradeLutSide) + "^3 ARGB8888 volume";
		return {};
	}
	std::vector<core::res::MipSlice> mips;
	if (const core::res::ResError e = t->mips(mips); !e.ok() || mips.empty()) {
		r_note = p_name + ": " + (e.ok() ? std::string("no mips") : e.message());
		return {};
	}
	const core::res::MipSlice &m = mips.front();
	const size_t row = size_t(kGradeLutSide) * 4;
	const size_t pitch = std::max<size_t>(m.row_pitch, row);
	const size_t rows = size_t(kGradeLutSide) * kGradeLutSide;
	if (m.data.size() < pitch * (rows - 1) + row) {
		r_note = p_name + ": volume data short";
		return {};
	}
	std::vector<uint8_t> out(rows * row);
	for (size_t r = 0; r < rows; ++r) {
		std::copy_n(m.data.data() + r * pitch, row, out.data() + r * row);
	}
	return out;
}

// SOURCE: notes R17-VE-blend R4 c and its checker: floats and vectors lerp by the weight; integers, enums, flags and
// textures are taken from every environment that blends, so the last visible one in blend order wins.
void blend_state(LookEnvState &r_state, const LookEnvState &p_a, float p_w) {
	const bool take = p_w > kBlendSkip;
	if (p_a.light) {
		r_state.light = true;
		r_state.sun_color = lerp3(r_state.sun_color, p_a.sun_color, p_w);
		r_state.sun_rotation_x = lerp1(r_state.sun_rotation_x, p_a.sun_rotation_x, p_w);
		r_state.sun_rotation_y = lerp1(r_state.sun_rotation_y, p_a.sun_rotation_y, p_w);
		r_state.outdoor_sky = lerp3(r_state.outdoor_sky, p_a.outdoor_sky, p_w);
		r_state.outdoor_ground = lerp3(r_state.outdoor_ground, p_a.outdoor_ground, p_w);
		r_state.sky_light_angle_factor = lerp1(r_state.sky_light_angle_factor, p_a.sky_light_angle_factor, p_w);
		r_state.sun_specular_scale = lerp1(r_state.sun_specular_scale, p_a.sun_specular_scale, p_w);
		r_state.translucency_ambient = lerp1(r_state.translucency_ambient, p_a.translucency_ambient, p_w);
		r_state.sun_shadow_height_scale = lerp1(r_state.sun_shadow_height_scale, p_a.sun_shadow_height_scale, p_w);
		r_state.sky_envmap_shadow_scale = lerp1(r_state.sky_envmap_shadow_scale, p_a.sky_envmap_shadow_scale, p_w);
		// SOURCE: notes R17-VE-blend R4 c and its checker: every visible OutdoorLight writes its cloud-shadow texture,
		// none included, and its CloudShadowEnable.
		LookCloudShadow &cloud = r_state.cloud_shadow;
		const LookCloudShadow &other = p_a.cloud_shadow;
		if (take) {
			cloud.enable = other.enable;
			cloud.texture = other.texture;
		}
		cloud.speed = { lerp1(cloud.speed[0], other.speed[0], p_w), lerp1(cloud.speed[1], other.speed[1], p_w) };
		cloud.size = lerp1(cloud.size, other.size, p_w);
		cloud.coverage = lerp1(cloud.coverage, other.coverage, p_w);
		cloud.exponent = lerp1(cloud.exponent, other.exponent, p_w);
	}
	// SOURCE: notes R12-VG-wind W2 and its checker: each wind blends its direction in plain degrees and its strength
	// by the environment's weight.
	if (p_a.wind) {
		r_state.wind = true;
		r_state.wind_direction = lerp1(r_state.wind_direction, p_a.wind_direction, p_w);
		r_state.wind_strength = lerp1(r_state.wind_strength, p_a.wind_strength, p_w);
	}
	// SOURCE: notes R17-EN-dynprobe-shading Data fields: CharacterLighting blends between environments like the others.
	// INFERRED: its switches and mode switch at weight 0.5 as the other unblendable fields do. Settle: the blend read.
	if (p_a.character) {
		CharacterLighting &l = r_state.character_lighting;
		const CharacterLighting &a = p_a.character_lighting;
		if (take) {
			l.character_light_enable = a.character_light_enable;
			l.first_person_enable = a.first_person_enable;
			l.mode = a.mode;
			l.lock_to_camera_direction = a.lock_to_camera_direction;
		}
		l.blend_factor = lerp1(l.blend_factor, a.blend_factor, p_w);
		l.top_light = lerp3(l.top_light, a.top_light, p_w);
		l.bottom_light = lerp3(l.bottom_light, a.bottom_light, p_w);
		l.camera_up_rotation = lerp1(l.camera_up_rotation, a.camera_up_rotation, p_w);
		l.top_light_dir_x = lerp1(l.top_light_dir_x, a.top_light_dir_x, p_w);
		l.top_light_dir_y = lerp1(l.top_light_dir_y, a.top_light_dir_y, p_w);
		r_state.character = true;
	}
	LookPostBlocks &post = r_state.post;
	const LookPostBlocks &other_post = p_a.post;
	if (p_a.vignette) {
		r_state.vignette = true;
		post.vignette = take ? other_post.vignette : post.vignette;
		post.vignette_scale = { lerp1(post.vignette_scale[0], other_post.vignette_scale[0], p_w),
			lerp1(post.vignette_scale[1], other_post.vignette_scale[1], p_w) };
		post.vignette_exponent = lerp1(post.vignette_exponent, other_post.vignette_exponent, p_w);
		post.vignette_opacity = lerp1(post.vignette_opacity, other_post.vignette_opacity, p_w);
		post.vignette_color = lerp3(post.vignette_color, other_post.vignette_color, p_w);
	}
	if (p_a.grain) {
		r_state.grain = true;
		if (take) {
			post.grain = other_post.grain;
			post.grain_texture = other_post.grain_texture;
			post.grain_random = other_post.grain_random;
			post.grain_linear = other_post.grain_linear;
		}
		post.grain_texture_scale = { lerp1(post.grain_texture_scale[0], other_post.grain_texture_scale[0], p_w),
			lerp1(post.grain_texture_scale[1], other_post.grain_texture_scale[1], p_w) };
		post.grain_color = lerp3(post.grain_color, other_post.grain_color, p_w);
	}
	// SOURCE: notes R17-VE-blend R4 c, R17-VE-post P9 and their checkers: the first visible environment that names a
	// parameter inserts its value as it is, later ones lerp it by their weight, and a new name past 16 is dropped.
	for (const LookShaderParam &param : p_a.shader_params) {
		const auto known = std::find_if(r_state.shader_params.begin(), r_state.shader_params.end(),
				[&](const LookShaderParam &p_p) { return p_p.name == param.name; });
		if (known != r_state.shader_params.end()) {
			for (size_t k = 0; k < 4; ++k) {
				known->value[k] = lerp1(known->value[k], param.value[k], p_w);
			}
		} else if (take && r_state.shader_params.size() < kMaxShaderParams) {
			r_state.shader_params.push_back(param);
		}
	}
	if (p_a.dof) {
		r_state.dof = true;
		post.dof_blur_add = lerp1(post.dof_blur_add, other_post.dof_blur_add, p_w);
	}
	if (p_a.screen && take) {
		r_state.screen = true;
		r_state.screen_effect = p_a.screen_effect;
		r_state.screen_effect.visibility = p_w;
	}
	if (p_a.ao) {
		r_state.ao = true;
		LookDynamicAo &a = r_state.dynamic_ao;
		const LookDynamicAo &b = p_a.dynamic_ao;
		a.enable = take ? b.enable : a.enable;
		a.hbao_radius = lerp1(a.hbao_radius, b.hbao_radius, p_w);
		a.hbao_attenuation = lerp1(a.hbao_attenuation, b.hbao_attenuation, p_w);
		a.hbao_angle_bias = lerp1(a.hbao_angle_bias, b.hbao_angle_bias, p_w);
		a.hbao_power = lerp1(a.hbao_power, b.hbao_power, p_w);
		a.hbao_contrast = lerp1(a.hbao_contrast, b.hbao_contrast, p_w);
		a.hbao_footprint = lerp1(a.hbao_footprint, b.hbao_footprint, p_w);
		a.ssao_fade = lerp1(a.ssao_fade, b.ssao_fade, p_w);
		a.ssao_radius = lerp1(a.ssao_radius, b.ssao_radius, p_w);
		a.ssao_max_distance_inner = lerp1(a.ssao_max_distance_inner, b.ssao_max_distance_inner, p_w);
		a.ssao_max_distance_outer = lerp1(a.ssao_max_distance_outer, b.ssao_max_distance_outer, p_w);
	}
	if (p_a.enlighten) {
		r_state.enlighten = true;
		r_state.sky_color = lerp3(r_state.sky_color, p_a.sky_color, p_w);
		r_state.ground_color = lerp3(r_state.ground_color, p_a.ground_color, p_w);
		r_state.enlighten_sun_scale = lerp1(r_state.enlighten_sun_scale, p_a.enlighten_sun_scale, p_w);
		r_state.skybox_sun = lerp3(r_state.skybox_sun, p_a.skybox_sun, p_w);
		r_state.skybox_sun_size = lerp1(r_state.skybox_sun_size, p_a.skybox_sun_size, p_w);
		r_state.skybox_back = lerp3(r_state.skybox_back, p_a.skybox_back, p_w);
		r_state.skybox_back_size = lerp1(r_state.skybox_back_size, p_a.skybox_back_size, p_w);
		r_state.back_rotation_x = lerp1(r_state.back_rotation_x, p_a.back_rotation_x, p_w);
		r_state.back_rotation_y = lerp1(r_state.back_rotation_y, p_a.back_rotation_y, p_w);
	}
	if (p_a.sky) {
		r_state.sky = true;
		if (take) {
			r_state.panorama = p_a.panorama;
			r_state.panorama_alpha = p_a.panorama_alpha;
			r_state.gradient = p_a.gradient;
			r_state.uv_min_x = p_a.uv_min_x;
			r_state.uv_max_x = p_a.uv_max_x;
			r_state.uv_min_y = p_a.uv_min_y;
			r_state.uv_max_y = p_a.uv_max_y;
			r_state.sky_rotation = p_a.sky_rotation;
			r_state.static_envmap = p_a.static_envmap;
			r_state.custom_envmap = p_a.custom_envmap;
		}
		r_state.custom_envmap_scale = lerp1(r_state.custom_envmap_scale, p_a.custom_envmap_scale, p_w);
		r_state.custom_envmap_ambient = lerp1(r_state.custom_envmap_ambient, p_a.custom_envmap_ambient, p_w);
		r_state.sky_visibility_exponent = lerp1(r_state.sky_visibility_exponent, p_a.sky_visibility_exponent, p_w);
		r_state.sky_envmap_8bit_scale = lerp1(r_state.sky_envmap_8bit_scale, p_a.sky_envmap_8bit_scale, p_w);
		LookSkyClouds &clouds = r_state.sky_clouds;
		const LookSkyClouds &other = p_a.sky_clouds;
		clouds.sun_size = lerp1(clouds.sun_size, other.sun_size, p_w);
		clouds.sun_scale = lerp1(clouds.sun_scale, other.sun_scale, p_w);
		clouds.sun_color = lerp3(clouds.sun_color, other.sun_color, p_w);
		clouds.mask = take ? other.mask : clouds.mask;
		for (size_t k = 0; k < clouds.layers.size(); ++k) {
			LookCloudLayer &a = clouds.layers[k];
			const LookCloudLayer &b = other.layers[k];
			a.texture = take ? b.texture : a.texture;
			a.alpha_mul = lerp1(a.alpha_mul, b.alpha_mul, p_w);
			a.altitude = lerp1(a.altitude, b.altitude, p_w);
			a.tile = lerp1(a.tile, b.tile, p_w);
			a.rotation = lerp1(a.rotation, b.rotation, p_w);
			a.speed = lerp1(a.speed, b.speed, p_w);
			a.sun_intensity = lerp1(a.sun_intensity, b.sun_intensity, p_w);
			a.sun_power = lerp1(a.sun_power, b.sun_power, p_w);
			a.ambient = lerp1(a.ambient, b.ambient, p_w);
			a.color = lerp3(a.color, b.color, p_w);
		}		r_state.panoramic_tile = lerp1(r_state.panoramic_tile, p_a.panoramic_tile, p_w);
		r_state.sky_brightness = lerp1(r_state.sky_brightness, p_a.sky_brightness, p_w);
		r_state.static_envmap_scale = lerp1(r_state.static_envmap_scale, p_a.static_envmap_scale, p_w);
		r_state.horizon = lerp3(r_state.horizon, p_a.horizon, p_w);
	}
	if (p_a.fog) {
		// STAND-IN: fog only an area has comes with the area's distances and fades in by density from 0.
		// Settle: a retail crossing into such an area.
		if (!r_state.fog) {

			r_state.fog_start = p_a.fog_start;
			r_state.fog_end = p_a.fog_end;
			r_state.fog_multiplier = p_a.fog_multiplier;
			r_state.fog_peak = 0.0f;
			r_state.fog_exponent = p_a.fog_exponent;
			r_state.fog_fit_end = p_a.fog_fit_end;
			r_state.fog_color = p_a.fog_color;
			r_state.transparency_fade = p_a.transparency_fade;
		}
		r_state.fog = true;
		// INFERRED: the blended fog's Enable is the heavier side's. Settle: how the blended state takes a flag.
		r_state.fog_enable = take ? p_a.fog_enable : r_state.fog_enable;
		r_state.transparency_fade = lerp3(r_state.transparency_fade, p_a.transparency_fade, p_w);
		r_state.fog_start = lerp1(r_state.fog_start, p_a.fog_start, p_w);
		r_state.fog_end = lerp1(r_state.fog_end, p_a.fog_end, p_w);
		r_state.fog_multiplier = lerp1(r_state.fog_multiplier, p_a.fog_multiplier, p_w);
		r_state.fog_peak = lerp1(r_state.fog_peak, p_a.fog_peak, p_w);
		r_state.fog_exponent = lerp1(r_state.fog_exponent, p_a.fog_exponent, p_w);
		r_state.fog_fit_end = lerp1(r_state.fog_fit_end, p_a.fog_fit_end, p_w);
		r_state.fog_color = lerp3(r_state.fog_color, p_a.fog_color, p_w);
		r_state.fog_tint = lerp1(r_state.fog_tint, p_a.fog_tint, p_w);
		if (take) {
			r_state.fog_color_enable = p_a.fog_color_enable;
			r_state.fog_curve = p_a.fog_curve;
			r_state.fog_color_curve = p_a.fog_color_curve;
		}
	}
	if (p_a.tonemap) {
		r_state.tonemap = true;
		r_state.middle_gray = lerp1(r_state.middle_gray, p_a.middle_gray, p_w);
		r_state.min_exposure = lerp1(r_state.min_exposure, p_a.min_exposure, p_w);
		r_state.max_exposure = lerp1(r_state.max_exposure, p_a.max_exposure, p_w);
		r_state.exposure_time = lerp1(r_state.exposure_time, p_a.exposure_time, p_w);
		if (take) {
			r_state.tonemap_method = p_a.tonemap_method;
		}
		r_state.bloom = lerp3(r_state.bloom, p_a.bloom, p_w);
	}
	// SOURCE: notes R18-VE-effectve R8 and its checker: Brightness, Contrast and Saturation lerp by weight; Enable,
	// ColorGradingEnable, Realm and ColorGradingTexture take the VE's value; a grading-enabled VE feeds the pair list.
	if (p_a.correction && take) {
		r_state.correction = true;
		r_state.brightness = lerp3(r_state.brightness, p_a.brightness, p_w);
		r_state.contrast = lerp3(r_state.contrast, p_a.contrast, p_w);
		r_state.saturation = lerp3(r_state.saturation, p_a.saturation, p_w);
		r_state.grading_enable = p_a.grading_enable;
		r_state.grade_cube = p_a.grade_cube;
		if (p_a.grading_enable) {
			if (p_a.grade_cube.empty() || p_w == 1.0f) {
				r_state.grade_pairs.clear();
			}
			if (!p_a.grade_cube.empty() && r_state.grade_pairs.size() < 8) {
				r_state.grade_pairs.push_back(LookGradePair{ p_w, p_a.grade_cube });
			}
		}
		r_state.lut = kLookLutNeedsBuild;
	}
	if (p_a.camera) {
		r_state.sun_shadow_distance = r_state.camera ? lerp1(r_state.sun_shadow_distance, p_a.sun_shadow_distance, p_w)
													 : p_a.sun_shadow_distance;
		r_state.camera = true;
	}
	if (p_a.view) {
		r_state.view_distance = r_state.view ? lerp1(r_state.view_distance, p_a.view_distance, p_w) : p_a.view_distance;
		r_state.view_share = lerp1(r_state.view_share, p_a.view_share, p_w);
		r_state.view = true;
	}
}

// STAND-IN: the LUT cache key rounds Brightness, Contrast and Saturation to 1/64, so a blended state within half
// a step reuses the cached 32^3 LUT. Settle: the retail blended-VE LUT precision read.
// WHY: notes R17-VE-blend R4 c lerps floats and R18-VE-effectve R8 quantises pairs to round(w * 256), so the
// 1/64 float key and pair list join the cache key to reuse a LUT within a step instead of rebuilding every frame.
std::string lut_key(const LookEnvState &p_s) {
	const auto q = [](float p_v) { return std::llround(double(std::isfinite(p_v) ? p_v : 1.0f) * 64.0); };
	const auto wq = [](float p_v) {
		const long long value = std::llround(double(std::isfinite(p_v) ? p_v : 0.0f) * 256.0);
		return std::clamp<long long>(value, 0, 256);
	};
	char buf[256];
	std::snprintf(buf, sizeof(buf), "%lld %lld %lld|%lld %lld %lld|%lld %lld %lld|", q(p_s.brightness[0]),
			q(p_s.brightness[1]), q(p_s.brightness[2]), q(p_s.contrast[0]), q(p_s.contrast[1]),
			q(p_s.contrast[2]), q(p_s.saturation[0]), q(p_s.saturation[1]), q(p_s.saturation[2]));
	std::string key(buf);
	key += '|';
	const size_t count = std::min<size_t>(p_s.grade_pairs.size(), 8);
	for (size_t i = 0; i < count; ++i) {
		const long long weight = wq(p_s.grade_pairs[i].weight);
		if (weight <= 0) {
			continue;
		}
		key += std::to_string(weight) + ':' + p_s.grade_pairs[i].cube + ',';
	}
	return key;
}

}

// SOURCE: notes R13-VG-nodes V1 and its checker: environments with OverrideVisibility blend first, then the rest in
// ascending Priority, so at full visibility the last one wins.
bool blends_before(bool p_a_override, int64_t p_a_priority, bool p_b_override, int64_t p_b_priority) {
	return p_a_override != p_b_override ? p_a_override : p_a_priority < p_b_priority;
}

const char *look_tonemap_name(LookTonemap p_tonemap) {
	return p_tonemap == LookTonemap::Filmic ? "Filmic" : "FilmicNeutral";
}

float look_cubic(const LookCubic &p_c, float p_t) {
	return ((p_c[0] * p_t + p_c[1]) * p_t + p_c[2]) * p_t + p_c[3];
}

// STAND-IN: Godot's depth fog (density x smoothstep(begin, end) ^ curve) fitted by least squares to the data's Fog
// Curve, in place of BF3's fog. Settle: BF3's fog shader read.
void fog_fit(const LookCubic &p_curve, float p_reach, float &r_density, float &r_curve, float &r_end) {
	r_density = 0.0f;
	r_curve = 1.0f;
	r_end = 1.0f;
	const float reach = std::isfinite(p_reach) ? std::clamp(p_reach, 1.0f / 64.0f, 1.0f) : 1.0f;
	float want[kFogFitSamples + 1];
	float top = 0.0f;
	for (uint32_t i = 0; i <= kFogFitSamples; ++i) {
		const float t = reach * float(i) / float(kFogFitSamples);
		const float v = look_cubic(p_curve, t);
		want[i] = std::isfinite(v) ? std::clamp(v, 0.0f, 1.0f) : 0.0f;
		top = std::fmax(top, want[i]);
	}
	if (!(top > 0.0f)) {
		return;
	}
	double best = INFINITY;
	for (uint32_t e = 0; e < kFogFitSteps / 2; ++e) {

		const float end = 1.0f / 64.0f + (1.0f - 1.0f / 64.0f) * float(e) / float(kFogFitSteps / 2 - 1);
		const float at_end = look_cubic(p_curve, end);
		const float density = std::isfinite(at_end) ? std::clamp(at_end, 0.0f, 1.0f) : 0.0f;
		if (!(density > 0.0f)) {
			continue;
		}
		for (uint32_t s = 0; s <= kFogFitSteps / 2; ++s) {
			const float k = 0.05f * std::pow(320.0f, float(s) / float(kFogFitSteps / 2));
			double error = 0.0;
			for (uint32_t i = 0; i <= kFogFitSamples; ++i) {
				const float t = std::clamp(reach * float(i) / float(kFogFitSamples) / end, 0.0f, 1.0f);
				const double ease = double(t) * t * (3.0 - 2.0 * t);
				const double got = double(density) * std::pow(ease, double(k));
				error += (got - want[i]) * (got - want[i]);
			}
			if (error < best) {
				best = error;
				r_density = density;
				r_curve = k;
				r_end = end;
			}
		}
	}
}

// INFERRED: Contrast about 0.5, then Brightness, then Saturation about Rec. 601 luma, then the grading cube, on the
// display value. Settle: BF3's colour correction shader read.
LookVec3 look_grade(const LookEnvState &p_state, const std::vector<uint8_t> &p_cube, const LookVec3 &p_display) {
	LookVec3 c{};
	for (size_t k = 0; k < 3; ++k) {
		c[k] = std::clamp(((p_display[k] - 0.5f) * p_state.contrast[k] + 0.5f) * p_state.brightness[k], 0.0f, 1.0f);
	}
	const float luma = c[0] * 0.299f + c[1] * 0.587f + c[2] * 0.114f;
	for (size_t k = 0; k < 3; ++k) {
		c[k] = std::clamp(luma + (c[k] - luma) * p_state.saturation[k], 0.0f, 1.0f);
	}
	const size_t n = kGradeLutSide;
	if (p_cube.size() != n * n * n * 4) {
		return c;
	}
	size_t lo[3], hi[3];
	float f[3];
	for (size_t a = 0; a < 3; ++a) {
		const float at = c[a] * float(n - 1);
		lo[a] = std::min(size_t(at), n - 1);
		hi[a] = std::min(lo[a] + 1, n - 1);
		f[a] = at - float(lo[a]);
	}
	LookVec3 out{};
	for (int corner = 0; corner < 8; ++corner) {
		const size_t r = (corner & 1) ? hi[0] : lo[0], g = (corner & 2) ? hi[1] : lo[1], b = (corner & 4) ? hi[2] : lo[2];
		const float w = ((corner & 1) ? f[0] : 1.0f - f[0]) * ((corner & 2) ? f[1] : 1.0f - f[1]) * ((corner & 4) ? f[2] : 1.0f - f[2]);
		const size_t at = ((b * n + g) * n + r) * 4;
		for (size_t k = 0; k < 3; ++k) {
			out[k] += w * float(p_cube[at + k]) / 255.0f;
		}
	}
	return out;
}

namespace {

void lut_touch(const LookEnvironment &p_env, size_t p_slot) {
	if (p_env.lut_used.size() != p_env.luts.size()) {
		p_env.lut_used.resize(p_env.luts.size(), 0);
	}
	if (p_slot < p_env.lut_used.size()) {
		p_env.lut_used[p_slot] = ++p_env.lut_clock;
	}
}

bool lut_cached(const LookEnvironment &p_env, const LookEnvState &p_state, int32_t p_index) {
	if (p_index < 0 || size_t(p_index) >= p_env.luts.size() || size_t(p_index) >= p_env.lut_keys.size()) {
		return false;
	}
	return !p_env.luts[size_t(p_index)].empty() && p_env.lut_keys[size_t(p_index)] == lut_key(p_state);
}

}

void look_lut_pin(const LookEnvironment &p_env, int32_t p_index) {
	p_env.lut_pinned = p_index >= 0 && size_t(p_index) < p_env.luts.size() ? p_index : -1;
}

// INFERRED: the consumer blends the grading pair cubes as a weighted average with weights round(w * 256), normalised
// by their sum; an empty list keeps the default (identity) grading texture. Settle: retail colour-cube blend shader read.
LookVec3 look_grade_state(const LookEnvironment &p_env, const LookEnvState &p_state, const LookVec3 &p_display) {
	LookVec3 c{};
	for (size_t k = 0; k < 3; ++k) {
		c[k] = std::clamp(((p_display[k] - 0.5f) * p_state.contrast[k] + 0.5f) * p_state.brightness[k], 0.0f, 1.0f);
	}
	const float luma = c[0] * 0.299f + c[1] * 0.587f + c[2] * 0.114f;
	for (size_t k = 0; k < 3; ++k) {
		c[k] = std::clamp(luma + (c[k] - luma) * p_state.saturation[k], 0.0f, 1.0f);
	}
	static const std::vector<uint8_t> kNoCube;
	const size_t count = std::min<size_t>(p_state.grade_pairs.size(), 8);
	const size_t n = kGradeLutSide;
	LookVec3 sum{};
	long long total = 0;
	for (size_t i = 0; i < count; ++i) {
		const LookGradePair &pair = p_state.grade_pairs[i];
		const long long q = std::llround(double(std::isfinite(pair.weight) ? pair.weight : 0.0f) * 256.0);
		const long long quantised = std::clamp<long long>(q, 0, 256);
		if (quantised <= 0) {
			continue;
		}
		const auto known = p_env.grade_cubes.find(pair.cube);
		const std::vector<uint8_t> &cube = known != p_env.grade_cubes.end() ? known->second : kNoCube;
		if (cube.size() != n * n * n * 4) {
			continue;
		}
		size_t lo[3], hi[3];
		float f[3];
		for (size_t a = 0; a < 3; ++a) {
			const float at = c[a] * float(n - 1);
			lo[a] = std::min(size_t(at), n - 1);
			hi[a] = std::min(lo[a] + 1, n - 1);
			f[a] = at - float(lo[a]);
		}
		for (int corner = 0; corner < 8; ++corner) {
			const size_t r = (corner & 1) ? hi[0] : lo[0], g = (corner & 2) ? hi[1] : lo[1],
						 b = (corner & 4) ? hi[2] : lo[2];
			const float weight = ((corner & 1) ? f[0] : 1.0f - f[0]) * ((corner & 2) ? f[1] : 1.0f - f[1]) *
					((corner & 4) ? f[2] : 1.0f - f[2]);
			const size_t at = ((b * n + g) * n + r) * 4;
			for (size_t k = 0; k < 3; ++k) {
				sum[k] += float(quantised) * weight * float(cube[at + k]) / 255.0f;
			}
		}
		total += quantised;
	}
	if (total <= 0) {
		return c;
	}
	LookVec3 out{};
	for (size_t k = 0; k < 3; ++k) {
		out[k] = sum[k] / float(total);
	}
	return out;
}

int32_t look_lut_index(const LookEnvironment &p_env, const LookEnvState &p_state) {
	if (!p_state.correction) {
		return -1;
	}
	const std::string key = lut_key(p_state);
	for (size_t i = 0; i < p_env.lut_keys.size() && i < p_env.luts.size(); ++i) {
		if (!p_env.luts[i].empty() && p_env.lut_keys[i] == key) {
			lut_touch(p_env, i);
			return int32_t(i);
		}
	}
	const size_t n = kGradeLutSide;
	std::vector<uint8_t> lut(n * n * n * 4);
	for (size_t b = 0; b < n; ++b) {
		for (size_t g = 0; g < n; ++g) {
			for (size_t r = 0; r < n; ++r) {
				const LookVec3 in = { (float(r) + 0.5f) / float(n), (float(g) + 0.5f) / float(n),
					(float(b) + 0.5f) / float(n) };
				const LookVec3 out = look_grade_state(p_env, p_state, in);
				const size_t at = ((b * n + g) * n + r) * 4;
				for (size_t k = 0; k < 3; ++k) {
					lut[at + k] = uint8_t(std::lround(std::clamp(out[k], 0.0f, 1.0f) * 255.0f));
				}
				lut[at + 3] = 255;
			}
		}
	}
	++p_env.lut_builds;
	if (p_env.luts.size() < kLookLutCacheCap) {
		const int32_t index = int32_t(p_env.luts.size());
		p_env.luts.push_back(std::move(lut));
		p_env.lut_keys.push_back(key);
		lut_touch(p_env, size_t(index));
		return index;
	}
	const size_t count = std::min(p_env.luts.size(), p_env.lut_keys.size());
	if (p_env.lut_used.size() != p_env.luts.size()) {
		p_env.lut_used.resize(p_env.luts.size(), 0);
	}
	size_t victim = count;
	uint64_t oldest = 0;
	for (size_t i = 0; i < count; ++i) {
		if (p_env.luts[i].empty()) {
			victim = i;
			break;
		}
		if (int32_t(i) == p_env.lut_pinned) {
			continue;
		}
		if (victim == count || p_env.lut_used[i] < oldest) {
			victim = i;
			oldest = p_env.lut_used[i];
		}
	}
	if (victim == count) {
		victim = 0;
	}
	p_env.luts[victim] = std::move(lut);
	p_env.lut_keys[victim] = key;
	lut_touch(p_env, victim);
	++p_env.lut_evictions;
	return int32_t(victim);
}

namespace {

std::optional<std::array<float, 4>> engine_global_of(
		const LookFrame &p_frame, const LookEnvState &p_state, std::string_view p_name) {
	if (p_name == "outdoorLightHemisphereDir") {
		const LookVec3 h = p_frame.hemisphere_direction;
		return std::array<float, 4>{ h[0], h[1], h[2], 0.0f };
	}
	if (p_name == "outdoorLightTopColor") {
		const LookVec3 top = p_frame.hemisphere_top;
		return std::array<float, 4>{ top[0], top[1], top[2], 0.0f };
	}
	if (p_name == "outdoorLightBottomColor") {
		const LookVec3 bottom = p_frame.hemisphere_bottom;
		return std::array<float, 4>{ bottom[0], bottom[1], bottom[2], 0.0f };
	}
	if (p_name == "outdoorLightDir") {
		const LookVec3 to_light = p_frame.sun_direction;
		return std::array<float, 4>{ -to_light[0], -to_light[1], -to_light[2], 0.0f };
	}
	// SOURCE: notes R17-EN-forward-params P3: the key colour is max(0, SunColor).
	// INFERRED: its lane w is 0. Settle: the blended SunColor slot's fourth lane (notes R17-EN-forward-params C5).
	if (p_name == "outdoorLightKeyColor") {
		return std::array<float, 4>{ std::max(0.0f, p_state.sun_color[0]), std::max(0.0f, p_state.sun_color[1]),
			std::max(0.0f, p_state.sun_color[2]), 0.0f };
	}
	// SOURCE: notes R17-EN-forward-params P3 and checker C4: the key colour max(0, SunColor) and hemisphere
	// visibility 1.
	if (p_name == "outdoorLightKeySpecularColorAndHemisphereVisibility") {
		return std::array<float, 4>{ std::max(0.0f, p_state.sun_color[0]), std::max(0.0f, p_state.sun_color[1]),
			std::max(0.0f, p_state.sun_color[2]), 1.0f };
	}
	// SOURCE: notes R18-EN-skyenvmap E3.3, E4.2 and R17-EN-forward-params C12: x is 1 / SkyEnvmap8BitTexScale,
	// computed as a double reciprocal, over a cube that stores the sky radiance x SkyEnvmap8BitTexScale.
	if (p_name == "outdoorLightSkyEnvmap8BitTexInvScale") {
		return std::array<float, 4>{ sky_envmap_inv_scale(p_state.sky_envmap_8bit_scale), 0.0f, 0.0f, 0.0f };
	}
	return std::nullopt;
}

}

std::optional<std::array<float, 4>> look_engine_global(const LookEnvState &p_state, std::string_view p_name) {
	return engine_global_of(look_frame_of(p_state), p_state, p_name);
}

std::vector<std::string> bind_look_engine_constants(LookMaterial &r_look, const LookEnvState &p_state) {
	std::vector<std::string> missing;
	if (!r_look.graph) {
		return missing;
	}
	const std::vector<ProgramConstant> &constants = r_look.graph->translated.constants;
	for (size_t c = 0; c < constants.size() && c < r_look.graph_constants.size(); ++c) {
		for (size_t lane = 0; lane < 4; ++lane) {
			const ProgramConstantLane &l = constants[c].lanes[lane];
			if (!l.engine) {
				continue;
			}
			const std::optional<std::array<float, 4>> value = look_engine_global(p_state, l.value);
			if (!value) {
				missing.push_back(l.value);
				continue;
			}
			r_look.graph_constants[c][lane] = (*value)[l.component & 3u];
		}
	}
	return missing;
}

std::string look_shader_param_global_name(std::string_view p_name) {
	const auto ident = [](char p_c) {
		return (p_c >= 'a' && p_c <= 'z') || (p_c >= 'A' && p_c <= 'Z') || (p_c >= '0' && p_c <= '9') || p_c == '_';
	};
	const bool valid = !p_name.empty() && !(p_name[0] >= '0' && p_name[0] <= '9') &&
			std::all_of(p_name.begin(), p_name.end(), ident);
	if (valid) {
		return std::string(p_name);
	}
	std::string out = "bf3_sp_";
	for (const char c : p_name) {
		out += ident(c) ? c : '_';
	}
	return out;
}

std::shared_ptr<LookShaderParamSource> LookShaderParamSource::shared() {
	static const std::shared_ptr<LookShaderParamSource> one = std::make_shared<LookShaderParamSource>();
	return one;
}

void LookShaderParamSource::set(std::vector<LookShaderParam> p_params, std::vector<std::string> p_names) {
	std::lock_guard lock(mutex_);
	params_ = std::move(p_params);
	names_ = std::move(p_names);
}

std::vector<LookShaderParam> LookShaderParamSource::params() const {
	std::lock_guard lock(mutex_);
	return params_;
}

bool LookShaderParamSource::declares(std::string_view p_name) const {
	std::lock_guard lock(mutex_);
	return std::any_of(names_.begin(), names_.end(),
			[&](const std::string &p_n) { return core::iequals_ascii(p_n, p_name); });}

std::optional<std::array<float, 4>> look_shader_param(const LookEnvState &p_state, std::string_view p_name) {
	for (const LookShaderParam &param : p_state.shader_params) {
		if (core::iequals_ascii(param.name, p_name)) {
			return param.value;
		}
	}
	return std::nullopt;
}

std::optional<std::array<float, 4>> look_shader_param(const LookFrame &p_frame, std::string_view p_name) {
	for (const LookShaderParam &param : p_frame.shader_params) {
		if (core::iequals_ascii(param.name, p_name)) {
			return param.value;
		}
	}
	return std::nullopt;
}

std::vector<std::string> look_shader_param_names(const LookEnvironment &p_env) {
	std::vector<std::string> out;
	const auto add = [&](const LookEnvState &p_state) {
		for (const LookShaderParam &param : p_state.shader_params) {
			if (std::find(out.begin(), out.end(), param.name) == out.end()) {
				out.push_back(param.name);
			}
		}
	};
	add(p_env.base);
	for (const LookArea &a : p_env.areas) {
		add(a.state);
	}
	for (const LookLogicEnvironment &l : p_env.logic) {
		add(l.state);
	}
	for (const LookEffectEnvironment &e : p_env.effects) {
		add(e.state);
	}
	return out;
}

namespace {

void read_logic_environments(const EbxResolver &p_db, const World &p_world, LookEnvironment &r_env) {
	for (const PlacedObject &object : p_world.objects) {
		if (!object.entity.is_a("LogicVisualEnvironmentEntityData")) {
			continue;
		}
		const std::optional<EbxInstance> blueprint = p_db.follow(object.entity.data(), "VisualEnvironment");
		const std::optional<EbxInstance> ve = blueprint ? p_db.follow(blueprint->data(), "Object") : std::nullopt;
		if (!ve) {
			continue;
		}
		const std::string name = partition_name(p_db, *blueprint);
		if (look_logic_index(r_env, name)) {
			continue;
		}
		if (r_env.logic.size() >= kMaxVisualEnvironments) {
			r_env.notes.push_back("more than " + std::to_string(kMaxVisualEnvironments) +
					" logic visual environments: the rest ignored");
			return;
		}
		LookLogicEnvironment l;
		l.name = name;
		const std::optional<EbxValue> priority = ve->get("Priority");
		l.priority = (priority ? priority->as_i64().value_or(0) : 0) + kLogicEnvironmentKey;
		size_t seen = 0, read = 0;
		for (const EbxInstance &c : p_db.follow_all(ve->data(), "Components")) {
			if (++seen > kMaxComponents) {
				break;
			}
			read += read_component(p_db, c, name, l.state) ? 1 : 0;
		}
		if (read > 0) {
			r_env.logic.push_back(std::move(l));
		}
	}
}

// SOURCE: notes R17-VE-blend R1 and its checker: an effect blueprint's VisualEnvironmentEffectEntityData carries a
// VisualEnvironmentBlueprint whose VE starts at visibility 0 and whose key is Priority + 10,000,000.
void add_effect_blueprint(const EbxResolver &p_db, const EbxPartition &p_partition, const std::string &p_source,
		LookEnvironment &r_env) {
	for (const EbxInstance &entity : p_partition.instances_of("VisualEnvironmentEffectEntityData")) {
		const std::optional<EbxInstance> blueprint = p_db.follow(entity.data(), "VisualEnvironment");
		const std::optional<EbxInstance> ve = blueprint ? p_db.follow(blueprint->data(), "Object") : std::nullopt;
		if (!ve) {
			r_env.notes.push_back(p_source + ": an effect VE blueprint does not resolve");
			continue;
		}
		const std::string name = partition_name(p_db, *blueprint);
		const bool known = std::any_of(r_env.effects.begin(), r_env.effects.end(),
				[&](const LookEffectEnvironment &p_e) { return p_e.name == name && p_e.source == p_source; });
		if (known) {
			continue;
		}
		if (r_env.effects.size() >= kMaxVisualEnvironments) {
			r_env.notes.push_back("more than " + std::to_string(kMaxVisualEnvironments) +
					" effect visual environments: the rest ignored");
			return;
		}
		LookEffectEnvironment e;
		e.name = name;
		e.source = p_source;
		const std::optional<EbxValue> priority = ve->get("Priority");
		e.priority = (priority ? priority->as_i64().value_or(0) : 0) + kLogicEnvironmentKey;
		size_t seen = 0, read = 0;
		for (const EbxInstance &c : p_db.follow_all(ve->data(), "Components")) {
			if (++seen > kMaxComponents) {
				break;
			}
			read += read_component(p_db, c, name, e.state) ? 1 : 0;
		}
		if (read > 0) {
			r_env.effects.push_back(std::move(e));
		}
	}
}

void read_effect_environments(const EbxResolver &p_db, const World &p_world, LookEnvironment &r_env) {
	size_t blueprints = 0;
	for (size_t i = 0; i < p_db.partition_count(); ++i) {
		const EbxPartition *partition = p_db.partition_at_index(i);
		if (partition == nullptr || !partition->primary().is_a("EffectBlueprint")) {
			continue;
		}
		++blueprints;
		const std::string source = to_lower_ascii(std::string(p_db.partition_name_at_index(i)));
		add_effect_blueprint(p_db, *partition, source, r_env);
	}
	if (blueprints > 0) {
		return;
	}
	for (const PlacedObject &object : p_world.objects) {
		if (object.kind != ObjectKind::Effect || !object.entity.is_a("EffectEntityData")) {
			continue;
		}
		add_effect_blueprint(p_db, object.entity.partition(), partition_name(p_db, object.entity), r_env);
	}
}

}

core::Result<LookEnvironment> read_look_environment(const EbxResolver &p_db, const World &p_world) {
	LookEnvironment env;
	read_logic_environments(p_db, p_world, env);
	read_effect_environments(p_db, p_world, env);
	const int32_t visibility_field = core::level::field_id("Visibility");
	const int32_t disable_event = core::level::field_id("Disable");
	const int32_t enable_event = core::level::field_id("Enable");
	std::vector<Ve> ves;
	for (const PlacedObject &object : p_world.objects) {
		if (object.kind != ObjectKind::VisualEnvironment || !object.reference || !object.entity.is_a("VisualEnvironmentEntityData")) {
			continue;
		}
		if (ves.size() >= kMaxVisualEnvironments) {
			env.notes.push_back("more than " + std::to_string(kMaxVisualEnvironments) + " visual environments: the rest ignored");
			break;
		}
		Ve ve;
		ve.object = &object;
		ve.reference = *object.reference;
		const std::optional<EbxValue> priority = ve.reference.get("Priority");
		ve.priority = priority ? priority->as_i64().value_or(0) : 0;
		ve.override_visibility = flag(ve.reference, "OverrideVisibility", false);
		ve.name = partition_name(p_db, object.entity);
		env.keys.push_back(LookEnvironmentKey{ ve.name, ve.priority, ve.override_visibility });
		const core::level::Connections &connections = p_world.scopes.connections(object.scope);
		for (const core::level::Connection &c : connections.property) {
			if (!(c.target == ve.reference) && !(c.target == object.entity)) {
				continue;
			}
			if (c.target_field != visibility_field) {
				continue;
			}
			if (c.target == ve.reference && c.source.is_a("AreaProximityEntityData")) {
				ve.proximity = c.source;
			} else {
				ve.logic = true;
			}
		}
		for (const core::level::Connection &c : connections.event) {
			if (c.target == ve.reference || c.target == object.entity) {
				++env.keys.back().events;
				env.keys.back().disable_events += c.target_field == disable_event ? 1u : 0u;
				env.keys.back().enable_events += c.target_field == enable_event ? 1u : 0u;
			}
		}
		ve.logic = ve.logic || env.keys.back().disable_events > 0 || env.keys.back().enable_events > 0;
		ves.push_back(std::move(ve));
	}
	if (ves.empty()) {
		env.notes.push_back("no placed visual environment");
		return env;
	}

	std::vector<LookArea> placed;
	for (const Ve &ve : ves) {
		LookArea area;
		if (ve.proximity) {
			std::optional<LookArea> shaped = area_shape(p_world, ve.object->scope, *ve.proximity);
			if (!shaped) {
				env.notes.push_back(ve.name + ": area without a polygon or box shape, ignored");
				continue;
			}
			area = std::move(*shaped);
		} else {
			// SOURCE: notes R17-VE-blend R1, R2 and its checker: every placed environment blends at its Visibility
			// clamped to [0, 1]; the blend never reads Enabled, so one that is off in the data blends like the rest.
			const std::optional<EbxValue> v = ve.object->entity.get("Visibility");
			const std::optional<float> f = v ? v->as_f32() : std::nullopt;
			area.everywhere = true;
			area.visibility = f && std::isfinite(*f) ? std::clamp(*f, 0.0f, 1.0f) : 1.0f;
			if (!ve.logic && !(area.visibility > kBlendSkip)) {
				env.notes.push_back(ve.name + ": Visibility 0 in the data and no logic feeds it, left out");
				continue;
			}
		}
		// SOURCE: notes R17-VE-blend R1, R3 and its checker: logic's Visibility properties and Enable / Disable events
		// reach the environment at run time, so it stays a live area.
		area.logic = ve.logic;
		area.name = ve.name;
		area.priority = ve.priority;
		area.override_visibility = ve.override_visibility;
		size_t seen = 0, read = 0;
		for (const EbxInstance &c : p_db.follow_all(ve.object->entity.data(), "Components")) {
			if (++seen > kMaxComponents) {
				break;
			}
			read += read_component(p_db, c, ve.name, area.state) ? 1 : 0;
		}
		if (read == 0) {
			env.notes.push_back(ve.name + ": no component the look reads, ignored");
			continue;
		}
		placed.push_back(std::move(area));
	}
	std::stable_sort(placed.begin(), placed.end(), [](const LookArea &a, const LookArea &b) {
		return blends_before(a.override_visibility, a.priority, b.override_visibility, b.priority);
	});
	size_t lead = 0;
	for (; lead < placed.size() && placed[lead].everywhere && !placed[lead].logic; ++lead) {
		blend_state(env.base, placed[lead].state, placed[lead].visibility);
		env.base.source += (env.base.source.empty() ? "" : " ") + placed[lead].state.source;
	}
	env.from_data = !placed.empty();
	env.areas.assign(
			std::make_move_iterator(placed.begin() + std::ptrdiff_t(lead)), std::make_move_iterator(placed.end()));
	return env;
}

void decode_look_textures(const core::LevelMount &p_mount, LookEnvironment &r_env) {
	std::map<std::string, std::optional<LookVec3>> horizons;
	const auto decode_cube = [&](const std::string &p_name) {
		if (p_name.empty() || r_env.grade_cubes.find(p_name) != r_env.grade_cubes.end()) {
			return;
		}
		std::string note;
		std::vector<uint8_t> bytes = grade_cube_of(p_mount, p_name, note);
		if (!note.empty()) {
			r_env.notes.push_back("grading " + note);
		}
		r_env.grade_cubes.emplace(p_name, std::move(bytes));
	};
	const auto decode = [&](LookEnvState &r_state) {
		if (r_state.sky && !r_state.panorama.empty()) {
			auto found = horizons.find(r_state.panorama);
			if (found == horizons.end()) {
				std::string note;
				found = horizons.emplace(r_state.panorama, horizon_of(p_mount, r_state.panorama, note)).first;
				if (!note.empty()) {
					r_env.notes.push_back("horizon " + note);
				}
			}
			if (found->second) {
				r_state.horizon = *found->second;
				r_state.horizon_decoded = true;
			}
		}
		if (!r_state.correction) {
			return;
		}
		decode_cube(r_state.grade_cube);
		for (const LookGradePair &pair : r_state.grade_pairs) {
			decode_cube(pair.cube);
		}
		r_state.lut = look_lut_index(r_env, r_state);
	};
	decode(r_env.base);
	for (LookArea &a : r_env.areas) {
		decode(a.state);
	}
	for (LookLogicEnvironment &l : r_env.logic) {
		decode(l.state);
	}
	for (LookEffectEnvironment &e : r_env.effects) {
		decode(e.state);
	}
	const auto grain_size = [&](const std::string &p_name) {
		if (p_name.empty() || look_texture_size(r_env, p_name)) {
			return;
		}
		core::Result<core::res::LoadedTexture> t = core::res::load_texture(p_mount, p_name);
		if (!t) {
			r_env.notes.push_back("film grain " + p_name + ": " + t.error().message);
			return;
		}
		r_env.texture_sizes.emplace_back(p_name, std::array<uint32_t, 2>{ t->texture.width, t->texture.height });
	};
	grain_size(std::string(kGlobalFilmGrainTexture));
	grain_size(r_env.base.post.grain_texture);
	for (const LookArea &a : r_env.areas) {
		grain_size(a.state.post.grain_texture);
	}
	for (const LookLogicEnvironment &l : r_env.logic) {
		grain_size(l.state.post.grain_texture);
	}
	for (const LookEffectEnvironment &e : r_env.effects) {
		grain_size(e.state.post.grain_texture);
	}
}

std::optional<std::array<uint32_t, 2>> look_texture_size(const LookEnvironment &p_env, std::string_view p_name) {
	for (const auto &[name, size] : p_env.texture_sizes) {
		if (name == p_name) {
			return size;
		}
	}
	return std::nullopt;
}

// SOURCE: notes R17-VE-blend R5 and its checker: an area weighs max(0, 1 - d / ProximityDistance), d the camera's
// distance to its box or polygon, 0 inside.
float look_area_weight(const LookArea &p_area, const LookVec3 &p_position) {
	if (p_area.everywhere) {
		return p_area.visibility;
	}
	return core::level::area_fade(
			core::level::AreaFadeCurve::LinearAmplitude, p_area.volume.distance(p_position), p_area.fade);
}

// INFERRED: a sky box light's Size is its cap's half-angle in radians, falling linearly in the cosine to the edge.
// Settle: Enlighten's sky box shader read.
float look_lobe_weight(const LookSkyLobe &p_lobe, const LookVec3 &p_direction) {
	if (!(p_lobe.size > 0.0f)) {
		return 0.0f;
	}
	const float c = p_lobe.axis[0] * p_direction[0] + p_lobe.axis[1] * p_direction[1] + p_lobe.axis[2] * p_direction[2];
	const float edge = std::cos(p_lobe.size);
	return std::clamp((c - edge) / std::fmax(1.0f - edge, kLobeMinWidth), 0.0f, 1.0f);
}

float look_lobe_mean(const LookSkyLobe &p_lobe) {
	return p_lobe.size > 0.0f ? (1.0f - std::cos(p_lobe.size)) * 0.25f : 0.0f;
}

// SOURCE: notes R5-VG1 4 and its checker: up rotated by q v conj(q), q = (sin(h) a, cos(h)), a = (cos X cos Y, 0,
// -sin X cos Y) unnormalised, h = SkyLightAngleFactor x pi/4; the result is not renormalised.
LookVec3 look_hemisphere_direction(float p_sun_rotation_x, float p_sun_rotation_y, float p_sky_light_angle_factor) {
	const float x = p_sun_rotation_x * kPi / 180.0f, y = p_sun_rotation_y * kPi / 180.0f;
	const float h = p_sky_light_angle_factor * kPi * 0.25f;
	const LookVec3 u{ std::sin(h) * std::cos(x) * std::cos(y), 0.0f, -std::sin(h) * std::sin(x) * std::cos(y) };
	const float w = std::cos(h);
	const LookVec3 up{ 0.0f, 1.0f, 0.0f };
	const float u_dot_v = u[1];
	const LookVec3 u_cross_v{ -u[2], 0.0f, u[0] };
	const float scale = w * w - (u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
	LookVec3 out{};
	for (size_t c = 0; c < 3; ++c) {
		out[c] = scale * up[c] + 2.0f * u_dot_v * u[c] + 2.0f * w * u_cross_v[c];
	}
	return out;
}

// SOURCE: notes R15-EN-surfaces S10 and its checker C11: the skyVis light pass reads no hemisphere direction, top or
// bottom colour, so its ambient is target 3 alone; the other variant is R5-VG1 rule 7's hemisphere.
LightPassHemisphere light_pass_hemisphere_of(const LookFrame &p_frame, bool p_sky_visibility_pass) {
	LightPassHemisphere out;
	out.direction = p_frame.hemisphere_direction;
	if (!p_sky_visibility_pass) {
		out.top = p_frame.hemisphere_top;
		out.bottom = p_frame.hemisphere_bottom;
	}
	return out;
}

// SOURCE: notes R18-VE-bloom-pyramid P1/P3 and its checker: BloomEnable true, six levels from level 0, each holding
// the scene x 1 / 6 before the additive ONE/ONE combine; ForceBloomScale is (-1, -1, -1), no override.
LookGlow look_glow(const LookFrame &p_frame) {
	LookGlow out;
	const LookVec3 &s = p_frame.bloom;
	const bool finite_scale = std::isfinite(s[0]) && std::isfinite(s[1]) && std::isfinite(s[2]);
	out.on = finite_scale && s[0] * s[0] + s[1] * s[1] + s[2] * s[2] > 0.0f;
	if (!out.on) {
		return out;
	}
	const float peak = std::fmax(max3(s), 0.0f);
	out.intensity = peak;
	out.tint = peak > 0.0f
			? LookVec3{ std::fmax(s[0], 0.0f) / peak, std::fmax(s[1], 0.0f) / peak, std::fmax(s[2], 0.0f) / peak }
			: LookVec3{};
	for (size_t level = 0; level < kBloomPyramidLevels; ++level) {
		out.levels[level] = 1.0f / float(kBloomPyramidLevels);
	}
	return out;
}

std::string look_world_view_mode_name(int32_t p_view_mode) {
	switch (p_view_mode) {
	case 0: return "Default";
	case 1: return "RawLinear";
	case 2: return "RawLinearAlpha";
	case 3: return "Diffuse";
	case 4: return "Specular";
	case 5: return "Emissive";
	case 6: return "Normal";
	case 7: return "Smoothness";
	case 8: return "Material";
	case 9: return "Light";
	case 10: return "LightDiffuse";
	case 11: return "LightSpecular";
	case 12: return "LightIndirect";
	case 13: return "LightTranslucency";
	case 14: return "LightOverdraw";
	case 15: return "SkyVisibility";
	case 16: return "SkyVisibilityRaw";
	case 17: return "Overdraw";
	case 18: return "DynamicAO";
	case 19: return "Occluders";
	case 20: return "RadiosityLightMaps";
	case 21: return "RadiosityDiffuseColor";
	case 22: return "RadiosityTargetUV";
	case 23: return "VelocityVector";
	case 24: return "DistortionVector";
	default: return "Unlisted";
	}
}

LookViewFeatures look_view_features(const LookGlobalPostProcessSettings &p_post, const LookWorldRenderSettings &p_world,
		bool p_post_manager, bool p_view_ao_capable, bool p_dynamic_ao_component_enable) {
	LookViewFeatures out;
	out.method = p_post.dynamic_ao_method;
	// INFERRED: the blended DynamicAO Enable (p_dynamic_ao_component_enable) extends the base gate, whose view
	// AO-capable flag arrives from callers (notes R18-VE-ao A1.3). Settle: the gate call site and blended gate read.
	const bool base_ao = p_post_manager && p_post.dynamic_ao_enable && p_view_ao_capable &&
			p_world.override_dynamic_ao && p_dynamic_ao_component_enable;
	const int32_t mode = p_world.view_mode;
	const auto clear_mode_scene_flags = [&out]() {
		out.draw_transparent = false;
		out.draw_transparent_decal = false;
		out.half_res_enable = false;
		out.light_pass = false;
		out.shadowmaps_enable = false;
		out.dynamic_envmap = false;
		out.planar_reflection = false;
		out.z_pass_enable = false;
		out.foreground_transparent = false;
		out.emissive_enable = false;
		out.sky_enable = false;
	};
	if (mode == 18) {
		clear_mode_scene_flags();
		out.ao = p_post.dynamic_ao_enable;
		out.render_scene = out.ao;
		out.ao_multiply_scene = false;
	} else if (mode == 20 || mode == 21 || mode == 22) {
		clear_mode_scene_flags();
		out.ao = false;
		out.render_scene = false;
		out.ao_multiply_scene = true;
	} else if (mode == 17) {
		out.ao = false;
	} else if (mode >= 9 && mode <= 13) {
		out.ao = base_ao;
		out.draw_transparent = false;
		out.emissive_enable = false;
		out.foreground_transparent = false;
		out.sky_enable = false;
		if (mode == 12) {
			out.shadowmaps_enable = false;
		}
	} else if (mode == 5) {
		out.ao = false;
		out.draw_transparent = false;
		out.draw_transparent_decal = false;
		out.half_res_enable = false;
		out.light_pass = false;
		out.shadowmaps_enable = false;
		out.dynamic_envmap = false;
		out.planar_reflection = false;
	} else if (mode == 3 || mode == 4 || mode == 6 || mode == 7) {
		out.ao = false;
	} else {
		out.ao = base_ao;
		if (p_world.gbuffer_layout == 1) {
			out.emissive_enable = false;
		}
	}
	return out;
}

// SOURCE: notes R18-VE-ao A1/A2/A3 and their checkers: parameters come from the blended DynamicAO block and the
// GlobalPostProcessSettings defaults; method 0 SSAO gated by SsaoFade > 0, method 1 HBAO, mode 18 no multiply.
LookAo look_ao(const LookFrame &p_frame, const LookGlobalPostProcessSettings &p_post,
		const LookWorldRenderSettings &p_world, bool p_post_manager, bool p_view_ao_capable) {
	LookAo out;
	const LookDynamicAo &a = p_frame.dynamic_ao;
	const LookViewFeatures gate =
			look_view_features(p_post, p_world, p_post_manager, p_view_ao_capable, a.enable);
	const bool finite_block = std::isfinite(a.hbao_radius) && std::isfinite(a.hbao_attenuation) &&
			std::isfinite(a.hbao_angle_bias) && std::isfinite(a.hbao_power) && std::isfinite(a.hbao_contrast) &&
			std::isfinite(a.hbao_footprint) && std::isfinite(a.ssao_fade) && std::isfinite(a.ssao_radius) &&
			std::isfinite(a.ssao_max_distance_inner) && std::isfinite(a.ssao_max_distance_outer);
	out.method = p_post.dynamic_ao_method;
	out.multiply_scene = gate.ao_multiply_scene;
	out.on = gate.ao && finite_block &&
			(out.method == kDynamicAOMethodHbao ? a.hbao_radius > 0.0f : true);
	out.hbao = gate.ao && finite_block && out.method == kDynamicAOMethodHbao && a.hbao_radius > 0.0f;
	out.ssao_compute = gate.ao && finite_block && out.method == kDynamicAOMethodSsao && a.ssao_fade > 0.0f;
	out.ssao_apply = out.ssao_compute;
	out.radius = a.hbao_radius;
	out.attenuation = a.hbao_attenuation;
	out.angle_bias = a.hbao_angle_bias;
	out.power = a.hbao_power;
	out.contrast = a.hbao_contrast;
	out.footprint = std::fmin(a.hbao_footprint, p_post.hbao_max_footprint_radius);
	out.directions = uint32_t(std::max(p_post.hbao_dir_count, 0.0f));
	out.steps = uint32_t(std::max(p_post.hbao_step_count, 0.0f));
	out.random_width = uint32_t(std::max(p_post.hbao_random_texture_width, 1));
	out.quality = p_post.hbao_quality;
	out.step_count = p_post.hbao_step_count;
	out.dir_count = p_post.hbao_dir_count;
	out.vectorized = p_post.hbao_vectorized_enable;
	out.half_res = p_post.hbao_half_res_enable;
	out.half_res_depth = p_post.hbao_half_res_depth_enable;
	out.bilateral_blur = p_post.hbao_bilateral_blur_enable;
	out.blur_radius = p_post.hbao_bilateral_blur_radius;
	out.blur_sharpness = p_post.hbao_bilateral_blur_sharpness;
	out.temporal = p_post.hbao_temporal_filter_enable;
	out.temporal_threshold = p_post.hbao_temporal_filter_threshold;
	out.temporal_threshold2 = p_post.hbao_temporal_filter_threshold2;
	out.temporal_max_frames = p_post.hbao_temporal_filter_max_num_frames;
	out.temporal_debug_mode = p_post.hbao_temporal_filter_debug_mode;
	out.gaussian_blur = p_post.hbao_gaussian_blur_enable;
	out.gaussian_blur_half_res = p_post.hbao_gaussian_blur_half_res_enable;
	out.gaussian_blur_size = p_post.hbao_gaussian_blur_size;
	out.ssao_fade = a.ssao_fade;
	out.ssao_radius = a.ssao_radius;
	out.ssao_max_distance_inner = a.ssao_max_distance_inner;
	out.ssao_max_distance_outer = a.ssao_max_distance_outer;
	return out;
}

std::vector<LookAoFramePass> look_ao_frame_passes(const LookAo &p_ao, bool p_shared_depth_prepass_needed) {
	std::vector<LookAoFramePass> out;
	if (p_shared_depth_prepass_needed || (p_ao.on && p_ao.method == kDynamicAOMethodSsao)) {
		out.push_back(LookAoFramePass::SharedDepthPrepass);
	}
	if (p_ao.ssao_compute) {
		out.push_back(LookAoFramePass::SsaoCompute);
	}
	out.push_back(LookAoFramePass::LightPass);
	if (p_ao.hbao) {
		out.push_back(LookAoFramePass::HbaoApply);
	}
	if (p_ao.ssao_apply) {
		out.push_back(LookAoFramePass::SsaoApply);
	}
	return out;
}

// SOURCE: notes R18-EN-clouds C1.3 and its checker: S = 1 / a, O.x = fmod(c.x + v.x t + 0.5 a, a) / a, O.y =
// fmod(c.z + v.y t + 0.5 a, a) / a, with a = CloudShadowSize, v = CloudShadowSpeed and t the frame time in seconds.
std::array<float, 3> look_cloud_offset_scale(
		float p_size, const std::array<float, 2> &p_speed, const LookVec3 &p_camera, double p_time) {
	const double a = double(p_size);
	const float scale = float(1.0 / a);
	const double ox = std::fmod(double(p_camera[0]) + double(p_speed[0]) * p_time + 0.5 * a, a);
	const double oy = std::fmod(double(p_camera[2]) + double(p_speed[1]) * p_time + 0.5 * a, a);
	return { float(ox) * scale, float(oy) * scale, scale };
}

// SOURCE: notes R18-EN-clouds C1.4 and its checker: uv = ((P.x + L.x H) S + O.x, (P.z + L.z H) S + O.y), H = P.y +
// camera.y, P the camera-relative world position and L the light direction toward the sun.
std::array<float, 2> look_cloud_shadow_uv(
		const LookVec3 &p_position, float p_camera_y, const LookVec3 &p_light, const LookCloudPass &p_pass) {
	const float h = p_position[1] + p_camera_y;
	const float s = p_pass.offset_scale[2];
	return { (p_position[0] + p_light[0] * h) * s + p_pass.offset_scale[0],
		(p_position[2] + p_light[2] * h) * s + p_pass.offset_scale[1] };
}

// SOURCE: notes R18-EN-clouds C1.2, C1.3 and its checker: the cloud variant runs iff WorldRenderSettings.CloudShadowEnable
// (constructor default true, no data instance), the blended CloudShadowEnable and a cloud-shadow texture.
LookCloudPass look_cloud_pass(const LookFrame &p_frame, const LookVec3 &p_camera, double p_time) {
	LookCloudPass out;
	const LookCloudShadow &c = p_frame.cloud_shadow;
	// WHY: a zero or negative CloudShadowSize has no 1 / size scale to project the texture with.
	out.on = c.enable && !c.texture.empty() && std::isfinite(c.size) && c.size > 0.0f && std::isfinite(c.coverage) &&
			std::isfinite(c.exponent);
	if (!out.on) {
		return out;
	}
	out.texture = c.texture;
	out.offset_scale = look_cloud_offset_scale(c.size, c.speed, p_camera, p_time);
	out.coverage_exponent = { 1.0f - c.coverage, c.exponent };
	out.light = scaled(p_frame.sun_direction, -1.0f);
	return out;
}

// SOURCE: notes R18-EN-clouds C1 and its checker: s = saturate(texel + 1 - CloudShadowCoverage)^CloudShadowExponent.
float look_cloud_factor(float p_texel, float p_coverage, float p_exponent) {
	return std::pow(std::clamp(p_texel + (1.0f - p_coverage), 0.0f, 1.0f), p_exponent);
}

// SOURCE: notes R18-EN-clouds C2.2-C2.4 and its checker: M = R(Rotation) T(Speed t) R(WindDirection) S(s) with
// s = TileFactor / Altitude; angles convert degrees to radians as float(double(deg) x double(pi) / 180).
std::array<float, 2> look_cloud_layer_uv(const LookCloudLayer &p_layer, float p_wind_direction, double p_time,
		float p_hit_x, float p_hit_z) {
	const double pi = double(kPi);
	const float rot = float(double(p_layer.rotation) * pi / 180.0);
	const float wind = float(double(p_wind_direction) * pi / 180.0);
	const float s = p_layer.altitude != 0.0f ? float(double(p_layer.tile) / double(p_layer.altitude)) : 0.0f;
	const float cr = std::cos(rot), sr = std::sin(rot), cw = std::cos(wind), sw = std::sin(wind);
	const float x = p_hit_x * s, z = p_hit_z * s;
	const float wx = cw * x + sw * z, wz = -sw * x + cw * z;
	const float tx = wx + float(double(p_layer.speed) * p_time), tz = wz;
	return { cr * tx + sr * tz, -sr * tx + cr * tz };
}

// INFERRED: the UV ranges pack as (MaxX - MinX, MinX, MaxY - MinY, MinY) so saturate(a * x + y) spans [MinX, MaxX]
// and saturate(b * z + w) spans [MinY, MaxY]. Settle: the UVRanges order (notes R18-EN-clouds Not found).
std::array<float, 4> look_sky_uv_ranges(float p_min_x, float p_max_x, float p_min_y, float p_max_y) {
	return { p_max_x - p_min_x, p_min_x, p_max_y - p_min_y, p_min_y };
}

// SOURCE: notes R18-EN-clouds C3.1 and its checker: gradient at (azimuth + PanoramicRotation, 1 - acos LUT) with no
// UV ranges or tile factor; panorama and mask at the panoramic UV with the doubled elevation input.
std::array<float, 2> look_sky_gradient_uv(float p_azimuth, float p_rotation, float p_acos_lut) {
	const float u = p_azimuth + p_rotation;
	return { u - std::floor(u), 1.0f - p_acos_lut };
}

// INFERRED: the azimuth input is fract(-atan(d.x, d.z) / TAU) as the earlier reader mapped it. Settle: the azimuth
// remap constant (notes R18-EN-clouds Not found).
std::array<float, 2> look_sky_panorama_uv(float p_azimuth, float p_acos_lut, float p_rotation, float p_tile_factor,
		const std::array<float, 4> &p_uv_ranges) {
	const float b = std::clamp(2.0f * (1.0f - p_acos_lut), 0.0f, 1.0f);
	const float u =
			(std::clamp(p_azimuth * p_uv_ranges[0] + p_uv_ranges[1], 0.0f, 1.0f) + p_rotation) * p_tile_factor;
	const float v = 1.0f - std::clamp(b * p_uv_ranges[2] + p_uv_ranges[3], 0.0f, 1.0f);
	return { u, v };
}

// SOURCE: notes R17-VE-sky-clouds S1, S2 and R18-EN-clouds C2.7, C3.1 with their checkers: a sun disc iff SunSize
// and SunScale != 0; layer k iff its texture is set and AlphaMul != 0, a lone layer 2 in slot 0 with its values.
LookSkyPass look_sky_pass(const LookFrame &p_frame) {
	LookSkyPass out;
	const LookSkyClouds &c = p_frame.sky_clouds;
	out.sun = c.sun_size != 0.0f && c.sun_scale != 0.0f && std::isfinite(c.sun_size) && std::isfinite(c.sun_scale);
	out.sun_color = { std::max(0.0f, p_frame.sun_key[0] * c.sun_scale),
		std::max(0.0f, p_frame.sun_key[1] * c.sun_scale), std::max(0.0f, p_frame.sun_key[2] * c.sun_scale) };
	out.sun_size = c.sun_size;
	out.sun_axis = scaled(p_frame.sun_direction, -1.0f);
	for (const LookCloudLayer &layer : c.layers) {
		// WHY: the layer is placed on a shell Altitude above the earth's radius, which needs a positive Altitude.
		if (!layer.texture.empty() && layer.alpha_mul != 0.0f && layer.altitude > 0.0f) {
			out.slots[out.layers++] = layer;
		}
	}
	out.cloud_sun_color = c.sun_color;
	out.mask = c.mask;
	out.wind_direction = p_frame.wind_direction;
	out.uv_ranges = look_sky_uv_ranges(p_frame.uv_min_x, p_frame.uv_max_x, p_frame.uv_min_y, p_frame.uv_max_y);
	out.tile_factor = p_frame.panoramic_tile;
	return out;
}

// SOURCE: notes R17-VE-sky-clouds S3 b and its checker: g = 1 - SunSize, phase = min(1, (1 - g^2)^2 / (4 pi
// saturate(1 + g^2 - 2 g c)^1.5)), c the cosine to the sun.
float look_sun_phase(float p_sun_size, float p_cos) {
	const float g = 1.0f - p_sun_size;
	const float base = std::clamp(1.0f + g * g - 2.0f * g * p_cos, 0.0f, 1.0f);
	const float top = std::max(0.0f, 1.0f - g * g);
	const float below = 4.0f * kPi * std::pow(base, 1.5f);
	return below > 0.0f ? std::min(1.0f, top * top / below) : 1.0f;
}

// SOURCE: notes R17-VE-sky-clouds S3 c and its checker: the shell at Altitude above a 6,371,000 m sphere, the viewer
// on its surface: t = sqrt(R^2 u^2 + (R + h)^2 - R^2) - R u, u the view's up component.
float look_cloud_shell(float p_altitude, float p_up) {
	const double r = kSkyEarthRadius, h = p_altitude, u = p_up;
	return float(std::sqrt(r * r * u * u + (r + h) * (r + h) - r * r) - r * u);
}

// SOURCE: notes R17-VE-sky-clouds S3 c and its checker: p = saturate(0.5 c + 0.5), L = exp(I p^P) - 1.
float look_cloud_light(float p_intensity, float p_power, float p_cos) {
	const float p = std::clamp(0.5f * p_cos + 0.5f, 0.0f, 1.0f);
	return std::exp(p_intensity * std::pow(p, p_power)) - 1.0f;
}

// SOURCE: notes R17-VE-post P1 and the R17-VE-bloom-ao checker: with the blended Vignette Enable set, vignetteParams =
// (Scale.x, Scale.y, Exponent) and vignetteColor = (Color, Opacity); ForceVignette* are -1, no override.
// SOURCE: notes R17-VE-post P2 checker: grain from the VE FilmGrain block when its Enable is set, else from
// GlobalPostProcessSettings (FilmGrainEnable true, TextureScale (1, 1), ColorScale 0.005, RandomEnable false).
// INFERRED: the colour scale's (1 - b) takes b = saturate(Dof BlurAdd). Settle: the name mapping (P2 checker).
LookPost look_post(const LookFrame &p_frame) {
	LookPost out;
	const LookPostBlocks &b = p_frame.post;
	out.vignette = b.vignette;
	out.vignette_params = { b.vignette_scale[0], b.vignette_scale[1], b.vignette_exponent };
	out.vignette_color = { b.vignette_color[0], b.vignette_color[1], b.vignette_color[2], b.vignette_opacity };
	const float keep = 1.0f - std::clamp(b.dof_blur_add, 0.0f, 1.0f);
	if (b.grain) {
		out.grain_texture = b.grain_texture;
		out.grain_texture_scale = b.grain_texture_scale;
		out.grain_color = scaled(b.grain_color, keep);
		out.grain_random = b.grain_random;
		out.grain_linear = b.grain_linear;
	} else {
		out.grain_texture = std::string(kGlobalFilmGrainTexture);
		out.grain_texture_scale = { 1.0f, 1.0f };
		out.grain_color = scaled(LookVec3{ kGlobalGrainColor, kGlobalGrainColor, kGlobalGrainColor }, keep);
	}
	out.grain = !out.grain_texture.empty();
	return out;
}

// SOURCE: notes R17-VE-post P1 and its checker: r = (uv - 0.5) x params.xy, w = (r . r)^params.z x color.w,
// m = 1 + w (color.rgb - 1), w not clamped.
LookVec3 look_vignette(const LookPost &p_post, float p_u, float p_v) {
	if (!p_post.vignette) {
		return { 1.0f, 1.0f, 1.0f };
	}
	const float x = (p_u - 0.5f) * p_post.vignette_params[0], y = (p_v - 0.5f) * p_post.vignette_params[1];
	const float w = std::pow(x * x + y * y, p_post.vignette_params[2]) * p_post.vignette_color[3];
	return { 1.0f + w * (p_post.vignette_color[0] - 1.0f), 1.0f + w * (p_post.vignette_color[1] - 1.0f),
		1.0f + w * (p_post.vignette_color[2] - 1.0f) };
}

LookScreenPass look_screen_effect(const LookFrame &p_frame) {
	LookScreenPass out;
	const LookScreenEffect &s = p_frame.screen_effect;
	out.on = p_frame.screen && !s.shader.empty() && std::isfinite(s.visibility) && s.visibility > kBlendSkip;
	if (!out.on) {
		return out;
	}
	out.shader = s.shader;
	out.frame_type = s.frame_type;
	out.frame_width = std::clamp(s.frame_width, 0.0f, 1.0f);
	out.outer_opacity = s.outer_opacity;
	out.inner_opacity = s.inner_opacity;
	// SOURCE: notes R17-VE-post TV5 and the checker: Angle / 360 is converted to turns and rounded to quarter turns
	// (90 degrees is one quarter turn, 44 degrees rounds to none); the rotation wraps every four.
	const float quarter = std::isfinite(s.angle) ? s.angle / 90.0f : 0.0f;
	int32_t turns = int32_t(std::lround(quarter)) % 4;
	if (turns < 0) {
		turns += 4;
	}
	out.quarter_turns = turns;
	out.params = s.params;
	out.position = s.position;
	out.visibility = s.visibility;
	return out;
}

std::vector<LookScreenQuad> look_screen_effect_quads(const LookScreenPass &p_pass) {
	std::vector<LookScreenQuad> out;
	const float angle = float(p_pass.quarter_turns) * kPi * 0.5f;
	const float cs = std::cos(angle), sn = std::sin(angle);
	const auto make = [&](std::array<std::array<float, 2>, 4> p_clip, std::array<float, 4> p_opacity) {
		LookScreenQuad q;
		for (size_t k = 0; k < 4; ++k) {
			q.uv[k] = { p_clip[k][0] * 0.5f + 0.5f, 0.5f - p_clip[k][1] * 0.5f };
			q.clip[k] = { p_clip[k][0] * cs - p_clip[k][1] * sn, p_clip[k][0] * sn + p_clip[k][1] * cs };
			q.opacity[k] = p_opacity[k];
		}
		out.push_back(q);
	};
	if (p_pass.frame_type == 2) {
		// INFERRED: a SingleSquareFramePart is one full-screen quad using the outer opacity. Settle: a retail square
		// frame effect captured.
		make({ { { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f } } },
				{ p_pass.outer_opacity, p_pass.outer_opacity, p_pass.outer_opacity, p_pass.outer_opacity });
		return out;
	}
	const float i = 1.0f - p_pass.frame_width;
	const float in = p_pass.inner_opacity, o = p_pass.outer_opacity;
	make({ { { -i, i }, { i, i }, { 1.0f, 1.0f }, { -1.0f, 1.0f } } }, { in, in, o, o });
	make({ { { -i, -i }, { i, -i }, { 1.0f, -1.0f }, { -1.0f, -1.0f } } }, { in, in, o, o });
	make({ { { -i, -i }, { -i, i }, { -1.0f, 1.0f }, { -1.0f, -1.0f } } }, { in, in, o, o });
	make({ { { i, -i }, { i, i }, { 1.0f, 1.0f }, { 1.0f, -1.0f } } }, { in, in, o, o });
	make({ { { -i, i }, { -i, 1.0f }, { -1.0f, 1.0f }, { -1.0f, i } } }, { in, o, o, o });
	make({ { { i, i }, { i, 1.0f }, { 1.0f, 1.0f }, { 1.0f, i } } }, { in, o, o, o });
	make({ { { -i, -i }, { -i, -1.0f }, { -1.0f, -1.0f }, { -1.0f, -i } } }, { in, o, o, o });
	make({ { { i, -i }, { i, -1.0f }, { 1.0f, -1.0f }, { 1.0f, -i } } }, { in, o, o, o });
	return out;
}

LookFrame look_frame_of(const LookEnvState &p_s) {
	LookFrame f;
	const auto toward = [](float p_rotation_x, float p_rotation_y) {
		const float az = p_rotation_x * kPi / 180.0f, el = p_rotation_y * kPi / 180.0f;
		return LookVec3{ std::sin(az) * std::cos(el), std::sin(el), std::cos(az) * std::cos(el) };
	};
	const float rotation_y = std::clamp(p_s.sun_rotation_y, 0.0f, kSunRotationYMax);
	const float el = rotation_y * kPi / 180.0f;
	const LookVec3 to_sun = toward(p_s.sun_rotation_x, rotation_y);
	f.sun_direction = { -to_sun[0], -to_sun[1], -to_sun[2] };
	if (p_s.enlighten) {
		f.sun_lobe = { to_sun, p_s.skybox_sun, p_s.skybox_sun_size };
		f.back_lobe = { toward(p_s.back_rotation_x, p_s.back_rotation_y), p_s.skybox_back, p_s.skybox_back_size };
	}
	// INFERRED: SunColor's peak is the light's energy, as Godot draws albedo x energy x N.L like BF3's Lambert without
	// 1 / pi. Settle: a retail frame against ours at one exposure.
	const float peak = max3(p_s.sun_color);
	if (peak > 1e-6f) {
		f.sun_color = scaled(p_s.sun_color, 1.0f / peak);
		f.sun_energy = peak;
	} else {
		f.sun_color = { 1.0f, 1.0f, 1.0f };
		f.sun_energy = 0.0f;
	}
	f.sun_specular_scale = p_s.sun_specular_scale;
	f.outdoor_light = p_s.light;
	f.sun_shadow_height_scale = p_s.sun_shadow_height_scale;
	// SOURCE: notes R5-VG1 3, 5 and 7: the translucency add's multiplier is keyColor x TranslucencyAmbient, keyColor
	// = max(0, SunColor) per channel.
	const LookVec3 key{ std::max(0.0f, p_s.sun_color[0]), std::max(0.0f, p_s.sun_color[1]),
		std::max(0.0f, p_s.sun_color[2]) };
	f.translucency = p_s.light ? scaled(key, p_s.translucency_ambient) : LookVec3{};
	// SOURCE: notes R5-VG1 1, 4 and its checker: top SkyColor, bottom GroundColor, zero without the outdoor light, as
	// WorldRenderSettings.OutdoorSkyLightEnable is on by default and no level data overrides it.
	f.hemisphere_top = p_s.light ? p_s.outdoor_sky : LookVec3{};
	f.hemisphere_bottom = p_s.light ? p_s.outdoor_ground : LookVec3{};
	f.hemisphere_direction = look_hemisphere_direction(p_s.sun_rotation_x, rotation_y, p_s.sky_light_angle_factor);
	// STAND-IN: the ambient is an unoccluded hemisphere, the sky box's (else OutdoorLight's, then counted twice in the
	// hemisphere light pass) sky and ground colours, mean at the horizon. Settle: Enlighten's data decoded.
	const LookVec3 sky = p_s.enlighten && max3(p_s.sky_color) > 1e-6f ? p_s.sky_color : p_s.outdoor_sky;
	const LookVec3 ground = p_s.enlighten && max3(p_s.ground_color) > 1e-6f ? p_s.ground_color : p_s.outdoor_ground;
	f.ambient_up = sky;
	f.ambient_horizon = scaled(added(sky, ground), 0.5f);
	f.ambient_down = ground;
	f.sky_brightness = p_s.sky_brightness;
	f.sky_rotation = p_s.sky_rotation;
	f.uv_min_x = p_s.uv_min_x;
	f.uv_max_x = p_s.uv_max_x;
	f.uv_min_y = p_s.uv_min_y;
	f.uv_max_y = p_s.uv_max_y;
	f.panoramic_tile = p_s.panoramic_tile;
	if (p_s.sky) {
		f.sky_textures = { p_s.panorama, p_s.panorama_alpha, p_s.gradient };
		f.static_envmap = p_s.static_envmap;
		f.static_envmap_scale = p_s.static_envmap_scale;
	}
	f.horizon = scaled(p_s.horizon, p_s.sky_brightness);
	f.custom_envmap_scale = p_s.custom_envmap_scale;
	f.custom_envmap_ambient = p_s.custom_envmap_ambient;
	f.sky_visibility_exponent = p_s.sky_visibility_exponent;
	f.sky_envmap_8bit_scale = p_s.sky_envmap_8bit_scale;
	f.sky_envmap_shadow_scale = p_s.sky_envmap_shadow_scale;
	// INFERRED: FogDistanceMultiplier divides Start and End. Settle: a retail frame of a level whose multiplier is not 1.
	// STAND-IN: the fog colour is the horizon tinted toward FogColor at the horizon's level. Settle: BF3's fog shader read.
	if (p_s.fog && p_s.fog_peak > 0.0f && p_s.fog_end > p_s.fog_start) {
		f.fog = true;
		f.fog_begin = p_s.fog_start / p_s.fog_multiplier;
		f.fog_end = (p_s.fog_start + p_s.fog_fit_end * (p_s.fog_end - p_s.fog_start)) / p_s.fog_multiplier;
		f.fog_density = p_s.fog_peak;
		f.fog_curve = p_s.fog_exponent;
		const float level = max3(f.horizon);
		const float tint_peak = max3(p_s.fog_color);
		const LookVec3 tint = tint_peak > 1e-6f ? scaled(p_s.fog_color, level / tint_peak) : f.horizon;
		f.fog_color = lerp3(f.horizon, tint, p_s.fog_tint);
	}
	// SOURCE: notes R17-EN-forward-params P6 and checker C10: the fade vector is the blended fog's TransparencyFade
	// Start, End and Clamp while its Enable is set.
	f.transparent_fade = p_s.fog && p_s.fog_enable ? p_s.transparency_fade : kTransparentFadeOff;
	// SOURCE: notes R22-EN-fxmesh F1 and checker 9, 11: emitter constants take the raw VE colours and a zero fade when
	// fog is disabled; the raw top and bottom are not Enlighten-zeroed here.
	f.raw_sun_color = p_s.sun_color;
	f.raw_sky_color = p_s.outdoor_sky;
	f.raw_ground_color = p_s.outdoor_ground;
	f.emitter_fade = p_s.fog && p_s.fog_enable ? p_s.transparency_fade : LookVec3{};
	static_assert(std::tuple_size_v<decltype(f.outdoor_block)> == kOutdoorBlockGlobals.size());
	for (size_t i = 0; i < kOutdoorBlockGlobals.size(); ++i) {
		f.outdoor_block[i] = engine_global_of(f, p_s, kOutdoorBlockGlobals[i].first).value_or(std::array<float, 4>{});
	}
	// SOURCE: notes R18-EN-skyenvmap E3.1-E3.2 and checker C12: the frame keeps the blended StaticEnvmapTexture and
	// custom envmap names; the capture pass composites the static cube with the sky radiance by its alpha.
	f.static_envmap = core::to_lower_ascii(p_s.static_envmap);
	f.custom_envmap = core::to_lower_ascii(p_s.custom_envmap);
	f.middle_gray = p_s.middle_gray;
	f.min_exposure = p_s.min_exposure;
	f.max_exposure = p_s.max_exposure;
	f.exposure_time = p_s.exposure_time;
	f.tonemap = p_s.tonemap_method;

	// STAND-IN: a static estimate of BF3's exposure: a kReferenceAlbedo surface under the ambient with kSunlitShare of
	// the view in the sun. Settle: the exposure pass's measured mean luminance.
	const auto luma = [](const LookVec3 &p_c) { return 0.2126f * p_c[0] + 0.7152f * p_c[1] + 0.0722f * p_c[2]; };
	const float ambient = 0.5f * (luma(f.ambient_up) + luma(f.ambient_horizon)) +
			look_lobe_mean(f.sun_lobe) * luma(f.sun_lobe.color) + look_lobe_mean(f.back_lobe) * luma(f.back_lobe.color);
	const float average = kReferenceAlbedo * (ambient + kSunlitShare * f.sun_energy * luma(f.sun_color) * std::fmax(std::sin(el), 0.0f));
	f.exposure = average > 1e-6f ? std::clamp(f.middle_gray / average, f.min_exposure, f.max_exposure) : f.max_exposure;
	f.bloom = p_s.bloom;
	f.lut = p_s.lut;
	f.sun_shadow_distance = p_s.camera ? p_s.sun_shadow_distance : 0.0f;
	if (p_s.view) {
		f.view_distance = p_s.view_distance;
		f.view_share = std::clamp(p_s.view_share, 0.0f, 1.0f);
	}
	f.wind = p_s.wind;
	f.wind_direction = p_s.wind_direction;
	f.wind_strength = p_s.wind_strength;
	f.character_lighting = p_s.character_lighting;
	f.dynamic_ao = p_s.dynamic_ao;
	f.cloud_shadow = p_s.cloud_shadow;
	f.sky_clouds = p_s.sky_clouds;
	f.sun_key = key;
	f.post = p_s.post;
	f.shader_params = p_s.shader_params;
	f.screen = p_s.screen;
	f.screen_effect = p_s.screen_effect;
	return f;
}

float look_view_distance(const LookFrame &p_frame, float p_unset) {
	return p_frame.view_share > 0.0f ? lerp1(p_unset, p_frame.view_distance, p_frame.view_share) : p_unset;
}

// SOURCE: notes R17-VE-blend R1, R4 b-c and its checker: logic environments join the placed ones in key order, an
// excluded one is skipped, and each blends at its visibility clamped to [0, 1].
LookEnvState look_state(const LookEnvironment &p_env, const LookVec3 &p_position,
		std::span<const LookLogicWeight> p_logic, std::span<const LookAreaDrive> p_areas,
		std::span<const LookLogicWeight> p_effects) {
	struct Entry {
		bool override_visibility = false;
		int64_t key = 0;
		const LookEnvState *state = nullptr;
		float weight = 0.0f;
	};
	std::vector<Entry> entries;
	entries.reserve(p_env.areas.size() + p_logic.size() + p_effects.size());
	for (size_t i = 0; i < p_env.areas.size(); ++i) {
		const LookArea &a = p_env.areas[i];
		float w = look_area_weight(a, p_position);
		for (const LookAreaDrive &d : p_areas) {
			if (d.index != i || !a.logic) {
				continue;
			}
			if (d.excluded) {
				w = 0.0f;
			} else if (d.visibility && a.everywhere && std::isfinite(*d.visibility)) {
				w = std::clamp(*d.visibility, 0.0f, 1.0f);
			}
		}
		entries.push_back(Entry{ a.override_visibility, a.priority, &a.state, w });
	}
	for (const LookLogicWeight &l : p_logic) {
		if (l.index < p_env.logic.size()) {
			const float w = std::isfinite(l.weight) ? std::clamp(l.weight, 0.0f, 1.0f) : 0.0f;
			entries.push_back(Entry{ false, p_env.logic[l.index].priority, &p_env.logic[l.index].state, w });
		}
	}
	for (const LookLogicWeight &e : p_effects) {
		if (e.index < p_env.effects.size()) {
			const float w = std::isfinite(e.weight) ? std::clamp(e.weight, 0.0f, 1.0f) : 0.0f;
			entries.push_back(Entry{ false, p_env.effects[e.index].priority, &p_env.effects[e.index].state, w });
		}
	}
	std::stable_sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
		return blends_before(a.override_visibility, a.key, b.override_visibility, b.key);
	});
	LookEnvState s = p_env.base;
	for (const Entry &e : entries) {
		if (e.weight > kBlendSkip) {
			blend_state(s, *e.state, e.weight);
		}
	}
	if (s.correction) {
		// WHY: a state's stored lut index can be evicted by a later decode entry or another frame, so only a slot
		// holding this state's key is reused; otherwise the current frame rebuilds its LUT.
		if (lut_cached(p_env, s, s.lut)) {
			lut_touch(p_env, size_t(s.lut));
		} else {
			s.lut = look_lut_index(p_env, s);
		}
	}
	return s;
}

LookFrame look_frame(const LookEnvironment &p_env, const LookVec3 &p_position, std::span<const LookLogicWeight> p_logic,
		std::span<const LookAreaDrive> p_areas, std::span<const LookLogicWeight> p_effects) {
	return look_frame_of(look_state(p_env, p_position, p_logic, p_areas, p_effects));
}

std::vector<size_t> look_effect_environments(const LookEnvironment &p_env, std::string_view p_source) {
	std::vector<size_t> out;
	for (size_t i = 0; i < p_env.effects.size(); ++i) {
		if (core::iequals_ascii(p_env.effects[i].source, p_source)) {
			out.push_back(i);
		}
	}
	return out;
}

std::vector<size_t> look_logic_areas(const LookEnvironment &p_env, std::string_view p_name) {
	std::vector<size_t> out;
	for (size_t i = 0; i < p_env.areas.size(); ++i) {
		if (p_env.areas[i].logic && core::iequals_ascii(p_env.areas[i].name, p_name)) {
			out.push_back(i);
		}
	}
	return out;
}

std::optional<size_t> look_logic_index(const LookEnvironment &p_env, std::string_view p_name) {
	for (size_t i = 0; i < p_env.logic.size(); ++i) {
		if (core::iequals_ascii(p_env.logic[i].name, p_name)) {
			return i;
		}
	}
	return std::nullopt;
}
}
