#include "bf3/render/look_exposure.h"

#include "bf3/core/util/format.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace bf3::render {

namespace {

float clamp_exposure(float p_value, const LookExposure &p_exposure) {
	const float lo = p_exposure.min_exposure;
	const float hi = std::max(p_exposure.min_exposure, p_exposure.max_exposure);
	return std::clamp(p_value, lo, hi);
}

double target_raw_double(float p_luminance, const LookExposure &p_exposure) {
	const double mg = p_exposure.force_middle_gray > 0.0f ? double(p_exposure.force_middle_gray)
														 : double(p_exposure.middle_gray);
	return mg / (double(p_luminance) + double(kExposureLuminanceEpsilon));
}

}

LookExposure look_exposure_of(const LookFrame &p_frame, const LookGlobalPostProcessSettings &p_post) {
	LookExposure out;
	out.middle_gray = p_frame.middle_gray;
	out.min_exposure = p_frame.min_exposure;
	out.max_exposure = p_frame.max_exposure;
	out.adjust_time = p_frame.exposure_time;
	out.force_exposure = p_post.force_exposure;
	out.force_middle_gray = p_post.force_middle_gray;
	out.exposure_clamp_enable = p_post.exposure_clamp_enable;
	out.direct_exposure_enable = p_post.direct_exposure_enable;
	out.downsample_log_average_enable = p_post.downsample_log_average_enable;
	return out;
}

// SOURCE: notes R18-VE-bloom-exposure and its checker: the metering luminance weights are (0.30, 0.59, 0.11).
float exposure_luminance(const LookVec3 &p_mean) {
	return kExposureLuminanceWeights[0] * p_mean[0] + kExposureLuminanceWeights[1] * p_mean[1] +
			kExposureLuminanceWeights[2] * p_mean[2];
}

float exposure_log_luminance(const LookVec3 &p_pixel, float p_scale) {
	return float(std::log(double(exposure_luminance(p_pixel) * p_scale + kExposureLogOffset)));
}

float exposure_log_average(std::span<const LookVec3> p_pixels, float p_scale) {
	if (p_pixels.empty()) {
		return 0.0f;
	}
	double sum = 0.0;
	for (const LookVec3 &pixel : p_pixels) {
		sum += double(exposure_log_luminance(pixel, p_scale));
	}
	return float(std::exp(sum / double(p_pixels.size())));
}

float exposure_plain_average(std::span<const LookVec3> p_pixels) {
	if (p_pixels.empty()) {
		return 0.0f;
	}
	LookVec3 mean{};
	for (const LookVec3 &pixel : p_pixels) {
		mean[0] += pixel[0];
		mean[1] += pixel[1];
		mean[2] += pixel[2];
	}
	const float n = float(p_pixels.size());
	mean[0] /= n;
	mean[1] /= n;
	mean[2] /= n;
	return exposure_luminance(mean);
}

float exposure_half_round(float p_value) {
	uint32_t bits = 0;
	std::memcpy(&bits, &p_value, sizeof(bits));
	const uint32_t sign = (bits >> 16) & 0x8000u;
	const uint32_t exp = (bits >> 23) & 0xffu;
	const uint32_t mant = bits & 0x7fffffu;
	uint16_t half = 0;
	if (exp == 0xffu) {
		half = uint16_t(sign | 0x7c00u | (mant != 0u ? 0x200u : 0u));
	} else {
		const int half_exp = int(exp) - 127 + 15;
		if (half_exp >= 31) {
			half = uint16_t(sign | 0x7c00u);
		} else if (half_exp <= 0) {
			if (half_exp < -10) {
				half = uint16_t(sign);
			} else {
				const uint32_t full_mant = mant | 0x800000u;
				const int shift = 14 - half_exp;
				const uint32_t round_bit = 1u << (shift - 1);
				const uint32_t rem = full_mant & ((1u << shift) - 1u);
				uint32_t hm = full_mant >> shift;
				if (rem > round_bit || (rem == round_bit && (hm & 1u) != 0u)) {
					++hm;
				}
				half = uint16_t(sign | hm);
			}
		} else {
			const uint32_t rem = mant & 0x1fffu;
			uint32_t hm = mant >> 13;
			int e = half_exp;
			if (rem > 0x1000u || (rem == 0x1000u && (hm & 1u) != 0u)) {
				++hm;
				if (hm == 0x400u) {
					hm = 0;
					++e;
				}
			}
			if (e >= 31) {
				half = uint16_t(sign | 0x7c00u);
			} else {
				half = uint16_t(sign | (uint32_t(e) << 10) | hm);
			}
		}
	}
	const float f_sign = (half & 0x8000u) != 0u ? -1.0f : 1.0f;
	const int e = int((half >> 10) & 0x1fu);
	const int m = int(half & 0x3ffu);
	if (e == 0) {
		return m == 0 ? f_sign * 0.0f : float(f_sign * std::ldexp(double(m), -24));
	}
	if (e == 31) {
		return m == 0 ? f_sign * std::numeric_limits<float>::infinity() : std::numeric_limits<float>::quiet_NaN();
	}
	return float(f_sign * std::ldexp(double(1024 + m), e - 25));
}

bool exposure_luminance_valid(float p_luminance) {
	return p_luminance >= kExposureMinLuminance && p_luminance <= kExposureMaxLuminance;
}

float exposure_target_raw(float p_luminance, const LookExposure &p_exposure) {
	return float(target_raw_double(p_luminance, p_exposure));
}

float exposure_target(float p_luminance, const LookExposure &p_exposure) {
	const float raw = exposure_target_raw(p_luminance, p_exposure);
	return p_exposure.exposure_clamp_enable ? clamp_exposure(raw, p_exposure) : raw;
}

ExposureState exposure_step(
		const ExposureState &p_previous, float p_luminance, const LookExposure &p_exposure, float p_dt, bool p_reset) {
	ExposureState out = p_previous;
	if (p_exposure.force_exposure != -1.0f) {
		out.exposure = p_exposure.force_exposure;
		out.smoothed_target = p_exposure.force_exposure;
		return out;
	}
	if (!exposure_luminance_valid(p_luminance)) {
		if (p_exposure.exposure_clamp_enable) {
			out.exposure = clamp_exposure(out.exposure, p_exposure);
		}
		return out;
	}
	const double raw = target_raw_double(p_luminance, p_exposure);
	const float raw_float = float(raw);
	const float target = p_exposure.exposure_clamp_enable ? clamp_exposure(raw_float, p_exposure) : raw_float;
	const bool blend = !p_exposure.direct_exposure_enable && p_exposure.adjust_time > kExposureMinAdjustTime &&
			!p_reset && p_previous.measured;
	if (blend) {
		const double f = std::clamp(double(p_dt) / double(p_exposure.adjust_time), 0.0, 1.0);
		out.exposure = float(double(p_previous.exposure) * (1.0 - f) + double(target) * f);
		out.smoothed_target = float(double(p_previous.smoothed_target) * (1.0 - f) + double(raw) * f);
	} else {
		out.exposure = target;
		out.smoothed_target = raw_float;
	}
	if (p_exposure.exposure_clamp_enable) {
		out.exposure = clamp_exposure(out.exposure, p_exposure);
	}
	out.luminance = p_luminance;
	out.measured = true;
	return out;
}

std::string exposure_step_glsl() {
	return core::fmt("const vec3 kExposureWeights = vec3(%.9g, %.9g, %.9g);\n"
					 "vec4 exposure_step(vec4 previous, vec3 mean, float middle_gray, float min_exposure, float "
					 "max_exposure, float adjust_time, float dt, bool reset) {\n"
					 "\tfloat luminance = dot(mean, kExposureWeights);\n"
					 "\tif (!(luminance >= %.9g && luminance <= %.9g)) {\n"
					 "\t\treturn previous;\n"
					 "\t}\n"
					 "\tfloat raw = middle_gray / (luminance + %.9g);\n"
					 "\tfloat target = clamp(raw, min_exposure, max(min_exposure, max_exposure));\n"
					 "\tbool blend = adjust_time > %.9g && !reset && previous.z > 0.5;\n"
					 "\tfloat f = blend ? min(max(dt, 0.0) / adjust_time, 1.0) : 1.0;\n"
					 "\tfloat exposure = blend ? previous.x * (1.0 - f) + target * f : target;\n"
					 "\texposure = clamp(exposure, min_exposure, max(min_exposure, max_exposure));\n"
					 "\treturn vec4(exposure, luminance, 1.0, blend ? previous.w * (1.0 - f) + raw * f : raw);\n"
					 "}\n",
			double(kExposureLuminanceWeights[0]), double(kExposureLuminanceWeights[1]),
			double(kExposureLuminanceWeights[2]), double(kExposureMinLuminance), double(kExposureMaxLuminance),
			double(kExposureLuminanceEpsilon), double(kExposureMinAdjustTime));
}

std::array<float, 3> exposure_ring_step(ExposureRing &r_ring, const std::array<float, 3> &p_produced) {
	const int at = ((r_ring.index % kExposureRingSlots) + kExposureRingSlots) % kExposureRingSlots;
	const std::array<float, 3> read = r_ring.slots[size_t(at)];
	r_ring.slots[size_t(at)] = p_produced;
	r_ring.index = (at + 1) % kExposureRingSlots;
	return read;
}

float exposure_readback_luminance(const std::array<float, 3> &p_slot, bool p_log_mode) {
	if (p_log_mode) {
		return float(std::exp(double(p_slot[0])));
	}
	return kExposureLuminanceWeights[0] * p_slot[0] + kExposureLuminanceWeights[1] * p_slot[1] +
			kExposureLuminanceWeights[2] * p_slot[2];
}

ExposureImage exposure_image(int p_width, int p_height, const LookVec3 &p_fill) {
	ExposureImage out;
	out.width = std::max(p_width, 0);
	out.height = std::max(p_height, 0);
	out.pixels.assign(size_t(out.width) * size_t(out.height), p_fill);
	return out;
}

LookVec3 exposure_bilinear_sample(const ExposureImage &p_image, float p_u, float p_v) {
	if (p_image.width <= 0 || p_image.height <= 0) {
		return {};
	}
	const float x = p_u * float(p_image.width) - 0.5f;
	const float y = p_v * float(p_image.height) - 0.5f;
	const int x0 = int(std::floor(x));
	const int y0 = int(std::floor(y));
	const float fx = x - float(x0);
	const float fy = y - float(y0);
	const auto fetch = [&](int p_x, int p_y) {
		return p_image.at(std::clamp(p_x, 0, p_image.width - 1), std::clamp(p_y, 0, p_image.height - 1));
	};
	const LookVec3 a0 = fetch(x0, y0);
	const LookVec3 a1 = fetch(x0 + 1, y0);
	const LookVec3 b0 = fetch(x0, y0 + 1);
	const LookVec3 b1 = fetch(x0 + 1, y0 + 1);
	LookVec3 out;
	for (size_t c = 0; c < 3; ++c) {
		const float a = a0[c] * (1.0f - fx) + a1[c] * fx;
		const float b = b0[c] * (1.0f - fx) + b1[c] * fx;
		out[c] = a * (1.0f - fy) + b * fy;
	}
	return out;
}

std::vector<LookVec3> exposure_pass0_values(
		const ExposureImage &p_source, bool p_log_mode, float p_luminance_scale) {
	std::vector<LookVec3> out(size_t(kExposureReductionWidth) * size_t(kExposureReductionHeight));
	for (int j = 0; j < kExposureReductionHeight; ++j) {
		const float v = (float(j) + 0.5f) / float(kExposureReductionHeight);
		for (int i = 0; i < kExposureReductionWidth; ++i) {
			const float u = (float(i) + 0.5f) / float(kExposureReductionWidth);
			const LookVec3 sample = exposure_bilinear_sample(p_source, u, v);
			LookVec3 &dst = out[size_t(j) * size_t(kExposureReductionWidth) + size_t(i)];
			if (p_log_mode) {
				const float lum = exposure_luminance(sample) * p_luminance_scale;
				const float y = float(std::log(double(lum + kExposureLogOffset)));
				dst = { y, y, y };
			} else {
				dst = sample;
			}
		}
	}
	return out;
}

float exposure_box_average_2x1(float p_a, float p_b) {
	return 0.5f * (p_a + p_b);
}

float exposure_box_average_2x2(float p_a, float p_b, float p_c, float p_d) {
	return 0.25f * (p_a + p_b + p_c + p_d);
}

float exposure_reduce_chain_luminance(std::span<const LookVec3> p_pass0_values, bool p_log_mode) {
	if (p_pass0_values.size() != size_t(kExposureReductionWidth) * size_t(kExposureReductionHeight)) {
		return 0.0f;
	}
	std::vector<LookVec3> current(p_pass0_values.begin(), p_pass0_values.end());
	int width = kExposureReductionWidth;
	int height = kExposureReductionHeight;
	for (int pass = 1; pass < kExposureReductionPasses - 1; ++pass) {
		const int next_w = width / 2;
		const int next_h = height / 2;
		std::vector<LookVec3> next(size_t(next_w) * size_t(next_h));
		for (int y = 0; y < next_h; ++y) {
			for (int x = 0; x < next_w; ++x) {
				const LookVec3 &a = current[size_t(2 * y) * size_t(width) + size_t(2 * x)];
				const LookVec3 &b = current[size_t(2 * y) * size_t(width) + size_t(2 * x + 1)];
				const LookVec3 &c = current[size_t(2 * y + 1) * size_t(width) + size_t(2 * x)];
				const LookVec3 &d = current[size_t(2 * y + 1) * size_t(width) + size_t(2 * x + 1)];
				LookVec3 &dst = next[size_t(y) * size_t(next_w) + size_t(x)];
				for (size_t ch = 0; ch < 3; ++ch) {
					dst[ch] = exposure_box_average_2x2(a[ch], b[ch], c[ch], d[ch]);
				}
			}
		}
		current = std::move(next);
		width = next_w;
		height = next_h;
	}
	const LookVec3 a = current[0];
	const LookVec3 b = current[1];
	LookVec3 reduced;
	for (size_t ch = 0; ch < 3; ++ch) {
		reduced[ch] = exposure_box_average_2x1(a[ch], b[ch]);
	}
	return exposure_readback_luminance({ reduced[0], reduced[1], reduced[2] }, p_log_mode);
}

}
