// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ BoatControl and the EntryBoat* .h @c47317b
#pragma once

#include "bf3/ai/interpreter/bap_interpreter.h"

namespace bf3::ai {

class BAPAMoveTo;
class Information;

bool boat_speed_control(PlanBot &r_bot, const Information &p_equipment, const Vec2 &p_direction, float p_speed_fraction,
		float p_angle, BAPAMoveTo &r_move, float p_speed_limit, PlanInput &r_input, float p_selected_fraction);
bool boat_towards_direction(PlanBot &r_bot, const Information &p_equipment, const Vec2 &p_direction, float p_distance,
		BAPAMoveTo &r_move, PlanInput &r_input, float p_speed_limit);
bool boat_reset_controls(PlanBot &r_bot, bool p_move, bool p_look, bool p_trigger, bool &r_done);

class EntryBoatMoveTo final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveTo; }
};

class EntryBoatMoveToObject final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveToObject; }
};

class EntryBoatMoveToDirection final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveToDirection; }
};

class EntryBoatResetControls final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::ResetControls; }
};

}
