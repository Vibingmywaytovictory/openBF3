// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ EntryTankMoveTo, EntryCarMoveTo, EntryTankMoveToObject,
// EntryCarMoveToObject and EntryTankMoveToDirection .cpp @c47317b
#include "bf3/ai/interpreter/move_entries.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/move_actions.h"
#include "bf3/ai/interpreter/control_functions.h"
#include "bf3/ai/interpreter/infantry_control.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/vehicle/car_control.h"

#include "bf3/core/math.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace bf3::ai {

namespace {

bool failed(bool &r_ok, bool &r_finished) {
	r_finished = true;
	r_ok = false;
	return true;
}

float forward_speed(const Information &p_equipment, const IPIMobile &p_mobile) {
	return core::vec::dot(p_mobile.speed(), p_equipment.facing());
}

struct MoveRules {
	bool tracked = false;
	bool object = false;
	float normalise_above = 1e-06f;
};

bool reset(const MoveRules &p_rules, PlanInput &r_input, const Information &p_info, const IPIMobile &p_mobile) {
	const float speed = forward_speed(p_info, p_mobile);
	return p_rules.tracked ? tank_reset_controls(r_input, true, false, false, speed)
						   : car_reset_controls(r_input, true, false, false, speed);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryCarMoveTo.cpp and its Tank and Object twins @c47317b
// (the finish test, update, the action status, 666 to stop, the slower of the turn and approach factors).
bool move_step(const MoveRules &p_rules, BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	BAPAMoveTo *const move = dynamic_cast<BAPAMoveTo *>(&r_statement);
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	PlanInput *const input = r_bot.input();
	// WHY: physics is never switched on here; the host's hulls are always simulated.
	VehicleMoveContext *const context = r_bot.vehicle_move();
	// STAND-IN: a missing part, input or host context fails the step, where the pin reads some unguarded. Settle: none
	// needed while every vehicle bot carries them.
	if (move == nullptr || info == nullptr || input == nullptr || context == nullptr || context->memory == nullptr) {
		return failed(r_ok, r_finished);
	}
	const IPIMobile *const mobile = info->mobile();
	const IPIPhysical *const physical = info->physical();
	if (mobile == nullptr || physical == nullptr || (!p_rules.object && info->control_info() == nullptr) ||
			(p_rules.object && plan_information(r_bot, move->object()) == nullptr)) {
		return failed(r_ok, r_finished);
	}
	r_ok = true;
	r_finished = false;
	const double now = r_bot.game_time();
	if (p_rules.object || now - r_bot.last_check_move_to_finished_time() > 1.0) {
		if (!p_rules.object) {
			r_bot.set_last_check_move_to_finished_time(now);
		}
		if (move->is_finished(r_bot)) {
			r_finished = true;
			r_ok = true;
			return true;
		}
	}
	Vec2 target{};
	bool arrived = false;
	float radius = 0.0f;
	if (p_rules.object && p_rules.tracked) {
		const Information *const object = plan_information(r_bot, move->object());
		radius = object->physical() != nullptr ? object->physical()->radius() : 0.0f;
	}
	r_ok = move->update(target, r_finished, arrived, radius) != 0;
	if (!r_ok) {
		r_ok = reset(p_rules, *input, *info, *mobile);
		r_finished = true;
		return true;
	}
	if (arrived || r_finished) {
		r_ok = reset(p_rules, *input, *info, *mobile);
		return true;
	}
	const Vec2 position{ info->position().x, info->position().z };
	const Vec2 to_target{ target.x - position.x, target.y - position.y };
	Vec2 direction = to_target;
	const float distance = std::sqrt(to_target.x * to_target.x + to_target.y * to_target.y);
	if (distance > p_rules.normalise_above) {
		const float inverse = 1.0f / distance;
		direction.x *= inverse;
		direction.y *= inverse;
	}
	const float speed = mobile->speed_magnitude();
	float largest = 0.0f;
	const bool fast = std::fabs(speed) > (p_rules.tracked ? 3.0f : 1.0f);
	const std::optional<float> angle =
			fast && move->largest_angle_diff(largest) ? std::optional<float>(largest) : std::nullopt;
	const float turn_factor = p_rules.tracked ? tank_turn_factor(speed, angle) : car_turn_factor(speed, angle);
	vehicle_action_status(r_bot, *context, direction, distance);
	if (context->command.mode == kCarArrivedMode) {
		r_ok = reset(p_rules, *input, *info, *mobile);
		r_finished = true;
		return true;
	}
	const float remaining = std::sqrt(to_target.x * to_target.x + to_target.y * to_target.y);
	const float approach = p_rules.tracked ? tank_approach_factor(remaining, physical->smallest_radius())
										   : car_approach_factor(remaining, physical->smallest_radius());
	const float target_speed = std::min(turn_factor, approach) * mobile->max_speed();
	const Transform &t = info->transformation();
	const Vec3 &spin = mobile->rotational_speed();
	const Vec3 rotational{ core::vec::dot(spin, t.right), core::vec::dot(spin, t.up), core::vec::dot(spin, t.forward) };
	const Vec2 ground{ mobile->speed().x, mobile->speed().z };
	const CarControls controls = p_rules.tracked
			? tank_control_towards_direction(ground, target_speed, context->command)
			: car_control_towards_direction(ground, rotational, target_speed, context->command);
	const IPIControlInfo *const control_info = info->control_info();
	const AiObjectControlInfo *const controller = control_info != nullptr ? control_info->controls() : nullptr;
	input->set_input(controller != nullptr ? controller->drive_turn_control() : PlayerInputMap::Yaw, controls.turn);
	input->set_input(
			controller != nullptr ? controller->drive_throttle_control() : PlayerInputMap::Throttle, controls.throttle);
	r_ok = true;
	return true;
}

float clamp_cos(float p_value) {
	return std::max(std::min(p_value, 1.0f), -1.0f);
}

float sign_of(float p_value) {
	return p_value > 0.0f ? 1.0f : (p_value < 0.0f ? -1.0f : 0.0f);
}

}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/CarControl.cpp @c47317b (actionStatusDecision: the slow-down
// check, then the action status, over the situation the host fills).
const CarCommand &vehicle_action_status(
		PlanBot &r_bot, VehicleMoveContext &r_context, const Vec2 &p_direction, float p_distance) {
	CarSituation &situation = r_context.situation;
	situation.desired = p_direction;
	situation.desired_speed = p_distance;
	const VehicleSlowDown slow = vehicle_check_slow_down(*r_context.memory, situation, r_bot.change_target());
	situation.slow_down = slow.limit;
	situation.slow_down_stop = slow.stop;
	r_context.command = car_action_status(*r_context.memory, situation);
	return r_context.command;
}

bool EntryCarMoveTo::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	return move_step({ false, false, 1e-06f }, r_statement, r_bot, r_ok, r_finished);
}

bool EntryTankMoveTo::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	return move_step({ true, false, 1e-05f }, r_statement, r_bot, r_ok, r_finished);
}

bool EntryCarMoveToObject::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	return move_step({ false, true, 1e-05f }, r_statement, r_bot, r_ok, r_finished);
}

bool EntryTankMoveToObject::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	return move_step({ true, true, 1e-06f }, r_statement, r_bot, r_ok, r_finished);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryTankMoveToDirection.cpp @c47317b (turn to the
// direction in place while the condition holds, else drive at the point; 50 degrees or behind turns at 90).
bool EntryTankMoveToDirection::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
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
	const Vec2 position{ info->position().x, info->position().z };
	const Vec3 face = info->facing();
	Vec2 facing{ face.x, face.z };
	Vec2 normal = heading_normal(facing);
	normalize(normal);
	const IPIMobile &mobile = *info->mobile();
	const float signed_speed = sign_of(forward_speed(*info, mobile)) * mobile.speed_magnitude();
	float target_angle = 0.0f;
	float target_speed = 0.0f;
	if (move->condition() != nullptr && move->condition()->evaluate(r_bot)) {
		const Vec2 direction{ move->direction().x, move->direction().z };
		const float dot = direction.x * normal.x + direction.y * normal.y;
		target_angle = facing.x * direction.x + facing.y * direction.y > 0.0f ? std::acos(clamp_cos(dot)) - 1.5707964f
																			  : sign_of(clamp_cos(dot)) * 1.5707964f;
	} else {
		Vec2 point{};
		bool flag = false;
		r_ok = move->update(point, flag) != 0;
		if (!r_ok) {
			r_finished = true;
			return true;
		}
		Vec2 direction{ point.x - position.x, point.y - position.y };
		const float length = std::sqrt(direction.x * direction.x + direction.y * direction.y);
		if (length > 1e-06f) {
			const float inverse = 1.0f / length;
			direction.x *= inverse;
			direction.y *= inverse;
		}
		target_angle = std::acos(clamp_cos(direction.x * normal.x + direction.y * normal.y)) - 1.5707964f;
		const float angle_sign = sign_of(target_angle);
		const float facing_dot = facing.x * direction.x + facing.y * direction.y;
		normalize(facing);
		if (std::fabs(target_angle) > 0.87266463f || facing_dot < 0.0f) {
			target_angle = angle_sign * 0.017453292f * 90.0f;
		}
		target_speed = facing_dot < 0.0f ? 0.0f : std::min(move->max_speed(), mobile.max_speed());
	}
	float turn = input->is_mapped(PlayerInputMap::Yaw) ? input->input(PlayerInputMap::Yaw) : 0.0f;
	float throttle = input->is_mapped(PlayerInputMap::Throttle) ? input->input(PlayerInputMap::Throttle) : 0.0f;
	Vec3 &state = move->state();
	const float facing_change = std::acos(clamp_cos(facing.x * state.y + facing.y * state.z));
	const float dt = float(r_bot.time_increase());
	update_angle(target_angle, facing_change, turn, 1.0f, 1.0f, 0.8f, dt);
	update_linear(target_speed, signed_speed, state.x, throttle, -0.9f, 1.0f, 1.0f, dt);
	state = { signed_speed, facing.x, facing.y };
	if (input->is_mapped(PlayerInputMap::Yaw)) {
		input->set_input(PlayerInputMap::Yaw, turn);
	}
	input->set_input(PlayerInputMap::Throttle, throttle);
	r_ok = true;
	return true;
}

}
