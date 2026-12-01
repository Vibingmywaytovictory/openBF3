// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ BAPAAimAt, BAPAAimAtObject, BAPAAimAtPoint, BAPAAimAt3d,
// BAPAAimAtObject3d, BAPAAimAtPoint3d and the BAPALook family .cpp @c47317b
#include "bf3/ai/actionplan/aim_actions.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"

#include "bf3/core/math.h"

namespace bf3::ai {

namespace {

namespace vec = core::vec;

// STAND-IN: a plan bot without a world aims with no gravity. Settle: none needed while every plan bot has a world.
float gravity_of(const PlanBot &p_bot) {
	return p_bot.world() != nullptr ? p_bot.world()->gravity() : 0.0f;
}

void load_aimer(Aimer &r_aimer, const AimShot &p_shot, const PlanBot &p_bot) {
	r_aimer.drag = p_shot.drag;
	r_aimer.speed = p_shot.speed;
	r_aimer.gravity = float(double(gravity_of(p_bot)) * double(p_shot.gravity_modifier));
}

Vec3 sensed_point(const Information &p_target, const PlanSensed &p_sensed) {
	return p_target.ai_object()->transformation().transform_point(p_sensed.seen_position);
}

Vec3 target_velocity(const Information &p_target, const PlanBot &p_bot) {
	const IPIMobile *mobile = p_target.mobile();
	if (mobile == nullptr && !p_target.is_primary()) {
		if (const Information *primary = plan_information(p_bot, p_target.primary_object(p_bot.side()))) {
			mobile = primary->mobile();
		}
	}
	return mobile != nullptr ? mobile->speed() : Vec3{};
}

}

BAPAAimAt::BAPAAimAt(std::unique_ptr<BAPCondition> p_end_condition, const Vec3 &p_offset, uint64_t p_controls,
		int p_pattern_id, const BAPVariable<bool> *p_override_valid, const BAPVariable<Vec3> *p_override_aim) :
		BAPAction(p_pattern_id, p_controls), end_condition_(std::move(p_end_condition)), offset_(p_offset),
		override_valid_(p_override_valid), override_aim_(p_override_aim) {}

bool BAPAAimAt::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	r_ok = false;
	r_finished = true;
	return false;
}

bool BAPAAimAt::last_aim_vec(Vec3 &r_out) const {
	if (valid_) {
		r_out = last_aim_;
	}
	return valid_;
}

bool BAPAAimAt::predicted_position(Vec3 &r_out) const {
	if (valid_) {
		r_out = predicted_;
	}
	return valid_;
}

bool BAPAAimAt::impact_time(double &r_out) const {
	if (valid_) {
		r_out = impact_time_;
	}
	return valid_;
}

bool BAPAAimAt::impact_position(Vec3 &r_out, double p_time) const {
	const bool result = aimer_.impact_position(r_out, aimer_transform_.forward, float(p_time));
	r_out = vec::add(aimer_transform_.trans, r_out);
	return result;
}

float BAPAAimAt::average_pitch_angle() const {
	double sum = 0.0;
	for (const float error : pitch_errors) {
		sum += error;
	}
	return float(sum * double(0.1f));
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAAimAt.cpp @c47317b (correctAim zeroes the bot's fire
// correction and hands it back).
Vec3 BAPAAimAt::correct_aim(PlanBot &r_bot) {
	PlanFireState *const state = r_bot.fire_state();
	if (state == nullptr) {
		return {};
	}
	state->correction = {};
	return state->correction;
}

bool BAPAAimAt::solve(const AimShot &p_shot, const Vec3 &p_relative, const Vec3 &p_target_velocity,
		const Vec3 &p_correction, double p_now, PlanBot &r_bot) {
	aimer_transform_ = p_shot.origin;
	load_aimer(aimer_, p_shot, r_bot);
	aimer_.set_target_data(p_relative, p_target_velocity, p_shot.own_speed, p_now);
	valid_ = aimer_.firing_direction(p_now, p_shot.accuracy, p_shot.high_arc, last_aim_, predicted_, &impact_time_);
	predicted_ = vec::sub(vec::add(aimer_transform_.trans, predicted_), p_correction);
	return valid_;
}

BAPAAimAtObject::BAPAAimAtObject(PlanBot &r_bot, uint32_t p_target, const Vec3 &p_offset,
		std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id, bool p_use_center,
		const BAPVariable<bool> *p_override_valid, const BAPVariable<Vec3> *p_override_aim) :
		BAPAAimAt(std::move(p_end_condition), p_offset, p_controls, p_pattern_id, p_override_valid, p_override_aim),
		bot_(r_bot), target_(p_target), use_center_(p_use_center) {}

bool BAPAAimAtObject::aim_vec(const AimShot &p_shot, Vec3 &r_direction, PlanBot &r_bot) {
	if (override_valid_ != nullptr && override_aim_ != nullptr) {
		r_direction = override_aim_->value;
		last_aim_ = r_direction;
		valid_ = override_valid_->value;
		return valid_;
	}
	const Vec3 correction = correct_aim(r_bot);
	const Information *const target = plan_information(bot_, target_);
	if (target == nullptr) {
		return false;
	}
	Vec3 point{};
	if (const PlanSensed *sensed = bot_.sensed_object(target_)) {
		point = sensed_point(*target, *sensed);
	} else if (use_center_) {
		point = target->position();
	} else {
		return false;
	}
	const Vec3 relative = vec::add(vec::add(vec::sub(point, p_shot.origin.trans), offset_), correction);
	const bool ok = solve(p_shot, relative, target_velocity(*target, bot_), correction, bot_.game_time(), r_bot);
	r_direction = last_aim_;
	return ok;
}

bool BAPAAimAtObject::vector_to_target(const Vec3 &p_from, Vec3 &r_out) const {
	const Information *const target = plan_information(bot_, target_);
	if (target != nullptr) {
		r_out = vec::sub(target->position(), p_from);
	}
	return target != nullptr;
}

BAPAAimAtPoint::BAPAAimAtPoint(PlanBot &r_bot, const BAPVariable<Vec3> &p_point, const Vec3 &p_offset,
		std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id,
		const BAPVariable<bool> *p_override_valid, const BAPVariable<Vec3> *p_override_aim) :
		BAPAAimAt(std::move(p_end_condition), p_offset, p_controls, p_pattern_id, p_override_valid, p_override_aim),
		bot_(r_bot), point_(p_point) {}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAAimAtPoint.cpp @c47317b (no override variables are read and
// the point rests).
bool BAPAAimAtPoint::aim_vec(const AimShot &p_shot, Vec3 &r_direction, PlanBot &r_bot) {
	const Vec3 correction = correct_aim(r_bot);
	const Vec3 relative = vec::add(vec::add(vec::sub(point_.value, p_shot.origin.trans), offset_), correction);
	const bool ok = solve(p_shot, relative, {}, correction, bot_.game_time(), r_bot);
	r_direction = last_aim_;
	return ok;
}

bool BAPAAimAtPoint::vector_to_target(const Vec3 &p_from, Vec3 &r_out) const {
	r_out = vec::sub(point_.value, p_from);
	return true;
}

BAPAAimAt3d::BAPAAimAt3d(std::unique_ptr<BAPCondition> p_condition, const Vec3 &p_offset, uint64_t p_controls,
		int p_pattern_id, float p_first_limit, float p_second_limit) :
		BAPAction(p_pattern_id, p_controls), condition_(std::move(p_condition)), offset_(p_offset),
		first_limit_(p_first_limit), second_limit_(p_second_limit) {}

bool BAPAAimAt3d::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	r_ok = false;
	r_finished = true;
	return false;
}

bool BAPAAimAt3d::last_aim_vec(Vec3 &r_out) const {
	r_out = last_aim_;
	return valid_;
}

bool BAPAAimAt3d::predicted_position(Vec3 &r_out) const {
	r_out = predicted_;
	return valid_;
}

bool BAPAAimAt3d::impact_time(double &r_out) const {
	r_out = impact_time_;
	return valid_;
}

bool BAPAAimAt3d::impact_position(Vec3 &r_out, double p_time) const {
	const bool result = aimer_.impact_position(r_out, aimer_transform_.forward, float(p_time));
	r_out = vec::add(r_out, aimer_transform_.trans);
	return result;
}

bool BAPAAimAt3d::nearest_impact_position(Vec3 &r_out, double &r_time) const {
	const bool result = aimer_.nearest_impact_point(aimer_transform_.forward, r_out, r_time);
	r_out = vec::add(r_out, aimer_transform_.trans);
	return result;
}

void BAPAAimAt3d::predicted_position(double p_time, double p_now, Vec3 &r_out) const {
	aimer_.predicted_target_position(p_now + p_time, r_out);
	r_out = vec::add(r_out, aimer_transform_.trans);
}

BAPAAimAtObject3d::BAPAAimAtObject3d(PlanBot &r_bot, uint32_t p_target, const Vec3 &p_offset,
		std::unique_ptr<BAPCondition> p_condition, uint64_t p_controls, int p_pattern_id, float p_first_limit,
		float p_second_limit) :
		BAPAAimAt3d(std::move(p_condition), p_offset, p_controls, p_pattern_id, p_first_limit, p_second_limit),
		bot_(r_bot), target_(p_target) {}

bool BAPAAimAtObject3d::vector_to_target(const Vec3 &p_from, Vec3 &r_out) const {
	const Information *const target = plan_information(bot_, target_);
	if (target != nullptr) {
		r_out = vec::sub(target->position(), p_from);
	}
	return target != nullptr;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAAimAtObject3d.cpp @c47317b (a projectile at most 0.1 m/s
// from a shooter at rest is refused; the offset is not added).
bool BAPAAimAtObject3d::aim_vec(const AimShot &p_shot, Vec3 &r_direction) {
	if (p_shot.speed <= 0.1f && vec::dot(p_shot.own_speed, p_shot.own_speed) <= 0.01f) {
		return false;
	}
	const Information *const target = plan_information(bot_, target_);
	if (target == nullptr) {
		return false;
	}
	aimer_transform_ = p_shot.origin;
	aimer_.drag = p_shot.drag;
	aimer_.speed = p_shot.speed;
	aimer_.gravity = gravity_of(bot_) * p_shot.gravity_modifier;
	const PlanSensed *const sensed = bot_.sensed_object(target_);
	const Vec3 point = sensed != nullptr ? sensed_point(*target, *sensed) : target->position();
	const double now = bot_.game_time();
	aimer_.set_target_data(
			vec::sub(point, aimer_transform_.trans), target_velocity(*target, bot_), p_shot.own_speed, now);
	valid_ = aimer_.firing_direction(now, p_shot.accuracy, p_shot.high_arc, r_direction, predicted_, &impact_time_);
	last_aim_ = r_direction;
	predicted_ = vec::add(aimer_transform_.trans, predicted_);
	return valid_;
}

BAPAAimAtPoint3d::BAPAAimAtPoint3d(PlanBot &r_bot, const Vec3 &p_point, const Vec3 &p_offset,
		std::unique_ptr<BAPCondition> p_condition, uint64_t p_controls, int p_pattern_id, float p_first_limit,
		float p_second_limit) :
		BAPAAimAt3d(std::move(p_condition), p_offset, p_controls, p_pattern_id, p_first_limit, p_second_limit),
		bot_(r_bot), point_(vec::add(p_offset, p_point)) {}

bool BAPAAimAtPoint3d::vector_to_target(const Vec3 &p_from, Vec3 &r_out) const {
	r_out = vec::sub(point_, p_from);
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAAimAtPoint3d.cpp @c47317b (the offset is added once more,
// and the prediction is offset by the stored transform, which this aim never updates).
bool BAPAAimAtPoint3d::aim_vec(const AimShot &p_shot, Vec3 &r_direction) {
	aimer_.drag = p_shot.drag;
	aimer_.speed = p_shot.speed;
	aimer_.gravity = gravity_of(bot_) * p_shot.gravity_modifier;
	const Vec3 relative = vec::add(vec::sub(point_, p_shot.origin.trans), offset_);
	const double now = bot_.game_time();
	aimer_.set_target_data(relative, {}, p_shot.own_speed, now);
	valid_ = aimer_.firing_direction(now, p_shot.accuracy, p_shot.high_arc, last_aim_, predicted_, &impact_time_);
	r_direction = last_aim_;
	predicted_ = vec::add(aimer_transform_.trans, predicted_);
	return valid_;
}

bool BAPALook::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	r_ok = false;
	r_finished = true;
	return false;
}

Vec3 BAPALookAhead::look_direction(bool &r_ok) {
	const Information *const equipment = plan_information(bot_, equipment_);
	r_ok = equipment != nullptr;
	return r_ok ? equipment->facing() : Vec3{};
}

// STAND-IN: an equipment without control info looks from its position, where the pin reads its camera unguarded.
// Settle: none needed while every looking equipment carries control info.
Vec3 BAPALookAtObject::look_direction(bool &r_ok) {
	const Information *const self = plan_information(bot_, bot_.current_equipment());
	const Information *const target = plan_information(bot_, target_);
	r_ok = target != nullptr && self != nullptr;
	if (!r_ok) {
		return { 1.0f, 0.0f, 0.0f };
	}
	const IPIControlInfo *const control = self->control_info();
	const Vec3 camera = control != nullptr && control->controls() != nullptr
			? control->controls()->camera_transformation().trans
			: self->position();
	const Vec3 p = target_position_ != nullptr ? target_position_->value : target->position();
	Vec3 direction{ p.x - camera.x, (height_offset_ + p.y) - camera.y, p.z - camera.z };
	normalize(direction);
	return direction;
}

Vec3 BAPALookAtPoint::look_direction(bool &r_ok) {
	const Information *const self = plan_information(bot_, bot_.current_equipment());
	r_ok = self != nullptr;
	if (!r_ok) {
		return {};
	}
	Vec3 direction = vec::sub(point_, self->position());
	normalize(direction);
	return direction;
}

}
