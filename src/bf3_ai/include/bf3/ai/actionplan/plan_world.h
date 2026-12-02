// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SensedObject.h (the sensed record's flags and points), AIBot/BotMain.h
// (the fire correction and the attack time stamps) and AIInterface/BFKnowledge/IAIObject.h @c47317b
#pragma once

#include "bf3/ai/knowledge/ai_object.h"

#include <cstdint>
#include <vector>

namespace bf3::ai {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPConObjectVisible.cpp and BAPConObjectLineOfFire.cpp
// @c47317b (flag 2 visible, 8 sensed indirectly, 0x40 seen through a transparent object).
inline constexpr uint32_t kSensedVisible = 2u;
inline constexpr uint32_t kSensedIndirect = 8u;
inline constexpr uint32_t kSensedThroughTransparent = 0x40u;

struct PlanSensed {
	uint32_t flags = 0;
	Vec3 seen_position{};
	Vec3 last_seen_position{};
	Vec3 last_position{};
	double last_seen_time = 0.0;
	double last_position_time = 0.0;
};

struct PlanFireState {
	Vec3 correction{};
	bool correction_shot_out = false;
	Vec3 correction_aim{};
	Vec3 correction_predicted{};
	double failed_static_attack = -1000.0;
	double failed_static_sky_attack = -1000.0;
	double failed_splash_damage_attack = -1000.0;
	double friends_in_line_of_fire = 0.0;
	double had_precision = -1000.0;
	bool wants_to_simulate_artillery = false;
	bool simulating_artillery = false;
	bool use_static_attack = false;
};

class PlanWorld {
public:
	virtual ~PlanWorld() = default;
	virtual float gravity() const = 0;
	virtual bool inside_combat_area(int p_player_id) const = 0;
	virtual bool collide_line(const Vec3 &p_from, const Vec3 &p_to, const AiObject *p_ignore, Vec3 &r_hit) const = 0;
	virtual void side_equipment(int p_side, std::vector<uint32_t> &r_out) const = 0;
	virtual bool vehicle_occupied(uint32_t p_handle, int p_side) const = 0;
	virtual bool is_valid_position(int p_vehicle, int p_equipment, const Vec3 &p_position) const = 0;
	virtual bool player_has_soldier(int p_player_id) const = 0;
	virtual float water_depth(const Vec3 &p_position) const = 0;
	virtual float terrain_height(float p_x, float p_z) const = 0;
};

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SensingAgent.h @c47317b (the calls the plan statements make on it).
class PlanSensing {
public:
	virtual ~PlanSensing() = default;
	virtual void forget_object(uint32_t p_handle) = 0;
	virtual void set_override(bool p_override) = 0;
	virtual void insert_plan_target(float p_weight, uint32_t p_target, bool p_flag) = 0;
	virtual void insert_plan_direction(float p_weight, const Vec3 &p_direction, bool p_flag) = 0;
	virtual Vec2 move_direction() const = 0;
	virtual uint32_t sprint_focus_target() const = 0;
	virtual Vec3 sprint_focus() const = 0;
	virtual void notify(uint32_t p_handle, int p_amount) = 0;
	virtual void set_sprint_focus(const Vec3 &, uint32_t) {}
};

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotNavigation.h and AIInterface/BFKnowledge/IAIPathfinding.h @c47317b
// (the calls the move statements and InfanteryControl make on them).
class PlanNavigation {
public:
	virtual ~PlanNavigation() = default;
	virtual bool init_pathfinding(const Vec3 &p_goal, float p_min_distance, float p_max_distance) = 0;
	virtual bool update_path(Vec2 &r_point, bool &r_point_reached, bool &r_done) = 0;
	virtual Vec3 goal() const = 0;
	virtual bool search_active() const = 0;
	virtual void clear_progress() = 0;
	virtual bool second_point(Vec2 &r_point) const = 0;
	virtual bool largest_angle_diff(float &r_angle) const = 0;
	virtual float target_distance() const = 0;
	virtual bool is_stuck() const = 0;
	virtual Vec2 first_point_beyond(const Vec2 &p_from, float p_distance) const = 0;
	virtual const std::vector<uint32_t> &obstacles() const = 0;
	virtual Vec3 trace(const Vec3 &p_from, const Vec3 &p_to) const = 0;
};

class PlanTriggerable {
public:
	virtual ~PlanTriggerable() = default;
	virtual bool active() const = 0;
	// STAND-IN: a triggerable that does not answer has a zero template radius, an identity transform and sits at
	// the origin. Settle: the BF3 object a bot can trigger, once one is mapped.
	virtual float template_radius() const { return 0.0f; }
	virtual Transform absolute_transformation() const { return {}; }
	virtual Vec3 absolute_position() const { return {}; }
};

}
