#pragma once

#include "bf3/render/look_environment.h"

#include <array>
#include <cstdint>
#include <vector>

namespace bf3::render {

// SOURCE: notes R18-VE-bloom-pyramid P3-P8 and its checker: six half-float pyramid levels from half resolution, first
// weight 1 / (N - s), single bilinear downsample, additive ONE/ONE combine, Gaussian 15 sigma 3 blur, final max(F,s).
inline constexpr int kBloomDefaultLevels = 6;
inline constexpr float kBloomBlurSigma = 3.0f;
inline constexpr int kBloomBlurTaps = 15;
inline constexpr float kBloomLdrRangeDefault = 0.05f;

struct LookBloomParams {
	int32_t level_count = kBloomDefaultLevels;
	int32_t final_level = 0;
	bool attenuate_enable = true;
	bool quarter_res_enable = false;
	bool pyramid_enable = true;
	bool hdr_bloom_enable = true;
	float ldr_bloom_range = kBloomLdrRangeDefault;
	bool blur_enable = true;
	int32_t blur_iteration_count = 1;
	float frame_factor = 1.0f;
};

struct LookBloomPlan {
	bool on = false;
	bool pyramid = true;
	bool quarter_res = false;
	bool attenuate_enable = true;
	bool hdr_bloom_enable = true;
	float ldr_bloom_range = kBloomLdrRangeDefault;
	bool blur_on = true;
	int32_t blur_iterations = 1;
	int32_t level_count = kBloomDefaultLevels;
	int32_t first_level = 0;
	int32_t final_level = 0;
	float frame_factor = 1.0f;
	float first_weight = 1.0f;
	LookVec3 bloom_scale{};
	LookVec3 composite_scale{};
};

LookBloomPlan look_bloom_plan(const LookFrame &p_frame, const LookGlobalPostProcessSettings &p_post = {},
		float p_frame_factor = 1.0f);
std::array<int, 2> bloom_level_size(int p_width, int p_height, int p_level);

struct BloomImage {
	int width = 0;
	int height = 0;
	std::vector<float> data;
	float &at(int p_x, int p_y) { return data[size_t(p_y) * size_t(width) + size_t(p_x)]; }
	float at(int p_x, int p_y) const { return data[size_t(p_y) * size_t(width) + size_t(p_x)]; }
};

BloomImage bloom_image(int p_width, int p_height, float p_fill = 0.0f);
float bloom_sample_bilinear(const BloomImage &p_image, float p_u, float p_v);
float bloom_sample_zero_border(const BloomImage &p_image, float p_u, float p_v);
float bloom_blur_kernel_weight(int p_offset);
std::array<float, kBloomBlurTaps> bloom_gaussian_weights();

struct BloomFoldedTap {
	float offset = 0.0f;
	float weight = 0.0f;
};

// SOURCE: notes R18-VE-bloom-pyramid P6 and its checker: the 15 Gaussian weights fold into 7 bilinear pairs plus the
// single +7 tap, offset in destination texels, weight pair sum; the kernel is unchanged and clamped at >= 0.
std::array<BloomFoldedTap, 8> bloom_folded_taps();
BloomImage bloom_downsample_tex2d(const BloomImage &p_source, int p_width, int p_height, float p_weight);
BloomImage bloom_downsample_quarter(const BloomImage &p_source, int p_width, int p_height, float p_weight);
void bloom_upsample_add(BloomImage &r_destination, const BloomImage &p_source);
void bloom_blur_1d(BloomImage &r_image, bool p_horizontal);
void bloom_blur(BloomImage &r_image);
void bloom_blur_iterations(BloomImage &r_image, int p_iterations);
float bloom_composite_channel(float p_scene, float p_bloom_texel, float p_scale, float p_exposure);

// SOURCE: notes R18-VE-bloom-pyramid P4-P5: downsampling runs s..N-1, then the combine loop runs N-1 down to s adding the
// next level and blurring each level; level k holds size W >> (k + 1), min 1.
std::vector<BloomImage> bloom_build_pyramid(const BloomImage &p_scene, const LookBloomParams &p_params);
BloomImage bloom_build_non_pyramid(const BloomImage &p_scene, const LookBloomParams &p_params);

struct LookExposureMeterSource {
	bool metered = true;
	bool from_bloom = false;
	int32_t bloom_level = 0;
	float luminance_scale = 1.0f;
	bool log_mode = true;
};

// SOURCE: notes R18-VE-bloom-exposure P1 and its checker: bloom on and DownsampleAverageFromBloomEnable meters the
// final pyramid level max(FinalLevel, s) with LdrBloomRange when HDR bloom is off; otherwise the scene at scale 1.
LookExposureMeterSource look_exposure_meter_source(
		const LookBloomPlan &p_bloom, const LookGlobalPostProcessSettings &p_post);

}
