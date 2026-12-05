#include <doctest/doctest.h>

#include "ai_infantry_fakes.h"
#include "ai_knowledge_fakes.h"
#include "ai_shipped_config.h"
#include "bf3/ai/behaviour/behaviours.h"
#include "bf3/ai/behaviour/curves.h"
#include "bf3/ai/behaviour/urgency_merger.h"
#include "bf3/ai/bot/bot_main.h"
#include "bf3/ai/bot/bot_memory.h"
#include "bf3/ai/bot/communication_agent.h"
#include "bf3/ai/bot/waypoints.h"
#include "bf3/ai/interpreter/bot_plan.h"
#include "bf3/ai/main/ai_random.h"
#include "bf3/ai/squad/squad_world.h"
#include "bf3/ai/vehicle/vehicle_change.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

using namespace bf3;
using namespace bf3::ai;
using bf3::ai::test::FakeBody;
using bf3::ai::test::FakeObject;
using bf3::ai::test::Knowledge;

namespace {

struct Generator final : UrgencyGenerator {
	float value = 0.0f;
	float active = 0.0f;
	bool target = false;
	bool quotient = false;
	int quotient_calls = 0;
	int target_calls = 0;
	float urgency(Bot *) override { return value; }
	float active_urgency(Bot *) override { return active; }
	float update_active_urgency(Bot *) override {
		active = value;
		return active;
	}
	bool has_changed_target(Bot *) override {
		++target_calls;
		return target;
	}
	bool quotient_changed(Bot *, float, float) override {
		++quotient_calls;
		return quotient;
	}
	bool has_changed(Bot *, float, float) override { return target && quotient; }
	UrgencyGenerator *chosen_generator() override { return this; }
	void reset(Bot *) override { value = active = 0.0f; }
};

struct Level final : BotBehaviour {
	float level = 0.0f;
	Level(const UrgeCurve &p_curve, InfantryBody &r_body) : BotBehaviour(InfantryBehaviour::Idle, p_curve, r_body) {}
	bool plan(BotPlan &, bool) override { return true; }

protected:
	float situation() override { return level; }
};

struct Areas final : WaypointAreas {
	bool held = false;
	int inside_area = -1;
	mutable int randomized = 0;
	bool exists(int p_area) const override { return p_area == 3; }
	bool owned(int, int) const override { return held; }
	bool inside(int p_area, const Vec3 &) const override { return p_area == inside_area; }
	float size(int, int) const override { return 6.0f; }
	void randomize_position(int, int, float, Vec3 &r_position) const override {
		++randomized;
		r_position.x += 40.0f;
	}
};
struct Voices final : RadioVoices {
	std::vector<int> voiced{ kRadioCallForMedic };
	bool settings(int p_type, RadioMessageSettings &r_settings) const override {
		if (std::find(voiced.begin(), voiced.end(), p_type) == voiced.end()) {
			return false;
		}
		r_settings = p_type == kRadioCallForMedic ? RadioMessageSettings{ p_type, 0.75f, 8.5f, 8.0f }
												  : RadioMessageSettings{ p_type, 1.0f, 0.0f, 0.0f };
		return true;
	}
};

struct IdlePlayer final : SquadPlayer {
	int player = 5;
	AiObject *vehicle = nullptr;
	int id() const override { return player; }
	bool is_ai() const override { return false; }
	bool is_alive() const override { return true; }
	bool is_man_down() const override { return false; }
	int side() const override { return 1; }
	int spawn_group() const override { return 0; }
	int spawn_kit() const override { return 0; }
	AiObject *soldier() const override { return vehicle; }
	AiObject *current_vehicle() const override { return vehicle; }
};

struct IdleSender final : SquadBot {
	CommunicationAgent *agent = nullptr;
	void set_squad_member(SquadMember *) override {}
	bool join_squad(int) override { return false; }
	void set_squad_goal(const SquadGoal &) override {}
	CommunicationAgent *communication() const override { return agent; }
};

struct IdleWorld final : SquadWorld {
	IdlePlayer *caller = nullptr;
	IdlePlayer *driver = nullptr;
	IdleSender *sender_bot = nullptr;
	int max_number_of_squads() const override { return 0; }
	int max_number_of_squad_members() const override { return 0; }
	sim::Tick game_tick() const override { return 0; }
	SquadPlayer *player(int p_player_id) const override {
		if (caller != nullptr && caller->player == p_player_id) {
			return caller;
		}
		return driver != nullptr && driver->player == p_player_id ? driver : nullptr;
	}
	std::vector<SquadPlayer *> all_players() const override { return {}; }
	SquadBot *bot_from_player_id(int p_player_id) const override {
		return caller != nullptr && caller->player == p_player_id ? sender_bot : nullptr;
	}
	bool is_valid_position(const Vec3 &) const override { return true; }
};

struct Hub final : RadioComm {
	struct Sent {
		int sender = -1;
		int side = 0;
		RadioMessage message;
	};
	std::vector<Sent> sent;
	void send_radio_message(int p_sender, int p_side, const RadioMessage &p_message) override {
		sent.push_back({ p_sender, p_side, p_message });
	}
};
}

TEST_SUITE("ai-behaviour") {
	TEST_CASE("UrgencyMerger: the strictly most urgent generator wins on update; none above zero chooses none") {
		Generator a, b, c;
		UrgencyMerger merger({ &a, nullptr, &b, &c });
		CHECK(merger.size() == 4);
		CHECK(merger.chosen_generator() == nullptr);
		CHECK(merger.urgency(nullptr) == 0.0f);
		CHECK(merger.active_urgency(nullptr) == 0.0f);
		a.value = 2.0f;
		b.value = 3.0f;
		c.value = 3.0f;
		CHECK(merger.urgency(nullptr) == 0.0f);
		CHECK(merger.update_active_urgency(nullptr) == 3.0f);
		CHECK(merger.chosen_generator() == &b);
		CHECK(a.active == 2.0f);
		CHECK(c.active == 3.0f);
		b.value = 1.0f;
		CHECK(merger.urgency(nullptr) == 1.0f);
		CHECK(merger.active_urgency(nullptr) == 3.0f);
		a.value = b.value = c.value = 0.0f;
		CHECK(merger.update_active_urgency(nullptr) == 0.0f);
		CHECK(merger.chosen_generator() == nullptr);
		a.value = -1.0f;
		CHECK(merger.update_active_urgency(nullptr) == 0.0f);
		CHECK(merger.chosen_generator() == nullptr);
	}

	TEST_CASE("RandomSquareMerger: a draw over the squared urgencies walks the plain ones; a walk run through keeps "
			  "the last generator above a 0.01 share") {
		Generator a, b, c;
		AIRandom random(AIRandom::seed_for(11, 2));
		random.init();
		RandomSquareMerger merger({ &a, nullptr, &b, &c }, random);
		a.value = 3.0f;
		b.value = 1.0f;
		int first = 0;
		int second = 0;
		for (int i = 0; i < 2000; ++i) {
			const float u = merger.update_active_urgency(nullptr);
			if (merger.chosen_generator() == &a) {
				CHECK(u == 3.0f);
				++first;
			} else {
				REQUIRE(merger.chosen_generator() == &b);
				CHECK(u == 1.0f);
				++second;
			}
		}
		CHECK(first + second == 2000);
		CHECK(first > 500);
		CHECK(first < 700);
		AIRandom replay(AIRandom::seed_for(11, 2));
		replay.init();
		int replayed = 0;
		for (int i = 0; i < 2000; ++i) {
			if (float(replay.next()) * 2.3283064e-10f * 10.0f <= 3.0f) {
				++replayed;
			}
		}
		CHECK(first == replayed);
		a.value = b.value = 0.0f;
		CHECK(merger.update_active_urgency(nullptr) == 0.0f);
		CHECK(merger.chosen_generator() == nullptr);
	}

	TEST_CASE("UrgencyMerger: hasChanged is any quotient or target change, the other two every generator's") {
		Generator a, b;
		UrgencyMerger merger({ &a, nullptr, &b });
		CHECK_FALSE(merger.has_changed(nullptr, 0.87f, 1.15f));
		CHECK(a.quotient_calls == 1);
		CHECK(b.quotient_calls == 1);
		b.target = true;
		CHECK(merger.has_changed(nullptr, 0.87f, 1.15f));
		a.quotient = true;
		b.target = false;
		const int b_calls = b.quotient_calls;
		CHECK(merger.has_changed(nullptr, 0.87f, 1.15f));
		CHECK(b.quotient_calls == b_calls);
		CHECK_FALSE(merger.quotient_changed(nullptr, 0.87f, 1.15f));
		b.quotient = true;
		CHECK(merger.quotient_changed(nullptr, 0.87f, 1.15f));
		CHECK_FALSE(merger.has_changed_target(nullptr));
		const int b_targets = b.target_calls;
		a.target = false;
		CHECK_FALSE(merger.has_changed_target(nullptr));
		CHECK(b.target_calls == b_targets);
		a.target = b.target = true;
		CHECK(merger.has_changed_target(nullptr));
		UrgencyMerger empty({});
		CHECK(empty.has_changed_target(nullptr));
		CHECK(empty.quotient_changed(nullptr, 0.87f, 1.15f));
		CHECK_FALSE(empty.has_changed(nullptr, 0.87f, 1.15f));
		a.value = 5.0f;
		merger.reset(nullptr);
		CHECK(a.value == 0.0f);
	}

	TEST_CASE("BotBehaviour: the urgency is the situation times the modifier; its quotient against the active one") {
		FakeBody body;
		const UCLinear curve(2.0f, 0.0f);
		Level b(curve, body);
		b.reset(nullptr);
		CHECK(b.urgency(nullptr) == 0.0f);
		CHECK(b.active_urgency(nullptr) == doctest::Approx(1e-4f));
		CHECK(b.has_changed_target(nullptr));
		CHECK(b.quotient_changed(nullptr, 0.87f, 1.15f));
		b.level = 0.5f;
		CHECK(b.calculate_urgency(nullptr, 6.0f) == doctest::Approx(3.0f));
		CHECK_FALSE(b.has_changed_target(nullptr));
		CHECK(b.urgency(nullptr) == doctest::Approx(3.0f));
		CHECK(b.update_active_urgency(nullptr) == doctest::Approx(3.0f));
		CHECK_FALSE(b.quotient_changed(nullptr, 0.87f, 1.15f));
		CHECK_FALSE(b.has_changed(nullptr, 0.87f, 1.15f));
		b.calculate_urgency(nullptr, 6.8f);
		CHECK_FALSE(b.quotient_changed(nullptr, 0.87f, 1.15f));
		b.calculate_urgency(nullptr, 7.0f);
		CHECK(b.quotient_changed(nullptr, 0.87f, 1.15f));
		CHECK_FALSE(b.has_changed(nullptr, 0.87f, 1.15f));
		b.calculate_urgency(nullptr, 5.3f);
		CHECK_FALSE(b.quotient_changed(nullptr, 0.87f, 1.15f));
		b.calculate_urgency(nullptr, 5.1f);
		CHECK(b.quotient_changed(nullptr, 0.87f, 1.15f));
		b.level = 0.0f;
		CHECK(b.calculate_urgency(nullptr, 6.0f) == 0.0f);
		CHECK(b.quotient_changed(nullptr, 0.87f, 1.15f));
		b.update_active_urgency(nullptr);
		CHECK_FALSE(b.quotient_changed(nullptr, 0.87f, 1.15f));
		b.level = 1.0f;
		b.calculate_urgency(nullptr, 1.0f);
		CHECK(b.quotient_changed(nullptr, 0.87f, 1.15f));
		b.refuse(body.now);
		CHECK(b.calculate_urgency(nullptr, 1.0f) == 0.0f);
		body.now += 1;
		CHECK(b.calculate_urgency(nullptr, 1.0f) == doctest::Approx(1.0f));
		CHECK(&b.urge_curve() == &curve);
		b.reset(nullptr);
		CHECK(b.urgency(nullptr) == 0.0f);
		CHECK(b.active_urgency(nullptr) == doctest::Approx(1e-4f));
	}

	TEST_CASE("BotMemory: the remembered behaviour's urge curve at the seconds since it was chosen, 1 for the others") {
		FakeBody body;
		const UCLinear curve(-0.5f, 2.0f);
		Level b(curve, body);
		BotMemory memory;
		CHECK(memory.last_behaviour == -1);
		CHECK(memory.modify_behaviour_urgency(b, 10.0) == 1.0f);
		memory.last_behaviour = int(InfantryBehaviour::Idle);
		memory.chosen_time = 9.0;
		CHECK(memory.modify_behaviour_urgency(b, 10.0) == doctest::Approx(1.5f));
		CHECK(memory.modify_behaviour_urgency(b, 13.0) == 0.0f);
		memory.last_behaviour = int(InfantryBehaviour::Random);
		CHECK(memory.modify_behaviour_urgency(b, 10.0) == 1.0f);
	}

	TEST_CASE("BBMoveTo: a squad member fleeing artillery inside its danger zone moves at urgency 1000 times the "
			  "modifier, over a fight (OpenBF2 BBMoveTo.cpp calculateUrgency)") {
		FakeBody body;
		body.s.navigable = true;
		BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		BotMain bot(0, 3, 1, body, tuning);
		bot.update_bot(true, true);
		const float far = tuning.squad_far_m;
		SquadGoal g;
		g.kind = SquadGoalKind::SquadTarget;
		g.position = { 0.64f * far, 0.0f, 0.0f };
		bot.set_squad_goal(g);
		body.now += 1;
		bot.decision_making(sim::kTickSeconds);
		const float modifier = bot.weighted_urgency(InfantryBehaviour::MoveTo) / 0.64f;
		REQUIRE(modifier > 0.0f);
		g.avoiding_artillery = true;
		bot.set_squad_goal(g);
		body.s.blind_fire = true;
		body.now += 1;
		bot.decision_making(sim::kTickSeconds);
		CHECK(bot.behaviour() == InfantryBehaviour::MoveTo);
		CHECK(bot.weighted_urgency(InfantryBehaviour::MoveTo) == doctest::Approx(1000.0f * modifier));
	}

	TEST_CASE(
			"BBRandom (OpenBF2 BBRandom.cpp calculateUrgency @c47317b): only a flagged grenade warning urges, at 1000 "
			"whatever the modifier, from the grenade's time to 5 s after it; without it the pattern is uninitiated "
			"and no plan is built") {
		FakeBody body;
		BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		BotMain bot(0, 3, 1, body, tuning);
		bot.update_bot(true, true);
		const UCLinear curve(0.0f, 1.0f);
		BBRandom b(curve, body, bot);
		body.s.navigable = true;
		CHECK(b.calculate_urgency(nullptr, 3.0f) == 0.0f);
		CHECK_FALSE(b.is_initiated());
		BotPlan plan(body);
		CHECK_FALSE(b.plan(plan, false));
		const double start = double(body.now) * sim::kTickSeconds;
		bot.set_grenade_warning({ 1.0f, 0.0f, 0.0f }, start, false);
		CHECK(b.calculate_urgency(nullptr, 3.0f) == 0.0f);
		CHECK_FALSE(b.grenade_warning());
		bot.set_grenade_warning({ 1.0f, 0.0f, 0.0f }, start, true);
		CHECK(b.calculate_urgency(nullptr, 3.0f) == 0.0f);
		CHECK(b.grenade_warning());
		body.now += sim::seconds_to_ticks(2.0f);
		CHECK(b.calculate_urgency(nullptr, 3.0f) == 0.0f);
		body.now += sim::seconds_to_ticks(1.0f);
		CHECK(b.calculate_urgency(nullptr, 3.0f) == 1000.0f);
		CHECK(b.is_initiated());
		CHECK(b.plan(plan, false));
		CHECK(b.calculate_urgency(false) == 1000.0f);
		body.now += sim::seconds_to_ticks(5.5f);
		CHECK(b.calculate_urgency(nullptr, 3.0f) == 1000.0f);
		CHECK_FALSE(b.grenade_warning());
		CHECK(b.calculate_urgency(nullptr, 3.0f) == 0.0f);
		CHECK_FALSE(b.is_initiated());
		CHECK(b.calculate_urgency(false) == 0.0f);
	}

	TEST_CASE("BBIdle::calculateUrgency (OpenBF2 BBIdle.cpp @c47317b): on foot the bot idles at the modifier; a "
			  "damaged vehicle told it is repaired waits at 60 x the modifier and stops after 3 s, then acknowledges a "
			  "gain over 0.25 once; a soldier's pickup offer within 25 m is waited for at the modifier times the "
			  "offer's; a horn call from the bot's own vehicle is answered") {
		FakeBody body;
		BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		BotMain bot(0, 3, 1, body, tuning);
		bot.update_bot(true, true);
		Voices voices;
		Hub hub;
		bot.attach_communication(voices, hub);
		CommunicationAgent &agent = *bot.communication();
		Knowledge k;
		bot.set_plan_information(&k.information);
		IdleWorld world;
		bot.set_players(&world);
		const UCLinear curve(0.0f, 1.0f);
		BBIdle idle(curve, body, bot);

		FakeObject man;
		const uint32_t man_info = k.factory.request_information_real(
				kNoHandle, &man, 1u << uint32_t(InformationType::Soldier), 0.5f, k.timer.tick, 30);
		man.handles[1] = man_info;
		k.factory.request_information_plug_in(man_info, PlugInRequest::Mobile, true);
		k.factory.request_information_plug_in(man_info, PlugInRequest::Physical, true);
		bot.set_current_equipment(man_info);
		man.body.hp = 10.0f;
		bot.set_is_repaired(true);
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 2.0f);
		CHECK_FALSE(bot.should_wait_for_repairs());
		CHECK_FALSE(bot.is_repaired());

		FakeObject tank;
		tank.primary = true;
		tank.root = &tank;
		tank.body.hp = 50.0f;
		const uint32_t tank_info = k.soldier(tank, 1);
		bot.set_current_equipment(tank_info);
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 2.0f);
		CHECK_FALSE(bot.should_wait_for_repairs());
		bot.set_is_repaired(true);
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 120.0f);
		CHECK(bot.should_wait_for_repairs());
		CHECK(idle.wait_start_time() == double(body.now) * sim::kTickSeconds);
		CHECK(idle.health_at_wait_start() == 0.5f);
		body.now += sim::seconds_to_ticks(3.5f);
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 120.0f);
		CHECK_FALSE(bot.is_repaired());
		tank.body.hp = 80.0f;
		const size_t queued = agent.queued();
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 2.0f);
		CHECK_FALSE(bot.should_wait_for_repairs());
		REQUIRE(agent.queued() == queued + 1u);
		RadioMessage told;
		REQUIRE(agent.peek_radio_message(told));
		CHECK(told.type == 8);
		CHECK(told.channel == kRadioChannelVehicle);
		CHECK(idle.health_at_wait_start() == 0.0f);
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 2.0f);
		CHECK(agent.queued() == queued + 1u);

		FakeObject carrier;
		carrier.where = { 20.0f, 0.0f, 0.0f };
		const uint32_t carrier_info = k.factory.request_information_real(
				kNoHandle, &carrier, 1u << uint32_t(InformationType::Soldier), 0.5f, k.timer.tick, 30);
		carrier.handles[1] = carrier_info;
		IdlePlayer caller;
		caller.vehicle = &carrier;
		world.caller = &caller;
		RadioMessageSettings offer;
		offer.type = 2;
		offer.modifier = 1.5f;
		agent.receive_radio_message(offer, caller.player, false, double(body.now) * sim::kTickSeconds);
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 3.0f);
		CHECK(idle.pickup_player() == caller.player);
		CHECK(idle.waiting_for_pickup());
		carrier.where = { 30.0f, 0.0f, 0.0f };
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 2.0f);
		CHECK(idle.pickup_player() == -1);
		CHECK_FALSE(idle.waiting_for_pickup());

		caller.vehicle = &tank;
		RadioMessageSettings horn;
		horn.type = kRadioHorn;
		agent.receive_radio_message(horn, caller.player, false, double(body.now) * sim::kTickSeconds);
		const size_t before = agent.queued();
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 2.0f);
		CHECK(agent.queued() == before + 1u);
		idle.reset(&bot);
		CHECK(idle.urgency_value() == 1.0f);
	}

	TEST_CASE(
			"BBIdle::waitForPickup and BBPIdle::freePosition (OpenBF2 BBIdle.cpp, BBPIdle.cpp @c47317b): an offer to "
			"anyone (sender 0xFF) is waited for within 50 m while the vehicle's unit or one of its seats is free; with "
			"none free it is declined once as radio 7 on channel 6 at priority 3; a horn call is not answered while "
			"the pickup is for anyone") {
		FakeBody body;
		BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		BotMain bot(0, 3, 1, body, tuning);
		bot.update_bot(true, true);
		Voices voices;
		Hub hub;
		bot.attach_communication(voices, hub);
		CommunicationAgent &agent = *bot.communication();
		Knowledge k;
		bot.set_plan_information(&k.information);
		IdleWorld world;
		bot.set_players(&world);
		const UCLinear curve(0.0f, 1.0f);
		BBIdle idle(curve, body, bot);
		const double now = double(body.now) * sim::kTickSeconds;

		FakeObject tank;
		tank.primary = true;
		tank.root = &tank;
		tank.squad_unit.occupied = false;
		const uint32_t tank_info = k.soldier(tank, 1);
		FakeObject seat;
		seat.squad_unit.occupied = true;
		k.soldier(seat, 1);
		tank.seats = { &seat };
		bot.set_current_equipment(tank_info);

		FakeObject carrier;
		carrier.where = { 40.0f, 0.0f, 0.0f };
		const uint32_t carrier_info = k.factory.request_information_real(
				kNoHandle, &carrier, 1u << uint32_t(InformationType::Soldier), 0.5f, k.timer.tick, 30);
		carrier.handles[1] = carrier_info;
		IdlePlayer caller;
		caller.player = 0xFF;
		caller.vehicle = &carrier;
		world.caller = &caller;
		RadioMessageSettings offer;
		offer.type = 2;
		offer.modifier = 1.5f;
		agent.receive_radio_message(offer, caller.player, false, now);

		CHECK(idle.calculate_urgency(&bot, 2.0f) == 3.0f);
		CHECK(idle.pickup_player() == 0xFF);
		CHECK(idle.waiting_for_pickup());
		CHECK(agent.queued() == 0u);

		IdlePlayer driver;
		driver.player = 6;
		driver.vehicle = &tank;
		world.driver = &driver;
		RadioMessageSettings horn;
		horn.type = kRadioHorn;
		agent.receive_radio_message(horn, driver.player, false, now);
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 3.0f);
		CHECK(agent.queued() == 0u);

		tank.squad_unit.occupied = true;
		seat.squad_unit.occupied = false;
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 3.0f);
		CHECK(idle.pickup_player() == 0xFF);

		seat.squad_unit.occupied = true;
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 2.0f);
		CHECK(idle.pickup_player() == -1);
		CHECK_FALSE(idle.waiting_for_pickup());
		RadioMessage declined;
		REQUIRE(agent.dequeue_radio_message(declined));
		CHECK(declined.type == 7);
		CHECK(declined.channel == kRadioChannelVehicle);
		CHECK(declined.priority == 3);
		CHECK(agent.queued() == 0u);
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 2.0f);
		CHECK(agent.queued() == 0u);

		tank.squad_unit.occupied = false;
		carrier.where = { 60.0f, 0.0f, 0.0f };
		CHECK(idle.calculate_urgency(&bot, 2.0f) == 2.0f);
		CHECK(idle.pickup_player() == -1);
	}

	TEST_CASE("BBIdle::waitForPickup (OpenBF2 BBIdle.cpp @c47317b): a soldier's own offer reaches 50 m for an air or "
			  "helicopter vehicle and 25 m on the ground, beyond which it is declined once as radio 7 on channel 6 and "
			  "the "
			  "offers after it wait for the next call; an air vehicle faster than 3 m/s takes none; an offer from a "
			  "bot with an agent is skipped while no agent names this vehicle's driver") {
		FakeBody body;
		BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		BotMain bot(0, 3, 1, body, tuning);
		bot.update_bot(true, true);
		Voices voices;
		Hub hub;
		bot.attach_communication(voices, hub);
		CommunicationAgent &agent = *bot.communication();
		Knowledge k;
		bot.set_plan_information(&k.information);
		IdleWorld world;
		bot.set_players(&world);
		const UCLinear curve(0.0f, 1.0f);
		const double now = double(body.now) * sim::kTickSeconds;

		FakeObject carrier;
		carrier.where = { 40.0f, 0.0f, 0.0f };
		const uint32_t carrier_info = k.factory.request_information_real(
				kNoHandle, &carrier, 1u << uint32_t(InformationType::Soldier), 0.5f, k.timer.tick, 30);
		carrier.handles[1] = carrier_info;
		IdlePlayer caller;
		caller.vehicle = &carrier;
		world.caller = &caller;
		RadioMessageSettings offer;
		offer.type = 2;
		offer.modifier = 1.5f;
		agent.receive_radio_message(offer, caller.player, false, now);

		const auto vehicle = [&](FakeObject &r_object, InformationType p_type) {
			r_object.primary = true;
			r_object.root = &r_object;
			const uint32_t handle = k.factory.request_information_real(
					kNoHandle, &r_object, 1u << uint32_t(p_type), 0.5f, k.timer.tick, 30);
			r_object.handles[1] = handle;
			k.factory.request_information_plug_in(handle, PlugInRequest::Mobile, true);
			k.factory.request_information_plug_in(handle, PlugInRequest::Physical, true);
			k.factory.request_information_plug_in(handle, PlugInRequest::Unit, true);
			return handle;
		};
		FakeObject jet;
		FakeObject heli;
		FakeObject tank;
		const uint32_t jet_info = vehicle(jet, InformationType::Air);
		const uint32_t heli_info = vehicle(heli, InformationType::Helicopter);
		const uint32_t tank_info = vehicle(tank, InformationType::Ground);

		jet.legs.velocity = {};
		bot.set_current_equipment(jet_info);
		BBIdle in_jet(curve, body, bot);
		CHECK(in_jet.calculate_urgency(&bot, 2.0f) == 3.0f);
		CHECK(in_jet.pickup_player() == caller.player);
		bot.set_current_equipment(heli_info);
		BBIdle in_heli(curve, body, bot);
		CHECK(in_heli.calculate_urgency(&bot, 2.0f) == 3.0f);
		CHECK(agent.queued() == 0u);

		CommunicationAgent sender_agent(voices, hub);
		IdleSender sender;
		sender.agent = &sender_agent;
		world.sender_bot = &sender;
		CHECK(in_heli.calculate_urgency(&bot, 2.0f) == 2.0f);
		CHECK(in_heli.pickup_player() == -1);
		CHECK(agent.queued() == 0u);
		world.sender_bot = nullptr;

		FakeObject walker;
		walker.where = { 20.0f, 0.0f, 0.0f };
		const uint32_t walker_info = k.factory.request_information_real(
				kNoHandle, &walker, 1u << uint32_t(InformationType::Soldier), 0.5f, k.timer.tick, 30);
		walker.handles[1] = walker_info;
		IdlePlayer second;
		second.player = 6;
		second.vehicle = &walker;
		world.driver = &second;
		agent.receive_radio_message(offer, second.player, false, now);

		bot.set_current_equipment(tank_info);
		BBIdle in_tank(curve, body, bot);
		CHECK(in_tank.calculate_urgency(&bot, 2.0f) == 2.0f);
		CHECK(in_tank.pickup_player() == -1);
		RadioMessage declined;
		REQUIRE(agent.dequeue_radio_message(declined));
		CHECK(declined.type == 7);
		CHECK(declined.channel == kRadioChannelVehicle);
		CHECK(declined.priority == 3);
		CHECK(in_tank.calculate_urgency(&bot, 2.0f) == 3.0f);
		CHECK(in_tank.pickup_player() == second.player);
		CHECK(agent.queued() == 0u);
		carrier.where = { 20.0f, 0.0f, 0.0f };
		CHECK(in_tank.calculate_urgency(&bot, 2.0f) == 3.0f);
		CHECK(in_tank.pickup_player() == caller.player);

		jet.legs.velocity = { 4.0f, 0.0f, 0.0f };
		bot.set_current_equipment(jet_info);
		CHECK(in_jet.calculate_urgency(&bot, 2.0f) == 2.0f);
		CHECK(in_jet.pickup_player() == -1);
	}

	TEST_CASE(
			"BotMain: BBRandom's target never settles (OpenBF2 BBRandom.cpp @c47317b writes no targetChanged), so "
			"every decision re-merges past the 0.87..1.15 hold and the higher urgency wins at once; the bot is firing "
			"while its fire plan runs (OpenBF2 BAPIWFire @c47317b)") {
		FakeBody body;
		body.s.navigable = true;
		BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		BotMain bot(0, 3, 1, body, tuning);
		bot.update_bot(true, true);
		bf3::ai::test::NoWaypointAreas areas;
		WPMoveTo route = bf3::ai::test::point_list(areas, { 0.0f, 0.0f, 0.0f }, 10.0f);
		bot.set_waypoints(&route);
		std::array<float, kBotBehaviourCount> eager{};
		eager.fill(1.0f);
		eager[size_t(InfantryBehaviour::Idle)] = 2.04f;
		bot.set_personality(eager.data());
		const auto decide = [&](float p_list) {
			body.at = { std::sqrt(p_list * 150.0f), 0.0f, 0.0f };
			body.now += 1;
			bot.decision_making(sim::kTickSeconds);
			return bot.behaviour();
		};
		CHECK(decide(0.7f) == InfantryBehaviour::MoveTo);
		CHECK(bot.chosen_urgency() == doctest::Approx(1.05f));
		CHECK(decide(0.672f) == InfantryBehaviour::Idle);
		CHECK(bot.weighted_urgency(InfantryBehaviour::MoveTo) == doctest::Approx(1.008f));
		CHECK(bot.weighted_urgency(InfantryBehaviour::Idle) == doctest::Approx(1.02f));
		CHECK(bot.chosen_urgency() == doctest::Approx(1.02f));
		CHECK(decide(0.7f) == InfantryBehaviour::MoveTo);
		CHECK(decide(0.0f) == InfantryBehaviour::Idle);
		CHECK(bot.chosen_urgency() == doctest::Approx(1.02f));
		CHECK_FALSE(bot.is_firing());
		body.s.blind_fire = true;
		CHECK(decide(0.0f) == InfantryBehaviour::FireInfantery);
		CHECK(bot.is_firing());
		CHECK(bot.memory().last_behaviour == int(InfantryBehaviour::FireInfantery));
		CHECK(bot.memory().chosen_time == doctest::Approx(double(body.now) * sim::kTickSeconds));
		body.s.blind_fire = false;
		bot.invalidate_plan();
		CHECK_FALSE(bot.is_firing());
		CHECK(decide(0.0f) == InfantryBehaviour::Idle);
		CHECK_FALSE(bot.is_firing());
	}

	TEST_CASE("BotMain: the last behaviour's urge curve scales its weight from one decision to the next") {
		FakeBody body;
		body.s.navigable = true;
		BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		tuning.curves[size_t(InfantryBehaviour::Idle)] = { 1.0f, -6.0f, 1.0f };
		tuning.curves[size_t(InfantryBehaviour::MoveTo)].weight = 0.5f;
		BotMain bot(0, 3, 1, body, tuning);
		bot.update_bot(true, true);
		bf3::ai::test::NoWaypointAreas areas;
		WPMoveTo route = bf3::ai::test::point_list(areas, { 40.0f, 0.0f, 0.0f }, 4.0f);
		bot.set_waypoints(&route);
		bot.decision_making(sim::kTickSeconds);
		CHECK(bot.behaviour() == InfantryBehaviour::Idle);
		body.now += 6;
		bot.decision_making(sim::kTickSeconds);
		CHECK(bot.weighted_urgency(InfantryBehaviour::Idle) == doctest::Approx(0.4f));
		CHECK(bot.behaviour() == InfantryBehaviour::MoveTo);
		body.now += 6;
		bot.decision_making(sim::kTickSeconds);
		CHECK(bot.weighted_urgency(InfantryBehaviour::Idle) == doctest::Approx(1.0f));
		CHECK(bot.behaviour() == InfantryBehaviour::Idle);
	}

	TEST_CASE("WPMoveTo: intermediate goals pop within the step radius or inside their area, the last one's urgency") {
		Areas areas;
		const WaypointBot bot{ 1, 0.5f, false };
		WPMoveTo free(4.0f, 3.0f, std::vector<Vec3>{ { 0.0f, 0.0f, 0.0f }, { 20.0f, 0.0f, 0.0f } }, -1, areas);
		CHECK(free.kind() == WaypointKind::MoveTo);
		CHECK(free.radius() == 4.0f);
		Vec3 goal{};
		REQUIRE(free.goal_point(goal));
		CHECK(goal.x == 0.0f);
		free.clear_changed();
		CHECK(free.urgency({ 9.0f, 0.0f, 0.0f }, bot) == 1.0f);
		CHECK(free.goals().size() == 1u);
		CHECK(free.changed());
		REQUIRE(free.goal_point(goal));
		CHECK(goal.x == 20.0f);
		CHECK(free.urgency({ 0.0f, 0.0f, 0.0f }, bot) == doctest::Approx(1.0f));
		CHECK_FALSE(free.finished());
		CHECK(free.urgency({ 14.0f, 0.0f, 0.0f }, bot) == doctest::Approx(1.0f));
		CHECK_FALSE(free.finished());
		CHECK(free.urgency({ 15.5f, 0.0f, 0.0f }, bot) == doctest::Approx(20.25f / 24.0f));
		CHECK(free.finished());
		CHECK(free.urgency({ 17.0f, 0.0f, 0.0f }, bot) == 0.0f);
		CHECK(free.finished());
		std::vector<Vec3> left;
		free.coords(left);
		REQUIRE(left.size() == 1u);
		CHECK(left[0].x == 20.0f);

		WPMoveTo stepped(
				4.0f, 0.5f, WPMoveTo::Goals{ { { 0.0f, 0.0f, 0.0f }, 3 }, { { 30.0f, 0.0f, 0.0f }, 3 } }, areas);
		CHECK(stepped.urgency({ 1.5f, 0.0f, 0.0f }, bot) == 1.0f);
		CHECK(stepped.goals().size() == 2u);
		CHECK(stepped.urgency({ 0.5f, 0.0f, 0.0f }, bot) == 1.0f);
		CHECK(stepped.goals().size() == 1u);

		areas.inside_area = 3;
		WPMoveTo through(
				4.0f, 2.0f, WPMoveTo::Goals{ { { 0.0f, 0.0f, 0.0f }, 3 }, { { 50.0f, 0.0f, 0.0f }, 3 } }, areas);
		CHECK(through.urgency({ 40.0f, 0.0f, 0.0f }, bot) == 1.0f);
		CHECK(through.goals().size() == 1u);
		areas.inside_area = -1;
		WPMoveTo outside(
				4.0f, 2.0f, WPMoveTo::Goals{ { { 0.0f, 0.0f, 0.0f }, 3 }, { { 50.0f, 0.0f, 0.0f }, 3 } }, areas);
		CHECK(outside.urgency({ 40.0f, 0.0f, 0.0f }, bot) == 1.0f);
		CHECK(outside.goals().size() == 2u);
		outside.set_error(true);
		CHECK(outside.urgency({ 40.0f, 0.0f, 0.0f }, bot) == 1.0f);
		CHECK_FALSE(outside.error());
		CHECK(areas.randomized == 1);
		CHECK(outside.goals().front().first.x == 40.0f);
		WPMoveTo lost(4.0f, 2.0f, WPMoveTo::Goals{ { { 0.0f, 0.0f, 0.0f }, 7 }, { { 50.0f, 0.0f, 0.0f }, 7 } }, areas);
		CHECK(lost.urgency({ 40.0f, 0.0f, 0.0f }, bot) == 1.0f);
		CHECK(lost.goals().size() == 2u);
		lost.set_error(true);
		CHECK(lost.urgency({ 40.0f, 0.0f, 0.0f }, bot) == 1.0f);
		CHECK(lost.goals().size() == 1u);
	}

	TEST_CASE("WPMoveTo: the last goal's area doubles an unheld area, ends inside a held one, its radius widens it") {
		Areas areas;
		const WaypointBot bot{ 1, 0.5f, false };
		areas.held = true;
		WPMoveTo held(4.0f, 2.0f, WPMoveTo::Goals{ { { 100.0f, 0.0f, 0.0f }, 3 } }, areas);
		CHECK(held.urgency({ 90.0f, 0.0f, 0.0f }, bot) == doctest::Approx(1.0f));
		CHECK(held.urgency({ 95.0f, 0.0f, 0.0f }, bot) == doctest::Approx(0.1f));
		CHECK(held.finished());
		areas.inside_area = 3;
		CHECK(held.urgency({ 90.0f, 0.0f, 0.0f }, bot) == 0.0f);
		CHECK(held.finished());
		areas.inside_area = -1;
		areas.held = false;
		WPMoveTo taken(4.0f, 2.0f, WPMoveTo::Goals{ { { 100.0f, 0.0f, 0.0f }, 3 } }, areas);
		CHECK(taken.urgency({ 95.5f, 0.0f, 0.0f }, bot) == doctest::Approx(2.0f * 20.25f / 24.0f));
		CHECK(taken.urgency({ 0.0f, 0.0f, 0.0f }, bot) == doctest::Approx(2.0f));
		taken.set_error(true);
		CHECK(taken.urgency({ 0.0f, 0.0f, 0.0f }, bot) == doctest::Approx(2.0f));
		CHECK(areas.randomized == 1);
		CHECK_FALSE(taken.error());
		WPMoveTo none(4.0f, 2.0f, WPMoveTo::Goals{ { { 100.0f, 0.0f, 0.0f }, 9 } }, areas);
		none.set_error(true);
		CHECK(none.urgency({ 0.0f, 0.0f, 0.0f }, bot) == 0.0f);
		const WaypointBot wide{ 1, 6.0f, false };
		WPMoveTo big(4.0f, 2.0f, std::vector<Vec3>{ { 0.0f, 0.0f, 0.0f } }, -1, areas);
		CHECK(big.urgency({ 5.5f, 0.0f, 0.0f }, wide) == 0.0f);
		WPMoveTo empty(4.0f, 2.0f, WPMoveTo::Goals{}, areas);
		CHECK(empty.urgency({}, bot) == 0.0f);
		CHECK(empty.finished());
		Vec3 g{};
		CHECK_FALSE(empty.goal_point(g));
	}

	TEST_CASE("WPCloseTo, WPPatrol and WPEmpty: close in on an object, cycle a loop, stand still") {
		Knowledge k;
		FakeObject mate;
		mate.where = { 20.0f, 0.0f, 0.0f };
		const uint32_t handle = k.soldier(mate, 1);
		WPCloseTo close(handle, 2.0f, k.information);
		CHECK(close.kind() == WaypointKind::CloseTo);
		CHECK(close.radius() == 5.0f);
		Vec3 goal{};
		REQUIRE(close.goal_point(goal));
		CHECK(goal.x == 20.0f);
		const WaypointBot bot{ 1, 0.5f, false };
		close.clear_changed();
		CHECK(close.urgency({}, bot) == 1.0f);
		CHECK_FALSE(close.changed());
		CHECK(close.urgency({ 10.0f, 0.0f, 0.0f }, bot) == doctest::Approx(1.0f));
		CHECK(close.urgency({ 12.0f, 0.0f, 0.0f }, bot) == doctest::Approx(64.0f / 100.0f));
		mate.where = { 30.0f, 0.0f, 0.0f };
		CHECK(close.urgency({ 12.0f, 0.0f, 0.0f }, bot) == doctest::Approx(1.0f));
		CHECK(close.changed());
		REQUIRE(close.goal_point(goal));
		CHECK(goal.x == 30.0f);
		close.clear_changed();
		CHECK(close.urgency({ 27.0f, 0.0f, 0.0f }, bot) == 0.0f);
		CHECK(close.changed());
		CHECK(close.modify_max_speed(4.0f) == doctest::Approx(4.0f));
		close.set_error(true);
		CHECK(close.urgency({ 0.0f, 0.0f, 0.0f }, bot) == 0.0f);
		WPCloseTo gone(kNoHandle, 8.0f, k.information);
		CHECK(gone.radius() == 8.0f);
		CHECK(gone.urgency({}, bot) == 0.0f);
		CHECK(gone.finished());
		CHECK_FALSE(gone.goal_point(goal));
		CHECK(gone.modify_max_speed(3.0f) == 3.0f);

		WPPatrol patrol(2.0f, { { 0.0f, 0.0f, 0.0f }, { 10.0f, 0.0f, 0.0f } });
		CHECK(patrol.radius() == 5.0f);
		CHECK(patrol.kind() == WaypointKind::Patrol);
		CHECK(patrol.urgency({ 0.0f, 50.0f, 4.0f }, bot) == 1.0f);
		REQUIRE(patrol.goal_point(goal));
		CHECK(goal.x == 10.0f);
		CHECK(patrol.urgency({ 0.0f, 0.0f, 0.0f }, bot) == 1.0f);
		REQUIRE(patrol.goal_point(goal));
		CHECK(goal.x == 10.0f);
		CHECK(patrol.urgency({ 9.0f, 0.0f, 0.0f }, bot) == 1.0f);
		std::vector<Vec3> loop;
		patrol.coords(loop);
		REQUIRE(loop.size() == 2u);
		CHECK(loop[0].x == 0.0f);
		patrol.set_error(true);
		CHECK(patrol.urgency({ 0.0f, 0.0f, 0.0f }, bot) == 0.0f);

		WPEmpty empty({ 1.0f, 2.0f, 3.0f });
		CHECK(empty.kind() == WaypointKind::Empty);
		REQUIRE(empty.goal_point(goal));
		CHECK(goal.y == 2.0f);
		CHECK(empty.urgency({ 4.0f, 5.0f, 6.0f }, bot) == 0.0f);
		REQUIRE(empty.goal_point(goal));
		CHECK(goal.y == 5.0f);
		CHECK(empty.speed() == -1.0f);
	}

	TEST_CASE("altitude waypoints: flight goals at a height, switched off with the air AI") {
		Knowledge k;
		FakeObject pad;
		pad.where = { 0.0f, 0.0f, 0.0f };
		const uint32_t handle = k.soldier(pad, 1);
		const WaypointBot flying{ 1, 2.0f, true };
		const WaypointBot landed{ 1, 2.0f, false };
		WPAltitudeCloseTo over(handle, 10.0f, 50.0f, 30.0f, k.information);
		CHECK(over.kind() == WaypointKind::AltitudeCloseTo);
		CHECK(over.distance() == 30.0f);
		CHECK(over.urgency({ 5.0f, 40.0f, 0.0f }, flying) == 0.0f);
		CHECK(over.urgency({ 5.0f, 60.0f, 0.0f }, flying) == 1.0f);
		CHECK(over.urgency({ 11.0f, 40.0f, 0.0f }, flying) == 0.0f);
		CHECK(over.urgency({ 3.0f, 40.0f, 3.0f }, flying) == 0.0f);
		CHECK(over.urgency({ 4.0f, 40.0f, 3.0f }, flying) == 1.0f);

		WPAltitudeMoveTo route(10.0f, 5.0f, 40.0f, { { 0.0f, 100.0f, 0.0f }, { 200.0f, 100.0f, 0.0f } });
		CHECK(route.kind() == WaypointKind::AltitudeMoveTo);
		CHECK(route.urgency({ 50.0f, 100.0f, 0.0f }, flying) == 1.0f);
		CHECK(route.urgency({ 60.0f, 100.0f, 0.0f }, flying) == 1.0f);
		Vec3 goal{};
		REQUIRE(route.goal_point(goal));
		CHECK(goal.x == 200.0f);
		CHECK(route.urgency({ 180.0f, 100.0f, 0.0f }, flying) == 0.0f);
		CHECK(route.urgency({ 180.0f, 100.0f, 0.0f }, landed) == 1.0f);
		CHECK(route.urgency({ 197.0f, 102.0f, 0.0f }, landed) == doctest::Approx(13.0f / 125.0f));

		WPAltitudePatrol loop(10.0f, 5.0f, 40.0f, { { 0.0f, 100.0f, 0.0f }, { 100.0f, 100.0f, 0.0f } });
		CHECK(loop.kind() == WaypointKind::AltitudePatrol);
		CHECK(loop.urgency({ 0.0f, 120.0f, 0.0f }, flying) == 1.0f);
		REQUIRE(loop.goal_point(goal));
		CHECK(goal.x == 0.0f);
		CHECK(loop.urgency({ 0.0f, 103.0f, 0.0f }, flying) == 1.0f);
		REQUIRE(loop.goal_point(goal));
		CHECK(goal.x == 100.0f);
	}

	TEST_CASE(
			"CommunicationAgent::sendCommunicationAgentMessages (OpenBF2 @c47317b): a wounded primary below half "
			"health calls a medic on the poll unless airborne or carrying a healing weapon, a vehicle below 0.75 calls "
			"for repair; the horn presses fire 20 s after the last towards a bot, 5 s towards a human, releases it 2 s "
			"after, radios 11 without a horn and stamps a bot soldier target's agent") {
		struct Owner final : RadioOwner {
			const InformationManager *pool = nullptr;
			uint32_t equipment = kNoHandle;
			bool air = false;
			std::map<int, bool> players;
			CommunicationAgent *other = nullptr;
			std::vector<std::pair<PlayerInputMap, float>> inputs;
			const Information *radio_information(uint32_t p_handle) const override {
				return (p_handle & kHandleIndexMask) != 0 ? pool->information(p_handle) : nullptr;
			}
			uint32_t radio_equipment() const override { return equipment; }
			bool radio_air_born() const override { return air; }
			void radio_input(PlayerInputMap p_input, float p_value) override { inputs.emplace_back(p_input, p_value); }
			bool radio_player_is_ai(int p_player_id, bool &r_is_ai) const override {
				const auto found = players.find(p_player_id);
				if (found == players.end()) {
					return false;
				}
				r_is_ai = found->second;
				return true;
			}
			CommunicationAgent *radio_bot_agent(const AiObject &) const override { return other; }
		};
		bf3::ai::test::Knowledge k;
		bf3::ai::test::FakeObject body;
		body.primary = true;
		const uint32_t soldier = k.soldier(body, 1);
		Owner owner;
		owner.pool = &k.information;
		owner.equipment = soldier;
		Voices voices;
		voices.voiced = { kRadioCallForMedic, kRadioCallForRepair, kRadioHorn };
		Hub hub;
		CommunicationAgent agent(voices, hub);
		agent.update(1.1, 4, 1);
		CHECK(hub.sent.empty());
		agent.set_owner(&owner);
		agent.update(2.2, 4, 1);
		CHECK(hub.sent.empty());
		body.body.hp = 40.0f;
		owner.air = true;
		agent.update(3.3, 4, 1);
		CHECK(hub.sent.empty());
		owner.air = false;
		body.rifle.kind = 1;
		body.rifle.power = 2;
		agent.update(4.4, 4, 1);
		CHECK(hub.sent.empty());
		body.rifle.kind = 0;
		agent.update(5.5, 4, 1);
		REQUIRE(hub.sent.size() == 1u);
		CHECK(hub.sent[0].message.type == kRadioCallForMedic);
		CHECK(hub.sent[0].message.channel == kRadioChannelInfantry);
		CHECK(hub.sent[0].message.receiver == -1);
		body.body.hp = 60.0f;
		body.body.strength_class = 2;
		agent.update(20.0, 4, 1);
		REQUIRE(hub.sent.size() == 2u);
		CHECK(hub.sent[1].message.type == kRadioCallForRepair);
		CHECK(hub.sent[1].message.channel == kRadioChannelVehicle);
		body.body.hp = 100.0f;
		body.body.strength_class = 0;

		bf3::ai::test::FakeObject hull;
		hull.primary = true;
		const uint32_t horn = k.factory.request_information_real(
				kNoHandle, &hull, 1u << uint32_t(InformationType::HasCarHorn), 0.5f, k.timer.tick, 30);
		bf3::ai::test::FakeObject mate;
		const uint32_t target = k.factory.request_information_real(
				kNoHandle, &mate, 1u << uint32_t(InformationType::Soldier), 0.5f, k.timer.tick, 30);
		const Information &mate_info = *k.information.information(target);
		CommunicationAgent other(voices, hub);
		owner.other = &other;
		owner.equipment = horn;
		agent.honk_horn(&mate_info, 30.0, 4, 1);
		CHECK(owner.inputs.empty());
		owner.players[mate.player_id()] = true;
		agent.honk_horn(&mate_info, 30.0, 4, 1);
		REQUIRE(owner.inputs.size() == 1u);
		CHECK(owner.inputs[0] == std::pair<PlayerInputMap, float>{ PlayerInputMap::Fire, 1.0f });
		CHECK(agent.last_horn_honk_time() == 30.0);
		CHECK(other.honked_at() == 30.0);
		agent.honk_horn(&mate_info, 45.0, 4, 1);
		CHECK(owner.inputs.size() == 1u);
		agent.shut_off_horn(*k.information.information(horn), 31.5);
		CHECK(owner.inputs.size() == 1u);
		agent.shut_off_horn(*k.information.information(horn), 32.5);
		REQUIRE(owner.inputs.size() == 2u);
		CHECK(owner.inputs[1] == std::pair<PlayerInputMap, float>{ PlayerInputMap::Fire, 0.0f });
		owner.players[mate.player_id()] = false;
		owner.equipment = soldier;
		const size_t before = hub.sent.size();
		agent.honk_horn(&mate_info, 36.0, 4, 1);
		REQUIRE(hub.sent.size() == before + 1u);
		CHECK(hub.sent.back().message.type == kRadioHorn);
		CHECK(hub.sent.back().message.channel == kRadioChannelVehicle);
		CHECK(hub.sent.back().message.receiver == mate.player_id());
		CHECK(agent.last_horn_honk_time() == 36.0);
	}

	TEST_CASE("CommunicationAgent: a call waits for the once-a-second poll and its type's send block") {
		Voices voices;
		Hub hub;
		CommunicationAgent agent(voices, hub);
		agent.call_for_medic(0.5, true);
		CHECK(agent.queued() == 1u);
		CHECK(agent.sent_message(kRadioCallForMedic, 0.5));
		agent.call_for_medic(0.6, true);
		CHECK(agent.queued() == 1u);
		agent.update(0.9, 4, 1);
		CHECK(hub.sent.empty());
		agent.update(1.1, 4, 1);
		REQUIRE(hub.sent.size() == 1u);
		CHECK(hub.sent[0].sender == 4);
		CHECK(hub.sent[0].side == 1);
		CHECK(hub.sent[0].message.type == kRadioCallForMedic);
		CHECK(hub.sent[0].message.channel == kRadioChannelInfantry);
		CHECK(hub.sent[0].message.priority == int(kRadioCallPriority));
		CHECK(hub.sent[0].message.receiver == -1);
		CHECK(agent.queued() == 0u);
		agent.call_for_medic(8.4, true);
		CHECK(agent.queued() == 0u);
		agent.update(8.6, 4, 1);
		CHECK_FALSE(agent.sent_message(kRadioCallForMedic, 8.6));
		agent.call_for_medic(8.6, true);
		CHECK(agent.queued() == 1u);
		agent.update(2.0, 4, 1);
		CHECK(hub.sent.size() == 1u);
		agent.update(3.1, 4, 1);
		CHECK(hub.sent.size() == 1u);
		agent.update(9.7, 4, 1);
		CHECK(hub.sent.size() == 2u);

		agent.call_for_medic(20.0, false);
		RadioMessage top;
		REQUIRE(agent.peek_radio_message(top));
		CHECK(top.type == kRadioCallForRepair);
		CHECK(top.channel == kRadioChannelVehicle);
		CHECK(top.receiver == 0);
		agent.update(21.5, 4, 1);
		CHECK(hub.sent.size() == 2u);
		CHECK(agent.queued() == 0u);
		agent.call_for_medic(30.0, true);
		CHECK(agent.sent_message(kRadioCallForMedic, 30.0));
		CHECK(agent.queued() == 1u);
		agent.reset();
		CHECK_FALSE(agent.sent_message(kRadioCallForMedic, 30.0));
		CHECK(agent.queued() == 0u);
	}

	TEST_CASE("CommunicationAgent: the highest priority goes first; a delayed or recently heard type waits") {
		Voices voices;
		voices.voiced = { 2, 3, 5 };
		Hub hub;
		CommunicationAgent agent(voices, hub);
		agent.enqueue_radio_message(2, 0, 1, 0.0f, -1, 10.0);
		agent.enqueue_radio_message(5, 0, 9, 4.0f, -1, 10.0);
		agent.enqueue_radio_message(kRadioCallForMedic, 0, 5, 0.0f, -1, 10.0);
		agent.poll_for_radio_message(11.0, 2, 2);
		CHECK(hub.sent.empty());
		CHECK(agent.wait_with_sending_message(RadioMessage{ 5, 0, 9, -1, 14.0, 4.0f }, 11.0));
		agent.poll_for_radio_message(14.0, 2, 2);
		REQUIRE(hub.sent.size() == 3u);
		CHECK(hub.sent[0].message.type == 5);
		CHECK(hub.sent[1].message.type == kRadioCallForMedic);
		CHECK(hub.sent[2].message.type == 2);

		RadioMessageSettings heard;
		heard.type = kRadioCallForMedic;
		heard.modifier = 0.5f;
		agent.receive_radio_message(heard, 7, false, 20.0);
		agent.enqueue_radio_message(kRadioCallForMedic, 0, 5, 0.0f, -1, 21.0);
		CHECK(agent.wait_with_sending_message(RadioMessage{ kRadioCallForMedic, 0, 5, -1, 21.0, 0.0f }, 21.0));
		agent.poll_for_radio_message(21.0, 2, 2);
		CHECK(hub.sent.size() == 3u);
		agent.poll_for_radio_message(28.0, 2, 2);
		CHECK(hub.sent.size() == 4u);

		agent.enqueue_radio_message(9, 0, 1, 0.0f, -1, 30.0);
		agent.poll_for_radio_message(30.0, 2, 2);
		CHECK(hub.sent.size() == 4u);
		CHECK(agent.queued() == 0u);
		agent.send_immediately(5, 6, 3, 11, 31.0, 2, 2);
		REQUIRE(hub.sent.size() == 5u);
		CHECK(hub.sent[4].message.receiver == 11);
		CHECK(hub.sent[4].message.send_time == 31.0);
		CHECK(agent.modifier_for_message_type(kRadioCallForMedic) == 0.75f);
		CHECK(agent.modifier_for_message_type(9) == 1.0f);
	}

	TEST_CASE("CommunicationAgent: one inbox entry per sender and type, aged out, confirmed once") {
		Voices voices;
		Hub hub;
		CommunicationAgent agent(voices, hub);
		RadioMessageSettings call;
		call.type = kRadioCallForMedic;
		call.modifier = 0.5f;
		agent.receive_radio_message(call, 7, false, 1.0);
		agent.receive_radio_message(call, 8, true, 1.5);
		call.modifier = 0.25f;
		agent.receive_radio_message(call, 7, false, 2.0);
		REQUIRE(agent.received_messages(kRadioCallForMedic).size() == 2u);
		ReceivedRadioMessage got;
		REQUIRE(agent.received_message(got, kRadioCallForMedic, 7));
		CHECK(got.modifier == 0.25f);
		CHECK(got.time == 2.0);
		CHECK_FALSE(agent.received_message(got, kRadioCallForMedic, 9));
		CHECK(agent.received_message_exists(kRadioCallForMedic, -1));
		CHECK(agent.received_message_exists(kRadioCallForMedic, 8));
		CHECK_FALSE(agent.received_message_exists(kRadioCallForMedic, 9));
		CHECK_FALSE(agent.confirm_received_message(kRadioCallForMedic, 8));
		CHECK(agent.confirm_received_message(kRadioCallForMedic, 7));
		CHECK_FALSE(agent.confirm_received_message(kRadioCallForMedic, 7));
		CHECK_FALSE(agent.general_confirm_received_message(kRadioCallForMedic));
		agent.receive_radio_message(call, 7, false, 3.0);
		REQUIRE(agent.received_message(got, kRadioCallForMedic, 7));
		CHECK_FALSE(got.confirmed);
		CHECK(agent.confirm_received_message(got));
		CHECK_FALSE(agent.confirm_received_message(got));
		got.time = 4.0;
		CHECK_FALSE(agent.confirm_received_message(got));
		agent.receive_radio_message(call, 7, false, 3.0);
		CHECK(agent.general_confirm_received_message(kRadioCallForMedic));

		RadioMessageSettings follow;
		follow.type = 0;
		agent.receive_radio_message(follow, 7, false, 3.0);
		RadioMessageSettings hold;
		hold.type = 1;
		agent.receive_radio_message(hold, 7, false, 3.5);
		CHECK(agent.received_messages(0).empty());
		CHECK(agent.received_messages(1).size() == 1u);
		agent.receive_radio_message(follow, 7, false, 4.0);
		CHECK(agent.received_messages(1).empty());

		agent.clear_out_old_messages(9.9);
		CHECK(agent.received_messages(kRadioCallForMedic).size() == 2u);
		CHECK(agent.received_messages(0).empty());
		agent.clear_out_old_messages(10.1);
		REQUIRE(agent.received_messages(kRadioCallForMedic).size() == 1u);
		CHECK(agent.received_messages(kRadioCallForMedic).front().sender == 7);
		agent.clear_out_old_messages(11.6);
		CHECK(agent.received_messages(kRadioCallForMedic).empty());
	}

	TEST_CASE("CallRadioVoices and BotMain: a bot's call for a medic goes through its agent") {
		const CallRadioVoices voices(8.0f);
		RadioMessageSettings s;
		REQUIRE(voices.settings(kRadioCallForMedic, s));
		CHECK(s.type == kRadioCallForMedic);
		CHECK(s.max_send_period == 8.0f);
		CHECK(s.receive_time_to_live == 8.0f);
		CHECK(s.modifier == 1.0f);
		CHECK_FALSE(voices.settings(kRadioCallForRepair, s));
		FakeBody body;
		BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		BotMain bot(0, 5, 2, body, tuning);
		bot.call_for_medic();
		bot.update_communication();
		CHECK(bot.communication() == nullptr);
		Hub hub;
		bot.attach_communication(voices, hub);
		bot.update_bot(true, true);
		body.now = 30;
		bot.call_for_medic();
		REQUIRE(bot.communication() != nullptr);
		CHECK(bot.communication()->queued() == 1u);
		bot.update_communication();
		CHECK(hub.sent.empty());
		body.now = 90;
		bot.update_communication();
		REQUIRE(hub.sent.size() == 1u);
		CHECK(hub.sent[0].sender == 5);
		CHECK(hub.sent[0].side == 2);
		CHECK(hub.sent[0].message.type == kRadioCallForMedic);
		body.now = 120;
		bot.call_for_medic();
		CHECK(bot.communication()->queued() == 0u);
		bot.update_bot(true, true);
		bot.call_for_medic();
		CHECK(bot.communication()->queued() == 1u);
	}

	TEST_CASE("BehaviourTuning's code holds no behaviour weight or curve: every one comes from the .ai config") {
		const BehaviourTuning tuning;
		for (const BehaviourCurve &c : tuning.curves) {
			CHECK(c.weight == 0.0f);
			CHECK(c.slope == 0.0f);
			CHECK(c.offset == 0.0f);
		}
		CHECK_FALSE(bf3::test::shipped_behaviour_tuning() == tuning);
	}

	TEST_CASE("the shipped behaviours each bind a modifier set of ones: the set a chosen behaviour applies to the "
			  "others' urgencies weighs none of them") {
		const AiConfig config = bf3::test::shipped_ai_config();
		REQUIRE_FALSE(config.vehicle_behaviours.empty());
		for (const VehicleBehaviour &b : config.vehicle_behaviours) {
			const auto set = config.behaviour_modifiers.find(b.modifiers);
			REQUIRE(set != config.behaviour_modifiers.end());
			CAPTURE(b.modifiers);
			CHECK(std::all_of(set->second.begin(), set->second.end(), [](float p_m) { return p_m == 1.0f; }));
		}
	}

	TEST_CASE("a seated bot's fire urgency is its seat's BBFire urgency and no infantry mode, and its Avoid scores "
			  "nothing, as the pin's BBAvoid scores only a soldier") {
		const UCLinear unit(0.0f, 1.0f);
		FakeBody body;
		body.s.seated = true;
		body.s.enemy_visible = true;
		body.s.shot_at = true;
		body.throw_possible = true;
		BBFireInfantery fire(unit, body);
		fire.reset(nullptr);
		CHECK(fire.calculate_urgency(nullptr, 7.0f) == 0.0f);
		CHECK(fire.mode() == BBFireInfantery::Mode::None);
		body.seat = { 0.75f, 3 };
		CHECK(fire.calculate_urgency(nullptr, 7.0f) == doctest::Approx(5.25f));
		CHECK(fire.mode() == BBFireInfantery::Mode::Seat);
		BotPlan plan(body);
		CHECK(fire.plan(plan, false));
		CHECK(plan.activity() == InfantryActivity::Fight);
		CHECK(body.throws == 0);
		BBAvoid avoid(unit, body);
		avoid.reset(nullptr);
		CHECK(avoid.calculate_urgency(nullptr, 1.0f) == 0.0f);
		body.s.seated = false;
		body.s.enemy_visible = false;
		CHECK(avoid.calculate_urgency(nullptr, 1.0f) == 1.0f);
	}

	TEST_CASE("the shipped Change weight is the Fire weight times BBFireInfantery's peak urgency over BBChange's "
			  "saturated urgency before its possession, get-out and hurt factors") {
		const AiConfig config = bf3::test::shipped_ai_config();
		const BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		REQUIRE(tuning.change);
		REQUIRE(config.behaviour_id("Change") == int(InfantryBehaviour::Change));
		const UCLinear unit(0.0f, 1.0f);
		float fire_peak = 0.0f;
		for (int senses = 0; senses < 32; ++senses) {
			FakeBody body;
			body.s.grenade_running = (senses & 1) != 0;
			body.s.enemy_visible = (senses & 2) != 0;
			body.s.vehicle_visible = (senses & 4) != 0;
			body.s.blind_fire = (senses & 8) != 0;
			body.throw_possible = (senses & 16) != 0;
			BBFireInfantery fire(unit, body);
			fire.reset(nullptr);
			fire_peak = std::max(fire_peak, fire.calculate_urgency(nullptr, 1.0f));
		}
		ChangeBot bot;
		bot.player_id = 1;
		bot.side = 1;
		bot.radius = 0.5f;
		bot.max_speed = 1.0f;
		bot.now_s = 100.0;
		ChangeVehicle jeep;
		jeep.side = 1;
		jeep.position = { 5.0f, 0.0f, 0.0f };
		jeep.radius = 2.0f;
		jeep.max_speed = 1000.0f;
		jeep.seats = 1;
		const ChangeVehicle vehicles[] = { jeep };
		const ChangeChoice choice = choose_change(bot, vehicles);
		REQUIRE(choice.change);
		const float fire = tuning.curves[size_t(InfantryBehaviour::FireInfantery)].weight;
		CHECK(tuning.curves[size_t(InfantryBehaviour::Change)].weight ==
				doctest::Approx(fire * fire_peak / choice.urgency));
		for (size_t k = 0; k < kEquipmentClassCount; ++k) {
			CHECK(tuning.class_weights[k][size_t(InfantryBehaviour::Change)] ==
					tuning.curves[size_t(InfantryBehaviour::Change)].weight);
		}
	}

	TEST_CASE(
			"BBMedicAssist: a repair target's urgency is the body's repair urgency, the pin's DS(best score) x 10 for "
			"a human's vehicle or x 2, and a patient's stays 1") {
		const UCLinear unit(0.0f, 1.0f);
		FakeBody body;
		BBMedicAssist assist(unit, body);
		assist.reset(nullptr);
		CHECK(assist.calculate_urgency(nullptr, 1.0f) == 0.0f);
		body.s.repair_target = true;
		body.repair = 7.5f;
		CHECK(assist.calculate_urgency(nullptr, 2.0f) == doctest::Approx(15.0f));
		body.s.heal_target = true;
		CHECK(assist.calculate_urgency(nullptr, 2.0f) == doctest::Approx(2.0f));
	}
}
