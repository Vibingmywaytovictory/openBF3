// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBMoveToFixed.h @c47317b
#pragma once

#include "bf3/ai/behaviour/patterns.h"

#include <memory>

namespace bf3::ai {

class BBMoveToFixed final : public PatternBehaviour {
public:
	BBMoveToFixed(uint8_t p_index, uint8_t p_queue) : PatternBehaviour(p_index, p_queue, nullptr, nullptr, nullptr) {}

	float calculate_urgency(PatternBot &r_bot, bool p_recalculate, float p_modifier) override;
	float move_urgency(uint32_t p_bot) const { return move_urgency_.at(p_bot); }

private:
	PerBot<float> move_urgency_{ 0.0f };
};

std::unique_ptr<BBMoveToFixed> create_move_to_fixed(int p_behaviour_id, int p_mode);

}
