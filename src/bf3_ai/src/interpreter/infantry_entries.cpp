// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ EntryInfanteryMoveTo, EntryInfanteryMoveToObject,
// EntrySoldierPose, EntryTrigger and EntrySense .cpp @c47317b
#include "bf3/ai/interpreter/infantry_entries.h"

#include "bf3/ai/actionplan/infantry_actions.h"

namespace bf3::ai {

namespace {

bool without_body(bool &r_ok, bool &r_finished) {
	r_finished = true;
	r_ok = false;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryTrigger.cpp @c47317b (press on the start condition but
// not fire or alt fire in a pose transition; release on the stop condition or after one press unless it holds).
// STAND-IN: the pin's weapon-select, zoom, firing-pose and bot-skill arms are left out of the input form, so a
// weapon-select press finishes at once. Settle: port them once a pattern's trigger runs in a match.
bool press_input(BAPATrigger &r_trigger, PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	PlanInput *const input = r_bot.input();
	if (input == nullptr) {
		return without_body(r_ok, r_finished);
	}
	const PlayerInputMap key = r_trigger.input_map();
	const bool allow_press =
			!((key == PlayerInputMap::Fire || key == PlayerInputMap::AltFire) && r_bot.in_pose_transition());
	if (r_bot.game_time() < r_trigger.end_time()) {
		return true;
	}
	if (r_trigger.stop_condition() != nullptr && r_trigger.stop_condition()->evaluate(r_bot)) {
		input->set_input(r_trigger.input_map(), 0.0f);
		r_trigger.set_started(false);
		r_ok = true;
		r_finished = true;
		return true;
	}
	if (!r_trigger.started() || !r_trigger.release_after_press()) {
		if (allow_press && r_trigger.start_condition()->evaluate(r_bot)) {
			input->set_input(r_trigger.input_map(), 1.0f);
			r_trigger.set_started(true);
			r_ok = true;
			r_finished = !r_trigger.release_after_press();
			return true;
		}
		input->set_input(r_trigger.input_map(), 0.0f);
		r_trigger.set_started(false);
		r_ok = true;
		r_finished = false;
		return true;
	}
	input->set_input(r_trigger.input_map(), 0.0f);
	r_trigger.set_started(false);
	r_ok = true;
	r_finished = true;
	return true;
}
}

// STAND-IN: the entries below drive the host's InfantryBody where BF2's write PlayerInput and run the move actions.
// Settle: port the BF2 bodies once a bot's input is a PlayerInput.
bool EntryInfanteryMoveTo::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	InfantryBody *const body = r_bot.infantry();
	if (body == nullptr) {
		return without_body(r_ok, r_finished);
	}
	const BAPAHostMoveTo *const move = dynamic_cast<const BAPAHostMoveTo *>(&r_statement);
	if (move == nullptr) {
		return without_body(r_ok, r_finished);
	}
	r_finished = body->move_to(move->goal(), move->point());
	r_ok = true;
	return true;
}

bool EntryInfanteryMoveToObject::execute(
		BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	InfantryBody *const body = r_bot.infantry();
	if (body == nullptr) {
		return without_body(r_ok, r_finished);
	}
	const BAPAHostMoveToObject *const move = dynamic_cast<const BAPAHostMoveToObject *>(&r_statement);
	if (move == nullptr) {
		return without_body(r_ok, r_finished);
	}
	r_finished = body->move_to_object(move->object());
	r_ok = true;
	return true;
}

bool EntrySoldierPose::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	InfantryBody *const body = r_bot.infantry();
	if (body == nullptr) {
		return false;
	}
	r_finished = body->soldier_pose(static_cast<const BAPASoldierPose &>(r_statement).pose());
	r_ok = true;
	return true;
}

// STAND-IN: the pin's weapon-select, zoom-while-moving, pose-transition and firing-pose checks are left out; the host
// body applies its own. Settle: follow EntryTrigger::execute @c47317b once the body takes PlayerInput.
bool EntryTrigger::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPATrigger &trigger = static_cast<BAPATrigger &>(r_statement);
	if (trigger.input_map() != PlayerInputMap::None) {
		return press_input(trigger, r_bot, r_ok, r_finished);
	}
	InfantryBody *const body = r_bot.infantry();
	if (body == nullptr) {
		return without_body(r_ok, r_finished);
	}
	if (r_bot.game_time() < trigger.end_time()) {
		return true;
	}
	if (trigger.stop_condition() != nullptr && trigger.stop_condition()->evaluate(r_bot)) {
		trigger.set_started(false);
		r_ok = true;
		r_finished = true;
		return true;
	}
	if (!trigger.started() || !trigger.release_after_press()) {
		if (trigger.start_condition()->evaluate(r_bot)) {
			// WHY: there is no release call; the body's intent starts unpressed each tick, as BF2's zeroed input does.
			body->trigger(trigger.input());
			trigger.set_started(true);
			r_ok = true;
			r_finished = !trigger.release_after_press();
			return true;
		}
		trigger.set_started(false);
		r_ok = true;
		r_finished = false;
		return true;
	}
	trigger.set_started(false);
	r_ok = true;
	r_finished = true;
	return true;
}

bool EntrySense::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	const BAPASense &sense = static_cast<const BAPASense &>(r_statement);
	if (InfantryBody *const body = r_bot.infantry(); body != nullptr) {
		body->sense(sense.focus());
	}
	r_ok = true;
	if (sense.second_condition().evaluate(r_bot)) {
		r_finished = true;
		return true;
	}
	r_finished = sense.first_condition().evaluate(r_bot);
	return true;
}

}
