#pragma once

#include "bf3/render/look_environment.h"

#include <array>
#include <span>
#include <string>
#include <vector>

namespace bf3::render {

// SOURCE: notes R18-VE-bloom-exposure and its checker: luminance 0.30 R + 0.59 G + 0.11 B, log input
// ln(lum + 1e-5), guards 1e-5..10000.0098, target key / (L + 0.001), clamp and adjustment constants below.
inline constexpr std::array<float, 3> kExposureLuminanceWeights{ 0.30f, 0.59f, 0.11f };
inline constexpr float kExposureLuminanceEpsilon = 0.001f;
inline constexpr float kExposureLogOffset = 0.00001f;
inline constexpr float kExposureMinLuminance = 0.00001f;
inline constexpr float kExposureMaxLuminance = 10000.0098f;
inline constexpr float kExposureMinAdjustTime = 0.01f;
inline constexpr int kExposureRingSlots = 4;
inline constexpr int kExposureReductionWidth = 256;
inline constexpr int kExposureReductionHeight = 128;
inline constexpr int kExposureReductionPasses = 9;

struct LookExposure {
	float middle_gray = 0.18f;
	float min_exposure = 1.0f;
	float max_exposure = 1.0f;
	float adjust_time = 0.5f;
	float force_exposure = -1.0f;
	float force_middle_gray = 0.0f;
	bool exposure_clamp_enable = true;
	bool direct_exposure_enable = false;
	bool downsample_log_average_enable = true;
};

struct ExposureState {
	float exposure = 1.0f;
	float luminance = 0.0f;
	bool measured = false;
	float smoothed_target = 0.0f;
};

LookExposure look_exposure_of(const LookFrame &p_frame, const LookGlobalPostProcessSettings &p_post = {});
float exposure_luminance(const LookVec3 &p_mean);
// SOURCE: notes R18-VE-bloom-exposure P2/P3 and its checker: the GPU adds 1e-5 to the luminance (times the scale)
// before a natural log; the CPU reads R and takes the natural exp, the geometric mean of (lum + 1e-5).
float exposure_log_luminance(const LookVec3 &p_pixel, float p_scale = 1.0f);
float exposure_log_average(std::span<const LookVec3> p_pixels, float p_scale = 1.0f);
float exposure_plain_average(std::span<const LookVec3> p_pixels);
float exposure_half_round(float p_value);
bool exposure_luminance_valid(float p_luminance);
float exposure_target_raw(float p_luminance, const LookExposure &p_exposure);
float exposure_target(float p_luminance, const LookExposure &p_exposure);
ExposureState exposure_step(
		const ExposureState &p_previous, float p_luminance, const LookExposure &p_exposure, float p_dt, bool p_reset);

struct ExposureRing {
	std::array<std::array<float, 3>, kExposureRingSlots> slots{};
	int index = 0;
};

// SOURCE: notes R18-VE-bloom-exposure P2/P7 and its checker: the ring slot at the current index is read at the start
// of the frame and overwritten at the end, then the index advances mod 4, so a value is first read four frames later.
std::array<float, 3> exposure_ring_step(ExposureRing &r_ring, const std::array<float, 3> &p_produced);
float exposure_readback_luminance(const std::array<float, 3> &p_slot, bool p_log_mode);

struct ExposureImage {
	int width = 0;
	int height = 0;
	std::vector<LookVec3> pixels;
	LookVec3 &at(int p_x, int p_y) { return pixels[size_t(p_y) * size_t(width) + size_t(p_x)]; }
	const LookVec3 &at(int p_x, int p_y) const { return pixels[size_t(p_y) * size_t(width) + size_t(p_x)]; }
};

ExposureImage exposure_image(int p_width, int p_height, const LookVec3 &p_fill = {});
LookVec3 exposure_bilinear_sample(const ExposureImage &p_image, float p_u, float p_v);
std::vector<LookVec3> exposure_pass0_values(
		const ExposureImage &p_source, bool p_log_mode, float p_luminance_scale = 1.0f);
// SOURCE: notes R18-VE-bloom-exposure P2 and its checker: pass 0 writes 256x128 and passes 1..8 are exact 2x2 box
// averages ending in 1x1, all in half-float targets; the CPU reference rounds every channel to half per pass.
float exposure_reduce_chain_luminance(std::span<const LookVec3> p_pass0_values, bool p_log_mode);
float exposure_box_average_2x1(float p_a, float p_b);
float exposure_box_average_2x2(float p_a, float p_b, float p_c, float p_d);

}
