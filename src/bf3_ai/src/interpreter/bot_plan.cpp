#include "bf3/ai/interpreter/bot_plan.h"

#include "bf3/ai/actionplan/conditions.h"
#include "bf3/ai/actionplan/control_wrappers.h"
#include "bf3/ai/actionplan/infantry_actions.h"

namespace bf3::ai {

const char *infantry_activity_name(InfantryActivity p_activity) {
	switch (p_activity) {
		case InfantryActivity::Idle:
			return "idle";
		case InfantryActivity::Roam:
			return "roam";
		case InfantryActivity::Hunt:
			return "hunt";
		case InfantryActivity::Fight:
			return "fight";
		case InfantryActivity::Retreat:
			return "retreat";
		case InfantryActivity::RegenWait:
			return "regen_wait";
		case InfantryActivity::Revive:
			return "revive";
		case InfantryActivity::Grenade:
			return "grenade";
		case InfantryActivity::Support:
			return "support";
		case InfantryActivity::CallMedic:
			return "call_medic";
	}
	return "?";
}

BotPlan::BotPlan(InfantryBody &r_body, const PlanInterpreter &p_interpreter) :
		body_(r_body), interpreter_(p_interpreter) {
	clear(InfantryActivity::Idle);
}

void BotPlan::clear(InfantryActivity p_activity) {
	activity_ = p_activity;
	top_.reset();
	auto steps = std::make_unique<BAPCombinerParallel>(0, true, true);
	root_ = steps.get();
	top_ = std::move(steps);
	context_.clear();
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviourPattern/BBPFireInfantery.cpp @c47317b (createPlanInternal drops
// the old plan, then wraps the new fire plan's root in a BAPIWFire on its target).
// STAND-IN: the wrapper's flags and weapon stay unset, as the steps are the host's. Settle: port createPlanInternal.
void BotPlan::fire_on(uint32_t p_target) {
	top_ = std::make_unique<BAPIWFire>(*this, p_target, false, false, -1, -1, std::move(top_), 0);
}

bool BotPlan::add(BAPStatementType p_type, const PlanArgs &p_args) {
	switch (p_type) {
		case BAPStatementType::MoveTo:
			root_->add_statement(std::make_unique<BAPAHostMoveTo>(p_args.move, p_args.point, 0));
			return true;
		case BAPStatementType::MoveToObject:
			root_->add_statement(std::make_unique<BAPAHostMoveToObject>(p_args.object, 0));
			return true;
		case BAPStatementType::SoldierPose:
			root_->add_statement(std::make_unique<BAPASoldierPose>(p_args.pose, 0));
			return true;
		case BAPStatementType::Trigger:
			root_->add_statement(std::make_unique<BAPATrigger>(
					p_args.trigger, std::make_unique<BAPConTrue>(), nullptr, 0, 0, game_time(), 0.0, false));
			return true;
		case BAPStatementType::Sense:
			root_->add_statement(std::make_unique<BAPASense>(
					p_args.focus, std::make_unique<BAPConTrue>(), std::make_unique<BAPConFalse>(), 0));
			return true;
		default:
			return false;
	}
}

bool BotPlan::execute(Bot *p_bot) {
	bot_ = p_bot;
	bool ok = true;
	bool finished = false;
	interpreter_.execute(*top_, *this, ok, finished);
	bot_ = owner_;
	return ok;
}

bool BotPlan::is_just_spawned() {
	if (bot_ == nullptr) {
		return false;
	}
	if (bot_->is_dead()) {
		spawn_pending_ = true;
		return true;
	}
	if (!spawn_pending_) {
		return false;
	}
	spawn_pending_ = false;
	return true;
}

BotLodLevel BotPlan::lod_level() const {
	return bot_ != nullptr ? bot_->lod_level() : BotLodLevel::Full;
}

double BotPlan::game_time() const {
	return double(body_.tick()) * sim::kTickSeconds;
}

uint32_t BotPlan::current_equipment() const {
	return bot_ != nullptr ? bot_->current_equipment() : kNoHandle;
}

int BotPlan::side() const {
	return bot_ != nullptr ? bot_->side() : 0;
}

double BotPlan::time_increase() const {
	return sim::kTickSeconds;
}

// WHY: the pin's plan statements hold the bot itself; a wrapper built or destroyed outside execute reaches it here.
void BotPlan::set_is_firing(bool p_firing) {
	if (owner_ != nullptr) {
		owner_->set_is_firing(p_firing);
	}
}

void BotPlan::set_firing_target(uint32_t p_handle) {
	if (owner_ != nullptr) {
		owner_->set_firing_target(p_handle);
	}
}

uint32_t BotPlan::firing_target() const {
	return owner_ != nullptr ? owner_->firing_target() : kNoHandle;
}

sim::Tick BotPlan::firing_target_time() const {
	return owner_ != nullptr ? owner_->firing_target_time() : 0;
}
}
