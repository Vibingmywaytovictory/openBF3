// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBTriggerable.h and AIBotBehaviourPattern/BBPTriggerable.h
// @c47317b
#pragma once

#include "bf3/ai/behaviour/patterns.h"

#include <map>
#include <memory>
#include <string>

namespace bf3::ai {

class PlanTriggerable;

class BBPTriggerable final : public BBPPattern {
public:
	explicit BBPTriggerable(int p_pattern_id) : pattern_id_(p_pattern_id) {}

	std::unique_ptr<BAPStatement> create_plan(PatternBot &r_bot) override;
	void init(PatternBot &r_bot, const PlanTriggerable *p_triggerable);
	int pattern_id() const { return pattern_id_; }
	const PlanTriggerable *triggerable() const { return triggerable_; }

private:
	int pattern_id_ = 0;
	const PlanTriggerable *triggerable_ = nullptr;
};

class BBTriggerable final : public PatternBehaviour {
public:
	BBTriggerable(uint8_t p_index, uint8_t p_queue, std::unique_ptr<BBPTriggerable> p_pattern, const UrgeCurve *p_curve,
			const float *p_modifiers) :
			PatternBehaviour(p_index, p_queue, std::move(p_pattern), p_curve, p_modifiers) {}

	float calculate_urgency(PatternBot &r_bot, bool p_recalculate, float p_modifier) override;
	bool is_applicable(const Information *p_information, const PatternBot &p_bot) const override;
	void un_initialise(const PatternBot &p_bot);

	// WHY: BF2 keeps this map static and shared by every BBTriggerable; nothing in the reconstruction writes it.
	static std::map<uint32_t, const PlanTriggerable *> triggerables;
};

std::unique_ptr<BBTriggerable> create_triggerable(
		int p_behaviour_id, const std::string &p_pattern, int p_mode, const UrgeCurve *p_curve, const float *p_weights);

}
