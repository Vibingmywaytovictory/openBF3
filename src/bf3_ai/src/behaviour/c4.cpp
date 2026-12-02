// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBC4.cpp, AIBotBehaviourPattern/BBPC4.cpp and
// Main/BotBehaviourManager.cpp (BBCreateFunctionC4) @c47317b
#include "bf3/ai/behaviour/c4.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/conditions.h"
#include "bf3/ai/actionplan/control_wrappers.h"
#include "bf3/ai/actionplan/infantry_actions.h"
#include "bf3/ai/actionplan/misc_actions.h"
#include "bf3/ai/actionplan/vehicle_actions.h"
#include "bf3/ai/actionplan/weapon_conditions.h"
#include "bf3/ai/behaviour/weapon_choice.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/ai/strategic/strategic_object.h"

namespace bf3::ai {

namespace {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBC4.cpp @c47317b (blow a charge at 100 with no friendly within
// 15 m of it; place one at 500 within an owned control point's 10 m; below 0.001 the pattern is dropped).
constexpr float kDetonateUrgency = 100.0f;
constexpr float kPlaceUrgency = 500.0f;
constexpr float kFriendlyRadius = 15.0f;
constexpr float kControlPointRadius = 10.0f;
constexpr float kMinUrgency = 0.001f;

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviourPattern/BBPC4.cpp @c47317b (a 0.7 s idle between the detonator
// and the throw; the fire wrapper's two unnamed integers 4 and -1).
constexpr float kThrowIdle = 0.7f;
constexpr int kFireWeapon = 4;
constexpr int kFireSecond = -1;

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviourPattern/BBPC4.cpp @c47317b (the weapon taken up after the throw
// is armament index 2); the host's kBf2ArmamentSlots orders the armament so that index 2 is BF3's primary slot.
constexpr int kAfterSlot = 2;

bool is_c4(const WeaponInfo *p_weapon) {
	return p_weapon != nullptr && p_weapon->weapon_type() == int(WeaponType::C4);
}

WeaponInfo *first_c4(const IPIArmament &p_armament, const WeaponInfoManager &p_weapons) {
	for (const uint32_t handle : p_armament.weapons()) {
		if (WeaponInfo *const weapon = p_weapons.information(handle); is_c4(weapon)) {
			return weapon;
		}
	}
	return nullptr;
}

// WHY: the pin shifts a 32-bit 1 by the key and widens it as an int, so a key of 31 sets every upper bit; x86 masks
// the count to five bits.
uint64_t key_controls(int p_key) {
	return uint64_t(int64_t(int32_t(1u << (unsigned(p_key) & 31u))));
}

std::unique_ptr<BAPATrigger> key_trigger(PatternBot &r_bot, int p_key, int p_pattern_id, bool p_release) {
	return std::make_unique<BAPATrigger>(PlayerInputMap(uint8_t(p_key)), std::make_unique<BAPConTrue>(),
			std::make_unique<BAPConFalse>(), key_controls(p_key), p_pattern_id, r_bot.game_time(), 0.0, p_release);
}

}

// WHY: the pin's BotScriptDebugger clear before each plan is left out, as the plan debugger is not ported.
std::unique_ptr<BAPStatement> BBPC4::create_plan(PatternBot &r_bot) {
	if (!initiated_.at(r_bot.bot_id())) {
		r_bot.script_context().clear();
		drop_plan(r_bot);
		return nullptr;
	}
	BAPContext &context = r_bot.script_context();
	context.clear();
	if (keeps_plan(r_bot, pattern_id_)) {
		return nullptr;
	}
	drop_plan(r_bot);
	const Information *const equipment = plan_information(r_bot, r_bot.current_equipment());
	if (equipment == nullptr || equipment->unit() == nullptr || equipment->mobile() == nullptr) {
		return nullptr;
	}
	const IPIArmament *const armament = equipment->armament();
	const WeaponInfoManager *const weapons = equipment->context().weapons;
	// STAND-IN: equipment without an armament or the weapon manager builds no plan, where the pin reads them unguarded.
	// Settle: none needed while every soldier carries its armament.
	if (armament == nullptr || weapons == nullptr) {
		return nullptr;
	}
	// STAND-IN: the pin keys armament index 4, BF2's C4 slot, which the host's kBf2ArmamentSlots puts on BF3's unused
	// slot; the plan takes the armament's first C4 by type, as BBC4 does. Settle: none needed while a kit has one C4.
	WeaponInfo *const c4 = first_c4(*armament, *weapons);
	if (c4 == nullptr) {
		return nullptr;
	}
	auto serial = std::make_unique<BAPCombinerSerial>(pattern_id_);
	serial->add_statement(std::make_unique<BAPAResetControls>(true, true, true, pattern_id_));
	serial->add_statement(key_trigger(r_bot, c4->weapon_activate(), pattern_id_, false));
	BAPVariable<WeaponInfo *> &weapon = context.add<WeaponInfo *>(c4);
	std::unique_ptr<BAPCondition> detonator = std::make_unique<BAPConWeaponDetonatorIsActive>(weapon);
	if (placed_) {
		detonator = std::make_unique<BAPConNot>(std::move(detonator));
	}
	serial->add_statement(std::make_unique<BAPFlowCIf>(std::move(detonator),
			key_trigger(r_bot, c4->weapon_alt_fire(), pattern_id_, true), nullptr, pattern_id_, true, false));
	serial->add_statement(std::make_unique<BAPAIdle>(
			std::make_unique<BAPConTime>(r_bot.game_time(), kThrowIdle, false, false), 0, pattern_id_));
	serial->add_statement(key_trigger(r_bot, c4->weapon_fire(), pattern_id_, true));
	serial->add_statement(std::make_unique<BAPAPlaceC4>(0, target_, !placed_));
	if (const WeaponInfo *const after = weapons->information(armament->weapon(kAfterSlot)); after != nullptr) {
		serial->add_statement(key_trigger(r_bot, after->weapon_activate(), pattern_id_, false));
	}
	auto root = std::make_unique<BAPIWFire>(
			r_bot, kNoHandle, true, false, kFireWeapon, kFireSecond, std::move(serial), pattern_id_);
	r_bot.reset_all_controls(true, true, true);
	return root;
}

void BBPC4::init(uint32_t p_bot, bool p_placed, const AIStrategicObject *p_target) {
	initiated_[p_bot] = true;
	placed_ = p_placed;
	target_ = p_target;
}

float BBC4::calculate_urgency(PatternBot &r_bot, bool p_recalculate, float) {
	const uint32_t id = r_bot.bot_id();
	if (!p_recalculate) {
		urgency_[id] = 0.0f;
		return urgency_[id];
	}
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	float urgency = 0.0f;
	bool placed = false;
	AIStrategicObject *object = nullptr;
	if (info != nullptr && info->is_of_type(InformationType::Soldier) && is_applicable(info, r_bot)) {
		const WeaponInfoManager *const weapons = info->context().weapons;
		const WeaponInfo *weapon = nullptr;
		for (const uint32_t handle : info->armament()->weapons()) {
			weapon = weapons->information(handle);
			if (is_c4(weapon)) {
				break;
			}
		}
		const BotC4State c4 = r_bot.c4();
		const Vec3 position = info->position();
		if (c4.placed) {
			object = c4.object;
			if (c4.placement_type == 0) {
				AIStrategicObject *takeover = nullptr;
				Vec2 takeover_position{};
				if (r_bot.hostile_takeover_in_progress(takeover, takeover_position) && c4.object != nullptr &&
						c4.object->index() == takeover->index()) {
					if (!r_bot.friendlies_close_to(c4.position, kFriendlyRadius, r_bot.side())) {
						urgency = kDetonateUrgency;
						placed = true;
					}
				}
			}
		} else {
			placed = false;
			if (weapon->current_ammo() > 0) {
				if (r_bot.inside_owned_control_point(object, position, kControlPointRadius)) {
					urgency = kPlaceUrgency;
				}
			}
		}
	}
	// STAND-IN: a behaviour built without its pattern skips the init, where the pin calls it through null. Settle: none
	// needed while every behaviour file names its pattern.
	if (pattern_ != nullptr) {
		if (urgency < kMinUrgency) {
			pattern_->un_init(id);
		} else {
			static_cast<BBPC4 &>(*pattern_).init(id, placed, object);
		}
	}
	urgency_[id] = urgency;
	return urgency_[id];
}

// STAND-IN: equipment without the weapon manager is not applicable, where the pin reads its singleton. Settle: none
// needed while every equipment's context carries it.
bool BBC4::is_applicable(const Information *p_information, const PatternBot &p_bot) const {
	const IPIArmament *const armament = p_information->armament();
	if (!p_bot.is_alive()) {
		return false;
	}
	if (p_bot.man_down()) {
		return false;
	}
	if (armament == nullptr || p_information->context().weapons == nullptr) {
		return false;
	}
	for (const uint32_t handle : armament->weapons()) {
		const WeaponInfo *const weapon = p_information->context().weapons->information(handle);
		if (is_c4(weapon) && weapon->current_ammo() > 0) {
			return true;
		}
	}
	return false;
}

std::unique_ptr<BBC4> create_c4(int p_behaviour_id, const std::string &p_pattern, int p_mode, const UrgeCurve *p_curve,
		const float *p_weights) {
	return std::make_unique<BBC4>(uint8_t(p_behaviour_id), uint8_t(p_mode),
			p_pattern == "BBPC4" ? std::make_unique<BBPC4>(p_behaviour_id) : nullptr, p_curve, p_weights);
}

}
