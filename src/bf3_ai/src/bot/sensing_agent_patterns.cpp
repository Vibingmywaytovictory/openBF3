// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SensingAgentSoldierPattern.cpp, SensingAgentTurretPattern.cpp,
// SensingAgentMouseFreeLookPattern.cpp and SensingAgentNullPattern.cpp @c47317b
#include "bf3/ai/bot/sensing_agent_patterns.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/aim_actions.h"
#include "bf3/ai/actionplan/conditions.h"
#include "bf3/ai/actionplan/flow_control.h"
#include "bf3/ai/actionplan/misc_actions.h"
#include "bf3/ai/actionplan/vehicle_actions.h"
#include "bf3/ai/bot/sensing_agent.h"
#include "bf3/ai/interpreter/turret_entries.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"

namespace bf3::ai {

namespace {

std::unique_ptr<BAPATriggerContinously> hold_mouse_look(int p_id, PlanBot &r_bot) {
	return std::make_unique<BAPATriggerContinously>(PlayerInputMap::MouseLook, std::make_unique<BAPConTrue>(),
			std::make_unique<BAPConFalse>(), std::make_unique<BAPConFalse>(), kMouseLookControls, p_id,
			r_bot.game_time(), 0.0);
}

}

std::unique_ptr<BAPStatement> SensingAgentPattern::keep_or_drop(SensingAgent &r_agent) const {
	if (const BAPStatement *const previous = r_agent.plan()) {
		if (previous->pattern_id() == id_) {
			return r_agent.release_plan();
		}
		r_agent.drop_plan();
	}
	r_agent.bap_context().clear();
	return nullptr;
}

// WHY: the pin's control info forwards each getter to its object; here it hands out the object's controls, which a
// host object may lack.
const AiObjectControlInfo *SensingAgentPattern::current_controls(PlanBot &r_bot) {
	const Information *const equipment = plan_information(r_bot, r_bot.current_equipment());
	const IPIControlInfo *const control = equipment != nullptr ? equipment->control_info() : nullptr;
	return control != nullptr ? control->controls() : nullptr;
}

std::unique_ptr<BAPStatement> SensingAgentTurretPattern::create_plan(
		SensingAgent &r_agent, PlanBot &r_bot, const Vec3 &p_direction) {
	if (std::unique_ptr<BAPStatement> kept = keep_or_drop(r_agent)) {
		return kept;
	}
	const AiObjectControlInfo *const control = current_controls(r_bot);
	if (control == nullptr) {
		return nullptr;
	}
	return std::make_unique<BAPALookInDir>(
			p_direction, kSensingLookTolerance, std::make_unique<BAPConFalse>(), control->look_controls(), id());
}

std::unique_ptr<BAPStatement> SensingAgentTurretPattern::create_plan(
		SensingAgent &r_agent, PlanBot &r_bot, uint32_t p_target) {
	if (std::unique_ptr<BAPStatement> kept = keep_or_drop(r_agent)) {
		return kept;
	}
	const AiObjectControlInfo *const control = current_controls(r_bot);
	if (control == nullptr) {
		return nullptr;
	}
	return std::make_unique<BAPALookAtObject>(r_bot, p_target, kSensingLookTolerance, std::make_unique<BAPConFalse>(),
			control->look_controls(), id(), nullptr, 0.0f);
}

std::unique_ptr<BAPStatement> SensingAgentMouseFreeLookPattern::create_plan(
		SensingAgent &r_agent, PlanBot &r_bot, const Vec3 &p_direction) {
	if (std::unique_ptr<BAPStatement> kept = keep_or_drop(r_agent)) {
		return kept;
	}
	const AiObjectControlInfo *const control = current_controls(r_bot);
	if (control == nullptr) {
		return nullptr;
	}
	auto parallel = std::make_unique<BAPCombinerParallel>(id(), true, false);
	parallel->add_statement(hold_mouse_look(id(), r_bot));
	parallel->add_statement(std::make_unique<BAPALookInDir>(
			p_direction, kSensingLookTolerance, std::make_unique<BAPConFalse>(), control->look_controls(), id()));
	return parallel;
}

std::unique_ptr<BAPStatement> SensingAgentMouseFreeLookPattern::create_plan(
		SensingAgent &r_agent, PlanBot &r_bot, uint32_t p_target) {
	if (std::unique_ptr<BAPStatement> kept = keep_or_drop(r_agent)) {
		return kept;
	}
	const AiObjectControlInfo *const control = current_controls(r_bot);
	if (control == nullptr) {
		return nullptr;
	}
	auto parallel = std::make_unique<BAPCombinerParallel>(id(), true, false);
	parallel->add_statement(hold_mouse_look(id(), r_bot));
	parallel->add_statement(std::make_unique<BAPALookAtObject>(r_bot, p_target, kSensingLookTolerance,
			std::make_unique<BAPConFalse>(), control->look_controls(), id(), nullptr, 0.0f));
	return parallel;
}

// WHY: both of the pin's createPlan overloads hand initPlan no plan, so its arm that keeps or drops one never runs.
bool SensingAgentSoldierPattern::init_plan(
		SensingAgent &r_agent, PlanBot &r_bot, const AiObjectControlInfo *&r_control) const {
	r_agent.bap_context().clear();
	r_control = current_controls(r_bot);
	return r_control != nullptr;
}

std::unique_ptr<BAPStatement> SensingAgentSoldierPattern::end_plan(std::unique_ptr<BAPALook> p_look) const {
	auto parallel = std::make_unique<BAPCombinerParallel>(id(), true, false);
	parallel->add_statement(std::move(p_look));
	parallel->add_statement(std::make_unique<BAPAMergeSoldierInputs>(id()));
	return parallel;
}

std::unique_ptr<BAPStatement> SensingAgentSoldierPattern::create_plan(
		SensingAgent &r_agent, PlanBot &r_bot, const Vec3 &p_direction) {
	const AiObjectControlInfo *control = nullptr;
	if (!init_plan(r_agent, r_bot, control)) {
		return nullptr;
	}
	return end_plan(std::make_unique<BAPALookInDir>(
			p_direction, 0.0f, std::make_unique<BAPConFalse>(), control->look_controls(), id()));
}

std::unique_ptr<BAPStatement> SensingAgentSoldierPattern::create_plan(
		SensingAgent &r_agent, PlanBot &r_bot, uint32_t p_target) {
	const AiObjectControlInfo *control = nullptr;
	if (!init_plan(r_agent, r_bot, control)) {
		return nullptr;
	}
	return end_plan(std::make_unique<BAPALookAtObject>(
			r_bot, p_target, 0.0f, std::make_unique<BAPConFalse>(), control->look_controls(), id(), nullptr, 0.0f));
}

std::unique_ptr<BAPStatement> SensingAgentNullPattern::create_plan(SensingAgent &r_agent, PlanBot &, const Vec3 &) {
	if (std::unique_ptr<BAPStatement> kept = keep_or_drop(r_agent)) {
		return kept;
	}
	return std::make_unique<BAPAResetControls>(false, true, false, id());
}

std::unique_ptr<BAPStatement> SensingAgentNullPattern::create_plan(SensingAgent &r_agent, PlanBot &, uint32_t) {
	if (std::unique_ptr<BAPStatement> kept = keep_or_drop(r_agent)) {
		return kept;
	}
	return std::make_unique<BAPAResetControls>(false, true, false, id());
}

SensingAgentPattern *SensingAgentPatterns::pattern(int p_equipment_type) const {
	const auto found = by_equipment_.find(p_equipment_type);
	return found != by_equipment_.end() ? found->second : nullptr;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SensingAgent.cpp @c47317b (reset: the mapped patterns, in the map's
// equipment order, each take the running index).
void SensingAgentPatterns::reset_ids() {
	int index = 0;
	for (const auto &[equipment, pattern] : by_equipment_) {
		pattern->reset(index++);
	}
}

}
