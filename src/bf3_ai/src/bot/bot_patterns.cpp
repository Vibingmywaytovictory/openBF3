// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp and Main/AIConsole.cpp @c47317b
#include "bf3/ai/bot/bot_patterns.h"

#include "bf3/ai/bot/bot_main.h"
#include "bf3/ai/interpreter/bot_plan.h"
#include "bf3/ai/interpreter/entry_helpers.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/main/behaviour_manager.h"

#include <algorithm>

namespace bf3::ai {

void BotPatterns::add(PatternBehaviour &r_behaviour, float p_weight) {
	slots_.push_back(PatternSlot{ &r_behaviour, p_weight });
}

int BotPatterns::slot_of(const UrgencyGenerator *p_generator) const {
	const auto found = std::find_if(
			slots_.begin(), slots_.end(), [&](const PatternSlot &p_slot) { return p_slot.behaviour == p_generator; });
	return found != slots_.end() ? int(found - slots_.begin()) : -1;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b (planExecution hands the active plan to the plan
// interpreter; the engine reads the bot's input after the run).
bool BotPatterns::run(bool &r_ok, bool &r_finished) {
	if (plan_ == nullptr) {
		r_ok = false;
		return false;
	}
	plan_host_.plan_interpreter().execute(*plan_, *this, r_ok, r_finished);
	for (size_t i = 0; i < kPlayerInputCount; ++i) {
		if (plan_host_.input()->input(PlayerInputMap(i)) > 0.0f) {
			plan_host_.body().press(PlayerInputMap(i));
		}
	}
	return r_ok;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b (decisionMaking drops a replaced plan and calls
// resetAllControls(true, true, true)).
void BotPatterns::clear() {
	plan_.reset();
	context_.clear();
	reset_all_controls(true, true, true);
}

const PlanInterpreter &BotPatterns::plan_interpreter() const {
	return plan_host_.plan_interpreter();
}

bool BotPatterns::is_just_spawned() {
	return plan_host_.is_just_spawned();
}

BotLodLevel BotPatterns::lod_level() const {
	return bot_.lod_level();
}

double BotPatterns::game_time() const {
	return plan_host_.game_time();
}

InfantryBody *BotPatterns::infantry() {
	return &plan_host_.body();
}

uint32_t BotPatterns::current_equipment() const {
	return bot_.current_equipment();
}

const InformationManager *BotPatterns::information() const {
	return plan_host_.information();
}

PlanInput *BotPatterns::input() {
	return plan_host_.input();
}

int BotPatterns::side() const {
	return bot_.side();
}

double BotPatterns::time_increase() const {
	return plan_host_.time_increase();
}

int BotPatterns::player_id() const {
	return bot_.player_id();
}

void BotPatterns::entry_dispatched(BAPStatementType p_type) {
	plan_host_.entry_dispatched(p_type);
}

// WHY: BAPAPlaceC4 holds its strategic object through a const plan; the bot keeps it as BBC4 reads it back.
void BotPatterns::place_c4(int p_type, const Vec3 &p_position, const AIStrategicObject *p_object) {
	c4_ = BotC4State{ true, p_type, const_cast<AIStrategicObject *>(p_object), p_position };
}

void BotPatterns::set_plan_lock(bool p_lock) {
	bot_.set_plan_lock(p_lock);
}

const Transform *BotPatterns::camera() const {
	return plan_host_.camera();
}

void BotPatterns::set_is_firing(bool p_firing) {
	plan_host_.set_is_firing(p_firing);
}

void BotPatterns::set_firing_target(uint32_t p_handle) {
	plan_host_.set_firing_target(p_handle);
}

uint32_t BotPatterns::firing_target() const {
	return plan_host_.firing_target();
}

sim::Tick BotPatterns::firing_target_time() const {
	return plan_host_.firing_target_time();
}

uint32_t BotPatterns::bot_id() const {
	return bot_.bot_id();
}

bool BotPatterns::has_plan() const {
	return plan_ != nullptr && bot_.has_plan();
}

bool BotPatterns::plan_lock() const {
	return bot_.plan_lock();
}

void BotPatterns::invalidate_plan() {
	bot_.invalidate_plan();
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b (resetAllControls: movement, look and actions
// apart; a ground vehicle's throttle against its speed along its facing; crouch and lie only when dead or no soldier).
void BotPatterns::reset_all_controls(bool p_movement, bool p_look, bool p_actions) {
	constexpr float kMinThrottle = 0.4f;
	PlanInput &input = *plan_host_.input();
	const InformationManager *const manager = plan_host_.information();
	const Information *const equipment = manager != nullptr ? manager->information(bot_.current_equipment()) : nullptr;
	const bool soldier = equipment != nullptr && equipment->is_of_type(InformationType::Soldier);
	if (p_movement) {
		for (const PlayerInputMap released :
				{ PlayerInputMap::Sprint, PlayerInputMap::Yaw, PlayerInputMap::Pitch, PlayerInputMap::Roll }) {
			input.set_input(released, 0.0f);
		}
		// STAND-IN: with no equipment Information the throttle is as with no mobile; the pin reads through a null.
		// Settle: a host that registers every bot's equipment before its pattern plans run.
		if (equipment == nullptr || !equipment->is_of_type(InformationType::Air)) {
			const IPIMobile *const mobile = equipment != nullptr ? equipment->mobile() : nullptr;
			float throttle = 0.0f;
			if (mobile != nullptr && !soldier) {
				const float along = entry_forward_speed(*equipment, *mobile) * 0.5f;
				throttle = -clamp_input(along, -kMinThrottle, kMinThrottle);
			}
			input.set_input(PlayerInputMap::Throttle, throttle);
		}
	}
	if (p_look) {
		input.set_input(PlayerInputMap::MouseLookX, 0.0f);
		input.set_input(PlayerInputMap::MouseLookY, 0.0f);
	}
	if (p_actions) {
		input.set_input(PlayerInputMap::Fire, 0.0f);
		input.set_input(PlayerInputMap::AltFire, 0.0f);
		for (int i = int(PlayerInputMap::WeaponSelect1); i <= int(PlayerInputMap::PositionSelect8); ++i) {
			input.set_input(PlayerInputMap(i), 0.0f);
		}
		input.set_input(PlayerInputMap::FlareFire, 0.0f);
		if (bot_.is_dead() || !soldier) {
			input.set_input(PlayerInputMap::Crouch, 0.0f);
			input.set_input(PlayerInputMap::Lie, 0.0f);
		}
		input.set_input(PlayerInputMap::Use, 0.0f);
		input.set_input(PlayerInputMap::Reload, 0.0f);
	}
}

void BotPatterns::set_sensed_new_object() {
	bot_.set_sensed_new_object();
}

bool BotPatterns::is_alive() const {
	return !bot_.is_dead();
}

bool BotPatterns::man_down() const {
	return bot_.man_down();
}

bool BotPatterns::hostile_takeover_in_progress(AIStrategicObject *&r_object, Vec2 &r_position) const {
	return hooks_ != nullptr && hooks_->hostile_takeover_in_progress(bot_.side(), r_object, r_position);
}

bool BotPatterns::inside_owned_control_point(
		AIStrategicObject *&r_object, const Vec3 &p_position, float p_radius) const {
	return hooks_ != nullptr && hooks_->inside_owned_control_point(bot_.side(), r_object, p_position, p_radius);
}

bool BotPatterns::friendlies_close_to(const Vec3 &p_position, float p_radius, int p_side) const {
	return hooks_ != nullptr && hooks_->friendlies_close_to(p_position, p_radius, p_side);
}

bool BotPatterns::is_ordered_behaviour(uint8_t p_index) const {
	return bot_.ordered_behaviour() == int(p_index);
}

bool BotPatterns::is_taking_orders() const {
	return bot_.is_taking_orders();
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AIConsole.cpp @c47317b (setVehicleBehaviour names the behaviour and
// creates it through BotBehaviourManager::create with its pattern, mode and urge curve).
core::Status create_pattern_behaviours(
		BotBehaviourManager &r_manager, std::span<const PatternBinding> p_bindings, std::vector<PatternSlot> &r_slots) {
	r_slots.clear();
	for (const PatternBinding &b : p_bindings) {
		r_manager.set_behaviour_name(b.behaviour, b.name);
		const std::array<float, 4> &v = b.urge_curve.values;
		switch (b.urge_curve.kind) {
			case UrgeCurveDef::Kind::Constant:
				r_manager.create_uc_constant(b.urge_curve_name, v[0]);
				break;
			case UrgeCurveDef::Kind::Linear:
				r_manager.create_uc_linear(b.urge_curve_name, v[0], v[1]);
				break;
			case UrgeCurveDef::Kind::XInverse:
				r_manager.create_uc_x_inverse(b.urge_curve_name, v[0], v[1], v[2], v[3]);
				break;
		}
		// STAND-IN: no modifier set is handed over, where the pin passes the binding's named set; nothing reads it yet.
		// Settle: keep the config's modifier sets alive beside the manager and pass the bound one.
		std::string message;
		if (r_manager.create(b.name, b.create_function, b.pattern, b.mode, b.urge_curve_name, nullptr, message) == 0) {
			return core::make_error("ai config: Infantry " + b.name + ": " + message);
		}
		r_slots.push_back(PatternSlot{ r_manager.last_created(), b.weight });
	}
	return core::Status::success();
}

}
