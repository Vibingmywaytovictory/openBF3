// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ MouseControl, EntryMouseTurretAimAt and LookAt, the
// EntryKeyTurretAimAt, EntryTriggerContinously, EntryInfoWrapper and AIBotActionPlan/BAPAMergeSoldierInputs @c47317b
#pragma once

#include "bf3/ai/interpreter/bap_interpreter.h"

namespace bf3::ai {

class AiObjectControlInfo;

struct MouseLook {
	float pitch_error = 0.0f;
	float yaw_error = 0.0f;
};

MouseLook mouse_control_look_at_direction(PlanBot &r_bot, const Vec3 &p_direction, const Transform &p_camera,
		float p_last_pitch_error, float p_last_yaw_error, float p_allowed_deviation,
		const AiObjectControlInfo &p_controls, PlanInput &r_input, float p_pitch_bias, float p_target_yaw_speed,
		float p_target_pitch_speed);

class EntryMouseTurretAimAt final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::AimAt; }
};

class EntryMouseTurretLookAt final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::LookAt; }
};

class EntryKeyTurretAimAt final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::AimAt; }
};

class EntryTriggerContinously final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::TriggerContinously; }
};

class EntryInfoWrapper final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::InfoWrapper; }
};

class BAPAMergeSoldierInputs final : public BAPAction {
public:
	explicit BAPAMergeSoldierInputs(int p_pattern_id) : BAPAction(p_pattern_id) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::MergeSoldierInputs; }

private:
	float last_yaw_error_ = 0.0f;
	float last_pitch_error_ = 0.0f;
};

}
