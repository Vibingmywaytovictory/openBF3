// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/ EntryTankTurnTo, EntryTankResetControls,
// EntryCarResetControls, EntryInfanteryResetControls and InfanteryControl .cpp @c47317b
#include "bf3/ai/interpreter/vehicle_entries.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/vehicle_actions.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/vehicle/car_control.h"

#include "bf3/core/math.h"

#include <cmath>

namespace bf3::ai {

namespace {

bool failed(bool &r_ok, bool &r_finished) {
	r_finished = true;
	r_ok = false;
	return true;
}

float forward_speed(const Information &p_equipment, const IPIMobile &p_mobile) {
	return core::vec::dot(p_mobile.speed(), p_equipment.facing());
}

}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/InfanteryControl.cpp @c47317b (infanteryResetControls; look
// levels the view by the forward vector's height).
bool infantery_reset_controls(
		const Information *p_equipment, PlanInput &r_input, bool p_movement, bool p_look, bool p_weapons) {
	if (p_movement) {
		for (const PlayerInputMap input : { PlayerInputMap::Action, PlayerInputMap::Sprint, PlayerInputMap::Yaw,
					 PlayerInputMap::Roll, PlayerInputMap::Pitch, PlayerInputMap::Throttle, PlayerInputMap::MouseLookX,
					 PlayerInputMap::MouseLookY }) {
			r_input.set_input(input, 0.0f);
		}
	}
	if (p_look && p_equipment != nullptr) {
		r_input.set_input(PlayerInputMap::MouseLookX, 0.0f);
		r_input.set_input(PlayerInputMap::MouseLookY, -p_equipment->transformation().forward.y);
	}
	if (p_weapons) {
		r_input.set_input(PlayerInputMap::Fire, 0.0f);
		r_input.set_input(PlayerInputMap::AltFire, 0.0f);
		for (unsigned i = unsigned(PlayerInputMap::WeaponSelect1); i <= unsigned(PlayerInputMap::WeaponSelect8); ++i) {
			r_input.set_input(PlayerInputMap(i), 0.0f);
		}
		for (unsigned i = unsigned(PlayerInputMap::PositionSelect1); i <= unsigned(PlayerInputMap::PositionSelect8);
				++i) {
			r_input.set_input(PlayerInputMap(i), 0.0f);
		}
		r_input.set_input(PlayerInputMap::Use, 0.0f);
		r_input.set_input(PlayerInputMap::Reload, 0.0f);
		r_input.set_input(PlayerInputMap::FlareFire, 0.0f);
	}
	return true;
}

// WHY: BF2 enables a parked object's physics before steering it; a BF3 hull's physics always runs.
// STAND-IN: a bot without a PlanInput fails the statement as one without equipment does. Settle: none needed while
// every plan bot carries an input.
bool EntryTankTurnTo::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	BAPATurn &turn = static_cast<BAPATurn &>(r_statement);
	if (turn.end_condition().evaluate(r_bot)) {
		r_finished = true;
		r_ok = true;
		return true;
	}
	r_finished = false;
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	PlanInput *const input = r_bot.input();
	if (info == nullptr || input == nullptr) {
		return failed(r_ok, r_finished);
	}
	const IPIMobile *const mobile = info->mobile();
	const IPIControlInfo *const control_info = info->control_info();
	if (mobile == nullptr || control_info == nullptr || control_info->controls() == nullptr ||
			info->physical() == nullptr) {
		return failed(r_ok, r_finished);
	}
	const Vec3 target = turn.direction(r_ok);
	if (!r_ok) {
		r_finished = true;
		return true;
	}
	const Transform &t = info->transformation();
	const float angle =
			tank_turn_to_angle({ t.forward.x, t.forward.z }, { t.right.x, t.right.z }, { target.x, target.z });
	if (std::fabs(angle) > turn.turn_speed()) {
		tank_apply_turn(tank_turn_towards_direction(angle, true, { mobile->speed().x, mobile->speed().z }),
				*control_info->controls(), *input);
	} else {
		tank_reset_controls(*input, true, false, false, forward_speed(*info, *mobile));
	}
	turn.set_turned(t.forward, mobile->speed_magnitude());
	return true;
}

namespace {

bool single_input(const BAPAResetControls &p_reset, PlanInput &r_input, bool &r_ok, bool &r_finished) {
	r_input.set_input(p_reset.input(), 0.0f);
	r_ok = true;
	r_finished = true;
	return true;
}

}

// STAND-IN: a bot without equipment information or a mobile part fails the group reset, where the pin reads them
// unguarded. Settle: none needed while every vehicle bot carries them.
bool EntryTankResetControls::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	const BAPAResetControls &reset = static_cast<const BAPAResetControls &>(r_statement);
	PlanInput *const input = r_bot.input();
	if (input == nullptr) {
		return failed(r_ok, r_finished);
	}
	if (reset.has_single_input()) {
		return single_input(reset, *input, r_ok, r_finished);
	}
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	if (info == nullptr || info->mobile() == nullptr) {
		return failed(r_ok, r_finished);
	}
	r_finished = true;
	r_ok = tank_reset_controls(
			*input, reset.move(), reset.look(), reset.trigger(), forward_speed(*info, *info->mobile()));
	return true;
}

bool EntryCarResetControls::execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	const BAPAResetControls &reset = static_cast<const BAPAResetControls &>(r_statement);
	PlanInput *const input = r_bot.input();
	if (input == nullptr) {
		return failed(r_ok, r_finished);
	}
	if (reset.has_single_input()) {
		return single_input(reset, *input, r_ok, r_finished);
	}
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	if (info == nullptr || info->mobile() == nullptr) {
		return failed(r_ok, r_finished);
	}
	r_finished = true;
	r_ok = car_reset_controls(
			*input, reset.move(), reset.look(), reset.trigger(), forward_speed(*info, *info->mobile()));
	return true;
}

bool EntryInfanteryResetControls::execute(
		BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const {
	const BAPAResetControls &reset = static_cast<const BAPAResetControls &>(r_statement);
	PlanInput *const input = r_bot.input();
	if (input == nullptr) {
		return failed(r_ok, r_finished);
	}
	if (reset.has_single_input()) {
		input->set_input(reset.input(), 0.0f);
	} else {
		infantery_reset_controls(plan_information(r_bot, r_bot.current_equipment()), *input, reset.move(), reset.look(),
				reset.trigger());
	}
	r_ok = true;
	r_finished = true;
	return true;
}

}
