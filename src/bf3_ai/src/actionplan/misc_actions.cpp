// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ BAPAChangeWeapon to BAPAUseFlareOnMissileLock (the misc
// actions), BAPATriggerContinously and BAPAComponentSoldierPose .cpp @c47317b
#include "bf3/ai/actionplan/misc_actions.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/bot/communication_agent.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/ai/main/ai_random.h"
#include "bf3/ai/vehicle/car_control.h"

#include "bf3/core/math.h"

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace bf3::ai {

namespace {

namespace vec = core::vec;

PlayerInputMap activation_of(const WeaponInfo &p_weapon) {
	return PlayerInputMap(uint8_t(p_weapon.weapon_activate()));
}

}

// STAND-IN: a bot without the weapon's information gets no controls and its change fails, where the pin resolves the
// weapon unguarded. Settle: none needed while every plan bot's equipment carries its weapons.
BAPAChangeWeapon::BAPAChangeWeapon(PlanBot &r_bot, int p_weapon_index, int p_pattern_id) :
		BAPAction(p_pattern_id), weapon_index_(p_weapon_index) {
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	if (self == nullptr || self->armament() == nullptr || self->context().weapons == nullptr) {
		return;
	}
	weapon_ = self->context().weapons->information(self->armament()->weapon(p_weapon_index));
	if (weapon_ != nullptr) {
		controls_ = uint64_t(1) << (unsigned(weapon_->weapon_activate()) & 63u);
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAChangeWeapon.cpp @c47317b (a soldier presses the activation
// with fire, alt fire and reload released until the slot is active; a vehicle presses it and is done).
bool BAPAChangeWeapon::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	PlanInput *const input = r_bot.input();
	if (info == nullptr || input == nullptr || weapon_ == nullptr) {
		r_ok = false;
		r_finished = true;
		return true;
	}
	if (info->is_of_type(InformationType::Soldier)) {
		const bool active = info->armament() != nullptr && info->armament()->active_weapon() == weapon_index_;
		input->set_input(PlayerInputMap::Fire, 0.0f);
		input->set_input(PlayerInputMap::AltFire, 0.0f);
		input->set_input(PlayerInputMap::Reload, 0.0f);
		input->set_input(activation_of(*weapon_), active ? 0.0f : 1.0f);
		r_ok = true;
		r_finished = active;
		return true;
	}
	input->set_input(activation_of(*weapon_), 1.0f);
	r_ok = true;
	r_finished = true;
	return true;
}

bool BAPADebug::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	r_ok = true;
	r_finished = true;
	return true;
}

bool BAPAEvaluate::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	if (expression_ != nullptr) {
		expression_->evaluate();
	}
	r_ok = true;
	r_finished = true;
	return true;
}

bool BAPAForgetTarget::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	if (PlanSensing *const sensing = r_bot.sensing()) {
		sensing->forget_object(target_);
	}
	r_ok = true;
	r_finished = true;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAHonkHorn.cpp @c47317b (the horn request fails the statement
// as shipped).
bool BAPAHonkHorn::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	r_bot.honk_horn(object_);
	r_ok = false;
	r_finished = true;
	return false;
}

bool BAPANotifyBot::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	if (type_ == Type::SensedObject && r_bot.sensing() != nullptr) {
		r_bot.sensing()->notify(object_.value, amount_.value);
	}
	r_ok = true;
	r_finished = true;
	return true;
}

bool BAPAOverrideSensingAgent::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	if (PlanSensing *const sensing = r_bot.sensing()) {
		sensing->set_override(true);
	}
	r_ok = true;
	r_finished = true;
	return false;
}

// WHY: BF2 enables or parks an object's physics; a BF3 object's physics always runs, so the action only succeeds.
bool BAPAPhysicsEnable::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	r_finished = true;
	r_ok = true;
	return true;
}

bool BAPAPlaceC4::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	if (place_) {
		const Information *const info = plan_information(r_bot, r_bot.current_equipment());
		if (!r_bot.c4_placed() && info != nullptr) {
			r_bot.place_c4(placement_type_, info->position(), target_);
		}
	} else if (r_bot.c4_placed()) {
		r_bot.remove_c4();
	}
	r_ok = true;
	r_finished = true;
	return false;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPARevive.cpp @c47317b (crouch, then press and release fire on
// alternate executions; the press is written only while fire is mapped).
bool BAPARevive::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	r_bot.request_soldier_pose(SoldierPose::Crouching, true);
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	PlanInput *const input = r_bot.input();
	if (info != nullptr && input != nullptr && info->soldier_pose() == SoldierPose::Crouching) {
		if (!fire_pressed_) {
			if (input->is_mapped(PlayerInputMap::Fire)) {
				input->set_input(PlayerInputMap::Fire, 1.0f);
			}
			fire_pressed_ = true;
		} else {
			r_finished = true;
			input->set_input(PlayerInputMap::Fire, 0.0f);
			fire_pressed_ = false;
		}
	}
	r_ok = true;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPARunOverObject.cpp @c47317b (the intercept refined once,
// driven at 50 m/s with mode 1, reference 1 and limit 1; no clear line ends it).
// INFERRED: BF2's getNormal of a heading is (y, -x). Settle: BF2's Math getNormal.
// STAND-IN: the pin's clear trace between the last valid positions is the target's valid position on the bot's map.
// Settle: a bf3_sim nav trace between two points.
bool BAPARunOverObject::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	r_ok = true;
	r_finished = false;
	const Information *const equipment = plan_information(r_bot, r_bot.current_equipment());
	if (equipment == nullptr || equipment->mobile() == nullptr) {
		return false;
	}
	const IPIMobile &mobile = *equipment->mobile();
	const Information *const target = plan_information(r_bot, object_);
	if (target == nullptr || target->mobile() == nullptr || r_bot.world() == nullptr ||
			!r_bot.world()->is_valid_position(mobile.vehicle_number(), 0, target->position())) {
		r_finished = true;
		return true;
	}
	const Vec3 &own = equipment->position();
	const Vec3 &at = target->position();
	const float speed = mobile.speed_magnitude();
	const Vec3 &velocity = target->mobile()->speed();
	const float time = vec::length(vec::sub(at, own)) / speed;
	const Vec3 predicted = vec::add(at, vec::scale(velocity, time));
	const float refined = vec::length(vec::sub(predicted, own)) / speed;
	const Vec3 intercept = vec::add(vec::scale(velocity, refined), at);
	const Vec2 direction{ intercept.x - own.x, intercept.z - own.z };
	Vec2 facing{ equipment->facing().x, equipment->facing().z };
	normalize(facing);
	const float angle = car_signed_angle(facing, { facing.y, -facing.x }, direction);
	const IPIControlInfo *const control = equipment->control_info();
	PlanInput *const input = r_bot.input();
	if (control == nullptr || control->controls() == nullptr || input == nullptr) {
		r_ok = false;
		return true;
	}
	CarCommand command;
	command.mode = 1.0f;
	command.angle = angle;
	command.speed_sign = 1.0f;
	command.speed_limit = 1.0f;
	const CarControls controls = car_control_towards_direction(
			{ mobile.speed().x, mobile.speed().z }, mobile.rotational_speed(), 50.0f, command);
	input->set_input(control->controls()->drive_turn_control(), controls.turn);
	input->set_input(control->controls()->drive_throttle_control(), controls.throttle);
	return true;
}

bool BAPASendRadioMessage::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	if (CommunicationAgent *const agent = r_bot.communication()) {
		agent->enqueue_radio_message(type_, channel_, priority_, delay_, target_, r_bot.game_time());
	}
	r_ok = true;
	r_finished = true;
	return true;
}

bool BAPASetSensingAgentFocus::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	if (PlanSensing *const sensing = r_bot.sensing()) {
		if (is_target_) {
			sensing->insert_plan_target(weight_, target_, flag_);
		} else {
			sensing->insert_plan_direction(weight_, direction_, flag_);
		}
	}
	r_ok = true;
	r_finished = true;
	return true;
}

bool BAPATriggerContinously::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	r_ok = false;
	r_finished = true;
	return false;
}

bool BAPAUpdateVehicle::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	r_bot.set_update_current_equipment();
	r_ok = true;
	r_finished = true;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAUseFlareOnMissileLock.cpp @c47317b (an aircraft waits 1 s
// after the lock, anything else fires its flare at once).
bool BAPAUseFlareOnMissileLock::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	constexpr double kAirWait = 1.0;
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	IPIUnit *const unit = info != nullptr ? info->unit() : nullptr;
	r_ok = true;
	r_finished = true;
	if (unit == nullptr) {
		return true;
	}
	const double now = r_bot.game_time();
	if (!locked_ && 0 < unit->missile_lock_status()) {
		locked_ = true;
		lock_time_ = now;
	}
	const double wait = info->is_of_type(InformationType::Air) ? kAirWait : 0.0;
	if (locked_ && wait <= now - lock_time_) {
		if (PlanInput *const input = r_bot.input(); input != nullptr && input->is_mapped(PlayerInputMap::FlareFire)) {
			input->set_input(PlayerInputMap::FlareFire, 1.0f);
		}
		unit->set_missile_lock_status(0);
		locked_ = false;
	}
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAComponentSoldierPose.cpp @c47317b (the fire threshold drawn
// as t + rnd * 5t, the control threshold clamped to [-1, 1], the last change at -FLT_MAX).
BAPAComponentSoldierPose::BAPAComponentSoldierPose(SoldierPose p_normal, SoldierPose p_incoming_fire,
		float p_fire_objects_threshold, SoldierPose p_danger, float p_control_threshold, uint32_t p_object,
		float p_time_duration, AIRandom &r_random) :
		normal_pose_(p_normal), incoming_fire_pose_(p_incoming_fire),
		fire_objects_threshold_(
				float(double(r_random.next()) * double(2.3283064e-10f) * double(p_fire_objects_threshold * 5.0f) +
						p_fire_objects_threshold)),
		danger_pose_(p_danger), current_pose_(p_normal),
		control_threshold_(
				-1.0f > p_control_threshold ? -1.0f : (p_control_threshold > 1.0f ? 1.0f : p_control_threshold)),
		time_duration_(p_time_duration), last_change_time_(-double(FLT_MAX)), object_(p_object) {}

bool BAPAComponentSoldierPose::object_forces_crouch(const PlanBot &p_bot) const {
	if (object_ == kNoHandle) {
		return false;
	}
	const Information *const info = plan_information(p_bot, object_);
	if (info == nullptr || !info->is_of_type(InformationType::Soldier) || p_bot.world() == nullptr) {
		return false;
	}
	return p_bot.world()->player_has_soldier(info->player_id()) && info->soldier_pose() != SoldierPose::Standing;
}

SoldierPose BAPAComponentSoldierPose::normal_pose(const PlanBot &p_bot) const {
	return object_forces_crouch(p_bot) ? SoldierPose::Crouching : normal_pose_;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAComponentSoldierPose.cpp @c47317b (lying needs kit 1 or 3,
// water deeper than 0.4 m stands, any water turns lying into crouching).
SoldierPose BAPAComponentSoldierPose::compute_current_pose(
		float p_incoming_fire, float p_control, double p_time, PlanBot &r_bot, const Vec3 &p_position) {
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	if (self == nullptr) {
		return current_pose_;
	}
	if (self->soldier_pose() == SoldierPose::Swimming) {
		current_pose_ = SoldierPose::Swimming;
		return current_pose_;
	}
	if (p_time - last_change_time_ < double(time_duration_)) {
		return current_pose_;
	}
	last_change_time_ = p_time;
	if (object_forces_crouch(r_bot)) {
		current_pose_ = SoldierPose::Crouching;
		return current_pose_;
	}
	SoldierPose pose = p_incoming_fire <= fire_objects_threshold_
			? (control_threshold_ <= p_control ? normal_pose_ : danger_pose_)
			: incoming_fire_pose_;
	if (pose == SoldierPose::Lying && self->kit_type() != 1 && self->kit_type() != 3) {
		pose = SoldierPose::Crouching;
	}
	current_pose_ = pose;
	const float depth = r_bot.world() != nullptr ? r_bot.world()->water_depth(p_position) : 0.0f;
	if (0.4f < depth) {
		current_pose_ = SoldierPose::Standing;
	} else if (0.0f < depth && current_pose_ == SoldierPose::Lying) {
		current_pose_ = SoldierPose::Crouching;
	}
	return current_pose_;
}

}
