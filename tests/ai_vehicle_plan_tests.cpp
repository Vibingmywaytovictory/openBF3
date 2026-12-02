#include <doctest/doctest.h>

#include "ai_bot_fake.h"
#include "ai_knowledge_fakes.h"
#include "ai_plan_fakes.h"
#include "bf3/ai/actionplan/aim_actions.h"
#include "bf3/ai/actionplan/conditions.h"
#include "bf3/ai/actionplan/flow_control.h"
#include "bf3/ai/actionplan/misc_actions.h"
#include "bf3/ai/actionplan/vehicle_actions.h"
#include "bf3/ai/interpreter/bot_plan.h"
#include "bf3/ai/interpreter/control_functions.h"
#include "bf3/ai/interpreter/move_entries.h"
#include "bf3/ai/interpreter/turret_entries.h"
#include "bf3/ai/interpreter/vehicle_entries.h"

#include <memory>
#include <typeinfo>

using namespace bf3;
using namespace bf3::ai;
using namespace bf3::ai::test;

namespace {

struct VehicleBot final : PlanBot {
	const BAPInterpreter *interpreter = &vehicle_interpreter(PlanVehicle::Tank);
	uint32_t equipment = kNoHandle;
	const InformationManager *known = nullptr;
	PlanInput controls;
	int team = 1;
	const PlanInterpreter &plan_interpreter() const override { return *interpreter; }
	bool is_just_spawned() override { return false; }
	BotLodLevel lod_level() const override { return BotLodLevel::Full; }
	double game_time() const override { return 0.0; }
	InfantryBody *infantry() override { return nullptr; }
	uint32_t current_equipment() const override { return equipment; }
	const InformationManager *information() const override { return known; }
	PlanInput *input() override { return &controls; }
	int side() const override { return team; }

	struct Result {
		bool handled = false;
		bool ok = false;
		bool finished = false;
	};
	Result run(BAPStatement &r_statement) {
		Result r;
		r.handled = interpreter->execute(r_statement, *this, r.ok, r.finished);
		return r;
	}
};

struct Hull {
	test::Knowledge knowledge;
	test::FakeObject tank;
	test::FakeObject target;
	VehicleBot bot;
	Hull() {
		tank.with_controls = true;
		target.where = { 0.0f, 0.0f, 10.0f };
		bot.equipment = knowledge.soldier(tank, 1);
		bot.known = &knowledge.information;
	}
};

struct Seen final : PlanInterpreter {
	mutable uint32_t equipment = 0;
	mutable const InformationManager *information = nullptr;
	mutable int side = 0;
	mutable bool input = false;
	bool execute(BAPStatement &, PlanBot &r_bot, bool &r_ok, bool &r_finished) const override {
		equipment = r_bot.current_equipment();
		information = r_bot.information();
		side = r_bot.side();
		input = r_bot.input() != nullptr;
		r_ok = true;
		r_finished = false;
		return true;
	}
};

struct QuietBody final : InfantryBody {
	InfantrySenses sensed;
	sim::Tick tick() const override { return 0; }
	Vec3 position() const override { return {}; }
	void see() override {}
	void update_sensing() override {}
	const InfantrySenses &senses() const override { return sensed; }
	bool can_throw_grenade() const override { return false; }
	bool throw_grenade() override { return false; }
	bool take_cover() override { return false; }
	void wait_in_cover() override {}
	bool cover_recovered(bool) const override { return false; }
	bool cover_cleared() const override { return false; }
	bool cover_running() const override { return false; }
	void begin_plan(InfantryActivity) override {}
	bool move_to(MoveGoal, const Vec3 &) override { return false; }
	bool move_to_object(ObjectGoal) override { return false; }
	bool soldier_pose(PoseRequest) override { return false; }
	bool trigger(TriggerKind) override { return false; }
	bool sense(SenseFocus) override { return false; }
	bool end_plan() override { return true; }
	void reset_controls() override {}
};

}

TEST_SUITE("ai-interpreter") {
	TEST_CASE("PlanInput: BF2's input numbering, setInput's range, the mapped bits and mappedInput") {
		CHECK(int(PlayerInputMap::Fire) == 8);
		CHECK(int(PlayerInputMap::WeaponSelect1) == 14);
		CHECK(int(PlayerInputMap::PositionSelect8) == 30);
		CHECK(int(PlayerInputMap::AltFire) == 31);
		CHECK(int(PlayerInputMap::Lie) == 37);
		CHECK(int(PlayerInputMap::Crouch) == 38);
		CHECK(int(PlayerInputMap::FlareFire) == 47);
		PlanInput in;
		in.set_input(PlayerInputMap::Throttle, 0.5f);
		in.set_input(PlayerInputMap::None, 1.0f);
		CHECK(in.input(PlayerInputMap::Throttle) == 0.5f);
		CHECK(in.input(PlayerInputMap::None) == 0.0f);
		CHECK(in.mapped_input(PlayerInputMap::Throttle) == 0.0f);
		in.set_input_is_mapped(PlayerInputMap::Throttle, true);
		CHECK(in.mapped_input(PlayerInputMap::Throttle) == 0.5f);
		in.set_input_is_mapped(PlayerInputMap::None, true);
		CHECK(in.is_mapped(PlayerInputMap::Yaw));
		in.set_input_is_mapped(PlayerInputMap::Yaw, false);
		CHECK_FALSE(in.is_mapped(PlayerInputMap::Yaw));
	}

	TEST_CASE("BotPlan answers the bot's equipment, side and information and carries an input while it executes") {
		QuietBody body;
		Seen seen;
		test::NullBot bot;
		bot.equipment = 0x00020003u;
		bot.team = 2;
		InformationManager information;
		BotPlan plan(body, seen);
		plan.set_information(&information);
		CHECK(plan.information() == &information);
		CHECK(plan.current_equipment() == kNoHandle);
		plan.execute(&bot);
		CHECK(seen.equipment == 0x00020003u);
		CHECK(seen.side == 2);
		CHECK(seen.information == &information);
		CHECK(seen.input);
		CHECK(plan.time_increase() == doctest::Approx(sim::kTickSeconds));
	}

	TEST_CASE("BAPATurn statements: a direction, an object's offset from the equipment, and no body of their own") {
		Hull h;
		BAPATurnTowardsDirection fixed({ 1.0f, 0.0f, 0.0f }, 0.1f, std::make_unique<BAPConFalse>(), 1, 4);
		bool ok = false;
		CHECK(fixed.direction(ok).x == 1.0f);
		CHECK(ok);
		CHECK(fixed.id() == BAPStatementType::Turn);
		CHECK(fixed.controls() == 1u);
		CHECK(fixed.pattern_id() == 4);
		bool finished = false;
		CHECK_FALSE(fixed.execute(h.bot, ok, finished));
		CHECK_FALSE(ok);
		CHECK(finished);
		const uint32_t target = h.knowledge.soldier(h.target, 1);
		BAPATurnTowardsObject chase(h.bot, target, 0.1f, std::make_unique<BAPConFalse>(), 0, 0);
		const Vec3 d = chase.direction(ok);
		CHECK(ok);
		CHECK(d.z == doctest::Approx(10.0f));
		BAPATurnTowardsObject lost(h.bot, kNoHandle, 0.1f, std::make_unique<BAPConFalse>(), 0, 0);
		CHECK(lost.direction(ok).x == 1.0f);
		CHECK_FALSE(ok);
	}

	TEST_CASE("BAPARoll3d keeps the flat facing, the up axis and the altitude it started at, and runs no body") {
		Hull h;
		h.tank.transform.forward = { 0.0f, 0.6f, 0.8f };
		BAPARoll3d roll(h.bot, 1, 0.5f, 90.0f, std::make_unique<BAPConFalse>(), 7, 2);
		CHECK(roll.flat_facing().z == doctest::Approx(1.0f));
		CHECK(roll.flat_facing().y == 0.0f);
		CHECK(roll.start_up().y == 1.0f);
		CHECK(roll.max_speed() == 90.0f);
		CHECK(roll.direction() == 1);
		CHECK(roll.id() == BAPStatementType::Roll3d);
		bool ok = true;
		bool finished = false;
		CHECK_FALSE(roll.execute(h.bot, ok, finished));
		CHECK_FALSE(ok);
		CHECK(finished);
	}

	TEST_CASE("EntryTankTurnTo: turns on the drive controls past the turn speed, brakes inside it, ends on its end "
			  "condition, and fails without the equipment's mobile and control parts") {
		Hull h;
		BAPATurnTowardsDirection right({ 3.0f, 0.0f, 0.0f }, 0.0873f, std::make_unique<BAPConFalse>(), 0, 0);
		VehicleBot::Result r = h.bot.run(right);
		CHECK(r.handled);
		CHECK(r.ok);
		CHECK_FALSE(r.finished);
		CHECK(h.bot.controls.input(PlayerInputMap::Yaw) == 1.0f);
		CHECK(h.bot.controls.input(PlayerInputMap::Throttle) == doctest::Approx(0.5f));
		CHECK(right.speed_magnitude() == doctest::Approx(6.0f));
		CHECK(right.last_forward().z == 1.0f);
		h.tank.legs.velocity = { 0.0f, 0.0f, 2.0f };
		BAPATurnTowardsDirection ahead({ 0.0f, 0.0f, 5.0f }, 0.0873f, std::make_unique<BAPConFalse>(), 0, 0);
		r = h.bot.run(ahead);
		CHECK(r.ok);
		CHECK_FALSE(r.finished);
		CHECK(h.bot.controls.input(PlayerInputMap::Yaw) == 0.0f);
		CHECK(h.bot.controls.input(PlayerInputMap::Throttle) == doctest::Approx(-0.7f));
		BAPATurnTowardsDirection done({ 3.0f, 0.0f, 0.0f }, 0.1f, std::make_unique<BAPConTrue>(), 0, 0);
		r = h.bot.run(done);
		CHECK(r.ok);
		CHECK(r.finished);
		h.tank.with_controls = false;
		VehicleBot soldier;
		soldier.known = &h.knowledge.information;
		soldier.equipment = h.knowledge.soldier(h.tank, 1);
		r = soldier.run(right);
		CHECK_FALSE(r.ok);
		CHECK(r.finished);
		BAPATurnTowardsObject lost(h.bot, kNoHandle, 0.1f, std::make_unique<BAPConFalse>(), 0, 0);
		r = h.bot.run(lost);
		CHECK_FALSE(r.ok);
		CHECK(r.finished);
	}

	TEST_CASE("Entry*ResetControls: one input released by itself, else the groups; the car and tank brake against "
			  "the forward speed, the soldier levels his view") {
		Hull h;
		h.tank.legs.velocity = { 0.0f, 0.0f, -0.3f };
		BAPAResetControls fire(PlayerInputMap::Fire, 0);
		CHECK(fire.controls() == 256u);
		CHECK(BAPAResetControls(PlayerInputMap::Lie, 0).controls() == 32u);
		CHECK(BAPAResetControls(PlayerInputMap::AltFire, 0).controls() == 0xFFFFFFFF80000000ull);
		BAPAResetControls all(true, true, true, 0);
		CHECK(all.controls() == 0u);
		bool ok = false;
		bool finished = false;
		CHECK(all.execute(h.bot, ok, finished));
		CHECK(ok);
		CHECK(finished);
		for (const PlanVehicle vehicle : { PlanVehicle::Tank, PlanVehicle::Car }) {
			h.bot.interpreter = &vehicle_interpreter(vehicle);
			h.bot.controls.set_input(PlayerInputMap::Fire, 1.0f);
			h.bot.controls.set_input(PlayerInputMap::Yaw, 1.0f);
			VehicleBot::Result r = h.bot.run(fire);
			CHECK(r.ok);
			CHECK(r.finished);
			CHECK(h.bot.controls.input(PlayerInputMap::Fire) == 0.0f);
			CHECK(h.bot.controls.input(PlayerInputMap::Yaw) == 1.0f);
			h.bot.controls.set_input(PlayerInputMap::Fire, 1.0f);
			h.bot.controls.set_input(PlayerInputMap::Crouch, 1.0f);
			r = h.bot.run(all);
			CHECK(r.ok);
			CHECK(h.bot.controls.input(PlayerInputMap::Yaw) == 0.0f);
			CHECK(h.bot.controls.input(PlayerInputMap::Fire) == 0.0f);
			CHECK(h.bot.controls.input(PlayerInputMap::Crouch) == 0.0f);
			CHECK(h.bot.controls.input(PlayerInputMap::Throttle) == doctest::Approx(0.4f));
		}
		h.bot.interpreter = &vehicle_interpreter(PlanVehicle::Infantery);
		h.tank.transform.forward = { 0.0f, 0.6f, 0.8f };
		h.bot.controls.set_input(PlayerInputMap::Sprint, 1.0f);
		h.bot.controls.set_input(PlayerInputMap::FlareFire, 1.0f);
		const VehicleBot::Result r = h.bot.run(all);
		CHECK(r.ok);
		CHECK(r.finished);
		CHECK(h.bot.controls.input(PlayerInputMap::Sprint) == 0.0f);
		CHECK(h.bot.controls.input(PlayerInputMap::FlareFire) == 0.0f);
		CHECK(h.bot.controls.input(PlayerInputMap::MouseLookY) == doctest::Approx(-0.6f));
	}

	TEST_CASE("vehicle interpreters: one per control family, its own entries before the family-free ones, the "
			  "statements with a default body active") {
		CHECK(plan_entry_family("EntryTankTurnTo") == PlanVehicle::Tank);
		CHECK(plan_entry_family("EntryCarResetControls") == PlanVehicle::Car);
		CHECK(plan_entry_family("EntryHeliAimAt") == PlanVehicle::Heli);
		CHECK(plan_entry_family("EntrySoldierPose") == PlanVehicle::Infantery);
		CHECK_FALSE(plan_entry_family("EntryTriggerContinously").has_value());
		CHECK_FALSE(plan_entry_family("EntryMouseTurretAimAt").has_value());
		const BAPInterpreter &tank = vehicle_interpreter(PlanVehicle::Tank);
		const BAPInterpreter &car = vehicle_interpreter(PlanVehicle::Car);
		const BAPInterpreter &soldier = vehicle_interpreter(PlanVehicle::Infantery);
		CHECK(tank.entry(BAPStatementType::Turn, BotLodLevel::Full) != nullptr);
		CHECK(tank.entry(BAPStatementType::Turn, BotLodLevel::Light) != nullptr);
		CHECK(car.entry(BAPStatementType::Turn, BotLodLevel::Full) == nullptr);
		CHECK_FALSE(car.is_active(BAPStatementType::Turn, BotLodLevel::Full));
		CHECK(car.entry(BAPStatementType::ResetControls, BotLodLevel::Full) != nullptr);
		CHECK(tank.entry(BAPStatementType::ResetControls, BotLodLevel::Full) !=
				car.entry(BAPStatementType::ResetControls, BotLodLevel::Full));
		constexpr BotLodLevel full = BotLodLevel::Full;
		CHECK(dynamic_cast<const EntryTankMoveTo *>(tank.entry(BAPStatementType::MoveTo, full)) != nullptr);
		CHECK(dynamic_cast<const EntryCarMoveTo *>(car.entry(BAPStatementType::MoveTo, full)) != nullptr);
		CHECK(dynamic_cast<const EntryTankResetControls *>(tank.entry(BAPStatementType::ResetControls, full)) !=
				nullptr);
		CHECK(dynamic_cast<const EntryCarResetControls *>(car.entry(BAPStatementType::ResetControls, full)) != nullptr);
		CHECK(soldier.entry(BAPStatementType::SoldierPose, BotLodLevel::Full) != nullptr);
		CHECK(tank.entry(BAPStatementType::SoldierPose, BotLodLevel::Full) == nullptr);
		for (const PlanVehicle vehicle : { PlanVehicle::Infantery, PlanVehicle::Tank, PlanVehicle::Car,
					 PlanVehicle::Boat, PlanVehicle::Heli, PlanVehicle::Plane }) {
			const BAPInterpreter &interpreter = vehicle_interpreter(vehicle);
			for (const BAPStatementType type : { BAPStatementType::Trigger, BAPStatementType::TriggerContinously,
						 BAPStatementType::Sense, BAPStatementType::InfoWrapper }) {
				CHECK(interpreter.entry(type, BotLodLevel::Full) != nullptr);
			}
			for (const BAPStatementType type : { BAPStatementType::ICTurnLock, BAPStatementType::HonkHorn,
						 BAPStatementType::Revive, BAPStatementType::Parallel, BAPStatementType::WeaponWrapper }) {
				CHECK(interpreter.is_active(type, BotLodLevel::Full));
				CHECK(interpreter.entry(type, BotLodLevel::Full) == nullptr);
			}
			CHECK_FALSE(interpreter.is_active(BAPStatementType::PlaceC4, BotLodLevel::Full));
		}
		const PlanEntryKind *const mouse = find_plan_entry_kind("EntryMouseTurretAimAt");
		REQUIRE(mouse != nullptr);
		AiSettings settings;
		settings.enable_vehicle_ai = true;
		const std::unique_ptr<BAPEntry> key = create_plan_entry("EntryKeyTurretAimAt", settings);
		REQUIRE(key != nullptr);
		CHECK(typeid(*tank.entry(BAPStatementType::AimAt, BotLodLevel::Full)) != typeid(*key));
	}

	TEST_CASE(
			"ControlFunctions: the stepped angle and linear regulators, the limited angle regulators, the box and line "
			"intersections and the simple regulator") {
		float control = 0.0f;
		update_angle(0.5f, 0.0f, control, 1.0f, 0.0f, 1.0f, 0.1f);
		CHECK(control == doctest::Approx(-1.0f));
		control = 0.0f;
		update_angle(0.001f, 0.0f, control, 1.0f, 0.0f, 1.0f, 0.1f);
		CHECK(control == 0.0f);
		control = 0.0f;
		update_angle(0.03f, 0.0f, control, 1.0f, 0.0f, 1.0f, 0.1f);
		CHECK(control == doctest::Approx(-0.03f * 11.4591551f * 0.1f));
		control = 0.0f;
		update_linear(10.0f, 0.0f, 0.0f, control, 1.0f, 0.0f, 1.0f, 0.1f);
		CHECK(control == doctest::Approx(-1.0f));
		control = 0.0f;
		update_angle_outer_limit(0.5f, 0.0f, control, 1.0f, 0.0f, 10.0f, 0.0f, 1.0f, 0.1f);
		CHECK(control < 0.0f);
		control = 0.0f;
		update_angle_acceleration_limit(0.001f, 0.0f, control, 1.0f, 0.0f, 10.0f, 1.0f, 0.1f);
		CHECK(control == 0.0f);
		Vec2 out{};
		CHECK(get_intersection({ 0.0f, 0.0f }, { 4.0f, 4.0f }, { 0.0f, 1.0f }, { 2.0f, 2.0f }, out) == 1);
		CHECK(get_intersection({ 0.0f, 0.0f }, { 4.0f, 4.0f }, { 0.0f, 1.0f }, { 5.0f, 2.0f }, out) == 0);
		Vec2 lo{};
		Vec2 hi{};
		CHECK(get_box_intersections({ 0.0f, 0.0f }, { 4.0f, 4.0f }, { 2.0f, 2.0f }, { 6.0f, 6.0f }, lo, hi) == 1);
		CHECK(lo.x == 2.0f);
		CHECK(hi.x == 4.0f);
		CHECK(get_box_intersections({ 0.0f, 0.0f }, { 1.0f, 1.0f }, { 2.0f, 2.0f }, { 3.0f, 3.0f }, lo, hi) == 0);
		bool segment = false;
		CHECK(get_line_intersections(
					  { 0.0f, 0.0f }, { 4.0f, 0.0f }, { 1.0f, 0.0f }, { 6.0f, 0.0f }, lo, hi, segment, 0, 0) == 1);
		CHECK(segment);
		CHECK(is_in_box({ 1.0f, 1.0f }, { 0.0f, 0.0f }, { 2.0f, 2.0f }));
		CHECK_FALSE(is_in_box({ 3.0f, 1.0f }, { 0.0f, 0.0f }, { 2.0f, 2.0f }));
		simple_reg(5.0f, 0.0f, control);
		CHECK(control == 1.0f);
		simple_reg(0.3f, 0.0f, control);
		CHECK(control == doctest::Approx(0.3f));
		change_reg(3.0f, control);
		CHECK(control == 1.0f);
		float previous = 0.0f;
		float rate = 0.0f;
		float change = 0.0f;
		float gain = 1.0f;
		control = 0.0f;
		regulator(10.0f, 0.0f, previous, rate, change, gain, 1.0f, control, 0.1f);
		CHECK(control == 1.0f);
		CHECK(signed_angle_xz({ 0.0f, 0.0f, 1.0f }, { 1.0f, 0.0f, 0.0f }) == doctest::Approx(1.5707964f));
		CHECK(signed_angle_yz({ 0.0f, 0.0f, 1.0f }, { 0.0f, 1.0f, 0.0f }) == doctest::Approx(1.5707964f));
	}

	TEST_CASE("turret entries: the mouse aim and look drive the look inputs towards the target, the key aim regulates "
			  "the aim inputs, trigger continuously holds its input, the info wrapper runs its child") {
		Scene s;
		s.bot.sensed = true;
		s.bot.record.flags = kSensedVisible;
		s.them.where = { 20.0f, 0.0f, 20.0f };
		s.them.transform.trans = s.them.where;
		BAPAAimAtObject aim(s.bot, s.target, {}, std::make_unique<BAPConFalse>(), 0, 0, false);
		const EntryMouseTurretAimAt mouse_aim;
		bool ok = false;
		bool finished = false;
		CHECK(mouse_aim.execute(aim, s.bot, ok, finished));
		CHECK(ok);
		CHECK_FALSE(finished);
		CHECK(s.bot.controls.input(PlayerInputMap::MouseLookX) != 0.0f);
		CHECK(aim.last_yaw_error != 0.0f);
		BAPAAimAtObject done_aim(s.bot, s.target, {}, std::make_unique<BAPConTrue>(), 0, 0, false);
		CHECK(mouse_aim.execute(done_aim, s.bot, ok, finished));
		CHECK(finished);
		CHECK(done_aim.last_yaw_error == doctest::Approx(3.14159274f));

		s.bot.controls.set_input(PlayerInputMap::MouseLookX, 0.0f);
		BAPALookAtPoint look({ -10.0f, 0.0f, 10.0f }, s.bot, 0.0f, std::make_unique<BAPConFalse>(), 0, 0);
		const EntryMouseTurretLookAt mouse_look;
		CHECK(mouse_look.execute(look, s.bot, ok, finished));
		CHECK(ok);
		CHECK(s.bot.controls.input(PlayerInputMap::MouseLookX) > 0.0f);
		CHECK(look.deviation == doctest::Approx(0.7853982f));

		s.bot.controls.set_input_is_mapped(PlayerInputMap::MouseLookX, true);
		s.bot.controls.set_input_is_mapped(PlayerInputMap::MouseLookY, true);
		BAPAAimAtObject key(s.bot, s.target, {}, std::make_unique<BAPConFalse>(), 0, 0, false);
		const EntryKeyTurretAimAt key_aim;
		CHECK(key_aim.execute(key, s.bot, ok, finished));
		CHECK(ok);
		CHECK(s.bot.controls.input(PlayerInputMap::MouseLookX) > 0.0f);
		CHECK(key.last_yaw_error == doctest::Approx(-0.7853982f).epsilon(0.01));

		bool start = true;
		struct Flag final : BAPCondition {
			const bool *value;
			explicit Flag(const bool &p_value) : value(&p_value) {}
			bool evaluate(PlanBot &) override { return *value; }
			BAPConditionType condition_type() const override { return BAPConditionType::Generic1Arg; }
		};
		BAPATriggerContinously hold(PlayerInputMap::Fire, std::make_unique<Flag>(start),
				std::make_unique<BAPConFalse>(), nullptr, 0, 0, s.bot.now, 0.0);
		const EntryTriggerContinously trigger;
		CHECK(trigger.execute(hold, s.bot, ok, finished));
		CHECK(s.bot.controls.input(PlayerInputMap::Fire) == 1.0f);
		CHECK(hold.started);
		start = false;
		CHECK(trigger.execute(hold, s.bot, ok, finished));
		CHECK(s.bot.controls.input(PlayerInputMap::Fire) == 1.0f);
		BAPATriggerContinously abort(PlayerInputMap::Fire, std::make_unique<BAPConTrue>(), nullptr,
				std::make_unique<BAPConTrue>(), 0, 0, s.bot.now, 0.0);
		CHECK(trigger.execute(abort, s.bot, ok, finished));
		CHECK(finished);

		BAPInfoWrapper wrapped(std::make_unique<BAPADebug>(1), 0);
		const EntryInfoWrapper info;
		ok = false;
		finished = false;
		CHECK(info.execute(wrapped, s.bot, ok, finished));
		CHECK(ok);
		CHECK(finished);

		BAPAMergeSoldierInputs merge(0);
		s.bot.senses.move = { 1.0f, 0.0f };
		s.bot.controls.set_input_is_mapped(PlayerInputMap::Throttle, true);
		s.bot.controls.set_input(PlayerInputMap::Throttle, 1.0f);
		CHECK(run(merge, s.bot).finished);
		CHECK(s.bot.controls.input(PlayerInputMap::Yaw) == doctest::Approx(1.0f));
		CHECK(s.bot.controls.input(PlayerInputMap::Throttle) == doctest::Approx(0.0f));
	}
}
