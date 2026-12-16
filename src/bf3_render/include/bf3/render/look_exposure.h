#pragma once

#include "bf3/render/look_environment.h"

#include <array>
#include <span>
#include <string>

namespace bf3::render {

// SOURCE: notes Q1 2 to 4 and its checker: luminance 0.30 R + 0.59 G + 0.11 B, exposure key / (luminance + 0.001), no
// update outside 1e-5..1e4, and the blend only above 0.01 s adjust time; the five constants below.
inline constexpr std::array<float, 3> kExposureLuminanceWeights{ 0.30f, 0.59f, 0.11f };
inline constexpr float kExposureLuminanceEpsilon = 0.001f;
inline constexpr float kExposureMinLuminance = 0.00001f;
inline constexpr float kExposureMaxLuminance = 10000.0f;
inline constexpr float kExposureMinAdjustTime = 0.01f;

struct LookExposure {
	float middle_gray = 0.18f;
	float min_exposure = 1.0f;
	float max_exposure = 1.0f;
	float adjust_time = 0.5f;
};

struct ExposureState {
	float exposure = 1.0f;
	float luminance = 0.0f;
	bool measured = false;
};

LookExposure look_exposure_of(const LookFrame &p_frame);
float exposure_luminance(const LookVec3 &p_mean);
// SOURCE: notes R17-VE-bloom-ao B5 and its checker: GlobalPostProcessSettings.DownsampleLogAverageEnable defaults true,
// metering exp2 of the mean log2 of each texel's luminance dot(rgb, (0.3, 0.59, 0.11)).
// STAND-IN: black floors at kExposureMinLuminance. Settle: the averaging routine's floor read (B5).
float exposure_log_luminance(const LookVec3 &p_pixel);
float exposure_log_average(std::span<const LookVec3> p_pixels);
bool exposure_luminance_valid(float p_luminance);
float exposure_target(float p_luminance, const LookExposure &p_exposure);
ExposureState exposure_step(
		const ExposureState &p_previous, float p_luminance, const LookExposure &p_exposure, float p_dt, bool p_reset);

std::string exposure_step_glsl();

}
