// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBSuicide.h and AIBotBehaviourPattern/BBPSuicide.h @c47317b
#pragma once

#include "bf3/ai/behaviour/patterns.h"

#include <memory>
#include <string>

namespace bf3::ai {

class BBPSuicide final : public BBPPattern {
public:
	explicit BBPSuicide(int p_pattern_id) : pattern_id_(p_pattern_id) {}

	std::unique_ptr<BAPStatement> create_plan(PatternBot &r_bot) override;
	void init(uint32_t p_bot) { initiated_[p_bot] = true; }
	int pattern_id() const { return pattern_id_; }

private:
	int pattern_id_ = 0;
};

class BBSuicide final : public PatternBehaviour {
public:
	BBSuicide(uint8_t p_index, uint8_t p_queue, std::unique_ptr<BBPSuicide> p_pattern, const UrgeCurve *p_curve,
			const float *p_modifiers);

	float calculate_urgency(PatternBot &r_bot, bool p_recalculate, float p_modifier) override;
};

std::unique_ptr<BBSuicide> create_suicide(
		int p_behaviour_id, const std::string &p_pattern, int p_mode, const UrgeCurve *p_curve, const float *p_weights);

}
