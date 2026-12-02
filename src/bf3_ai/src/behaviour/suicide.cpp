// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBSuicide.cpp, AIBotBehaviourPattern/BBPSuicide.cpp and
// Main/BotBehaviourManager.cpp (BBCreateFunctionSuicide) @c47317b
#include "bf3/ai/behaviour/suicide.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/conditions.h"
#include "bf3/ai/actionplan/infantry_actions.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"

namespace bf3::ai {

namespace {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviourPattern/BBPSuicide.cpp @c47317b (the input-31 control mask,
// sign-extended from int with every upper bit set, as shipped).
constexpr uint64_t kSuicideControls = 0xFFFFFFFF80000000ull;

}

// WHY: the pin's BotScriptDebugger clear before each plan is left out, as the plan debugger is not ported.
std::unique_ptr<BAPStatement> BBPSuicide::create_plan(PatternBot &r_bot) {
	if (!initiated_.at(r_bot.bot_id())) {
		r_bot.script_context().clear();
		drop_plan(r_bot);
		return nullptr;
	}
	r_bot.clear_request_action();
	if (!r_bot.has_plan()) {
		drop_plan(r_bot);
	} else if (keeps_plan(r_bot, pattern_id_)) {
		return nullptr;
	}
	r_bot.clear_request_action();
	r_bot.script_context().clear();
	// STAND-IN: BF2's input 31 (PIAltFire) gives up a man-down soldier; the BF3 input that ends the revive wait is not
	// mapped. Settle: the BF3 soldier input that skips the revive wait.
	return std::make_unique<BAPATrigger>(PlayerInputMap::AltFire, std::make_unique<BAPConTrue>(),
			std::make_unique<BAPConFalse>(), kSuicideControls, pattern_id_, r_bot.game_time(), 0.0, false);
}

BBSuicide::BBSuicide(uint8_t p_index, uint8_t p_queue, std::unique_ptr<BBPSuicide> p_pattern, const UrgeCurve *p_curve,
		const float *p_modifiers) :
		PatternBehaviour(p_index, p_queue, std::move(p_pattern), p_curve, p_modifiers, false) {}

// STAND-IN: equipment without its physical part urges 0, where the pin reads the part unguarded. Settle: none needed
// while every soldier's equipment carries it.
float BBSuicide::calculate_urgency(PatternBot &r_bot, bool, float) {
	const uint32_t id = r_bot.bot_id();
	const Information *const equipment = plan_information(r_bot, r_bot.current_equipment());
	const IPIPhysical *const physical = equipment != nullptr ? equipment->physical() : nullptr;
	urgency_[id] = physical != nullptr ? physical->man_down_time_left() / physical->max_man_down_time() : 0.0f;
	// STAND-IN: a behaviour built without its pattern skips the init, where the pin calls it through null. Settle: none
	// needed while every behaviour file names its pattern.
	if (pattern_ != nullptr) {
		static_cast<BBPSuicide &>(*pattern_).init(id);
	}
	return urgency_[id];
}

std::unique_ptr<BBSuicide> create_suicide(int p_behaviour_id, const std::string &p_pattern, int p_mode,
		const UrgeCurve *p_curve, const float *p_weights) {
	return std::make_unique<BBSuicide>(uint8_t(p_behaviour_id), uint8_t(p_mode),
			p_pattern == "BBPSuicide" ? std::make_unique<BBPSuicide>(p_behaviour_id) : nullptr, p_curve, p_weights);
}

}
