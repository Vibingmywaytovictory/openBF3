#include "bf3/render/sky_visibility.h"

#include "bf3/render/light_pass.h"
#include "bf3/render/shader_translate.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>

namespace bf3::render {

namespace {

// SOURCE: notes R17-EN-skyvis L3 and its checker: custom-envmap channel ids 0 to 3 / 255 select r, g, b, a; any other
// id selects no custom envmap.
constexpr float kChannelIds = 4.0f;
constexpr float kUnorm = 255.0f;

}

// SOURCE: notes R18-EN-skyenvmap E4.4 and its checker: the custom envmap is bound only when Enlighten is active
// (Enable and mode not 2) and CustomEnvmapEnable is set, and the blended VE names a texture.
bool custom_envmap_bindable(bool p_enlighten_active, bool p_custom_envmap_enable, bool p_has_texture) {
	return p_enlighten_active && p_custom_envmap_enable && p_has_texture;
}

// INFERRED: target 2 is clamped to [0, 1] and rounded to the nearest 1/255 (notes R17-EN-skyvis W, a D3D rule).
// Settle: a captured target 2.
float target2_store(float p_v) {
	return std::round(std::clamp(p_v, 0.0f, 1.0f) * kUnorm) / kUnorm;
}

// SOURCE: notes R17-EN-skyvis W2 and its checker: a probe-lit surface writes O . (n, 1) with the probe's fourth row,
// unclamped in the shader.
float probe_sky_visibility(const core::res::EnlightenProbe &p_rows, const core::Vec3 &p_normal) {
	const core::res::Vec4 &o = p_rows[3];
	return o[0] * p_normal.x + o[1] * p_normal.y + o[2] * p_normal.z + o[3];
}

// SOURCE: notes R19-EN-lm-bind T3 and its checker, TV1: size is ReflectionEnvmapSize rounded up to a power of two,
// 0 creates none; 8-bit is linear R8G8B8A8_UNORM else R16G16B16A16_FLOAT; MipLevels = floor(log2(size)).
SkyEnvmapDesc sky_envmap_desc(int32_t p_reflection_size, bool p_use_8bit_texture) {
	SkyEnvmapDesc out;
	out.half_float = !p_use_8bit_texture;
	if (p_reflection_size <= 0) {
		return out;
	}
	uint32_t size = uint32_t(p_reflection_size);
	if ((size & (size - 1u)) != 0u) {
		size = uint32_t(1u) << uint32_t(32 - std::countl_zero(size));
	}
	out.size = int32_t(size);
	out.mip_levels = sky_envmap_mip_levels(out.size);
	return out;
}

// SOURCE: notes R19-EN-lm-bind T3 and its checker: MipLevels = floor(log2(size)): 7 for 128 (levels 128..2, no
// 1x1), 8 for 256, 1 for size 2; the cube SRV exposes all of them and textureLod clamps to the last.
int32_t sky_envmap_mip_levels(int32_t p_size) {
	if (p_size <= 0) {
		return 0;
	}
	const uint32_t size = uint32_t(p_size);
	return std::max<int32_t>(1, 31 - int32_t(std::countl_zero(size)));
}

// SOURCE: notes R19-EN-lm-bind T3 and TV3: textureLod = 10 (1 - gloss) clamps to the highest exposed mip level
// (6 at size 128, 2x2; not 0); the fractional lod selects the floored level, clamped to [0, p_mip_levels - 1].
int32_t sky_envmap_lod_index(float p_lod, int32_t p_mip_levels) {
	if (p_mip_levels <= 1) {
		return 0;
	}
	const float floored = std::floor(p_lod);
	if (!(floored > 0.0f)) {
		return 0;
	}
	if (floored >= float(p_mip_levels - 1)) {
		return p_mip_levels - 1;
	}
	return int32_t(floored);
}

namespace {

float half_to_float(uint16_t p_bits) {
	const bool negative = (p_bits & 0x8000u) != 0;
	const uint32_t exponent = (p_bits >> 10) & 0x1Fu;
	const uint32_t mantissa = p_bits & 0x3FFu;
	float value;
	if (exponent == 0) {
		value = std::ldexp(float(mantissa), -24);
	} else if (exponent == 31) {
		value = mantissa == 0 ? std::numeric_limits<float>::infinity() : std::numeric_limits<float>::quiet_NaN();
	} else {
		value = std::ldexp(1.0f + float(mantissa) / 1024.0f, int(exponent) - 15);
	}
	return negative ? -value : value;
}

uint16_t half_from_float(float p_value) {
	const uint32_t bits = std::bit_cast<uint32_t>(p_value);
	const uint32_t sign = (bits >> 16) & 0x8000u;
	const int32_t exponent = int32_t((bits >> 23) & 0xFFu) - 127;
	const uint32_t mantissa = bits & 0x7FFFFFu;
	if (exponent > 15) {
		return uint16_t(sign | 0x7C00u);
	}
	if (exponent >= -14) {
		return uint16_t(sign | (uint32_t(exponent + 15) << 10) | (mantissa >> 13));
	}
	if (exponent >= -24) {
		return uint16_t(sign | ((mantissa | 0x800000u) >> uint32_t(-14 - exponent + 13)));
	}
	return uint16_t(sign);
}

}

// INFERRED: notes R19-EN-lm-bind T3 reads only GenerateMips(cube view[0]); each level is a 2x2 box average of the
// previous level in linear value, assumed to match D3D11's hardware filter. Settle: retail captured mips compared.
// STAND-IN: with SkyEnvmapMipmapGenEnable false (GenerateMips skipped, levels 1..6 unwritten) holds zero levels.
// Settle: a retail cube read with the switch off.
std::vector<std::vector<uint8_t>> sky_envmap_mip_faces(const std::vector<std::vector<uint8_t>> &p_mip0_faces,
		int32_t p_size, bool p_half_float, bool p_generate_mips) {
	if (p_size <= 0 || p_mip0_faces.size() != 6) {
		return {};
	}
	const int32_t levels = sky_envmap_mip_levels(p_size);
	const size_t bytes = p_half_float ? 8u : 4u;
	const size_t base = size_t(p_size) * size_t(p_size) * bytes;
	size_t total = 0;
	for (int32_t level = 0, side = p_size; level < levels; ++level, side = std::max(2, side >> 1)) {
		total += size_t(side) * size_t(side) * bytes;
	}
	std::vector<std::vector<uint8_t>> out(6);
	for (size_t face = 0; face < 6; ++face) {
		if (p_mip0_faces[face].size() != base) {
			return {};
		}
		out[face].assign(total, 0);
		std::memcpy(out[face].data(), p_mip0_faces[face].data(), base);
		if (!p_generate_mips) {
			continue;
		}
		size_t src_at = 0, dst_at = base;
		int32_t src_side = p_size;
		for (int32_t level = 1; level < levels; ++level) {
			const int32_t dst_side = std::max(2, src_side >> 1);
			for (int32_t y = 0; y < dst_side; ++y) {
				for (int32_t x = 0; x < dst_side; ++x) {
					float sum[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
					for (int32_t sy = 0; sy < 2; ++sy) {
						for (int32_t sx = 0; sx < 2; ++sx) {
							const int32_t px = std::min(src_side - 1, 2 * x + sx);
							const int32_t py = std::min(src_side - 1, 2 * y + sy);
							const size_t at = src_at + (size_t(py) * size_t(src_side) + size_t(px)) * bytes;
							if (p_half_float) {
								for (size_t c = 0; c < 4; ++c) {
									uint16_t bits = 0;
									std::memcpy(&bits, out[face].data() + at + c * 2, 2);
									sum[c] += half_to_float(bits);
								}
							} else {
								for (size_t c = 0; c < 4; ++c) {
									sum[c] += float(out[face][at + c]);
								}
							}
						}
					}
					const size_t to = dst_at + (size_t(y) * size_t(dst_side) + size_t(x)) * bytes;
					if (p_half_float) {
						for (size_t c = 0; c < 4; ++c) {
							const uint16_t bits = half_from_float(sum[c] * 0.25f);
							std::memcpy(out[face].data() + to + c * 2, &bits, 2);
						}
					} else {
						for (size_t c = 0; c < 4; ++c) {
							out[face][to + c] = uint8_t(std::lround(std::clamp(sum[c] * 0.25f, 0.0f, 255.0f)));
						}
					}
				}
			}
			src_at = dst_at;
			dst_at += size_t(dst_side) * size_t(dst_side) * bytes;
			src_side = dst_side;
		}
	}
	return out;
}

void SkyEnvmapUpdater::settings_changed() {
	next_face = 0;
	force = true;
}

int32_t SkyEnvmapUpdater::update(bool *r_mip_helper) {
	if (r_mip_helper != nullptr) {
		*r_mip_helper = false;
	}
	if (!force && counter == 0) {
		return 0;
	}
	if (force) {
		counter = frame_info_word;
	}
	int32_t rendered = 0;
	while (next_face < 6) {
		if (rendered >= sides_per_frame && counter == 0) {
			break;
		}
		++rendered;
		++next_face;
	}
	if (next_face == 6) {
		if (mip_enable && rendered > 0 && r_mip_helper != nullptr) {
			*r_mip_helper = true;
		}
		if (force_update_enable || force) {
			next_face = 0;
			force = false;
		}
	}
	if (counter != 0) {
		--counter;
		next_face = 0;
	}
	return rendered;
}

// SOURCE: notes R18-EN-skyenvmap E5.1 and its checker: f = lerp(SkyEnvmapShadowScale, 1, sh x s_cloud), unclamped.
float sky_envmap_shadow_factor(float p_shadow, float p_cloud, float p_shadow_scale) {
	return p_shadow_scale + (1.0f - p_shadow_scale) * p_shadow * p_cloud;
}

// SOURCE: notes R18-EN-skyenvmap E5.1, E5.2 and its checker: skyVis weighs the sky envmap by p x f / 8-bit scale and
// the custom remainder by 1 - p (never shadowed or cloud-scaled); without skyVis the weight is f / 8-bit scale.
SkyEnvmapWeights sky_envmap_weights(
		float p_stored, float p_shadow, const EnvmapParams &p_params, float p_cloud) {
	const float p = p_stored > 0.0f ? std::exp2(p_params.exponent * std::log2(p_stored)) : 0.0f;
	const float f = sky_envmap_shadow_factor(p_shadow, p_cloud, p_params.shadow_scale);
	return { p * f * sky_envmap_inv_scale(p_params.envmap_8bit_scale), 1.0f - p };
}

float sky_envmap_skyvis0_weight(float p_shadow, float p_cloud, const EnvmapParams &p_params) {
	const float f = sky_envmap_shadow_factor(p_shadow, p_cloud, p_params.shadow_scale);
	return f * sky_envmap_inv_scale(p_params.envmap_8bit_scale);
}

// SOURCE: notes R18-EN-skyenvmap E4.2 and its checker: 1 / SkyEnvmap8BitTexScale is computed as a double reciprocal.
float sky_envmap_inv_scale(float p_scale) {
	return p_scale != 0.0f ? float(1.0 / double(p_scale)) : 0.0f;
}

// SOURCE: notes R17-EN-skyvis C, checker-confirmed slots: g_envmapParams = (CustomEnvmapScale, CustomEnvmapAmbient,
// SkyVisibilityExponent, SkyEnvmapShadowScale).
std::array<float, 4> envmap_params_global(const EnvmapParams &p_params) {
	return { p_params.custom_scale, p_params.custom_ambient, p_params.exponent, p_params.shadow_scale };
}

std::string sky_visibility_head() {
	return "global uniform float " + std::string(kSkyVisibilityPassGlobal) + ";\nglobal uniform vec4 " +
			std::string(kEnvmapParamsGlobal) + ";\nglobal uniform samplerCube " + std::string(kCustomEnvmapGlobal) +
			" : filter_linear_mipmap;\nglobal uniform float " + std::string(kCustomEnvmapSrgbWeightGlobal) +
			";\nglobal uniform samplerCube " + std::string(kSkyEnvmapGlobal) +
			" : filter_linear_mipmap;\nglobal uniform float " + std::string(kSkyEnvmapScaleGlobal) +
			";\nglobal uniform float " + std::string(kSunPresentGlobal) + ";\nglobal uniform vec4 " +
			std::string(kShProbeSkyGlobal) + ";\n";
}

// SOURCE: notes R19-EN-lm-bind Q4/T4 and checker: Metro env_02_256_d DXT5 flags 3 binds view[1] BC3_UNORM_SRGB
// (RGB decoded, alpha linear), ARGB8888 flags 0 stays linear; the runtime sky cube is linear and never decoded.
// INFERRED: decoding the filtered custom-envmap sample in the shader approximates hardware sRGB decode before
// filtering. Settle: Metro's custom envmap reflection compared against retail's sRGB twin format.
// SOURCE: notes R18-EN-skyenvmap E5.1, E5.2 and its checker: env = p x f x skyEnvmap(R, lod) x inv scale +
// (E + CustomEnvmapAmbient) x CustomEnvmapScale x c x (1 - p); spec colour is target 1 .w^2; f is applied in light().
std::string sky_visibility_radiance(std::string_view p_visibility, std::string_view p_target3,
		std::string_view p_normal, std::string_view p_channel) {
	char mip[48];
	std::snprintf(mip, sizeof(mip), "%#.9g", double(kEnvmapMipScale));
	const std::string params(kEnvmapParamsGlobal), sky(kSkyEnvmapGlobal), scale(kSkyEnvmapScaleGlobal);
	return "\tbf3_env_sky = vec3(0.0);\n\tbf3_env_custom = vec3(0.0);\n\tRADIANCE = vec4(0.0, 0.0, 0.0, 1.0);\n"
		   "\tvec3 bf3_sv_r = reflect(normalize((INV_VIEW_MATRIX * vec4(VERTEX, 1.0)).xyz - CAMERA_POSITION_WORLD), "
		   "normalize(" +
		   std::string(p_normal) +
		   "));\n\tfloat bf3_sv_lod = " + mip + " * (1.0 - bf3_smoothness);\n"
		   "\tvec3 bf3_sv_sky = textureLod(" +
		   sky + ", bf3_sv_r, bf3_sv_lod).rgb;\n\tif (" + std::string(kSkyVisibilityPassGlobal) +
		   " > 0.5) {\n"
		   "\t\tfloat bf3_sv_v = round(clamp(" +
		   std::string(p_visibility) +
		   ", 0.0, 1.0) * 255.0) / 255.0;\n\t\tfloat bf3_sv_p = bf3_sv_v > 0.0 ? exp2(" + params +
		   ".z * log2(bf3_sv_v)) : 0.0;\n\t\tvec4 bf3_sv_c = textureLod(" + std::string(kCustomEnvmapGlobal) +
		   ", bf3_sv_r, bf3_sv_lod);\n\t\tvec3 bf3_sv_c_lin = mix(bf3_sv_c.rgb / 12.92, "
		   "pow((bf3_sv_c.rgb + 0.055) / 1.055, vec3(2.4)), step(vec3(0.04045), bf3_sv_c.rgb));\n"
		   "\t\tbf3_sv_c.rgb = mix(bf3_sv_c.rgb, bf3_sv_c_lin, " + std::string(kCustomEnvmapSrgbWeightGlobal) +
		   ");\n\t\tfloat bf3_sv_k = round(clamp(" + std::string(p_channel) +
		   ", 0.0, 1.0) * 255.0);\n\t\tfloat bf3_sv_ch = bf3_sv_k < " + std::to_string(int(kChannelIds)) +
		   ".0 ? bf3_sv_c[int(bf3_sv_k)] : 0.0;\n\t\tbf3_env_sky = vec3(bf3_specular) * (bf3_sv_p * " + scale +
		   ") * bf3_sv_sky;\n\t\tbf3_env_custom = vec3(bf3_specular) * ((1.0 - bf3_sv_p) * (" + std::string(p_target3) +
		   " + " + params + ".y) * " + params + ".x * bf3_sv_ch);\n\t} else {\n\t\tbf3_env_sky = vec3(bf3_specular) * " +
		   scale + " * bf3_sv_sky;\n\t}\n";
}

// SOURCE: notes R17-EN-skyvis W4 and R18-EN-skyenvmap E5.1: terrain and terrain decals have sky visibility 1 and no
// custom remainder, so the env term is f x skyEnvmap x inv scale with the same spec colour.
std::string terrain_sky_envmap_radiance(std::string_view p_normal) {
	char mip[48];
	std::snprintf(mip, sizeof(mip), "%#.9g", double(kEnvmapMipScale));
	const std::string params(kEnvmapParamsGlobal), sky(kSkyEnvmapGlobal), scale(kSkyEnvmapScaleGlobal);
	return "\tbf3_env_sky = vec3(0.0);\n\tbf3_env_custom = vec3(0.0);\n\tRADIANCE = vec4(0.0, 0.0, 0.0, 1.0);\n"
		   "\tvec3 bf3_sv_r = reflect(normalize((INV_VIEW_MATRIX * vec4(VERTEX, 1.0)).xyz - CAMERA_POSITION_WORLD), "
		   "normalize(" +
		   std::string(p_normal) + "));\n\tbf3_env_sky = vec3(bf3_specular) * " + scale + " * textureLod(" + sky +
		   ", bf3_sv_r, " + mip + " * (1.0 - bf3_smoothness)).rgb;\n";
}
}
