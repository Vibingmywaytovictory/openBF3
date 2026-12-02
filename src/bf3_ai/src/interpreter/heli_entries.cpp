// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ HeliControl and the EntryHeli* .cpp @c47317b
#include "bf3/ai/interpreter/heli_entries.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/aim_actions.h"
#include "bf3/ai/actionplan/move_actions.h"
#include "bf3/ai/actionplan/vehicle_actions.h"
#include "bf3/ai/actionplan/weapon_conditions.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/ai/vehicle/aerial_height_map.h"

#include "bf3/core/math.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace bf3::ai {

namespace {

namespace vec = core::vec;

float clamp_input(float p_value, float p_minimum, float p_maximum) {
	return p_value < p_minimum ? p_minimum : (p_value > p_maximum ? p_maximum : p_value);
}

// STAND-IN: a helicopter without equipment, input, controls or a mobile part leaves its controls alone, where the
// pin reads them unguarded. Settle: none needed while every flying bot carries them.
struct Heli {
	const Information *info = nullptr;
	PlanInput *input = nullptr;
	const AiObjectControlInfo *controls = nullptr;
	bool valid() const {
		return info != nullptr && input != nullptr && controls != nullptr && info->mobile() != nullptr;
	}
};

Heli heli_of(PlanBot &r_bot) {
	Heli h;
	h.info = plan_information(r_bot, r_bot.current_equipment());
	h.input = r_bot.input();
	const IPIControlInfo *const control_info = h.info != nullptr ? h.info->control_info() : nullptr;
	h.controls = control_info != nullptr ? control_info->controls() : nullptr;
	return h;
}

// STAND-IN: a plan bot without the aerial height map reads ground at 0 m. Settle: none needed while every flying bot
// has the level's map.
float altitude_at(const PlanBot &p_bot, const Vec3 &p_position) {
	const AerialHeightMap *const map = p_bot.aerial_height_map();
	return map != nullptr ? map->altitude(p_position) : p_position.y;
}

float ground_at(const PlanBot &p_bot, const Vec3 &p_position) {
	const AerialHeightMap *const map = p_bot.aerial_height_map();
	return map != nullptr ? map->ground_height(p_position) : 0.0f;
}

Vec3 local_rotation(const Transform &p_t, const Vec3 &p_rotation) {
	return { vec::dot(p_rotation, p_t.right), vec::dot(p_rotation, p_t.up), vec::dot(p_rotation, p_t.forward) };
}

Vec3 acceleration_since(const Vec3 &p_speed, Vec3 &r_previous, double p_dt) {
	const float inverse = 1.0f / float(p_dt);
	const Vec3 a{ (p_speed.x - r_previous.x) * inverse, (p_speed.y - r_previous.y) * inverse,
		(p_speed.z - r_previous.z) * inverse };
	r_previous = p_speed;
	return a;
}

bool failed(bool &r_ok, bool &r_finished) {
	r_finished = true;
	r_ok = false;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/HeliControl.cpp @c47317b (avoidRight: twelve 22 m samples
// down each side; the shipped minimums start at 0, so a clear side never raises them).
bool avoid_right(PlanBot &r_bot, const Heli &p_heli, float &r_clearance) {
	const Transform &t = p_heli.info->transformation();
	const Vec3 face = p_heli.info->facing();
	const Vec3 first = vec::scale(face, 0.7f);
	const Vec3 right = vec::add(vec::scale(t.right, 0.1f), first);
	const Vec3 left = vec::sub(first, vec::scale(t.right, 0.1f));
	float minimum_right = 0.0f;
	float minimum_left = 0.0f;
	float sum_right = 0.0f;
	float sum_left = 0.0f;
	for (int i = 0; i < 12; ++i) {
		const float altitude = altitude_at(r_bot, vec::add(vec::scale(right, float(i) * 22.0f), t.trans));
		sum_right += altitude;
		minimum_right = std::min(minimum_right, altitude);
	}
	for (int i = 0; i < 12; ++i) {
		const float altitude = altitude_at(r_bot, vec::add(vec::scale(left, float(i) * 22.0f), t.trans));
		sum_left += altitude;
		minimum_left = std::min(minimum_left, altitude);
	}
	r_clearance = sum_right > sum_left ? minimum_right : minimum_left;
	return sum_right > sum_left;
}

// INFERRED: BF2's getRotationZXY yaw is the heading's angle about +y in degrees, atan2(x, z). Settle: BF2's Math
// getRotationZXY and calcLookAtMatrix (outside the AI tree).
float heading_degrees(const Vec3 &p_direction) {
	return std::atan2(p_direction.x, p_direction.z) * 180.0f / std::numbers::pi_v<float>;
}

}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/HeliControl.cpp @c47317b (quickyMoveForward: full throttle,
// pitch from -0.1 to -0.45 over a 10 m height difference).
void heli_quicky_move_forward(PlanBot &r_bot, float p_height_difference, const Vec3 &p_rotational_speed) {
	const Heli h = heli_of(r_bot);
	if (!h.valid()) {
		return;
	}
	h.input->set_input(h.controls->drive_throttle_control(), 1.0f);
	const float factor = clamp_input(p_height_difference / 10.0f, -1.0f, 1.0f);
	heli_keep_pitch_at(
			r_bot, -0.1f + (-0.45f - -0.1f) * (1.0f - (factor + 1.0f) * 0.5f), 1.0f, 0.3f, p_rotational_speed, 0.0f);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/HeliControl.cpp @c47317b (gotoHeight's 5 m, 5 m/s, 2 m/s,
// 0.3 and 0.5 and 0.4 tuning, the 5 m airborne altitude).
bool heli_goto_height(PlanBot &r_bot, float p_height, const Vec3 &p_rotational_speed) {
	const Heli h = heli_of(r_bot);
	if (!h.valid()) {
		return false;
	}
	if (!r_bot.is_air_born() && h.info->altitude() > 5.0f) {
		r_bot.event_airborn();
	}
	const Transform &t = h.info->transformation();
	const float elevation = clamp_input((p_height - t.trans.y) / 5.0f, -1.0f, 1.0f) * 5.0f;
	const Vec3 &speed = h.info->mobile()->speed();
	float throttle = clamp_input(clamp_input((elevation - speed.y) / 2.0f, -1.0f, 1.0f) + 0.0f, 0.0f, 1.0f);
	if (elevation > 0.0f && speed.y < 0.0f && t.up.y > 0.0f) {
		throttle = 1.0f;
	}
	h.input->set_input(h.controls->drive_throttle_control(), throttle);
	float difference = (clamp_input(t.forward.y / 0.3f, -1.0f, 1.0f) * 0.5f - p_rotational_speed.x) / 0.4f;
	float value = std::min(difference * difference, 1.0f);
	h.input->set_input(h.controls->drive_pitch_control(), difference < 0.0f ? -value : value);
	difference = (-clamp_input(t.right.y / 0.3f, -1.0f, 1.0f) * 0.5f - p_rotational_speed.z) / 0.4f;
	value = std::min(difference * difference, 1.0f);
	h.input->set_input(h.controls->drive_roll_control(), difference > 0.0f ? -value : value);
	h.input->set_input(h.controls->drive_turn_control(), 0.0f);
	return true;
}

void heli_strafe_to(PlanBot &r_bot, const Vec3 &p_target, const Vec3 &p_rotational_speed) {
	const Heli h = heli_of(r_bot);
	if (!h.valid()) {
		return;
	}
	const Transform &t = h.info->transformation();
	const Vec3 delta = vec::sub(p_target, t.trans);
	const float side = vec::dot(delta, t.right);
	const float forward = vec::dot(delta, t.forward);
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/HeliControl.cpp @c47317b (strafeTo's 20 m, 0.25, 0.15).
	heli_keep_roll_at(r_bot, -clamp_input(side / 20.0f, -1.0f, 1.0f) * 0.25f, 0.15f, 0.2f, p_rotational_speed);
	heli_keep_pitch_at(
			r_bot, -clamp_input(forward / 20.0f, -1.0f, 1.0f) * 0.25f, 0.15f, 0.2f, p_rotational_speed, 0.0f);
}

namespace {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/HeliControl.cpp @c47317b (keepDotAt's 0.02 and 0.1).
void keep_dot_at(PlanBot &r_bot, int p_axis, float p_dot, float p_max_input, float p_max_speed,
		const Vec3 &p_rotational_speed, float p_feed_forward) {
	const Heli h = heli_of(r_bot);
	if (!h.valid()) {
		return;
	}
	const Transform &t = h.info->transformation();
	const float current = p_axis == 0 ? t.forward.y : t.right.y;
	const float speed = p_axis == 0 ? p_rotational_speed.x : p_rotational_speed.z;
	float wanted = clamp_input((p_dot - current) / 0.02f, -1.0f, 1.0f);
	if (p_axis == 0) {
		wanted = -wanted;
	}
	const float value =
			clamp_input(((wanted * p_max_speed - p_feed_forward) - speed) / 0.1f, -1.0f, 1.0f) * p_max_input;
	if (p_axis == 2) {
		h.input->set_input(h.controls->drive_roll_control(), -value);
	} else {
		h.input->set_input(h.controls->drive_pitch_control(), value);
	}
}

}

void heli_keep_roll_at(
		PlanBot &r_bot, float p_dot, float p_max_input, float p_max_speed, const Vec3 &p_rotational_speed) {
	keep_dot_at(r_bot, 2, p_dot, p_max_input, p_max_speed, p_rotational_speed, 0.0f);
}

void heli_keep_pitch_at(PlanBot &r_bot, float p_dot, float p_max_input, float p_max_speed,
		const Vec3 &p_rotational_speed, float p_feed_forward) {
	keep_dot_at(r_bot, 0, p_dot, p_max_input, p_max_speed, p_rotational_speed, p_feed_forward);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/HeliControl.cpp @c47317b (limitSpeedTo: pitch back by up to
// 0.5 to stop, 0.3 to slow, over 5 m/s past the limit).
void heli_limit_speed_to(
		PlanBot &r_bot, float p_speed, float p_limit, float p_max_rotation_speed, const Vec3 &p_rotational_speed) {
	if (p_limit > std::fabs(p_speed)) {
		return;
	}
	const float factor = std::min((std::fabs(p_speed) - p_limit) / 5.0f, 1.0f);
	const float sign = p_speed > 0.0f ? 1.0f : (p_speed < 0.0f ? -1.0f : 0.0f);
	heli_keep_pitch_at(r_bot, factor * factor * (p_limit == 0.0f ? 0.5f : 0.3f) * sign + 0.0f, 1.0f,
			p_max_rotation_speed, p_rotational_speed, 0.0f);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/HeliControl.cpp @c47317b (keepHeight: the highest ground
// along the next five seconds of flight).
float heli_keep_height(PlanBot &r_bot, float p_clearance, float p_minimum_height, const Vec3 &p_rotational_speed) {
	const Heli h = heli_of(r_bot);
	if (!h.valid()) {
		return 0.0f;
	}
	const Vec3 &speed = h.info->mobile()->speed();
	const Transform &t = h.info->transformation();
	float highest = -999999.0f;
	for (int i = 0; i < 5; ++i) {
		highest = std::max(highest, ground_at(r_bot, vec::add(vec::scale(speed, float(i)), t.trans)));
	}
	const float height = std::max(p_clearance + highest, p_minimum_height);
	heli_goto_height(r_bot, height, p_rotational_speed);
	return height - t.trans.y;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/HeliControl.cpp @c47317b (avoidCrash: 15 m samples along the
// flight; under 5 m of clearance it rolls away to the side with more room and brakes).
bool heli_avoid_crash(PlanBot &r_bot, const Vec3 &p_rotational_speed, float &r_ground) {
	const Heli h = heli_of(r_bot);
	r_ground = -99999.0f;
	if (!h.valid()) {
		return false;
	}
	const Transform &t = h.info->transformation();
	const Vec3 &speed = h.info->mobile()->speed();
	const bool tilted = std::fabs(t.right.y) > 0.2f || std::fabs(t.forward.y) > 0.6f;
	const Vec3 face = h.info->facing();
	const float forward_speed = std::max(vec::dot(face, speed), 4.0f);
	float lowest = 999999.0f;
	if (!tilted) {
		Vec3 direction = vec::scale(face, forward_speed);
		if (forward_speed > 0.00001f) {
			direction = vec::scale(direction, 1.0f / forward_speed);
		}
		int count = int((forward_speed * 0.08f * forward_speed) / 15.0f) + 2;
		if (count < 6) {
			count = 5;
		}
		for (int i = 0; i < count; ++i) {
			const Vec3 position = vec::add(vec::scale(direction, float(i) * 15.0f), t.trans);
			const float altitude = altitude_at(r_bot, position);
			r_ground = std::max(r_ground, position.y - altitude);
			lowest = std::min(lowest, altitude);
		}
		if (!(lowest < 5.0f && forward_speed > 4.0f)) {
			return false;
		}
	}
	if (!(lowest < -10.0f) || tilted) {
		heli_keep_roll_at(r_bot, 0.0f, 1.0f, 0.5f, p_rotational_speed);
	} else {
		h.input->set_input(PlayerInputMap::Yaw, 0.5f);
		float side_clearance = 0.0f;
		const bool right = avoid_right(r_bot, h, side_clearance);
		heli_keep_roll_at(r_bot, right ? -0.2f : 0.2f, 0.5f, 0.5f, p_rotational_speed);
		if (side_clearance > -10.0f) {
			heli_limit_speed_to(r_bot, vec::dot(speed, t.forward), 5.0f, 0.3f, p_rotational_speed);
			h.input->set_input(h.controls->drive_throttle_control(), 1.0f);
			return true;
		}
	}
	const float forward = vec::dot(speed, t.forward);
	const float factor = forward > 0.1f ? std::min(std::fabs(forward) / 10.0f, 1.0f) : 0.0f;
	heli_limit_speed_to(r_bot, forward, 3.0f, factor * 0.3f + 0.1f, p_rotational_speed);
	if (t.forward.y > 0.0f) {
		h.input->set_input(h.controls->drive_throttle_control(), 1.0f);
	}
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/HeliControl.cpp @c47317b (moveToPoint: hold the height, strafe
// in the last 20 m, turn first past 45 degrees, then pitch for up to 35 m/s scaled by distance and climb).
bool heli_move_to_point(PlanBot &r_bot, const Vec3 &p_point, float p_height, const Vec3 &p_acceleration) {
	const Heli h = heli_of(r_bot);
	if (!h.valid()) {
		return false;
	}
	const IPIMobile &mobile = *h.info->mobile();
	const Vec3 &speed = mobile.speed();
	const Transform &t = h.info->transformation();
	const Vec3 &position = h.info->position();
	Vec3 direction{ p_point.x - position.x, 0.0f, p_point.z - position.z };
	const float distance = vec::length(direction);
	direction = distance < 0.001f ? Vec3{ 0.0f, 0.0f, 1.0f } : vec::scale(direction, 1.0f / distance);
	const float altitude = altitude_at(r_bot, position);
	Vec3 facing = h.info->facing();
	facing.y = 0.0f;
	normalize(facing);
	const float forward_acceleration = vec::dot(facing, p_acceleration);
	const float forward_speed = vec::dot(facing, speed);
	const Vec3 rotation = local_rotation(t, mobile.rotational_speed());
	float ground = 0.0f;
	if (heli_avoid_crash(r_bot, rotation, ground)) {
		return true;
	}
	const float desired_height = std::max(p_height + ground, p_point.y);
	heli_goto_height(r_bot, desired_height, rotation);
	const float height_difference = desired_height - t.trans.y;
	const float altitude_factor =
			5.0f > height_difference ? 0.0f : std::min((height_difference - 5.0f) / (15.0f - 5.0f), 1.0f);
	if (20.0f > distance && altitude_factor < 0.1f) {
		const float desired_speed =
				5.0f > distance ? 3.0f : ((distance - 5.0f) / (20.0f - 5.0f)) * (5.0f - 3.0f) + 3.0f;
		if (std::fabs(forward_speed) > desired_speed) {
			heli_limit_speed_to(r_bot, forward_speed, desired_speed, 0.3f, rotation);
		} else {
			heli_strafe_to(r_bot, p_point, rotation);
		}
		return true;
	}
	const float turn = altitude > 5.0f ? heli_turn_towards_direction(r_bot, direction, rotation) : 0.0f;
	if (turn > 45.0f) {
		heli_limit_speed_to(r_bot, forward_speed, 5.0f, 0.3f, rotation);
		return true;
	}
	if (!(altitude > 5.0f)) {
		return true;
	}
	const float distance_factor = std::min(distance / 50.0f, 1.0f);
	const float desired_speed = distance_factor * ((1.0f - altitude_factor * 0.9f) * 35.0f);
	const float speed_factor = clamp_input((desired_speed - forward_speed) / 10.0f, -1.0f, 1.0f);
	const float acceleration_factor = clamp_input((speed_factor * 15.0f - forward_acceleration) / 6.0f, -0.1f, 1.0f);
	const float pitch_difference = clamp_input(acceleration_factor * -0.4f - t.forward.y, -1.0f, 1.0f);
	const float pitch_factor = clamp_input(pitch_difference / 0.2f, -1.0f, 1.0f);
	const float damping = clamp_input(4.0f * rotation.x, -1.2f, 1.2f);
	h.input->set_input(h.controls->drive_pitch_control(), clamp_input(pitch_factor * -1.0f - damping, -1.0f, 1.0f));
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/HeliControl.cpp @c47317b (aimAtDirection: hold 10 m over
// the ground, fly on 150 m when the aim is too steep, else turn and pitch onto it).
bool heli_aim_at_direction(
		PlanBot &r_bot, const Vec3 &p_direction, float p_clearance, const Vec3 &p_acceleration, float p_feed_forward) {
	const Heli h = heli_of(r_bot);
	if (!h.valid()) {
		return false;
	}
	const Transform &t = h.info->transformation();
	const Vec3 rotation = local_rotation(t, h.info->mobile()->rotational_speed());
	float ground = 0.0f;
	if (!heli_avoid_crash(r_bot, rotation, ground)) {
		heli_goto_height(r_bot, ground + 10.0f, rotation);
		if (!(p_direction.y > -0.6f) || !(0.35f > p_direction.y)) {
			Vec3 forward{ t.forward.x, 0.0f, t.forward.z };
			normalize(forward);
			heli_move_to_point(r_bot, vec::add(vec::scale(forward, 150.0f), t.trans), p_clearance, p_acceleration);
		} else if (heli_turn_towards_direction(r_bot, p_direction, rotation) < 10.0f && std::fabs(rotation.y) < 0.1f) {
			heli_keep_pitch_at(r_bot, p_direction.y, 1.0f, 0.2f, rotation, p_feed_forward);
		}
	} else if (t.forward.y > -0.15f && h.info->mobile()->speed_magnitude() > 2.0f) {
		h.input->set_input(h.controls->drive_throttle_control(), 1.0f);
	}
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/HeliControl.cpp @c47317b (turnTowardsDirection: the yaw
// error over 30 degrees sets a wanted rate of up to 1, the input closes the rate error over 0.1).
float heli_turn_towards_direction(PlanBot &r_bot, const Vec3 &p_direction, const Vec3 &p_rotational_speed) {
	const Heli h = heli_of(r_bot);
	if (!h.valid()) {
		return 0.0f;
	}
	float yaw = heading_degrees(h.info->transformation().forward);
	yaw += yaw < 0.0f ? 360.0f : 0.0f;
	float target = heading_degrees(p_direction);
	target += target < 0.0f ? 360.0f : 0.0f;
	float difference = target - yaw;
	if (difference < -180.0f) {
		difference += 360.0f;
	} else if (difference > 180.0f) {
		difference -= 360.0f;
	}
	const float wanted = -clamp_input(difference / 30.0f, -1.0f, 1.0f) * 1.0f;
	const float value = clamp_input((wanted - p_rotational_speed.y) / 0.1f, -1.0f, 1.0f);
	h.input->set_input(h.controls->drive_turn_control(), value * 1.0f);
	return std::fabs(difference);
}

bool heli_reset_controls(PlanBot &r_bot, bool p_move, bool p_look, bool p_trigger) {
	PlanInput *const input = r_bot.input();
	if (input == nullptr) {
		return false;
	}
	if (p_move) {
		for (const PlayerInputMap p :
				{ PlayerInputMap::Yaw, PlayerInputMap::Roll, PlayerInputMap::Pitch, PlayerInputMap::Throttle }) {
			input->set_input(p, 0.0f);
		}
	}
	if (p_look) {
		input->set_input(PlayerInputMap::MouseLookX, 0.0f);
		input->set_input(PlayerInputMap::MouseLookY, 0.0f);
	}
	if (p_trigger) {
		for (const PlayerInputMap p : { PlayerInputMap::Fire, PlayerInputMap::AltFire, PlayerInputMap::PositionSelect1,
					 PlayerInputMap::PositionSelect2, PlayerInputMap::PositionSelect3, PlayerInputMap::PositionSelect4,
					 PlayerInputMap::PositionSelect5, PlayerInputMap::PositionSelect6, PlayerInputMap::WeaponSelect1,
					 PlayerInputMap::WeaponSelect2, PlayerInputMap::WeaponSelect3, PlayerInputMap::Crouch,
					 PlayerInputMap::Lie, PlayerInputMap::Use, PlayerInputMap::Reload, PlayerInputMap::FlareFire }) {
			input->set_input(p, 0.0f);
		}
	}
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryHeliMoveTo.cpp @c47317b (the acceleration from the speed
// change over the frame time, then moveToPoint at the move's distance).
bool EntryHeliMoveTo::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPAMoveTo3d *const move = dynamic_cast<BAPAMoveTo3d *>(&r_statement);
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	if (move == nullptr || info == nullptr || info->mobile() == nullptr) {
		return failed(r_ok, r_finished);
	}
	if (move->is_finished(r_bot)) {
		r_finished = true;
		r_ok = true;
		return true;
	}
	r_finished = false;
	const Vec3 acceleration =
			acceleration_since(info->mobile()->speed(), move->previous_velocity(), r_bot.time_increase());
	r_ok = heli_move_to_point(r_bot, *move->first_point(), move->distance(), acceleration);
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryHeliMoveToDirection.cpp @c47317b (the target at
// -99999 m, so the height comes from the altitude alone).
bool EntryHeliMoveToDirection::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPAMoveTo3dDirection *const move = dynamic_cast<BAPAMoveTo3dDirection *>(&r_statement);
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	if (move == nullptr || info == nullptr || info->mobile() == nullptr) {
		return failed(r_ok, r_finished);
	}
	if (move->is_finished(r_bot)) {
		r_finished = true;
		r_ok = true;
		return true;
	}
	r_finished = false;
	Vec3 point = move->target();
	const Vec3 acceleration =
			acceleration_since(info->mobile()->speed(), move->previous_velocity(), r_bot.time_increase());
	point.y = -99999.0f;
	r_ok = heli_move_to_point(r_bot, point, move->altitude(), acceleration);
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryHeliMoveToObject.cpp @c47317b (a finished move still
// steers this frame, as shipped).
bool EntryHeliMoveToObject::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPAMoveTo3dObject *const move = dynamic_cast<BAPAMoveTo3dObject *>(&r_statement);
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	if (move == nullptr || info == nullptr || info->mobile() == nullptr) {
		return failed(r_ok, r_finished);
	}
	const bool finished = move->is_finished(r_bot);
	const Vec3 acceleration =
			acceleration_since(info->mobile()->speed(), move->previous_velocity(), r_bot.time_increase());
	r_ok = heli_move_to_point(r_bot, *move->first_point(), move->distance(), acceleration);
	r_finished = finished;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryHeliMoveAwayFromObject.cpp @c47317b (fly 100 m ahead at
// 25 m over the ground until the object is the move's distance behind in XZ).
bool EntryHeliMoveAwayFromObject::execute(
		BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPAMoveAwayFrom3dObject *const move = dynamic_cast<BAPAMoveAwayFrom3dObject *>(&r_statement);
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	if (move == nullptr || info == nullptr || info->mobile() == nullptr ||
			plan_information(r_bot, move->object()) == nullptr) {
		return failed(r_ok, r_finished);
	}
	const Transform &t = info->transformation();
	const Vec3 acceleration =
			acceleration_since(info->mobile()->speed(), move->previous_point(), r_bot.time_increase());
	const Vec3 point{ t.forward.x * 100.0f + t.trans.x, 0.0f * 100.0f + t.trans.y, t.forward.z * 100.0f + t.trans.z };
	r_ok = heli_move_to_point(r_bot, point, 25.0f, acceleration);
	const Vec3 target = *move->first_point();
	const float x = target.x - t.trans.x;
	const float z = target.z - t.trans.z;
	r_finished = x * x + 0.0f + z * z > move->distance() * move->distance();
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryHeliAimAt.cpp @c47317b (accuracy 0.5, an indirect
// weapon's 0.75 from a still shooter on a ground target, the pitch rate held to 0.1 per second).
bool EntryHeliAimAt::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	constexpr float kPi = 3.1415927f;
	constexpr float kHalfPi = 1.5707964f;
	BAPAAimAt3d &aim = static_cast<BAPAAimAt3d &>(r_statement);
	r_ok = true;
	r_finished = aim.condition().evaluate(r_bot);
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	const WeaponInfo *const weapon = plan_active_weapon(r_bot);
	// STAND-IN: equipment without an active weapon or a mobile part fails the aim, where the pin reads them unguarded.
	// Settle: none needed while every flying bot's equipment carries both.
	if (info == nullptr || weapon == nullptr || info->mobile() == nullptr) {
		aim.errors[0] = kPi;
		return failed(r_ok, r_finished);
	}
	const IPIMobile &mobile = *info->mobile();
	const Information *target = nullptr;
	if (aim.aim_at_type() == AimAtType::Object) {
		target = plan_information(r_bot, static_cast<const BAPAAimAtObject3d &>(aim).target());
		if (target == nullptr) {
			aim.errors[0] = kPi;
			return failed(r_ok, r_finished);
		}
	}
	// STAND-IN: a point aim counts as a ground target, where the pin reads the null target of a point aim (a shipped
	// defect). Settle: BF2's helicopter aim at a point, which the shipped build cannot run.
	const bool airborne = target != nullptr && target->is_of_type(InformationType::Air);
	AimShot shot;
	shot.origin = weapon->projectile_origin();
	shot.own_speed = mobile.speed();
	shot.accuracy = 0.5f;
	shot.drag = weapon->drag();
	shot.speed = weapon->exit_velocity();
	shot.gravity_modifier = weapon->gravity_modifier();
	shot.high_arc = airborne && weapon->indirect();
	if (!airborne && weapon->indirect()) {
		shot.own_speed = {};
		shot.accuracy = 0.75f;
	}
	Vec3 direction{ 0.0f, 0.0f, 1.0f };
	Vec3 firing{};
	if (aim.aim_vec(shot, direction)) {
		firing = direction;
		if (!airborne && weapon->indirect()) {
			direction.y = 0.0f;
		}
		normalize(direction);
	} else if (aim.vector_to_target(info->position(), direction)) {
		normalize(direction);
	} else {
		return failed(r_ok, r_finished);
	}
	const Vec3 acceleration = acceleration_since(mobile.speed(), aim.previous_velocity, r_bot.time_increase());
	// INFERRED: the projectile origin is a rigid frame, so the pin's inverse of it is its transpose. Settle: a BF2
	// weapon whose projectile origin carries scale.
	const Vec3 local = local_rotation(shot.origin, direction);
	const Transform &t = info->transformation();
	const Vec3 steering =
			vec::add(vec::add(vec::scale(t.right, local.x), vec::scale(t.up, local.y)), vec::scale(t.forward, local.z));
	if (aim.is_aim_vec_valid()) {
		const Transform &w = weapon->absolute_transformation();
		const float pitch = std::acos(clamp_input(vec::dot(firing, w.up), -1.0f, 1.0f)) - kHalfPi;
		float yaw = std::acos(clamp_input(vec::dot(firing, w.right), -1.0f, 1.0f)) - kHalfPi;
		if (vec::dot(firing, w.forward) < 0.0f) {
			yaw = (yaw < 0.0f ? -kPi : kPi) - yaw;
		}
		aim.errors[1] = pitch;
		aim.errors[0] = yaw;
	} else {
		aim.errors[1] = kPi;
		aim.errors[0] = kPi;
	}
	aim.facing = info->facing();
	aim.right = t.right;
	aim.up = t.up;
	aim.errors[3] = info->position().y;
	const float dt = float(r_bot.time_increase());
	const float pitch_rate =
			clamp_input(std::asin(clamp_input(direction.y - aim.previous_steer.y, -1.0f, 1.0f)) / dt, -0.1f, 0.1f);
	aim.previous_steer = direction;
	r_ok = heli_aim_at_direction(r_bot, steering, aim.first_limit(), acceleration, pitch_rate);
	return true;
}

bool EntryHeliResetControls::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	const BAPAResetControls &reset = static_cast<const BAPAResetControls &>(r_statement);
	if (reset.has_single_input()) {
		PlanInput *const input = r_bot.input();
		if (input == nullptr) {
			return failed(r_ok, r_finished);
		}
		input->set_input(reset.input(), 0.0f);
	} else {
		heli_reset_controls(r_bot, reset.move(), reset.look(), reset.trigger());
	}
	r_ok = true;
	r_finished = true;
	return true;
}

}
