#pragma once

#include "bf3/core/math.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace bf3::render {

// SOURCE: notes R18-VE-ao A2 and its checker: the HBAO kernel, AOZ pack, separable blur, noise mask and temporal
// filter constants and arithmetic.
inline constexpr int kHbaoQualityDefault = 1;
inline constexpr float kHbaoStepCountDefault = 3.0f;
inline constexpr float kHbaoDirCountDefault = 6.0f;
inline constexpr int kHbaoRandomTextureWidthDefault = 4;
inline constexpr float kHbaoFootprintGlobalDefault = 0.05f;
inline constexpr int kHbaoBlurRadiusDefault = 8;
inline constexpr float kHbaoBlurSharpnessDefault = 8.0f;
inline constexpr float kHbaoTemporalThresholdDefault = 0.1f;
inline constexpr float kHbaoTemporalThreshold2Default = 0.05f;
inline constexpr int kHbaoTemporalMaxFramesDefault = 8;
inline constexpr float kHbaoAngleBiasEpsilon = 1e-5f;
inline constexpr float kHbaoDirectionRad = 1.04719755f;
inline constexpr int kHbaoRandomTextureSize = 64;

float hbao_screen_radius(float p_focal_x, float p_radius, int p_width, float p_depth);

struct HbaoStepPlan {
	float n = 0.0f;
	float step_px = 0.0f;
	float max_step_px = 0.0f;
	bool early_out = false;
};

HbaoStepPlan hbao_step_plan(
		float p_screen_radius_px, float p_step_limit, float p_footprint, int p_width, float p_rand_z);

struct HbaoBasis {
	core::Vec3 xb{};
	core::Vec3 yb{};
};

HbaoBasis hbao_basis(const core::Vec3 &p_center, const core::Vec3 &p_left, const core::Vec3 &p_right,
		const core::Vec3 &p_up, const core::Vec3 &p_down, float p_aspect_h_over_w);
float hbao_basis_length(const HbaoBasis &p_basis);
core::Vec3 hbao_view_position(float p_depth, float p_ndc_x, float p_ndc_y, float p_focal_x, float p_focal_y);

float hbao_angle_bias_rad(float p_angle_bias_deg);
float hbao_tan_bias(float p_angle_bias_deg);
float hbao_contrast_factor(float p_contrast, float p_angle_bias_deg);
float hbao_sin_from_tan(float p_tan);
float hbao_tangent_tan(const HbaoBasis &p_basis, float p_px, float p_py);
float hbao_tan_elevation(float p_center_z, float p_sample_z, float p_horizontal_distance);

struct HbaoSample {
	bool in_range = true;
	float tan_elev = 0.0f;
	float weight = 0.0f;
	int offset_x = 0;
	int offset_y = 0;
};

float hbao_direction_quality1(const HbaoBasis &p_basis, int p_step_x, int p_step_y,
		std::span<const HbaoSample> p_samples, float p_tan_bias);

struct HbaoQuality2Sample {
	bool in_range = true;
	float tan_elev = 0.0f;
	float sin_tan = 0.0f;
	float weight = 0.0f;
};

float hbao_direction_quality2(const HbaoBasis &p_basis, int p_initial_x, int p_initial_y,
		std::span<const HbaoQuality2Sample> p_samples, float p_tan_bias);

float hbao_ao_quality12(float p_sum_acc, float p_contrast, float p_angle_bias_deg);

float hbao_pack_depth(float p_linear_depth, float p_sharpness);
float hbao_blur_k(int p_m, int p_h);
float hbao_blur_weight(float p_depth_delta, int p_m, int p_h);
float hbao_vertical_power(float p_ao, float p_power);
bool hbao_noise_mask(const float p_raw_ao[9], float p_threshold2);

struct HbaoBlurTap {
	int m = 0;
	float offset = 0.0f;
	bool half_texel = false;
};

std::vector<HbaoBlurTap> hbao_blur_taps(int p_half_radius);

struct HbaoTemporalBlend {
	float ao = 1.0f;
	float count = 0.0f;
};

HbaoTemporalBlend hbao_temporal_blend(
		float p_prev_ao, float p_prev_count_texel, float p_cur_ao, bool p_accepted, int p_max_frames);
float hbao_temporal_depth_error(float p_prev_view_depth, float p_prev_aoz_depth);
bool hbao_temporal_accept(float p_mask_texel, float p_prev_view_depth, float p_prev_aoz_depth, float p_threshold);
float hbao_reprojected_transform_depth(float p_world_z, float p_world_w);
float hbao_reprojected_uv_x(float p_clip_x, float p_clip_w);
float hbao_reprojected_uv_y(float p_clip_y, float p_clip_w);

struct HbaoRandomTexel {
	int16_t x = 0;
	int16_t y = 0;
	int16_t z = 0;
	int16_t w = 0;
};

// STAND-IN: the retail PRNG sequence and seed are not in the data; a deterministic 24-bit grid here gives the same
// (cos t, sin t, jitter, 0) structure. Settle: the retail random texture bytes (notes R18-VE-ao A2.3).
std::vector<HbaoRandomTexel> hbao_random_texture(float p_dir_count, int p_texture_width = kHbaoRandomTextureSize,
		int p_texture_height = kHbaoRandomTextureSize, uint32_t p_seed = 0x9e3779b9u);
float hbao_random_angle(float p_u1, float p_dir_count);
float hbao_texel_to_unit(int16_t p_value);

inline constexpr int kSsaoRandomSize = 4;
// SOURCE: notes R18-VE-ao A3 and its checker: the SSAO angle multiplier is 3.14 / 16, not pi / 16.
inline constexpr float kSsaoAngleStep = 3.14f / 16.0f;
// STAND-IN: retail leaves the shader's second radius slot unwritten; zero here makes pass 1 neutral.
// Settle: the constant-buffer residue in retail (notes R18-VE-ao A3, not found).
inline constexpr float kSsaoSecondRadiusScale = 0.0f;
inline constexpr float kSsaoPaddingRadiusScale = 2.0f;

struct SsaoKernelOffset {
	float x = 0.0f;
	float y = 0.0f;
};

std::array<SsaoKernelOffset, 3> ssao_kernel_offsets();
std::array<std::array<uint8_t, 4>, 16> ssao_random_texture();
std::array<uint8_t, 4> ssao_random_texel(int p_perm);
std::array<float, 2> ssao_random_vector(const std::array<uint8_t, 4> &p_texel);
std::array<float, 2> ssao_radius_slots(float p_ssao_radius);
float ssao_radius_scale(float p_depth, float p_depth_raw, float p_radius_slot);
float ssao_max_distance(float p_depth, float p_max_distance_setting);
std::array<float, 2> ssao_pixel_offset(
		const std::array<float, 2> &p_random, const SsaoKernelOffset &p_kernel, float p_radius_scale, float p_res_y);
std::array<float, 2> ssao_st_from_d(float p_d, float p_max_distance);
float ssao_pair_from_st(float p_s_plus, float p_t_plus, float p_s_minus, float p_t_minus);
float ssao_sample_pair(float p_d_plus, float p_d_minus, float p_max_distance);
float ssao_ao(float p_acc0, float p_acc1);
std::array<int, 2> ssao_apply_half_taps(int p_pixel);
float ssao_apply_from_min(float p_min_value, float p_fade);
float ssao_apply_from_values(float p_a, float p_b, float p_c, float p_d, float p_fade);

}
