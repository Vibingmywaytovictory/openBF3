// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviourPattern/BBPPattern.cpp and AIBotBehaviour/BotBehaviour.cpp
// @c47317b
#include "bf3/ai/behaviour/patterns.h"

#include "bf3/ai/main/bot.h"

namespace bf3::ai {

void drop_plan(PatternBot &r_bot) {
	if (r_bot.plan() != nullptr) {
		r_bot.set_plan(nullptr);
	}
}

bool keeps_plan(const PatternBot &p_bot, int p_pattern_id) {
	return p_bot.has_plan() && p_bot.plan() != nullptr && p_bot.plan()->pattern_id() == p_pattern_id;
}

PatternBehaviour::PatternBehaviour(uint8_t p_index, uint8_t p_queue, std::unique_ptr<PlanGenerator> p_pattern,
		const UrgeCurve *p_curve, const float *p_modifiers, bool p_target_changed) :
		index_(p_index), queue_(p_queue), pattern_(std::move(p_pattern)), modifiers_(p_modifiers),
		target_changed_(p_target_changed), curve_(p_curve) {}

float PatternBehaviour::urgency(Bot *p_bot) {
	return urgency_[p_bot->bot_id()];
}

float PatternBehaviour::active_urgency(Bot *p_bot) {
	return active_urgency_[p_bot->bot_id()];
}

float PatternBehaviour::update_active_urgency(Bot *p_bot) {
	return active_urgency_[p_bot->bot_id()] = urgency_[p_bot->bot_id()];
}

bool PatternBehaviour::has_changed_target(Bot *p_bot) {
	return target_changed_[p_bot->bot_id()];
}

bool PatternBehaviour::quotient_changed(Bot *p_bot, float p_low, float p_high) {
	const uint32_t id = p_bot->bot_id();
	if (active_urgency_[id] == 0.0f) {
		return urgency_[id] > 0.0f;
	}
	if (urgency_[id] == 0.0f) {
		return true;
	}
	const float quotient = urgency_[id] / active_urgency_[id];
	return p_low > quotient || quotient > p_high;
}

bool PatternBehaviour::has_changed(Bot *p_bot, float p_low, float p_high) {
	return has_changed_target(p_bot) && quotient_changed(p_bot, p_low, p_high);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BotBehaviour.cpp @c47317b (reset's 1e-4f, against the
// constructor's 1e-5f).
void PatternBehaviour::reset(Bot *p_bot) {
	const uint32_t id = p_bot->bot_id();
	if (pattern_ != nullptr) {
		pattern_->un_init(id);
	}
	urgency_[id] = 0.0f;
	active_urgency_[id] = 1e-4f;
	target_changed_[id] = true;
	targets_[id] = kNoHandle;
}

BAPStatement *PatternBehaviour::generate_plan(PatternBot &r_bot) {
	if (r_bot.plan_lock()) {
		return r_bot.plan();
	}
	if (!pattern_->is_initiated(r_bot.bot_id())) {
		drop_plan(r_bot);
		return nullptr;
	}
	std::unique_ptr<BAPStatement> fresh = pattern_->create_plan(r_bot);
	if (fresh != nullptr) {
		const bool replaced = r_bot.plan() != nullptr;
		r_bot.set_plan(std::move(fresh));
		if (replaced) {
			r_bot.set_sensed_new_object();
		}
	}
	return r_bot.plan();
}

}
