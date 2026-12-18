#include "look_bridge.h"

#include "ao_effect.h"
#include "exposure_effect.h"
#include "godot_util.h"
#include "level_upload.h"
#include "ui_stage.h"

#include "bf3/core/util/format.h"
#include "bf3/core/util/text.h"
#include "bf3/render/light_pass.h"
#include "bf3/render/light_probe.h"
#include "bf3/render/look_bloom.h"
#include "bf3/render/look_exposure.h"
#include "bf3/render/sky_visibility.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/camera_attributes_practical.hpp>
#include <godot_cpp/classes/compositor.hpp>
#include <godot_cpp/classes/cubemap.hpp>
#include <godot_cpp/classes/directional_light3d.hpp>
#include <godot_cpp/classes/environment.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/image_texture3d.hpp>
#include <godot_cpp/classes/node.hpp>
#include <godot_cpp/classes/rd_texture_format.hpp>
#include <godot_cpp/classes/rd_texture_view.hpp>
#include <godot_cpp/classes/rendering_device.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/texture_cubemap_rd.hpp>
#include <godot_cpp/classes/shader.hpp>
#include <godot_cpp/classes/shader_material.hpp>
#include <godot_cpp/classes/sky.hpp>
#include <godot_cpp/classes/sub_viewport.hpp>
#include <godot_cpp/classes/texture.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world_environment.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/typed_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/vector4.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <bit>
#include <cstring>
#include <numbers>

namespace bf3::godot_side {

using namespace godot;
namespace render = bf3::render;

namespace {

// STAND-IN: Godot's Filmic curve at white 4 for both TonemapMethods (Filmic, FilmicNeutral), as no curve is in the
// data. Settle: a note on BF3's tonemap curves.
constexpr float kFilmicWhite = 4.0f;
// STAND-IN: Godot has no three-split mode, so its first of four splits is 1 % of BF3's first cascade and the other
// three are BF3's. Settle: a three-split directional shadow in Godot or the cascades drawn by openBF3.
constexpr float kGodotFirstSplitShare = 0.01f;

// INFERRED: the radiance pass adds SkyBoxSunLightColor and SkyBoxBackLightColor lobes falling linearly in the cosine
// to a cap of half-angle Size radians. Settle: a note on the Enlighten sky box lobes.
// STAND-IN: the smoothstep blends (0..0.7 up, 0..0.5 down) between the ambient bands. Settle: a note on the sky box.
// SOURCE: notes R18-EN-clouds C2.2-C2.7, C3.1-C3.5 and its checker: cloud-layer matrix order, raw red channels,
// below-horizon (0, 0) sampling, gradient and panoramic UVs, and the gradient/panorama/sun/layer compositing order.
const char *kSkyRadianceUniforms = R"(
uniform sampler2D panorama : source_color, filter_linear_mipmap, repeat_enable;
uniform sampler2D panorama_alpha : filter_linear_mipmap, repeat_enable;
uniform sampler2D gradient : source_color, filter_linear, repeat_disable;
uniform sampler2D cloud0 : filter_linear_mipmap, repeat_enable;
uniform sampler2D cloud1 : filter_linear_mipmap, repeat_enable;
uniform sampler2D cloud_mask : filter_linear_mipmap, repeat_enable;
uniform bool has_panorama = false;
uniform bool has_alpha = false;
uniform bool has_gradient = false;
uniform float brightness = 1.0;
uniform float rotation = 0.0;
uniform vec4 uv_ranges = vec4(1.0, 0.0, 1.0, 0.0);
uniform float uv_tile = 1.0;
uniform vec3 horizon = vec3(0.5);
uniform bool has_sun = false;
uniform vec3 sun_axis = vec3(0.0, 1.0, 0.0);
uniform vec3 sun_color = vec3(0.0);
uniform float sun_size = 0.0;
uniform int cloud_layers = 0;
uniform bool has_mask = false;
uniform vec4 cloud_shape0 = vec4(0.0);
uniform vec4 cloud_shape1 = vec4(0.0);
uniform vec4 cloud_move0 = vec4(1.0, 0.0, 0.0, 0.0);
uniform vec4 cloud_move1 = vec4(1.0, 0.0, 0.0, 0.0);
uniform vec2 cloud_wind = vec2(1.0, 0.0);
uniform vec4 cloud_tint0 = vec4(1.0, 1.0, 1.0, 0.0);
uniform vec4 cloud_tint1 = vec4(1.0, 1.0, 1.0, 0.0);
uniform vec3 cloud_sun_color = vec3(0.0);
)";

const char *kSkyRadianceFunctions = R"(
global uniform float bf3_sky_clock;
float sun_phase(float c) {
	float g = 1.0 - sun_size;
	float top = max(0.0, 1.0 - g * g);
	return min(1.0, top * top / (12.5663706 * pow(clamp(1.0 + g * g - 2.0 * g * c, 0.0, 1.0), 1.5)));
}
vec2 sky_panorama_uv(float azimuth, float acos_lut) {
	float b = clamp(2.0 * (1.0 - acos_lut), 0.0, 1.0);
	float u = (clamp(azimuth * uv_ranges.x + uv_ranges.y, 0.0, 1.0) + rotation) * uv_tile;
	float v = 1.0 - clamp(b * uv_ranges.z + uv_ranges.w, 0.0, 1.0);
	return vec2(u, v);
}
vec2 cloud_uv(vec3 d, vec4 shape, vec4 move) {
	if (d.y <= 0.0) {
		return vec2(0.0);
	}
	float r = 6371000.0;
	float t = sqrt(r * r * d.y * d.y + (r + shape.x) * (r + shape.x) - r * r) - r * d.y;
	vec2 hit = t * d.xz * move.z;
	vec2 q = vec2(cloud_wind.x * hit.x + cloud_wind.y * hit.y, -cloud_wind.y * hit.x + cloud_wind.x * hit.y);
	q.x += move.w * bf3_sky_clock;
	return vec2(move.x * q.x + move.y * q.y, -move.y * q.x + move.x * q.y);
}
vec4 cloud_layer(sampler2D tex, vec3 d, vec4 shape, vec4 move, vec4 tint, float c, float mask) {
	vec2 uv = cloud_uv(d, shape, move);
	float a = clamp(textureLod(tex, uv, 0.0).r * shape.y, 0.0, 1.0) * mask;
	float p = clamp(0.5 * c + 0.5, 0.0, 1.0);
	float light = exp(shape.z * pow(p, shape.w)) - 1.0;
	return vec4((light * cloud_sun_color + tint.w) * tint.rgb, a);
}
)";

// WHY: the disc and layers are left out of the radiance pass, as the ambient comes from the sky box lobes instead.
std::string sky_shader_code() {
	return std::string("shader_type sky;\n") + kSkyRadianceUniforms + R"(
uniform vec3 ambient_up = vec3(0.1);
uniform vec3 ambient_horizon = vec3(0.1);
uniform vec3 ambient_down = vec3(0.1);
uniform vec3 sun_lobe_axis = vec3(0.0, 1.0, 0.0);
uniform vec3 sun_lobe_color = vec3(0.0);
uniform float sun_lobe_size = 0.0;
uniform vec3 back_lobe_axis = vec3(0.0, 1.0, 0.0);
uniform vec3 back_lobe_color = vec3(0.0);
uniform float back_lobe_size = 0.0;
)" + kSkyRadianceFunctions + R"(
float lobe(vec3 d, vec3 axis, float size) {
	float edge = cos(size);
	return size > 0.0 ? clamp((dot(d, axis) - edge) / max(1.0 - edge, 0.0001), 0.0, 1.0) : 0.0;
}
void sky() {
	vec3 d = normalize(EYEDIR);
	if (AT_CUBEMAP_PASS) {
		vec3 bands = d.y >= 0.0 ? mix(ambient_horizon, ambient_up, smoothstep(0.0, 0.7, d.y)) : mix(ambient_horizon, ambient_down, smoothstep(0.0, 0.5, -d.y));
		COLOR = bands + sun_lobe_color * lobe(d, sun_lobe_axis, sun_lobe_size) + back_lobe_color * lobe(d, back_lobe_axis, back_lobe_size);
	} else {
		float acos_lut = acos(clamp(d.y, -1.0, 1.0)) / PI;
		float azimuth = fract(-atan(d.x, d.z) / TAU);
		vec3 c = has_gradient ? textureLod(gradient, vec2(fract(azimuth + rotation), 1.0 - acos_lut), 0.0).rgb : horizon;
		vec2 uv_p = sky_panorama_uv(azimuth, acos_lut);
		if (has_panorama) {
			vec3 p = textureLod(panorama, uv_p, 0.0).rgb;
			float a = has_alpha ? textureLod(panorama_alpha, uv_p, 0.0).r : 1.0;
			c = mix(c, p, a);
		}
		c *= brightness;
		float to_sun = dot(sun_axis, d);
		if (has_sun) {
			c += sun_phase(to_sun) * sun_color;
		}
		if (cloud_layers > 0) {
			float mask = has_mask ? textureLod(cloud_mask, uv_p, 0.0).r : 1.0;
			vec4 l0 = cloud_layer(cloud0, d, cloud_shape0, cloud_move0, cloud_tint0, to_sun, mask);
			c = mix(c, l0.rgb, l0.a);
			if (cloud_layers > 1) {
				vec4 l1 = cloud_layer(cloud1, d, cloud_shape1, cloud_move1, cloud_tint1, to_sun, mask);
				c = mix(c, l1.rgb, l1.a);
			}
		}
		COLOR = c;
	}
}
)";
}

// SOURCE: notes R18-EN-skyenvmap E3.1-E3.2 and R17-EN-forward-params C12: the captured cube holds the sky radiance
// composited with StaticEnvmapTexture x StaticEnvmapScale by its alpha, all x SkyEnvmap8BitTexScale.
// SOURCE: notes R19-EN-lm-bind Q4/T4 and checker: a header sRGB flag with an sRGB format twin decodes RGB (alpha
// linear), else linear; the captured cube output is linear (sRGB byte 0).
// INFERRED: the capture pass's recorded static envmap reaches the constant-handle binder's view[1] (executor call
// unread). Settle: that executor call read (notes R19-EN-lm-bind Not found).
std::string sky_capture_shader_code() {
	return std::string("shader_type sky;\n") + kSkyRadianceUniforms + R"(
uniform samplerCube static_envmap_cube : filter_linear;
uniform samplerCube static_envmap_cube_srgb : source_color, filter_linear;
uniform float static_envmap_srgb = 0.0;
uniform float static_envmap_scale = 1.0;
uniform float envmap_scale = 1.0;
)" + kSkyRadianceFunctions + R"(
void sky() {
	vec3 d = normalize(EYEDIR);
	float acos_lut = acos(clamp(d.y, -1.0, 1.0)) / PI;
	float azimuth = fract(-atan(d.x, d.z) / TAU);
	vec3 c = has_gradient ? textureLod(gradient, vec2(fract(azimuth + rotation), 1.0 - acos_lut), 0.0).rgb : horizon;
	vec2 uv_p = sky_panorama_uv(azimuth, acos_lut);
	if (has_panorama) {
		vec3 p = textureLod(panorama, uv_p, 0.0).rgb;
		float a = has_alpha ? textureLod(panorama_alpha, uv_p, 0.0).r : 1.0;
		c = mix(c, p, a);
	}
	c *= brightness;
	float to_sun = dot(sun_axis, d);
	if (has_sun) {
		c += sun_phase(to_sun) * sun_color;
	}
	if (cloud_layers > 0) {
		float mask = has_mask ? textureLod(cloud_mask, uv_p, 0.0).r : 1.0;
		vec4 l0 = cloud_layer(cloud0, d, cloud_shape0, cloud_move0, cloud_tint0, to_sun, mask);
		c = mix(c, l0.rgb, l0.a);
		if (cloud_layers > 1) {
			vec4 l1 = cloud_layer(cloud1, d, cloud_shape1, cloud_move1, cloud_tint1, to_sun, mask);
			c = mix(c, l1.rgb, l1.a);
		}
	}
	vec4 se = mix(textureLod(static_envmap_cube, d, 0.0), textureLod(static_envmap_cube_srgb, d, 0.0),
			static_envmap_srgb);
	c = mix(c, se.rgb * static_envmap_scale, se.a);
	COLOR = c * envmap_scale;
}
)";
}

// WHY: Godot's Sky radiance cubemap is internal and refreshes on any sky parameter change, so the runtime sky
// envmap is captured through a separate Sky once per VE or settings change (notes R18-EN-skyenvmap E2).
uint16_t half_bits(float p_value) {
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

// INFERRED: the panorama Image uses Godot's copy mapping (u from atan2(x, -z), v from acos(y)) and the Cubemap
// faces the Vulkan cube convention (+X, -X, +Y, -Y, +Z, -Z). Settle: a reflection compared against the visible sky.
std::vector<uint8_t> sky_cube_faces(const Image &p_panorama, int32_t p_size, bool p_half_float) {
	const int32_t width = p_panorama.get_width(), height = p_panorama.get_height();
	const size_t bytes = p_half_float ? 8 : 4;
	std::vector<uint8_t> out(size_t(6) * size_t(p_size) * size_t(p_size) * bytes);
	const float pi = 3.14159265358979f;
	const auto sample = [&](float p_u, float p_v) {
		const float fx = p_u * float(width) - 0.5f, fy = p_v * float(height) - 0.5f;
		const int32_t x0 = int32_t(std::floor(fx)), y0 = int32_t(std::floor(fy));
		const float tx = fx - float(x0), ty = fy - float(y0);
		const int32_t xa = ((x0 % width) + width) % width, xb = ((x0 + 1) % width + width) % width;
		const int32_t ya = std::clamp(y0, 0, height - 1), yb = std::clamp(y0 + 1, 0, height - 1);
		const Color top = p_panorama.get_pixel(xa, ya).lerp(p_panorama.get_pixel(xb, ya), tx);
		const Color bottom = p_panorama.get_pixel(xa, yb).lerp(p_panorama.get_pixel(xb, yb), tx);
		return top.lerp(bottom, ty);
	};
	for (int32_t face = 0; face < 6; ++face) {
		for (int32_t py = 0; py < p_size; ++py) {
			for (int32_t px = 0; px < p_size; ++px) {
				const float sc = 2.0f * (float(px) + 0.5f) / float(p_size) - 1.0f;
				const float tc = 2.0f * (float(py) + 0.5f) / float(p_size) - 1.0f;
				Vector3 dir;
				switch (face) {
					case 0: dir = Vector3(1.0f, -tc, -sc); break;
					case 1: dir = Vector3(-1.0f, -tc, sc); break;
					case 2: dir = Vector3(sc, 1.0f, tc); break;
					case 3: dir = Vector3(sc, -1.0f, -tc); break;
					case 4: dir = Vector3(sc, -tc, 1.0f); break;
					default: dir = Vector3(-sc, -tc, -1.0f); break;
				}
				dir = dir.normalized();
				float phi = std::atan2(dir.x, -dir.z);
				if (phi < 0.0f) {
					phi += 2.0f * pi;
				}
				const Color col = sample(phi / (2.0f * pi), std::acos(std::clamp(dir.y, -1.0f, 1.0f)) / pi);
				const size_t at = ((size_t(face) * size_t(p_size) + size_t(py)) * size_t(p_size) + size_t(px)) * bytes;
				if (p_half_float) {
					const uint16_t lanes[4] = { half_bits(col.r), half_bits(col.g), half_bits(col.b), half_bits(1.0f) };
					std::memcpy(out.data() + at, lanes, 8);
				} else {
					out[at] = uint8_t(std::lround(std::clamp(col.r, 0.0f, 1.0f) * 255.0f));
					out[at + 1] = uint8_t(std::lround(std::clamp(col.g, 0.0f, 1.0f) * 255.0f));
					out[at + 2] = uint8_t(std::lround(std::clamp(col.b, 0.0f, 1.0f) * 255.0f));
					out[at + 3] = 255;
				}
			}
		}
	}
	return out;
}

Color color3(const render::LookVec3 &p_c) {
	return Color(p_c[0], p_c[1], p_c[2]);
}

float peak3(const render::LookVec3 &p_c) {
	return std::fmax(std::fmax(p_c[0], p_c[1]), std::fmax(p_c[2], 0.0f));
}

bool debug_off(const char *p_part) {
	static const std::string off = "," + user_arg_value("look-off") + ",";
	return off.find("," + std::string(p_part) + ",") != std::string::npos;
}

bool hold_look_clock() {
	// WHY: a checks build's --hold-look-clock holds the sky cloud scroll and the screen effect clock at 0 s, so
	// captures taken frames apart see a still sky and a still screen effect.
	static const bool held = has_check_arg("hold-look-clock");
	return held;
}

bool moved(float p_a, float p_b) {
	return std::fabs(p_a - p_b) > 0.01f * std::fmax(std::fmax(std::fabs(p_a), std::fabs(p_b)), 0.01f);
}

bool moved3(const render::LookVec3 &p_a, const render::LookVec3 &p_b) {
	return moved(p_a[0], p_b[0]) || moved(p_a[1], p_b[1]) || moved(p_a[2], p_b[2]);
}

bool moved_lobe(const render::LookSkyLobe &p_a, const render::LookSkyLobe &p_b) {
	return moved3(p_a.axis, p_b.axis) || moved3(p_a.color, p_b.color) || moved(p_a.size, p_b.size);
}

bool same_capture_state(const render::LookFrame &p_a, const render::LookFrame &p_b) {
	if (p_a.static_envmap != p_b.static_envmap || p_a.sky_textures != p_b.sky_textures ||
			p_a.sky_clouds.layers.size() != p_b.sky_clouds.layers.size() ||
			p_a.sky_clouds.mask != p_b.sky_clouds.mask || moved(p_a.static_envmap_scale, p_b.static_envmap_scale) ||
			moved(p_a.sky_envmap_8bit_scale, p_b.sky_envmap_8bit_scale) ||
			moved(p_a.sky_brightness, p_b.sky_brightness) || moved(p_a.sky_rotation, p_b.sky_rotation) ||
			moved(p_a.uv_min_x, p_b.uv_min_x) || moved(p_a.uv_max_x, p_b.uv_max_x) ||
			moved(p_a.uv_min_y, p_b.uv_min_y) || moved(p_a.uv_max_y, p_b.uv_max_y) ||
			moved(p_a.panoramic_tile, p_b.panoramic_tile) || moved3(p_a.horizon, p_b.horizon) ||
			moved3(p_a.sun_key, p_b.sun_key) || moved3(p_a.sun_direction, p_b.sun_direction) ||
			moved(p_a.sky_clouds.sun_size, p_b.sky_clouds.sun_size) ||
			moved(p_a.sky_clouds.sun_scale, p_b.sky_clouds.sun_scale) ||
			moved3(p_a.sky_clouds.sun_color, p_b.sky_clouds.sun_color) ||
			moved(p_a.wind_direction, p_b.wind_direction)) {
		return false;
	}
	for (size_t k = 0; k < p_a.sky_clouds.layers.size(); ++k) {
		const render::LookCloudLayer &a = p_a.sky_clouds.layers[k], &b = p_b.sky_clouds.layers[k];
		if (a.texture != b.texture || moved(a.alpha_mul, b.alpha_mul) || moved(a.altitude, b.altitude) ||
				moved(a.tile, b.tile) || moved(a.rotation, b.rotation) || moved(a.speed, b.speed) ||
				moved(a.sun_intensity, b.sun_intensity) || moved(a.sun_power, b.sun_power) ||
				moved(a.ambient, b.ambient) || moved3(a.color, b.color)) {
			return false;
		}
	}
	return true;
}

bool same_sky(const render::LookSkyPass &p_a, const render::LookSkyPass &p_b) {
	if (p_a.sun != p_b.sun || p_a.layers != p_b.layers || p_a.mask != p_b.mask ||
			moved3(p_a.sun_color, p_b.sun_color) || moved(p_a.sun_size, p_b.sun_size) ||
			moved3(p_a.sun_axis, p_b.sun_axis) || moved3(p_a.cloud_sun_color, p_b.cloud_sun_color) ||
			moved(p_a.wind_direction, p_b.wind_direction)) {
		return false;
	}
	for (size_t k = 0; k < p_a.slots.size(); ++k) {
		const render::LookCloudLayer &a = p_a.slots[k], &b = p_b.slots[k];
		if (a.texture != b.texture || moved(a.alpha_mul, b.alpha_mul) || moved(a.altitude, b.altitude) ||
				moved(a.tile, b.tile) || moved(a.rotation, b.rotation) || moved(a.speed, b.speed) ||
				moved(a.sun_intensity, b.sun_intensity) || moved(a.sun_power, b.sun_power) ||
				moved(a.ambient, b.ambient) || moved3(a.color, b.color)) {
			return false;
		}
	}
	return true;
}

bool same_ao(const render::LookAo &p_a, const render::LookAo &p_b) {
	return p_a.on == p_b.on && p_a.method == p_b.method && p_a.hbao == p_b.hbao &&
			p_a.ssao_compute == p_b.ssao_compute && p_a.ssao_apply == p_b.ssao_apply &&
			p_a.multiply_scene == p_b.multiply_scene && !moved(p_a.radius, p_b.radius) &&
			!moved(p_a.attenuation, p_b.attenuation) && !moved(p_a.angle_bias, p_b.angle_bias) &&
			!moved(p_a.power, p_b.power) && !moved(p_a.contrast, p_b.contrast) &&
			!moved(p_a.footprint, p_b.footprint) && !moved(p_a.ssao_fade, p_b.ssao_fade) &&
			!moved(p_a.ssao_radius, p_b.ssao_radius) &&
			!moved(p_a.ssao_max_distance_inner, p_b.ssao_max_distance_inner) &&
			!moved(p_a.ssao_max_distance_outer, p_b.ssao_max_distance_outer) &&
			p_a.quality == p_b.quality && p_a.half_res == p_b.half_res &&
			p_a.half_res_depth == p_b.half_res_depth && p_a.temporal == p_b.temporal &&
			p_a.bilateral_blur == p_b.bilateral_blur && p_a.blur_radius == p_b.blur_radius &&
			p_a.temporal_max_frames == p_b.temporal_max_frames;
}

Vector3 vector3(const render::LookVec3 &p_v) {
	return Vector3(p_v[0], p_v[1], p_v[2]);
}

void set_probe(const render::GlobalProbe &p_probe) {
	const bool on = p_probe.on && !debug_off("probe");
	std::string rows;
	for (size_t c = 0; c < render::kShProbeGlobals.size(); ++c) {
		const core::res::Vec4 &r = on ? p_probe.rows[c] : core::res::Vec4{};
		RenderingServer::get_singleton()->global_shader_parameter_set(
				to_godot(std::string(render::kShProbeGlobals[c])), Vector4(r[0], r[1], r[2], r[3]));
		char row[96];
		std::snprintf(row, sizeof(row), " %c %.6f %.6f %.6f %.6f", "RGB"[c], double(r[0]), double(r[1]), double(r[2]),
				double(r[3]));
		rows += row;
	}
	const core::res::Vec4 &o = on ? p_probe.rows[3] : core::res::Vec4{};
	RenderingServer::get_singleton()->global_shader_parameter_set(
			to_godot(std::string(render::kShProbeSkyGlobal)), Vector4(o[0], o[1], o[2], o[3]));
	const std::string from = p_probe.chosen >= 0 && size_t(p_probe.chosen) < p_probe.databases.size()
			? p_probe.databases[size_t(p_probe.chosen)].partner + " record " + std::to_string(p_probe.record) + " of " +
					p_probe.probe_set
			: std::string("no qualifying database");
	UtilityFunctions::print(
			to_godot("[look] global probe " + std::string(on ? "on" : "off") + " from " + from + ":" + rows));
}
}

render::ViewCamera view_camera(const Camera3D &p_camera) {
	render::ViewCamera out;
	const Transform3D at = p_camera.get_global_transform();
	const Vector3 right = at.basis.get_column(0).normalized();
	const Vector3 up = at.basis.get_column(1).normalized();
	const Vector3 forward = -at.basis.get_column(2).normalized();
	out.position = { float(at.origin.x), float(at.origin.y), float(at.origin.z) };
	out.right = { float(right.x), float(right.y), float(right.z) };
	out.up = { float(up.x), float(up.y), float(up.z) };
	out.forward = { float(forward.x), float(forward.y), float(forward.z) };
	// STAND-IN: a camera without a sized viewport takes 16:9. Settle: the caller's window aspect passed in.
	const Viewport *viewport = p_camera.get_viewport();
	const Vector2 size = viewport != nullptr ? viewport->get_visible_rect().size : Vector2(16.0f, 9.0f);
	out.aspect = size.y > 0.0f ? float(size.x / size.y) : 16.0f / 9.0f;
	const float fov = float(p_camera.get_fov()) * bf3::core::kDegToRadF;
	out.fov_y = p_camera.get_keep_aspect_mode() == Camera3D::KEEP_WIDTH
			? 2.0f * std::atan(std::tan(0.5f * fov) / std::max(out.aspect, 1e-3f))
			: fov;
	out.near_plane = float(p_camera.get_near());
	out.far_plane = float(p_camera.get_far());
	return out;
}

LookBridge::LookBridge() = default;
LookBridge::~LookBridge() {
	release_luts();
	if (exposure_effect_.is_valid()) {
		exposure_effect_->release();
	}
	captured_envmap_.unref();
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs != nullptr) {
		rs->global_shader_parameter_set(to_godot(std::string(render::kCustomEnvmapGlobal)), RID());
		rs->global_shader_parameter_set(to_godot(std::string(render::kCustomEnvmapSrgbWeightGlobal)), 0.0f);
		rs->global_shader_parameter_set(to_godot(std::string(render::kSkyEnvmapGlobal)), RID());
		rs->global_shader_parameter_set(to_godot(std::string(render::kSkyEnvmapSrgbGlobal)), RID());
		custom_envmap_bound_ = false;
	}
	if (RenderingDevice *rd = rs != nullptr ? rs->get_rendering_device() : nullptr; rd != nullptr) {
		if (captured_envmap_rd_.is_valid()) {
			rd->free_rid(captured_envmap_rd_);
			captured_envmap_rd_ = RID();
		}
		for (const RetiredEnvmapRd &retired : retired_envmap_rd_) {
			if (retired.rid.is_valid()) {
				rd->free_rid(retired.rid);
			}
		}
	}
	retired_envmap_rd_.clear();
	if (ao_effect_.is_valid()) {
		ao_effect_->release();
	}
}

void LookBridge::build(Node *p_parent, std::shared_ptr<const render::LevelScenePlan> p_plan) {
	register_light_pass_globals();
	plan_ = std::move(p_plan);
	release_luts();
	// SOURCE: notes R19-EN-lm-bind Q2/T2 and its checker: the engine default cube is procedural at renderer
	// start, 1x1 per face, six faces, R8G8B8A8_UNORM linear with one mip, all texels (0, 0, 0, 0).
	if (unset_envmap_.is_null()) {
		PackedByteArray black;
		black.resize(4);
		black.fill(0);
		TypedArray<Image> faces;
		for (uint32_t f = 0; f < render::kCubeFaces; ++f) {
			faces.push_back(Image::create_from_data(1, 1, false, Image::FORMAT_RGBA8, black));
		}
		unset_envmap_.instantiate();
		unset_envmap_->create_from_images(faces);
	}
	{
		RenderingServer *rs = RenderingServer::get_singleton();
		const RID black = unset_envmap_.is_valid() ? unset_envmap_->get_rid() : RID();
		rs->global_shader_parameter_set(to_godot(std::string(render::kSkyEnvmapGlobal)), black);
		rs->global_shader_parameter_set(to_godot(std::string(render::kSkyEnvmapSrgbGlobal)), black);
		rs->global_shader_parameter_set(to_godot(std::string(render::kSkyEnvmapSrgbWeightGlobal)), 0.0f);
		rs->global_shader_parameter_set(to_godot(std::string(render::kSkyEnvmapScaleGlobal)),
				render::sky_envmap_inv_scale(plan_->look_environment.base.sky_envmap_8bit_scale));
		rs->global_shader_parameter_set(to_godot(std::string(render::kCustomEnvmapGlobal)), black);
		rs->global_shader_parameter_set(to_godot(std::string(render::kCustomEnvmapSrgbWeightGlobal)), 0.0f);
		custom_envmap_rid_ = black;
	}
	{
		Ref<Shader> capture_shader;
		capture_shader.instantiate();
		capture_shader->set_code(to_godot(sky_capture_shader_code()));
		capture_material_.instantiate();
		capture_material_->set_shader(capture_shader);
		capture_sky_.instantiate();
		capture_sky_->set_material(capture_material_);
		capture_sky_->set_radiance_size(Sky::RADIANCE_SIZE_128);
		// WHY: QUALITY builds the capture cube's radiance map in one frame, as the engine renders six faces at once.
		capture_sky_->set_process_mode(Sky::PROCESS_MODE_QUALITY);
		capture_viewport_ = memnew(SubViewport);
		capture_viewport_->set_size(Vector2i(8, 8));
		capture_viewport_->set_use_own_world_3d(true);
		capture_viewport_->set_update_mode(SubViewport::UPDATE_DISABLED);
		p_parent->add_child(capture_viewport_);
		Ref<Environment> capture_environment;
		capture_environment.instantiate();
		capture_environment->set_background(Environment::BG_SKY);
		capture_environment->set_sky(capture_sky_);
		capture_environment->set_ambient_source(Environment::AMBIENT_SOURCE_DISABLED);
		capture_environment->set_tonemapper(Environment::TONE_MAPPER_LINEAR);
		capture_environment->set_glow_enabled(false);
		capture_world_ = memnew(WorldEnvironment);
		capture_world_->set_environment(capture_environment);
		capture_viewport_->add_child(capture_world_);
		capture_camera_ = memnew(Camera3D);
		capture_viewport_->add_child(capture_camera_);
		capture_camera_->set_current(true);
		capture_camera_->set_fov(90.0f);
	}
	set_probe(plan_->probe);
	RenderingServer::get_singleton()->global_shader_parameter_set(
			to_godot(std::string(render::kSkyVisibilityPassGlobal)),
			plan_->probe.sky_visibility_pass && !debug_off("skyvis") ? 1.0f : 0.0f);
	sun_ = memnew(DirectionalLight3D);
	sun_->set_name("Sun");
	sun_->set_shadow(false);
	sun_->set_shadow_mode(DirectionalLight3D::SHADOW_PARALLEL_4_SPLITS);
	// SOURCE: notes R17-VG-cascades C7: one ShadowmapResolution square map per cascade; notes R18-VG-shadbias
	// data fields: DxShadowmap16BitEnable on by default picks the 16-bit depth format and bias group 6.

	// INFERRED: Godot's 16-bit atlas maps that switch; the exact DXGI format is not read. Settle: R18-VG-shadbias.
	RenderingServer::get_singleton()->directional_shadow_atlas_set_size(
			int32_t(2 * shadow_settings_.resolution), shadow_settings_.sixteen_bit);
	// SOURCE: notes R18-VG-shadbias B4: sun lookup defaults Pcf2x2 and spot Pcf4x4, Poisson scales 3.0.
	RenderingServer::get_singleton()->directional_soft_shadow_filter_set_quality(RenderingServer::ShadowQuality(
			render::godot_soft_shadow_filter_quality(render::sun_shadow_filter(shadow_settings_).quality)));
	// WHY: spot shadow maps are off by default, so the positional filter quality is set only when the switch is on.
	if (shadow_settings_.spot_light_shadowmap_enable) {
		RenderingServer::get_singleton()->positional_soft_shadow_filter_set_quality(RenderingServer::ShadowQuality(
				render::godot_soft_shadow_filter_quality(render::spot_shadow_filter(shadow_settings_).quality)));
	}
	p_parent->add_child(sun_);

	Ref<Shader> shader;
	shader.instantiate();
	shader->set_code(to_godot(sky_shader_code()));
	sky_material_.instantiate();
	sky_material_->set_shader(shader);
	sky_.instantiate();
	sky_->set_material(sky_material_);
	sky_->set_radiance_size(Sky::RADIANCE_SIZE_64);
	sky_->set_process_mode(Sky::PROCESS_MODE_INCREMENTAL);

	environment_.instantiate();
	environment_->set_background(Environment::BG_SKY);
	environment_->set_sky(sky_);
	// STAND-IN: the sky box bands, unoccluded, are the ambient of draws with no target 3 term: blended draws and
	// effect particles. Settle: the forward and particle programs read (notes R17-EN-dynprobe-shading S6).
	environment_->set_ambient_source(Environment::AMBIENT_SOURCE_SKY);
	environment_->set_ambient_light_energy(1.0f);
	environment_->set_ambient_light_sky_contribution(1.0f);
	// STAND-IN: the sky's radiance is every surface's reflection, in place of the level's environment maps.
	// Settle: the shaders' envmap textures bound per material.
	environment_->set_reflection_source(Environment::REFLECTION_SOURCE_SKY);
	environment_->set_tonemapper(Environment::TONE_MAPPER_FILMIC);
	environment_->set_tonemap_white(kFilmicWhite);
	// WHY: BF3's bloom pyramid and exposure ring run in the post compositor effect; Godot's glow is not used.
	environment_->set_glow_enabled(false);
	environment_->set_fog_mode(Environment::FOG_MODE_DEPTH);
	environment_->set_fog_sky_affect(0.0f);
	environment_->set_fog_aerial_perspective(0.0f);
	environment_->set_fog_sun_scatter(0.0f);

	const render::LookEnvironment &env = plan_->look_environment;
	// SOURCE: notes R17-VE-post P9 and its checker: every blended ShaderParams name is a global vec4 the shaders
	// declaring external_<name> read; the names come from the level's environment, the values from the blend.
	shader_param_names_ = render::look_shader_param_names(env);
	render::LookShaderParamSource::shared()->set(env.base.shader_params, shader_param_names_);
	register_shader_param_globals(shader_param_names_);
	for (const std::string &name : shader_param_names_) {
		UtilityFunctions::print(to_godot("[look] ShaderParams global constant " +
				render::look_shader_param_global_name(name)));
	}
	render::LookFrame base_frame = render::look_frame_of(env.base);
	// WHY: decode's 64-slot cache can evict the base LUT before the first frame, so the bridge resolves it again.
	base_frame.lut = render::look_lut_index(env, env.base);
	render::look_lut_pin(env, base_frame.lut);
	ensure_luts();

	world_ = memnew(WorldEnvironment);
	world_->set_name("Environment");
	world_->set_environment(environment_);
	attributes_.instantiate();
	attributes_->set_auto_exposure_enabled(false);
	world_->set_camera_attributes(attributes_);
	exposure_effect_.instantiate();
	exposure_effect_->set_enabled(true);
	ao_effect_.instantiate();
	compositor_.instantiate();
	TypedArray<CompositorEffect> effects;
	effects.push_back(ao_effect_);
	effects.push_back(exposure_effect_);
	compositor_->set_compositor_effects(effects);
	world_->set_compositor(compositor_);
	p_parent->add_child(world_);
	parent_ = p_parent;
	screen_pass_.build(p_parent);
	screen_effect_.build(p_parent);
	built_frame_.reset();
	built_position_valid_ = false;
	frame_dirty_ = true;
	apply(base_frame, true);
}

void LookBridge::update(const LevelUpload &p_upload, const Camera3D *p_camera, float p_camera_shadow_scale) {
	if (plan_ == nullptr) {
		return;
	}
	if (!retired_envmap_rd_.empty()) {
		RenderingServer *rs = RenderingServer::get_singleton();
		RenderingDevice *rd = rs != nullptr ? rs->get_rendering_device() : nullptr;
		if (rd != nullptr) {
			for (auto it = retired_envmap_rd_.begin(); it != retired_envmap_rd_.end();) {
				if (--it->frames_left <= 0) {
					if (it->rid.is_valid()) {
						rd->free_rid(it->rid);
					}
					it = retired_envmap_rd_.erase(it);
				} else {
					++it;
				}
			}
		}
	}
	const Vector3 camera = p_camera != nullptr ? p_camera->get_global_position() : Vector3();
	upload_ = &p_upload;
	// SOURCE: notes R18-EN-skyenvmap E4.4, R19-EN-lm-bind T2 and their checkers: g_customEnvmap is the blended VE's
	// CustomEnvmapTexture when Enlighten is active and CustomEnvmapEnable holds, else the engine default cube.
	// SOURCE: notes R19-EN-lm-bind Q4/T4 and checker: the bound custom envmap decodes RGB only when its header sRGB
	// flag has an sRGB format twin; Metro DXT5 flags 3 decodes RGB, MP_007 ARGB8888 flags 0 stays linear.
	if (custom_envmap_dirty_ || custom_envmap_waiting_) {
		const std::string wanted = applied_ ? applied_->custom_envmap
				: core::to_lower_ascii(plan_->look_environment.base.custom_envmap);
		const bool gate = render::custom_envmap_bindable(plan_->probe.sky_visibility_pass,
				render::kCustomEnvmapEnable, !wanted.empty());
		RID cube = unset_envmap_.is_valid() ? unset_envmap_->get_rid() : RID();
		bool bound = false;
		bool srgb = false;
		if (gate) {
			const RID texture = look_texture(wanted);
			if (texture.is_valid()) {
				cube = texture;
				bound = true;
				const auto flag = plan_->look_texture_srgb.find(wanted);
				srgb = flag != plan_->look_texture_srgb.end() && flag->second;
			}
		}
		custom_envmap_waiting_ = gate && !bound;
		custom_envmap_dirty_ = false;
		if (cube != custom_envmap_rid_ || bound != custom_envmap_bound_ || srgb != custom_envmap_srgb_) {
			if (cube != custom_envmap_rid_) {
				RenderingServer::get_singleton()->global_shader_parameter_set(
						to_godot(std::string(render::kCustomEnvmapGlobal)), cube);
				custom_envmap_rid_ = cube;
			}
			RenderingServer::get_singleton()->global_shader_parameter_set(
					to_godot(std::string(render::kCustomEnvmapSrgbWeightGlobal)), bound && srgb ? 1.0f : 0.0f);
			custom_envmap_bound_ = bound;
			custom_envmap_srgb_ = srgb;
			envmap_dirty_ = true;
			frame_dirty_ = true;
		}
	}
	// SOURCE: notes R18-VE-effectve R1, R7 and its checker: one VE record per VisualEnvironment asset blends once at
	// the maximum weight over its live instances and every effect blueprint source that carries them.
	std::vector<render::LookLogicWeight> effects;
	if (!effect_weights_.empty()) {
		std::map<std::string, float> best;
		for (const render::LookEffectEnvironment &e : plan_->look_environment.effects) {
			const auto known = effect_weights_.find(
					{ core::to_lower_ascii(e.source), core::to_lower_ascii(e.name) });
			if (known == effect_weights_.end() || !(known->second > 1e-6f)) {
				continue;
			}
			const std::string key = core::to_lower_ascii(e.name);
			const auto already = best.find(key);
			if (already == best.end() || already->second < known->second) {
				best[key] = known->second;
			}
		}
		std::map<std::string, bool> emitted;
		for (size_t index = 0; index < plan_->look_environment.effects.size(); ++index) {
			const render::LookEffectEnvironment &e = plan_->look_environment.effects[index];
			const auto known = effect_weights_.find(
					{ core::to_lower_ascii(e.source), core::to_lower_ascii(e.name) });
			if (known == effect_weights_.end() || !(known->second > 1e-6f)) {
				continue;
			}
			const std::string key = core::to_lower_ascii(e.name);
			if (emitted[key]) {
				continue;
			}
			emitted[key] = true;
			const auto weight = best.find(key);
			if (weight != best.end() && weight->second > 1e-6f) {
				effects.push_back(render::LookLogicWeight{ index, weight->second });
			}
		}
	}
	const render::LookVec3 camera_at{ float(camera.x), float(camera.y), float(camera.z) };
	// WHY: a checks build's --hold-look-clock holds the sky cloud scroll and the cloud shadow clock at 0 s.
	const double elapsed = hold_look_clock()
			? 0.0
			: std::chrono::duration<double>(std::chrono::steady_clock::now() - sky_epoch_).count();
	const bool same_position = built_position_valid_ && float(camera.x) == built_position_[0] &&
			float(camera.y) == built_position_[1] && float(camera.z) == built_position_[2];
	// WHY: apply() resolves uploaded texture RIDs and envmap binding, so a late texture must dirty the skipped frame.
	if (frame_dirty_ || !built_frame_ || !same_position || frame_textures_changed()) {
		render::look_lut_pin(plan_->look_environment, applied_ ? applied_->lut : -1);
		built_frame_ = render::look_frame(plan_->look_environment, { float(camera.x), float(camera.y), float(camera.z) },
				logic_, area_drives_, effects);
		render::look_lut_pin(plan_->look_environment, built_frame_->lut);
		built_position_ = { float(camera.x), float(camera.y), float(camera.z) };
		built_position_valid_ = true;
		frame_dirty_ = false;
		ensure_luts();
		apply(*built_frame_, false);
	}
	if (applied_) {
		const render::LookCloudPass cloud = render::look_cloud_pass(*applied_, camera_at, elapsed);
		const bool cloud_on = cloud.on && cloud_texture_.is_valid() && !debug_off("cloud");
		const float on = cloud_on ? 1.0f : 0.0f;
		RenderingServer *rs = RenderingServer::get_singleton();
		if (!cloud_scroll_sent_ || on != cloud_sent_on_ || cloud.offset_scale != cloud_scroll_sent) {
			rs->global_shader_parameter_set(to_godot(std::string(render::kCloudScrollGlobal)),
					Vector4(cloud.offset_scale[0], cloud.offset_scale[1], cloud.offset_scale[2], on));
			cloud_scroll_sent = cloud.offset_scale;
			cloud_scroll_sent_ = true;
			cloud_sent_on_ = on;
		}
		if (!cloud_globals_sent_ || cloud.coverage_exponent != cloud_shape_sent_ || cloud.light != cloud_light_sent_) {
			rs->global_shader_parameter_set(to_godot(std::string(render::kCloudShapeGlobal)),
					Vector2(cloud.coverage_exponent[0], cloud.coverage_exponent[1]));
			rs->global_shader_parameter_set(to_godot(std::string(render::kCloudLightGlobal)), vector3(cloud.light));
			cloud_shape_sent_ = cloud.coverage_exponent;
			cloud_light_sent_ = cloud.light;
			cloud_globals_sent_ = true;
		}
	}
	apply_shadows(*applied_, p_camera, p_camera_shadow_scale);
	if (applied_) {
		bind_sky_textures(applied_->sky_textures);
		render::LookShaderParamSource::shared()->set(applied_->shader_params, shader_param_names_);
		if (RenderingServer *rs = RenderingServer::get_singleton()) {
			for (const std::string &name : shader_param_names_) {
				const std::string global = render::look_shader_param_global_name(name);
				const std::array<float, 4> value = render::look_shader_param(*applied_, name).value_or(std::array<float, 4>{});
				const auto known = shader_param_sent_.find(global);
				if (known != shader_param_sent_.end() && known->second == value) {
					continue;
				}
				rs->global_shader_parameter_set(
						to_godot(global), Vector4(value[0], value[1], value[2], value[3]));
				shader_param_sent_[global] = value;
			}
		}
	}
	if (applied_) {
		const render::LookPost post = debug_off("post") ? render::LookPost{} : render::look_post(*applied_);
		const RID grain = post.grain ? look_texture(post.grain_texture) : RID();
		screen_pass_.apply(post, grain,
				render::look_texture_size(plan_->look_environment, post.grain_texture)
						.value_or(std::array<uint32_t, 2>{}));
		// SOURCE: notes R17-VE-post P6 and its checker: the last visible VE's ScreenEffect is drawn over the scene
		// with its translated program; --look-off=screen-effect hides it for A/B captures.
		const render::LookScreenPass effect =
				debug_off("screen-effect") ? render::LookScreenPass{} : render::look_screen_effect(*applied_);
		const render::ScreenEffectProgram *program = nullptr;
		if (effect.on) {
			for (const render::ScreenEffectProgram &p : plan_->screen_effects) {
				if (p.shader == effect.shader) {
					program = &p;
				}
			}
		}
		std::vector<RID> effect_textures;
		if (program != nullptr) {
			for (const render::ScreenEffectTexture &t : program->textures) {
				effect_textures.push_back(look_texture(t.name));
			}
		}
		// INFERRED: the external view direction is the camera's -Z axis, and effectPos is the projected position with y
		// flipped to Godot's down-positive screen space. Settle: the ScreenEffect graph's external constants writer.
		Vector3 view_dir(0, 0, -1);
		Vector2 effect_pos(0.5f, 0.5f);
		if (parent_ != nullptr && parent_->get_viewport() != nullptr) {
			const Camera3D *camera = parent_->get_viewport()->get_camera_3d();
			if (camera != nullptr) {
				const Transform3D frame = camera->get_global_transform();
				view_dir = (-frame.basis.get_column(2)).normalized();
				const Vector3 at(effect.position[0], effect.position[1], effect.position[2]);
				if (!camera->is_position_behind(at)) {
					const Vector2 px = camera->unproject_position(at);
					const Vector2 size = ui_window_rect(parent_).size;
					if (size.x > 0.0f && size.y > 0.0f) {
						effect_pos = Vector2(px.x / size.x, 1.0f - px.y / size.y);
					}
				}
			}
		}
		const float effect_time = hold_look_clock()
				? 0.0f
				: std::chrono::duration<float>(std::chrono::steady_clock::now() - screen_epoch_).count();
		screen_effect_.apply(effect, program, effect_textures, effect_time, view_dir, effect_pos);
		const std::string described = screen_effect_.describe();
		if (described != screen_effect_shown_) {
			UtilityFunctions::print(to_godot("[look] " + described));
			screen_effect_shown_ = described;
		}
	}
	// SOURCE: notes R18-EN-clouds C2.1 and R18-EN-skyenvmap E2.5-E2.6: the main sky reads the renderer clock through
	// the global uniform each draw, so the captured radiance is not refreshed on cloud-clock changes.
	{
		RenderingServer *rs = RenderingServer::get_singleton();
		if (sky_layers_ > 0) {
			rs->global_shader_parameter_set(to_godot(std::string(render::kSkyCloudClockGlobal)), float(elapsed));
		}
		const float present = applied_ && applied_->sun_energy > 0.0f ? 1.0f : 0.0f;
		if (present != sun_present_sent_) {
			rs->global_shader_parameter_set(to_godot(std::string(render::kSunPresentGlobal)), present);
			sun_present_sent_ = present;
		}
	}
	if (applied_) {
		if (capture_stage_ == 0 && capture_requested_) {
			capture_requested_ = false;
			if (!capture_source_ || !same_capture_state(*capture_source_, *applied_)) {
				capture_source_ = *applied_;
				capture_stage_ = 1;
			}
		}
		if (capture_stage_ == 1) {
			if (configure_capture_material()) {
				capture_viewport_->set_update_mode(SubViewport::UPDATE_ONCE);
				capture_stage_ = 2;
			}
		} else if (capture_stage_ == 2) {
			if (settle_sky_envmap()) {
				capture_stage_ = 0;
			} else {
				capture_viewport_->set_update_mode(SubViewport::UPDATE_ONCE);
			}
		}
	}
	if (cut_pending_) {
		cut_pending_ = false;
		sky_full_ = true;
		sky_->set_process_mode(Sky::PROCESS_MODE_QUALITY);
		exposure_effect_->reset();
	} else if (sky_full_) {
		sky_full_ = false;
		sky_->set_process_mode(Sky::PROCESS_MODE_INCREMENTAL);
	}
}

void LookBridge::release_luts() {
	for (const Ref<ImageTexture3D> &texture : luts_) {
		if (texture.is_valid()) {
			++lut_textures_freed_;
		}
	}
	luts_.clear();
	lut_keys_.clear();
	applied_lut_.unref();
}

bool LookBridge::configure_capture_material() {
	if (!applied_ || capture_material_.is_null() || unset_envmap_.is_null()) {
		return false;
	}
	const render::LookFrame &f = *applied_;
	const render::LookSkyPass pass = render::look_sky_pass(f);
	auto ready = [&](const std::string &p_name) { return p_name.empty() || look_texture(p_name).is_valid(); };
	for (const std::string &name : f.sky_textures) {
		if (!ready(name)) {
			return false;
		}
	}
	for (const render::LookCloudLayer &layer : f.sky_clouds.layers) {
		if (!ready(layer.texture)) {
			return false;
		}
	}
	if (!ready(f.sky_clouds.mask) || !ready(f.static_envmap)) {
		return false;
	}
	const bool clouds_on = !debug_off("sky-clouds");
	const RID panorama = f.sky_textures[0].empty() ? RID() : look_texture(f.sky_textures[0]);
	const RID alpha = f.sky_textures[1].empty() ? RID() : look_texture(f.sky_textures[1]);
	const RID gradient = f.sky_textures[2].empty() ? RID() : look_texture(f.sky_textures[2]);
	if (panorama.is_valid()) {
		capture_material_->set_shader_parameter("panorama", panorama);
	}
	if (alpha.is_valid()) {
		capture_material_->set_shader_parameter("panorama_alpha", alpha);
	}
	if (gradient.is_valid()) {
		capture_material_->set_shader_parameter("gradient", gradient);
	}
	capture_material_->set_shader_parameter("has_panorama", panorama.is_valid());
	capture_material_->set_shader_parameter("has_alpha", alpha.is_valid());
	capture_material_->set_shader_parameter("has_gradient", gradient.is_valid());
	capture_material_->set_shader_parameter("brightness", f.sky_brightness);
	capture_material_->set_shader_parameter("rotation", f.sky_rotation);
	capture_material_->set_shader_parameter("uv_ranges",
			Vector4(f.uv_max_x - f.uv_min_x, f.uv_min_x, f.uv_max_y - f.uv_min_y, f.uv_min_y));
	capture_material_->set_shader_parameter("uv_tile", f.panoramic_tile);
	capture_material_->set_shader_parameter("horizon", color3(f.horizon));
	capture_material_->set_shader_parameter("has_sun", pass.sun);
	capture_material_->set_shader_parameter("sun_axis", vector3(pass.sun_axis));
	capture_material_->set_shader_parameter("sun_color", color3(pass.sun_color));
	capture_material_->set_shader_parameter("sun_size", pass.sun_size);
	capture_material_->set_shader_parameter("cloud_sun_color", color3(pass.cloud_sun_color));
	const RID cloud0 = clouds_on && pass.layers > 0 ? look_texture(pass.slots[0].texture) : RID();
	const RID cloud1 = clouds_on && pass.layers > 1 ? look_texture(pass.slots[1].texture) : RID();
	const RID mask = cloud0.is_valid() && !pass.mask.empty() ? look_texture(pass.mask) : RID();
	const int32_t layers = cloud0.is_valid() ? (cloud1.is_valid() ? 2 : 1) : 0;
	capture_material_->set_shader_parameter("cloud_layers", layers);
	capture_material_->set_shader_parameter("has_mask", mask.is_valid());
	if (mask.is_valid()) {
		capture_material_->set_shader_parameter("cloud_mask", mask);
	}
	const RID textures[2] = { cloud0, cloud1 };
	for (size_t k = 0; k < 2; ++k) {
		const render::LookCloudLayer &l = pass.slots[k];
		const std::string slot = std::to_string(k);
		if (textures[k].is_valid()) {
			capture_material_->set_shader_parameter(to_godot("cloud" + slot), textures[k]);
		}
		const float rotation_rad = float(double(l.rotation) * double(std::numbers::pi_v<float>) / 180.0);
		const float wind_rad = float(double(pass.wind_direction) * double(std::numbers::pi_v<float>) / 180.0);
		const float scale = l.altitude > 0.0f ? float(double(l.tile) / double(l.altitude)) : 0.0f;
		capture_material_->set_shader_parameter(
				to_godot("cloud_shape" + slot), Vector4(l.altitude, l.alpha_mul, l.sun_intensity, l.sun_power));
		capture_material_->set_shader_parameter(to_godot("cloud_move" + slot),
				Vector4(std::cos(rotation_rad), std::sin(rotation_rad), scale, l.speed));
		capture_material_->set_shader_parameter("cloud_wind", Vector2(std::cos(wind_rad), std::sin(wind_rad)));
		capture_material_->set_shader_parameter(
				to_godot("cloud_tint" + slot), Vector4(l.color[0], l.color[1], l.color[2], l.ambient));
	}
	// SOURCE: notes R19-EN-lm-bind Q4/T4 and checker: mp_007_envmap_01 (DXT3 flags 2) has view[1] sRGB and
	// ARGB8888 flags 0 stays linear; the constant-handle binder always binds view[1] to recorded textures.
	// INFERRED: the generic executor call applying the capture pass's recorded static envmap was not read; its sRGB
	// view is inferred-strong. Settle: that executor call read (notes R19-EN-lm-bind Not found).
	const RID static_cube = f.static_envmap.empty() ? unset_envmap_->get_rid() : look_texture(f.static_envmap);
	bool static_srgb = false;
	for (const render::SceneSkyEnvmap &e : plan_->sky_envmaps) {
		if (e.name == f.static_envmap) {
			static_srgb = e.srgb;
		}
	}
	capture_material_->set_shader_parameter("static_envmap_cube", static_cube);
	capture_material_->set_shader_parameter("static_envmap_cube_srgb", static_cube);
	capture_material_->set_shader_parameter("static_envmap_srgb", static_srgb ? 1.0f : 0.0f);
	capture_material_->set_shader_parameter("static_envmap_scale", f.static_envmap_scale);
	capture_material_->set_shader_parameter("envmap_scale", f.sky_envmap_8bit_scale);
	return true;
}

bool LookBridge::settle_sky_envmap() {
	if (!applied_ || capture_sky_.is_null()) {
		return false;
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	Ref<Image> panorama = rs->sky_bake_panorama(capture_sky_->get_rid(), 1.0f, false, Vector2i(512, 256));
	if (panorama.is_null() || panorama->is_empty()) {
		return false;
	}
	const render::SkyEnvmapDesc desc =
			render::sky_envmap_desc(render::kReflectionEnvmapSize, render::kSkyEnvmapUse8BitTexture);
	if (desc.size <= 0) {
		return true;
	}
	const std::vector<uint8_t> face_bytes = sky_cube_faces(**panorama, desc.size, desc.half_float);
	const size_t bytes = desc.half_float ? 8 : 4;
	const size_t face_size = size_t(desc.size) * size_t(desc.size) * bytes;
	std::vector<std::vector<uint8_t>> mip0(6);
	for (size_t face = 0; face < 6; ++face) {
		mip0[face].assign(face_bytes.begin() + ptrdiff_t(face * face_size),
				face_bytes.begin() + ptrdiff_t((face + 1) * face_size));
	}
	// SOURCE: notes R19-EN-lm-bind T3 and its checker: the captured cube has MipLevels floor(log2(size)) exposed by
	// its SRV; after face six GenerateMips(view[0]) fills mips 1..6 of all faces from mip 0.
	// INFERRED: a RenderingDevice cube wrapped by TextureCubemapRD gives the 7-level chain, as Godot's Image path
	// requires a full 1x1 chain; the box downsample filter is inferred. Settle: a retail captured-cube mip compared.
	const std::vector<std::vector<uint8_t>> faces = render::sky_envmap_mip_faces(
			mip0, desc.size, desc.half_float, render::kSkyEnvmapMipmapGenEnable);
	RenderingDevice *rd = rs != nullptr ? rs->get_rendering_device() : nullptr;
	if (faces.size() != 6 || rd == nullptr) {
		UtilityFunctions::print("[look] sky envmap capture failed: cube creation");
		return true;
	}
	Ref<RDTextureFormat> format;
	format.instantiate();
	format->set_format(desc.half_float ? RenderingDevice::DATA_FORMAT_R16G16B16A16_SFLOAT
										: RenderingDevice::DATA_FORMAT_R8G8B8A8_UNORM);
	format->set_texture_type(RenderingDevice::TEXTURE_TYPE_CUBE);
	format->set_width(uint32_t(desc.size));
	format->set_height(uint32_t(desc.size));
	format->set_depth(1);
	format->set_array_layers(6);
	format->set_mipmaps(uint32_t(desc.mip_levels));
	format->set_samples(RenderingDevice::TEXTURE_SAMPLES_1);
	format->set_usage_bits(RenderingDevice::TEXTURE_USAGE_SAMPLING_BIT);
	Ref<RDTextureView> view;
	view.instantiate();
	TypedArray<PackedByteArray> layers;
	for (size_t face = 0; face < 6; ++face) {
		PackedByteArray data;
		data.resize(int64_t(faces[face].size()));
		std::memcpy(data.ptrw(), faces[face].data(), faces[face].size());
		layers.push_back(data);
	}
	const RID rd_texture = rd->texture_create(format, view, layers);
	if (!rd_texture.is_valid()) {
		UtilityFunctions::print("[look] sky envmap capture failed: cube creation");
		return true;
	}
	Ref<TextureCubemapRD> cube;
	cube.instantiate();
	cube->set_texture_rd_rid(rd_texture);
	const RID rid = cube->get_rid();
	if (!rid.is_valid() || cube->get_texture_rd_rid() != rd_texture) {
		rd->free_rid(rd_texture);
		UtilityFunctions::print("[look] sky envmap capture failed: cube creation");
		return true;
	}
	if (captured_envmap_rd_.is_valid()) {
		retired_envmap_rd_.push_back({ captured_envmap_rd_, 8 });
	}
	captured_envmap_ = cube;
	captured_envmap_rd_ = rd_texture;
	rs->global_shader_parameter_set(to_godot(std::string(render::kSkyEnvmapGlobal)), rid);
	rs->global_shader_parameter_set(to_godot(std::string(render::kSkyEnvmapSrgbGlobal)), rid);
	rs->global_shader_parameter_set(to_godot(std::string(render::kSkyEnvmapSrgbWeightGlobal)), 0.0f);
	rs->global_shader_parameter_set(to_godot(std::string(render::kSkyEnvmapScaleGlobal)),
			render::sky_envmap_inv_scale(applied_->sky_envmap_8bit_scale));
	UtilityFunctions::print(to_godot(core::fmt("[look] sky envmap captured: %d px %s, static envmap %s x %.2f",
			int(desc.size), desc.half_float ? "16-bit float" : "8-bit linear",
			applied_->static_envmap.empty() ? "none" : applied_->static_envmap.c_str(),
			double(applied_->static_envmap_scale))));
	return true;
}

void LookBridge::ensure_luts() {
	if (plan_ == nullptr) {
		return;
	}
	const render::LookEnvironment &env = plan_->look_environment;
	const int32_t n = int32_t(render::kGradeLutSide);
	const size_t slice = size_t(n) * size_t(n) * 4;
	const size_t slots = std::min(env.luts.size(), env.lut_keys.size());
	while (luts_.size() > slots) {
		if (luts_.back().is_valid()) {
			++lut_textures_freed_;
		}
		luts_.pop_back();
		lut_keys_.pop_back();
	}
	for (size_t i = 0; i < slots; ++i) {
		if (i < lut_keys_.size() && i < luts_.size() && lut_keys_[i] == env.lut_keys[i]) {
			continue;
		}
		if (i >= luts_.size()) {
			luts_.emplace_back();
			lut_keys_.emplace_back();
		} else if (luts_[i].is_valid()) {
			++lut_textures_freed_;
			++lut_texture_evictions_;
		}
		const std::vector<uint8_t> &lut = env.luts[i];
		// SOURCE: notes R17-VE-blend R4 c and its checker: a blended correction's LUT is built from the lerped floats
		// and the taken grading cube, so new entries can appear after the level's decode.
		TypedArray<Image> slices;
		Ref<ImageTexture3D> texture;
		if (lut.size() == slice * size_t(n)) {
			for (int32_t z = 0; z < n; ++z) {
				PackedByteArray bytes;
				bytes.resize(int64_t(slice));
				std::memcpy(bytes.ptrw(), lut.data() + size_t(z) * slice, slice);
				slices.push_back(Image::create_from_data(n, n, false, Image::FORMAT_RGBA8, bytes));
			}
			texture.instantiate();
			if (texture->create(Image::FORMAT_RGBA8, n, n, n, false, slices) != OK) {
				texture.unref();
			}
		}
		luts_[i] = texture;
		lut_keys_[i] = env.lut_keys[i];
		if (texture.is_valid()) {
			++lut_textures_created_;
		}
		const size_t live = size_t(std::count_if(luts_.begin(), luts_.end(),
				[](const Ref<ImageTexture3D> &p_t) { return p_t.is_valid(); }));
		UtilityFunctions::print(to_godot(core::fmt(
				"[look] LUT cache: slot %zu %s, %zu of %zu slots, built %llu, evicted %llu, textures %zu live, "
				"%llu created, %llu released, %llu texture evictions",
				i, texture.is_valid() ? "uploaded" : "empty", slots, size_t(render::kLookLutCacheCap),
				(unsigned long long)env.lut_builds, (unsigned long long)env.lut_evictions, live,
				(unsigned long long)lut_textures_created_, (unsigned long long)lut_textures_freed_,
				(unsigned long long)lut_texture_evictions_)));
	}
}

void LookBridge::apply(const render::LookFrame &p_f, bool p_force) {

	const bool first = p_force || !sent_;
	render::LookFrame &s = sent_ ? *sent_ : sent_.emplace(p_f);

	if (first || moved3(s.sun_direction, p_f.sun_direction) || moved3(s.sun_color, p_f.sun_color) || moved(s.sun_energy, p_f.sun_energy)) {
		Vector3 d(p_f.sun_direction[0], p_f.sun_direction[1], p_f.sun_direction[2]);
		static const bool turned = has_user_arg("look-sun-turned");
		if (turned) {
			d.x = -d.x;
			d.z = -d.z;
			if (first) {
				UtilityFunctions::print("[look] sun azimuth turned 180 degrees");
			}
		}
		d = d.length_squared() > 1e-8f ? d.normalized() : Vector3(0, -1, 0);
		const Vector3 up = std::fabs(d.y) > 0.99f ? Vector3(0, 0, 1) : Vector3(0, 1, 0);
		sun_->set_transform(Transform3D(Basis::looking_at(d, up), Vector3()));
		sun_->set_color(color3(p_f.sun_color));
		sun_->set_param(Light3D::PARAM_ENERGY, p_f.sun_energy);
		sun_->set_visible(p_f.sun_energy > 0.0f);
		s.sun_direction = p_f.sun_direction;
		s.sun_color = p_f.sun_color;
		s.sun_energy = p_f.sun_energy;
	}

	if (first || moved(s.sun_specular_scale, p_f.sun_specular_scale)) {
		RenderingServer::get_singleton()->global_shader_parameter_set(
				to_godot(std::string(render::kSunSpecularScaleGlobal)), p_f.sun_specular_scale);
		s.sun_specular_scale = p_f.sun_specular_scale;
	}

	if (first || moved3(s.translucency, p_f.translucency)) {
		RenderingServer::get_singleton()->global_shader_parameter_set(
				to_godot(std::string(render::kTranslucencyGlobal)),
				Vector3(p_f.translucency[0], p_f.translucency[1], p_f.translucency[2]));
		s.translucency = p_f.translucency;
		if (first) {
			char line[128];
			std::snprintf(line, sizeof(line), "[look] %s set to %.3f %.3f %.3f",
					std::string(render::kTranslucencyGlobal).c_str(), double(p_f.translucency[0]),
					double(p_f.translucency[1]), double(p_f.translucency[2]));
			UtilityFunctions::print(line);
		}
	}

	if (first || envmap_dirty_ || moved(s.custom_envmap_scale, p_f.custom_envmap_scale) ||
			moved(s.custom_envmap_ambient, p_f.custom_envmap_ambient) ||
			moved(s.sky_visibility_exponent, p_f.sky_visibility_exponent) ||
			moved(s.sky_envmap_shadow_scale, p_f.sky_envmap_shadow_scale)) {
		render::EnvmapParams params;
		params.custom_scale = p_f.custom_envmap_scale;
		params.custom_ambient = p_f.custom_envmap_ambient;
		params.exponent = p_f.sky_visibility_exponent;
		params.shadow_scale = p_f.sky_envmap_shadow_scale;
		const std::array<float, 4> g = render::envmap_params_global(params);
		RenderingServer::get_singleton()->global_shader_parameter_set(
				to_godot(std::string(render::kEnvmapParamsGlobal)), Vector4(g[0], g[1], g[2], g[3]));
		s.custom_envmap_scale = p_f.custom_envmap_scale;
		s.custom_envmap_ambient = p_f.custom_envmap_ambient;
		s.sky_visibility_exponent = p_f.sky_visibility_exponent;
		s.sky_envmap_shadow_scale = p_f.sky_envmap_shadow_scale;
		if (first || envmap_dirty_) {
			UtilityFunctions::print(to_godot(core::fmt("[look] %s set to %.3f %.3f %.3f %.3f (custom envmap %s)",
					std::string(render::kEnvmapParamsGlobal).c_str(), double(g[0]), double(g[1]), double(g[2]),
					double(g[3]), custom_envmap_bound_ ? "bound" : "not bound")));
		}
		envmap_dirty_ = false;
	}

	const bool sky_visibility_pass = plan_ != nullptr && plan_->probe.sky_visibility_pass;
	const render::LightPassHemisphere hemisphere = render::light_pass_hemisphere_of(p_f, sky_visibility_pass);
	if (first || moved3(s.hemisphere_top, hemisphere.top) || moved3(s.hemisphere_bottom, hemisphere.bottom) ||
			moved3(s.hemisphere_direction, hemisphere.direction)) {
		const std::pair<std::string_view, const render::LookVec3 *> globals[] = {
			{ render::kHemisphereTopGlobal, &hemisphere.top },
			{ render::kHemisphereBottomGlobal, &hemisphere.bottom },
			{ render::kHemisphereDirectionGlobal, &hemisphere.direction },
		};
		for (const auto &[name, value] : globals) {
			RenderingServer::get_singleton()->global_shader_parameter_set(to_godot(std::string(name)), vector3(*value));
		}
		s.hemisphere_top = hemisphere.top;
		s.hemisphere_bottom = hemisphere.bottom;
		s.hemisphere_direction = hemisphere.direction;
		if (first) {
			UtilityFunctions::print(to_godot(core::fmt("[look] hemisphere top %.3f %.3f %.3f bottom %.3f %.3f %.3f "
													   "direction %.3f %.3f %.3f (%s light pass)",
					double(hemisphere.top[0]), double(hemisphere.top[1]), double(hemisphere.top[2]),
					double(hemisphere.bottom[0]), double(hemisphere.bottom[1]), double(hemisphere.bottom[2]),
					double(hemisphere.direction[0]), double(hemisphere.direction[1]), double(hemisphere.direction[2]),
					sky_visibility_pass ? "skyVis" : "hemisphere")));
		}
	}

	if (first || s.outdoor_block != p_f.outdoor_block) {
		for (size_t i = 0; i < render::kOutdoorBlockGlobals.size(); ++i) {
			const std::array<float, 4> &v = p_f.outdoor_block[i];
			RenderingServer::get_singleton()->global_shader_parameter_set(
					to_godot(std::string(render::kOutdoorBlockGlobals[i].second)), Vector4(v[0], v[1], v[2], v[3]));
		}
		s.outdoor_block = p_f.outdoor_block;
	}

	if (first || moved3(s.transparent_fade, p_f.transparent_fade)) {
		RenderingServer::get_singleton()->global_shader_parameter_set(
				to_godot(std::string(render::kTransparentFadeGlobal)), vector3(p_f.transparent_fade));
		s.transparent_fade = p_f.transparent_fade;
		if (first) {
			UtilityFunctions::print(
					to_godot(core::fmt("[look] transparent fade %.1f %.1f %.2f", double(p_f.transparent_fade[0]),
							double(p_f.transparent_fade[1]), double(p_f.transparent_fade[2]))));
		}
	}

	if (first || moved3(s.ambient_up, p_f.ambient_up) || moved3(s.ambient_horizon, p_f.ambient_horizon) ||
			moved3(s.ambient_down, p_f.ambient_down) || moved(s.sky_brightness, p_f.sky_brightness) ||
			moved3(s.horizon, p_f.horizon) || s.sky_rotation != p_f.sky_rotation || s.uv_min_x != p_f.uv_min_x ||
			s.uv_max_x != p_f.uv_max_x || s.uv_min_y != p_f.uv_min_y || s.uv_max_y != p_f.uv_max_y ||
			moved(s.panoramic_tile, p_f.panoramic_tile) || moved_lobe(s.sun_lobe, p_f.sun_lobe) ||
			moved_lobe(s.back_lobe, p_f.back_lobe)) {
		sky_material_->set_shader_parameter("ambient_up", color3(p_f.ambient_up));
		sky_material_->set_shader_parameter("ambient_horizon", color3(p_f.ambient_horizon));
		sky_material_->set_shader_parameter("ambient_down", color3(p_f.ambient_down));
		sky_material_->set_shader_parameter("sun_lobe_axis", vector3(p_f.sun_lobe.axis));
		sky_material_->set_shader_parameter("sun_lobe_color", color3(p_f.sun_lobe.color));
		sky_material_->set_shader_parameter("sun_lobe_size", p_f.sun_lobe.size);
		sky_material_->set_shader_parameter("back_lobe_axis", vector3(p_f.back_lobe.axis));
		sky_material_->set_shader_parameter("back_lobe_color", color3(p_f.back_lobe.color));
		sky_material_->set_shader_parameter("back_lobe_size", p_f.back_lobe.size);
		sky_material_->set_shader_parameter("brightness", p_f.sky_brightness);
		sky_material_->set_shader_parameter("rotation", p_f.sky_rotation);
		sky_material_->set_shader_parameter("uv_ranges", Vector4(p_f.uv_max_x - p_f.uv_min_x, p_f.uv_min_x, p_f.uv_max_y - p_f.uv_min_y, p_f.uv_min_y));
		sky_material_->set_shader_parameter("uv_tile", p_f.panoramic_tile);
		sky_material_->set_shader_parameter("horizon", color3(p_f.horizon));
		s.ambient_up = p_f.ambient_up;
		s.ambient_horizon = p_f.ambient_horizon;
		s.ambient_down = p_f.ambient_down;
		s.sun_lobe = p_f.sun_lobe;
		s.back_lobe = p_f.back_lobe;
		s.sky_brightness = p_f.sky_brightness;
		s.sky_rotation = p_f.sky_rotation;
		s.uv_min_x = p_f.uv_min_x;
		s.uv_max_x = p_f.uv_max_x;
		s.uv_min_y = p_f.uv_min_y;
		s.uv_max_y = p_f.uv_max_y;
		s.panoramic_tile = p_f.panoramic_tile;
		s.horizon = p_f.horizon;
	}

	if (first || s.fog != p_f.fog || moved(s.fog_begin, p_f.fog_begin) || moved(s.fog_end, p_f.fog_end) || moved(s.fog_density, p_f.fog_density) ||
			moved(s.fog_curve, p_f.fog_curve) || moved3(s.fog_color, p_f.fog_color)) {
		environment_->set_fog_enabled(p_f.fog && !debug_off("fog"));
		if (p_f.fog) {
			const float level = peak3(p_f.fog_color);
			environment_->set_fog_light_color(level > 1e-6f ? Color(p_f.fog_color[0] / level, p_f.fog_color[1] / level, p_f.fog_color[2] / level) : Color(0, 0, 0));
			environment_->set_fog_light_energy(level);
			environment_->set_fog_density(p_f.fog_density);
			environment_->set_fog_depth_curve(p_f.fog_curve);
			environment_->set_fog_depth_begin(p_f.fog_begin);
			environment_->set_fog_depth_end(std::fmax(p_f.fog_end, p_f.fog_begin + 1.0f));
		}
		s.fog = p_f.fog;
		s.fog_begin = p_f.fog_begin;
		s.fog_end = p_f.fog_end;
		s.fog_density = p_f.fog_density;
		s.fog_curve = p_f.fog_curve;
		s.fog_color = p_f.fog_color;
	}

	if (first || moved(s.middle_gray, p_f.middle_gray) || moved(s.min_exposure, p_f.min_exposure) ||
			moved(s.max_exposure, p_f.max_exposure) || moved(s.exposure_time, p_f.exposure_time) ||
			moved3(s.bloom, p_f.bloom) || moved(s.exposure, p_f.exposure)) {
		static const std::string fixed = user_arg_value("look-exposure");
		// WHY: a checks build's --hold-exposure disables auto exposure and fixes the tonemap exposure at the look's
		// maximum, so captures taken frames apart get the same exposure and cannot vary with the metered luminance.
		static const bool held = has_check_arg("hold-exposure");
		const bool automatic = fixed.empty() && !debug_off("exposure") && !held;
		const render::LookGlobalPostProcessSettings post_settings;
		const render::LookBloomPlan plan = render::look_bloom_plan(p_f, post_settings, 1.0f);
		render::LookBloomPlan effective = plan;
		if (debug_off("bloom")) {
			effective.on = false;
			effective.composite_scale = {};
		}
		const render::LookExposureMeterSource meter =
				render::look_exposure_meter_source(effective, post_settings);
		const render::LookExposure look_exposure = render::look_exposure_of(p_f, post_settings);
		const bool metering_enabled = automatic && meter.metered;
		float fixed_exposure = held ? p_f.max_exposure : p_f.exposure;
		if (!fixed.empty()) {
			fixed_exposure = float(std::atof(fixed.c_str()));
		} else if (!held && look_exposure.force_exposure != -1.0f) {
			fixed_exposure = look_exposure.force_exposure;
		}
		exposure_effect_->set_enabled(true);
		exposure_effect_->set_post(look_exposure, effective, meter, metering_enabled, fixed_exposure);
		environment_->set_tonemap_exposure(1.0f);
		s.middle_gray = p_f.middle_gray;
		s.min_exposure = p_f.min_exposure;
		s.max_exposure = p_f.max_exposure;
		s.exposure_time = p_f.exposure_time;
		s.exposure = p_f.exposure;
		s.bloom = p_f.bloom;
		if (first) {
			UtilityFunctions::print(to_godot(core::fmt("[look] bloom %s at %.3f %.3f %.3f", plan.on ? "on" : "off",
					double(p_f.bloom[0]), double(p_f.bloom[1]), double(p_f.bloom[2]))));
		}
	}

	apply_sky(render::look_sky_pass(p_f), first);

	const render::LookVec3 cloud_camera{ built_position_[0], built_position_[1], built_position_[2] };
	const render::LookCloudPass cloud = render::look_cloud_pass(p_f, cloud_camera, 0.0);
	const RID cloud_texture = cloud.on && !debug_off("cloud") ? look_texture(cloud.texture) : RID();
	if (first || cloud_texture != cloud_texture_ || (cloud_texture.is_valid() && moved3(cloud_light_, cloud.light)) ||
			moved(s.cloud_shadow.size, p_f.cloud_shadow.size) ||
			moved(s.cloud_shadow.coverage, p_f.cloud_shadow.coverage) ||
			moved(s.cloud_shadow.exponent, p_f.cloud_shadow.exponent) ||
			moved(s.cloud_shadow.speed[0], p_f.cloud_shadow.speed[0]) ||
			moved(s.cloud_shadow.speed[1], p_f.cloud_shadow.speed[1])) {
		RenderingServer *rs = RenderingServer::get_singleton();
		const bool on = cloud_texture.is_valid();
		rs->global_shader_parameter_set(to_godot(std::string(render::kCloudTextureGlobal)), cloud_texture);
		rs->global_shader_parameter_set(to_godot(std::string(render::kCloudScrollGlobal)),
				Vector4(cloud.offset_scale[0], cloud.offset_scale[1], cloud.offset_scale[2], on ? 1.0f : 0.0f));
		rs->global_shader_parameter_set(to_godot(std::string(render::kCloudShapeGlobal)),
				Vector2(cloud.coverage_exponent[0], cloud.coverage_exponent[1]));
		rs->global_shader_parameter_set(to_godot(std::string(render::kCloudLightGlobal)), vector3(cloud.light));
		if (first || on != cloud_texture_.is_valid()) {
			UtilityFunctions::print(
					to_godot(core::fmt("[look] cloud shadows %s: %s size %.1f coverage %.3f exponent %.3f",
							on ? "on" : "off", cloud.texture.c_str(), double(p_f.cloud_shadow.size),
							double(p_f.cloud_shadow.coverage), double(cloud.coverage_exponent[1]))));
		}
		cloud_texture_ = cloud_texture;
		cloud_light_ = cloud.light;
		s.cloud_shadow = p_f.cloud_shadow;
	}

	const render::LookAo ao = render::look_ao(p_f);
	if (first || !same_ao(render::look_ao(s), ao)) {
		ao_effect_->set_ao(debug_off("ao") ? render::LookAo{} : ao);
		s.dynamic_ao = p_f.dynamic_ao;
		if (first) {
			UtilityFunctions::print(to_godot(core::fmt("[look] dynamic AO %s: radius %.3f attenuation %.3f angle bias "
													   "%.3f power %.3f contrast %.3f footprint %.3f method %s",
					ao.on ? "on" : "off", double(ao.radius), double(ao.attenuation), double(ao.angle_bias),
					double(ao.power), double(ao.contrast), double(ao.footprint),
					ao.method == render::kDynamicAOMethodSsao ? "SSAO" : "HBAO")));
		}
	}

	const Ref<ImageTexture3D> target = !debug_off("lut") && p_f.lut >= 0 && size_t(p_f.lut) < luts_.size()
			? luts_[size_t(p_f.lut)] : Ref<ImageTexture3D>();
	const bool have = target.is_valid();
	if (first || p_f.lut != s.lut || target != applied_lut_) {
		environment_->set_adjustment_enabled(have);
		// WHY: an evicted slot's texture is released only once Environment drops its reference to it.
		environment_->set_adjustment_color_correction(have ? Ref<Texture>(target) : Ref<Texture>());
		applied_lut_ = target;
		s.lut = p_f.lut;
	}
	if (!applied_ || applied_->custom_envmap != p_f.custom_envmap) {
		custom_envmap_dirty_ = true;
	}
	applied_ = p_f;
	capture_requested_ = true;
}

void LookBridge::apply_sky(const render::LookSkyPass &p_pass, bool p_first) {
	const bool clouds_on = !debug_off("sky-clouds");
	const RID cloud0 = clouds_on && p_pass.layers > 0 ? look_texture(p_pass.slots[0].texture) : RID();
	const RID cloud1 = clouds_on && p_pass.layers > 1 ? look_texture(p_pass.slots[1].texture) : RID();
	const RID mask = cloud0.is_valid() && !p_pass.mask.empty() ? look_texture(p_pass.mask) : RID();
	const int32_t layers = cloud0.is_valid() ? (cloud1.is_valid() ? 2 : 1) : 0;
	const bool sun = p_pass.sun && !debug_off("sun-disc");
	if (!p_first && sky_layers_ == layers && sky_sun_ == sun && sky_mask_ == mask && same_sky(sky_pass_, p_pass)) {
		return;
	}
	sky_material_->set_shader_parameter("has_sun", sun);
	sky_material_->set_shader_parameter("sun_axis", vector3(p_pass.sun_axis));
	sky_material_->set_shader_parameter("sun_color", color3(p_pass.sun_color));
	sky_material_->set_shader_parameter("sun_size", p_pass.sun_size);
	sky_material_->set_shader_parameter("cloud_layers", layers);
	sky_material_->set_shader_parameter("cloud_sun_color", color3(p_pass.cloud_sun_color));
	sky_material_->set_shader_parameter("has_mask", mask.is_valid());
	if (mask.is_valid()) {
		sky_material_->set_shader_parameter("cloud_mask", mask);
	}
	const RID textures[2] = { cloud0, cloud1 };
	for (size_t k = 0; k < 2; ++k) {
		const render::LookCloudLayer &l = p_pass.slots[k];
		const std::string slot = std::to_string(k);
		if (textures[k].is_valid()) {
			sky_material_->set_shader_parameter(to_godot("cloud" + slot), textures[k]);
		}
		const float rotation_rad = float(double(l.rotation) * double(std::numbers::pi_v<float>) / 180.0);
		const float wind_rad = float(double(p_pass.wind_direction) * double(std::numbers::pi_v<float>) / 180.0);
		const float scale = l.altitude > 0.0f ? float(double(l.tile) / double(l.altitude)) : 0.0f;
		sky_material_->set_shader_parameter(
				to_godot("cloud_shape" + slot), Vector4(l.altitude, l.alpha_mul, l.sun_intensity, l.sun_power));
		sky_material_->set_shader_parameter(to_godot("cloud_move" + slot),
				Vector4(std::cos(rotation_rad), std::sin(rotation_rad), scale, l.speed));
		sky_material_->set_shader_parameter("cloud_wind", Vector2(std::cos(wind_rad), std::sin(wind_rad)));
		sky_material_->set_shader_parameter(
				to_godot("cloud_tint" + slot), Vector4(l.color[0], l.color[1], l.color[2], l.ambient));
	}
	if (p_first || sky_layers_ != layers || sky_sun_ != sun || sky_mask_ != mask) {
		UtilityFunctions::print(to_godot(core::fmt("[look] sky sun disc %s (size %.4f), %d cloud layer(s)%s",
				sun ? "on" : "off", double(p_pass.sun_size), int(layers), mask.is_valid() ? " under the mask" : "")));
	}
	sky_pass_ = p_pass;
	sky_layers_ = layers;
	sky_sun_ = sun;
	sky_mask_ = mask;
	sky_cloud_rids_[0] = cloud0;
	sky_cloud_rids_[1] = cloud1;
	sky_mask_rid_ = mask;
}

bool LookBridge::frame_textures_changed() const {
	if (!applied_ || plan_ == nullptr || upload_ == nullptr) {
		return false;
	}
	const render::LookSkyPass pass = render::look_sky_pass(*applied_);
	const bool clouds_on = !debug_off("sky-clouds");
	const RID cloud0 = clouds_on && pass.layers > 0 ? look_texture(pass.slots[0].texture) : RID();
	const RID cloud1 = clouds_on && pass.layers > 1 ? look_texture(pass.slots[1].texture) : RID();
	const RID mask = cloud0.is_valid() && !pass.mask.empty() ? look_texture(pass.mask) : RID();
	if (cloud0 != sky_cloud_rids_[0] || cloud1 != sky_cloud_rids_[1] || mask != sky_mask_rid_) {
		return true;
	}
	const render::LookCloudPass cloud = render::look_cloud_pass(*applied_, render::LookVec3{}, 0.0);
	const RID cloud_texture = cloud.on && !debug_off("cloud") ? look_texture(cloud.texture) : RID();
	return cloud_texture != cloud_texture_;
}

// SOURCE: notes R17-VE-blend R4 c and its checker: the sky's textures are taken from the last visible environment
// with a Sky component, so an area's own panorama, alpha and gradient replace the base's inside it.
void LookBridge::bind_sky_textures(const std::array<std::string, 3> &p_names) {
	static constexpr std::array<const char *, 3> kFlags{ "has_panorama", "has_alpha", "has_gradient" };
	bool changed = false;
	for (size_t i = 0; i < p_names.size(); ++i) {
		if (sky_bound_[i] && sky_names_[i] == p_names[i]) {
			continue;
		}
		const RID texture = p_names[i].empty() ? RID() : look_texture(p_names[i]);
		if (!p_names[i].empty() && !texture.is_valid()) {
			continue;
		}
		if (texture.is_valid()) {
			sky_material_->set_shader_parameter(render::kSkyTextureSlots[i], texture);
		}
		sky_material_->set_shader_parameter(kFlags[i], texture.is_valid());
		sky_names_[i] = p_names[i];
		sky_bound_[i] = true;
		changed = true;
	}
	if (changed) {
		UtilityFunctions::print(to_godot(core::fmt("[look] sky textures: panorama %s, alpha %s, gradient %s",
				sky_names_[0].empty() ? "none" : sky_names_[0].c_str(),
				sky_names_[1].empty() ? "none" : sky_names_[1].c_str(),
				sky_names_[2].empty() ? "none" : sky_names_[2].c_str())));
	}
}

RID LookBridge::look_texture(const std::string &p_name) const {
	if (plan_ == nullptr || upload_ == nullptr) {
		return RID();
	}
	for (const auto &[name, index] : plan_->look_textures) {
		if (name == p_name && index >= 0) {
			return upload_->texture_rid(uint32_t(index));
		}
	}
	return RID();
}

void LookBridge::cut() {
	cut_pending_ = plan_ != nullptr;
}

void LookBridge::set_logic_environment(uint32_t p_node, std::string_view p_name, float p_weight) {
	if (plan_ == nullptr) {
		return;
	}
	const std::optional<size_t> index = render::look_logic_index(plan_->look_environment, p_name);
	if (!index) {
		return;
	}
	const auto shown = [](float p_w) { return std::isfinite(p_w) && p_w > 1e-6f; };
	size_t at = 0;
	while (at < logic_nodes_.size() && logic_nodes_[at] != p_node) {
		++at;
	}
	const bool added = at == logic_nodes_.size();
	const float previous = added ? 0.0f : logic_[at].weight;
	const bool was = !added && shown(previous);
	if (added) {
		logic_nodes_.push_back(p_node);
		logic_.push_back(render::LookLogicWeight{ *index, p_weight });
	}
	logic_[at].weight = p_weight;
	if (added || previous != p_weight) {
		frame_dirty_ = true;
	}
	if (was != shown(p_weight)) {
		UtilityFunctions::print(to_godot(core::fmt("[look] logic environment %.*s (node %u) %s", int(p_name.size()),
				p_name.data(), unsigned(p_node), shown(p_weight) ? "blends" : "left out")));
	}
}

void LookBridge::set_area_drive(std::string_view p_name, std::optional<float> p_visibility, bool p_excluded) {
	if (plan_ == nullptr) {
		return;
	}
	for (const size_t index : render::look_logic_areas(plan_->look_environment, p_name)) {
		const auto known = std::find_if(area_drives_.begin(), area_drives_.end(),
				[&](const render::LookAreaDrive &p_d) { return p_d.index == index; });
		const bool existed = known != area_drives_.end();
		const std::optional<float> old_visibility = existed ? known->visibility : std::optional<float>();
		const bool old_excluded = existed && known->excluded;
		render::LookAreaDrive &d = existed ? *known : area_drives_.emplace_back();
		d.index = index;
		d.visibility = p_visibility;
		d.excluded = p_excluded;
		if (!existed || old_visibility != p_visibility || old_excluded != p_excluded) {
			frame_dirty_ = true;
		}
	}
}

void LookBridge::apply_shadows(
		const render::LookFrame &p_frame, const Camera3D *p_camera, float p_camera_shadow_scale) {
	const render::ViewCamera view = p_camera != nullptr ? view_camera(*p_camera) : render::ViewCamera{};
	const float distance = render::sun_shadow_distance(
			shadow_settings_, p_frame.sun_shadow_distance, view.near_plane, view.far_plane, p_camera_shadow_scale);
	const render::LookVec3 &c = p_frame.sun_color;
	const bool on = p_camera != nullptr &&
			render::sun_cascades_built(shadow_settings_, p_frame.outdoor_light,
					{ c[0] * p_frame.sun_energy, c[1] * p_frame.sun_energy, c[2] * p_frame.sun_energy }, distance);
	const render::LookVec3 &d = p_frame.sun_direction;
	const bf3::core::Vec3 direction =
			render::sun_shadow_direction({ d[0], d[1], d[2] }, p_frame.sun_shadow_height_scale);
	const bool same_view = shadow_view_valid_ && view.position == shadow_view_.position &&
			view.right == shadow_view_.right && view.up == shadow_view_.up && view.forward == shadow_view_.forward &&
			view.fov_y == shadow_view_.fov_y && view.aspect == shadow_view_.aspect &&
			view.near_plane == shadow_view_.near_plane && view.far_plane == shadow_view_.far_plane;
	if (shadows_sent_ && on == shadows_on_ && distance == shadow_distance_ && same_view &&
			(!on || direction == shadow_direction_)) {
		return;
	}
	shadow_view_ = view;
	shadow_view_valid_ = true;
	shadow_direction_ = direction;
	cascades_ =
			on ? render::sun_cascades(shadow_settings_, view, distance, direction) : std::vector<render::SunCascade>();
	const std::vector<float> splits = render::sun_cascade_splits(shadow_settings_, view.near_plane, distance);
	shadows_sent_ = true;
	shadows_on_ = on;
	shadow_distance_ = distance;
	shadow_splits_ = splits;
	// SOURCE: notes R18-VG-shadbias B2: the sun cascades use group 6 by default, DepthBias 4, slope 2.4, clamp 0.

	// STAND-IN: Godot's shadow_bias and shadow_normal_bias cannot express D3D rasterizer bias units or slope-scaled
	// bias, so Godot's light defaults stay. Settle: a note matching Godot's shadow bias formula to group 6.
	sun_->set_shadow(on);
	if (!on || splits.size() != 4) {
		return;
	}
	const float range = std::max(distance - view.near_plane, 1e-3f);
	const float first = kGodotFirstSplitShare * (splits[1] - view.near_plane);
	sun_->set_param(Light3D::PARAM_SHADOW_MAX_DISTANCE, distance);
	sun_->set_param(Light3D::PARAM_SHADOW_SPLIT_1_OFFSET, first / range);
	sun_->set_param(Light3D::PARAM_SHADOW_SPLIT_2_OFFSET, (splits[1] - view.near_plane) / range);
	sun_->set_param(Light3D::PARAM_SHADOW_SPLIT_3_OFFSET, (splits[2] - view.near_plane) / range);
}

void LookBridge::set_effect_environment(std::string_view p_source, std::string_view p_environment, float p_visibility) {
	if (plan_ == nullptr) {
		return;
	}
	const std::pair<std::string, std::string> key{ core::to_lower_ascii(p_source), core::to_lower_ascii(p_environment) };
	const auto known = effect_weights_.find(key);
	const float old_weight = known != effect_weights_.end() ? known->second : 0.0f;
	const bool was = old_weight > 1e-6f;
	const float visibility = std::isfinite(p_visibility) ? std::clamp(p_visibility, 0.0f, 1.0f) : 0.0f;
	const bool now = visibility > 1e-6f;
	if (now) {
		effect_weights_[key] = visibility;
	} else {
		effect_weights_.erase(key);
	}
	if (was != now || (now && old_weight != visibility)) {
		frame_dirty_ = true;
	}
	if (was == now) {
		return;
	}
	for (const render::LookEffectEnvironment &e : plan_->look_environment.effects) {
		if (core::iequals_ascii(e.source, p_source) && core::iequals_ascii(e.name, p_environment)) {
			UtilityFunctions::print(to_godot(core::fmt("[look] effect environment %s (from %s) %s", e.name.c_str(),
					e.source.c_str(), now ? "blends" : "left out")));
		}
	}
}

void LookBridge::sync_effect_environments(const std::vector<bf3::fx::EffectEnvironmentVisibility> &p_active) {
	if (p_active.empty() && effect_weights_.empty()) {
		return;
	}
	std::map<std::pair<std::string, std::string>, float> next;
	for (const bf3::fx::EffectEnvironmentVisibility &v : p_active) {
		if (!(v.visibility > 1e-6f) || !std::isfinite(v.visibility)) {
			continue;
		}
		const std::pair<std::string, std::string> key{ core::to_lower_ascii(v.source), core::to_lower_ascii(v.environment) };
		const float weight = std::clamp(v.visibility, 0.0f, 1.0f);
		const auto known = next.find(key);
		if (known == next.end()) {
			next[key] = weight;
		} else if (known->second < weight) {
			known->second = weight;
		}
	}
	std::vector<std::pair<std::string, std::string>> gone;
	for (const auto &[key, weight] : effect_weights_) {
		if (weight > 1e-6f && next.find(key) == next.end()) {
			gone.push_back(key);
		}
	}
	for (const std::pair<std::string, std::string> &key : gone) {
		set_effect_environment(key.first, key.second, 0.0f);
	}
	for (const auto &[key, weight] : next) {
		set_effect_environment(key.first, key.second, weight);
	}
}

float LookBridge::view_distance(float p_unset) const {
	return applied_ ? render::look_view_distance(*applied_, p_unset) : p_unset;
}

std::string LookBridge::describe() const {
	if (!applied_) {
		return "look: not built";
	}
	const render::LookFrame &f = *applied_;
	const std::optional<ExposureReading> measured =
			exposure_effect_.is_valid() ? exposure_effect_->read() : std::nullopt;
	const std::string failure = exposure_effect_.is_valid() ? exposure_effect_->error() : std::string();
	std::string measured_text = "; measured exposure none";
	if (measured) {
		measured_text =
				core::fmt("; measured exposure %.4f at luminance %.5f after %llu frames, the rule's target %.4f",
						double(measured->state.exposure), double(measured->state.luminance),
						static_cast<unsigned long long>(measured->frames),
						double(render::exposure_target(measured->state.luminance, render::look_exposure_of(f))));
	} else if (!failure.empty()) {
		measured_text = "; exposure effect failed: " + failure;
	}
	std::string cascades =
			shadows_on_ ? "in " + std::to_string(shadow_splits_.size() - 1) + " cascades split at" : "off";
	for (size_t i = 1; shadows_on_ && i + 1 < shadow_splits_.size(); ++i) {
		cascades += core::fmt(" %.2f", double(shadow_splits_[i]));
	}
	char line[1200];
	std::snprintf(line, sizeof(line),
			"look L1: sun (%.3f %.3f %.3f) x %.2f; sun shadows to %.0f m %s; ambient up (%.3f %.3f %.3f) down (%.3f "
			"%.3f "
			"%.3f); sky box sun lobe "
			"(%.3f %.3f %.3f) size %.3f, "
			"back lobe (%.3f %.3f %.3f) size %.3f; sky x%.2f (textures %d%d%d); fog %s %.0f..%.0f m "
			"density %.3f curve %.2f; middle grey %.3f exposure %.2f (%.2f..%.2f) over %.2f s, tonemap %s; bloom %s "
			"(%.3f %.3f %.3f); lut %d",
			f.sun_color[0], f.sun_color[1], f.sun_color[2], f.sun_energy, double(shadow_distance_), cascades.c_str(),
			f.ambient_up[0], f.ambient_up[1], f.ambient_up[2], f.ambient_down[0], f.ambient_down[1], f.ambient_down[2],
			f.sun_lobe.color[0], f.sun_lobe.color[1], f.sun_lobe.color[2], f.sun_lobe.size, f.back_lobe.color[0],
			f.back_lobe.color[1], f.back_lobe.color[2], f.back_lobe.size, f.sky_brightness,
			int(sky_bound_[0] && !sky_names_[0].empty()), int(sky_bound_[1] && !sky_names_[1].empty()),
			int(sky_bound_[2] && !sky_names_[2].empty()), f.fog ? "on" : "off", f.fog_begin, f.fog_end, f.fog_density,
			f.fog_curve, f.middle_gray, f.exposure, f.min_exposure, f.max_exposure, f.exposure_time,
			render::look_tonemap_name(f.tonemap), render::look_glow(f).on ? "on" : "off", f.bloom[0], f.bloom[1],
			f.bloom[2], f.lut);
	std::string ao_text = "; dynamic AO off";
	if (ao_effect_.is_valid() && !ao_effect_->error().empty()) {
		ao_text = "; dynamic AO failed: " + ao_effect_->error();
	} else if (ao_effect_.is_valid() && ao_effect_->frames() > 0) {
		ao_text = core::fmt("; dynamic AO ran over %llu frames", static_cast<unsigned long long>(ao_effect_->frames()));
	} else if (ao_effect_.is_valid() && !ao_effect_->skipped().empty()) {
		ao_text = "; dynamic AO skipped: " + ao_effect_->skipped();
	}
	const size_t live = size_t(std::count_if(luts_.begin(), luts_.end(),
			[](const Ref<ImageTexture3D> &p_t) { return p_t.is_valid(); }));
	const render::LookEnvironment *env = plan_ != nullptr ? &plan_->look_environment : nullptr;
	const std::string lut_text = core::fmt(
			"; LUT cache %zu/%zu slots (built %llu, evicted %llu), %zu textures live, %llu created, %llu released, "
			"%llu texture evictions",
			luts_.size(), size_t(render::kLookLutCacheCap),
			env != nullptr ? (unsigned long long)env->lut_builds : 0ull,
			env != nullptr ? (unsigned long long)env->lut_evictions : 0ull, live,
			(unsigned long long)lut_textures_created_, (unsigned long long)lut_textures_freed_,
			(unsigned long long)lut_texture_evictions_);
	return line + measured_text + ao_text + "; " + screen_pass_.describe() + "; " + screen_effect_.describe() + lut_text;
}

}
