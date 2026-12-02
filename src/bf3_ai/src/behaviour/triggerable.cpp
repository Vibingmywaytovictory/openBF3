// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBTriggerable.cpp, AIBotBehaviourPattern/BBPTriggerable.cpp and
// Main/BotBehaviourManager.cpp (BBCreateFunctionTriggerable) @c47317b
#include "bf3/ai/behaviour/triggerable.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/conditions.h"
#include "bf3/ai/actionplan/control_wrappers.h"
#include "bf3/ai/actionplan/infantry_actions.h"
#include "bf3/ai/actionplan/move_actions.h"
#include "bf3/ai/actionplan/world_conditions.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"

namespace bf3::ai {

namespace {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviourPattern/BBPTriggerable.cpp @c47317b (the approach: 2 m ahead of
// the triggerable along its third axis, at 5 m/s, within 0.6 of its template radius).
constexpr float kApproachAhead = 2.0f;
constexpr float kApproachSpeed = 5.0f;
constexpr float kRadiusShare = 0.6f;

// STAND-IN: BF2's input 10 (PIUse) works a triggerable; BF3 bots have no use input mapped. Settle: the BF3 soldier
// input that works an interactive object, if a BF3 level has one bots should use.
constexpr PlayerInputMap kUseInput = PlayerInputMap::Use;
constexpr uint64_t kUseControls = uint64_t(1) << unsigned(kUseInput);
static_assert(kUseControls == 0x400ull);

}

std::map<uint32_t, const PlanTriggerable *> BBTriggerable::triggerables;

std::unique_ptr<BAPStatement> BBPTriggerable::create_plan(PatternBot &r_bot) {
	if (!initiated_.at(r_bot.bot_id())) {
		r_bot.script_context().clear();
		drop_plan(r_bot);
		return nullptr;
	}
	r_bot.clear_request_action();
	if (r_bot.has_plan()) {
		if (keeps_plan(r_bot, pattern_id_)) {
			return nullptr;
		}
	} else {
		drop_plan(r_bot);
	}
	r_bot.clear_request_action();
	r_bot.script_context().clear();
	const Information *const equipment = plan_information(r_bot, r_bot.current_equipment());
	const IPIControlInfo *const control_info = equipment != nullptr ? equipment->control_info() : nullptr;
	const AiObjectControlInfo *const controls = control_info != nullptr ? control_info->controls() : nullptr;
	// STAND-IN: no triggerable, equipment or drive controls builds no plan, where the pin reads them unguarded.
	// Settle: none needed while init is given a triggerable and every soldier carries its controls.
	if (triggerable_ == nullptr || controls == nullptr) {
		return nullptr;
	}
	auto parallel = std::make_unique<BAPCombinerParallel>(pattern_id_, true, false);
	const Transform transform = triggerable_->absolute_transformation();
	Vec3 direction = transform.forward;
	normalize(direction);
	const Vec3 position = triggerable_->absolute_position();
	const Vec3 goal{ direction.x * kApproachAhead + position.x, direction.y * kApproachAhead + position.y,
		direction.z * kApproachAhead + position.z };
	// WHY: the pin builds a BAPConFalse here and passes null, so the approach has no end condition.
	parallel->add_statement(std::make_unique<BAPAMoveToFinding>(r_bot, goal, kApproachSpeed, kApproachSpeed, nullptr,
			controls->drive_controls(), pattern_id_, kRadiusShare * triggerable_->template_radius(), 0.0f));
	auto trigger = std::make_unique<BAPATrigger>(kUseInput, std::make_unique<BAPConTrue>(),
			std::make_unique<BAPConFalse>(), kUseControls, pattern_id_, r_bot.game_time(), 0.0, false);
	auto inactive = std::make_unique<BAPConNot>(std::make_unique<BAPConTriggerableActive>(*triggerable_));
	parallel->add_statement(
			std::make_unique<BAPFlowCIf>(std::move(inactive), std::move(trigger), nullptr, pattern_id_, true, false));
	auto loop = std::make_unique<BAPFlowCWhile>(std::make_unique<BAPConTrue>(), std::move(parallel), pattern_id_, true);
	return std::make_unique<BAPIWIdle>(equipment->position(), std::move(loop), pattern_id_, &r_bot);
}

void BBPTriggerable::init(PatternBot &r_bot, const PlanTriggerable *p_triggerable) {
	r_bot.invalidate_plan();
	initiated_[r_bot.bot_id()] = true;
	triggerable_ = p_triggerable;
}

float BBTriggerable::calculate_urgency(PatternBot &r_bot, bool, float) {
	urgency_[r_bot.bot_id()] = 0.0f;
	return urgency_[r_bot.bot_id()];
}

bool BBTriggerable::is_applicable(const Information *, const PatternBot &p_bot) const {
	if (!p_bot.is_alive()) {
		return false;
	}
	return p_bot.man_down();
}

void BBTriggerable::un_initialise(const PatternBot &p_bot) {
	const auto found = triggerables.find(p_bot.bot_id());
	if (found != triggerables.end()) {
		triggerables.erase(found);
	}
	pattern_->un_init(p_bot.bot_id());
}

std::unique_ptr<BBTriggerable> create_triggerable(int p_behaviour_id, const std::string &p_pattern, int p_mode,
		const UrgeCurve *p_curve, const float *p_weights) {
	return std::make_unique<BBTriggerable>(uint8_t(p_behaviour_id), uint8_t(p_mode),
			p_pattern == "BBPTriggerable" ? std::make_unique<BBPTriggerable>(p_behaviour_id) : nullptr, p_curve,
			p_weights);
}

}
