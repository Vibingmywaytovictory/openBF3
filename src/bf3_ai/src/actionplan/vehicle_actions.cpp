// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ BAPATurn, BAPATurnTowardsDirection, BAPATurnTowardsObject,
// BAPARoll3d and BAPAResetControls .cpp @c47317b
#include "bf3/ai/actionplan/vehicle_actions.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"

#include "bf3/core/math.h"

namespace bf3::ai {

bool BAPATurn::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	r_ok = false;
	r_finished = true;
	return false;
}

Vec3 BAPATurnTowardsObject::direction(bool &r_ok) {
	const Information *const target = plan_information(bot_, target_);
	const Information *const self = target != nullptr ? plan_information(bot_, bot_.current_equipment()) : nullptr;
	r_ok = self != nullptr;
	if (!r_ok) {
		return { 1.0f, 0.0f, 0.0f };
	}
	return core::vec::sub(target->position(), self->position());
}

// STAND-IN: a bot without equipment information keeps a zeroed roll state, where the pin reads it unguarded.
// Settle: none needed while every plane bot carries its equipment.
BAPARoll3d::BAPARoll3d(PlanBot &r_bot, int p_direction, float p_roll, float p_max_speed,
		std::unique_ptr<BAPCondition> p_break_condition, uint64_t p_controls, int p_pattern_id) :
		BAPAction(p_pattern_id, p_controls), max_speed_(p_max_speed), roll_(p_roll), direction_(p_direction),
		break_condition_(std::move(p_break_condition)) {
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	if (self == nullptr) {
		return;
	}
	const Vec3 facing = self->facing();
	Vec2 flat{ facing.x, facing.z };
	normalize(flat);
	flat_facing_ = { flat.x, 0.0f, flat.y };
	start_up_ = self->transformation().up;
	last_up = start_up_;
	initial_altitude_ = self->mobile() != nullptr ? self->altitude(self->mobile()->speed()) : self->altitude();
}

bool BAPARoll3d::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	r_ok = false;
	r_finished = true;
	return false;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAResetControls.cpp @c47317b (the one-input form's controls
// are the 32-bit shift by the input's low five bits, sign-extended).
BAPAResetControls::BAPAResetControls(PlayerInputMap p_input, int p_pattern_id) :
		BAPAction(p_pattern_id, uint64_t(int64_t(int32_t(uint32_t(1) << (unsigned(p_input) & 31u))))), input_(p_input) {
}

bool BAPAResetControls::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	r_ok = true;
	r_finished = true;
	return true;
}

}
