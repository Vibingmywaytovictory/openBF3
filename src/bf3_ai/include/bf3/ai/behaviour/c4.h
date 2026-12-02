// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBC4.h and AIBotBehaviourPattern/BBPC4.h @c47317b
#pragma once

#include "bf3/ai/behaviour/patterns.h"

#include <memory>
#include <string>

namespace bf3::ai {

class BBPC4 final : public BBPPattern {
public:
	explicit BBPC4(int p_pattern_id) : pattern_id_(p_pattern_id) {}

	std::unique_ptr<BAPStatement> create_plan(PatternBot &r_bot) override;
	void init(uint32_t p_bot, bool p_placed, const AIStrategicObject *p_target);
	int pattern_id() const { return pattern_id_; }
	bool placed() const { return placed_; }
	const AIStrategicObject *target() const { return target_; }

private:
	int pattern_id_ = 0;
	bool placed_ = false;
	const AIStrategicObject *target_ = nullptr;
};

class BBC4 final : public PatternBehaviour {
public:
	BBC4(uint8_t p_index, uint8_t p_queue, std::unique_ptr<PlanGenerator> p_pattern, const UrgeCurve *p_curve,
			const float *p_modifiers) :
			PatternBehaviour(p_index, p_queue, std::move(p_pattern), p_curve, p_modifiers) {}

	float calculate_urgency(PatternBot &r_bot, bool p_recalculate, float p_modifier) override;
	bool is_applicable(const Information *p_information, const PatternBot &p_bot) const override;
};

std::unique_ptr<BBC4> create_c4(
		int p_behaviour_id, const std::string &p_pattern, int p_mode, const UrgeCurve *p_curve, const float *p_weights);

}
