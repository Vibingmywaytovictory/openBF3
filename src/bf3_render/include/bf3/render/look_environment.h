#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/level/area_volume.h"
#include "bf3/core/math.h"
#include "bf3/core/result.h"
#include "bf3/render/character_light.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bf3::core {
class LevelMount;
}
namespace bf3::core::level {
class World;
}

namespace bf3::render {

using LookVec3 = core::Vec3;
using LookCubic = std::array<float, 4>;

inline constexpr size_t kMaxVisualEnvironments = 64;
inline constexpr std::array<const char *, 3> kSkyTextureSlots{ "panorama", "panorama_alpha", "gradient" };
inline constexpr uint32_t kGradeLutSide = 32;
// WHY: a 32^3 correction LUT is 128 KiB on the CPU and another 128 KiB as an ImageTexture3D; alternating area VEs
// and fire weights would grow both caches without bound, so each keeps at most 64 slots and evicts LRU.
inline constexpr size_t kLookLutCacheCap = 64;
inline constexpr uint32_t kHorizonWidth = 256;
// STAND-IN: the static exposure estimate's reference albedo and sunlit share of the view.
// Settle: the exposure pass's measured mean luminance.
inline constexpr float kReferenceAlbedo = 0.3f;
inline constexpr float kSunlitShare = 0.1f;

// SOURCE: notes R17-VE-blend R6 and its checker: the manager's default DynamicAO block.
struct LookDynamicAo {
	bool enable = true;
	float hbao_radius = 1.0f;
	float hbao_attenuation = 0.7f;
	float hbao_angle_bias = 0.0f;
	float hbao_power = 1.0f;
	float hbao_contrast = 1.4f;
	float hbao_footprint = 0.1f;
	float ssao_fade = 1.0f;
	float ssao_radius = 1.0f;
	float ssao_max_distance_inner = 1.0f;
	float ssao_max_distance_outer = 1.0f;
};

// SOURCE: notes R18-VE-ao and R17-VE-bloom-ao and their checkers: the GlobalPostProcessSettings constructor values
// used by the AO, bloom and exposure passes (no bundle holds an instance).
struct LookGlobalPostProcessSettings {
	bool dynamic_ao_enable = true;
	int32_t dynamic_ao_method = 1;
	bool hbao_half_res_enable = true;
	bool hbao_half_res_depth_enable = true;
	bool hbao_vectorized_enable = true;
	int32_t hbao_quality = 1;
	float hbao_step_count = 3.0f;
	float hbao_dir_count = 6.0f;
	int32_t hbao_random_texture_width = 4;
	float hbao_max_footprint_radius = 0.05f;
	int32_t hbao_random_dir_variation_count = 1;
	int32_t hbao_force_vendor = -1;
	bool hbao_bilateral_blur_enable = true;
	int32_t hbao_bilateral_blur_radius = 8;
	float hbao_bilateral_blur_sharpness = 8.0f;
	bool hbao_bilateral_blur_cs_enable = false;
	bool hbao_temporal_filter_enable = true;
	float hbao_temporal_filter_threshold = 0.1f;
	float hbao_temporal_filter_threshold2 = 0.05f;
	int32_t hbao_temporal_filter_max_num_frames = 8;
	int32_t hbao_temporal_filter_debug_mode = 0;
	bool hbao_gaussian_blur_enable = false;
	bool hbao_gaussian_blur_half_res_enable = true;
	int32_t hbao_gaussian_blur_size = 4;
	bool bloom_enable = true;
	bool bloom_blur_enable = true;
	int32_t bloom_blur_filter = 5;
	int32_t bloom_blur_iteration_count = 1;
	bool bloom_pyramid_enable = true;
	int32_t bloom_pyramid_level_count = 6;
	int32_t bloom_pyramid_final_level = 0;
	bool bloom_pyramid_attenuate_enable = true;
	bool bloom_quarter_res_enable = false;
	bool hdr_bloom_enable = true;
	bool ldr_16_bit_bloom_enable = true;
	float ldr_bloom_range = 0.05f;
	std::array<float, 4> force_bloom_scale{ -1.0f, -1.0f, -1.0f, 0.0f };
	bool downsample_average_from_bloom_enable = true;
	bool downsample_log_average_enable = true;
	bool exposure_clamp_enable = true;
	bool direct_exposure_enable = false;
	float force_exposure = -1.0f;
	// STAND-IN: a non-positive default keeps the ForceMiddleGray > 0 override off. Settle: its constructor value.
	float force_middle_gray = 0.0f;
};

// SOURCE: notes R18-VE-ao A1.3 and its checker: WorldRenderSettings constructor defaults.
struct LookWorldRenderSettings {
	int32_t view_mode = 0;
	bool override_dynamic_ao = true;
	bool bilateral_half_res_composite_enable = true;
	int32_t gbuffer_layout = 0;
};

// SOURCE: notes R17-VE-blend R6 and its checker: the manager's default Vignette, FilmGrain and Dof blocks.
struct LookPostBlocks {
	bool vignette = false;
	std::array<float, 2> vignette_scale{ 2.0f, 2.0f };
	float vignette_exponent = 1.0f, vignette_opacity = 0.0f;
	LookVec3 vignette_color{};
	bool grain = false, grain_random = true, grain_linear = false;
	std::string grain_texture;
	std::array<float, 2> grain_texture_scale{ 1.0f, 1.0f };
	LookVec3 grain_color{ 0.1f, 0.1f, 0.1f };
	float dof_blur_add = 0.0f;
};

// SOURCE: notes R17-VE-blend R4 c, R17-VE-post P9 and their checkers: at most 16 ShaderParams names are blended.
inline constexpr size_t kMaxShaderParams = 16;

struct LookShaderParam {
	std::string name;
	std::array<float, 4> value{};
};

// SOURCE: notes R17-VE-post P9 and its checker: each blended ShaderParams entry is set every frame as a shader
// constant of its name that any shader declaring it receives; one source is shared by every LookResolver and Godot.
class LookShaderParamSource {
public:
	void set(std::vector<LookShaderParam> p_params, std::vector<std::string> p_names);
	std::vector<LookShaderParam> params() const;
	bool declares(std::string_view p_name) const;
	static std::shared_ptr<LookShaderParamSource> shared();

private:
	mutable std::mutex mutex_;
	std::vector<LookShaderParam> params_;
	std::vector<std::string> names_;
};

// WHY: the shader global's name is the parameter's when it is a valid GLSL identifier, else a sanitised one; both the
// translator and RenderingServer use this one mapping.
std::string look_shader_param_global_name(std::string_view p_name);

// STAND-IN: the cloud-shadow and sky-cloud defaults below stand where an OutdoorLight or Sky component lacks a field.
// Settle: the engine's default OutdoorLight and Sky blocks read (notes R17-VE-blend R6 lists neither).
struct LookCloudShadow {
	bool enable = false;
	std::string texture;
	std::array<float, 2> speed{};
	float size = 0.0f, coverage = 0.0f, exponent = 1.0f;
};

struct LookCloudLayer {
	std::string texture;
	float alpha_mul = 0.0f, altitude = 0.0f, tile = 0.0f, rotation = 0.0f, speed = 0.0f;
	float sun_intensity = 0.0f, sun_power = 1.0f, ambient = 0.0f;
	LookVec3 color{ 1.0f, 1.0f, 1.0f };
};

struct LookSkyClouds {
	float sun_size = 0.0f, sun_scale = 0.0f;
	LookVec3 sun_color{};
	std::string mask;
	std::array<LookCloudLayer, 2> layers;
};

enum class LookTonemap : uint8_t {
	Filmic,
	FilmicNeutral,
};
const char *look_tonemap_name(LookTonemap p_tonemap);

// SOURCE: notes R17-VE-post P6 and its checker: ScreenEffect is not blended; the last visible VE in blend order
// supplies the shader, the frame block, its own position and its visibility w; defaults FrameWidth 0.5, opacities 1.
struct LookScreenEffect {
	std::string shader;
	int32_t frame_type = 0;
	float frame_width = 0.5f;
	float outer_opacity = 1.0f;
	float inner_opacity = 1.0f;
	float angle = 0.0f;
	std::array<float, 4> params{};
	LookVec3 position{};
	float visibility = 0.0f;
};

// SOURCE: notes R18-VE-effectve R8 and its checker: the grading texture arrives as up to 8 (weight, texture) pairs in
// blend order, weights quantised to round(w * 256) by the consumer.
struct LookGradePair {
	float weight = 0.0f;
	std::string cube;
};

// STAND-IN: the member defaults below stand where a level's environment lacks the component or field (sun rotation,
// sky light angle, sky, ground and horizon colours, exposure). Settle: the engine's defaults for those components read.
struct LookEnvState {
	bool light = false, enlighten = false, sky = false, fog = false, tonemap = false, correction = false,
			camera = false, view = false, wind = false, character = false, ao = false, vignette = false, grain = false, dof = false,
			screen = false;
	LookScreenEffect screen_effect;
	LookPostBlocks post;
	LookDynamicAo dynamic_ao;
	std::vector<LookShaderParam> shader_params;
	LookVec3 sun_color{ 1.0f, 1.0f, 1.0f };
	float sun_rotation_x = 200.0f;
	float sun_rotation_y = 35.0f;
	LookVec3 outdoor_sky{}, outdoor_ground{};
	float sky_light_angle_factor = 0.0f;
	float sun_specular_scale = 1.0f;
	float translucency_ambient = 0.0f;
	float sun_shadow_height_scale = 1.0f;
	LookCloudShadow cloud_shadow;
	LookVec3 sky_color{ 0.06f, 0.1f, 0.15f }, ground_color{ 0.1f, 0.1f, 0.1f };
	float enlighten_sun_scale = 1.0f;
	LookVec3 skybox_sun{}, skybox_back{};
	float skybox_sun_size = 0.0f, skybox_back_size = 0.0f;
	float back_rotation_x = 0.0f, back_rotation_y = 0.0f;

	std::string panorama, panorama_alpha, gradient, static_envmap;
	float static_envmap_scale = 1.0f;
	std::string custom_envmap;
	// STAND-IN: unit scales, zero ambient and exponent 1 where a level has no SkyComponentData or OutdoorLight data.
	// Settle: the engine defaults of those fields read.
	float custom_envmap_scale = 1.0f, custom_envmap_ambient = 0.0f, sky_visibility_exponent = 1.0f;
	float sky_envmap_8bit_scale = 1.0f, sky_envmap_shadow_scale = 1.0f;
	float sky_brightness = 1.0f, sky_rotation = 0.0f, uv_min_x = 0.0f, uv_max_x = 1.0f, uv_min_y = 0.0f,
			uv_max_y = 1.0f, panoramic_tile = 1.0f;
	LookSkyClouds sky_clouds;
	LookVec3 horizon{ 0.5f, 0.55f, 0.6f };
	bool horizon_decoded = false;

	float fog_start = 0.0f, fog_end = 0.0f, fog_multiplier = 1.0f;
	LookCubic fog_curve{ 0.0f, 0.0f, 1.0f, 0.0f }, fog_color_curve{};
	LookVec3 fog_color{};
	bool fog_color_enable = false;
	float fog_peak = 0.0f, fog_exponent = 1.0f, fog_fit_end = 1.0f;
	float fog_tint = 0.0f;
	bool fog_enable = false;
	LookVec3 transparency_fade{};

	// SOURCE: notes R17-VE-blend R6 and its checker: the manager's default Tonemap block.
	float middle_gray = 0.25f, min_exposure = 0.3f, max_exposure = 3.0f, exposure_time = 2.0f;
	LookTonemap tonemap_method = LookTonemap::FilmicNeutral;
	LookVec3 bloom{ 0.05f, 0.05f, 0.05f };

	LookVec3 brightness{ 1.0f, 1.0f, 1.0f }, contrast{ 1.0f, 1.0f, 1.0f }, saturation{ 1.0f, 1.0f, 1.0f };
	bool grading_enable = false;
	std::string grade_cube;
	std::vector<LookGradePair> grade_pairs;
	int32_t lut = -1;
	float sun_shadow_distance = 0.0f;
	float view_distance = 0.0f, view_share = 0.0f;
	// SOURCE: notes R12-VG-wind W2 and its checker: the manager's default wind block is 0 degrees at strength 2.0.
	float wind_direction = 0.0f, wind_strength = 2.0f;
	CharacterLighting character_lighting;
	std::string source;
};

struct LookArea {
	std::string name;
	int64_t priority = 0;
	bool override_visibility = false;
	bool everywhere = false;
	bool logic = false;
	float visibility = 1.0f;
	core::level::AreaVolume volume;
	float fade = 0.0f;
	LookEnvState state;
};

struct LookLogicEnvironment {
	std::string name;
	int64_t priority = 0;
	LookEnvState state;
};

// SOURCE: notes R17-VE-blend R1 and its checker: an effect's VisualEnvironmentEffectEntity raises a VE keyed
// Priority + 10,000,000 that starts at visibility 0 and takes the maximum over its live instances.
struct LookEffectEnvironment {
	std::string name;
	std::string source;
	int64_t priority = 0;
	LookEnvState state;
};

struct LookLogicWeight {
	size_t index = 0;
	float weight = 0.0f;
};

struct LookAreaDrive {
	size_t index = 0;
	std::optional<float> visibility;
	bool excluded = false;
};

// SOURCE: notes R13-VG-nodes V1: a placed environment's blend key is its reference object's Priority and its leading
// flag its OverrideVisibility.
struct LookEnvironmentKey {
	std::string name;
	int64_t priority = 0;
	bool override_visibility = false;
	uint32_t events = 0;
	// SOURCE: notes R13-VG-nodes V1: the "Disable" event sets the environment's excluded byte and "Enable" clears it.
	uint32_t disable_events = 0;
	uint32_t enable_events = 0;
};

struct LookEnvironment {
	bool from_data = false;
	std::vector<LookEnvironmentKey> keys;
	LookEnvState base;
	std::vector<LookArea> areas;
	std::vector<LookLogicEnvironment> logic;
	std::vector<LookEffectEnvironment> effects;
	mutable std::vector<std::vector<uint8_t>> luts;
	mutable std::vector<std::string> lut_keys;
	mutable std::vector<uint64_t> lut_used;
	mutable uint64_t lut_clock = 0;
	mutable uint64_t lut_builds = 0;
	mutable uint64_t lut_evictions = 0;
	mutable int32_t lut_pinned = -1;
	std::map<std::string, std::vector<uint8_t>> grade_cubes;
	std::vector<std::pair<std::string, std::array<uint32_t, 2>>> texture_sizes;
	std::vector<std::string> notes;
};

bool blends_before(bool p_a_override, int64_t p_a_priority, bool p_b_override, int64_t p_b_priority);
core::Result<LookEnvironment> read_look_environment(const core::EbxResolver &p_db, const core::level::World &p_world);

void decode_look_textures(const core::LevelMount &p_mount, LookEnvironment &r_env);
std::optional<std::array<uint32_t, 2>> look_texture_size(const LookEnvironment &p_env, std::string_view p_name);
// SOURCE: notes R18-VE-effectve R8 and its checker: the blended correction's LUT is built from the lerped floats and
// the weighted grading cube pair list, cached by that key in the environment.
int32_t look_lut_index(const LookEnvironment &p_env, const LookEnvState &p_state);
// WHY: the active frame's slot must survive the next lookup so the texture bound to the Environment cannot be
// replaced under the same index before the frame is applied.
void look_lut_pin(const LookEnvironment &p_env, int32_t p_index);

struct LookSkyLobe {
	LookVec3 axis{ 0.0f, 1.0f, 0.0f };
	LookVec3 color{};
	float size = 0.0f;
};

// SOURCE: notes R17-EN-forward-params P6 and checker C10: the transparent fade is (0, 0.1, 0) when the fog component is
// off, a fade of 1 everywhere.
inline constexpr LookVec3 kTransparentFadeOff{ 0.0f, 0.1f, 0.0f };

struct LookFrame {
	LookVec3 sun_direction{ 0.0f, -1.0f, 0.0f };
	LookVec3 sun_color{ 1.0f, 1.0f, 1.0f };
	float sun_energy = 1.0f;
	float sun_specular_scale = 1.0f;
	bool outdoor_light = false;
	float sun_shadow_height_scale = 1.0f;
	LookVec3 translucency{};
	LookVec3 hemisphere_top{}, hemisphere_bottom{}, hemisphere_direction{ 0.0f, 1.0f, 0.0f };
	LookVec3 ambient_up{}, ambient_horizon{}, ambient_down{};
	LookSkyLobe sun_lobe, back_lobe;
	// SOURCE: notes R22-EN-fxmesh F1 and its checker 9, 11: raw visual-environment slots for emitter constants; the
	// emitter fade is zero when the fog component is disabled, and top and bottom are not Enlighten-zeroed.
	LookVec3 raw_sun_color{ 1.0f, 1.0f, 1.0f };
	LookVec3 raw_sky_color{};
	LookVec3 raw_ground_color{};
	LookVec3 emitter_fade{};
	float sky_brightness = 1.0f, sky_rotation = 0.0f, uv_min_x = 0.0f, uv_max_x = 1.0f, uv_min_y = 0.0f,
			uv_max_y = 1.0f, panoramic_tile = 1.0f;
	std::array<std::string, 3> sky_textures;
	std::string static_envmap, custom_envmap;
	float static_envmap_scale = 1.0f;
	LookVec3 horizon{};
	// STAND-IN: unit scales, zero ambient and exponent 1 where a level has no SkyComponentData or OutdoorLight data.
	// Settle: the engine defaults of those fields read.
	float custom_envmap_scale = 1.0f, custom_envmap_ambient = 0.0f, sky_visibility_exponent = 1.0f;
	float sky_envmap_8bit_scale = 1.0f, sky_envmap_shadow_scale = 1.0f;
	bool fog = false;
	float fog_begin = 0.0f, fog_end = 0.0f, fog_density = 0.0f, fog_curve = 1.0f;
	LookVec3 fog_color{};
	LookVec3 transparent_fade = kTransparentFadeOff;
	std::array<std::array<float, 4>, 4> outdoor_block{};
	float middle_gray = 0.18f, min_exposure = 1.0f, max_exposure = 1.0f, exposure_time = 0.5f;
	float exposure = 1.0f;
	LookTonemap tonemap = LookTonemap::FilmicNeutral;
	LookVec3 bloom{};
	int32_t lut = -1;
	float sun_shadow_distance = 0.0f;
	float view_distance = 0.0f, view_share = 0.0f;
	bool wind = false;
	float wind_direction = 0.0f, wind_strength = 0.0f;
	CharacterLighting character_lighting;
	LookDynamicAo dynamic_ao;
	LookCloudShadow cloud_shadow;
	LookSkyClouds sky_clouds;
	LookVec3 sun_key{};
	LookPostBlocks post;
	std::vector<LookShaderParam> shader_params;
	bool screen = false;
	LookScreenEffect screen_effect;
};

float look_area_weight(const LookArea &p_area, const LookVec3 &p_position);
// SOURCE: notes R17-VE-blend R1: a logic environment's key is its Priority plus 10,000,000.
inline constexpr int64_t kLogicEnvironmentKey = 10000000;

LookEnvState look_state(const LookEnvironment &p_env, const LookVec3 &p_position,
		std::span<const LookLogicWeight> p_logic = {}, std::span<const LookAreaDrive> p_areas = {},
		std::span<const LookLogicWeight> p_effects = {});
LookFrame look_frame(const LookEnvironment &p_env, const LookVec3 &p_position,
		std::span<const LookLogicWeight> p_logic = {}, std::span<const LookAreaDrive> p_areas = {},
		std::span<const LookLogicWeight> p_effects = {});
std::optional<size_t> look_logic_index(const LookEnvironment &p_env, std::string_view p_name);
std::vector<size_t> look_logic_areas(const LookEnvironment &p_env, std::string_view p_name);
std::vector<size_t> look_effect_environments(const LookEnvironment &p_env, std::string_view p_source);
LookFrame look_frame_of(const LookEnvState &p_state);
LookVec3 look_hemisphere_direction(float p_sun_rotation_x, float p_sun_rotation_y, float p_sky_light_angle_factor);

struct LightPassHemisphere {
	LookVec3 top{};
	LookVec3 bottom{};
	LookVec3 direction{};
};

LightPassHemisphere light_pass_hemisphere_of(const LookFrame &p_frame, bool p_sky_visibility_pass);

inline constexpr size_t kLookGlowLevels = 7;

struct LookGlow {
	bool on = false;
	float intensity = 0.0f;
	LookVec3 tint{ 1.0f, 1.0f, 1.0f };
	std::array<float, kLookGlowLevels> levels{};
};

// SOURCE: notes R18-VE-bloom-pyramid P1/P3 and its checker: the bloom gate is BloomEnable and |BloomScale_eff|^2 > 0,
// the pyramid spans six half-resolution levels each carrying the 1 / 6 weight before the additive combine.
LookGlow look_glow(const LookFrame &p_frame);

inline constexpr int32_t kDynamicAOMethodSsao = 0;
inline constexpr int32_t kDynamicAOMethodHbao = 1;

// SOURCE: notes R18-VE-ao A1.3 and its checker: the per-view feature flags after the WorldRenderSettings.ViewMode
// masking; mode 18/20-22 clear eleven scene flags, keep motion blur, unlit and FXAA, and set render_scene from mode 18.
struct LookViewFeatures {
	bool ao = false;
	int32_t method = kDynamicAOMethodHbao;
	bool ao_multiply_scene = true;
	bool draw_transparent = true;
	bool draw_transparent_decal = true;
	bool half_res_enable = true;
	bool light_pass = true;
	bool shadowmaps_enable = true;
	bool dynamic_envmap = true;
	bool planar_reflection = true;
	bool render_scene = true;
	bool z_pass_enable = true;
	bool foreground_transparent = true;
	bool unlit_enable = true;
	bool emissive_enable = true;
	bool sky_enable = true;
	bool motion_blur_enable = true;
	bool fxaa_enable = true;
};

// INFERRED: R18-VE-ao A1.3's gate is manager AND DynamicAOEnable AND the view AO-capable flag AND OverrideDynamicAO,
// with the blended DynamicAO Enable and look_ao's p_view_ao_capable=true kept as extensions. Settle: both read.
LookViewFeatures look_view_features(const LookGlobalPostProcessSettings &p_post, const LookWorldRenderSettings &p_world,
		bool p_post_manager, bool p_view_ao_capable, bool p_dynamic_ao_component_enable = true);
std::string look_world_view_mode_name(int32_t p_view_mode);

struct LookAo {
	bool on = false;
	int32_t method = kDynamicAOMethodHbao;
	bool hbao = false;
	bool ssao_compute = false;
	bool ssao_apply = false;
	bool multiply_scene = true;
	float radius = 0.0f;
	float attenuation = 0.0f;
	float angle_bias = 0.0f;
	float power = 1.0f;
	float contrast = 1.0f;
	float footprint = 0.0f;
	uint32_t directions = 0;
	uint32_t steps = 0;
	uint32_t random_width = 0;
	int32_t quality = 1;
	float step_count = 3.0f;
	float dir_count = 6.0f;
	bool vectorized = true;
	bool half_res = true;
	bool half_res_depth = true;
	bool bilateral_blur = true;
	int32_t blur_radius = 8;
	float blur_sharpness = 8.0f;
	bool temporal = true;
	float temporal_threshold = 0.1f;
	float temporal_threshold2 = 0.05f;
	int32_t temporal_max_frames = 8;
	int32_t temporal_debug_mode = 0;
	bool gaussian_blur = false;
	bool gaussian_blur_half_res = true;
	int32_t gaussian_blur_size = 4;
	float ssao_fade = 1.0f;
	float ssao_radius = 1.0f;
	float ssao_max_distance_inner = 1.0f;
	float ssao_max_distance_outer = 1.0f;
};

// INFERRED: p_view_ao_capable defaults true until the per-view AO-capable flag is read (notes R18-VE-ao A1.3).
// Settle: the caller's per-view AO-capable flag read.
LookAo look_ao(const LookFrame &p_frame, const LookGlobalPostProcessSettings &p_post = LookGlobalPostProcessSettings{},
		const LookWorldRenderSettings &p_world = LookWorldRenderSettings{}, bool p_post_manager = true,
		bool p_view_ao_capable = true);

enum class LookAoFramePass : uint8_t {
	SharedDepthPrepass,
	SsaoCompute,
	LightPass,
	HbaoApply,
	SsaoApply,
};

// SOURCE: notes R18-VE-ao A1.4/A3.1 and its checker: the shared depth pre-pass runs when the post chain needs it or
// AO is on with method 0; SSAO computes before the light pass when method 0 and SsaoFade > 0, apply after; HBAO after.
std::vector<LookAoFramePass> look_ao_frame_passes(const LookAo &p_ao, bool p_shared_depth_prepass_needed);

// SOURCE: notes R18-EN-clouds C1.3, C1.4 and its checker: g_cloudOffsetAndScale = (O.x, O.y, S, 0) and
// g_cloudCoverageAndExponent = (1 - CloudShadowCoverage, CloudShadowExponent, 0, 0); light is toward the sun.
struct LookCloudPass {
	bool on = false;
	std::string texture;
	std::array<float, 3> offset_scale{};
	std::array<float, 2> coverage_exponent{};
	LookVec3 light{};
};

// SOURCE: notes R18-EN-clouds C1.3 and its checker: S = 1 / a, O.x = fmod(c.x + v.x t + 0.5 a, a) / a, O.y =
// fmod(c.z + v.y t + 0.5 a, a) / a, with a = CloudShadowSize, v = CloudShadowSpeed and t the frame time in seconds.
std::array<float, 3> look_cloud_offset_scale(
		float p_size, const std::array<float, 2> &p_speed, const LookVec3 &p_camera, double p_time);
// SOURCE: notes R18-EN-clouds C1.4 and its checker: uv = ((P.x + L.x H) S + O.x, (P.z + L.z H) S + O.y), H = P.y +
// camera.y, P the camera-relative world position and L the light direction toward the sun.
std::array<float, 2> look_cloud_shadow_uv(
		const LookVec3 &p_position, float p_camera_y, const LookVec3 &p_light, const LookCloudPass &p_pass);
LookCloudPass look_cloud_pass(const LookFrame &p_frame, const LookVec3 &p_camera, double p_time);
float look_cloud_factor(float p_texel, float p_coverage, float p_exponent);
// SOURCE: notes R18-EN-clouds C2.2-C2.4 and its checker: the layer matrix M = R(Rotation) T(Speed t)
// R(WindDirection) S(TileFactor / Altitude) is applied to the horizontal shell hit (X, Z) as a column vector.
std::array<float, 2> look_cloud_layer_uv(const LookCloudLayer &p_layer, float p_wind_direction, double p_time,
		float p_hit_x, float p_hit_z);
// INFERRED: the four PanoramicUV ranges map azimuth [0, 1] and the doubled elevation into [Min, Max] with
// (MaxX - MinX, MinX, MaxY - MinY, MinY). Settle: the UVRanges order (notes R18-EN-clouds Not found).
std::array<float, 4> look_sky_uv_ranges(float p_min_x, float p_max_x, float p_min_y, float p_max_y);
// SOURCE: notes R18-EN-clouds C3.1 and its checker: the gradient UV is azimuth + PanoramicRotation (wrapped) and
// 1 - acos LUT; the panorama and mask UV use saturate(a * UVRanges.x + UVRanges.y) and the doubled elevation.
std::array<float, 2> look_sky_gradient_uv(float p_azimuth, float p_rotation, float p_acos_lut);
std::array<float, 2> look_sky_panorama_uv(float p_azimuth, float p_acos_lut, float p_rotation, float p_tile_factor,
		const std::array<float, 4> &p_uv_ranges);

// INFERRED: the global film grain texture, named in notes R17-VE-post P2 and present in Globals. Settle: the
// renderer's load of it (R17-VE-bloom-ao checker, inferred-strong).
inline constexpr std::string_view kGlobalFilmGrainTexture = "systems/postprocess/filmgrainnoise";

struct LookPost {
	bool vignette = false;
	std::array<float, 3> vignette_params{};
	std::array<float, 4> vignette_color{};
	bool grain = false;
	std::string grain_texture;
	std::array<float, 2> grain_texture_scale{ 1.0f, 1.0f };
	LookVec3 grain_color{};
	bool grain_random = false, grain_linear = false;
};

LookPost look_post(const LookFrame &p_frame);
LookVec3 look_vignette(const LookPost &p_post, float p_u, float p_v);

struct LookScreenPass {
	bool on = false;
	std::string shader;
	int32_t frame_type = 0;
	int32_t quarter_turns = 0;
	float frame_width = 0.5f;
	float outer_opacity = 1.0f, inner_opacity = 1.0f;
	std::array<float, 4> params{};
	LookVec3 position{};
	float visibility = 0.0f;
};

struct LookScreenQuad {
	std::array<std::array<float, 2>, 4> clip{};
	std::array<std::array<float, 2>, 4> uv{};
	std::array<float, 4> opacity{};
};

// SOURCE: notes R17-VE-post P6 and its checker: the last visible VE's ScreenEffect is drawn as a screen-space overlay,
// Angle / 360 rounded to quarter turns, FrameType 2 one quad, other types an 8-quad frame.
LookScreenPass look_screen_effect(const LookFrame &p_frame);
// INFERRED: the quad layout follows P6's unconfirmed description (inner edge at +-(1 - FrameWidth) clip, outer
// opacity on outer vertices, inner on inner, quarter-turn rotation in clip space). Settle: the frame mesh read.
std::vector<LookScreenQuad> look_screen_effect_quads(const LookScreenPass &p_pass);

inline constexpr float kSkyEarthRadius = 6371000.0f;

struct LookSkyPass {
	bool sun = false;
	LookVec3 sun_color{};
	float sun_size = 0.0f;
	LookVec3 sun_axis{ 0.0f, 1.0f, 0.0f };
	uint32_t layers = 0;
	std::array<LookCloudLayer, 2> slots;
	LookVec3 cloud_sun_color{};
	std::string mask;
	float wind_direction = 0.0f;
	std::array<float, 4> uv_ranges{ 1.0f, 0.0f, 1.0f, 0.0f };
	float tile_factor = 1.0f;
};

LookSkyPass look_sky_pass(const LookFrame &p_frame);
float look_sun_phase(float p_sun_size, float p_cos);
float look_cloud_shell(float p_altitude, float p_up);
float look_cloud_light(float p_intensity, float p_power, float p_cos);
float look_view_distance(const LookFrame &p_frame, float p_unset);

float look_lobe_weight(const LookSkyLobe &p_lobe, const LookVec3 &p_direction);
float look_lobe_mean(const LookSkyLobe &p_lobe);

void fog_fit(const LookCubic &p_curve, float p_reach, float &r_density, float &r_curve, float &r_end);
float look_cubic(const LookCubic &p_c, float p_t);

LookVec3 look_grade(const LookEnvState &p_state, const std::vector<uint8_t> &p_cube, const LookVec3 &p_display);
LookVec3 look_grade_state(const LookEnvironment &p_env, const LookEnvState &p_state, const LookVec3 &p_display);

std::optional<std::array<float, 4>> look_engine_global(const LookEnvState &p_state, std::string_view p_name);

struct LookMaterial;
std::vector<std::string> bind_look_engine_constants(LookMaterial &r_look, const LookEnvState &p_state);
std::optional<std::array<float, 4>> look_shader_param(const LookEnvState &p_state, std::string_view p_name);
std::optional<std::array<float, 4>> look_shader_param(const LookFrame &p_frame, std::string_view p_name);
std::vector<std::string> look_shader_param_names(const LookEnvironment &p_env);
}
