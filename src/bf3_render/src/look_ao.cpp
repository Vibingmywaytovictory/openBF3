#include "bf3/render/look_ao.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace bf3::render {

namespace {

constexpr float kPiF = 3.14159265358979323846f;

float sat(float p_x) {
	return std::clamp(p_x, 0.0f, 1.0f);
}

float sign_or_zero(float p_x) {
	return p_x > 0.0f ? 1.0f : (p_x < 0.0f ? -1.0f : 0.0f);
}

}

float hbao_screen_radius(float p_focal_x, float p_radius, int p_width, float p_depth) {
	if (!(p_depth > 0.0f)) {
		return p_depth < 0.0f ? std::numeric_limits<float>::infinity() : 0.0f;
	}
	return p_focal_x * p_radius * 0.5f * float(p_width) / p_depth;
}

HbaoStepPlan hbao_step_plan(
		float p_screen_radius_px, float p_step_limit, float p_footprint, int p_width, float p_rand_z) {
	HbaoStepPlan out;
	if (p_screen_radius_px < 1.0f) {
		out.early_out = true;
		return out;
	}
	out.n = std::min(p_screen_radius_px, p_step_limit);
	out.step_px = p_screen_radius_px / (out.n + 1.0f);
	out.max_step_px = float(p_width) * p_footprint;
	const float k = out.max_step_px / out.step_px;
	if (k < out.n) {
		out.n = std::max(std::floor(k + p_rand_z + 0.5f), 1.0f);
		out.step_px = out.max_step_px / out.n;
	}
	return out;
}

HbaoBasis hbao_basis(const core::Vec3 &p_center, const core::Vec3 &p_left, const core::Vec3 &p_right,
		const core::Vec3 &p_up, const core::Vec3 &p_down, float p_aspect_h_over_w) {
	const auto diff = [](const core::Vec3 &p_a, const core::Vec3 &p_b) {
		return core::Vec3{ p_a.x - p_b.x, p_a.y - p_b.y, p_a.z - p_b.z };
	};
	const auto len2 = [](const core::Vec3 &p_v) { return p_v.x * p_v.x + p_v.y * p_v.y + p_v.z * p_v.z; };
	const core::Vec3 right = diff(p_right, p_center);
	const core::Vec3 left = diff(p_center, p_left);
	const core::Vec3 up = diff(p_up, p_center);
	const core::Vec3 down = diff(p_center, p_down);
	HbaoBasis out;
	out.xb = len2(right) < len2(left) ? right : left;
	out.yb = len2(up) < len2(down) ? up : down;
	out.yb.y *= p_aspect_h_over_w;
	return out;
}

float hbao_basis_length(const HbaoBasis &p_basis) {
	const float x2 = p_basis.xb.x * p_basis.xb.x + p_basis.xb.y * p_basis.xb.y + p_basis.xb.z * p_basis.xb.z;
	const float y2 = p_basis.yb.x * p_basis.yb.x + p_basis.yb.y * p_basis.yb.y + p_basis.yb.z * p_basis.yb.z;
	return std::sqrt(std::max(x2, y2));
}

core::Vec3 hbao_view_position(float p_depth, float p_ndc_x, float p_ndc_y, float p_focal_x, float p_focal_y) {
	return core::Vec3{ p_depth * p_ndc_x / p_focal_x, p_depth * p_ndc_y / p_focal_y, p_depth };
}

float hbao_angle_bias_rad(float p_angle_bias_deg) {
	return p_angle_bias_deg * kPiF / 180.0f;
}

float hbao_tan_bias(float p_angle_bias_deg) {
	return std::tan(hbao_angle_bias_rad(p_angle_bias_deg) + kHbaoAngleBiasEpsilon);
}

float hbao_contrast_factor(float p_contrast, float p_angle_bias_deg) {
	const float s = std::sin(hbao_angle_bias_rad(p_angle_bias_deg));
	const float denom = 1.0f - s;
	return denom != 0.0f ? p_contrast / denom : p_contrast;
}

float hbao_sin_from_tan(float p_tan) {
	if (!std::isfinite(p_tan) || std::fabs(p_tan) > 1e30f) {
		return sign_or_zero(p_tan);
	}
	return p_tan / std::sqrt(1.0f + p_tan * p_tan);
}

float hbao_tangent_tan(const HbaoBasis &p_basis, float p_px, float p_py) {
	const float tx = p_px * p_basis.xb.x + p_py * p_basis.yb.x;
	const float ty = p_px * p_basis.xb.y + p_py * p_basis.yb.y;
	const float tz = p_px * p_basis.xb.z + p_py * p_basis.yb.z;
	const float len = std::sqrt(tx * tx + ty * ty);
	if (len <= 1e-20f) {
		return tz < 0.0f ? std::numeric_limits<float>::infinity()
						 : (tz > 0.0f ? -std::numeric_limits<float>::infinity() : 0.0f);
	}
	return -tz / len;
}

float hbao_tan_elevation(float p_center_z, float p_sample_z, float p_horizontal_distance) {
	if (p_horizontal_distance <= 1e-20f) {
		return p_center_z >= p_sample_z ? std::numeric_limits<float>::infinity()
										: -std::numeric_limits<float>::infinity();
	}
	return (p_center_z - p_sample_z) / p_horizontal_distance;
}

float hbao_direction_quality1(const HbaoBasis &p_basis, int p_step_x, int p_step_y,
		std::span<const HbaoSample> p_samples, float p_tan_bias) {
	float horizon_tan = hbao_tangent_tan(p_basis, float(p_step_x), float(p_step_y)) + p_tan_bias;
	float acc = 0.0f;
	if (p_samples.empty()) {
		return acc;
	}
	const HbaoSample &first = p_samples[0];
	if (first.in_range && horizon_tan < first.tan_elev) {
		const float sin_tan = hbao_sin_from_tan(
				hbao_tangent_tan(p_basis, float(first.offset_x), float(first.offset_y)) + p_tan_bias);
		const float sin_elev = hbao_sin_from_tan(first.tan_elev);
		acc += first.weight * (sin_elev - sin_tan);
		horizon_tan = first.tan_elev;
	}
	for (size_t i = 1; i < p_samples.size(); ++i) {
		const HbaoSample &sample = p_samples[i];
		if (!sample.in_range || !(horizon_tan < sample.tan_elev)) {
			continue;
		}
		const float sin_elev = hbao_sin_from_tan(sample.tan_elev);
		const float sin_prev = hbao_sin_from_tan(horizon_tan);
		acc += sample.weight * (sin_elev - sin_prev);
		horizon_tan = sample.tan_elev;
	}
	return acc;
}

float hbao_direction_quality2(const HbaoBasis &p_basis, int p_initial_x, int p_initial_y,
		std::span<const HbaoQuality2Sample> p_samples, float p_tan_bias) {
	float horizon_tan = hbao_tangent_tan(p_basis, float(p_initial_x), float(p_initial_y)) + p_tan_bias;
	float prev_diff = 0.0f;
	float acc = 0.0f;
	for (const HbaoQuality2Sample &sample : p_samples) {
		if (!sample.in_range || !(horizon_tan < sample.tan_elev)) {
			continue;
		}
		const float sin_elev = hbao_sin_from_tan(sample.tan_elev);
		const float diff = sin_elev - sample.sin_tan;
		acc += sample.weight * (diff - prev_diff);
		prev_diff = diff;
		horizon_tan = sample.tan_elev;
	}
	return acc;
}

float hbao_ao_quality12(float p_sum_acc, float p_contrast, float p_angle_bias_deg) {
	return 1.0f - hbao_contrast_factor(p_contrast, p_angle_bias_deg) * p_sum_acc / 6.0f;
}

float hbao_pack_depth(float p_linear_depth, float p_sharpness) {
	return p_linear_depth * p_sharpness * (4.0f - 3.0f * sat(p_linear_depth - 2.0f));
}

float hbao_blur_k(int p_m, int p_h) {
	const float denom = float(2 * p_h + 1);
	return 2.0f * float(p_m * p_m) / (denom * denom);
}

float hbao_blur_weight(float p_depth_delta, int p_m, int p_h) {
	return std::exp(-(p_depth_delta * p_depth_delta) - hbao_blur_k(p_m, p_h));
}

float hbao_vertical_power(float p_ao, float p_power) {
	const float c = sat(p_ao);
	if (c <= 0.0f) {
		return 0.0f;
	}
	return std::pow(c, p_power);
}

bool hbao_noise_mask(const float p_raw_ao[9], float p_threshold2) {
	for (int i = 0; i < 9; ++i) {
		if (!(p_raw_ao[i] < p_threshold2)) {
			return false;
		}
	}
	return true;
}

std::vector<HbaoBlurTap> hbao_blur_taps(int p_half_radius) {
	static constexpr int kMaxHalfM[8] = { 0, 2, 3, 6, 7, 8, 11, 14 };
	std::vector<HbaoBlurTap> out;
	const int h = std::clamp(p_half_radius, 1, 7);
	for (int m = 1; m <= h; ++m) {
		out.push_back(HbaoBlurTap{ m, float(m), false });
	}
	for (int m = h + 1; m <= kMaxHalfM[h]; m += 2) {
		out.push_back(HbaoBlurTap{ m, float(m) + 0.5f, true });
	}
	return out;
}

HbaoTemporalBlend hbao_temporal_blend(
		float p_prev_ao, float p_prev_count_texel, float p_cur_ao, bool p_accepted, int p_max_frames) {
	HbaoTemporalBlend out;
	if (!p_accepted) {
		out.ao = p_cur_ao;
		out.count = 0.0f;
		return out;
	}
	const int prev_count = std::clamp(int(std::lround(p_prev_count_texel * 255.0f)), 0, std::max(p_max_frames, 0));
	const float c = float(prev_count);
	out.ao = (c * p_prev_ao + p_cur_ao) / (c + 1.0f);
	out.count = float(std::min(prev_count + 1, std::max(p_max_frames, 0)));
	return out;
}

float hbao_temporal_depth_error(float p_prev_view_depth, float p_prev_aoz_depth) {
	if (p_prev_aoz_depth == 0.0f) {
		return std::numeric_limits<float>::infinity();
	}
	return 1.0f - p_prev_view_depth / p_prev_aoz_depth;
}

bool hbao_temporal_accept(float p_mask_texel, float p_prev_view_depth, float p_prev_aoz_depth, float p_threshold) {
	if (p_mask_texel != 0.0f) {
		return false;
	}
	const float e = hbao_temporal_depth_error(p_prev_view_depth, p_prev_aoz_depth);
	return std::fabs(e) < p_threshold;
}

float hbao_reprojected_transform_depth(float p_world_z, float p_world_w) {
	return p_world_w != 0.0f ? p_world_z / p_world_w : 0.0f;
}

float hbao_reprojected_uv_x(float p_clip_x, float p_clip_w) {
	return p_clip_w != 0.0f ? p_clip_x / p_clip_w * 0.5f + 0.5f : 0.5f;
}

float hbao_reprojected_uv_y(float p_clip_y, float p_clip_w) {
	return p_clip_w != 0.0f ? -p_clip_y / p_clip_w * 0.5f + 0.5f : 0.5f;
}

float hbao_random_angle(float p_u1, float p_dir_count) {
	return p_dir_count > 0.0f ? p_u1 * (2.0f * kPiF / p_dir_count) : 0.0f;
}

float hbao_texel_to_unit(int16_t p_value) {
	return float(p_value) / 32767.0f;
}

std::vector<HbaoRandomTexel> hbao_random_texture(float p_dir_count, int p_texture_width, int p_texture_height,
		uint32_t p_seed) {
	uint32_t state = p_seed != 0u ? p_seed : 1u;
	const auto next_unit = [&state]() {
		state ^= state << 13;
		state ^= state >> 17;
		state ^= state << 5;
		const uint32_t bits = (state >> 7) & 0xffffffu;
		return float(double(bits + 1u) / double(1u << 24));
	};
	const auto to_snorm = [](float p_v) {
		return int16_t(std::clamp(int(std::lround(p_v * 32767.0f)), -32767, 32767));
	};
	std::vector<HbaoRandomTexel> out;
	out.reserve(size_t(std::max(p_texture_width, 0)) * size_t(std::max(p_texture_height, 0)));
	for (int i = 0; i < p_texture_width * p_texture_height; ++i) {
		const float u1 = next_unit();
		const float u2 = next_unit();
		const float t = hbao_random_angle(u1, p_dir_count);
		HbaoRandomTexel texel;
		texel.x = to_snorm(std::cos(t));
		texel.y = to_snorm(std::sin(t));
		texel.z = to_snorm(u2);
		texel.w = 0;
		out.push_back(texel);
	}
	return out;
}

std::array<SsaoKernelOffset, 3> ssao_kernel_offsets() {
	return { SsaoKernelOffset{ 0.0f, 0.0390625f }, SsaoKernelOffset{ 0.05f, 0.0296875f },
		SsaoKernelOffset{ 0.015625f, -0.0078125f } };
}

std::array<uint8_t, 4> ssao_random_texel(int p_perm) {
	const float angle = float(p_perm) * kSsaoAngleStep;
	const auto byte_of = [](float p_unit) {
		const int v = int(std::floor(127.0f * p_unit + 128.0f + 0.5f));
		return uint8_t(std::clamp(v, 0, 255));
	};
	return { byte_of(std::sin(angle)), byte_of(std::cos(angle)), 0, 0 };
}

std::array<std::array<uint8_t, 4>, 16> ssao_random_texture() {
	static constexpr std::array<int, 16> kPerm{ 4, 1, 3, 7, 8, 11, 15, 6, 10, 2, 14, 5, 0, 13, 12, 9 };
	std::array<std::array<uint8_t, 4>, 16> out{};
	for (size_t k = 0; k < out.size(); ++k) {
		out[k] = ssao_random_texel(kPerm[k]);
	}
	return out;
}

std::array<float, 2> ssao_random_vector(const std::array<uint8_t, 4> &p_texel) {
	return { 2.0f * float(p_texel[0]) / 255.0f - 1.0f, 2.0f * float(p_texel[1]) / 255.0f - 1.0f };
}

std::array<float, 2> ssao_radius_slots(float p_ssao_radius) {
	return { 5.0f * p_ssao_radius, kSsaoSecondRadiusScale * p_ssao_radius };
}

float ssao_radius_scale(float p_depth, float p_depth_raw, float p_radius_slot) {
	if (p_depth_raw == 0.0f) {
		return 0.0f;
	}
	return std::min(p_depth * p_radius_slot / p_depth_raw, 1.5f);
}

float ssao_max_distance(float p_depth, float p_max_distance_setting) {
	return p_depth * std::min(p_max_distance_setting, 1.0f);
}

std::array<float, 2> ssao_pixel_offset(
		const std::array<float, 2> &p_random, const SsaoKernelOffset &p_kernel, float p_radius_scale, float p_res_y) {
	return { p_radius_scale * p_res_y * (p_random[1] * p_kernel.x + p_random[0] * p_kernel.y),
		p_radius_scale * p_res_y * (-p_random[0] * p_kernel.x + p_random[1] * p_kernel.y) };
}

std::array<float, 2> ssao_st_from_d(float p_d, float p_max_distance) {
	const float s = sat(25.0f * p_d + 0.5f);
	const float t = p_max_distance != 0.0f ? sat((p_d + p_max_distance) / p_max_distance)
										   : (p_d > 0.0f ? 1.0f : 0.0f);
	return { s, t };
}

float ssao_pair_from_st(float p_s_plus, float p_t_plus, float p_s_minus, float p_t_minus) {
	const float u_plus = 0.5f + p_t_plus * (0.5f - p_s_plus);
	const float u_minus = 0.5f + p_t_minus * (0.5f - p_s_minus);
	const float out_plus = sat(u_minus + p_t_plus * (p_s_plus - u_minus));
	const float out_minus = sat(u_plus + p_t_minus * (p_s_minus - u_plus));
	return out_plus + out_minus;
}

float ssao_sample_pair(float p_d_plus, float p_d_minus, float p_max_distance) {
	const std::array<float, 2> plus = ssao_st_from_d(p_d_plus, p_max_distance);
	const std::array<float, 2> minus = ssao_st_from_d(p_d_minus, p_max_distance);
	return ssao_pair_from_st(plus[0], plus[1], minus[0], minus[1]);
}

float ssao_ao(float p_acc0, float p_acc1) {
	return sat(0.5f + std::min(p_acc0, p_acc1) / 6.0f);
}

std::array<int, 2> ssao_apply_half_taps(int p_pixel) {
	const auto floor_half = [](int p_v) { return p_v >= 0 ? p_v / 2 : -((1 - p_v) / 2); };
	return { floor_half(p_pixel + 1), floor_half(p_pixel - 1) };
}

float ssao_apply_from_min(float p_min_value, float p_fade) {
	const float m = sat(p_min_value);
	return 1.0f + p_fade * (sat(m * m * m) - 1.0f);
}

float ssao_apply_from_values(float p_a, float p_b, float p_c, float p_d, float p_fade) {
	return ssao_apply_from_min(std::min(std::min(p_a, p_b), std::min(p_c, p_d)), p_fade);
}

}
