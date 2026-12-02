// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBMoveToFixed.cpp and Main/BotBehaviourManager.cpp
// (BBCreateFunctionMoveToFixed) @c47317b
#include "bf3/ai/behaviour/move_to_fixed.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/bot/waypoints.h"
#include "bf3/ai/knowledge/information.h"

namespace bf3::ai {

namespace {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBMoveToFixed.cpp @c47317b (the waypoint goal is told to the
// sensing agent at weight 0.5).
constexpr float kGoalWeight = 0.5f;

}

// STAND-IN: a bot without equipment or waypoints scores 0, where the pin reads both unguarded. Settle: none needed
// while every bot carries its waypoint list.
float BBMoveToFixed::calculate_urgency(PatternBot &r_bot, bool p_recalculate, float) {
	const uint32_t id = r_bot.bot_id();
	if (!p_recalculate) {
		target_changed_[id] = false;
		r_bot.add_to_move_inclination(move_urgency_[id]);
		return 0.0f;
	}
	const Information *const equipment = plan_information(r_bot, r_bot.current_equipment());
	WaypointList *const waypoints = r_bot.waypoints();
	if (equipment == nullptr || waypoints == nullptr) {
		move_urgency_[id] = 0.0f;
		target_changed_[id] = false;
		return 0.0f;
	}
	move_urgency_[id] = waypoints->urgency(equipment->position(), r_bot.waypoint_bot());
	if (r_bot.is_ordered_behaviour(index_) && r_bot.is_taking_orders()) {
		move_urgency_[id] = move_urgency_[id] * r_bot.memory_order_weight();
	}
	if (0.0f < move_urgency_[id]) {
		target_changed_[id] = waypoints->changed();
		r_bot.add_to_move_inclination(move_urgency_[id]);
		Vec3 goal{};
		if (waypoints->goal_point(goal)) {
			r_bot.insert_behaviour_information(kGoalWeight, goal, index_);
		}
	} else {
		target_changed_[id] = false;
	}
	return 0.0f;
}

std::unique_ptr<BBMoveToFixed> create_move_to_fixed(int p_behaviour_id, int p_mode) {
	return std::make_unique<BBMoveToFixed>(uint8_t(p_behaviour_id), uint8_t(p_mode));
}

}
