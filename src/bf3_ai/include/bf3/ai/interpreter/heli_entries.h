// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ HeliControl and the EntryHeli* .h @c47317b
#pragma once

#include "bf3/ai/interpreter/bap_interpreter.h"

namespace bf3::ai {

void heli_quicky_move_forward(PlanBot &r_bot, float p_height_difference, const Vec3 &p_rotational_speed);
bool heli_goto_height(PlanBot &r_bot, float p_height, const Vec3 &p_rotational_speed);
void heli_strafe_to(PlanBot &r_bot, const Vec3 &p_target, const Vec3 &p_rotational_speed);
void heli_keep_roll_at(
		PlanBot &r_bot, float p_dot, float p_max_input, float p_max_speed, const Vec3 &p_rotational_speed);
void heli_keep_pitch_at(PlanBot &r_bot, float p_dot, float p_max_input, float p_max_speed,
		const Vec3 &p_rotational_speed, float p_feed_forward);
void heli_limit_speed_to(
		PlanBot &r_bot, float p_speed, float p_limit, float p_max_rotation_speed, const Vec3 &p_rotational_speed);
float heli_keep_height(PlanBot &r_bot, float p_clearance, float p_minimum_height, const Vec3 &p_rotational_speed);
bool heli_move_to_point(PlanBot &r_bot, const Vec3 &p_point, float p_height, const Vec3 &p_acceleration);
bool heli_avoid_crash(PlanBot &r_bot, const Vec3 &p_rotational_speed, float &r_ground);
bool heli_aim_at_direction(
		PlanBot &r_bot, const Vec3 &p_direction, float p_clearance, const Vec3 &p_acceleration, float p_feed_forward);
float heli_turn_towards_direction(PlanBot &r_bot, const Vec3 &p_direction, const Vec3 &p_rotational_speed);
bool heli_reset_controls(PlanBot &r_bot, bool p_move, bool p_look, bool p_trigger);

class EntryHeliMoveTo final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveTo; }
};

class EntryHeliMoveToDirection final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveToDirection; }
};

class EntryHeliMoveToObject final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveToObject; }
};

class EntryHeliMoveAwayFromObject final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveAwayFromObject; }
};

class EntryHeliAimAt final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::AimAt; }
};

class EntryHeliResetControls final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::ResetControls; }
};

}
