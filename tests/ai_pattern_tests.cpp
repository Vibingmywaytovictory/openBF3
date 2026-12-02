#include <doctest/doctest.h>

#include "ai_bot_fake.h"
#include "ai_infantry_fakes.h"
#include "ai_plan_fakes.h"
#include "bf3/ai/actionplan/conditions.h"
#include "bf3/ai/actionplan/control_wrappers.h"
#include "bf3/ai/actionplan/flow_control.h"
#include "bf3/ai/actionplan/infantry_actions.h"
#include "bf3/ai/actionplan/misc_actions.h"
#include "bf3/ai/actionplan/move_actions.h"
#include "bf3/ai/behaviour/c4.h"
#include "bf3/ai/behaviour/move_to_fixed.h"
#include "bf3/ai/behaviour/patterns.h"
#include "bf3/ai/behaviour/run_over.h"
#include "bf3/ai/behaviour/suicide.h"
#include "bf3/ai/behaviour/triggerable.h"
#include "bf3/ai/behaviour/weapon_choice.h"
#include "bf3/ai/bot/bot_main.h"
#include "bf3/ai/bot/bot_patterns.h"
#include "bf3/ai/bot/sensed_object.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/main/behaviour_manager.h"
#include "bf3/ai/strategic/strategic_object.h"
#include "bf3/core/gameplay/kit_def.h"
#include "bf3/host/ai_world.h"

#include <algorithm>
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
	mutable float friendly_radius = 0.0f;
	mutable float point_radius = 0.0f;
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
	bool inside_owned_control_point(AIStrategicObject *&r_object, const Vec3 &, float p_radius) const override {
		point_radius = p_radius;
		r_object = owned_point;
		return owned_point != nullptr;
	}
	bool friendlies_close_to(const Vec3 &, float p_radius, int) const override {
		friendly_radius = p_radius;
		return friendlies;
	}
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

uint32_t typed_soldier(test::Knowledge &r_knowledge, test::FakeObject &r_object, int p_side) {
	const uint32_t handle = r_knowledge.factory.request_information_real(
			kNoHandle, &r_object, 1u << uint32_t(InformationType::Soldier), 0.5f, r_knowledge.timer.tick, 30);
	r_object.handles[p_side] = handle;
	for (const PlugInRequest kind :
			{ PlugInRequest::Physical, PlugInRequest::Armament, PlugInRequest::Mobile, PlugInRequest::Unit }) {
		r_knowledge.factory.request_information_plug_in(handle, kind, true);
	}
	if (r_object.with_controls) {
		r_knowledge.factory.request_information_plug_in(handle, PlugInRequest::ControlInfo, true);
	}
	return handle;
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
		CHECK(move.max_distance() == 0.6f * 2.5f);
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

	TEST_CASE("BBRunOverSoldier and BBPRunOverSoldier: a fast vehicle urges 65 at a seen enemy soldier ahead that the "
			  "nav trace reaches; the plan is a fire wrapper around the run-over") {
		test::Knowledge knowledge;
		test::FakeObject hull;
		hull.with_controls = true;
		hull.legs.velocity = { 0.0f, 0.0f, 6.0f };
		test::FakeObject enemy;
		enemy.team = 2;
		enemy.where = { 0.0f, 0.0f, 20.0f };
		PatternRigBot rig;
		rig.known = &knowledge.information;
		rig.equipment = knowledge.soldier(hull, 1);
		const uint32_t target = typed_soldier(knowledge, enemy, 1);
		IPIMobile::ValidPos valid;
		valid.polygon = 11;
		valid.map = 0;
		valid.position = enemy.where;
		knowledge.information.information(target)->mobile()->set_last_valid_positions(valid, valid, valid);
		SensedObject sensed(target, true, true);
		rig.seen[target] = &sensed;
		std::unique_ptr<BBRunOverSoldier> behaviour =
				create_run_over_soldier(8, "BBPRunOverSoldier", 1, nullptr, nullptr);
		REQUIRE(behaviour->pattern() != nullptr);
		BBPRunOverSoldier &pattern = static_cast<BBPRunOverSoldier &>(*behaviour->pattern());

		CHECK(behaviour->calculate_urgency(rig, false, 1.0f) == 0.0f);
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 0.0f);
		CHECK_FALSE(pattern.is_initiated(3));
		hull.legs.velocity = { 0.0f, 0.0f, 12.0f };
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 0.0f);
		CHECK(rig.traces == 1);
		CHECK(pattern.is_initiated(3));
		CHECK(pattern.target(3) == kNoHandle);
		rig.trace_reaches = true;
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 65.0f);
		CHECK(behaviour->target_of(3) == target);
		CHECK(pattern.target(3) == target);
		enemy.where = { 20.0f, 0.0f, 0.0f };
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 0.0f);
		CHECK(rig.traces == 2);
		enemy.where = { 0.0f, 0.0f, 60.0f };
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 0.0f);
		enemy.where = { 0.0f, 0.0f, 20.0f };
		enemy.team = 1;
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 0.0f);
		enemy.team = 2;
		sensed.flags |= kSenseIndirect;
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 0.0f);
		sensed.flags &= ~uint32_t(kSenseIndirect);
		CHECK(rig.traces == 2);
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 65.0f);

		BAPStatement *const plan = behaviour->generate_plan(rig);
		REQUIRE(plan != nullptr);
		CHECK(shape(*plan) == "InfoWrapper(RunOverObject)");
		CHECK(plan->pattern_id() == 8);
		const BAPStatement &run_over = static_cast<const BAPInfoWrapper &>(*plan).statement();
		CHECK(static_cast<const BAPARunOverObject &>(run_over).run_over_controls() == 0x0Full);
		CHECK(static_cast<const BAPIWFire &>(*plan).target() == target);
		CHECK(static_cast<const BAPIWFire &>(*plan).weapon() == 4);
		CHECK(rig.control_resets == 1);
		CHECK(behaviour->generate_plan(rig) == plan);
		CHECK(rig.control_resets == 1);
		pattern.init(3, kNoHandle);
		behaviour->generate_plan(rig);
		CHECK(static_cast<const BAPIWFire &>(*rig.plan()).target() == kNoHandle);
		CHECK(rig.control_resets == 2);

		CHECK(behaviour->is_applicable(nullptr, rig));
		rig.down = true;
		CHECK_FALSE(behaviour->is_applicable(nullptr, rig));
	}

	TEST_CASE("BBC4 and BBPC4: place a charge at 500 inside an owned control point, blow a placed one at 100 when a "
			  "takeover runs at its area with no friendly near; the plan keys the C4 slot") {
		test::Knowledge knowledge;
		test::FakeObject soldier;
		soldier.with_controls = true;
		test::FakeWeapon second;
		test::FakeWeapon third;
		test::FakeWeapon charge;
		second.activation = 15;
		charge.kind = int(WeaponType::C4);
		charge.rounds = 2;
		charge.activation = 18;
		soldier.arms.list = { &soldier.rifle, &soldier.pistol, &second, &third, &charge };
		PatternRigBot rig;
		rig.known = &knowledge.information;
		rig.equipment = typed_soldier(knowledge, soldier, 1);
		AIStrategicObjectManager objects{ StrategicServices{} };
		REQUIRE(objects.create("a", { -10.0f, -10.0f }, { 0.0f, 0.0f }, 2.0f, 10.0f, std::string()));
		REQUIRE(objects.create("b", { 10.0f, 10.0f }, { 20.0f, 20.0f }, 2.0f, 10.0f, std::string()));
		AIStrategicObject *const a = objects.strategic_object(0);
		AIStrategicObject *const b = objects.strategic_object(1);
		std::unique_ptr<BBC4> behaviour = create_c4(9, "BBPC4", 0, nullptr, nullptr);
		REQUIRE(behaviour->pattern() != nullptr);
		BBPC4 &pattern = static_cast<BBPC4 &>(*behaviour->pattern());
		const Information *const info = knowledge.information.information(rig.equipment);

		CHECK(behaviour->is_applicable(info, rig));
		CHECK(behaviour->calculate_urgency(rig, false, 1.0f) == 0.0f);
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 0.0f);
		CHECK_FALSE(pattern.is_initiated(3));
		rig.owned_point = a;
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 500.0f);
		CHECK(rig.point_radius == 10.0f);
		CHECK(pattern.is_initiated(3));
		CHECK_FALSE(pattern.placed());
		CHECK(pattern.target() == a);

		BAPStatement *const plan = behaviour->generate_plan(rig);
		REQUIRE(plan != nullptr);
		CHECK(shape(*plan) == "InfoWrapper(Serial(ResetControls,Trigger,If(Trigger,-),Idle,Trigger,PlaceC4,Trigger))");
		CHECK(plan->pattern_id() == 9);
		CHECK(static_cast<const BAPIWFire &>(*plan).target() == kNoHandle);
		CHECK(rig.context.size() == 1);
		CHECK(rig.control_resets == 1);
		const auto &serial =
				static_cast<const BAPCombinerSerial &>(static_cast<const BAPInfoWrapper &>(*plan).statement());
		CHECK(static_cast<const BAPATrigger &>(serial.statement(1)).input_map() == PlayerInputMap(18));
		CHECK(static_cast<const BAPATrigger &>(serial.statement(1)).controls() == (uint64_t(1) << 18));
		CHECK_FALSE(static_cast<const BAPATrigger &>(serial.statement(1)).release_after_press());
		const BAPCondition *const idle = static_cast<const BAPAIdle &>(serial.statement(3)).condition();
		REQUIRE(idle != nullptr);
		REQUIRE(idle->condition_type() == BAPConditionType::Time);
		CHECK(static_cast<const BAPConTime &>(*idle).duration() == double(0.7f));
		const auto &detonate = static_cast<const BAPFlowCIf &>(serial.statement(2));
		CHECK(static_cast<const BAPATrigger &>(*detonate.true_statement()).release_after_press());
		CHECK(static_cast<const BAPATrigger &>(serial.statement(6)).input_map() == PlayerInputMap(15));
		CHECK(behaviour->generate_plan(rig) == plan);

		rig.charge.placed = true;
		rig.charge.object = a;
		rig.takeover = b;
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 0.0f);
		CHECK_FALSE(pattern.is_initiated(3));
		rig.takeover = a;
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 100.0f);
		CHECK(rig.friendly_radius == 15.0f);
		CHECK(pattern.placed());
		CHECK(pattern.target() == a);
		rig.friendlies = true;
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 0.0f);
		rig.charge.placement_type = 1;
		rig.friendlies = false;
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 0.0f);

		rig.charge = BotC4State{};
		charge.rounds = 0;
		CHECK_FALSE(behaviour->is_applicable(info, rig));
		CHECK(behaviour->calculate_urgency(rig, true, 1.0f) == 0.0f);
		charge.rounds = 2;
		rig.down = true;
		CHECK_FALSE(behaviour->is_applicable(info, rig));
	}

	TEST_CASE("BBPC4 keys the charge and then the primary weapon wherever the host's armament order puts a BF3 kit's "
			  "C4") {
		for (const core::gameplay::WeaponSlot slot : { core::gameplay::WeaponSlot::Gadget1,
					 core::gameplay::WeaponSlot::KitItem, core::gameplay::WeaponSlot::Gadget2 }) {
			CAPTURE(int(slot));
			const auto at = [](core::gameplay::WeaponSlot p_slot) {
				return size_t(
						std::find(host::kBf2ArmamentSlots.begin(), host::kBf2ArmamentSlots.end(), uint8_t(p_slot)) -
						host::kBf2ArmamentSlots.begin());
			};
			test::Knowledge knowledge;
			test::FakeObject soldier;
			soldier.with_controls = true;
			std::vector<test::FakeWeapon> held(host::kBf2ArmamentSlots.size());
			soldier.arms.list.clear();
			for (size_t i = 0; i < held.size(); ++i) {
				held[i].activation = int(PlayerInputMap::WeaponSelect1) + int(i);
				held[i].kind = i == at(slot) ? int(WeaponType::C4) : 0;
				soldier.arms.list.push_back(&held[i]);
			}
			PatternRigBot rig;
			rig.known = &knowledge.information;
			rig.equipment = typed_soldier(knowledge, soldier, 1);
			std::unique_ptr<BBC4> behaviour = create_c4(9, "BBPC4", 0, nullptr, nullptr);
			static_cast<BBPC4 &>(*behaviour->pattern()).init(3, false, nullptr);
			BAPStatement *const plan = behaviour->generate_plan(rig);
			REQUIRE(plan != nullptr);
			const auto &serial =
					static_cast<const BAPCombinerSerial &>(static_cast<const BAPInfoWrapper &>(*plan).statement());
			REQUIRE(serial.size() == 7);
			CHECK(static_cast<const BAPATrigger &>(serial.statement(1)).input_map() ==
					PlayerInputMap(held[at(slot)].activation));
			CHECK(static_cast<const BAPATrigger &>(serial.statement(6)).input_map() ==
					PlayerInputMap(held[at(core::gameplay::WeaponSlot::Primary)].activation));
		}
	}

	TEST_CASE(
			"BBMoveToFixed: never chosen itself; its waypoint urge feeds the move inclination and the goal the sensing "
			"agent") {
		struct FixedBot final : PatternBot {
			test::DirectInterpreter direct;
			uint32_t equipment = kNoHandle;
			const InformationManager *known = nullptr;
			WaypointList *list = nullptr;
			bool ordered = false;
			bool taking = false;
			float order_weight = 1.0f;
			float inclination = 0.0f;
			int told = 0;
			Vec3 told_goal{};
			float told_weight = 0.0f;
			BAPContext context;
			const PlanInterpreter &plan_interpreter() const override { return direct; }
			bool is_just_spawned() override { return false; }
			BotLodLevel lod_level() const override { return BotLodLevel::Full; }
			double game_time() const override { return 10.0; }
			InfantryBody *infantry() override { return nullptr; }
			uint32_t current_equipment() const override { return equipment; }
			const InformationManager *information() const override { return known; }
			uint32_t bot_id() const override { return 4; }
			BAPStatement *plan() const override { return nullptr; }
			bool has_plan() const override { return false; }
			void set_plan(std::unique_ptr<BAPStatement>) override {}
			BAPContext &script_context() override { return context; }
			WaypointList *waypoints() const override { return list; }
			bool is_ordered_behaviour(uint8_t p_index) const override { return ordered && p_index == 11; }
			bool is_taking_orders() const override { return taking; }
			float memory_order_weight() const override { return order_weight; }
			void add_to_move_inclination(float p_value) override { inclination += p_value; }
			void insert_behaviour_information(float p_weight, const Vec3 &p_goal, uint8_t p_index) override {
				++told;
				told_weight = p_weight;
				told_goal = p_goal;
				CHECK(p_index == 11);
			}
		} bot;
		test::Knowledge knowledge;
		test::FakeObject soldier;
		bot.known = &knowledge.information;
		bot.equipment = knowledge.soldier(soldier, 1);
		struct FixedList final : WaypointList {
			float value = 0.7f;
			float urgency(const Vec3 &, const WaypointBot &) override { return value; }
			bool goal_point(Vec3 &r_out) const override {
				r_out = { 5.0f, 0.0f, 7.0f };
				return true;
			}
			WaypointKind kind() const override { return WaypointKind::MoveTo; }
		} list;
		bot.list = &list;
		test::NullBot same;
		same.id = 4;
		std::unique_ptr<BBMoveToFixed> behaviour = create_move_to_fixed(11, 3);
		CHECK(behaviour->index() == 11);
		CHECK(behaviour->queue() == 3);
		CHECK(behaviour->pattern() == nullptr);
		CHECK(behaviour->has_changed_target(&same));
		CHECK(behaviour->calculate_urgency(bot, true, 1.0f) == 0.0f);
		CHECK(behaviour->urgency(&same) == 0.0f);
		CHECK(behaviour->move_urgency(4) == 0.7f);
		CHECK(behaviour->target_changed_of(4));
		CHECK(bot.inclination == 0.7f);
		CHECK(bot.told == 1);
		CHECK(bot.told_weight == 0.5f);
		CHECK(bot.told_goal.z == 7.0f);
		CHECK(behaviour->calculate_urgency(bot, false, 1.0f) == 0.0f);
		CHECK_FALSE(behaviour->target_changed_of(4));
		CHECK(bot.inclination == doctest::Approx(1.4f));
		CHECK(bot.told == 1);
		bot.ordered = true;
		bot.taking = true;
		bot.order_weight = 2.0f;
		list.clear_changed();
		behaviour->calculate_urgency(bot, true, 1.0f);
		CHECK(behaviour->move_urgency(4) == doctest::Approx(1.4f));
		CHECK_FALSE(behaviour->target_changed_of(4));
		list.value = 0.0f;
		behaviour->calculate_urgency(bot, true, 1.0f);
		CHECK(behaviour->move_urgency(4) == 0.0f);
		CHECK(bot.told == 2);
		CHECK_FALSE(behaviour->target_changed_of(4));
	}

	TEST_CASE("BotBehaviourManager: the ported behaviours' create functions are in the map by default") {
		AiSettings settings;
		BotBehaviourManager manager(settings);
		const char *const names[] = { "Suicide", "C4", "Triggerable", "MoveToFixed", "RunOverSoldier" };
		for (int id = 0; id < 5; ++id) {
			manager.set_behaviour_name(id, names[id]);
		}
		std::string message;
		struct Made {
			const char *behaviour;
			const char *function;
			const char *pattern;
			bool has_pattern;
		};
		const Made made[] = { { "Suicide", "BBSuicide", "BBPSuicide", true }, { "C4", "bbc4", "BBPC4", true },
			{ "Triggerable", "BBTriggerable", "BBPTriggerable", true },
			{ "MoveToFixed", "BBMoveToFixed", "BBPIdle", false } };
		for (const Made &m : made) {
			CHECK_MESSAGE(manager.create(m.behaviour, m.function, m.pattern, 2, "", nullptr, message) == 1, message);
			PatternBehaviour *const behaviour = manager.last_created();
			REQUIRE(behaviour != nullptr);
			CHECK(int(behaviour->index()) == manager.behaviour_id(m.behaviour));
			CHECK(behaviour->queue() == 2);
			CHECK((behaviour->pattern() != nullptr) == m.has_pattern);
		}
		CHECK(manager.create("RunOverSoldier", "BBRunOverSoldier", "BBPRunOverSoldier", 0, "", nullptr, message) == 0);
		CHECK(message.find("is off") != std::string::npos);
		settings.enable_vehicle_ai = true;
		CHECK(manager.create("RunOverSoldier", "BBRunOverSoldier", "BBPRunOverSoldier", 0, "", nullptr, message) == 1);
		REQUIRE(manager.last_created() != nullptr);
		CHECK(manager.last_created()->index() == 4);
		CHECK(manager.last_created()->pattern() != nullptr);
		CHECK(manager.create("Suicide", "BBRevive", "BBPRevive", 0, "", nullptr, message) == 0);
		CHECK(message == "'BBRevive' has no create function");
		manager.reset();
		CHECK(manager.last_created() == nullptr);
	}

	TEST_CASE("BotMain: a pattern behaviour joins the merge, its plan runs through the interpreter and presses the "
			  "body") {
		struct PressPattern final : BBPPattern {
			int built = 0;
			std::unique_ptr<BAPStatement> create_plan(PatternBot &r_bot) override {
				if (keeps_plan(r_bot, 9)) {
					return nullptr;
				}
				++built;
				return std::make_unique<BAPATrigger>(PlayerInputMap::WeaponSelect3, std::make_unique<BAPConTrue>(),
						std::make_unique<BAPConFalse>(), 0, 9, r_bot.game_time(), 0.0, true);
			}
		};
		struct PressBehaviour final : PatternBehaviour {
			explicit PressBehaviour(std::unique_ptr<PlanGenerator> p_pattern) :
					PatternBehaviour(11, 0, std::move(p_pattern), nullptr, nullptr) {}
			float value = 0.0f;
			int calls = 0;
			float calculate_urgency(PatternBot &r_bot, bool, float) override {
				++calls;
				urgency_[r_bot.bot_id()] = value;
				if (0.0f < value) {
					pattern_->force_initiated(r_bot.bot_id());
				} else {
					pattern_->un_init(r_bot.bot_id());
				}
				return value;
			}
		};
		test::FakeBody body;
		BehaviourTuning tuning;
		auto owned = std::make_unique<PressPattern>();
		PressPattern &pattern = *owned;
		PressBehaviour behaviour(std::move(owned));
		behaviour.value = 100.0f;

		BotMain unweighted(0, 2, 1, body, tuning);
		unweighted.add_pattern_behaviour(behaviour, 0.0f);
		unweighted.update_bot(true, true);
		unweighted.decision_making(sim::kTickSeconds);
		CHECK(behaviour.calls == 0);
		CHECK(unweighted.stats().pattern_refreshed[0] == 0);
		CHECK(unweighted.pattern_slot() == -1);
		CHECK(unweighted.behaviour() == InfantryBehaviour::Idle);

		BotMain bot(1, 3, 1, body, tuning);
		bot.add_pattern_behaviour(behaviour, 1.0f);
		REQUIRE(bot.patterns().slots().size() == 1);
		REQUIRE(bot.stats().pattern_chosen.size() == 1);
		bot.update_bot(true, true);
		bot.decision_making(sim::kTickSeconds);
		CHECK(behaviour.calls == 1);
		CHECK(bot.stats().pattern_refreshed[0] == 1);
		CHECK(bot.pattern_slot() == 0);
		CHECK(bot.has_plan());
		CHECK(bot.stats().pattern_chosen[0] == 1);
		CHECK(pattern.built == 1);
		REQUIRE(bot.patterns().plan() != nullptr);
		CHECK(bot.patterns().plan()->pattern_id() == 9);
		CHECK_FALSE(bot.is_idle());
		body.presses.clear();
		bot.plan_execution(sim::kTickSeconds);
		CHECK(std::count(body.presses.begin(), body.presses.end(), PlayerInputMap::WeaponSelect3) == 1);
		CHECK(bot.stats().pattern_plan_runs == 1);
		CHECK(body.began == InfantryActivity::Idle);
		CHECK(bot.has_plan());

		bot.decision_making(sim::kTickSeconds);
		CHECK(pattern.built == 1);
		CHECK(bot.stats().pattern_chosen[0] == 2);
		bot.plan_execution(sim::kTickSeconds);
		CHECK_FALSE(bot.has_plan());

		behaviour.value = 0.0f;
		PlanInput &controls = *bot.sensing_plan_bot().input();
		controls.set_input(PlayerInputMap::Fire, 1.0f);
		controls.set_input(PlayerInputMap::Action, 1.0f);
		bot.decision_making(sim::kTickSeconds);
		CHECK(controls.input(PlayerInputMap::Fire) == 0.0f);
		CHECK(controls.input(PlayerInputMap::Action) == 1.0f);
		CHECK(bot.pattern_slot() == -1);
		CHECK(bot.patterns().plan() == nullptr);
		CHECK(bot.behaviour() == InfantryBehaviour::Idle);
		CHECK(bot.stats().pattern_chosen[0] == 2);
	}

	TEST_CASE("BotPatterns::reset_all_controls releases each group apart: a ground vehicle's throttle follows its "
			  "speed, an aircraft's stays and a live soldier keeps his crouch and lie") {
		test::Knowledge knowledge;
		const auto typed = [&](test::FakeObject &r_object, InformationType p_type, bool p_mobile) {
			const uint32_t handle = knowledge.factory.request_information_real(
					kNoHandle, &r_object, 1u << uint32_t(p_type), 0.5f, knowledge.timer.tick, 30);
			if (p_mobile) {
				knowledge.factory.request_information_plug_in(handle, PlugInRequest::Mobile, true);
			}
			return handle;
		};
		test::FakeObject trooper;
		test::FakeObject hull;
		test::FakeObject jet;
		test::FakeObject crate;
		const uint32_t soldier = typed(trooper, InformationType::Soldier, true);
		const uint32_t ground = typed(hull, InformationType::Ground, true);
		const uint32_t air = typed(jet, InformationType::Air, true);
		const uint32_t fixed = typed(crate, InformationType::Fixed, false);
		trooper.legs.velocity = { 0.0f, 0.0f, 3.0f };

		test::FakeBody body;
		BehaviourTuning tuning;
		BotMain bot(1, 3, 1, body, tuning);
		BotPlan plan(body);
		plan.set_information(&knowledge.information);
		BotPatterns patterns(bot, plan);
		bot.update_bot(true, true);

		using In = PlayerInputMap;
		const std::vector<In> movement{ In::Sprint, In::Yaw, In::Pitch, In::Roll };
		const std::vector<In> look{ In::MouseLookX, In::MouseLookY };
		std::vector<In> actions{ In::Fire, In::AltFire, In::FlareFire, In::Use, In::Reload };
		for (int i = int(In::WeaponSelect1); i <= int(In::PositionSelect8); ++i) {
			actions.push_back(In(i));
		}
		const std::vector<In> pose{ In::Crouch, In::Lie };
		const auto changed = [&](bool p_movement, bool p_look, bool p_actions, std::map<In, float> p_expected) {
			for (size_t i = 0; i < kPlayerInputCount; ++i) {
				plan.input()->set_input(In(i), 1.0f);
			}
			patterns.reset_all_controls(p_movement, p_look, p_actions);
			std::vector<int> wrong;
			for (size_t i = 0; i < kPlayerInputCount; ++i) {
				const auto found = p_expected.find(In(i));
				const float want = found != p_expected.end() ? found->second : 1.0f;
				if (plan.input()->input(In(i)) != want) {
					wrong.push_back(int(i));
				}
			}
			return wrong;
		};
		const auto zeroes = [](std::initializer_list<const std::vector<In> *> p_groups) {
			std::map<In, float> out;
			for (const std::vector<In> *group : p_groups) {
				for (const In input : *group) {
					out[input] = 0.0f;
				}
			}
			return out;
		};
		const auto with = [](std::map<In, float> p_map, In p_input, float p_value) {
			p_map[p_input] = p_value;
			return p_map;
		};

		bot.set_current_equipment(soldier);
		CHECK(changed(false, false, false, {}).empty());
		CHECK(changed(true, false, false, with(zeroes({ &movement }), In::Throttle, 0.0f)).empty());
		CHECK(changed(false, true, false, zeroes({ &look })).empty());
		CHECK(changed(false, false, true, zeroes({ &actions })).empty());
		CHECK(changed(true, true, true, with(zeroes({ &movement, &look, &actions }), In::Throttle, 0.0f)).empty());
		bot.update_bot(false, false);
		CHECK(changed(false, false, true, zeroes({ &actions, &pose })).empty());
		bot.update_bot(true, true);

		bot.set_current_equipment(ground);
		hull.legs.velocity = { 0.0f, 0.0f, 0.5f };
		CHECK(changed(true, false, false, with(zeroes({ &movement }), In::Throttle, -0.25f)).empty());
		hull.legs.velocity = { 0.0f, 0.0f, 2.0f };
		CHECK(changed(true, false, false, with(zeroes({ &movement }), In::Throttle, -0.4f)).empty());
		hull.legs.velocity = { 0.0f, 0.0f, -2.0f };
		CHECK(changed(true, false, false, with(zeroes({ &movement }), In::Throttle, 0.4f)).empty());
		hull.legs.velocity = { 2.0f, 0.0f, 0.0f };
		CHECK(changed(true, false, false, with(zeroes({ &movement }), In::Throttle, -0.0f)).empty());
		CHECK(changed(false, false, true, zeroes({ &actions, &pose })).empty());

		bot.set_current_equipment(air);
		CHECK(changed(true, false, false, zeroes({ &movement })).empty());
		bot.set_current_equipment(fixed);
		CHECK(changed(true, false, false, with(zeroes({ &movement }), In::Throttle, 0.0f)).empty());
		bot.set_current_equipment(kNoHandle);
		CHECK(changed(true, false, true, with(zeroes({ &movement, &actions, &pose }), In::Throttle, 0.0f)).empty());
	}

	TEST_CASE("BotPatterns hands a pattern plan's fire wrapper and camera reads to the bot's BotPlan") {
		test::FakeBody body;
		BehaviourTuning tuning;
		BotMain bot(1, 3, 1, body, tuning);
		BotPlan plan(body);
		plan.bind(&bot);
		BotPatterns patterns(bot, plan);
		const Transform eye;
		plan.set_camera(&eye);
		CHECK(patterns.camera() == &eye);
		CHECK_FALSE(bot.is_firing());
		{
			BAPIWFire fire(patterns, 5, false, false, -1, -1,
					std::make_unique<BAPAIdle>(std::make_unique<BAPConFalse>(), 0, 1), 1);
			CHECK(bot.is_firing());
			CHECK(bot.firing_target() == 5);
			CHECK(patterns.firing_target() == 5);
			CHECK(patterns.firing_target_time() == bot.firing_target_time());
		}
		CHECK_FALSE(bot.is_firing());
		CHECK(bot.firing_target() == kNoHandle);
	}

	TEST_CASE("pattern_bindings: the behaviours an Infantry config binds after the eleven, with their pattern, mode, "
			  "curve and weight") {
		AiConfig config;
		config.settings.set_vehicle("Infantry");
		config.settings.set_vehicle("Tank");
		config.settings.basic_bot_weights.assign(14, 1.0f);
		config.settings.basic_bot_weights[11] = 2.0f;
		config.settings.vehicle_mods.assign(2, std::vector<float>(14, 1.0f));
		config.settings.vehicle_mods[0][11] = 1.5f;
		config.behaviours.assign(14, "x");
		config.behaviours[11] = "C4";
		config.behaviours[13] = "Suicide";
		config.urge_curves["Memory"] = UrgeCurveDef{ UrgeCurveDef::Kind::Linear, { 0.0f, 1.0f, 0.0f, 0.0f } };
		const auto bind = [&](int p_vehicle, int p_behaviour, const char *p_function, const char *p_pattern) {
			VehicleBehaviour b;
			b.vehicle = p_vehicle;
			b.behaviour = p_behaviour;
			b.create_function = p_function;
			b.pattern = p_pattern;
			b.mode = 2;
			b.urge_curve = "Memory";
			b.modifiers = "Unit";
			config.vehicle_behaviours.push_back(b);
		};
		bind(0, 4, "BBMoveTo", "BBPMoveTo");
		bind(0, 11, "BBC4", "BBPC4");
		bind(1, 12, "BBSuicide", "BBPSuicide");
		bind(0, 13, "BBSuicide", "BBPSuicide");
		const core::Result<std::vector<PatternBinding>> bound = pattern_bindings(config);
		REQUIRE(bound.ok());
		REQUIRE(bound->size() == 2);
		const PatternBinding &c4 = (*bound)[0];
		CHECK(c4.behaviour == 11);
		CHECK(c4.name == "C4");
		CHECK(c4.create_function == "BBC4");
		CHECK(c4.pattern == "BBPC4");
		CHECK(c4.mode == 2);
		CHECK(c4.urge_curve_name == "Memory");
		CHECK(c4.urge_curve.kind == UrgeCurveDef::Kind::Linear);
		CHECK(c4.weight == 3.0f);
		CHECK((*bound)[1].behaviour == 13);
		CHECK((*bound)[1].weight == 1.0f);

		AiSettings settings;
		BotBehaviourManager manager(settings);
		std::vector<PatternSlot> slots;
		REQUIRE(create_pattern_behaviours(manager, *bound, slots).ok());
		REQUIRE(slots.size() == 2);
		CHECK(slots[0].behaviour->index() == 11);
		CHECK(slots[0].weight == 3.0f);
		CHECK(slots[0].behaviour->pattern() != nullptr);
		CHECK(manager.behaviour_name(13) == "Suicide");
		CHECK(manager.urge_curve("Memory") != nullptr);

		config.urge_curves.clear();
		CHECK_FALSE(pattern_bindings(config).ok());
		std::vector<PatternBinding> unknown = *bound;
		unknown[0].create_function = "BBRevive";
		CHECK_FALSE(create_pattern_behaviours(manager, unknown, slots).ok());
	}
}
