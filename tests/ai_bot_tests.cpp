#include <doctest/doctest.h>

#include "bf3/ai/actionplan/control_wrappers.h"
#include "bf3/ai/actionplan/misc_actions.h"
#include "bf3/ai/behaviour/behaviours.h"
#include "bf3/ai/bot/bot_main.h"
#include "bf3/ai/interpreter/bot_plan.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/ai/main/collision_handler.h"
#include "bf3/ai/squad/squad_coordinator.h"
#include "bf3/ai/squad/squad_member.h"
#include "bf3/ai/strategic/strategy.h"
#include "bf3/host/ai_bot_source.h"
#include "bf3/host/game_server.h"
#include "bf3/host/server_view.h"
#include "bf3/host/tdm_brain.h"

#include "ai_infantry_fakes.h"
#include "ai_knowledge_fakes.h"
#include "ai_shipped_config.h"
#include "gunplay_fixture.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

using namespace bf3;
using namespace bf3::ai;
using bf3::ai::test::FakeBody;

namespace {

InfantryBehaviour argmax(const BotMain &p_bot) {
	InfantryBehaviour best = InfantryBehaviour::Idle;
	float u = 0.0f;
	for (size_t i = 0; i < kInfantryBehaviourCount; ++i) {
		const float w = p_bot.weighted_urgency(InfantryBehaviour(i));
		if (w > u) {
			u = w;
			best = InfantryBehaviour(i);
		}
	}
	return best;
}

struct SquadPlayerFake final : SquadPlayer {
	int id() const override { return 1; }
	bool is_ai() const override { return true; }
	bool is_alive() const override { return true; }
	bool is_man_down() const override { return false; }
	int side() const override { return 0; }
	int spawn_group() const override { return 0; }
	int spawn_kit() const override { return 0; }
	AiObject *soldier() const override { return nullptr; }
	AiObject *current_vehicle() const override { return nullptr; }
};

struct OneSquad {
	BotMain *bot;
	SquadPlayerFake player;
	SquadCoordinator squad{ SquadServices{}, 0, 0 };

	explicit OneSquad(BotMain &r_bot) : bot(&r_bot) {
		squad.add_squad_member(player);
		bot->set_squad_member(squad.squad_member(0));
	}
	~OneSquad() { bot->set_squad_member(nullptr); }
	void set_mission(SquadMissionStatus p_status) {
		squad.assign_squad(nullptr, { 40.0f, 0.0f, 0.0f }, SquadOrder::Attack, p_status);
	}
};

struct Rig {
	FakeBody body;
	BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
	BotMain bot{ 0, 3, 1, body, tuning };
	bf3::ai::test::NoWaypointAreas areas;

	InfantryBehaviour decide() {
		bot.update_bot(true, false);
		bot.see(sim::kTickSeconds);
		bot.update_sensing(sim::kTickSeconds);
		const uint64_t refusals = bot.stats().refusals;
		bot.decision_making(sim::kTickSeconds);
		bot.plan_execution(sim::kTickSeconds);
		CHECK(bot.behaviour() == argmax(bot));
		CHECK(bot.chosen_urgency() == doctest::Approx(bot.weighted_urgency(bot.behaviour())));
		if (bot.stats().refusals == refusals) {
			CHECK(bot.stats().chosen[size_t(bot.behaviour())] > 0u);
		}
		return bot.behaviour();
	}
};

}

TEST_SUITE("ai-bot") {
	TEST_CASE("BotMain::setFiringTarget (OpenBF2 @c47317b): a new target stamps the game time, the same one keeps it; "
			  "the squads' copy is held apart; a new life clearing both is the STAND-IN for a fire plan's BAPIWFire") {
		Rig r;
		CHECK(r.bot.firing_target() == kNoHandle);
		r.body.now = 120;
		r.bot.set_firing_target(7u);
		CHECK(r.bot.firing_target() == 7u);
		CHECK(r.bot.firing_target_time() == 120u);
		r.body.now = 180;
		r.bot.set_firing_target(7u);
		CHECK(r.bot.firing_target_time() == 120u);
		r.bot.set_squad_firing_target(9u);
		CHECK(r.bot.squad_firing_target() == 9u);
		CHECK(r.bot.firing_target() == 7u);
		r.bot.set_firing_target(kNoHandle);
		CHECK(r.bot.firing_target_time() == 180u);
		r.bot.set_firing_target(7u);
		r.bot.update_bot(true, true);
		CHECK(r.bot.firing_target() == kNoHandle);
		CHECK(r.bot.squad_firing_target() == kNoHandle);
	}

	TEST_CASE("BotMain's waypoint list and move inclination (OpenBF2 @c47317b): an empty list until its squad member "
			  "lays one, updateBot and leaving the member put it back on an empty list; the inclination starts on a "
			  "delta of 1, decays by 0.8 and takes a decision's added urgency at 0.2") {
		Rig r;
		REQUIRE(r.bot.waypoints() != nullptr);
		CHECK(r.bot.waypoints()->kind() == WaypointKind::Empty);
		WPPatrol laid(1.0f, { { 5.0f, 0.0f, 5.0f } });
		r.bot.set_waypoints(&laid);
		CHECK(r.bot.waypoints() == &laid);
		r.bot.set_current_equipment(3u);
		CHECK(r.bot.update_bot());
		CHECK(r.bot.waypoints()->kind() == WaypointKind::Empty);
		r.bot.set_waypoints(&laid);
		r.bot.set_squad_member(nullptr);
		CHECK(r.bot.waypoints()->kind() == WaypointKind::Empty);

		CHECK(r.bot.move_inclination() == 0.0f);
		r.bot.step_move_inclination();
		CHECK(r.bot.move_inclination() == doctest::Approx(0.2f));
		r.bot.add_to_move_inclination(1.0f);
		r.bot.add_to_move_inclination(0.5f);
		r.bot.step_move_inclination();
		CHECK(r.bot.move_inclination() == doctest::Approx(0.46f));
		r.bot.step_move_inclination();
		CHECK(r.bot.move_inclination() == doctest::Approx(0.368f));
		r.bot.add_to_move_inclination(0.0f);
		for (int i = 0; i < 40; ++i) {
			r.bot.step_move_inclination();
		}
		CHECK(r.bot.move_inclination() == 0.0f);

		CHECK_FALSE(r.bot.is_ordered_behaviour(uint8_t(InfantryBehaviour::Idle)));
		const std::array<float, kInfantryBehaviourCount> ones{ 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f,
			1.0f };
		r.bot.set_taking_orders(true);
		REQUIRE(r.bot.receive_order(BotOrder(ones.data(), uint8_t(InfantryBehaviour::Idle))));
		CHECK(r.bot.is_ordered_behaviour(uint8_t(InfantryBehaviour::Idle)));
		CHECK_FALSE(r.bot.is_ordered_behaviour(uint8_t(InfantryBehaviour::MoveTo)));
	}

	TEST_CASE("BAPIWFire (OpenBF2 @c47317b) on a BotPlan bound to its BotMain: building it marks the bot firing on its "
			  "target, stamped at the plan's tick, and destroying it ends the fire and clears the target") {
		Rig r;
		BotPlan plan(r.body);
		plan.bind(&r.bot);
		r.body.now = 240;
		r.bot.update_bot(true, false);
		CHECK_FALSE(r.bot.is_firing());
		{
			BAPIWFire fire(plan, 11u, false, false, 0, -1, std::make_unique<BAPADebug>(1), 3);
			CHECK(r.bot.is_firing());
			CHECK(r.bot.firing_target() == 11u);
			CHECK(plan.firing_target() == 11u);
			CHECK(plan.firing_target_time() == 240u);
		}
		CHECK_FALSE(r.bot.is_firing());
		CHECK(r.bot.firing_target() == kNoHandle);
		plan.bind(nullptr);
		plan.set_firing_target(5u);
		CHECK(r.bot.firing_target() == kNoHandle);
		CHECK(plan.firing_target() == kNoHandle);
	}

	TEST_CASE("BBPFireInfantery's BAPIWFire (OpenBF2 @c47317b) on BotMain's fire plan at a seen soldier: the plan "
			  "records the body's target as the bot's firing target, and the next plan, dropping it, clears it") {
		Rig r;
		r.bot.update_bot(true, true);
		r.body.target = 21u;
		r.body.now = 300;
		r.body.s.enemy_visible = true;
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		CHECK(r.bot.firing_target() == 21u);
		CHECK(r.bot.firing_target_time() == 300u);
		CHECK(r.bot.is_firing());
		r.body.s.enemy_visible = false;
		r.body.now = 301;
		CHECK(r.decide() != InfantryBehaviour::FireInfantery);
		CHECK(r.bot.firing_target() == kNoHandle);
	}

	TEST_CASE("BotMain: every plan is UrgencyMerger's winner, ranked as TdmBrain's chain ranked its activities") {
		Rig r;
		r.bot.update_bot(true, true);
		CHECK(r.decide() == InfantryBehaviour::Idle);
		CHECK(r.bot.activity() == InfantryActivity::Idle);
		CHECK(r.body.calls == std::vector<std::string>{ "sense 4" });
		CHECK(r.body.sees == 1);
		CHECK(r.body.sensings == 1);
		CHECK(r.body.ends == 1);

		r.body.s.navigable = true;
		CHECK(r.decide() == InfantryBehaviour::Idle);
		WPMoveTo route = bf3::ai::test::point_list(r.areas, { 40.0f, 0.0f, 0.0f }, 4.0f);
		r.bot.set_waypoints(&route);
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.bot.activity() == InfantryActivity::Roam);
		CHECK(r.body.calls == std::vector<std::string>{ "move_to 3" });
		r.bot.set_waypoints(nullptr);

		CHECK_FALSE(r.bot.is_firing());
		r.body.s.heal_target = true;
		CHECK(r.decide() == InfantryBehaviour::MedicAssist);
		CHECK(r.bot.activity() == InfantryActivity::Support);
		CHECK(r.body.calls == std::vector<std::string>{ "move_to_object 2", "trigger 4" });
		CHECK(r.bot.is_firing());
		r.body.s.heal_target = false;
		r.body.s.supply_target = true;
		CHECK(r.decide() == InfantryBehaviour::Resupply);
		CHECK(r.bot.activity() == InfantryActivity::Support);
		CHECK(r.body.calls == std::vector<std::string>{ "move_to_object 3", "trigger 5" });
		CHECK(r.bot.is_firing());
		r.body.s.supply_target = false;
		r.body.s.call_medic = true;
		CHECK(r.decide() == InfantryBehaviour::CallForMedic);
		CHECK_FALSE(r.bot.is_firing());
		CHECK(r.bot.activity() == InfantryActivity::CallMedic);
		CHECK(r.body.calls == std::vector<std::string>{ "trigger 6", "move_to 4" });
		r.body.s.call_medic = false;

		r.bot.set_grenade_warning(r.body.at, double(r.body.now) * sim::kTickSeconds, true);
		CHECK(r.decide() == InfantryBehaviour::Idle);
		r.body.now += sim::seconds_to_ticks(3.0f);
		CHECK(r.decide() == InfantryBehaviour::Random);
		CHECK(r.bot.activity() == InfantryActivity::Idle);
		CHECK(r.body.calls == std::vector<std::string>{ "pose 0" });
		r.body.now += sim::seconds_to_ticks(6.0f);
		CHECK(r.decide() == InfantryBehaviour::Random);
		CHECK(r.decide() == InfantryBehaviour::Idle);
		r.body.s.hunt_target = true;
		CHECK(r.decide() == InfantryBehaviour::Idle);

		r.body.s.shot_at = true;
		CHECK(r.decide() == InfantryBehaviour::Avoid);
		CHECK(r.bot.activity() == InfantryActivity::Hunt);
		CHECK(r.body.calls == std::vector<std::string>{ "move_to 1", "sense 3" });
		r.body.s.hunt_target = false;
		CHECK(r.decide() == InfantryBehaviour::Avoid);
		CHECK(r.bot.activity() == InfantryActivity::Roam);

		r.body.s.blind_fire = true;
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		CHECK(r.bot.activity() == InfantryActivity::Fight);
		CHECK(r.body.calls == std::vector<std::string>{ "sense 1", "trigger 1" });

		r.body.throw_possible = true;
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		CHECK(r.bot.activity() == InfantryActivity::Grenade);
		CHECK(r.body.throws == 1);
		CHECK(r.body.calls == std::vector<std::string>{ "trigger 2" });
		r.body.s.grenade_running = false;

		r.body.s.enemy_visible = true;
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		CHECK(r.bot.activity() == InfantryActivity::Fight);
		CHECK(r.body.calls == std::vector<std::string>{ "sense 0", "trigger 0", "move_to_object 0" });

		r.body.s.low_health = true;
		r.body.cover_ok = false;
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		CHECK(r.body.covers == 1);
		CHECK(r.bot.stats().refusals == 1u);
		r.body.now += 1;
		r.body.cover_ok = true;
		CHECK(r.decide() == InfantryBehaviour::TakeCoverInfantry);
		CHECK(r.bot.activity() == InfantryActivity::Retreat);
		CHECK(r.body.covers == 2);
		CHECK(r.body.calls == std::vector<std::string>{ "move_to 2" });

		r.body.s.grenade_running = true;
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		CHECK(r.bot.activity() == InfantryActivity::Grenade);
		r.body.s.grenade_running = false;
		CHECK(r.decide() == InfantryBehaviour::TakeCoverInfantry);
		CHECK(r.body.covers == 3);

		r.body.s.revive_target = true;
		CHECK(r.decide() == InfantryBehaviour::Revive);
		CHECK(r.bot.activity() == InfantryActivity::Revive);
		CHECK(r.bot.is_firing());
		CHECK(r.body.calls == std::vector<std::string>{ "move_to_object 1", "pose 1", "trigger 3" });
		r.body.s.revive_target = false;

		for (size_t i = 0; i < kInfantryBehaviourCount; ++i) {
			CHECK(r.bot.stats().chosen[i] > 0u);
		}
		CHECK(r.bot.stats().decisions == r.bot.stats().planned + r.bot.stats().unplanned);
	}

	TEST_CASE(
			"support behaviours: a revive and a fight come first, a medkit before an ammo bag, both before a hunt or a "
			"squad move; a call for a medic outranks waiting in cover") {
		Rig r;
		r.bot.update_bot(true, true);
		r.body.s = { .navigable = true, .heal_target = true, .supply_target = true };
		CHECK(r.decide() == InfantryBehaviour::MedicAssist);
		r.body.s.revive_target = true;
		CHECK(r.decide() == InfantryBehaviour::Revive);
		r.body.s.revive_target = false;
		r.body.s.enemy_visible = true;
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		r.body.s.enemy_visible = false;
		r.body.s.heal_target = false;
		r.body.s.hunt_target = true;
		CHECK(r.decide() == InfantryBehaviour::Resupply);
		SquadGoal g;
		g.kind = SquadGoalKind::Slot;
		g.position = { 3.0f * r.tuning.squad_far_m, 0.0f, 0.0f };
		r.bot.set_squad_goal(g);
		CHECK(r.decide() == InfantryBehaviour::Resupply);
		const StrategyTuning strategy;
		r.bot.set_taking_orders(true);
		REQUIRE(r.bot.receive_order(BotOrder(strategy.order.data(), uint8_t(InfantryBehaviour::MoveTo))));
		CHECK(r.decide() == InfantryBehaviour::Resupply);
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::Resupply) > r.bot.weighted_urgency(InfantryBehaviour::MoveTo));
		r.body.s.supply_target = false;
		CHECK(r.decide() == InfantryBehaviour::MoveTo);

		Rig c;
		c.bot.update_bot(true, true);
		c.body.s = { .enemy_visible = true, .low_health = true, .navigable = true };
		CHECK(c.decide() == InfantryBehaviour::TakeCoverInfantry);
		c.body.s.enemy_visible = false;
		c.body.cleared = true;
		CHECK(c.decide() == InfantryBehaviour::TakeCoverInfantry);
		CHECK(c.bot.activity() == InfantryActivity::RegenWait);
		c.body.s.call_medic = true;
		CHECK(c.decide() == InfantryBehaviour::CallForMedic);
		CHECK(c.bot.weighted_urgency(InfantryBehaviour::CallForMedic) >
				c.bot.weighted_urgency(InfantryBehaviour::TakeCoverInfantry));
	}

	TEST_CASE("a seated Tank or Car bot with the shipped config fires its seat when its seat scores a target, aiming "
			  "and pulling the seat's trigger, and under fire with no target it idles, as the seated Avoid scores 0") {
		for (const EquipmentClass seat : { EquipmentClass::Tank, EquipmentClass::Car }) {
			Rig r;
			r.bot.update_bot(true, true);
			CHECK(r.bot.set_equipment(seat));
			r.body.s.seated = true;
			r.body.seat = { 0.9f, 3 };
			CHECK(r.decide() == InfantryBehaviour::FireInfantery);
			CHECK(r.bot.activity() == InfantryActivity::Fight);
			CHECK(r.body.calls == std::vector<std::string>{ "sense 7", "trigger 9" });
			r.body.seat = {};
			r.body.s.shot_at = true;
			CHECK(r.decide() == InfantryBehaviour::Idle);
			CHECK(r.body.calls == std::vector<std::string>{ "sense 4" });
		}
	}

	TEST_CASE("an ordered bot that boards a Tank or Car through Change follows its squad order at the first seated "
			  "decision, as the shipped seated Change applies the all-ones Unit set") {
		for (const EquipmentClass seat : { EquipmentClass::Tank, EquipmentClass::Car }) {
			Rig r;
			r.bot.update_bot(true, true);
			r.body.s = { .navigable = true };
			r.body.change = { 50.0f, 9 };
			r.bot.update_bot(true, false);
			r.bot.see(sim::kTickSeconds);
			r.bot.update_sensing(sim::kTickSeconds);
			r.bot.decision_making(sim::kTickSeconds);
			r.bot.plan_execution(sim::kTickSeconds);
			CHECK(r.bot.behaviour() == InfantryBehaviour::Change);
			r.body.change = {};
			SquadGoal g;
			g.kind = SquadGoalKind::SquadTarget;
			g.position = { 3.0f * r.tuning.squad_far_m, 0.0f, 0.0f };
			r.bot.set_squad_goal(g);
			const StrategyTuning strategy;
			r.bot.set_taking_orders(true);
			REQUIRE(r.bot.receive_order(BotOrder(strategy.order.data(), uint8_t(InfantryBehaviour::MoveTo))));
			CHECK(r.bot.set_equipment(seat));
			r.body.s.seated = true;
			CHECK(r.decide() == InfantryBehaviour::MoveTo);
			CHECK(r.bot.weighted_urgency(InfantryBehaviour::MoveTo) > r.bot.weighted_urgency(InfantryBehaviour::Idle));
		}
	}

	TEST_CASE("support behaviours: a hurt bot under a squad move order keeps moving and calls for a medic on its way") {
		Rig r;
		r.bot.update_bot(true, true);
		r.body.s = { .navigable = true };
		SquadGoal g;
		g.kind = SquadGoalKind::SquadTarget;
		g.position = { 3.0f * r.tuning.squad_far_m, 0.0f, 0.0f };
		r.bot.set_squad_goal(g);
		const StrategyTuning strategy;
		r.bot.set_taking_orders(true);
		REQUIRE(r.bot.receive_order(BotOrder(strategy.order.data(), uint8_t(InfantryBehaviour::MoveTo))));
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.body.calls == std::vector<std::string>{ "move_to 3" });
		r.body.s.call_medic = true;
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.bot.activity() == InfantryActivity::Roam);
		CHECK(r.body.calls == std::vector<std::string>{ "move_to 3", "trigger 6" });
		g.position = r.body.at;
		r.bot.set_squad_goal(g);
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.bot.activity() == InfantryActivity::Idle);
		CHECK(r.body.calls == std::vector<std::string>{ "sense 4", "sense 3", "trigger 6" });
		r.body.s.call_medic = false;
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.body.calls == std::vector<std::string>{ "sense 4", "sense 3" });

		Rig u;
		u.bot.update_bot(true, true);
		u.body.s = { .navigable = true, .call_medic = true };
		CHECK(u.decide() == InfantryBehaviour::CallForMedic);
		CHECK(u.body.calls == std::vector<std::string>{ "trigger 6", "move_to 4" });
	}

	TEST_CASE("BBTakeCoverInfantry: retreat, wait in cover once cleared, leave when recovered") {
		Rig r;
		r.bot.update_bot(true, true);
		r.body.s = { .enemy_visible = true, .low_health = true, .navigable = true };
		CHECK(r.decide() == InfantryBehaviour::TakeCoverInfantry);
		CHECK(r.bot.activity() == InfantryActivity::Retreat);
		CHECK(r.body.covers == 1);
		r.body.s.enemy_visible = false;
		r.body.s.shot_at = true;
		CHECK(r.decide() == InfantryBehaviour::TakeCoverInfantry);
		CHECK(r.bot.activity() == InfantryActivity::Retreat);
		CHECK(r.body.covers == 1);
		r.body.cleared = true;
		CHECK(r.decide() == InfantryBehaviour::TakeCoverInfantry);
		CHECK(r.bot.activity() == InfantryActivity::RegenWait);
		CHECK(r.body.waits == 1);
		CHECK(r.body.calls == std::vector<std::string>{ "pose 0", "sense 2", "sense 3" });
		r.body.s.shot_at = false;
		CHECK(r.decide() == InfantryBehaviour::TakeCoverInfantry);
		CHECK(r.bot.activity() == InfantryActivity::RegenWait);
		CHECK(r.body.waits == 1);
		r.body.recovered = true;
		r.body.s.low_health = false;
		CHECK(r.decide() == InfantryBehaviour::Idle);
		CHECK(static_cast<const BBTakeCoverInfantry &>(*r.bot.behaviour_of(InfantryBehaviour::TakeCoverInfantry))
						.phase() == BBTakeCoverInfantry::Phase::None);
		r.body.recovered = false;
		r.body.s.shot_at = true;
		CHECK(r.decide() == InfantryBehaviour::Avoid);
		r.body.s.low_health = true;
		CHECK(r.decide() == InfantryBehaviour::TakeCoverInfantry);
		CHECK(r.body.covers == 2);
	}

	TEST_CASE("decisions: a current plan waits for BotManager's planned queue, a changed sense puts the bot on its "
			  "unplanned queue, and a bot kept out of squads counts as having its squad member") {
		FakeBody body;
		body.s.navigable = true;
		BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		BotMain bot(0, 0, 1, body, tuning);
		bot.update_bot(true, true);
		CHECK_FALSE(bot.has_plan());
		bot.decision_making(sim::kTickSeconds);
		CHECK(bot.has_plan());
		CHECK_FALSE(bot.has_default_plan());
		CHECK(bot.stats().unplanned == 1u);
		bot.update_sensing(sim::kTickSeconds);
		CHECK(body.sensings == 1);
		CHECK_FALSE(bot.has_default_plan());
		body.s.enemy_visible = true;
		bot.update_sensing(sim::kTickSeconds);
		CHECK(bot.has_default_plan());
		CHECK(bot.has_plan());
		bot.decision_making(sim::kTickSeconds);
		CHECK(bot.behaviour() == InfantryBehaviour::FireInfantery);
		CHECK_FALSE(bot.has_default_plan());
		CHECK(bot.stats().unplanned == 2u);
		bot.update_sensing(sim::kTickSeconds);
		CHECK_FALSE(bot.has_default_plan());
		bot.decision_making(sim::kTickSeconds);
		CHECK(bot.stats().planned == 1u);
		bot.reset();
		CHECK_FALSE(bot.has_default_plan());

		CHECK_FALSE(bot.has_squad_member());
		bot.set_takes_squads(false);
		CHECK(bot.has_squad_member());
	}

	TEST_CASE("BBMoveTo: the squad goal's urgency grows with distance; a hunt target urges a bot whose squad holds an "
			  "accepted mission") {
		Rig r;
		OneSquad squad(r.bot);
		squad.set_mission(SquadMissionStatus::Accepted);
		r.bot.update_bot(true, true);
		r.body.s.navigable = true;
		const float far = r.tuning.squad_far_m;
		SquadGoal g;
		g.kind = SquadGoalKind::Slot;
		g.position = { 0.8f * far, 0.0f, 0.0f };
		r.bot.set_squad_goal(g);
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.bot.activity() == InfantryActivity::Roam);
		CHECK(r.body.calls == std::vector<std::string>{ "move_to 3" });
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::MoveTo) == doctest::Approx(1.5f * 0.8f));
		g.position = { 0.4f * far, 0.0f, 0.0f };
		r.bot.set_squad_goal(g);
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::MoveTo) == doctest::Approx(1.5f * 0.4f));
		g.position = { 2.0f, 0.0f, 0.0f };
		r.bot.set_squad_goal(g);
		CHECK(r.decide() == InfantryBehaviour::Idle);
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::MoveTo) == 0.0f);
		r.body.s.hunt_target = true;
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.bot.activity() == InfantryActivity::Hunt);
	}

	TEST_CASE("BBMoveTo with no squad goal and no order (OpenBF2 BBMoveTo.cpp @c47317b): the urgency is the bot's "
			  "waypoint list's and the plan moves to its goal; an empty or finished list scores 0 with a hunt target, "
			  "so the bot idles") {
		Rig r;
		r.bot.update_bot(true, true);
		r.body.s.navigable = true;
		r.body.s.hunt_target = true;
		const auto &move_to = static_cast<const BBMoveTo &>(*r.bot.behaviour_of(InfantryBehaviour::MoveTo));
		CHECK(r.decide() == InfantryBehaviour::Idle);
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::MoveTo) == 0.0f);
		WPMoveTo route = bf3::ai::test::point_list(r.areas, { 40.0f, 0.0f, 0.0f }, 4.0f);
		r.bot.set_waypoints(&route);
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(move_to.following_list());
		CHECK(move_to.situation_value() > 0.0f);
		CHECK(r.bot.activity() == InfantryActivity::Roam);
		CHECK(r.body.calls == std::vector<std::string>{ "move_to 3" });
		r.body.at = { 38.0f, 0.0f, 0.0f };
		CHECK(r.decide() == InfantryBehaviour::Idle);
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::MoveTo) == 0.0f);
		CHECK(route.finished());
		r.bot.set_waypoints(nullptr);
		CHECK(r.decide() == InfantryBehaviour::Idle);
		CHECK_FALSE(move_to.following_list());
	}

	TEST_CASE("BBMoveTo under a squad order: MoveTo outranks Idle and Random at any distance, holding at the goal") {
		Rig r;
		OneSquad squad(r.bot);
		squad.set_mission(SquadMissionStatus::Accepted);
		r.bot.update_bot(true, true);
		r.body.s.navigable = true;
		std::array<float, kInfantryBehaviourCount> order{};
		order.fill(1.0f);
		order[size_t(InfantryBehaviour::Idle)] = 0.4f;
		r.bot.set_taking_orders(true);
		REQUIRE(r.bot.receive_order(BotOrder(order.data(), uint8_t(InfantryBehaviour::MoveTo))));
		SquadGoal g;
		g.kind = SquadGoalKind::Slot;
		g.position = { 1.0f, 0.0f, 0.0f };
		r.bot.set_squad_goal(g);
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.bot.activity() == InfantryActivity::Idle);
		CHECK(r.body.calls == std::vector<std::string>{ "sense 4", "sense 3" });
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::MoveTo) == doctest::Approx(1.5f));
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::Idle) == doctest::Approx(0.2f));
		g.position = { 40.0f, 0.0f, 0.0f };
		r.bot.set_squad_goal(g);
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.bot.activity() == InfantryActivity::Roam);
		CHECK(r.body.calls == std::vector<std::string>{ "move_to 3" });
		g.kind = SquadGoalKind::SquadTarget;
		g.wait_for_members = true;
		r.bot.set_squad_goal(g);
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.body.calls == std::vector<std::string>{ "sense 4", "sense 3" });
		r.bot.set_squad_goal(SquadGoal{});
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.body.calls == std::vector<std::string>{ "sense 4", "sense 3" });
		r.bot.set_squad_goal(g);
		r.body.s.hunt_target = true;
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.body.calls == std::vector<std::string>{ "sense 4", "sense 3" });
		r.body.s.hunt_near = true;
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.bot.activity() == InfantryActivity::Hunt);
		CHECK(r.body.calls == std::vector<std::string>{ "move_to 1" });
		g.kind = SquadGoalKind::Slot;
		g.wait_for_members = false;
		r.bot.set_squad_goal(g);
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.bot.activity() == InfantryActivity::Roam);
		CHECK(r.body.calls == std::vector<std::string>{ "move_to 3" });
		g.position = { 0.5f * r.tuning.squad_far_m, 0.0f, 0.0f };
		r.bot.set_squad_goal(g);
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(r.bot.activity() == InfantryActivity::Hunt);
		r.body.s.hunt_target = false;
		r.body.s.hunt_near = false;
		g.kind = SquadGoalKind::SquadTarget;
		g.wait_for_members = true;
		g.position = { 40.0f, 0.0f, 0.0f };
		r.bot.set_squad_goal(g);
		r.body.s.blind_fire = true;
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		r.bot.update_bot(true, true);
		CHECK(r.bot.ordered_behaviour() == -1);
		r.body.s.blind_fire = false;
		CHECK(r.decide() != InfantryBehaviour::MoveTo);
	}

	TEST_CASE(
			"BBMoveTo, the owner's 2026-12-03 decision (BBMoveTo.cpp @c47317b has no hunt): a member of a squad "
			"with no accepted mission at its slot, with a hunt target and an enemy near, scores 0 and idles; the same "
			"member hunts once its squad's mission is accepted") {
		Rig r;
		OneSquad squad(r.bot);
		r.bot.update_bot(true, true);
		r.body.s.navigable = true;
		r.body.s.hunt_target = true;
		r.body.s.hunt_near = true;
		SquadGoal g;
		g.kind = SquadGoalKind::Slot;
		g.position = { 1.0f, 0.0f, 0.0f };
		r.bot.set_squad_goal(g);
		const auto &move_to = static_cast<const BBMoveTo &>(*r.bot.behaviour_of(InfantryBehaviour::MoveTo));
		CHECK(squad.squad.mission_status() == SquadMissionStatus::None);
		CHECK(r.decide() == InfantryBehaviour::Idle);
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::MoveTo) == 0.0f);
		g.position = { 0.5f * r.tuning.squad_far_m, 0.0f, 0.0f };
		r.bot.set_squad_goal(g);
		CHECK(r.decide() == InfantryBehaviour::Idle);
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::MoveTo) == 0.0f);
		squad.set_mission(SquadMissionStatus::Issued);
		CHECK(r.decide() == InfantryBehaviour::Idle);
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::MoveTo) == 0.0f);
		r.body.s.hunt_near = false;
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK(move_to.following_squad());
		CHECK(r.bot.activity() == InfantryActivity::Roam);
		squad.set_mission(SquadMissionStatus::Accepted);
		r.body.s.hunt_near = true;
		CHECK(r.decide() == InfantryBehaviour::MoveTo);
		CHECK_FALSE(move_to.following_squad());
		CHECK(r.bot.activity() == InfantryActivity::Hunt);
		CHECK(r.body.calls == std::vector<std::string>{ "move_to 1" });
	}

	TEST_CASE("orders and personality: BF2's calculateMods scales each behaviour's urgency") {
		Rig r;
		r.bot.update_bot(true, true);
		r.body.s.navigable = true;
		r.body.s.blind_fire = true;
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		std::array<float, kInfantryBehaviourCount> order{};
		order.fill(1.0f);
		order[size_t(InfantryBehaviour::Idle)] = 10.0f;
		CHECK_FALSE(r.bot.receive_order(BotOrder(order.data(), uint8_t(InfantryBehaviour::Idle))));
		r.bot.set_taking_orders(true);
		CHECK(r.bot.receive_order(BotOrder(order.data(), uint8_t(InfantryBehaviour::Idle))));
		CHECK(r.bot.ordered_behaviour() == int(InfantryBehaviour::Idle));
		CHECK(r.decide() == InfantryBehaviour::Idle);
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::Idle) == doctest::Approx(5.0f));
		r.bot.set_taking_orders(false);
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		std::array<float, kInfantryBehaviourCount> calm{};
		calm.fill(1.0f);
		calm[size_t(InfantryBehaviour::FireInfantery)] = 0.0f;
		r.bot.set_personality(calm.data());
		CHECK(r.decide() == InfantryBehaviour::Idle);
	}

	TEST_CASE("BotManager::addBot's order (OpenBF2 @c47317b): the idle order weighs every behaviour 1 and orders Idle, "
			  "and a bot not taking orders refuses it") {
		Rig r;
		r.bot.update_bot(true, true);
		r.decide();
		const float before = r.bot.weighted_urgency(InfantryBehaviour::Idle);
		r.bot.receive_idle_order(int(InfantryBehaviour::Idle));
		CHECK(r.bot.ordered_behaviour() == -1);
		r.bot.set_taking_orders(true);
		r.bot.receive_idle_order(int(InfantryBehaviour::Idle));
		CHECK(r.bot.ordered_behaviour() == int(InfantryBehaviour::Idle));
		r.decide();
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::Idle) == doctest::Approx(before));
	}

	TEST_CASE(
			"AICollisionHandler::checkIfGrenade (OpenBF2 @c47317b): a thrown explosive landing within 10 m warns the "
			"bot within 5 m or ahead of it, from its firing time for 2.8 s; only BF2's flashbang name sets the flag") {
		Rig r;
		r.body.now = 60;
		bf3::ai::test::FakeWeapon frag;
		frag.thrown = true;
		frag.blast = 5.0f;
		frag.label = "M67";
		WeaponInfoReal info(&frag);
		const Vec3 at{ 0.0f, 0.0f, 0.0f };
		const Vec3 forward{ 0.0f, 0.0f, 1.0f };
		CHECK_FALSE(check_if_grenade(r.bot, at, forward, &info, { 0.0f, 0.0f, 12.0f }));
		CHECK_FALSE(check_if_grenade(r.bot, at, forward, &info, { 0.0f, 0.0f, -8.0f }));
		CHECK_FALSE(check_if_grenade(r.bot, at, forward, &info, at));
		CHECK(check_if_grenade(r.bot, at, forward, &info, { 0.0f, 0.0f, -4.0f }));
		CHECK(check_if_grenade(r.bot, at, forward, &info, { 1.0f, 0.0f, 8.0f }));
		CHECK_FALSE(r.bot.grenade_flag());
		Vec3 where{};
		double left = 0.0;
		CHECK(r.bot.grenade_warning(where, left));
		CHECK(where.x == 1.0f);
		CHECK(left == doctest::Approx(2.8 - 1.0));
		frag.label = std::string(kGrenadeWarningFlagWeapon);
		CHECK(check_if_grenade(r.bot, at, forward, &info, { 0.0f, 0.0f, 8.0f }));
		CHECK(r.bot.grenade_flag());
		r.body.now = 60 + 4 * 60;
		CHECK_FALSE(r.bot.grenade_warning(where, left));
		frag.thrown = false;
		CHECK_FALSE(check_if_grenade(r.bot, at, forward, &info, { 0.0f, 0.0f, 8.0f }));
	}

	TEST_CASE("equipment classes: a seated bot weighs its behaviours by its class's weights, as BF2's updateBot puts "
			  "getVehicleMods on an equipment change, and by Infantry's again on foot") {
		Rig r;
		r.bot.update_bot(true, true);
		r.body.s.navigable = true;
		r.body.s.blind_fire = true;
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		std::array<float, kBotBehaviourCount> &tank = r.tuning.class_weights[size_t(EquipmentClass::Tank)];
		tank = r.tuning.class_weights[size_t(EquipmentClass::Infantry)];
		tank[size_t(InfantryBehaviour::FireInfantery)] = 0.0f;
		tank[size_t(InfantryBehaviour::Idle)] = 10.0f;
		CHECK_FALSE(r.bot.set_equipment(EquipmentClass::Infantry));
		CHECK(r.bot.set_equipment(EquipmentClass::Tank));
		CHECK_FALSE(r.bot.set_equipment(EquipmentClass::Tank));
		CHECK(r.bot.equipment() == EquipmentClass::Tank);
		CHECK(r.decide() == InfantryBehaviour::Idle);
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::Idle) == doctest::Approx(10.0f));
		CHECK(r.bot.set_equipment(EquipmentClass::Infantry));
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
	}

	TEST_CASE("binding rows: BF2's decisionMaking scales each behaviour's urgency by the modifier set the last "
			  "chosen behaviour's setVehicleBehaviour line names, for the bot's equipment class") {
		Rig r;
		r.bot.update_bot(true, true);
		r.body.s.navigable = true;
		r.body.s.blind_fire = true;
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		BehaviourRow &after_fire =
				r.tuning.binding_rows[size_t(EquipmentClass::Infantry)][size_t(InfantryBehaviour::FireInfantery)];
		after_fire[size_t(InfantryBehaviour::Idle)] = 10.0f;
		CHECK(r.decide() == InfantryBehaviour::Idle);
		CHECK(r.bot.weighted_urgency(InfantryBehaviour::Idle) == doctest::Approx(5.0f));
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		CHECK(r.decide() == InfantryBehaviour::Idle);
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		r.tuning.binding_rows[size_t(EquipmentClass::Tank)][size_t(InfantryBehaviour::FireInfantery)]
							 [size_t(InfantryBehaviour::FireInfantery)] = 0.0f;
		CHECK(r.decide() == InfantryBehaviour::Idle);
		std::array<float, kBotBehaviourCount> &tank = r.tuning.class_weights[size_t(EquipmentClass::Tank)];
		tank = r.tuning.class_weights[size_t(EquipmentClass::Infantry)];
		CHECK(r.bot.set_equipment(EquipmentClass::Tank));
		CHECK(r.decide() == InfantryBehaviour::FireInfantery);
		CHECK(r.decide() == InfantryBehaviour::Idle);
	}

	TEST_CASE("bb.* tuning: the defaults round-trip, out-of-range and unknown keys refused, the weights and curves "
			  "being the .ai scripts', weights reorder the choice") {
		const BehaviourTuning def;
		BehaviourTuning t;
		const std::string text = format_behaviour_tuning(def);
		CHECK(text.find(".weight") == std::string::npos);
		size_t start = 0;
		while (start < text.size()) {
			const size_t end = text.find('\n', start);
			const std::string line = text.substr(start, end - start);
			const size_t eq = line.find(" = ");
			REQUIRE(eq != std::string::npos);
			CHECK(parse_behaviour_setting(line.substr(0, eq), line.substr(eq + 3), t).fault == core::KeyFault::None);
			start = end == std::string::npos ? text.size() : end + 1;
		}
		CHECK(t == def);
		CHECK(is_behaviour_key("bb.idle.weight"));
		CHECK_FALSE(is_behaviour_key("ai.max_bots"));
		CHECK(parse_behaviour_setting("bb.nope", "1", t).fault == core::KeyFault::UnknownKey);
		CHECK(parse_behaviour_setting("bb.decision_ticks", "6", t).fault == core::KeyFault::UnknownKey);
		CHECK(parse_behaviour_setting("bb.resupply_used_mags", "101", t).fault == core::KeyFault::OutOfRange);
		CHECK(parse_behaviour_setting("bb.idle.weight", "1", t).fault == core::KeyFault::UnknownKey);
		CHECK(parse_behaviour_setting("bb.idle.slope", "1", t).fault == core::KeyFault::UnknownKey);
		CHECK(t == def);

		Rig r;
		r.tuning.curves[size_t(InfantryBehaviour::Idle)].weight = 20.0f;
		BotMain tuned(1, 1, 1, r.body, r.tuning);
		tuned.update_bot(true, true);
		r.body.s.navigable = true;
		r.body.s.enemy_visible = true;
		tuned.decision_making(sim::kTickSeconds);
		CHECK(tuned.behaviour() == InfantryBehaviour::Idle);
		r.tuning.curves[size_t(InfantryBehaviour::Idle)].offset = 0.1f;
		BotMain sloped(2, 2, 1, r.body, r.tuning);
		sloped.update_bot(true, true);
		sloped.decision_making(sim::kTickSeconds);
		CHECK(sloped.behaviour() == InfantryBehaviour::Idle);
		sloped.decision_making(sim::kTickSeconds);
		CHECK(sloped.behaviour() == InfantryBehaviour::FireInfantery);
	}

	TEST_CASE("infantry plan entries: the five bodies exist and drive the body through a BotPlan") {
		AiSettings settings;
		FakeBody body;
		BotPlan script(body);
		for (const char *name : { "EntryInfanteryMoveTo", "EntryInfanteryMoveToObject", "EntrySoldierPose",
					 "EntryTrigger", "EntrySense" }) {
			const PlanEntryKind *kind = find_plan_entry_kind(name);
			REQUIRE(kind != nullptr);
			CHECK(kind->has_body);
			const std::unique_ptr<BAPEntry> entry = create_plan_entry(name, settings);
			REQUIRE(entry != nullptr);
			CHECK(entry->target_id() == kind->target);
			CHECK(infantry_interpreter().entry(kind->target, BotLodLevel::Full) != nullptr);
		}
		CHECK(infantry_interpreter().entry(BAPStatementType::AimAt, BotLodLevel::Full) == nullptr);
		script.clear(InfantryActivity::Fight);
		PlanArgs a;
		a.focus = SenseFocus::Target;
		CHECK(script.add(BAPStatementType::Sense, a));
		a.trigger = TriggerKind::Aimed;
		CHECK(script.add(BAPStatementType::Trigger, a));
		a.object = ObjectGoal::Target;
		CHECK(script.add(BAPStatementType::MoveToObject, a));
		a.move = MoveGoal::Cover;
		CHECK(script.add(BAPStatementType::MoveTo, a));
		CHECK_FALSE(script.add(BAPStatementType::AimAt, a));
		CHECK(script.root().size() == 4u);
		CHECK(script.execute(nullptr));
		CHECK(body.calls == std::vector<std::string>{ "sense 0", "trigger 0", "move_to_object 0", "move_to 2" });
	}

	TEST_CASE("add_tdm_bots gives every bot an AiBotSource, and every activity is its last decision's winner") {
		struct DecisionCheck final : host::TdmBotObserver {
			std::array<InfantryActivity, 64> last{};
			std::array<bool, 64> seen{};
			uint64_t decisions = 0, activities = 0, mismatches = 0, undecided = 0, fights = 0;
			void decided(sim::Tick, uint8_t p_bot, InfantryBehaviour p_winner, InfantryActivity p_activity) override {
				last[p_bot] = p_activity;
				seen[p_bot] = true;
				++decisions;
				fights += p_winner == InfantryBehaviour::FireInfantery ? 1u : 0u;
			}
			void activity(sim::Tick, uint8_t p_bot, host::TdmBotActivity p_activity) override {
				if (p_activity == host::TdmBotActivity::Dead || p_activity == host::TdmBotActivity::Restricted) {
					return;
				}
				++activities;
				if (!seen[p_bot]) {
					++undecided;
				} else if (host::tdm_activity(last[p_bot]) != p_activity) {
					++mismatches;
				}
			}
		};
		const std::shared_ptr<const host::SharedLevel> level = bf3::test::gunplay::synthetic_floor();
		REQUIRE(level != nullptr);
		host::GameServer server;
		host::GameServerConfig cfg;
		cfg.level = level;
		cfg.max_slots = 16;
		auto bots = std::make_shared<host::TdmBotConfig>();
		bf3::test::use_shipped_bot_ai(*bots);
		bots->count = 8;
		bots->stats = std::make_shared<host::TdmBotStats>();
		auto check = std::make_shared<DecisionCheck>();
		bots->observer = check;
		cfg.tdm_bots = bots;
		REQUIRE(server.init(cfg).ok());
		CHECK(bots->stats->bots.load() == 8u);
		CHECK(bots->stats->bf2_bots.load() == 8u);
		std::vector<host::OutDatagram> out;
		for (int i = 0; i < 600; ++i) {
			out.clear();
			server.tick(out);
		}
		CHECK(check->activities > 8u * 500u);
		CHECK(check->undecided == 0u);
		CHECK(check->mismatches == 0u);
		CHECK(check->fights > 0u);
		CHECK(check->decisions == bots->stats->decisions.load());
		CHECK(check->decisions < check->activities / 3u);
		CHECK(bots->stats->unplanned_decisions.load() < check->decisions);
		MESSAGE("8 bots, 600 ticks: " << check->decisions << " decisions (" << bots->stats->unplanned_decisions.load()
									  << " on a sense change) over " << check->activities << " bot-ticks");
	}
}
