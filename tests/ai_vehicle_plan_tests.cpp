#include <doctest/doctest.h>

#include "ai_bot_fake.h"
#include "ai_knowledge_fakes.h"
#include "bf3/ai/interpreter/bot_plan.h"

#include <memory>

using namespace bf3;
using namespace bf3::ai;

namespace {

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
}
