#pragma once

#include "bf3/core/math.h"
#include "bf3/render/object_probe.h"

#include <cstdint>

namespace bf3::render {

enum class CharacterLightingMode : uint8_t {
	Add = 0,
	Blend = 1,
};

// STAND-IN: the member defaults stand where a level's environment has no CharacterLightingComponentData.
// Settle: the component's constructor defaults read.
struct CharacterLighting {
	bool character_light_enable = false;
	bool first_person_enable = false;
	CharacterLightingMode mode = CharacterLightingMode::Add;
	float blend_factor = 1.0f;
	core::Vec3 top_light{};
	core::Vec3 bottom_light{};
	bool lock_to_camera_direction = false;
	float camera_up_rotation = 0.0f;
	float top_light_dir_x = 0.0f;
	float top_light_dir_y = 0.0f;
};

core::Vec3 character_light_direction(const CharacterLighting &p_light);

core::Vec3 character_light_camera_direction(
		const CharacterLighting &p_light, const core::Vec3 &p_first_row, const core::Vec3 &p_third_row);

ProbeRows character_light_rows(const CharacterLighting &p_light, const core::Vec3 &p_direction);

ProbeRows combine_character_light(const ProbeRows &p_probe, const ProbeRows &p_character,
		const CharacterLighting &p_light, bool p_character_lighting_enable, bool p_first_person_view);

}
