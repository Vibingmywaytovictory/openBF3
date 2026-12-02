// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ BoatControl and the EntryBoat* .cpp @c47317b
#include "bf3/ai/interpreter/boat_entries.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/move_actions.h"
#include "bf3/ai/actionplan/vehicle_actions.h"
#include "bf3/ai/interpreter/control_functions.h"
#include "bf3/ai/interpreter/infantry_control.h"
#include "bf3/ai/interpreter/move_entries.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/vehicle/car_control.h"

#include "bf3/core/math.h"

#include <cmath>

namespace bf3::ai {

namespace {

float sign_of(float p_value) {
	return p_value > 0.0f ? 1.0f : (0.0f > p_value ? -1.0f : 0.0f);
}

float clamp(float p_value, float p_minimum, float p_maximum) {
	return p_minimum > p_value ? p_minimum : (p_value > p_maximum ? p_maximum : p_value);
}

float mapped(const PlanInput &p_input, PlayerInputMap p_control) {
	return p_input.is_mapped(p_control) ? p_input.input(p_control) : 0.0f;
}

float clamp_cos(float p_value) {
	return clamp(p_value, -1.0f, 1.0f);
}

bool failed(bool &r_ok, bool &r_finished) {
	r_finished = true;
	r_ok = false;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/BoatControl.cpp @c47317b (the brake throttle
// -sign(v) * log10(|v| * 9 + 1)).
float brake_throttle(float p_forward_speed) {
	return -sign_of(p_forward_speed) * std::log10(std::fabs(p_forward_speed) * 9.0f + 1.0f);
}

int move_to_status(PlanBot &r_bot) {
	const VehicleMoveContext *const context = r_bot.vehicle_move();
	return context != nullptr && context->memory != nullptr ? context->memory->status : 0;
}

}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/BoatControl.cpp @c47317b (speedControl: a stopped or
// sharply turning boat turns on the spot and brakes, else simpleReg holds the speed and the turn follows sin(angle)).
// WHY: the pin releases the boat from its spawner here; the host's vehicles hold no spawner lock.
bool boat_speed_control(PlanBot &r_bot, const Information &p_equipment, const Vec2 &p_direction, float p_speed_fraction,
		float p_angle, BAPAMoveTo &r_move, float p_speed_limit, PlanInput &r_input, float p_selected_fraction) {
	const IPIMobile *const mobile = p_equipment.mobile();
	if (mobile == nullptr) {
		return false;
	}
	const float speed_magnitude = mobile->speed_magnitude();
	const Transform &t = p_equipment.transformation();
	const float yaw_speed = core::vec::dot(t.up, mobile->rotational_speed());
	const Vec3 face = p_equipment.facing();
	const Vec2 facing{ face.x, face.z };
	Vec2 normal = heading_normal(facing);
	normalize(normal);
	if (p_speed_fraction == 0.0f || (move_to_status(r_bot) == 0 && std::fabs(p_angle) > 0.5235988f)) {
		float turn = normal.x * p_direction.x + normal.y * p_direction.y;
		const float alignment = facing.x * p_direction.x + facing.y * p_direction.y;
		if (alignment <= 0.0f) {
			turn = sign_of(turn);
		}
		const float forward_speed = core::vec::dot(mobile->speed(), t.forward);
		r_input.set_input(PlayerInputMap::Yaw, 0.0f);
		const float throttle = mapped(r_input, PlayerInputMap::Throttle);
		if (alignment > 0.996f) {
			float brake = 0.0f;
			if (std::fabs(forward_speed) > 1.0f) {
				brake = -sign_of(forward_speed);
			} else if (std::fabs(forward_speed) > 0.03f) {
				brake = brake_throttle(forward_speed);
			}
			r_input.set_input(PlayerInputMap::Throttle, brake);
			return true;
		}
		if (std::fabs(forward_speed) > 3.0f) {
			r_input.set_input(PlayerInputMap::Throttle, -sign_of(forward_speed));
		} else if (std::fabs(throttle) != 1.0f) {
			r_input.set_input(PlayerInputMap::Throttle, sign_of(forward_speed));
		}
		r_input.set_input(PlayerInputMap::Yaw, sign_of(turn) * sign_of(forward_speed));
		return true;
	}
	if (p_speed_fraction != p_selected_fraction && speed_magnitude > 1.0f) {
		p_angle = -p_angle;
	}
	const float target_speed = std::min(mobile->max_speed(), p_speed_limit) * p_speed_fraction;
	const IPIControlInfo *const control_info = p_equipment.control_info();
	const AiObjectControlInfo *const controller = control_info != nullptr ? control_info->controls() : nullptr;
	float throttle =
			mapped(r_input, controller != nullptr ? controller->drive_throttle_control() : PlayerInputMap::Throttle);
	simple_reg(target_speed - speed_magnitude, r_move.previous_speed() - speed_magnitude, throttle);
	const float turn = clamp(
			std::sin(clamp(p_angle, -1.5707964f, 1.5707964f)) - clamp(yaw_speed, -1.0f, 1.0f) * 0.1f, -1.0f, 1.0f);
	r_move.set_previous_heading(facing);
	r_move.set_previous_speed(speed_magnitude);
	r_input.set_input(PlayerInputMap::Yaw, sign_of(turn) * std::log10(std::fabs(turn) * 9.0f + 1.0f));
	r_input.set_input(PlayerInputMap::Throttle, throttle);
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/BoatControl.cpp @c47317b (towardsDirection: CarControl's
// action status, then speedControl).
bool boat_towards_direction(PlanBot &r_bot, const Information &p_equipment, const Vec2 &p_direction, float p_distance,
		BAPAMoveTo &r_move, PlanInput &r_input, float p_speed_limit) {
	VehicleMoveContext *const context = r_bot.vehicle_move();
	if (context == nullptr || context->memory == nullptr) {
		return false;
	}
	const CarCommand &c = vehicle_action_status(r_bot, *context, p_direction, p_distance);
	return boat_speed_control(
			r_bot, p_equipment, p_direction, c.mode, c.angle, r_move, p_speed_limit, r_input, c.speed_sign);
}

bool boat_reset_controls(PlanBot &r_bot, bool p_move, bool p_look, bool p_trigger, bool &r_done) {
	PlanInput *const input = r_bot.input();
	r_done = true;
	if (input == nullptr) {
		return false;
	}
	if (p_move) {
		const Information *const equipment = plan_information(r_bot, r_bot.current_equipment());
		const float forward_speed = equipment != nullptr && equipment->mobile() != nullptr
				? core::vec::dot(equipment->mobile()->speed(), equipment->transformation().forward)
				: 0.0f;
		for (const PlayerInputMap p : { PlayerInputMap::Yaw, PlayerInputMap::Roll, PlayerInputMap::Pitch }) {
			input->set_input(p, 0.0f);
		}
		if (std::fabs(forward_speed) > 1.0f) {
			input->set_input(PlayerInputMap::Throttle, brake_throttle(forward_speed));
			r_done = false;
		} else {
			input->set_input(PlayerInputMap::Throttle, 0.0f);
		}
	}
	if (p_look) {
		input->set_input(PlayerInputMap::MouseLookX, 0.0f);
		input->set_input(PlayerInputMap::MouseLookY, 0.0f);
	}
	if (p_trigger) {
		input->set_input(PlayerInputMap::Fire, 0.0f);
		input->set_input(PlayerInputMap::AltFire, 0.0f);
		for (int i = int(PlayerInputMap::WeaponSelect1); i <= int(PlayerInputMap::PositionSelect8); ++i) {
			input->set_input(PlayerInputMap(i), 0.0f);
		}
		input->set_input(PlayerInputMap::Crouch, 0.0f);
		input->set_input(PlayerInputMap::Lie, 0.0f);
		input->set_input(PlayerInputMap::Use, 0.0f);
		input->set_input(PlayerInputMap::Reload, 0.0f);
	}
	return true;
}

namespace {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryBoatMoveTo.cpp and EntryBoatMoveToObject.cpp @c47317b
// (update, reset on arrival or failure, else towardsDirection with no speed limit; a stuck boat to an object dies).
// STAND-IN: a missing move, input or equipment part fails the step, where the pin reads some unguarded. Settle: none
// needed while every boat bot carries them.
bool boat_move(BAPStatement &r_statement, PlanBot &r_bot, bool p_object, bool &r_ok, bool &r_finished) {
	BAPAMoveTo *const move = dynamic_cast<BAPAMoveTo *>(&r_statement);
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	PlanInput *const input = r_bot.input();
	r_finished = false;
	if (move == nullptr || input == nullptr || info == nullptr || info->mobile() == nullptr ||
			info->physical() == nullptr) {
		return failed(r_ok, r_finished);
	}
	if (p_object ? plan_information(r_bot, move->object()) == nullptr : info->control_info() == nullptr) {
		return failed(r_ok, r_finished);
	}
	if (move->is_finished(r_bot)) {
		r_finished = true;
		r_ok = true;
		return true;
	}
	if (p_object && move->is_stuck()) {
		r_bot.suicide();
	}
	Vec2 point{};
	bool arrived = false;
	r_ok = move->update(point, r_finished, arrived, 0.0f) != 0;
	if (!r_ok) {
		r_ok = boat_reset_controls(r_bot, true, false, false, r_finished);
		r_finished = true;
		return true;
	}
	if (arrived || r_finished) {
		r_ok = boat_reset_controls(r_bot, true, false, false, r_finished);
		return true;
	}
	const Vec2 position{ info->position().x, info->position().z };
	Vec2 direction{ point.x - position.x, point.y - position.y };
	const float distance = std::sqrt(direction.x * direction.x + direction.y * direction.y);
	if (distance > 1e-05f) {
		const float inverse = 1.0f / distance;
		direction.x *= inverse;
		direction.y *= inverse;
	}
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryBoatMoveTo.cpp @c47317b (the 1e9 speed limit).
	r_ok = boat_towards_direction(r_bot, *info, direction, distance, *move, *input, 1e9f);
	return true;
}

}

bool EntryBoatMoveTo::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	return boat_move(r_statement, r_bot, false, r_ok, r_finished);
}

bool EntryBoatMoveToObject::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	return boat_move(r_statement, r_bot, true, r_ok, r_finished);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryBoatMoveToDirection.cpp @c47317b (steer on the turn
// circle towards the point's own circle, 10.5 degrees to settle; under a fifth of the radius the turn ends).
bool EntryBoatMoveToDirection::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPAMoveToDirection *const move = dynamic_cast<BAPAMoveToDirection *>(&r_statement);
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	PlanInput *const input = r_bot.input();
	if (move == nullptr || info == nullptr || info->mobile() == nullptr || input == nullptr) {
		return failed(r_ok, r_finished);
	}
	if (move->is_finished(r_bot)) {
		r_finished = true;
		r_ok = true;
		return true;
	}
	r_finished = false;
	const IPIMobile &mobile = *info->mobile();
	const Vec3 forward = info->transformation().forward;
	const float signed_speed = sign_of(core::vec::dot(forward, mobile.speed())) * mobile.speed_magnitude();
	const float radius = mobile.turn_radius();
	Vec2 point{};
	bool flag = false;
	r_ok = move->update(point, flag) != 0;
	const Vec2 position{ info->position().x, info->position().z };
	const Vec2 facing{ forward.x, forward.z };
	Vec2 normal = heading_normal(facing);
	normalize(normal);
	Vec2 target_normal = heading_normal({ move->direction().x, move->direction().z });
	normalize(target_normal);
	Vec2 direction{ (radius * target_normal.x + point.x) - (radius * normal.x + position.x),
		(radius * target_normal.y + point.y) - (radius * normal.y + position.y) };
	const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y);
	if (length > 1e-05f) {
		const float inverse = 1.0f / length;
		direction.x *= inverse;
		direction.y *= inverse;
	}
	float target_angle = 0.0f;
	if (length < radius * 0.2f) {
		move->set_direction_slot_11(2);
	} else {
		target_angle = std::acos(clamp_cos(direction.x * normal.x + direction.y * normal.y)) - 1.5707964f;
		if (direction.x * facing.x + direction.y * facing.y < 0.0f) {
			target_angle = sign_of(target_angle) * 3.1415927f - target_angle;
		}
		if (move->direction_slot_10() == 1 || std::fabs(target_angle) < 0.18325958f) {
			move->set_direction_slot_11(1);
		} else {
			target_angle = -1.5707964f;
		}
	}
	float turn = mapped(*input, PlayerInputMap::Yaw);
	float throttle = mapped(*input, PlayerInputMap::Throttle);
	Vec3 &state = move->state();
	const float previous = std::acos(clamp_cos(normal.x * state.y + normal.y * state.z)) - 1.5707964f;
	const float dt = float(r_bot.time_increase());
	update_angle(target_angle, previous, turn, 1.0f, 1.0f, 1.5f, dt);
	update_linear(mobile.max_speed(), signed_speed, state.x, throttle, -1.0f, 1.0f, 1.0f, dt);
	state = { signed_speed, facing.x, facing.y };
	if (input->is_mapped(PlayerInputMap::Yaw)) {
		input->set_input(PlayerInputMap::Yaw, turn);
	}
	input->set_input(PlayerInputMap::Throttle, throttle);
	r_ok = true;
	return true;
}

bool EntryBoatResetControls::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	const BAPAResetControls &reset = static_cast<const BAPAResetControls &>(r_statement);
	if (reset.has_single_input()) {
		PlanInput *const input = r_bot.input();
		if (input == nullptr) {
			return failed(r_ok, r_finished);
		}
		input->set_input(reset.input(), 0.0f);
		r_ok = true;
		r_finished = true;
		return true;
	}
	r_ok = boat_reset_controls(r_bot, reset.move(), reset.look(), reset.trigger(), r_finished);
	return true;
}

}
