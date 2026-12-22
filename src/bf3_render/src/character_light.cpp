#include "bf3/render/character_light.h"

#include <algorithm>
#include <cmath>

namespace bf3::render {

namespace {

constexpr float kDegrees = 3.14159265358979f / 180.0f;
// SOURCE: notes R17-EN-dynprobe-shading S1 and its checker K1: linear weight 1.092548, constant weight 0.282095,
// overall pi / 6, over the six axis directions.
constexpr float kLinearWeight = 1.092548f;
constexpr float kConstantWeight = 0.282095f;
constexpr float kOverall = 0.5235988f;

}

// SOURCE: notes R17-EN-dynprobe-shading S1 and its checker K2: with the camera lock off, d = (sin A cos B, sin B,
// cos A cos B) from TopLightDirX and TopLightDirY in degrees.
core::Vec3 character_light_direction(const CharacterLighting &p_light) {
	const float a = p_light.top_light_dir_x * kDegrees;
	const float b = p_light.top_light_dir_y * kDegrees;
	return { std::sin(a) * std::cos(b), std::sin(b), std::cos(a) * std::cos(b) };
}

// SOURCE: notes R21-EN-charaxes C4, T1-T4 and its checker: row2 (the backward axis opposite the view direction) rotated
// about row0 (screen-right) by +CameraUpRotation degrees; Godot Camera3D basis.x is row0 and basis.z row2.
core::Vec3 character_light_camera_direction(
		const CharacterLighting &p_light, const core::Vec3 &p_row0, const core::Vec3 &p_row2) {
	const float a = p_light.camera_up_rotation * kDegrees;
	const core::Vec3 side = core::vec::cross(p_row0, p_row2);
	return core::vec::add(core::vec::scale(p_row2, std::cos(a)), core::vec::scale(side, std::sin(a)));
}

// SOURCE: notes R21-EN-charaxes C4, C5 and its checker: lock on takes the camera rows, lock off the world-fixed
// TopLightDirX / TopLightDirY direction.
core::Vec3 character_light_view_direction(
		const CharacterLighting &p_light, const core::Vec3 &p_row0, const core::Vec3 &p_row2) {
	if (p_light.lock_to_camera_direction) {
		return character_light_camera_direction(p_light, p_row0, p_row2);
	}
	return character_light_direction(p_light);
}

// SOURCE: notes R17-EN-dynprobe-shading S1 and its checker K1: t = 0.5 d . s + 0.5 and colour (1 - t) Bottom + t Top
// at each axis s, projected to L1 rows; the O row is (1, 1, 1, 1).
ProbeRows character_light_rows(const CharacterLighting &p_light, const core::Vec3 &p_direction) {
	ProbeRows out{};
	for (size_t axis = 0; axis < 3; ++axis) {
		for (const float sign : { 1.0f, -1.0f }) {
			core::Vec3 s;
			s[axis] = sign;
			const float t = 0.5f * core::vec::dot(p_direction, s) + 0.5f;
			for (size_t c = 0; c < 3; ++c) {
				const float colour = (1.0f - t) * p_light.bottom_light[c] + t * p_light.top_light[c];
				out[c][axis] += kOverall * colour * kLinearWeight * sign;
				out[c][3] += kOverall * colour * kConstantWeight;
			}
		}
	}
	out[3] = { 1.0f, 1.0f, 1.0f, 1.0f };
	return out;
}

ProbeRows character_light_frame_rows(
		const CharacterLighting &p_light, const core::Vec3 &p_row0, const core::Vec3 &p_row2) {
	return character_light_rows(p_light, character_light_view_direction(p_light, p_row0, p_row2));
}

// SOURCE: notes R17-EN-dynprobe-shading S2, S3 and checker K4, K5: no change without either enable or in 1p without
// FirstPersonEnable; Add sums the R, G, B rows; Blend lerps them by BlendFactor in [0, 1] and scales O by 1 - f.
ProbeRows combine_character_light(const ProbeRows &p_probe, const ProbeRows &p_character,
		const CharacterLighting &p_light, bool p_character_lighting_enable, bool p_first_person_view) {
	if (!p_character_lighting_enable || !p_light.character_light_enable ||
			(p_first_person_view && !p_light.first_person_enable)) {
		return p_probe;
	}
	ProbeRows out = p_probe;
	if (p_light.mode == CharacterLightingMode::Add) {
		for (size_t row = 0; row < 3; ++row) {
			for (size_t c = 0; c < 4; ++c) {
				out[row][c] += p_character[row][c];
			}
		}
		return out;
	}
	const float f = std::clamp(p_light.blend_factor, 0.0f, 1.0f);
	for (size_t row = 0; row < 3; ++row) {
		for (size_t c = 0; c < 4; ++c) {
			out[row][c] = (1.0f - f) * p_probe[row][c] + f * p_character[row][c];
		}
	}
	for (size_t c = 0; c < 4; ++c) {
		out[3][c] = (1.0f - f) * p_probe[3][c];
	}
	return out;
}

}
