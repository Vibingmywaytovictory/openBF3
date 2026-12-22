#pragma once

#include "bf3/render/light_probe.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/object_probe.h"

#include <array>
#include <cstdint>

namespace bf3::render {

// SOURCE: notes R22-EN-fxmesh F1-F2 and its checker 9, 11, 15-17: the constants a quad emitter's probe-lit particle
// draw receives from the blended visual environment and the view's L and H vectors.
struct EmitterLightConstants {
	LookVec3 key_color{};
	LookVec3 top_color{};
	LookVec3 bottom_color{};
	LookVec3 ambient_light{};
	LookVec3 ambient_key_light{};
	LookVec3 key_direction{};
	LookVec3 hemisphere_direction{};
	std::array<float, 3> fade{};
};

EmitterLightConstants emitter_light_constants(const LookEnvState &p_state);
EmitterLightConstants emitter_light_constants(const LookFrame &p_frame);

// SOURCE: notes R22-EN-fxmesh F10 checker 16: fallback rows are the closed form 0.572057 (Top - Bottom) H and
// 0.443114 (Top + Bottom) per colour row; the O row is not part of quad particles.
ProbeRows emitter_hemisphere_rows(const LookVec3 &p_top, const LookVec3 &p_bottom, const LookVec3 &p_h);

// SOURCE: notes R22-EN-fxmesh F10 checker 11: an emitter takes the slot record's R, G, B rows when its slot record
// pointer exists, else the visual environment's hemisphere rows.
ProbeRows emitter_rows(bool p_has_slot, const ProbeRows &p_slot_rows, const LookVec3 &p_top, const LookVec3 &p_bottom,
		const LookVec3 &p_h);

// SOURCE: notes R22-EN-fxmesh F2 and checker 15: ((1 - n.d)/2)^2, so n = L (d = -L) gives 1 and n = -L gives 0.
float emitter_key_factor(const LookVec3 &p_normal, const LookVec3 &p_key_direction);

// SOURCE: notes R22-EN-fxmesh F2 and checker 15: key = keyColor x ((1 - n.d)/2)^2 x k; the CPU source of k is Not found.
LookVec3 emitter_key_term(
		const LookVec3 &p_key_color, const LookVec3 &p_normal, const LookVec3 &p_key_direction, float p_k);

// SOURCE: notes R22-EN-fxmesh F2 and checker 16: ambient = max(0, row . (n, 1)) per channel.
LookVec3 emitter_ambient_term(const ProbeRows &p_rows, const LookVec3 &p_normal);

// SOURCE: notes R22-EN-fxmesh F2 and checker 16: C = (ambient + key) x vertex colour x texture.
LookVec3 emitter_lit_color(const ProbeRows &p_rows, const EmitterLightConstants &p_constants, const LookVec3 &p_normal,
		float p_k);

// SOURCE: notes R22-EN-fxmesh F10 checker 17: x = min(max((distance - Start)/(End - Start), 0), Clamp) and
// fade = 1 - (3 - 2x) x^2 with distance = |camPos - particle position|.
float emitter_fade_smoothstep(float p_distance, float p_start, float p_end, float p_clamp);

// SOURCE: notes R22-EN-fxmesh F1 and checker 9: g_screenSizeInv doubles both components together when its flag is set.
std::array<float, 4> emitter_screen_size_inv(float p_width, float p_height, bool p_double);

// SOURCE: notes R22-EN-fxmesh F1 and checker 9: xyz are the negated record vector and w is its dot with camPos.
std::array<float, 4> emitter_near_plane(const std::array<float, 3> &p_near_plane, const LookVec3 &p_camera_position);

// SOURCE: notes R22-EN-fxmesh F1 and checker 9: the pixel-shader id weights bits 0..3 by 4, 2, 1 and 8.
uint32_t emitter_pixel_shader_id(uint8_t p_record_flags);

}
