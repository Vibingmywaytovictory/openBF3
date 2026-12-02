// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ControlFunctions.h and .cpp @c47317b
#pragma once

#include "bf3/ai/knowledge/ai_object.h"

namespace bf3::ai {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ControlFunctions.cpp @c47317b (a NaN fails the <= 0 test and
// reads as 1; the clamp sends a NaN to -1).
inline float control_sign(float p_v) {
	if (p_v <= 0.0f) {
		return 0.0f <= p_v ? 0.0f : -1.0f;
	}
	return 1.0f;
}

inline float control_clamp_unit(float p_v) {
	if (!(-1.0f <= p_v)) {
		return -1.0f;
	}
	return 1.0f < p_v ? 1.0f : p_v;
}

// WHY: BF2's regulators read the frame time from its timer; each takes it as p_dt here.
int get_intersection(
		const Vec2 &p_box_min, const Vec2 &p_box_max, const Vec2 &p_normal, const Vec2 &p_point, Vec2 &r_out);
void update_linear(float p_target, float p_current, float p_previous, float &r_control, float p_gain,
		float p_look_ahead, float p_scale, float p_dt);
void update_angle(float p_angle, float p_angle_change, float &r_control, float p_gain, float p_look_ahead,
		float p_scale, float p_dt);
int get_line_intersections(const Vec2 &p_a, const Vec2 &p_b, const Vec2 &p_c, const Vec2 &p_d, Vec2 &r_out1,
		Vec2 &r_out2, bool &r_is_segment, int p_axis, int p_line_axis);
int get_box_intersections(const Vec2 &p_a_min, const Vec2 &p_a_max, const Vec2 &p_b_min, const Vec2 &p_b_max,
		Vec2 &r_out_min, Vec2 &r_out_max);
bool is_in_box(const Vec2 &p_point, const Vec2 &p_box_min, const Vec2 &p_box_max);
void update_angle_outer_limit(float p_angle, float p_angle_change, float &r_control, float p_gain, float p_look_ahead,
		float p_limit_degrees, float p_limit_value, float p_limit_range, float p_dt);
void update_angle_acceleration_limit(float p_angle, float p_angle_change, float &r_control, float p_gain,
		float p_look_ahead, float p_limit_degrees, float p_max_rate, float p_dt);
void internal_angle(float p_error, float p_level, float p_factor, float p_rate, float &r_control);
void regulator(float p_target, float p_current, float &r_previous_value, float &r_previous_rate,
		float &r_control_change, float &r_gain, float p_strength, float &r_control, float p_dt);
void change_reg(float p_value, float &r_control);
void simple_reg(float p_target, float p_current, float &r_control);

// INFERRED: BF2's Math getSignedDiffAngleToDirXZ and YZ are the signed angle from one direction to another in that
// plane, positive towards +x and +y. Settle: BF2's Math helpers (outside the AI tree).
float signed_angle_xz(const Vec3 &p_from, const Vec3 &p_to);
float signed_angle_yz(const Vec3 &p_from, const Vec3 &p_to);

}
