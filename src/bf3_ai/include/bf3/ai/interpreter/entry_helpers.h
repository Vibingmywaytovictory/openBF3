// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/HeliControl.cpp, PlaneControl.cpp, EntryHeliAimAt.cpp and
// EntryPlaneAimAt.cpp @c47317b
#pragma once

#include "bf3/ai/actionplan/aim_actions.h"
#include "bf3/ai/actionplan/statement.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/ai/vehicle/aerial_height_map.h"

#include "bf3/core/math.h"

#include <cmath>

namespace bf3::ai {

inline constexpr float kEntryPi = 3.1415927f;
inline constexpr float kEntryHalfPi = 1.5707964f;

inline bool entry_failed(bool &r_ok, bool &r_finished) {
	r_finished = true;
	r_ok = false;
	return true;
}

inline float clamp_input(float p_value, float p_minimum, float p_maximum) {
	return p_value < p_minimum ? p_minimum : (p_value > p_maximum ? p_maximum : p_value);
}

inline float clamp_cos(float p_value) {
	return clamp_input(p_value, -1.0f, 1.0f);
}

inline float entry_forward_speed(const Information &p_equipment, const IPIMobile &p_mobile) {
	return core::vec::dot(p_mobile.speed(), p_equipment.facing());
}

inline float entry_sign(float p_value) {
	return p_value > 0.0f ? 1.0f : (p_value < 0.0f ? -1.0f : 0.0f);
}

inline Vec3 local_rotation(const Transform &p_t, const Vec3 &p_value) {
	return { core::vec::dot(p_value, p_t.right), core::vec::dot(p_value, p_t.up),
		core::vec::dot(p_value, p_t.forward) };
}

inline Vec3 world_rotation(const Transform &p_t, const Vec3 &p_local) {
	return core::vec::add(core::vec::add(core::vec::scale(p_t.right, p_local.x), core::vec::scale(p_t.up, p_local.y)),
			core::vec::scale(p_t.forward, p_local.z));
}

// STAND-IN: a plan bot without the level's aerial height map reads ground at 0 m. Settle: none needed while every
// flying bot has the level's map.
inline float aerial_ground_at(const PlanBot &p_bot, const Vec3 &p_position) {
	const AerialHeightMap *const map = p_bot.aerial_height_map();
	return map != nullptr ? map->ground_height(p_position) : 0.0f;
}

inline void weapon_aim_errors(BAPAAimAt3d &r_aim, const WeaponInfo &p_weapon, const Vec3 &p_firing) {
	if (!r_aim.is_aim_vec_valid()) {
		r_aim.errors[1] = kEntryPi;
		r_aim.errors[0] = kEntryPi;
		return;
	}
	const Transform &w = p_weapon.absolute_transformation();
	const float pitch = std::acos(clamp_input(core::vec::dot(p_firing, w.up), -1.0f, 1.0f)) - kEntryHalfPi;
	float yaw = std::acos(clamp_input(core::vec::dot(p_firing, w.right), -1.0f, 1.0f)) - kEntryHalfPi;
	if (core::vec::dot(p_firing, w.forward) < 0.0f) {
		yaw = (yaw < 0.0f ? -kEntryPi : kEntryPi) - yaw;
	}
	r_aim.errors[1] = pitch;
	r_aim.errors[0] = yaw;
}

}
