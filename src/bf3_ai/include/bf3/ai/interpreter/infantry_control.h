// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/InfanteryControl.h @c47317b
#pragma once

#include "bf3/ai/actionplan/statement.h"

#include <cstdint>

namespace bf3::ai {

class Information;

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/InfanteryControl.cpp @c47317b (the 99999 no-obstacle mark,
// the 2 m height band, the 15 m side traces and the 4 m, 10 m and 1.3 growth of a damaged obstacle).
inline constexpr float kNoObstacleAlong = 99999.0f;
inline constexpr float kObstacleHeightBand = 2.0f;
inline constexpr float kObstacleSideTrace = 15.0f;

struct InfantryObstacle {
	uint32_t handle = kNoHandle;
	Vec2 avoid_point{};
	float avoid_offset = 0.0f;
	Vec2 position{};
	float radius = 0.0f;
	bool damaged = false;
};

void remove_zoom(PlanBot &r_bot);
void infantery_control_throttle(PlanBot &r_bot, PlanInput &r_input, float p_max_speed, bool p_sprint);
bool infantery_pose(PlanInput &r_input, SoldierPose p_current, SoldierPose p_wanted);
bool needs_update(const PlanBot &p_bot, const Vec2 &p_point, uint32_t p_handle, float p_radius);
bool update_infantry_move_to_pos_with_obstacles(PlanBot &r_bot, const Vec2 &p_target, uint32_t p_target_handle,
		InfantryObstacle &r_obstacle, const Information *p_ignored, bool p_include_ignored);
Vec2 heading_normal(const Vec2 &p_heading);

}
