// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ PlaneControl and the EntryPlane* .cpp @c47317b
#include "bf3/ai/interpreter/plane_entries.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/aim_actions.h"
#include "bf3/ai/actionplan/move_actions.h"
#include "bf3/ai/actionplan/vehicle_actions.h"
#include "bf3/ai/actionplan/weapon_conditions.h"
#include "bf3/ai/interpreter/control_functions.h"
#include "bf3/ai/interpreter/infantry_control.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/ai/vehicle/aerial_height_map.h"

#include "bf3/core/math.h"

#include <cmath>

namespace bf3::ai {

namespace {

namespace vec = core::vec;

constexpr float kPi = 3.1415927f;
constexpr float kHalfPi = 1.5707964f;
constexpr float kTwoPi = 6.2831855f;

float clamp_plane(float p_value, float p_minimum, float p_maximum) {
	return p_value < p_minimum ? p_minimum : (p_value > p_maximum ? p_maximum : p_value);
}

float plane_sign(float p_value) {
	return p_value > 0.0f ? 1.0f : (p_value < 0.0f ? -1.0f : 0.0f);
}

float plane_impulse(float p_value) {
	if (p_value < 0.0f && p_value > -0.15f) {
		return -0.15f;
	}
	if (p_value > 0.0f && p_value < 0.15f) {
		return 0.15f;
	}
	return p_value;
}

float plane_log_response(float p_value) {
	return p_value < 0.0f ? -std::log10(1.0f - p_value * 9.0f) : std::log10(1.0f + p_value * 9.0f);
}

Vec3 rotate_into(const Transform &p_t, const Vec3 &p_value) {
	return { vec::dot(p_value, p_t.right), vec::dot(p_value, p_t.up), vec::dot(p_value, p_t.forward) };
}

Vec3 rotate_out(const Transform &p_t, const Vec3 &p_local) {
	return vec::add(vec::add(vec::scale(p_t.right, p_local.x), vec::scale(p_t.up, p_local.y)),
			vec::scale(p_t.forward, p_local.z));
}

// STAND-IN: a plane bot without the level's aerial height map reads ground at 0 m. Settle: none needed while every
// flying bot has the level's map.
float ground_under(const PlanBot &p_bot, const Vec3 &p_position) {
	const AerialHeightMap *const map = p_bot.aerial_height_map();
	return map != nullptr ? map->ground_height(p_position) : 0.0f;
}

// STAND-IN: equipment without a mobile part, control info or the bot's input leaves the plane alone, where the pin
// reads them unguarded. Settle: none needed while every flying bot's equipment carries them.
struct Plane {
	const Information *info = nullptr;
	const IPIMobile *mobile = nullptr;
	const AiObjectControlInfo *controls = nullptr;
	PlanInput *input = nullptr;
	bool valid() const { return info != nullptr && mobile != nullptr && controls != nullptr && input != nullptr; }
};

Plane plane_of(PlanBot &r_bot) {
	Plane p;
	p.info = plan_information(r_bot, r_bot.current_equipment());
	p.input = r_bot.input();
	if (p.info != nullptr) {
		p.mobile = p.info->mobile();
		const IPIControlInfo *const control_info = p.info->control_info();
		p.controls = control_info != nullptr ? control_info->controls() : nullptr;
	}
	return p;
}

bool failed(bool &r_ok, bool &r_finished) {
	r_finished = true;
	r_ok = false;
	return true;
}

void aim_errors(BAPAAimAt3d &r_aim, const WeaponInfo &p_weapon, const Vec3 &p_firing) {
	if (!r_aim.is_aim_vec_valid()) {
		r_aim.errors[1] = kPi;
		r_aim.errors[0] = kPi;
		return;
	}
	const Transform &w = p_weapon.absolute_transformation();
	const float pitch = std::acos(clamp_plane(vec::dot(p_firing, w.up), -1.0f, 1.0f)) - kHalfPi;
	float yaw = std::acos(clamp_plane(vec::dot(p_firing, w.right), -1.0f, 1.0f)) - kHalfPi;
	if (vec::dot(p_firing, w.forward) < 0.0f) {
		yaw = (yaw < 0.0f ? -kPi : kPi) - yaw;
	}
	r_aim.errors[1] = pitch;
	r_aim.errors[0] = yaw;
}

}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/PlaneControl.cpp @c47317b (towardsPoint: a take-off point
// 500 m ahead and 200 m up; in the combat area a dive past -0.7, or past 60 degrees within 500 m, mirrors the heading).
bool plane_towards_point(
		PlanBot &r_bot, const Information &p_equipment, Vec3 p_target, float p_clearance, PlanInput &r_input) {
	const IPIMobile *const mobile = p_equipment.mobile();
	const IPIControlInfo *const control_info = p_equipment.control_info();
	const AiObjectControlInfo *const controls = control_info != nullptr ? control_info->controls() : nullptr;
	if (mobile == nullptr || controls == nullptr) {
		return false;
	}
	const Vec3 position = p_equipment.position();
	const Vec3 velocity = mobile->speed();
	const Transform &t = p_equipment.transformation();
	const float dx = t.trans.x - p_target.x;
	const float dz = t.trans.z - p_target.z;
	const float horizontal_sq = dx * dx + dz * dz;
	if (horizontal_sq < 10000.0f) {
		const float ground = ground_under(r_bot, p_target) + p_clearance;
		const float floor = ground > t.trans.y ? ground : t.trans.y;
		const float raised = (p_target.y - floor) * horizontal_sq * 0.0001f + floor;
		if (raised > p_target.y) {
			p_target.y = raised;
		}
	}
	Vec3 prediction = velocity;
	const float speed = mobile->speed_magnitude();
	if (speed > 0.00001f) {
		prediction = vec::scale(prediction, 1.0f / speed);
	}
	prediction = vec::scale(prediction, 100.0f);
	const bool taking_off = !r_bot.is_air_born();
	if (taking_off && p_equipment.altitude() > 50.0f && speed / mobile->max_speed() > 0.5f) {
		r_bot.event_airborn();
	}
	float altitude = p_equipment.altitude(prediction);
	if (prediction.y < -50.0f) {
		Vec3 horizontal{ velocity.x, 0.0f, velocity.z };
		normalize(horizontal);
		const float level = p_equipment.altitude(vec::scale(horizontal, 100.0f));
		if (!(level > altitude)) {
			altitude = level;
		}
	}
	if (taking_off) {
		p_target = r_bot.take_off_position();
		if (std::fabs(p_target.x) <= kNormaliseEpsilon && std::fabs(p_target.y) <= kNormaliseEpsilon &&
				std::fabs(p_target.z) <= kNormaliseEpsilon) {
			Vec3 forward = p_equipment.facing();
			forward.y = 0.0f;
			normalize(forward);
			p_target = { forward.x * 500.0f + position.x, forward.y * 500.0f + position.y + 200.0f,
				forward.z * 500.0f + position.z };
			r_bot.set_take_off_position(p_target);
		}
	}
	Vec3 direction = vec::sub(p_target, position);
	const float distance = std::sqrt(vec::dot(direction, direction));
	if (distance > 0.0001f) {
		direction = vec::scale(direction, 1.0f / distance);
	} else {
		direction = t.forward;
	}
	const float height_error = p_clearance - altitude;
	const PlanWorld *const world = r_bot.world();
	if (!taking_off && world != nullptr && world->inside_combat_area(r_bot.player_id())) {
		bool reverse = direction.y < -0.7f;
		if (!reverse && horizontal_sq < 250000.0f) {
			reverse = direction.x * t.forward.x + t.forward.y * direction.y + direction.z * t.forward.z < 0.5f;
		}
		if (reverse) {
			direction.x = -direction.x;
			direction.z = -direction.z;
		}
	}
	return plane_towards_direction(
			direction, r_input, t, height_error, p_clearance, false, *mobile, *controls, 1.0f, speed, false);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/PlaneControl.cpp @c47317b (aimAtDirection: the lowest
// clearance over five quarter-second steps along the velocity, doubled; a take-off climbs at 0.3333).
bool plane_aim_at_direction(PlanBot &r_bot, const Information &p_equipment, const Vec3 &p_wanted, float p_throttle,
		float p_clearance, PlanInput &r_input) {
	const IPIMobile *const mobile = p_equipment.mobile();
	const IPIControlInfo *const control_info = p_equipment.control_info();
	const AiObjectControlInfo *const controls = control_info != nullptr ? control_info->controls() : nullptr;
	if (mobile == nullptr || controls == nullptr) {
		return false;
	}
	const Transform &t = p_equipment.transformation();
	const Vec3 &velocity = mobile->speed();
	const float speed = std::sqrt(vec::dot(velocity, velocity));
	float lowest = 999999.0f;
	for (int i = 0; i < 5; ++i) {
		const float step = float(i);
		const Vec3 sample{ step * velocity.x * 0.25f + t.trans.x, velocity.y * step * 0.25f + t.trans.y,
			velocity.z * step * 0.25f + t.trans.z };
		const float above_ground = sample.y - ground_under(r_bot, sample);
		if (lowest > above_ground) {
			lowest = above_ground;
		}
	}
	const float height_error = (p_clearance - lowest) + (p_clearance - lowest);
	const bool taking_off = !r_bot.is_air_born();
	Vec3 direction = p_wanted;
	if (taking_off) {
		direction.y = 0.3333f;
		if (p_equipment.altitude() > 50.0f && speed / mobile->max_speed() > 0.5f) {
			r_bot.event_airborn();
		}
	}
	return plane_towards_direction(
			direction, r_input, t, height_error, p_clearance, taking_off, *mobile, *controls, p_throttle, speed, true);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/PlaneControl.cpp @c47317b (towardsDirection: the climb limit
// from the speed over 43 m/s, the bank three times the yaw angle, the log response and the 0.15 impulse floor).
bool plane_towards_direction(const Vec3 &p_wanted, PlanInput &r_input, const Transform &p_transformation,
		float p_height_error, float p_clearance, bool p_taking_off, const IPIMobile &p_mobile,
		const AiObjectControlInfo &p_controls, float p_throttle, float p_speed, bool p_aiming) {
	constexpr bool kUseAngle = true;
	const Vec3 up = p_transformation.up;
	const Vec3 right = p_transformation.right;
	const Vec3 forward = p_transformation.forward;
	Vec3 direction = p_wanted;
	normalize(direction);
	const Vec3 world_up{ 0.0f, 1.0f, 0.0f };
	Vec3 level_right = vec::cross(world_up, forward);
	normalize(level_right);
	const Vec3 level_up = vec::cross(forward, level_right);
	const bool behind = vec::dot(forward, direction) < 0.0f;
	const Vec3 rotation = rotate_into(p_transformation, p_mobile.rotational_speed());
	const float upright = vec::dot(up, level_up);
	float bank = vec::dot(right, level_up);
	const float ratio = p_height_error / (p_clearance - 10.0f);
	const float altitude_factor = clamp_plane(plane_sign(ratio) * ratio * ratio, 0.0f, 1.0f);
	const float blend = 1.0f - altitude_factor;
	float pitch = altitude_factor + altitude_factor;
	const float speed_fraction = clamp_plane(p_speed / 43.0f, 0.0f, 1.0f);
	const float exponential = std::exp(clamp_plane((1.0f - speed_fraction) * 2.302585125f, -10.0f, 10.0f));
	const float climb = ((exponential - 1.0f) / 9.0f) * -0.833f + 0.333f;
	const float climb_limit = clamp_plane(climb, -1.0f, p_controls.max_climb_angle());
	float pitch_limit = 1.0f;
	if (level_up.y > 0.0f) {
		if (forward.y > 0.0f) {
			pitch_limit = climb_limit < 0.0f ? (1.0f - level_up.y) * climb_limit : climb_limit * level_up.y;
		} else {
			pitch_limit = climb_limit / level_up.y;
		}
	}
	float throttle = p_throttle;
	if (!(throttle > pitch)) {
		throttle = pitch;
	}
	const float wanted_pitch = vec::dot(level_up, direction);
	if (!(wanted_pitch > pitch_limit)) {
		pitch_limit = wanted_pitch;
	}
	pitch += pitch_limit * blend;
	float yaw = 0.0f;
	if (!p_taking_off) {
		const float wanted_yaw = vec::dot(level_right, direction);
		yaw = behind ? plane_sign(wanted_yaw) : wanted_yaw;
	}
	if (p_aiming && pitch < 0.0f && vec::dot(forward, direction) > 0.9f && yaw < 0.1f) {
		pitch = -clamp_plane(std::log10(1.0f - pitch * 18.0f), 0.3f, 1.0f);
	}
	if (climb_limit < forward.y) {
		const float limited = -std::log10(1.0f + (forward.y - climb_limit) * 9.0f);
		if (limited < pitch) {
			pitch = limited;
		}
	}
	pitch = clamp_plane(pitch + clamp_plane(rotation.x, -1.0f, 1.0f), -1.0f, 1.0f);
	yaw = clamp_plane(yaw - clamp_plane(rotation.y, -1.0f, 1.0f) * 0.1f, -1.0f, 1.0f);
	const float max_roll = p_controls.max_roll_angle();
	const float pitch_input = -(vec::dot(up, level_right) * yaw + upright * pitch) * 4.0f;
	const float pitch_bank = vec::dot(right, level_up) * pitch;
	const float yaw_input = pitch_bank + pitch_bank + vec::dot(right, level_right) * yaw;
	if (upright < 0.0f) {
		bank = plane_sign(bank) * 2.0f - bank;
	}
	const float angle = std::asin(clamp_plane(yaw, -1.0f, 1.0f));
	const float wanted_bank = kUseAngle ? angle * 3.0f : yaw + yaw;
	const float roll_input =
			clamp_plane(rotation.z, -1.0f, 1.0f) * 0.5f + (bank + clamp_plane(wanted_bank, -max_roll, max_roll));
	const float roll =
			plane_impulse(clamp_plane(plane_log_response(clamp_plane(roll_input, -1.0f, 1.0f)), -1.0f, 1.0f));
	const float turn = plane_impulse(clamp_plane(plane_log_response(clamp_plane(yaw_input, -1.0f, 1.0f)), -1.0f, 1.0f));
	const float pitch_output = clamp_plane(clamp_plane(pitch_input, -1.0f, 1.0f), -1.0f, 1.0f);
	r_input.set_input(p_controls.drive_throttle_control(), clamp_plane(throttle, 0.0f, 1.0f));
	r_input.set_input(p_controls.drive_pitch_control(), pitch_output);
	r_input.set_input(p_controls.drive_roll_control(), roll);
	r_input.set_input(p_controls.drive_turn_control(), turn);
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/PlaneControl.cpp @c47317b (roll: both pitch samples read the
// current up, as shipped; a take-off climbs at full throttle with no turn; a full turn past pi wraps).
bool plane_roll(float p_wanted_roll, PlanInput &r_input, const Transform &p_transformation, bool p_taking_off,
		const Vec3 &p_reference_forward, const Vec3 &p_reference_right, const Vec3 &p_reference_up,
		const Vec3 &p_previous_right, const Vec3 &p_previous_up, const AiObjectControlInfo &p_controls,
		float p_throttle, bool p_left, bool &r_wrapped, float p_dt) {
	float turn_input = r_input.mapped_input(p_controls.drive_turn_control());
	float pitch_input = r_input.mapped_input(p_controls.drive_pitch_control());
	float roll_input = r_input.mapped_input(p_controls.drive_roll_control());
	const Vec3 up = p_transformation.up;
	const Vec3 right = p_transformation.right;
	const float first_pitch = std::acos(clamp_plane(vec::dot(up, p_reference_forward), -1.0f, 1.0f)) - kHalfPi;
	const float second_pitch = std::acos(clamp_plane(vec::dot(up, p_reference_forward), -1.0f, 1.0f)) - kHalfPi;
	const Vec3 local_up = rotate_into(p_transformation, { 0.0f, 1.0f, 0.0f });
	const float elevation = std::asin(clamp_plane(local_up.z, -1.0f, 1.0f));
	float throttle = p_throttle;
	float pitch_demand = 0.0f;
	float pitch_change = 0.0f;
	float yaw_demand = 0.0f;
	float yaw_change = 0.0f;
	float roll_demand = 0.0f;
	float roll_change = 0.0f;
	if (p_taking_off) {
		throttle = 1.0f;
		float climb = (p_controls.max_climb_angle() - elevation) / (1.00001f - std::fabs(right.y));
		if (climb > kHalfPi) {
			climb = kHalfPi;
		}
		pitch_demand = -climb;
		float angle = std::acos(clamp_plane(right.y, -1.0f, 1.0f)) - kHalfPi;
		if (up.y < 0.0f) {
			angle = plane_sign(angle) * kPi - angle;
		}
		roll_change = angle;
		roll_demand = -angle;
	} else {
		pitch_demand = first_pitch * up.y;
		pitch_change = pitch_demand - p_previous_up.y * second_pitch;
		yaw_demand = (1.0f - up.y) * first_pitch;
		yaw_change = yaw_demand - (1.0f - p_previous_up.y) * second_pitch;
		float angle = std::acos(clamp_plane(vec::dot(right, p_reference_up), -1.0f, 1.0f)) - kHalfPi;
		if (vec::dot(p_reference_right, right) < 0.0f) {
			angle = kTwoPi - angle;
		}
		float previous = std::acos(clamp_plane(vec::dot(p_previous_right, p_reference_up), -1.0f, 1.0f)) - kHalfPi;
		if (vec::dot(p_reference_right, p_previous_right) < 0.0f) {
			previous = kTwoPi - previous;
		}
		roll_change = angle - previous;
		roll_demand = angle - p_wanted_roll;
		if (p_left ? roll_change < -kPi : roll_change > kPi) {
			roll_change = p_left ? kTwoPi + roll_change : kTwoPi - roll_change;
			r_wrapped = true;
		} else {
			r_wrapped = false;
		}
	}
	update_angle(pitch_demand, pitch_change, pitch_input, p_controls.pitch_sensitivity(), p_controls.pitch_look_ahead(),
			p_controls.pitch_scale(), p_dt);
	update_angle(roll_demand, roll_change, roll_input, p_controls.roll_sensitivity(), p_controls.roll_look_ahead(),
			p_controls.roll_scale(), p_dt);
	if (p_taking_off) {
		turn_input = 0.0f;
	} else {
		update_angle(yaw_demand, yaw_change, turn_input, p_controls.yaw_sensitivity(), p_controls.yaw_look_ahead(),
				p_controls.yaw_scale(), p_dt);
	}
	r_input.set_input(p_controls.drive_throttle_control(), throttle);
	r_input.set_input(p_controls.drive_pitch_control(), pitch_input);
	r_input.set_input(p_controls.drive_roll_control(), roll_input);
	r_input.set_input(p_controls.drive_turn_control(), turn_input);
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/PlaneControl.cpp @c47317b (resetControls: the drive inputs
// only on the ground under 0.1 m/s; the look pair; the trigger, weapon and position inputs).
bool plane_reset_controls(
		PlanBot &r_bot, const Information &p_equipment, PlanInput &r_input, bool p_move, bool p_look, bool p_trigger) {
	const IPIMobile *const mobile = p_equipment.mobile();
	if (p_move && !r_bot.is_air_born() && mobile != nullptr && mobile->speed_magnitude() < 0.1f) {
		for (const PlayerInputMap p :
				{ PlayerInputMap::Yaw, PlayerInputMap::Roll, PlayerInputMap::Pitch, PlayerInputMap::Throttle }) {
			r_input.set_input(p, 0.0f);
		}
	}
	if (p_look) {
		r_input.set_input(PlayerInputMap::MouseLookX, 0.0f);
		r_input.set_input(PlayerInputMap::MouseLookY, 0.0f);
	}
	if (p_trigger) {
		r_input.set_input(PlayerInputMap::Fire, 0.0f);
		r_input.set_input(PlayerInputMap::AltFire, 0.0f);
		for (int i = int(PlayerInputMap::WeaponSelect1); i <= int(PlayerInputMap::PositionSelect8); ++i) {
			r_input.set_input(PlayerInputMap(i), 0.0f);
		}
		for (const PlayerInputMap p : { PlayerInputMap::Crouch, PlayerInputMap::Lie, PlayerInputMap::Use,
					 PlayerInputMap::Reload, PlayerInputMap::FlareFire }) {
			r_input.set_input(p, 0.0f);
		}
	}
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryPlaneMoveTo.cpp @c47317b (a finished move still steers
// this frame, as shipped).
bool EntryPlaneMoveTo::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPAMoveTo3d *const move = dynamic_cast<BAPAMoveTo3d *>(&r_statement);
	const Plane p = plane_of(r_bot);
	if (move == nullptr || !p.valid()) {
		return failed(r_ok, r_finished);
	}
	if (move->is_finished(r_bot)) {
		r_finished = true;
		r_ok = true;
	} else {
		r_finished = false;
	}
	r_ok = plane_towards_point(r_bot, *p.info, *move->first_point(), move->distance(), *p.input);
	const Transform &t = p.info->transformation();
	move->forward() = t.forward;
	move->up() = t.up;
	move->right() = t.right;
	move->previous_height() = t.trans.y;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryPlaneMoveToDirection.cpp @c47317b (an 80 m turn circle
// joined within 10.5 degrees, a 25 degree climb, full throttle; a finished move still steers this frame).
bool EntryPlaneMoveToDirection::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPAMoveTo3dDirection *const move = dynamic_cast<BAPAMoveTo3dDirection *>(&r_statement);
	PlanInput *const input = r_bot.input();
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	if (move == nullptr || input == nullptr || info == nullptr || info->mobile() == nullptr) {
		return failed(r_ok, r_finished);
	}
	float yaw_input = input->mapped_input(PlayerInputMap::Yaw);
	float pitch_input = input->mapped_input(PlayerInputMap::Pitch);
	float roll_input = input->mapped_input(PlayerInputMap::Roll);
	if (move->is_finished(r_bot)) {
		r_finished = true;
		r_ok = true;
	} else {
		r_finished = false;
	}
	const Transform &t = info->transformation();
	const Vec3 right = t.right;
	const Vec3 up = t.up;
	const Vec3 forward = t.forward;
	const Vec3 position = info->position();
	Vec3 point = move->target();
	const float altitude = info->altitude(vec::scale(info->mobile()->speed(), 10.0f));
	move->current_altitude = altitude;
	const float height_error = move->altitude() - altitude;
	const float desired_height = height_error + position.y;
	point.y = desired_height > point.y ? desired_height : point.y;
	const Vec2 position2{ position.x, position.z };
	const Vec2 point2{ point.x, point.z };
	Vec2 normal = heading_normal({ forward.x, forward.z });
	normalize(normal);
	Vec2 target_normal = heading_normal({ move->direction().x, move->direction().z });
	normalize(target_normal);
	constexpr float kRadius = 80.0f;
	const Vec2 target_centre{ kRadius * target_normal.x + point2.x, target_normal.y * kRadius + point2.y };
	const Vec2 centre_difference{ target_centre.x - (normal.x * kRadius + position2.x),
		target_centre.y - (normal.y * kRadius + position2.y) };
	const float centre_distance =
			std::sqrt(centre_difference.x * centre_difference.x + centre_difference.y * centre_difference.y);
	const auto clamp_unit = [](float p_value) { return -1.0f > p_value ? -1.0f : (p_value > 1.0f ? 1.0f : p_value); };
	const auto clamp_cos = [](float p_value) {
		const float upper = p_value > 1.0f ? 1.0f : p_value;
		return upper > -1.0f ? upper : -1.0f;
	};
	// WHY: the pin's height slope divides by the length of the world position, not the distance to the target.
	const auto perpendicular = [&]() {
		return Vec3{ normal.x, (point.y - position.y) / std::sqrt(vec::dot(position, position)), normal.y };
	};
	Vec3 direction{};
	float yaw_target = 0.0f;
	if (kRadius * 0.075f > centre_distance) {
		direction = perpendicular();
		move->state() = 2;
		yaw_target = kHalfPi;
	} else {
		float theta = std::acos(clamp_unit(std::fabs(centre_difference.y) / centre_distance));
		if (centre_difference.x < 0.0f) {
			theta = kTwoPi - theta;
		}
		float normal_theta = std::acos(clamp_unit(normal.y));
		if (normal.x < 0.0f) {
			normal_theta = kTwoPi - normal_theta;
		}
		float difference = std::fabs(theta - normal_theta);
		if (difference > kPi) {
			difference = kTwoPi - difference;
		}
		if (move->state() == 1 || 0.18325958f > difference) {
			const Vec3 turn_point{ target_centre.x - std::sin(theta) * kRadius, point.y,
				target_centre.y - kRadius * std::cos(theta) };
			direction = vec::sub(turn_point, position);
			Vec2 direction2{ direction.x, direction.z };
			normalize(direction2);
			yaw_target = std::acos(clamp_cos(normal.x * direction2.x + direction2.y * normal.y)) - kHalfPi;
			normalize(direction);
			move->state() = 1;
		} else {
			direction = perpendicular();
			yaw_target = kHalfPi;
		}
	}
	normalize(direction);
	float roll_target = -(std::acos(clamp_cos(right.y)) - kHalfPi);
	const float yaw_change = std::acos(clamp_cos(vec::dot(right, move->forward()))) - kHalfPi;
	const float roll_change = roll_target + (std::acos(clamp_cos(right.y)) - kHalfPi);
	const float pitch_change = std::acos(clamp_cos(vec::dot(up, move->forward()))) - kHalfPi;
	const Vec3 local_up = rotate_into(t, { 0.0f, 1.0f, 0.0f });
	const float current_pitch = std::asin(clamp_unit(local_up.z));
	float pitch_target = 0.0f;
	if (height_error > move->altitude() * 0.1f) {
		pitch_target = -(0.43633232f - current_pitch);
		yaw_target = 0.0f;
		pitch_target /= 1.0001f - std::sin(roll_target);
	} else if (!(0.08726646f > std::fabs(yaw_target))) {
		if (!(0.21816616f > std::fabs(yaw_target))) {
			const float angle = std::atan(vec::dot(direction, right));
			yaw_target = 0.0f;
			pitch_target = -kHalfPi;
			roll_target = (angle / std::fabs(vec::dot(up, direction))) * 0.9f + 0.1f * roll_target;
		} else {
			const float angle = std::acos(clamp_cos(vec::dot(direction, up))) - kHalfPi;
			pitch_target = -(0.43633232f - current_pitch) / (1.0001f - std::sin(roll_target));
			pitch_target = pitch_target > angle ? pitch_target : angle;
			const float right_angle = std::acos(clamp_cos(vec::dot(direction, right))) - kHalfPi;
			roll_target = right_angle * -0.1f + roll_target * 0.9f;
		}
	} else {
		const float target_pitch = std::atan(direction.y / std::fabs(direction.z));
		const float facing_pitch = std::atan(forward.y / std::fabs(forward.z));
		const float pitch_difference = target_pitch - facing_pitch;
		const float pitch_limit =
				(1.0f - std::cos(std::fabs(roll_target))) * 1.2f * kHalfPi + (0.43633232f - current_pitch);
		pitch_target = -(pitch_limit > pitch_difference ? pitch_difference : pitch_limit);
		roll_target = plane_sign(roll_target) * roll_target * roll_target;
		yaw_target = plane_sign(yaw_target) * yaw_target * yaw_target;
	}
	const float dt = float(r_bot.time_increase());
	update_angle(yaw_target, yaw_change, yaw_input, 1.0f, 1.0f, 1.5f, dt);
	update_angle(pitch_target, pitch_change, pitch_input, -1.0f, 1.0f, 1.5f, dt);
	update_angle(roll_target, roll_change, roll_input, -0.5f, 1.0f, 1.5f, dt);
	if (input->is_mapped(PlayerInputMap::Yaw)) {
		input->set_input(PlayerInputMap::Yaw, yaw_input);
	}
	input->set_input(PlayerInputMap::Pitch, pitch_input);
	input->set_input(PlayerInputMap::Roll, roll_input);
	input->set_input(PlayerInputMap::Throttle, 1.0f);
	r_ok = true;
	move->forward() = forward;
	move->up() = up;
	move->right() = right;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryPlaneMoveToObject.cpp @c47317b (an air target's speed
// matched inside the lead range, approached within twice it; the axes are stored swapped, as shipped).
bool EntryPlaneMoveToObject::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPAMoveTo3dObject *const move = dynamic_cast<BAPAMoveTo3dObject *>(&r_statement);
	const Plane p = plane_of(r_bot);
	const Information *const target = move != nullptr ? plan_information(r_bot, move->object()) : nullptr;
	if (move == nullptr || !p.valid() || target == nullptr) {
		return failed(r_ok, r_finished);
	}
	if (move->is_finished(r_bot)) {
		r_finished = true;
		r_ok = true;
	} else {
		r_finished = false;
	}
	const Transform &t = p.info->transformation();
	const float speed = p.mobile->speed_magnitude();
	// WHY: the pin's towardsPoint ignores the throttle this entry works out, so only the previous speed keeps it.
	float throttle = 1.0f;
	if (target->is_of_type(InformationType::Air)) {
		throttle = p.input->mapped_input(PlayerInputMap::Throttle);
		const Vec3 offset = vec::sub(target->position(), p.info->position());
		const float distance_sq = vec::dot(offset, offset);
		const IPIMobile *const target_mobile = target->mobile();
		const float range = move->lead();
		const float target_speed =
				target_mobile != nullptr ? target_mobile->speed_magnitude() : move->max_arrive_speed();
		const float dt = float(r_bot.time_increase());
		if (range * range >= distance_sq) {
			update_linear(target_speed, speed, move->previous_speed, throttle, -1.0f, 1.0f, 1.0f, dt);
		} else if ((range + range) * (range + range) >= distance_sq) {
			// WHY: the pin's transition divides the squared distance by the range, as shipped.
			update_linear(
					(distance_sq * target_speed) / range, speed, move->previous_speed, throttle, -1.0f, 1.0f, 1.0f, dt);
		} else {
			throttle = 1.0f;
		}
		move->previous_speed = speed;
	}
	r_ok = plane_towards_point(r_bot, *p.info, *move->first_point(), move->distance(), *p.input);
	move->right() = t.forward;
	move->up() = t.up;
	move->forward() = t.right;
	move->previous_height = t.trans.y;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryPlaneAimAt.cpp @c47317b (accuracy 0.5 at air, 0.75 and
// half throttle at ground, an indirect weapon level outside 60 to 300 m, 20 m over an unsolved target).
bool EntryPlaneAimAt::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPAAimAt3d &aim = static_cast<BAPAAimAt3d &>(r_statement);
	r_ok = true;
	r_finished = false;
	if (aim.condition().evaluate(r_bot)) {
		r_finished = true;
		return true;
	}
	const Plane p = plane_of(r_bot);
	const WeaponInfo *const weapon = plan_active_weapon(r_bot);
	const Information *const target = aim.aim_at_type() == AimAtType::Object
			? plan_information(r_bot, static_cast<const BAPAAimAtObject3d &>(aim).target())
			: nullptr;
	if (!p.valid() || weapon == nullptr || target == nullptr) {
		aim.errors[0] = kPi;
		return failed(r_ok, r_finished);
	}
	AimShot shot;
	shot.origin = weapon->projectile_origin();
	shot.own_speed = p.mobile->speed();
	shot.drag = weapon->drag();
	shot.speed = weapon->exit_velocity();
	shot.gravity_modifier = weapon->gravity_modifier();
	Vec3 direction{};
	Vec3 firing{};
	float throttle = 1.0f;
	float distance = 0.0f;
	bool use_forward = false;
	if (target->is_of_type(InformationType::Air)) {
		shot.accuracy = 0.5f;
		shot.high_arc = weapon->indirect();
		bool solved = aim.aim_vec(shot, direction);
		if (solved) {
			firing = direction;
		} else {
			if (!aim.vector_to_target(p.info->position(), direction)) {
				return failed(r_ok, r_finished);
			}
			const float length = std::sqrt(vec::dot(direction, direction));
			if (length > 1.0f) {
				solved = true;
				direction = vec::scale(direction, 1.0f / length);
			}
		}
		distance = std::sqrt(direction.x * direction.x + direction.z * direction.z);
		use_forward = !solved;
	} else {
		shot.accuracy = 0.75f;
		shot.high_arc = false;
		const bool solved = aim.aim_vec(shot, direction);
		throttle = 0.5f;
		if (solved) {
			firing = direction;
			if (weapon->indirect()) {
				const Vec3 offset = vec::sub(shot.origin.trans, target->transformation().trans);
				distance = std::sqrt(vec::dot(offset, offset));
				if (distance < 60.0f || distance > 300.0f) {
					direction.y = 0.0f;
					const float length = std::sqrt(vec::dot(direction, direction));
					if (length > 1e-05f) {
						direction = vec::scale(direction, 1.0f / length);
					}
				}
			} else {
				distance = std::sqrt(direction.x * direction.x + direction.z * direction.z);
			}
		} else {
			if (!aim.vector_to_target(p.info->position(), direction)) {
				return failed(r_ok, r_finished);
			}
			direction.y = 20.0f + direction.y;
			distance = std::sqrt(vec::dot(direction, direction));
			if (distance > 1.0f) {
				direction = vec::scale(direction, 1.0f / distance);
			} else {
				use_forward = true;
			}
		}
	}
	if (use_forward || -0.7f > direction.y) {
		direction = p.info->facing();
		direction.y = 0.0f;
		distance = 1.0f;
		normalize(direction);
	}
	aim.previous_velocity = p.mobile->speed();
	// INFERRED: the projectile origin is a rigid frame, so the pin's inverse of it is its transpose. Settle: a BF2
	// weapon whose projectile origin carries scale.
	const Vec3 steering = rotate_out(p.info->transformation(), rotate_into(shot.origin, direction));
	aim_errors(aim, *weapon, firing);
	aim.facing = p.info->facing();
	aim.right = p.info->transformation().right;
	aim.up = p.info->transformation().up;
	aim.errors[3] = p.info->position().y;
	r_ok = plane_aim_at_direction(r_bot, *p.info, steering, throttle, aim.first_limit(), *p.input);
	return true;
}

bool EntryPlaneResetControls::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	const BAPAResetControls &reset = static_cast<const BAPAResetControls &>(r_statement);
	PlanInput *const input = r_bot.input();
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	if (input == nullptr || (info == nullptr && !reset.has_single_input())) {
		return failed(r_ok, r_finished);
	}
	if (reset.has_single_input()) {
		input->set_input(reset.input(), 0.0f);
	} else {
		plane_reset_controls(r_bot, *info, *input, reset.move(), reset.look(), reset.trigger());
	}
	r_ok = true;
	r_finished = true;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryPlaneRoll.cpp @c47317b (a 10 s look-ahead below the
// minimum altitude takes the climb arm; a met break condition still rolls this frame, as shipped).
bool EntryPlaneRoll::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPARoll3d &roll = static_cast<BAPARoll3d &>(r_statement);
	if (roll.break_condition().evaluate(r_bot)) {
		r_finished = true;
		r_ok = true;
	} else {
		r_finished = false;
	}
	const Plane p = plane_of(r_bot);
	if (!p.valid()) {
		return failed(r_ok, r_finished);
	}
	const Transform &t = p.info->transformation();
	const Vec3 position = p.info->position();
	// STAND-IN: the minimum altitude is 0 m, where the pin reads a field its constructor never sets. Settle: BF2's
	// value at that offset of a BAPARoll3d, which the shipped build leaves to the allocator.
	constexpr float kMinimumAltitude = 0.0f;
	const float height_difference = kMinimumAltitude - p.info->altitude(vec::scale(p.mobile->speed(), 10.0f));
	bool wrapped = false;
	r_ok = plane_roll(roll.roll() + roll.rolled, *p.input, t, height_difference > 0.0f, roll.flat_facing(),
			roll.start_up(), roll.last_up, roll.right, roll.up, *p.controls, 1.0f, roll.direction() == 1, wrapped,
			float(r_bot.time_increase()));
	if (wrapped) {
		roll.rolled += roll.direction() == 1 ? -kTwoPi : kTwoPi;
	}
	roll.forward = t.forward;
	roll.up = t.up;
	roll.right = t.right;
	roll.previous_y = position.y;
	return true;
}

}
