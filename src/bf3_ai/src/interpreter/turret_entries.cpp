// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ MouseControl, EntryMouseTurretAimAt and LookAt, the
// EntryKeyTurretAimAt, EntryTriggerContinously, EntryInfoWrapper and AIBotActionPlan/BAPAMergeSoldierInputs @c47317b
#include "bf3/ai/interpreter/turret_entries.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/aim_actions.h"
#include "bf3/ai/actionplan/flow_control.h"
#include "bf3/ai/actionplan/misc_actions.h"
#include "bf3/ai/actionplan/weapon_conditions.h"
#include "bf3/ai/interpreter/control_functions.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"

#include "bf3/core/math.h"

#include <cmath>

namespace bf3::ai {

namespace {

namespace vec = core::vec;

constexpr float kPi = 3.14159274f;
constexpr float kHalfPi = 1.57079637f;

float clamp_unit(float p_v) {
	if (!(-1.0f <= p_v)) {
		return -1.0f;
	}
	return 1.0f < p_v ? 1.0f : p_v;
}

float sign_of(float p_v) {
	if (p_v <= 0.0f) {
		return p_v < 0.0f ? -1.0f : 0.0f;
	}
	return 1.0f;
}

const IPIMobile *own_mobile(const PlanBot &p_bot, const Information &p_info) {
	const IPIMobile *mobile = p_info.mobile();
	if (mobile == nullptr && !p_info.is_primary()) {
		if (const Information *primary = plan_information(p_bot, p_info.primary_object(p_bot.side()))) {
			mobile = primary->mobile();
		}
	}
	return mobile;
}

AimShot shot_of(const WeaponInfo &p_weapon, const Vec3 &p_own_speed) {
	AimShot shot;
	shot.origin = p_weapon.projectile_origin();
	shot.own_speed = p_own_speed;
	shot.accuracy = kSoldierAimAccuracy;
	shot.drag = p_weapon.drag();
	shot.speed = p_weapon.exit_velocity();
	shot.gravity_modifier = p_weapon.gravity_modifier();
	shot.high_arc = p_weapon.indirect();
	return shot;
}

}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/MouseControl.cpp @c47317b (mouseControlLookAtDirection: limits
// 4 and 2..4 or 1..4 by skill, minInput 0.01, tweak 0.05, an idle soldier's newP -3 and limit 1.5).
MouseLook mouse_control_look_at_direction(PlanBot &r_bot, const Vec3 &p_direction, const Transform &p_camera,
		float p_last_pitch_error, float p_last_yaw_error, float p_allowed_deviation,
		const AiObjectControlInfo &p_controls, PlanInput &r_input, float p_pitch_bias, float p_target_yaw_speed,
		float p_target_pitch_speed) {
	constexpr float kMaxYInputNew = 2.0f;
	constexpr float kTweak = 0.05f;
	constexpr float kMinInput = 0.01f;
	constexpr bool kUseAllowedDeviation = false;
	MouseLook out;
	const float up_cos = clamp_unit(vec::dot(p_camera.up, p_direction));
	const float right_cos = clamp_unit(vec::dot(p_camera.right, p_direction));
	const float forward_cos = clamp_unit(vec::dot(p_camera.forward, p_direction));
	out.pitch_error = -(std::acos(up_cos) - kHalfPi);
	const float right_angle = std::acos(right_cos);
	if (forward_cos < 0.0f) {
		out.yaw_error = right_cos < 0.0f ? 4.71238899f - right_angle : -(right_angle + kHalfPi);
	} else {
		out.yaw_error = right_angle - kHalfPi;
	}
	const float proportional = p_controls.proportional_constant();
	float horizontal_p = proportional;
	const float derivative = p_controls.derivative_constant();
	const float angle_speed = p_controls.angle_speed_constant();
	const float skill = r_bot.bot_skill();
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	float max_y = 4.0f;
	float max_x = 0.0f;
	if (info == nullptr || !info->is_of_type(InformationType::Soldier)) {
		max_y = (4.0f - kMaxYInputNew) * skill + kMaxYInputNew;
		max_x = (4.0f - 1.0f) * skill + 1.0f;
	} else if (r_bot.firing_target() == kNoHandle && r_input.mapped_input(PlayerInputMap::Throttle) == 0.0f &&
			r_input.mapped_input(PlayerInputMap::Sprint) == 0.0f && r_input.mapped_input(PlayerInputMap::Yaw) == 0.0f) {
		horizontal_p = -3.0f;
		max_x = 1.5f;
	} else if (r_input.mapped_input(PlayerInputMap::Sprint) != 0.0f) {
		max_x = max_y;
	} else {
		max_x = (4.0f - 1.0f) * skill + 1.0f;
	}
	float feed_forward = angle_speed * p_target_pitch_speed;
	if (sign_of(out.pitch_error) == sign_of(p_target_pitch_speed)) {
		feed_forward *= 0.5f;
	}
	float bias = 0.0f;
	if (p_pitch_bias < -0.0001f) {
		const float t = p_pitch_bias / -kTweak;
		bias = t < 0.75f ? t : 0.75f;
	}
	float vertical =
			proportional * out.pitch_error + (out.pitch_error - p_last_pitch_error) * derivative + feed_forward + bias;
	if (!kUseAllowedDeviation || p_allowed_deviation <= std::fabs(out.pitch_error)) {
		if (4.0f < std::fabs(vertical)) {
			vertical = 4.0f * sign_of(vertical);
		}
	} else {
		vertical = 0.0f;
	}
	vertical = vertical * (1.0f - skill * 0.5f) * 0.5f;
	if (std::fabs(vertical) < kMinInput && vertical != 0.0f) {
		vertical = sign_of(vertical) * kMinInput;
	}
	const float vertical_input = -max_y <= vertical ? (max_y < vertical ? max_y : vertical) : -max_y;
	r_input.set_input(p_controls.look_vertical_control(), vertical_input);
	float yaw_feed_forward = angle_speed * p_target_yaw_speed;
	if (sign_of(out.yaw_error) == sign_of(p_target_yaw_speed)) {
		yaw_feed_forward *= 0.5f;
	}
	const float raw = horizontal_p * out.yaw_error + (out.yaw_error - p_last_yaw_error) * derivative + yaw_feed_forward;
	float horizontal = 0.0f;
	if (!kUseAllowedDeviation || p_allowed_deviation <= std::fabs(out.yaw_error)) {
		horizontal = 4.0f < std::fabs(raw) ? sign_of(raw) * 4.0f : raw;
	}
	if (std::fabs(horizontal) < kMinInput && horizontal != 0.0f) {
		horizontal = sign_of(horizontal) * kMinInput;
	}
	const float horizontal_input = -max_x <= horizontal ? (max_x < horizontal ? max_x : horizontal) : -max_x;
	r_input.set_input(p_controls.look_horizontal_control(), horizontal_input);
	return out;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryMouseTurretAimAt.cpp @c47317b (accuracy 0.5, allowed
// deviation 0.0043633231, the ten-sample pitch bias and the aim's angular speed as feed-forward).
bool EntryMouseTurretAimAt::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPAAimAt &aim = static_cast<BAPAAimAt &>(r_statement);
	if (PlanSensing *const sensing = r_bot.sensing()) {
		sensing->set_override(true);
	}
	if (aim.end_condition().evaluate(r_bot)) {
		r_finished = true;
		r_ok = true;
		aim.last_yaw_error = kPi;
		return true;
	}
	r_finished = false;
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	const WeaponInfo *const weapon = plan_active_weapon(r_bot);
	PlanInput *const input = r_bot.input();
	const IPIControlInfo *const control = info != nullptr ? info->control_info() : nullptr;
	if (info == nullptr || weapon == nullptr || input == nullptr || control == nullptr ||
			control->controls() == nullptr) {
		r_finished = true;
		r_ok = false;
		aim.last_yaw_error = kPi;
		return true;
	}
	const IPIMobile *const mobile = own_mobile(r_bot, *info);
	const AimShot shot = shot_of(*weapon, mobile != nullptr ? mobile->speed() : Vec3{});
	Vec3 last_aim{};
	const bool have_last_aim = aim.last_aim_vec(last_aim);
	Vec3 direction{};
	if (!aim.aim_vec(shot, direction, r_bot)) {
		if (!aim.vector_to_target(weapon->absolute_transformation().trans, direction)) {
			r_finished = true;
			r_ok = false;
			aim.last_yaw_error = kPi;
			return true;
		}
		normalize(direction);
	}
	Vec3 predicted{};
	aim.predicted_position(predicted);
	if (PlanFireState *const state = r_bot.fire_state(); state != nullptr && state->correction_shot_out) {
		state->correction_aim = direction;
		state->correction_predicted = predicted;
	}
	float yaw_speed = 0.0f;
	float pitch_speed = 0.0f;
	if (have_last_aim) {
		const float dt = float(r_bot.time_increase());
		yaw_speed = signed_angle_xz(last_aim, direction) / dt;
		pitch_speed = signed_angle_yz(last_aim, direction) / dt;
	}
	r_ok = true;
	const MouseLook look = mouse_control_look_at_direction(r_bot, direction, shot.origin,
			aim.pitch_errors[size_t(aim.pitch_index)], aim.last_yaw_error, 0.0043633231f, *control->controls(), *input,
			aim.average_pitch_angle(), yaw_speed, pitch_speed);
	aim.pitch_index = (aim.pitch_index + 1) % 10;
	aim.pitch_errors[size_t(aim.pitch_index)] = look.pitch_error;
	aim.last_yaw_error = look.yaw_error;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryMouseTurretLookAt.cpp @c47317b (the look speed is the
// allowed deviation; an unavailable direction leaves the look running with the yaw error at pi).
bool EntryMouseTurretLookAt::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPALook &look = static_cast<BAPALook &>(r_statement);
	if (PlanSensing *const sensing = r_bot.sensing()) {
		sensing->set_override(true);
	}
	if (look.end_condition().evaluate(r_bot)) {
		r_finished = true;
		r_ok = true;
		look.deviation = kPi;
		return true;
	}
	r_finished = false;
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	PlanInput *const input = r_bot.input();
	const IPIControlInfo *const control = info != nullptr ? info->control_info() : nullptr;
	if (info == nullptr || input == nullptr || control == nullptr || control->controls() == nullptr ||
			r_bot.camera() == nullptr) {
		r_finished = true;
		r_ok = false;
		look.deviation = kPi;
		return true;
	}
	Vec3 direction = look.look_direction(r_ok);
	normalize(direction);
	if (!r_ok) {
		look.deviation = kPi;
		return true;
	}
	r_ok = true;
	const MouseLook out = mouse_control_look_at_direction(r_bot, direction, *r_bot.camera(), look.last_control,
			look.deviation, look.look_speed(), *control->controls(), *input, 0.0f, 0.0f, 0.0f);
	look.deviation = out.yaw_error;
	look.last_control = out.pitch_error;
	look.camera_forward = r_bot.camera()->forward;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryKeyTurretAimAt.cpp @c47317b (the pitch regulated on the
// pitch constants and the yaw on the roll constants, as shipped; the plain target vector is not normalised).
bool EntryKeyTurretAimAt::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPAAimAt &aim = static_cast<BAPAAimAt &>(r_statement);
	const auto fail = [&] {
		r_finished = true;
		r_ok = false;
		aim.last_yaw_error = kPi;
		return true;
	};
	if (aim.end_condition().evaluate(r_bot)) {
		r_finished = true;
		r_ok = true;
		aim.last_yaw_error = kPi;
		return true;
	}
	r_finished = false;
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	const WeaponInfo *const weapon = plan_active_weapon(r_bot);
	PlanInput *const input = r_bot.input();
	const IPIControlInfo *const control = info != nullptr ? info->control_info() : nullptr;
	if (info == nullptr || weapon == nullptr || input == nullptr || control == nullptr ||
			control->controls() == nullptr) {
		return fail();
	}
	const Transform &transform = weapon->absolute_transformation();
	const IPIMobile *const mobile = own_mobile(r_bot, *info);
	Vec3 direction{};
	if (!aim.aim_vec(shot_of(*weapon, mobile != nullptr ? mobile->speed() : Vec3{}), direction, r_bot) &&
			!aim.vector_to_target(transform.trans, direction)) {
		return fail();
	}
	const float pitch_error = std::acos(std::fmax(-1.0f, std::fmin(1.0f, vec::dot(direction, transform.up)))) - kHalfPi;
	float yaw_error = std::acos(std::fmax(-1.0f, std::fmin(1.0f, vec::dot(direction, transform.right)))) - kHalfPi;
	if (vec::dot(direction, transform.forward) < 0.0f) {
		yaw_error = (yaw_error < 0.0f ? -kPi : kPi) - yaw_error;
	}
	const AiObjectControlInfo &c = *control->controls();
	const float dt = float(r_bot.time_increase());
	float pitch = input->mapped_input(c.aim_vertical_control());
	float yaw = input->mapped_input(c.aim_horizontal_control());
	update_angle(pitch_error, pitch_error - aim.pitch_errors[size_t(aim.pitch_index)], pitch, c.pitch_sensitivity(),
			c.pitch_look_ahead(), c.pitch_scale(), dt);
	update_angle(yaw_error, yaw_error - aim.last_yaw_error, yaw, c.roll_sensitivity(), c.roll_look_ahead(),
			c.roll_scale(), dt);
	input->set_input(c.aim_vertical_control(), pitch);
	input->set_input(c.aim_horizontal_control(), yaw);
	aim.pitch_index = (aim.pitch_index + 1) % 10;
	aim.pitch_errors[size_t(aim.pitch_index)] = pitch_error;
	aim.last_yaw_error = yaw_error;
	r_ok = true;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryTriggerContinously.cpp @c47317b (a fire input takes the
// weapon's firing pose, not kit 4's weapon 5 on foot, and the trigger skill: 1 - (1 - s) x 0.5, 0.8 or 0.4).
bool EntryTriggerContinously::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPATriggerContinously &trigger = static_cast<BAPATriggerContinously &>(r_statement);
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	PlanInput *const input = r_bot.input();
	if (info == nullptr || input == nullptr) {
		r_ok = false;
		r_finished = true;
		return true;
	}
	const IPIArmament *const armament = info->armament();
	WeaponInfo *const weapon = plan_active_weapon(r_bot);
	const PlayerInputMap type = trigger.input();
	bool allow_press = true;
	if (type == PlayerInputMap::Fire || type == PlayerInputMap::AltFire) {
		allow_press = !r_bot.in_pose_transition();
		if (weapon == nullptr) {
			if (armament != nullptr) {
				r_ok = false;
				r_finished = true;
				return true;
			}
		} else {
			const bool soldier = info->is_of_type(InformationType::Soldier);
			if (input->mapped_input(PlayerInputMap::Throttle) == 0.0f &&
					input->mapped_input(PlayerInputMap::Yaw) == 0.0f &&
					input->mapped_input(PlayerInputMap::Sprint) == 0.0f &&
					!(r_bot.spawn_kit() == 4 && soldier && armament != nullptr && armament->active_weapon() == 5)) {
				const SoldierPose pose = soldier ? weapon->firing_pose() : SoldierPose::Standing;
				const SoldierPose current = info->soldier_pose();
				if (current != SoldierPose::Swimming && current != pose) {
					r_bot.request_soldier_pose(pose, false);
				}
			}
			const Information *const target = plan_information(r_bot, r_bot.firing_target());
			float skill = r_bot.bot_skill();
			const bool human_vehicle = target != nullptr && target->ai_object() != nullptr &&
					!r_bot.is_bot_object(target->ai_object()) && target->unit() != nullptr &&
					target->unit()->is_occupied();
			if (weapon->explosion_radius() == 0.0f) {
				if (!human_vehicle) {
					skill = 1.0f - (1.0f - skill) * 0.5f;
				}
			} else if (!soldier) {
				skill = 1.0f - (1.0f - skill) * 0.8f;
			} else {
				skill = 1.0f - (1.0f - skill) * 0.4f;
			}
			if (weapon->weapon_guidance_type() != 0) {
				skill = 1.0f;
			}
			float scale = 1.0f;
			bool apply = true;
			if (!info->is_of_type(InformationType::Air)) {
				if (target == nullptr) {
					apply = false;
				} else if (target->is_of_type(InformationType::Air) && !info->is_primary() &&
						!info->is_of_type(InformationType::Naval)) {
					scale = 3.0f;
				}
			}
			if (apply) {
				weapon->set_bot_skill(skill, r_bot.firing_target_time(), scale);
			}
		}
	}
	if (r_bot.game_time() < trigger.end_time()) {
		return true;
	}
	if (trigger.abort_condition() != nullptr && trigger.abort_condition()->evaluate(r_bot)) {
		r_ok = true;
		r_finished = true;
		return true;
	}
	r_ok = true;
	r_finished = false;
	if (allow_press) {
		if (trigger.start_condition().evaluate(r_bot)) {
			input->set_input(type, 1.0f);
			trigger.started = true;
			return true;
		}
		if (trigger.stop_condition() != nullptr && trigger.started && !trigger.stop_condition()->evaluate(r_bot)) {
			input->set_input(type, 1.0f);
			return true;
		}
	}
	input->set_input(type, 0.0f);
	trigger.started = false;
	return true;
}

bool EntryInfoWrapper::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	return r_bot.plan_interpreter().execute(
			static_cast<BAPInfoWrapper &>(r_statement).statement(), r_bot, r_ok, r_finished);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAMergeSoldierInputs.cpp @c47317b (three frames of look-ahead,
// the clamped signed square roots, 5 and 40 degrees of yaw error, 4 m and 1 m to the sprint focus).
// INFERRED: the body's yaw rate is the mobile part's rotational speed y in degrees per second. Settle: BF2's physics
// node rotational speed unit.
bool BAPAMergeSoldierInputs::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	constexpr int kLookAheadFrames = 3;
	const auto signed_sqrt = [](float p_v) {
		const float r = std::sqrt(std::fabs(p_v)) * (p_v <= 0.0f ? (0.0f <= p_v ? 0.0f : -1.0f) : 1.0f);
		return r < -1.0f ? -1.0f : (1.0f < r ? 1.0f : r);
	};
	r_ok = true;
	r_finished = true;
	PlanInput *const input = r_bot.input();
	PlanSensing *const sensing = r_bot.sensing();
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	if (input == nullptr || sensing == nullptr || self == nullptr) {
		return true;
	}
	const Vec2 move = sensing->move_direction();
	const Transform &t = self->transformation();
	float pitch_error = 0.0f;
	float yaw_error = 0.0f;
	const bool sprint = input->mapped_input(PlayerInputMap::Sprint) != 0.0f;
	PlayerInputMap last_input = PlayerInputMap::Sprint;
	float last_value = 0.0f;
	if (!sprint && self->soldier_pose() != SoldierPose::Swimming) {
		Vec2 forward{ t.forward.x, t.forward.z };
		Vec2 right{ t.right.x, t.right.z };
		normalize(forward);
		normalize(right);
		if (const IPIMobile *mobile = self->mobile()) {
			const float rate = mobile->rotational_speed().y * 0.017453292f;
			if (rate != 0.0f) {
				const float angle = rate * float(kLookAheadFrames) * float(r_bot.time_increase());
				const float c = std::cos(angle);
				const float s = std::sin(angle);
				const Vec2 f = forward;
				forward = { c * f.x + s * f.y, f.x * -s + f.y * c };
				const Vec2 r = right;
				right = { s * r.y + c * r.x, -s * r.x + c * r.y };
			}
		}
		const float throttle = input->mapped_input(PlayerInputMap::Throttle);
		input->set_input(
				PlayerInputMap::Throttle, signed_sqrt(forward.x * move.x + forward.y * move.y) * std::fabs(throttle));
		input->set_input(PlayerInputMap::Yaw, std::fabs(throttle) * signed_sqrt(right.x * move.x + move.y * right.y));
	} else if (const IPIControlInfo *control = self->control_info();
			control != nullptr && control->controls() != nullptr && r_bot.camera() != nullptr) {
		const MouseLook look = mouse_control_look_at_direction(r_bot, { move.x, 0.0f, move.y }, *r_bot.camera(),
				last_pitch_error_, last_yaw_error_, 0.0f, *control->controls(), *input, 0.0f, 0.0f, 0.0f);
		pitch_error = look.pitch_error;
		yaw_error = look.yaw_error;
		bool human_vehicle = false;
		float focus_dist_sq = 0.0f;
		const uint32_t focus_handle = sensing->sprint_focus_target();
		if (sprint) {
			Vec3 focus{};
			const Information *const focus_info =
					focus_handle == kNoHandle ? nullptr : plan_information(r_bot, focus_handle);
			if (focus_info == nullptr) {
				focus = { sensing->sprint_focus().x, 0.0f, sensing->sprint_focus().z };
			} else {
				focus = focus_info->position();
				human_vehicle = focus_info->ai_object() != nullptr && !r_bot.is_bot_object(focus_info->ai_object()) &&
						focus_info->unit() != nullptr && focus_info->unit()->is_occupied();
			}
			const float dx = t.trans.x - focus.x;
			const float dz = t.trans.z - focus.z;
			focus_dist_sq = dx * dx + dz * dz;
		}
		const bool close = focus_handle != kNoHandle && focus_dist_sq < 9.0f && human_vehicle;
		const float limit = close ? 1.0f : 16.0f;
		if (limit <= focus_dist_sq || close || std::fabs(yaw_error) <= 0.08726646f) {
			if ((std::fabs(yaw_error) < 0.6981317f || close) && limit < focus_dist_sq) {
				if (sprint) {
					input->set_input(PlayerInputMap::Sprint, 1.0f);
				}
				last_input = PlayerInputMap::Throttle;
				last_value = 1.0f;
			} else {
				input->set_input(PlayerInputMap::Throttle, 1.0f);
			}
		} else if (input->is_mapped(PlayerInputMap::Throttle)) {
			input->set_input(PlayerInputMap::Throttle, 0.0f);
		}
	}
	input->set_input(last_input, last_value);
	last_pitch_error_ = pitch_error;
	last_yaw_error_ = yaw_error;
	return true;
}

}
