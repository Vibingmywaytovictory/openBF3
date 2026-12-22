#include "bf3/render/emitter_light.h"

#include <algorithm>
#include <cmath>

namespace bf3::render {

namespace {

// SOURCE: notes R17-EN-dynprobe-shading S1 and checker K1: the hemisphere gradient projection constants.
constexpr float kGradientLinear = 0.572057f;
constexpr float kGradientConstant = 0.443114f;

LookVec3 add3(const LookVec3 &p_a, const LookVec3 &p_b) {
	return LookVec3{ p_a.x + p_b.x, p_a.y + p_b.y, p_a.z + p_b.z };
}

LookVec3 scale3(const LookVec3 &p_a, float p_s) {
	return LookVec3{ p_a.x * p_s, p_a.y * p_s, p_a.z * p_s };
}

}

EmitterLightConstants emitter_light_constants(const LookFrame &p_frame) {
	EmitterLightConstants out;
	out.key_color = p_frame.raw_sun_color;
	out.top_color = p_frame.raw_sky_color;
	out.bottom_color = p_frame.raw_ground_color;
	// SOURCE: notes R22-EN-fxmesh F1 and its checker 9: both ambient constants are 0.4 times their colour sum.
	out.ambient_light = scale3(add3(out.top_color, out.bottom_color), 0.4f);
	out.ambient_key_light = scale3(out.key_color, 0.4f);
	out.key_direction = p_frame.sun_direction;
	out.hemisphere_direction = p_frame.hemisphere_direction;
	out.fade = { p_frame.emitter_fade.x, p_frame.emitter_fade.y, p_frame.emitter_fade.z };
	return out;
}

EmitterLightConstants emitter_light_constants(const LookEnvState &p_state) {
	return emitter_light_constants(look_frame_of(p_state));
}

ProbeRows emitter_hemisphere_rows(const LookVec3 &p_top, const LookVec3 &p_bottom, const LookVec3 &p_h) {
	ProbeRows rows{};
	for (size_t c = 0; c < 3; ++c) {
		const float diff = kGradientLinear * (p_top[c] - p_bottom[c]);
		rows[c][0] = diff * p_h.x;
		rows[c][1] = diff * p_h.y;
		rows[c][2] = diff * p_h.z;
		rows[c][3] = kGradientConstant * (p_top[c] + p_bottom[c]);
	}
	return rows;
}

ProbeRows emitter_rows(bool p_has_slot, const ProbeRows &p_slot_rows, const LookVec3 &p_top, const LookVec3 &p_bottom,
		const LookVec3 &p_h) {
	if (!p_has_slot) {
		return emitter_hemisphere_rows(p_top, p_bottom, p_h);
	}
	ProbeRows rows{};
	for (size_t c = 0; c < 3; ++c) {
		rows[c] = p_slot_rows[c];
	}
	return rows;
}

float emitter_key_factor(const LookVec3 &p_normal, const LookVec3 &p_key_direction) {
	const float n_dot_d = core::vec::dot(p_normal, p_key_direction);
	const float t = 0.5f * (1.0f - n_dot_d);
	return t * t;
}

LookVec3 emitter_key_term(
		const LookVec3 &p_key_color, const LookVec3 &p_normal, const LookVec3 &p_key_direction, float p_k) {
	return scale3(p_key_color, emitter_key_factor(p_normal, p_key_direction) * p_k);
}

LookVec3 emitter_ambient_term(const ProbeRows &p_rows, const LookVec3 &p_normal) {
	LookVec3 out{};
	for (size_t c = 0; c < 3; ++c) {
		const float e = p_rows[c][0] * p_normal.x + p_rows[c][1] * p_normal.y + p_rows[c][2] * p_normal.z + p_rows[c][3];
		out[c] = std::max(0.0f, e);
	}
	return out;
}

LookVec3 emitter_lit_color(const ProbeRows &p_rows, const EmitterLightConstants &p_constants, const LookVec3 &p_normal,
		float p_k) {
	return add3(emitter_ambient_term(p_rows, p_normal),
			emitter_key_term(p_constants.key_color, p_normal, p_constants.key_direction, p_k));
}

float emitter_fade_smoothstep(float p_distance, float p_start, float p_end, float p_clamp) {
	if (!(p_end > p_start)) {
		return 1.0f;
	}
	// SOURCE: notes R22-EN-fxmesh F10 checker 17: x = saturate(min(max((distance - Start)/(End - Start), 0), Clamp)) and
	// fade = 1 - (3 - 2x) x^2 with distance = |camPos - particle position|; a non-positive span leaves the fade at 1.
	float x = (p_distance - p_start) / (p_end - p_start);
	if (!(x > 0.0f)) {
		return 1.0f;
	}
	const float limit = std::min(1.0f, std::max(0.0f, p_clamp));
	if (x > limit) {
		x = limit;
	}
	if (!(x > 0.0f)) {
		return 1.0f;
	}
	return 1.0f - (3.0f - 2.0f * x) * x * x;
}

std::array<float, 4> emitter_screen_size_inv(float p_width, float p_height, bool p_double) {
	const float k = p_double ? 2.0f : 1.0f;
	return { k / p_width, k / p_height, 0.0f, 0.0f };
}

std::array<float, 4> emitter_near_plane(const std::array<float, 3> &p_near_plane, const LookVec3 &p_camera_position) {
	return { -p_near_plane[0], -p_near_plane[1], -p_near_plane[2],
		p_near_plane[0] * p_camera_position.x + p_near_plane[1] * p_camera_position.y +
				p_near_plane[2] * p_camera_position.z };
}

uint32_t emitter_pixel_shader_id(uint8_t p_record_flags) {
	uint32_t id = 0;
	if (p_record_flags & 1u) {
		id += 4;
	}
	if (p_record_flags & 2u) {
		id += 2;
	}
	if (p_record_flags & 4u) {
		id += 1;
	}
	if (p_record_flags & 8u) {
		id += 8;
	}
	return id;
}

}
