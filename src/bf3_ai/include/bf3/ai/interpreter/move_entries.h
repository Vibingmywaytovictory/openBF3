// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ EntryTankMoveTo, EntryCarMoveTo, EntryTankMoveToObject,
// EntryCarMoveToObject and EntryTankMoveToDirection .h @c47317b
#pragma once

#include "bf3/ai/interpreter/bap_interpreter.h"

namespace bf3::ai {

struct CarCommand;
struct VehicleMoveContext;

const CarCommand &vehicle_action_status(
		PlanBot &r_bot, VehicleMoveContext &r_context, const Vec2 &p_direction, float p_distance);

class EntryTankMoveTo final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveTo; }
};

class EntryCarMoveTo final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveTo; }
};

class EntryTankMoveToObject final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveToObject; }
};

class EntryCarMoveToObject final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveToObject; }
};

class EntryTankMoveToDirection final : public BAPEntry {
public:
	bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override;
	BAPStatementType target_id() const override { return BAPStatementType::MoveToDirection; }
};

}
