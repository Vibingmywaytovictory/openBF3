#include <doctest/doctest.h>

#include "ai_bot_fake.h"
#include "ai_plan_fakes.h"
#include "bf3/ai/actionplan/conditions.h"
#include "bf3/ai/actionplan/control_wrappers.h"
#include "bf3/ai/actionplan/flow_control.h"
#include "bf3/ai/actionplan/infantry_actions.h"
#include "bf3/ai/actionplan/move_actions.h"
#include "bf3/ai/behaviour/patterns.h"
#include "bf3/ai/behaviour/suicide.h"
#include "bf3/ai/behaviour/triggerable.h"

#include <map>
#include <memory>
#include <string>
#include <vector>

using namespace bf3;
using namespace bf3::ai;

namespace {

struct PatternRigBot final : PatternBot {
	test::DirectInterpreter direct;
	uint32_t id = 3;
	uint32_t equipment = kNoHandle;
	const InformationManager *known = nullptr;
	PlanInput controls;
	double now = 10.0;
	int team = 1;
	std::unique_ptr<BAPStatement> held;
	bool valid = true;
	BAPContext context;
	bool lock = false;
	int invalidations = 0;
	int request_clears = 0;
	int control_resets = 0;
	int sensed_new = 0;
	bool alive = true;
	bool down = false;
	std::map<uint32_t, SensedObject *> seen;
	BotC4State charge;
	AIStrategicObject *takeover = nullptr;
	AIStrategicObject *owned_point = nullptr;
	bool friendlies = false;
	bool trace_reaches = false;
	int traces = 0;

	const PlanInterpreter &plan_interpreter() const override { return direct; }
	bool is_just_spawned() override { return false; }
	BotLodLevel lod_level() const override { return BotLodLevel::Full; }
	double game_time() const override { return now; }
	InfantryBody *infantry() override { return nullptr; }
	uint32_t current_equipment() const override { return equipment; }
	const InformationManager *information() const override { return known; }
	PlanInput *input() override { return &controls; }
	int side() const override { return team; }
	double time_increase() const override { return 1.0 / 30.0; }

	uint32_t bot_id() const override { return id; }
	BAPStatement *plan() const override { return held.get(); }
	bool has_plan() const override { return valid; }
	void set_plan(std::unique_ptr<BAPStatement> p_plan) override { held = std::move(p_plan); }
	BAPContext &script_context() override { return context; }
	bool plan_lock() const override { return lock; }
	void invalidate_plan() override { ++invalidations; }
	void clear_request_action() override { ++request_clears; }
	void reset_all_controls(bool, bool, bool) override { ++control_resets; }
	void set_sensed_new_object() override { ++sensed_new; }
	bool is_alive() const override { return alive; }
	bool man_down() const override { return down; }
	const std::map<uint32_t, SensedObject *> *sensed_objects() const override { return &seen; }
	BotC4State c4() const override { return charge; }
	bool hostile_takeover_in_progress(AIStrategicObject *&r_base, Vec2 &) const override {
		r_base = takeover;
		return takeover != nullptr;
	}
	bool inside_owned_control_point(AIStrategicObject *&r_object, const Vec3 &, float) const override {
		r_object = owned_point;
		return owned_point != nullptr;
	}
	bool friendlies_close_to(const Vec3 &, float, int) const override { return friendlies; }
	bool nav_trace(const Vec3 &, uint64_t, uint32_t, int, const Vec3 &, int) const override {
		++const_cast<PatternRigBot *>(this)->traces;
		return trace_reaches;
	}
};

std::string shape(const BAPStatement &p_statement) {
	std::string out;
	switch (p_statement.id()) {
		case BAPStatementType::Parallel:
			out = "Parallel";
			break;
		case BAPStatementType::Serial:
			out = "Serial";
			break;
		case BAPStatementType::If:
			out = "If";
			break;
		case BAPStatementType::While:
			out = "While";
			break;
		case BAPStatementType::Idle:
			out = "Idle";
			break;
		case BAPStatementType::MoveTo:
			out = "MoveTo";
			break;
		case BAPStatementType::Trigger:
			out = "Trigger";
			break;
		case BAPStatementType::ResetControls:
			out = "ResetControls";
			break;
		case BAPStatementType::InfoWrapper:
			out = "InfoWrapper";
			break;
		case BAPStatementType::PlaceC4:
			out = "PlaceC4";
			break;
		case BAPStatementType::RunOverObject:
			out = "RunOverObject";
			break;
		default:
			out = std::to_string(int(p_statement.id()));
			break;
	}
	std::vector<const BAPStatement *> children;
	if (const auto *combiner = dynamic_cast<const BAPCombiner *>(&p_statement)) {
		for (size_t i = 0; i < combiner->size(); ++i) {
			children.push_back(&combiner->statement(i));
		}
	} else if (const auto *branch = dynamic_cast<const BAPFlowCIf *>(&p_statement)) {
		children.push_back(branch->true_statement());
		children.push_back(branch->false_statement());
	} else if (const auto *loop = dynamic_cast<const BAPFlowCWhile *>(&p_statement)) {
		children.push_back(loop->loop());
	} else if (const auto *wrapper = dynamic_cast<const BAPInfoWrapper *>(&p_statement)) {
		children.push_back(&wrapper->statement());
	}
	if (children.empty()) {
		return out;
	}
	out += "(";
	for (size_t i = 0; i < children.size(); ++i) {
		out += (i == 0 ? "" : ",") + (children[i] != nullptr ? shape(*children[i]) : std::string("-"));
	}
	return out + ")";
}

struct CountingPattern final : BBPPattern {
	int built = 0;
	int pattern_id = 7;
	std::unique_ptr<BAPStatement> create_plan(PatternBot &) override {
		++built;
		return std::make_unique<BAPAIdle>(std::make_unique<BAPConFalse>(), 0, pattern_id);
	}
};

struct FixedBehaviour final : PatternBehaviour {
	explicit FixedBehaviour(std::unique_ptr<PlanGenerator> p_pattern) :
			PatternBehaviour(2, 1, std::move(p_pattern), nullptr, nullptr) {}
	float value = 0.0f;
	float calculate_urgency(PatternBot &r_bot, bool, float) override {
		urgency_[r_bot.bot_id()] = value;
		return value;
	}
};

}

TEST_SUITE("ai-pattern") {
	TEST_CASE("PatternBehaviour: BotBehaviour's per-bot urgencies, quotient test, reset and plan generation") {
		auto owned = std::make_unique<CountingPattern>();
		CountingPattern &pattern = *owned;
		FixedBehaviour behaviour(std::move(owned));
		test::NullBot bot;
		bot.id = 3;
		PatternRigBot rig;
		CHECK(behaviour.index() == 2);
		CHECK(behaviour.queue() == 1);
		CHECK(behaviour.active_urgency(&bot) == 1e-5f);
		CHECK(behaviour.has_changed_target(&bot));
		CHECK(behaviour.chosen_generator() == &behaviour);

		behaviour.value = 4.0f;
		CHECK(behaviour.calculate_urgency(rig, true, 1.0f) == 4.0f);
		CHECK(behaviour.urgency(&bot) == 4.0f);
		CHECK(behaviour.quotient_changed(&bot, 0.87f, 1.15f));
		CHECK(behaviour.update_active_urgency(&bot) == 4.0f);
		CHECK_FALSE(behaviour.quotient_changed(&bot, 0.87f, 1.15f));
		behaviour.value = 4.5f;
		behaviour.calculate_urgency(rig, true, 1.0f);
		CHECK_FALSE(behaviour.quotient_changed(&bot, 0.87f, 1.15f));
		behaviour.value = 5.0f;
		behaviour.calculate_urgency(rig, true, 1.0f);
		CHECK(behaviour.quotient_changed(&bot, 0.87f, 1.15f));
		CHECK(behaviour.has_changed(&bot, 0.87f, 1.15f));
		behaviour.value = 0.0f;
		behaviour.calculate_urgency(rig, true, 1.0f);
		CHECK(behaviour.quotient_changed(&bot, 0.87f, 1.15f));

		CHECK(behaviour.generate_plan(rig) == nullptr);
		CHECK(pattern.built == 0);
		rig.held = std::make_unique<BAPAIdle>(std::make_unique<BAPConFalse>(), 0, 1);
		CHECK(behaviour.generate_plan(rig) == nullptr);
		CHECK(rig.held == nullptr);

		pattern.force_initiated(rig.bot_id());
		BAPStatement *const first = behaviour.generate_plan(rig);
		REQUIRE(first != nullptr);
		CHECK(first->pattern_id() == 7);
		CHECK(pattern.built == 1);
		CHECK(rig.sensed_new == 0);
		BAPStatement *const second = behaviour.generate_plan(rig);
		CHECK(rig.sensed_new == 1);
		rig.lock = true;
		CHECK(behaviour.generate_plan(rig) == second);
		CHECK(pattern.built == 2);

		behaviour.reset(&bot);
		CHECK_FALSE(pattern.is_initiated(3));
		CHECK(behaviour.active_urgency(&bot) == 1e-4f);
		CHECK(behaviour.urgency(&bot) == 0.0f);
		CHECK(behaviour.target_of(3) == kNoHandle);
		bot.id = 40;
		CHECK(behaviour.active_urgency(&bot) == 1e-5f);
		CHECK_FALSE(pattern.is_initiated(40));
	}

	TEST_CASE("BBSuicide and BBPSuicide: the urge is the man-down time left over its maximum, the plan presses alt "
			  "fire") {
		test::Knowledge knowledge;
		test::FakeObject soldier;
		soldier.body.down_left = 4.0f;
		PatternRigBot rig;
		rig.known = &knowledge.information;
		rig.equipment = knowledge.soldier(soldier, 1);
		std::unique_ptr<BBSuicide> behaviour = create_suicide(5, "BBPSuicide", 2, nullptr, nullptr);
		REQUIRE(behaviour->pattern() != nullptr);
		CHECK(create_suicide(5, "BBPIdle", 2, nullptr, nullptr)->pattern() == nullptr);
		CHECK(behaviour->queue() == 2);
		CHECK_FALSE(behaviour->target_changed_of(3));
		BBPSuicide &pattern = static_cast<BBPSuicide &>(*behaviour->pattern());
		CHECK_FALSE(pattern.is_initiated(3));
		CHECK(behaviour->calculate_urgency(rig, false, 9.0f) == doctest::Approx(0.4f));
		CHECK(behaviour->urgency_of(3) == doctest::Approx(0.4f));
		CHECK(pattern.is_initiated(3));

		BAPStatement *const plan = behaviour->generate_plan(rig);
		REQUIRE(plan != nullptr);
		CHECK(shape(*plan) == "Trigger");
		CHECK(plan->pattern_id() == 5);
		CHECK(plan->controls() == 0xFFFFFFFF80000000ull);
		const BAPATrigger &trigger = static_cast<const BAPATrigger &>(*plan);
		CHECK(trigger.input_map() == PlayerInputMap::AltFire);
		CHECK_FALSE(trigger.release_after_press());
		CHECK(trigger.end_time() == rig.now);
		CHECK(rig.request_clears == 2);
		CHECK(rig.sensed_new == 0);

		CHECK(behaviour->generate_plan(rig) == plan);
		CHECK(rig.request_clears == 3);
		rig.held = std::make_unique<BAPAIdle>(std::make_unique<BAPConFalse>(), 0, 9);
		behaviour->generate_plan(rig);
		CHECK(rig.plan()->pattern_id() == 5);
		CHECK(rig.sensed_new == 1);
		rig.valid = false;
		behaviour->generate_plan(rig);
		CHECK(rig.plan()->pattern_id() == 5);
		CHECK(rig.sensed_new == 1);

		soldier.body.down_left = 10.0f;
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 1.0f);
		test::NullBot bot;
		bot.id = 3;
		behaviour->reset(&bot);
		CHECK_FALSE(pattern.is_initiated(3));
		CHECK(behaviour->generate_plan(rig) == nullptr);
		CHECK(rig.plan() == nullptr);
	}

	TEST_CASE("BBTriggerable and BBPTriggerable: no urge of its own, man-down bots only; the plan walks up to an "
			  "inactive triggerable and uses it") {
		struct Lever final : PlanTriggerable {
			bool on = false;
			Transform at;
			bool active() const override { return on; }
			float template_radius() const override { return 2.5f; }
			Transform absolute_transformation() const override { return at; }
			Vec3 absolute_position() const override { return at.trans; }
		} lever;
		lever.at.forward = { 0.0f, 0.0f, 3.0f };
		lever.at.trans = { 10.0f, 1.0f, 20.0f };
		test::Knowledge knowledge;
		test::FakeObject soldier;
		soldier.with_controls = true;
		soldier.where = { 4.0f, 0.0f, 5.0f };
		PatternRigBot rig;
		rig.known = &knowledge.information;
		rig.equipment = knowledge.soldier(soldier, 1);
		std::unique_ptr<BBTriggerable> behaviour = create_triggerable(6, "BBPTriggerable", 0, nullptr, nullptr);
		REQUIRE(behaviour->pattern() != nullptr);
		BBPTriggerable &pattern = static_cast<BBPTriggerable &>(*behaviour->pattern());
		CHECK(behaviour->calculate_urgency(rig, true, 5.0f) == 0.0f);
		CHECK_FALSE(behaviour->is_applicable(nullptr, rig));
		rig.down = true;
		CHECK(behaviour->is_applicable(nullptr, rig));
		rig.alive = false;
		CHECK_FALSE(behaviour->is_applicable(nullptr, rig));

		CHECK(behaviour->generate_plan(rig) == nullptr);
		pattern.init(rig, &lever);
		CHECK(rig.invalidations == 1);
		CHECK(pattern.is_initiated(3));
		CHECK(pattern.triggerable() == &lever);
		BAPStatement *const plan = behaviour->generate_plan(rig);
		REQUIRE(plan != nullptr);
		CHECK(shape(*plan) == "InfoWrapper(While(Parallel(MoveTo,If(Trigger,-))))");
		CHECK(plan->pattern_id() == 6);
		CHECK(static_cast<const BAPIWIdle &>(*plan).info_type() == 4);
		CHECK(static_cast<const BAPIWIdle &>(*plan).position().z == 5.0f);
		CHECK(plan->controls() == 0x40Full);
		const auto &loop = static_cast<const BAPFlowCWhile &>(static_cast<const BAPInfoWrapper &>(*plan).statement());
		const auto &parallel = static_cast<const BAPCombinerParallel &>(*loop.loop());
		const auto &move = static_cast<const BAPAMoveToFinding &>(parallel.statement(0));
		CHECK(move.max_speed() == 5.0f);
		CHECK(move.coordinate().x == 10.0f);
		CHECK(move.coordinate().y == 1.0f);
		CHECK(move.coordinate().z == 22.0f);
		const auto &branch = static_cast<const BAPFlowCIf &>(parallel.statement(1));
		const auto &trigger = static_cast<const BAPATrigger &>(*branch.true_statement());
		CHECK(trigger.input_map() == PlayerInputMap::Use);
		CHECK(trigger.controls() == 0x400ull);
		CHECK(rig.request_clears == 2);
		CHECK(behaviour->generate_plan(rig) == plan);

		BBTriggerable::triggerables[3] = &lever;
		behaviour->un_initialise(rig);
		CHECK(BBTriggerable::triggerables.count(3) == 0);
		CHECK_FALSE(pattern.is_initiated(3));
		CHECK(behaviour->generate_plan(rig) == nullptr);
	}
}
