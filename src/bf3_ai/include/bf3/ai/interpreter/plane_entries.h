// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ PlaneControl and the EntryPlane* .h @c47317b
#pragma once

#include "bf3/ai/interpreter/bap_interpreter.h"

namespace bf3::ai {

class Information;
class IPIMobile;

bool plane_towards_point(
		PlanBot &r_bot, const Information &p_equipment, Vec3 p_target, float p_clearance, PlanInput &r_input);
bool plane_aim_at_direction(PlanBot &r_bot, const Information &p_equipment, const Vec3 &p_wanted, float p_throttle,
		float p_clearance, PlanInput &r_input);
bool plane_towards_direction(const Vec3 &p_wanted, PlanInput &r_input, const Transform &p_transformation,
		float p_height_error, float p_clearance, bool p_taking_off, const IPIMobile &p_mobile,
		const AiObjectControlInfo &p_controls, float p_throttle, float p_speed, bool p_aiming);
bool plane_roll(float p_wanted_roll, PlanInput &r_input, const Transform &p_transformation, bool p_taking_off,
		const Vec3 &p_reference_forward, const Vec3 &p_reference_right, const Vec3 &p_reference_up,
		const Vec3 &p_previous_right, const Vec3 &p_previous_up, const AiObjectControlInfo &p_controls,
		float p_throttle, bool p_left, bool &r_wrapped, float p_dt);
bool plane_reset_controls(
		PlanBot &r_bot, const Information &p_equipment, PlanInput &r_input, bool p_move, bool p_look, bool p_trigger);

class EntryPlaneMoveTo final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveTo; }
};

class EntryPlaneMoveToDirection final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveToDirection; }
};

class EntryPlaneMoveToObject final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveToObject; }
};

class EntryPlaneAimAt final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::AimAt; }
};

class EntryPlaneResetControls final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::ResetControls; }
};

class EntryPlaneRoll final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::Roll3d; }
};

}
