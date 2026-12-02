// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBRunOverSoldier.h and
// AIBotBehaviourPattern/BBPRunOverSoldier.h @c47317b
#pragma once

#include "bf3/ai/behaviour/patterns.h"

#include <memory>
#include <string>

namespace bf3::ai {

class BBPRunOverSoldier final : public BBPPattern {
public:
	explicit BBPRunOverSoldier(int p_pattern_id) : pattern_id_(p_pattern_id) {}

	std::unique_ptr<BAPStatement> create_plan(PatternBot &r_bot) override;
	void init(uint32_t p_bot, uint32_t p_target);
	int pattern_id() const { return pattern_id_; }
	uint32_t target(uint32_t p_bot) const { return target_.at(p_bot); }

private:
	int pattern_id_ = 0;
	// STAND-IN: a target never written reads kNoHandle, where the pin leaves the array uninitialised. Settle: none
	// possible, the pin's value there is indeterminate.
	PerBot<uint32_t> target_{ kNoHandle };
};

class BBRunOverSoldier final : public PatternBehaviour {
public:
	BBRunOverSoldier(uint8_t p_index, uint8_t p_queue, std::unique_ptr<BBPRunOverSoldier> p_pattern,
			const UrgeCurve *p_curve, const float *p_modifiers) :
			PatternBehaviour(p_index, p_queue, std::move(p_pattern), p_curve, p_modifiers) {}

	float calculate_urgency(PatternBot &r_bot, bool p_recalculate, float p_modifier) override;
	bool is_applicable(const Information *p_information, const PatternBot &p_bot) const override;
};

std::unique_ptr<BBRunOverSoldier> create_run_over_soldier(
		int p_behaviour_id, const std::string &p_pattern, int p_mode, const UrgeCurve *p_curve, const float *p_weights);

}
