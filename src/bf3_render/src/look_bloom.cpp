#include "bf3/render/look_bloom.h"

#include <algorithm>
#include <cmath>

namespace bf3::render {

namespace {

int clamp_level_count(int p_count) {
	return std::clamp(p_count, 1, 8);
}

int first_level_of(const LookBloomParams &p_params) {
	return p_params.quarter_res_enable ? 1 : 0;
}

float first_level_weight(const LookBloomParams &p_params, int p_first_level, int p_levels) {
	if (!p_params.pyramid_enable) {
		return 1.0f;
	}
	const float attenuation = p_params.attenuate_enable ? 1.0f / float(std::max(p_levels - p_first_level, 1)) : 1.0f;
	const float ldr = p_params.hdr_bloom_enable ? 1.0f : 1.0f / std::max(p_params.ldr_bloom_range, 1e-6f);
	return attenuation * p_params.frame_factor * ldr;
}

}

std::array<int, 2> bloom_level_size(int p_width, int p_height, int p_level) {
	const int shift = std::clamp(p_level + 1, 0, 30);
	return { std::max(1, p_width >> shift), std::max(1, p_height >> shift) };
}

BloomImage bloom_image(int p_width, int p_height, float p_fill) {
	BloomImage out;
	out.width = std::max(p_width, 0);
	out.height = std::max(p_height, 0);
	out.data.assign(size_t(out.width) * size_t(out.height), p_fill);
	return out;
}

float bloom_sample_bilinear(const BloomImage &p_image, float p_u, float p_v) {
	if (p_image.width <= 0 || p_image.height <= 0) {
		return 0.0f;
	}
	const float x = p_u * float(p_image.width) - 0.5f;
	const float y = p_v * float(p_image.height) - 0.5f;
	const int x0 = int(std::floor(x));
	const int y0 = int(std::floor(y));
	const float fx = x - float(x0);
	const float fy = y - float(y0);
	const auto fetch = [&](int p_x, int p_y) {
		const int cx = std::clamp(p_x, 0, p_image.width - 1);
		const int cy = std::clamp(p_y, 0, p_image.height - 1);
		return p_image.at(cx, cy);
	};
	const float a = fetch(x0, y0) * (1.0f - fx) + fetch(x0 + 1, y0) * fx;
	const float b = fetch(x0, y0 + 1) * (1.0f - fx) + fetch(x0 + 1, y0 + 1) * fx;
	return a * (1.0f - fy) + b * fy;
}

float bloom_sample_zero_border(const BloomImage &p_image, float p_u, float p_v) {
	if (p_image.width <= 0 || p_image.height <= 0) {
		return 0.0f;
	}
	const float x = p_u * float(p_image.width) - 0.5f;
	const float y = p_v * float(p_image.height) - 0.5f;
	const int x0 = int(std::floor(x));
	const int y0 = int(std::floor(y));
	const float fx = x - float(x0);
	const float fy = y - float(y0);
	const auto fetch = [&](int p_x, int p_y) {
		if (p_x < 0 || p_y < 0 || p_x >= p_image.width || p_y >= p_image.height) {
			return 0.0f;
		}
		return p_image.at(p_x, p_y);
	};
	const float a = fetch(x0, y0) * (1.0f - fx) + fetch(x0 + 1, y0) * fx;
	const float b = fetch(x0, y0 + 1) * (1.0f - fx) + fetch(x0 + 1, y0 + 1) * fx;
	return a * (1.0f - fy) + b * fy;
}

float bloom_blur_kernel_weight(int p_offset) {
	return std::exp(-float(p_offset * p_offset) / 18.0f);
}

std::array<float, kBloomBlurTaps> bloom_gaussian_weights() {
	std::array<float, kBloomBlurTaps> out{};
	double sum = 0.0;
	for (int i = -7; i <= 7; ++i) {
		const double w = double(bloom_blur_kernel_weight(i));
		out[size_t(i + 7)] = float(w);
		sum += w;
	}
	for (float &w : out) {
		w = float(double(w) / sum);
	}
	return out;
}

std::array<BloomFoldedTap, 8> bloom_folded_taps() {
	const std::array<float, kBloomBlurTaps> w = bloom_gaussian_weights();
	std::array<BloomFoldedTap, 8> out{};
	for (int m = 0; m < 7; ++m) {
		const int base = -7 + 2 * m;
		const float a = w[size_t(base + 7)];
		const float b = w[size_t(base + 1 + 7)];
		const float sum = a + b;
		const float frac = sum > 0.0f ? b / sum : 0.0f;
		out[size_t(m)].offset = float(base) + frac;
		out[size_t(m)].weight = sum;
	}
	out[7].offset = 7.0f;
	out[7].weight = w[14];
	return out;
}

BloomImage bloom_downsample_tex2d(const BloomImage &p_source, int p_width, int p_height, float p_weight) {
	BloomImage out = bloom_image(p_width, p_height, 0.0f);
	for (int y = 0; y < p_height; ++y) {
		const float v = (float(y) + 0.5f) / float(p_height);
		for (int x = 0; x < p_width; ++x) {
			const float u = (float(x) + 0.5f) / float(p_width);
			out.at(x, y) = bloom_sample_bilinear(p_source, u, v) * p_weight;
		}
	}
	return out;
}

BloomImage bloom_downsample_quarter(const BloomImage &p_source, int p_width, int p_height, float p_weight) {
	BloomImage out = bloom_image(p_width, p_height, 0.0f);
	const float du = 1.0f / (4.0f * float(std::max(p_width, 1)));
	const float dv = 1.0f / (4.0f * float(std::max(p_height, 1)));
	for (int y = 0; y < p_height; ++y) {
		const float v = (float(y) + 0.5f) / float(p_height);
		for (int x = 0; x < p_width; ++x) {
			const float u = (float(x) + 0.5f) / float(p_width);
			const float sum = bloom_sample_bilinear(p_source, u - du, v - dv) +
					bloom_sample_bilinear(p_source, u + du, v - dv) +
					bloom_sample_bilinear(p_source, u - du, v + dv) +
					bloom_sample_bilinear(p_source, u + du, v + dv);
			out.at(x, y) = sum * 0.25f * p_weight;
		}
	}
	return out;
}

void bloom_upsample_add(BloomImage &r_destination, const BloomImage &p_source) {
	for (int y = 0; y < r_destination.height; ++y) {
		const float v = (float(y) + 0.5f) / float(r_destination.height);
		for (int x = 0; x < r_destination.width; ++x) {
			const float u = (float(x) + 0.5f) / float(r_destination.width);
			r_destination.at(x, y) += bloom_sample_bilinear(p_source, u, v);
		}
	}
}

void bloom_blur_1d(BloomImage &r_image, bool p_horizontal) {
	if (r_image.width <= 0 || r_image.height <= 0) {
		return;
	}
	const std::array<float, kBloomBlurTaps> w = bloom_gaussian_weights();
	BloomImage out = bloom_image(r_image.width, r_image.height, 0.0f);
	for (int y = 0; y < r_image.height; ++y) {
		for (int x = 0; x < r_image.width; ++x) {
			float sum = 0.0f;
			for (int i = -7; i <= 7; ++i) {
				const int sx = p_horizontal ? x + i : x;
				const int sy = p_horizontal ? y : y + i;
				if (sx < 0 || sy < 0 || sx >= r_image.width || sy >= r_image.height) {
					continue;
				}
				sum += w[size_t(i + 7)] * r_image.at(sx, sy);
			}
			out.at(x, y) = std::max(sum, 0.0f);
		}
	}
	r_image = std::move(out);
}

void bloom_blur(BloomImage &r_image) {
	bloom_blur_1d(r_image, true);
	bloom_blur_1d(r_image, false);
}

void bloom_blur_iterations(BloomImage &r_image, int p_iterations) {
	for (int i = 0; i < p_iterations; ++i) {
		bloom_blur(r_image);
	}
}

float bloom_composite_channel(float p_scene, float p_bloom_texel, float p_scale, float p_exposure) {
	return (p_scene + p_bloom_texel * p_scale) * p_exposure;
}

LookBloomPlan look_bloom_plan(const LookFrame &p_frame, const LookGlobalPostProcessSettings &p_post, float p_frame_factor) {
	LookBloomPlan out;
	const bool force = !(p_post.force_bloom_scale[0] == -1.0f && p_post.force_bloom_scale[1] == -1.0f &&
			p_post.force_bloom_scale[2] == -1.0f);
	for (size_t c = 0; c < 3; ++c) {
		out.bloom_scale[c] = force ? p_post.force_bloom_scale[c] : p_frame.bloom[c];
	}
	const bool finite_scale = std::isfinite(out.bloom_scale[0]) && std::isfinite(out.bloom_scale[1]) &&
			std::isfinite(out.bloom_scale[2]);
	const float sum2 = out.bloom_scale[0] * out.bloom_scale[0] + out.bloom_scale[1] * out.bloom_scale[1] +
			out.bloom_scale[2] * out.bloom_scale[2];
	out.on = p_post.bloom_enable && finite_scale && sum2 > 0.0f;
	out.pyramid = p_post.bloom_pyramid_enable;
	out.quarter_res = p_post.bloom_quarter_res_enable;
	out.attenuate_enable = p_post.bloom_pyramid_attenuate_enable;
	out.hdr_bloom_enable = p_post.hdr_bloom_enable;
	out.ldr_bloom_range = p_post.ldr_bloom_range;
	out.blur_on = p_post.bloom_blur_enable && p_post.bloom_blur_iteration_count > 0;
	out.blur_iterations = std::max(p_post.bloom_blur_iteration_count, 0);
	out.level_count = clamp_level_count(p_post.bloom_pyramid_level_count);
	out.first_level = out.quarter_res ? 1 : 0;
	if (out.first_level >= out.level_count) {
		out.first_level = 0;
	}
	out.final_level = out.pyramid ? std::clamp(p_post.bloom_pyramid_final_level, out.first_level, out.level_count - 1)
								  : out.first_level;
	out.frame_factor = p_frame_factor != 0.0f ? p_frame_factor : 1.0f;
	LookBloomParams params;
	params.level_count = out.level_count;
	params.final_level = out.final_level;
	params.attenuate_enable = out.attenuate_enable;
	params.quarter_res_enable = out.quarter_res;
	params.pyramid_enable = out.pyramid;
	params.hdr_bloom_enable = out.hdr_bloom_enable;
	params.ldr_bloom_range = out.ldr_bloom_range;
	params.blur_enable = out.blur_on;
	params.blur_iteration_count = out.blur_iterations;
	params.frame_factor = out.frame_factor;
	out.first_weight = first_level_weight(params, out.first_level, out.level_count);
	const float ldr_scale = out.hdr_bloom_enable ? 1.0f : out.ldr_bloom_range;
	for (size_t c = 0; c < 3; ++c) {
		out.composite_scale[c] = out.on ? out.bloom_scale[c] / out.frame_factor * ldr_scale : 0.0f;
	}
	return out;
}

std::vector<BloomImage> bloom_build_pyramid(const BloomImage &p_scene, const LookBloomParams &p_params) {
	const int levels = clamp_level_count(p_params.level_count);
	const int s = p_params.quarter_res_enable ? 1 : 0;
	const int first = s < levels ? s : 0;
	const float weight = first_level_weight(p_params, first, levels);
	std::vector<BloomImage> out;
	out.resize(size_t(levels));
	for (int k = first; k < levels; ++k) {
		const std::array<int, 2> size = bloom_level_size(p_scene.width, p_scene.height, k);
		if (k == first) {
			out[size_t(k)] = first == 1 ? bloom_downsample_quarter(p_scene, size[0], size[1], weight)
										: bloom_downsample_tex2d(p_scene, size[0], size[1], weight);
		} else {
			out[size_t(k)] = bloom_downsample_tex2d(out[size_t(k - 1)], size[0], size[1], 1.0f);
		}
	}
	for (int idx = levels - 1; idx >= first; --idx) {
		if (idx < levels - 1) {
			bloom_upsample_add(out[size_t(idx)], out[size_t(idx + 1)]);
		}
		if (p_params.blur_enable && p_params.blur_iteration_count > 0) {
			bloom_blur_iterations(out[size_t(idx)], p_params.blur_iteration_count);
		}
	}
	return out;
}

BloomImage bloom_build_non_pyramid(const BloomImage &p_scene, const LookBloomParams &p_params) {
	const int s = p_params.quarter_res_enable ? 1 : 0;
	const std::array<int, 2> size = bloom_level_size(p_scene.width, p_scene.height, s);
	BloomImage out = p_params.quarter_res_enable ? bloom_downsample_quarter(p_scene, size[0], size[1], 1.0f)
												 : bloom_downsample_tex2d(p_scene, size[0], size[1], 1.0f);
	if (p_params.blur_enable && p_params.blur_iteration_count > 0) {
		bloom_blur_iterations(out, p_params.blur_iteration_count);
	}
	return out;
}

LookExposureMeterSource look_exposure_meter_source(
		const LookBloomPlan &p_bloom, const LookGlobalPostProcessSettings &p_post) {
	LookExposureMeterSource out;
	out.log_mode = p_post.downsample_log_average_enable;
	if (p_post.force_exposure != -1.0f) {
		out.metered = false;
		return out;
	}
	if (!p_bloom.on || !p_post.downsample_average_from_bloom_enable) {
		out.metered = true;
		out.from_bloom = false;
		out.bloom_level = 0;
		out.luminance_scale = 1.0f;
		return out;
	}
	out.metered = true;
	out.from_bloom = true;
	out.bloom_level = p_bloom.final_level;
	if (p_bloom.pyramid) {
		out.luminance_scale = p_bloom.hdr_bloom_enable ? 1.0f : p_bloom.ldr_bloom_range;
	} else {
		out.luminance_scale = 1.0f;
	}
	return out;
}

}
