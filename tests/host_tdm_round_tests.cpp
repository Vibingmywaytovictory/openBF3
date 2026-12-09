#include <doctest/doctest.h>

#include "bf3/ai/actionplan/aim_actions.h"
#include "bf3/ai/actionplan/conditions.h"
#include "bf3/ai/main/bot_skill.h"
#include "bf3/core/gameplay/eor_timeline.h"
#include "bf3/core/gameplay/logic_graph.h"
#include "bf3/core/thread_pool.h"
#include "bf3/core/util/percentile.h"
#include "bf3/host/ai_bot_source.h"
#include "bf3/host/ai_world.h"
#include "bf3/host/gadgets.h"
#include "bf3/host/game_server.h"
#include "bf3/host/gunplay.h"
#include "bf3/host/server_view.h"
#include "bf3/host/tdm_brain.h"
#include "bf3/sim/bots/perception.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/command.h"
#include "bf3/sim/logic/round_natives.h"
#include "bf3/sim/static_world.h"

#include "ai_infantry_fakes.h"
#include "ai_knowledge_fakes.h"
#include "ai_shipped_config.h"
#include "gunplay_fixture.h"
#include "squad_focus_orders.h"
#include "tdm_bot_body.h"
#include "tdm_bot_shared.h"
#include "tdm_bot_support.h"
#include "tdm_fixture.h"
#include "test_scratch.h"
#include "test_support.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

using namespace bf3;
namespace tg = bf3::test::gunplay;
namespace tt = bf3::test::tdm;
namespace sb = bf3::sim::bots;

namespace {

constexpr bool kRuNtLanded = true;

constexpr float kDeg = sim::kPi / 180.0f;

constexpr uint64_t kReplayDecisionHash = 0x932518dc57253705ull;
constexpr uint64_t kReplayWorldHash = 0x270b4a0701c405f8ull;

void pending_skip(const char *p_row) {
	std::printf("%s: PENDING (ru, nt): needs run_tdm and the v3 codecs on the branch\n", p_row);
	bf3::test::skip_install_case("PENDING (ru, nt)");
}

void quad(std::vector<sim::StaticTriangle> &r_out, const sim::Vec3 &p_a, const sim::Vec3 &p_b, const sim::Vec3 &p_c, const sim::Vec3 &p_d) {
	sim::StaticTriangle t;
	t.v = { p_a, p_b, p_c };
	r_out.push_back(t);
	t.v = { p_a, p_c, p_d };
	r_out.push_back(t);
}

std::unique_ptr<sim::CollisionWorld> wall_world() {
	std::vector<sim::StaticTriangle> t;
	for (float x = -100.0f; x < 100.0f; x += 10.0f) {
		for (float z = -100.0f; z < 100.0f; z += 10.0f) {
			quad(t, { x, 0, z }, { x, 0, z + 10.0f }, { x + 10.0f, 0, z + 10.0f }, { x + 10.0f, 0, z });
		}
	}
	quad(t, { -5, 0, 10 }, { -5, 4, 10 }, { 5, 4, 10 }, { 5, 0, 10 });
	quad(t, { -5, 0, 10 }, { 5, 0, 10 }, { 5, 4, 10 }, { -5, 4, 10 });
	core::Result<std::shared_ptr<const sim::StaticWorldShapes>> shapes = sim::build_static_world(std::span<const sim::StaticTriangle>(t));
	REQUIRE(shapes.ok());
	core::Result<std::unique_ptr<sim::CollisionWorld>> world = sim::CollisionWorld::create(*shapes);
	REQUIRE(world.ok());
	return std::move(*world);
}

std::unique_ptr<sim::CollisionWorld> low_wall_world() {
	std::vector<sim::StaticTriangle> t;
	quad(t, { -100, 0, -100 }, { -100, 0, 100 }, { 100, 0, 100 }, { 100, 0, -100 });
	quad(t, { -5, 0, 18 }, { -5, 1.45f, 18 }, { 5, 1.45f, 18 }, { 5, 0, 18 });
	quad(t, { -5, 0, 18 }, { 5, 0, 18 }, { 5, 1.45f, 18 }, { -5, 1.45f, 18 });
	core::Result<std::shared_ptr<const sim::StaticWorldShapes>> shapes = sim::build_static_world(std::span<const sim::StaticTriangle>(t));
	REQUIRE(shapes.ok());
	core::Result<std::unique_ptr<sim::CollisionWorld>> world = sim::CollisionWorld::create(*shapes);
	REQUIRE(world.ok());
	return std::move(*world);
}

sim::SoldierState soldier_at(const sim::Vec3 &p_feet, float p_yaw = 0.0f) {
	sim::SoldierState s;
	s.position = p_feet;
	s.yaw = sim::quantize_yaw(p_yaw);
	s.flags = sim::soldier_flags::kAlive | sim::soldier_flags::kGrounded;
	s.mode = sim::MoveMode::OnGround;
	s.life = 1;
	s.health = 100.0f;
	return s;
}

}

namespace m2b_fake {

struct FakeView final : host::ServerView {
	std::vector<sim::SoldierState> slots;
	std::vector<uint8_t> teams;
	const sim::CollisionWorld *world_ = nullptr;
	sim::Tick now = 0;
	std::vector<host::DownedSoldier> down;
	net::MatchPhase phase_ = net::MatchPhase::InRound;
	bool restricted = false;
	std::vector<uint8_t> kits;

	std::span<const sim::SoldierState> states() const override { return slots; }
	uint8_t team(uint8_t p_slot) const override { return p_slot < teams.size() ? teams[p_slot] : 0; }
	bool alive(uint8_t p_slot) const override {
		return p_slot < slots.size() && (slots[p_slot].flags & sim::soldier_flags::kAlive) != 0 && slots[p_slot].mode != sim::MoveMode::Dead;
	}
	const sim::weapons::SoldierWeaponsState &weapons(uint8_t) const override {
		static const sim::weapons::SoldierWeaponsState s_empty;
		return s_empty;
	}
	const sim::CollisionWorld &world() const override { return *world_; }
	sim::Tick tick() const override { return now + 1; }
	std::span<const host::DownedSoldier> downed() const override { return down; }
	net::MatchPhase phase() const override { return phase_; }
	bool input_restricted() const override { return restricted; }
	uint8_t kit(uint8_t p_slot) const override { return p_slot < kits.size() ? kits[p_slot] : 0; }
	mutable std::vector<uint8_t> spot_presses;
	void post_spot_press(uint8_t p_slot) const override { spot_presses.push_back(p_slot); }
	mutable std::vector<std::pair<uint8_t, net::OrderRequest>> posted;
	void post_order(uint8_t p_slot, const net::OrderRequest &p_request) const override {
		posted.push_back({ p_slot, p_request });
	}
	std::vector<host::StoredOrder> orders;
	std::vector<uint8_t> bots;
	host::StoredOrder stored_order(uint8_t p_slot) const override {
		return p_slot < orders.size() ? orders[p_slot] : host::StoredOrder{};
	}
	bool bot(uint8_t p_slot) const override { return p_slot < bots.size() && bots[p_slot] != 0; }
};

struct Recorder final : host::TdmBotObserver {
	std::vector<std::pair<uint8_t, uint8_t>> detected_pairs;
	std::vector<host::TdmBotActivity> activities;
	void detected(const host::ServerView &, sim::Tick, uint8_t p_bot, uint8_t p_target, const sim::Vec3 &) override { detected_pairs.push_back({ p_bot, p_target }); }
	void activity(sim::Tick, uint8_t, host::TdmBotActivity p_activity) override { activities.push_back(p_activity); }
};

}

TEST_SUITE("host-tdm-bots-unit") {
	TEST_CASE("perception: FOV, range, walls, detection time, forgetting, the stagger") {
		const std::unique_ptr<sim::CollisionWorld> world = wall_world();
		sb::PerceptionParams params;
		CHECK(sb::detection_time(params, 10.0f) == doctest::Approx(0.2f));
		CHECK(sb::detection_time(params, 100.0f) == doctest::Approx(1.5f));
		CHECK(sb::detection_time(params, 55.0f) == doctest::Approx(0.85f));
		CHECK(sb::detection_time(params, 1.0f) == doctest::Approx(0.2f));
		CHECK(sb::detection_time(params, 500.0f) == doctest::Approx(1.5f));

		uint32_t hits = 0;
		for (sim::Tick t = 0; t < 60; ++t) {
			for (uint8_t s = 0; s < 12; ++s) {
				hits += sb::perception_tick(s, t, 6) ? 1u : 0u;
			}
		}
		CHECK(hits == 120);
		CHECK(sb::perception_tick(5, 1, 6));
		CHECK_FALSE(sb::perception_tick(5, 2, 6));

		std::vector<sim::SoldierState> states(6);
		std::vector<uint8_t> teams{ 1, 2, 2, 2, 2, 1 };
		std::vector<uint8_t> alive(6, 1);
		std::vector<uint8_t> firing(6, 0);
		states[0] = soldier_at({ 0, 0, 0 });
		states[1] = soldier_at({ 20, 0, 20 });
		states[2] = soldier_at({ 0, 0, 20 });
		states[3] = soldier_at({ 0, 0, -20 });
		states[4] = soldier_at({ 8, 0, 130 });
		states[5] = soldier_at({ -20, 0, 20 });
		sb::Perception p(params);
		sb::PerceptionInput in;
		in.self = 0;
		in.team = 1;
		in.eye = { 0, 1.6f, 0 };
		in.yaw = sim::quantize_yaw(0.0f);
		in.states = states;
		in.teams = teams;
		in.alive = alive;
		in.firing = firing;
		in.world = world.get();

		int detected_at = -1;
		uint32_t rays = 0;
		for (int u = 0; u < 8; ++u) {
			in.tick = sim::Tick(6 * (u + 1));
			rays += p.update(in);
			const sb::PerceivedEnemy *e1 = p.find(1);
			REQUIRE(e1 != nullptr);
			CHECK(e1->visible);
			if (e1->detected && detected_at < 0) {
				detected_at = u;
				CHECK(p.newly_detected().size() == 1);
				CHECK(p.newly_detected()[0] == 1);
			}
		}
		CHECK(detected_at == 4);
		CHECK(p.find(2) == nullptr);
		CHECK(p.find(3) == nullptr);
		CHECK(p.find(4) == nullptr);
		CHECK(p.find(5) == nullptr);
		CHECK(rays <= 8u * 2u * params.max_candidates);

		states[1].velocity = { 3.0f, 0.0f, 0.0f };
		firing[1] = 1;
		sb::Perception fast(params);
		in.tick = 6;
		fast.update(in);
		CHECK_FALSE(fast.find(1)->detected);
		in.tick = 12;
		fast.update(in);
		CHECK(fast.find(1)->detected);

		states[1].position = { 0, 0, 25 };
		const sim::Tick seen = p.find(1)->last_visible;
		in.tick = seen + 6;
		p.update(in);
		REQUIRE(p.find(1) != nullptr);
		CHECK_FALSE(p.find(1)->visible);
		CHECK(p.find(1)->last_visible == seen);
		in.tick = seen + 180;
		p.update(in);
		CHECK(p.find(1) != nullptr);
		in.tick = seen + 186;
		p.update(in);
		CHECK(p.find(1) == nullptr);

		states[1].position = { 20, 0, 20 };
		in.tick += 6;
		p.update(in);
		REQUIRE(p.find(1) != nullptr);
		alive[1] = 0;
		in.tick += 6;
		p.update(in);
		CHECK(p.find(1) == nullptr);

		std::vector<sim::SoldierState> many(11);
		std::vector<uint8_t> many_teams(11, 2);
		many_teams[0] = 1;
		many[0] = soldier_at({ 0, 0, 0 });
		for (int i = 1; i <= 10; ++i) {
			many[size_t(i)] = soldier_at({ 24.0f + 4.0f * float(i), 0, 40 });
		}
		sb::PerceptionInput m = in;
		m.states = many;
		m.teams = many_teams;
		m.alive = {};
		m.firing = {};
		sb::Perception pm(params);
		m.tick = 6;
		CHECK(pm.update(m) == 4u);
		CHECK(pm.find(1)->chest_visible);
		CHECK(pm.enemies().size() == 4u);
		CHECK(pm.find(1) != nullptr);
		CHECK(pm.find(4) != nullptr);
		CHECK(pm.find(5) == nullptr);
	}

	TEST_CASE("perception: an update integrates the ticks its caller gives since its last look, and keeps that look's "
			  "tick") {
		const std::unique_ptr<sim::CollisionWorld> world = wall_world();
		sb::PerceptionParams params;
		std::vector<sim::SoldierState> states{ soldier_at({ 0, 0, 0 }), soldier_at({ 20, 0, 20 }) };
		std::vector<uint8_t> teams{ 1, 2 };
		std::vector<uint8_t> alive(2, 1);
		sb::PerceptionInput in;
		in.self = 0;
		in.team = 1;
		in.eye = { 0, 1.6f, 0 };
		in.yaw = sim::quantize_yaw(0.0f);
		in.states = states;
		in.teams = teams;
		in.alive = alive;
		in.world = world.get();
		in.tick = 30;
		sb::Perception staggered(params), sparse(params);
		CHECK(sparse.updated() == 0u);
		staggered.update(in);
		in.elapsed_ticks = 12;
		sparse.update(in);
		CHECK(sparse.updated() == 30u);
		REQUIRE(staggered.find(1) != nullptr);
		REQUIRE(sparse.find(1) != nullptr);
		CHECK(sparse.find(1)->detection == doctest::Approx(2.0f * staggered.find(1)->detection));
		CHECK_FALSE(sparse.find(1)->detected);
		in.tick = 54;
		in.elapsed_ticks = 24;
		sparse.update(in);
		CHECK(sparse.find(1)->detected);
		CHECK(sparse.updated() == 54u);
		sparse.reset();
		CHECK(sparse.updated() == 0u);
	}

	TEST_CASE("perception: the chest ray first; only the head over a low wall is recorded as such") {
		const std::unique_ptr<sim::CollisionWorld> world = low_wall_world();
		sb::PerceptionParams params;
		std::vector<sim::SoldierState> states(3);
		const std::vector<uint8_t> teams{ 1, 2, 2 };
		states[0] = soldier_at({ 0, 0, 0 });
		states[1] = soldier_at({ 0, 0, 20 });
		states[2] = soldier_at({ 15, 0, 20 });
		sb::Perception p(params);
		sb::PerceptionInput in;
		in.self = 0;
		in.team = 1;
		in.eye = { 0, 1.6f, 0 };
		in.yaw = sim::quantize_yaw(0.0f);
		in.states = states;
		in.teams = teams;
		in.world = world.get();
		in.tick = 6;
		CHECK(p.update(in) == 3u);
		const sb::PerceivedEnemy *e1 = p.find(1);
		const sb::PerceivedEnemy *e2 = p.find(2);
		REQUIRE(e1 != nullptr);
		REQUIRE(e2 != nullptr);
		CHECK(e1->visible);
		CHECK_FALSE(e1->chest_visible);
		CHECK(e2->visible);
		CHECK(e2->chest_visible);
	}

	TEST_CASE("perception: a vehicle hull hides the soldier behind it, except from the vehicle's own crew") {
		const std::unique_ptr<sim::CollisionWorld> world = wall_world();
		sb::PerceptionParams params;
		std::vector<sim::SoldierState> states(2);
		const std::vector<uint8_t> teams{ 1, 2 };
		states[0] = soldier_at({ 0, 0, 0 });
		states[1] = soldier_at({ 20, 0, 20 });
		const sim::vehicles::HullBox box{ { 0.0f, 1.0f, 0.0f }, { 1.5f, 1.0f, 3.0f } };
		sim::vehicles::VehicleTarget jeep;
		jeep.target = sim::vehicles::hull_target(box,
				core::Transform::from_rotation_translation({ 0.0f, 0.0f, 0.0f, 1.0f }, { 10.0f, 0.0f, 10.0f }),
				sim::vehicles::kVehicleTargetIdBase, 0);
		std::vector<sim::vehicles::VehicleTarget> vehicles{ jeep };
		sb::PerceptionInput in;
		in.self = 0;
		in.team = 1;
		in.eye = { 0, 1.6f, 0 };
		in.yaw = sim::quantize_yaw(0.0f);
		in.states = states;
		in.teams = teams;
		in.world = world.get();
		in.tick = 6;

		sb::Perception open(params);
		CHECK(open.update(in) == 1u);
		REQUIRE(open.find(1) != nullptr);
		CHECK(open.find(1)->visible);

		in.vehicles = vehicles;
		sb::Perception hidden(params);
		CHECK(hidden.update(in) == 2u);
		CHECK(hidden.find(1) == nullptr);

		vehicles[0].crew[0] = 0;
		vehicles[0].crew_count = 1;
		sb::Perception crew(params);
		crew.update(in);
		REQUIRE(crew.find(1) != nullptr);
		CHECK(crew.find(1)->visible);
	}

	TEST_CASE("perception: hearing gives a position estimate, never a detection; hostile values are skipped") {
		sb::PerceptionParams params;
		std::vector<sim::SoldierState> states(3);
		std::vector<uint8_t> teams{ 1, 2, 2 };
		states[0] = soldier_at({ 0, 0, 0 });
		states[1] = soldier_at({ 0, 0, -40 });
		states[2] = soldier_at({ 0, 0, -90 });
		std::vector<sb::HeardShot> shots{ { 1, { 0, 1.5f, -40 }, 10 }, { 2, { 0, 1.5f, -90 }, 10 }, { 1, { 0, 1.5f, -40 }, 1 } };
		sb::Perception p(params);
		sb::PerceptionInput in;
		in.self = 0;
		in.team = 1;
		in.tick = 12;
		in.eye = { 0, 1.6f, 0 };
		in.states = states;
		in.teams = teams;
		in.shots = shots;
		in.seed = 7;
		CHECK(p.update(in) == 0u);
		const sb::PerceivedEnemy *e = p.find(1);
		REQUIRE(e != nullptr);
		CHECK(e->heard);
		CHECK_FALSE(e->detected);
		CHECK_FALSE(e->ever_visible);
		CHECK(e->last_seen == 10);
		const float err = std::hypot(e->last_position[0] - 0.0f, e->last_position[2] + 40.0f);
		CHECK(err <= params.hearing_error_m + 1e-3f);
		CHECK(p.find(2) == nullptr);
		CHECK(p.heard_last() == 1u);

		sb::Perception q(params);
		q.update(in);
		CHECK(q.find(1)->last_position == e->last_position);

		states[1].position = { NAN, 0, 0 };
		std::vector<sb::HeardShot> bad{ { 1, { NAN, 0, 0 }, 12 }, { 200, { 0, 0, 1 }, 12 }, { 0, { 0, 0, 1 }, 12 } };
		in.shots = bad;
		sb::Perception r(params);
		CHECK(r.update(in) == 0u);
		CHECK(r.enemies().empty());
	}

	TEST_CASE("bot_tuning.cfg: the shipped file is the compiled-in defaults; hostile files fail") {
		std::ifstream f(OPENBF3_BOT_TUNING_CFG, std::ios::binary);
		REQUIRE(f.good());
		std::stringstream ss;
		ss << f.rdbuf();
		host::TdmBotConfig parsed;
		parsed.count = 7;
		const core::Status st = host::parse_bot_tuning(ss.str(), parsed);
		REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
		const host::TdmBotConfig def;
		CHECK(parsed.count == 7);
		CHECK(parsed.w_distance == def.w_distance);
		CHECK(parsed.burst_min_rounds == def.burst_min_rounds);
		CHECK(parsed.burst_max_rounds == def.burst_max_rounds);
		CHECK(parsed.perception.fov_h_deg == def.perception.fov_h_deg);
		CHECK(parsed.perception.update_ticks == def.perception.update_ticks);
		CHECK(parsed.perception.hearing_radius_m == def.perception.hearing_radius_m);
		CHECK(parsed.perception.chest_height_m == def.perception.chest_height_m);
		CHECK(parsed.revive_radius_m == def.revive_radius_m);
		CHECK(parsed.regen_until_hp == def.regen_until_hp);
		CHECK(parsed.behaviours == def.behaviours);
		CHECK(parsed.strategy == def.strategy);

		host::TdmBotConfig one;
		REQUIRE(host::parse_bot_tuning("# c\n  w_aim = 2.5 # trailing\n\nperception.update_ticks=3\n", one).ok());
		CHECK(one.w_aim == doctest::Approx(2.5f));
		CHECK(one.perception.update_ticks == 3);
		CHECK(one.w_damage == def.w_damage);
		REQUIRE(host::parse_bot_tuning("bb.resupply_used_mags = 3\n", one).ok());
		CHECK_FALSE(host::parse_bot_tuning("bb.random.weight = 2.5\n", one).ok());
		CHECK(one.behaviours.resupply_used_mags == 3u);

		for (const char *bad : { "nope = 1\n", "w_aim = nan\n", "w_aim = 2000\n", "w_aim\n", "w_aim = 1x\n",
					 "skill_min = 0.3\n", "reaction_min_s = 0.25\n", "aim.e0_deg = 3\n", "aim.skill_scale = 1\n",
					 "perception.update_ticks = 0\n", "count = 65\n", "= 3\n", "ai.nope = 1\n", "ai.max_bots = 12\n",
					 "ai.enable_air_ai = 1\n", "bb.nope = 1\n", "bb.decision_ticks = 0\n", "bb.idle.weight = -1\n",
					 "sai.nope = 1\n", "sai.period_ticks = 0\n", "sai.order.random = -1\n",
					 "bb.mission_arrive_m = 0\n" }) {
			host::TdmBotConfig c;
			c.w_aim = 0.42f;
			const core::Status r = host::parse_bot_tuning(bad, c);
			CHECK_MESSAGE(!r.ok(), bad);
			CHECK(c.w_aim == doctest::Approx(0.42f));
		}
		host::TdmBotConfig big;
		CHECK_FALSE(host::parse_bot_tuning(std::string(host::kMaxBotTuningBytes + 1, '#'), big).ok());
		CHECK_FALSE(host::parse_bot_tuning(std::string(host::kMaxBotTuningLines, '\n'), big).ok());
		CHECK(host::parse_bot_tuning(std::string(host::kMaxBotTuningLines - 1, '\n'), big).ok());
		CHECK_FALSE(host::load_bot_tuning("no/such/bot_tuning.cfg", big).ok());
	}
	TEST_CASE("the bots' AI scripts: beside the config directory, the common scripts give the settings and weights "
			  "and the level's derived areas its strategic areas; a broken derived script stops the bots") {
		const std::filesystem::path root = host::bot_ai_root(OPENBF3_BOT_TUNING_CFG);
		CHECK(std::filesystem::exists(root / "AIDefault.ai"));
		host::TdmBotConfig c;
		c.behaviours.curves[0].weight = 99.0f;
		const core::Status st = host::load_bot_ai(root, "MP_Subway",
				"aiStrategicArea.createFromControlPoint A 0 30\naiStrategicArea.setActive A\naiStrategicArea.setSide "
				"1\n",
				c);
		REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
		CHECK(c.behaviours == bf3::test::shipped_behaviour_tuning());
		REQUIRE(c.ai.mods_of(c.ai.vehicle("Infantry")) != nullptr);
		CHECK(c.behaviours.curves[0].weight == c.ai.basic_bot_weights[0] * c.ai.mods_of(c.ai.vehicle("Infantry"))[0]);
		CHECK(c.ai.bot_skill == 0.75f);
		CHECK(c.ai.sides == 2u);
		CHECK(c.ai.vehicle("Infantry") == 0);
		REQUIRE(c.strategic_areas.size() == 1u);
		CHECK(c.strategic_areas[0].side == 1);
		host::TdmBotConfig broken;
		broken.ai.bot_skill = 0.5f;
		const core::Status none = host::load_bot_ai(root, "MP_Subway", "aiStrategicArea.setSide 1\n", broken);
		REQUIRE_FALSE(none.ok());
		CHECK(none.error().message.find("StrategicAreas.ai") != std::string::npos);
		CHECK(broken.ai.bot_skill == 0.5f);
	}

	TEST_CASE("the bots' AI scripts: a weaponTemplate named after a weapon's variant reaches the bot body's aim "
			  "deviation, every other weapon keeps the constructor's template") {
		const std::filesystem::path shipped = host::bot_ai_root(OPENBF3_BOT_TUNING_CFG);
		const bf3::test::ScratchDir scratch("bot-weapons");
		const std::filesystem::path root = scratch.path();
		std::filesystem::create_directories(ai::level_ai_script(root, "XP9_Gun").parent_path());
		std::filesystem::copy_file(shipped / ai::kAiDefaultScript, root / ai::kAiDefaultScript);
		std::filesystem::copy_file(shipped / ai::kAiBehavioursScript, root / ai::kAiBehavioursScript);
		std::ofstream(ai::level_ai_script(root, "XP9_Gun"), std::ios::binary)
				<< "weaponTemplate.create TestRifle\nweaponTemplate.deviation 0\n";
		host::TdmBotConfig c;
		const core::Status st =
				host::load_bot_ai(root, "XP9_Gun", "aiStrategicArea.createFromControlPoint A 0 30\n", c);
		std::error_code ec;
		std::filesystem::remove_all(root, ec);
		REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
		sim::weapons::WeaponSimDef rifle, other;
		rifle.variant = "TestRifle";
		other.variant = "OtherRifle";
		CHECK(host::tdm_bot::aim_sigma_deg(c, &rifle, 0.75f, 0.0) == 0.0f);
		CHECK(host::tdm_bot::aim_sigma_deg(c, &other, 0.75f, 0.0) == doctest::Approx(1.75f));
		CHECK(host::tdm_bot::aim_sigma_deg(c, nullptr, 0.75f, 0.0) == doctest::Approx(1.75f));
		CHECK(host::tdm_bot::aim_sigma_deg(host::TdmBotConfig{}, &rifle, 0.75f, 0.0) == doctest::Approx(1.75f));
	}

	TEST_CASE("botSkill reaches the bot body: a fresh fire plan's first shot waits BBPFireInfantery's delay, a switch "
			  "while a target is held waits only below skill 0.3, the aim error is WeaponObject's deviation") {
		const std::unique_ptr<sim::CollisionWorld> world = wall_world();
		struct Run {
			sim::Tick first_wait = 0, switch_wait = 0;
			float max_err = 0.0f;
		};
		auto run = [&](float p_skill) {
			m2b_fake::FakeView view;
			view.world_ = world.get();
			view.teams = { 1, 2, 2 };
			view.kits = { 0, 0, 0 };
			view.slots = { soldier_at({ 0, 0, 0 }), soldier_at({ 20, 0, 20 }), soldier_at({ -30, 0, 30 }) };
			auto cfg = std::make_shared<host::TdmBotConfig>();
			bf3::test::use_shipped_bot_ai(*cfg);
			cfg->ai.bot_skill = p_skill;
			host::TdmBrainHost h;
			h.view = &view;
			h.match_seed = 7;
			h.rules = true;
			core::Result<std::shared_ptr<host::TdmShared>> shared = host::make_tdm_shared(h, cfg);
			REQUIRE(shared.ok());
			host::TdmShared &sh = **shared;
			host::tdm_bot::BotBody body;
			body.attach(*shared, 0);
			body.set_slot(0);
			body.new_life(0, view.slots[0]);
			CHECK(body.skill == p_skill);
			Run r;
			sim::Tick t = 1;
			for (; t <= 300 && body.targeting.target() < 0; ++t) {
				view.now = t - 1;
				sh.begin_tick(t);
				body.see(t, view.slots[0], view.slots);
			}
			REQUIRE(body.targeting.target() == 1);
			r.first_wait = body.targeting.react_at() - body.targeting.target_since();
			const sim::Tick fight_from = t;
			for (; t <= 600; ++t) {
				view.now = t - 1;
				sh.begin_tick(t);
				const host::tdm_bot::Sighting s = body.see(t, view.slots[0], view.slots);
				REQUIRE(body.targeting.target() == 1);
				REQUIRE(s.enemy != nullptr);
				REQUIRE(s.enemy->chest_visible);
				const sim::SoldierState &self = view.slots[0];
				const sim::Vec3 eye = sh.eye_point(self);
				const host::tdm_bot::BotFrame f{ t, self, view.states(), view.world(), eye, s.enemy, s.visible, 1,
					false, host::tdm_bot::BotArms(nullptr, 0), nullptr };
				host::tdm_bot::BotIntent got, exact;
				body.aim_target(f, got);
				exact.aim_at(eye, sh.chest_point(view.slots[1]));
				r.max_err = std::max(r.max_err, std::fabs(host::tdm_bot::wrap(got.want_yaw - exact.want_yaw)));
				const sb::PerceivedEnemy *other = body.awareness.perception().find(2);
				if (t - fight_from >= 60 && other != nullptr && other->detected) {
					break;
				}
			}
			REQUIRE(t <= 600);
			view.slots[1] = soldier_at({ 60, 0, -60 });
			const sim::Tick hidden = t;
			for (++t; t <= hidden + 80 && body.targeting.target() != 2; ++t) {
				view.now = t - 1;
				sh.begin_tick(t);
				body.see(t, view.slots[0], view.slots);
			}
			REQUIRE(body.targeting.target() == 2);
			r.switch_wait = body.targeting.react_at() - body.targeting.target_since();
			return r;
		};
		const auto lo = [](float p_skill) { return sim::seconds_to_ticks(ai::fire_delay_s(p_skill, 0.0f)); };
		const auto hi = [](float p_skill) { return sim::seconds_to_ticks(ai::fire_delay_s(p_skill, 1.0f)); };

		const Run best = run(1.0f);
		CHECK(best.first_wait == 0u);
		CHECK(best.switch_wait == 0u);
		CHECK(best.max_err == 0.0f);

		const Run shipped = run(0.75f);
		CHECK(shipped.first_wait >= lo(0.75f));
		CHECK(shipped.first_wait <= hi(0.75f));
		CHECK(shipped.switch_wait == 0u);
		CHECK(shipped.max_err > 0.5f * kDeg);
		CHECK(shipped.max_err < 4.0f * 1.75f * kDeg);

		const Run poor = run(0.2f);
		CHECK(poor.first_wait >= lo(0.2f));
		CHECK(poor.first_wait <= hi(0.2f));
		CHECK(poor.switch_wait >= lo(0.2f));
		CHECK(poor.switch_wait <= hi(0.2f));
		CHECK(poor.max_err > shipped.max_err);
		CHECK(poor.max_err < 4.0f * 5.6f * kDeg);
	}

	TEST_CASE("support and squads: under a squad order a bot helps a mate within bb.order_detour_m of its way to the "
			  "mission, or any mate once inside the mission's free radius; a follower helps only its squad mates") {
		namespace tb = host::tdm_bot;
		ai::BehaviourTuning b;
		b.order_detour_m = 2.0f;
		const sim::Vec3 self{ 0.0f, 0.0f, 0.0f };
		const tb::SupportWay free;
		tb::SupportWay mission;
		mission.point = sim::Vec3{ 40.0f, 3.0f, 0.0f };
		mission.free_within_m = 10.0f;
		tb::SupportWay follower;
		follower.following = true;
		follower.squad_mates = (uint64_t(1) << 5) | (uint64_t(1) << 63);
		CHECK(tb::may_help(b, free, self, sim::Vec3{ -12.0f, 0.0f, 9.0f }, 7));
		CHECK(tb::may_help(b, mission, self, sim::Vec3{ 20.0f, 0.0f, 0.0f }, 7));
		CHECK(tb::may_help(b, mission, self, sim::Vec3{ 20.0f, 0.0f, 4.0f }, 7));
		CHECK_FALSE(tb::may_help(b, mission, self, sim::Vec3{ 20.0f, 0.0f, 7.0f }, 5));
		CHECK_FALSE(tb::may_help(b, mission, self, sim::Vec3{ -5.0f, 0.0f, 0.0f }, 5));
		CHECK(tb::may_help(b, mission, sim::Vec3{ 33.0f, 0.0f, 0.0f }, sim::Vec3{ 30.0f, 0.0f, 12.0f }, 7));
		CHECK(tb::may_help(b, follower, self, sim::Vec3{ -12.0f, 0.0f, 9.0f }, 5));
		CHECK(tb::may_help(b, follower, self, sim::Vec3{ 3.0f, 0.0f, 1.0f }, 63));
		CHECK_FALSE(tb::may_help(b, follower, self, sim::Vec3{ 3.0f, 0.0f, 1.0f }, 7));
		CHECK_FALSE(tb::may_help(b, follower, self, sim::Vec3{ 3.0f, 0.0f, 1.0f }, 64));
		b.order_detour_m = 0.0f;
		CHECK_FALSE(tb::may_help(b, mission, self, sim::Vec3{ 20.0f, 0.0f, 4.0f }, 7));
		CHECK(tb::may_help(b, mission, self, sim::Vec3{ 20.0f, 9.0f, 0.0f }, 7));
	}
	TEST_CASE("brain on a fake ServerView: the pre-round idle, sight through the open only, turning onto the target") {
		const std::unique_ptr<sim::CollisionWorld> world = wall_world();
		m2b_fake::FakeView view;
		view.world_ = world.get();
		view.slots.resize(4);
		view.teams = { 1, 2, 2, 1 };
		view.kits = { 0, 1, 2, 3 };
		view.slots[0] = soldier_at({ 0, 0, 0 }, 0.0f);
		view.slots[1] = soldier_at({ 0, 0, 25 });
		view.slots[2] = soldier_at({ 30, 0, 30 });
		view.slots[3] = soldier_at({ -3, 0, -3 });
		auto rec = std::make_shared<m2b_fake::Recorder>();
		auto cfg = std::make_shared<host::TdmBotConfig>();
		bf3::test::use_shipped_bot_ai(*cfg);
		cfg->observer = rec;
		cfg->stats = std::make_shared<host::TdmBotStats>();
		host::TdmBrainHost h;
		h.view = &view;
		h.match_seed = 99;
		h.rules = true;
		core::Result<std::shared_ptr<host::TdmShared>> shared = host::make_tdm_shared(h, cfg);
		REQUIRE(shared.ok());
		CHECK(cfg->stats->walk_unavailable.load() == 1u);
		host::AiBotSource brain(*shared, 0);
		brain.admitted(0);

		view.restricted = true;
		view.phase_ = net::MatchPhase::PreRound;
		for (sim::Tick t = 1; t <= 30; ++t) {
			view.now = t - 1;
			view.slots[0].tick = t - 1;
			const sim::Command c = brain.command(t, view.slots[0]);
			CHECK(c.buttons == 0u);
			CHECK(c.move_forward == 0);
			CHECK(c.move_right == 0);
		}
		CHECK(rec->activities.back() == host::TdmBotActivity::Restricted);
		CHECK(rec->detected_pairs.empty());

		view.restricted = false;
		view.phase_ = net::MatchPhase::InRound;
		float yaw = 0.0f;
		for (sim::Tick t = 31; t <= 150; ++t) {
			view.now = t - 1;
			const sim::Command c = brain.command(t, view.slots[0]);
			yaw = sim::yaw_radians(c.yaw);
			view.slots[0].yaw = c.yaw;
			view.slots[0].pitch = c.pitch;
		}
		REQUIRE(rec->detected_pairs.size() == 1u);
		CHECK(rec->detected_pairs[0].first == 0);
		CHECK(rec->detected_pairs[0].second == 2);
		CHECK(rec->activities.back() == host::TdmBotActivity::Fight);
		const float want = std::atan2(30.0f, 30.0f);
		float diff = std::fmod(std::fabs(yaw - want), sim::kTwoPi);
		diff = std::min(diff, sim::kTwoPi - diff);
		CHECK(diff < 6.0f * kDeg);
		CHECK(cfg->stats->perception_updates.load() >= 19u);
		CHECK(cfg->stats->detections.load() == 1u);
		CHECK(cfg->stats->last_brains_ns.load() > 0u);

		auto cfg2 = std::make_shared<host::TdmBotConfig>();
		bf3::test::use_shipped_bot_ai(*cfg2);
		core::Result<std::shared_ptr<host::TdmShared>> shared2 = host::make_tdm_shared(h, cfg2);
		REQUIRE(shared2.ok());
		host::AiBotSource a(*shared2, 0), b(*host::make_tdm_shared(h, cfg2), 0);
		a.admitted(0);
		b.admitted(0);
		view.slots[0] = soldier_at({ 0, 0, 0 }, 0.0f);
		uint64_t ha = 1469598103934665603ull, hb = ha;
		for (sim::Tick t = 200; t <= 320; ++t) {
			view.now = t - 1;
			const sim::Command ca = a.command(t, view.slots[0]);
			const sim::Command cb = b.command(t, view.slots[0]);
			ha = (ha ^ (uint64_t(ca.yaw) << 32 | uint64_t(uint16_t(ca.pitch)) << 16 | ca.buttons)) * 1099511628211ull;
			hb = (hb ^ (uint64_t(cb.yaw) << 32 | uint64_t(uint16_t(cb.pitch)) << 16 | cb.buttons)) * 1099511628211ull;
		}
		CHECK(ha == hb);

		sim::SoldierState dead = view.slots[0];
		dead.flags = 0;
		dead.mode = sim::MoveMode::Dead;
		const sim::Command cd = brain.command(400, dead);
		CHECK(cd.buttons == 0u);
		CHECK(rec->activities.back() == host::TdmBotActivity::Dead);
	}

	TEST_CASE("bots through AIMain: its BotManager holds the admitted bots, and a down, a revive, a death, a respawn "
			  "and a removal reach it as AIEventCourier events") {
		std::unique_ptr<sim::CollisionWorld> world = wall_world();
		m2b_fake::FakeView view;
		view.world_ = world.get();
		view.teams = { 1, 2 };
		view.kits = { 0, 0 };
		view.slots = { soldier_at({ 0, 0, 0 }), soldier_at({ 30, 0, 30 }) };
		auto cfg = std::make_shared<host::TdmBotConfig>();
		bf3::test::use_shipped_bot_ai(*cfg);
		host::TdmBrainHost h;
		h.view = &view;
		h.match_seed = 5;
		h.rules = true;
		core::Result<std::shared_ptr<host::TdmShared>> shared = host::make_tdm_shared(h, cfg);
		REQUIRE(shared.ok());
		host::AiBotSource a(*shared, 0);
		auto b = std::make_unique<host::AiBotSource>(*shared, 1);
		a.admitted(0);
		b->admitted(1);
		REQUIRE((*shared)->ai != nullptr);
		const ai::BotManager &bots = (*shared)->ai->main().bot_manager();
		CHECK(bots.bot_count() == 2);
		CHECK(bots.bot_from_player_id(0) == &a.bot());
		CHECK(bots.bot_from_player_id(1) == &b->bot());
		CHECK(a.bot().in_transition_phase());

		sim::Tick t = 1;
		const auto step = [&]() {
			view.now = t - 1;
			a.command(t, view.slots[0]);
			b->command(t, view.slots[1]);
			++t;
		};
		step();
		CHECK_FALSE(a.bot().is_dead());
		CHECK_FALSE(a.bot().in_transition_phase());
		CHECK(a.bot().current_equipment() != ai::kNoHandle);
		CHECK_FALSE(bots.info(0).dead);

		view.slots[0].flags = 0;
		view.slots[0].mode = sim::MoveMode::Dead;
		view.down = { host::DownedSoldier{ 0, 1, 1000, {}, 0 } };
		step();
		CHECK(a.bot().man_down());
		CHECK(a.bot().is_dead());
		CHECK_FALSE(bots.info(0).dead);

		view.slots[0] = soldier_at({ 0, 0, 0 });
		view.down.clear();
		step();
		CHECK_FALSE(a.bot().man_down());
		CHECK_FALSE(a.bot().is_dead());

		view.slots[0].flags = 0;
		view.slots[0].mode = sim::MoveMode::Dead;
		step();
		CHECK(bots.info(0).dead);
		CHECK(a.bot().in_transition_phase());
		CHECK(a.bot().current_equipment() == ai::kNoHandle);

		view.slots[0] = soldier_at({ 0, 0, 0 });
		view.slots[0].life = 2;
		step();
		CHECK_FALSE(bots.info(0).dead);
		CHECK_FALSE(a.bot().in_transition_phase());
		CHECK(a.bot().current_equipment() != ai::kNoHandle);

		b.reset();
		CHECK(bots.number_of_deactivated_bots() == 1);
		CHECK(bots.bot_from_player_id(1) == nullptr);
		CHECK(bots.number_of_active_bots() == 1);
		const uint32_t removed_plans = bots.info(1).plan_execution_updates;
		for (int i = 0; i < 4; ++i, ++t) {
			view.now = t - 1;
			a.command(t, view.slots[0]);
		}
		CHECK(bots.info(1).plan_execution_updates == removed_plans);
	}

	TEST_CASE("bots through AIMain: BotManager's schedule runs the plans of half the roster plus one a tick, senses "
			  "two bots a tick, decides from its queues, and a bot's input holds between its plans") {
		std::unique_ptr<sim::CollisionWorld> world = wall_world();
		m2b_fake::FakeView view;
		view.world_ = world.get();
		view.teams = { 1, 1, 2, 2 };
		view.kits = { 0, 0, 0, 0 };
		view.slots = { soldier_at({ -20, 0, -20 }), soldier_at({ -18, 0, -20 }), soldier_at({ 5, 0, 5 }),
			soldier_at({ 3, 0, 5 }) };
		auto cfg = std::make_shared<host::TdmBotConfig>();
		bf3::test::use_shipped_bot_ai(*cfg);
		cfg->stats = std::make_shared<host::TdmBotStats>();
		host::TdmBrainHost h;
		h.view = &view;
		h.match_seed = 9;
		h.rules = true;
		core::Result<std::shared_ptr<host::TdmShared>> shared = host::make_tdm_shared(h, cfg);
		REQUIRE(shared.ok());
		std::vector<std::unique_ptr<host::AiBotSource>> sources;
		for (uint32_t i = 0; i < 4; ++i) {
			sources.push_back(std::make_unique<host::AiBotSource>(*shared, i));
			sources.back()->admitted(uint8_t(i));
		}
		const ai::BotManager &bots = (*shared)->ai->main().bot_manager();
		constexpr sim::Tick kTicks = 360;
		std::vector<sim::Command> previous(4), current(4);
		uint32_t unplanned = 0, held = 0, dropped = 0;
		const auto acting = [](const sim::Command &p_c) {
			return (p_c.buttons & sim::buttons::kFire) != 0 || p_c.move_forward != 0 || p_c.move_right != 0;
		};
		for (sim::Tick t = 1; t <= kTicks; ++t) {
			view.now = t - 1;
			uint32_t before[4];
			for (uint8_t s = 0; s < 4; ++s) {
				before[s] = bots.info(s).plan_execution_updates;
			}
			for (uint8_t s = 0; s < 4; ++s) {
				current[s] = sources[s]->command(t, view.slots[s]);
				view.slots[s].yaw = current[s].yaw;
				view.slots[s].pitch = current[s].pitch;
			}
			for (uint8_t s = 0; s < 4; ++s) {
				if (bots.info(s).plan_execution_updates == before[s]) {
					++unplanned;
					if (t > 2 && acting(previous[s])) {
						++(acting(current[s]) ? held : dropped);
					}
				}
				previous[s] = current[s];
			}
		}
		uint32_t plans = 0, sensings = 0, decisions = 0;
		for (uint32_t i = 0; i < 4; ++i) {
			const ai::BotManager::BotInfo &info = bots.info(i);
			CHECK(info.plan_execution_updates > 0u);
			CHECK(info.sensing_updates > 0u);
			CHECK(info.decision_updates > 0u);
			plans += info.plan_execution_updates;
			sensings += info.sensing_updates;
			decisions += info.decision_updates;
		}
		CHECK(plans == kTicks * 3u);
		CHECK(sensings == kTicks * 2u);
		CHECK(cfg->stats->decisions.load() == uint64_t(decisions));
		CHECK(unplanned == kTicks * 4u - plans);
		CHECK(held >= kTicks / 3u);
		CHECK(dropped == 0u);
	}

	TEST_CASE(
			"bots through AIMain: one CommunicationHub for the roster, and a bot's call for a medic reaches the medic "
			"bot through AIEventCourier's radio event and the hub's receive filter") {
		std::unique_ptr<sim::CollisionWorld> world = wall_world();
		m2b_fake::FakeView view;
		view.world_ = world.get();
		view.teams = { 1, 1 };
		view.slots = { soldier_at({ 0, 0, 0 }), soldier_at({ 5, 0, 0 }) };
		std::vector<uint8_t> asked;
		host::HostAiBots bots(view, 100.0f, 4.0f, [&](uint8_t p_caller) {
			asked.push_back(p_caller);
			return std::optional<uint8_t>(uint8_t(1));
		});
		ai::test::FakeBody caller_body, medic_body;
		const ai::BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		ai::BotMain *const caller = bots.admit(0, caller_body, tuning);
		ai::BotMain *const medic = bots.admit(1, medic_body, tuning);
		REQUIRE(caller != nullptr);
		REQUIRE(medic != nullptr);
		bots.observe(0, view.slots[0], true, 600);
		bots.observe(1, view.slots[1], true, 600);
		caller->call_for_medic();
		for (sim::Tick t = 600; t < 720 && asked.empty(); ++t) {
			caller_body.now = t;
			caller->update_communication();
		}
		CHECK(asked == std::vector<uint8_t>{ 0 });
		REQUIRE(medic->communication() != nullptr);
		CHECK(medic->communication()->received_message_exists(ai::kRadioCallForMedic, 0));
		CHECK_FALSE(caller->communication()->received_message_exists(ai::kRadioCallForMedic, 0));
	}

	TEST_CASE("bots through AIMain: a bot's squad yes (radio 6, 15, 16, 17) and no (7) go out as the rose commands "
			  "RogerThat and Negative to every live teammate, one order each (notes R13-SO-b B1)") {
		std::unique_ptr<sim::CollisionWorld> world = wall_world();
		m2b_fake::FakeView view;
		view.world_ = world.get();
		view.teams = { 1, 1, 1, 2 };
		view.slots = { soldier_at({ 0, 0, 0 }), soldier_at({ 5, 0, 0 }), soldier_at({ 9, 0, 0 }),
			soldier_at({ 12, 0, 0 }) };
		view.slots[2].flags = 0;
		core::audio::VoGlobalConstants vo;
		CHECK(host::radio_reply_timing(vo).time_to_live == 0.0f);
		vo.floats.emplace_back("IntervalDefault", 4.0f);
		const ai::RadioReplyTiming reply = host::radio_reply_timing(vo);
		CHECK(reply.time_to_live == 10.0f);
		CHECK(reply.send_period == 4.0f);
		host::HostAiBots bots(view, 100.0f, 4.0f, [](uint8_t) { return std::optional<uint8_t>(); }, {}, reply);
		ai::test::FakeBody body;
		const ai::BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		ai::BotMain *const bot = bots.admit(0, body, tuning);
		REQUIRE(bot != nullptr);
		bots.observe(0, view.slots[0], true, 600);
		REQUIRE(bot->communication() != nullptr);
		const auto said = [&](int p_type, sim::Tick p_from) {
			view.posted.clear();
			bot->communication()->enqueue_radio_message(p_type, ai::kRadioChannelSquad, ai::kRadioSquadPriority, 0.0f,
					-1, double(p_from) * sim::kTickSeconds);
			for (sim::Tick t = p_from; t < p_from + 120 && view.posted.empty(); ++t) {
				body.now = t;
				bot->update_communication();
			}
			std::vector<std::tuple<uint8_t, sim::commo::OrderType, uint8_t>> out;
			for (const auto &[slot, order] : view.posted) {
				out.push_back({ slot, order.order, order.target });
			}
			return out;
		};
		using Posted = std::vector<std::tuple<uint8_t, sim::commo::OrderType, uint8_t>>;
		CHECK(said(ai::kRadioPositionAcknowledged, 600) == Posted{ { 0, sim::commo::OrderType::RogerThat, 1 } });
		CHECK(said(ai::kRadioAttackAccepted, 900) == Posted{ { 0, sim::commo::OrderType::RogerThat, 1 } });
		CHECK(said(ai::kRadioPositionUnreachable, 1200) == Posted{ { 0, sim::commo::OrderType::Negative, 1 } });
		CHECK(said(ai::kRadioNeedOrders, 1500).empty());
	}

	TEST_CASE("bots through AIMain: a bot's soldier camera sits at his eye every step, so BAPALookAtObject looks from "
			  "there as the pin's equipment camera does") {
		std::unique_ptr<sim::CollisionWorld> world = wall_world();
		m2b_fake::FakeView view;
		view.world_ = world.get();
		view.teams = { 1, 2 };
		view.slots = { soldier_at({ 3, 0, 4 }), soldier_at({ 13, 0, 4 }) };
		host::HostAiBots bots(view, 100.0f, 4.0f, [](uint8_t) { return std::optional<uint8_t>(); });
		const float eyes[3] = { 1.7f, 1.1f, 0.4f };
		bots.set_eye_heights(eyes);
		ai::test::FakeBody looker_body, target_body;
		const ai::BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		ai::BotMain *const looker = bots.admit(0, looker_body, tuning);
		ai::BotMain *const target = bots.admit(1, target_body, tuning);
		REQUIRE(looker != nullptr);
		REQUIRE(target != nullptr);
		bots.observe(0, view.slots[0], true, 600);
		bots.observe(1, view.slots[1], true, 600);
		const ai::AiObject *const soldier = bots.player_vehicle(0);
		REQUIRE(soldier != nullptr);
		REQUIRE(soldier->control_info() != nullptr);
		const core::Transform &camera = soldier->control_info()->camera_transformation();
		CHECK(camera.trans.x == doctest::Approx(3.0f));
		CHECK(camera.trans.y == doctest::Approx(1.7f));
		CHECK(camera.trans.z == doctest::Approx(4.0f));
		ai::PlanBot &plan = looker->sensing_plan_bot();
		ai::BAPALookAtObject look(plan, target->sensing_plan_bot().current_equipment(), 0.0f,
				std::make_unique<ai::BAPConFalse>(), 0, 0, nullptr, 0.0f);
		bool ok = false;
		const ai::Vec3 direction = look.look_direction(ok);
		REQUIRE(ok);
		const float length = std::sqrt(10.0f * 10.0f + 1.7f * 1.7f);
		CHECK(direction.x == doctest::Approx(10.0f / length));
		CHECK(direction.y == doctest::Approx(-1.7f / length));
		CHECK(direction.z == doctest::Approx(0.0f));
		view.slots[0].position = { 3, 0, 9 };
		view.slots[0].pose = sim::Pose::Crouch;
		bots.observe(0, view.slots[0], true, 601);
		CHECK(soldier->control_info()->camera_transformation().trans.y == doctest::Approx(1.1f));
		CHECK(soldier->control_info()->camera_transformation().trans.z == doctest::Approx(9.0f));
	}

	TEST_CASE("bots through AIMain: a human's rose FollowMe stored on a bot (notes R13-SO-b B2) reaches its "
			  "communication agent as the pin's radio 12, which SquadCoordinator's rejoin hears; a bot's FollowMe, "
			  "another command or an old order does not") {
		std::unique_ptr<sim::CollisionWorld> world = wall_world();
		m2b_fake::FakeView view;
		view.world_ = world.get();
		view.restricted = true;
		view.teams = { 1, 1, 1 };
		view.slots = { soldier_at({ 0, 0, 0 }), soldier_at({ 5, 0, 0 }), soldier_at({ 9, 0, 0 }) };
		view.bots = { 0, 1, 1 };
		view.orders.resize(3);
		core::audio::VoGlobalConstants vo;
		vo.floats.emplace_back("IntervalDefault", 4.0f);
		host::HostAiBots bots(
				view, 100.0f, 4.0f, [](uint8_t) { return std::optional<uint8_t>(); }, {}, host::radio_reply_timing(vo));
		ai::test::FakeBody body;
		const ai::BehaviourTuning tuning = bf3::test::shipped_behaviour_tuning();
		ai::BotMain *const bot = bots.admit(1, body, tuning);
		REQUIRE(bot != nullptr);
		bots.observe(1, view.slots[1], true, 600);
		REQUIRE(bot->communication() != nullptr);
		const auto heard = [&]() { return bot->communication()->received_messages(ai::kRadioRejoinLeader).size(); };
		view.orders[1] = { 1, sim::commo::OrderType::FollowMe, 2 };
		bots.step(600);
		CHECK(heard() == 0u);
		view.orders[1] = { 2, sim::commo::OrderType::GoGoGo, 0 };
		bots.step(601);
		CHECK(heard() == 0u);
		view.orders[1] = { 3, sim::commo::OrderType::FollowMe, 0 };
		bots.step(602);
		REQUIRE(heard() == 1u);
		CHECK(bot->communication()->received_message_exists(ai::kRadioRejoinLeader, 0));
		bots.step(603);
		CHECK(heard() == 1u);
	}

	TEST_CASE("bots through AIMain: the AI's enemySpottedByAI presses the spotting bot's spot key on the server") {
		m2b_fake::FakeView view;
		view.teams = { 1, 2 };
		view.slots = { soldier_at({ 0, 0, 0 }), soldier_at({ 5, 0, 0 }) };
		host::HostAiBots bots(view, 100.0f, 4.0f, [](uint8_t) { return std::optional<uint8_t>(); });
		bf3::ai::test::FakeObject enemy;
		bots.enemy_spotted_by_ai(1, enemy);
		bots.enemy_spotted_by_ai(-1, enemy);
		bots.enemy_spotted_by_ai(1000, enemy);
		CHECK(view.spot_presses == std::vector<uint8_t>{ 1 });
	}

	TEST_CASE("squad focus orders (notes R13-SO-a B): one order per team and squad across the markers, a new order "
			  "replaces the old one, no erase without a squad, any member may write it, and every order since the last "
			  "drained one reaches the AI") {
		host::SquadFocusOrders orders;
		orders.reset(3);
		CHECK_FALSE(orders.order(3, 1, 3, 4));
		REQUIRE(orders.order(1, 1, 3, 4));
		CHECK(orders.issuer(1, 1, 3) == std::optional<uint8_t>(4));
		CHECK(orders.marker_of(1, 3) == std::optional<uint32_t>(1));
		REQUIRE(orders.order(1, 1, 2, 9));
		CHECK(orders.count(1) == 2u);
		REQUIRE(orders.order(2, 1, 3, 5));
		CHECK_FALSE(orders.issuer(1, 1, 3).has_value());
		CHECK(orders.issuer(2, 1, 3) == std::optional<uint8_t>(5));
		CHECK(orders.count(1) == 1u);
		REQUIRE(orders.order(0, 2, 0, 7));
		REQUIRE(orders.order(1, 2, 0, 8));
		CHECK(orders.issuer(0, 2, 0) == std::optional<uint8_t>(7));
		CHECK(orders.issuer(1, 2, 0) == std::optional<uint8_t>(8));
		REQUIRE(orders.last().has_value());
		CHECK(orders.last()->serial == 5u);
		const std::vector<host::FocusOrder> drained = orders.since(3);
		REQUIRE(drained.size() == 2u);
		CHECK(drained[0].issuer == 7);
		CHECK(drained[1].issuer == 8);
		CHECK(orders.since(5).empty());
		std::array<sim::logic::ConquestPointView, 3> points{};
		points[0].team = 2;
		points[1].team = 1;
		const std::vector<host::FocusEvent> events = host::focus_events(orders.since(0), points);
		REQUIRE(events.size() == 5u);
		CHECK(events[0].issuer == 4);
		CHECK(events[0].defend);
		CHECK(events[2].issuer == 5);
		CHECK_FALSE(events[2].defend);
		CHECK(events[3].issuer == 7);
		CHECK(events[3].defend);
		CHECK(events[4].issuer == 8);
		CHECK_FALSE(events[4].defend);
		orders.reset(3);
		CHECK_FALSE(orders.marker_of(1, 2).has_value());
		CHECK(orders.since(0).empty());
	}

	TEST_CASE("bots through AIMain: a bot takes its side's standard personality from the AI scripts once its side is "
			  "known, and the new side's after a switch") {
		std::unique_ptr<sim::CollisionWorld> world = wall_world();
		m2b_fake::FakeView view;
		view.world_ = world.get();
		view.teams = { 0 };
		view.slots = { soldier_at({ 0, 0, 0 }) };
		ai::AiSettings settings;
		settings.standard_personality[0] = std::vector<float>(ai::kInfantryBehaviourCount, 3.0f);
		settings.standard_personality[1] = std::vector<float>(ai::kInfantryBehaviourCount, 0.5f);
		host::HostAiBots bots(view, 100.0f, 4.0f, [](uint8_t) { return std::optional<uint8_t>(); }, settings);
		ai::test::FakeBody body;
		ai::BehaviourTuning tuning;
		tuning.curves[size_t(ai::InfantryBehaviour::Revive)].weight = 2.0f;
		ai::BotMain *const bot = bots.admit(0, body, tuning);
		REQUIRE(bot != nullptr);
		const auto revive = [&] { return bot->behaviour_urgency(ai::InfantryBehaviour::Revive); };
		const float unsided = revive();
		view.teams = { 1 };
		bots.observe(0, view.slots[0], true, 600);
		const float us = revive();
		view.teams = { 2 };
		bots.observe(0, view.slots[0], true, 601);
		const float ru = revive();
		CHECK(unsided == 2.0f);
		CHECK(us == 6.0f);
		CHECK(ru == 1.0f);
	}

	TEST_CASE("add_tdm_bots on the synthetic floor without rules: M2a teams, every bot alive, no rays through walls") {
		const std::shared_ptr<const host::SharedLevel> level = tg::synthetic_floor();
		REQUIRE(level != nullptr);
		host::GameServer server;
		host::GameServerConfig cfg;
		cfg.level = level;
		cfg.max_slots = 16;
		auto bots = std::make_shared<host::TdmBotConfig>();
		bf3::test::use_shipped_bot_ai(*bots);
		bots->count = 8;
		bots->stats = std::make_shared<host::TdmBotStats>();
		cfg.tdm_bots = bots;
		REQUIRE(server.init(cfg).ok());
		CHECK(bots->stats->bots.load() == 8u);
		CHECK(bots->stats->walk_unavailable.load() == 1u);
		const host::ServerView &view = server.view();
		uint32_t team1 = 0, team2 = 0;
		for (uint8_t s = 0; s < 8; ++s) {
			team1 += view.team(s) == 1 ? 1u : 0u;
			team2 += view.team(s) == 2 ? 1u : 0u;
		}
		CHECK(team1 == 4u);
		CHECK(team2 == 4u);
		std::vector<host::OutDatagram> out;
		for (int i = 0; i < 240; ++i) {
			out.clear();
			server.tick(out);
		}
		for (uint8_t s = 0; s < 8; ++s) {
			CHECK(view.alive(s));
		}
		CHECK(bots->stats->perception_updates.load() >= 8u * 39u);
		CHECK(bots->stats->detections.load() > 0u);

		host::GameServer full;
		host::GameServerConfig fc = cfg;
		auto many = std::make_shared<host::TdmBotConfig>();
		bf3::test::use_shipped_bot_ai(*many);
		many->count = 40;
		many->stats = std::make_shared<host::TdmBotStats>();
		fc.tdm_bots = many;
		fc.max_slots = 20;
		REQUIRE(full.init(fc).ok());
		CHECK(many->stats->bots.load() == 20u);

		host::GameServer bad;
		host::GameServerConfig bc = cfg;
		auto tuned = std::make_shared<host::TdmBotConfig>();
		tuned->count = 2;
		tuned->tuning_cfg = "no/such/bot_tuning.cfg";
		bc.tdm_bots = tuned;
		CHECK_FALSE(bad.init(bc).ok());
	}

	TEST_CASE("bots refuse to start without the .ai config, whose basic bot weights are their only behaviour "
			  "weights; the shipped config starts them") {
		const std::shared_ptr<const host::SharedLevel> level = tg::synthetic_floor();
		REQUIRE(level != nullptr);
		host::GameServerConfig cfg;
		cfg.level = level;
		cfg.max_slots = 8;
		auto bare = std::make_shared<host::TdmBotConfig>();
		bare->count = 2;
		cfg.tdm_bots = bare;
		host::GameServer refused;
		const core::Status st = refused.init(cfg);
		REQUIRE_FALSE(st.ok());
		CHECK(st.error().message.find("aiSettings.setBasicBotWeights") != std::string::npos);
		m2b_fake::FakeView view;
		host::TdmBrainHost h;
		h.view = &view;
		const core::Result<std::shared_ptr<host::TdmShared>> unloaded = host::make_tdm_shared(h, bare);
		REQUIRE_FALSE(unloaded.ok());
		CHECK(unloaded.error().message.find("aiSettings.setBasicBotWeights") != std::string::npos);
		CHECK_FALSE(host::make_tdm_shared(h, nullptr).ok());

		auto shipped = std::make_shared<host::TdmBotConfig>(*bare);
		bf3::test::use_shipped_bot_ai(*shipped);
		CHECK(shipped->behaviours == bf3::test::shipped_behaviour_tuning());
		CHECK(host::make_tdm_shared(h, shipped).ok());
		cfg.tdm_bots = shipped;
		host::GameServer started;
		REQUIRE(started.init(cfg).ok());
	}
}

namespace {

struct [[maybe_unused]] GadgetUse {
	std::set<uint16_t> seen;
	uint64_t medkits = 0, ammo_bags = 0;
	host::GadgetStats stats;
};

[[maybe_unused]] std::shared_ptr<GadgetUse> watch_gadgets(tt::TdmRunConfig &r_config) {
	auto use = std::make_shared<GadgetUse>();
	r_config.on_tick = [use](sim::Tick, host::GameServer &r_server, tt::ScriptedPeer *) {
		const host::Gunplay *g = r_server.gunplay();
		if (g == nullptr) {
			return;
		}
		const std::span<const sim::weapons::GadgetDef> defs = g->level().gadgets;
		for (const sim::weapons::Deployable &d : g->deployables()) {
			if (d.gadget < defs.size() && use->seen.insert(d.id).second) {
				use->medkits += defs[d.gadget].healing.active() ? 1u : 0u;
				use->ammo_bags += defs[d.gadget].ammo.active() ? 1u : 0u;
			}
		}
		use->stats = g->gadget_stats();
	};
	return use;
}

[[maybe_unused]] tt::TdmRunConfig base_config(uint64_t p_seed, uint32_t p_bots, bool p_peer, int p_kill_limit) {
	tt::TdmRunConfig c;
	c.seed = p_seed;
	c.bots = p_bots;
	c.peer = p_peer;
	c.rules.mode = host::MatchRulesConfig::Mode::Tdm;
	c.rules.deploy_screen = false;
	c.rules.revive = true;
	c.rules.kill_limit_override = p_kill_limit;
	c.rules.preround_override_s = 0.0f;
	c.rules.max_players = 32;
	c.configure_bots = [](host::TdmBotConfig &r_bots) { r_bots.tuning_cfg = OPENBF3_BOT_TUNING_CFG; };
	return c;
}

[[maybe_unused]] void print_result(const char *p_row, const tt::TdmRunResult &p_r) {
	std::printf("%s: ticks %u, round over %d at %u, winner %u, kills %d / %d, deaths %u / %u, K/D %.3f, revives %u, stuck %u, sight %u, "
				"stale aim %u, blind %u, spawns scored %u / fallback %u / enemy within 10 m %u, init %.2f s, run %.2f s\n",
			p_row, p_r.ticks, int(p_r.round_over), p_r.round_over_tick, unsigned(p_r.winner), p_r.kills[1], p_r.kills[2], p_r.deaths[1], p_r.deaths[2],
			p_r.team_kd, p_r.revives, p_r.stuck_bots, p_r.sight_violations, p_r.stale_aim_shots, p_r.blind_fire, p_r.spawns_scored, p_r.spawns_fallback,
			p_r.spawns_enemy_within_10m, p_r.seconds_init, p_r.seconds_run);
}

[[maybe_unused]] void print_checks(const char *p_row, const tt::BotChecks &p_checks, bool p_slots = true) {
	uint64_t total = 0;
	for (const uint64_t n : p_checks.activity_ticks) {
		total += n;
	}
	std::printf(
			"%s: detections %llu, aimed fire ticks %llu, blind fire ticks %llu, stuck windows %llu / %llu, %llu idle "
			"ticks without a squad mission by %zu bots, %llu hunts without one by %zu bots; bot-ticks:",
			p_row, (unsigned long long)p_checks.detections, (unsigned long long)p_checks.aimed_fire_ticks,
			(unsigned long long)p_checks.blind_fire_ticks, (unsigned long long)p_checks.stuck_windows,
			(unsigned long long)p_checks.windows, (unsigned long long)p_checks.mission_idle_ticks,
			p_checks.mission_idle_slots.size(), (unsigned long long)p_checks.missionless_hunts,
			p_checks.missionless_hunters.size());
	for (size_t i = 0; i < p_checks.activity_ticks.size(); ++i) {
		std::printf(" %s %.1f%%", host::tdm_bot_activity_name(host::TdmBotActivity(i)), total > 0 ? 100.0 * double(p_checks.activity_ticks[i]) / double(total) : 0.0);
	}
	std::printf("\n");
	std::printf("%s: bots per team at the end: %u / %u (no team %u); gunplay: shots %llu, hits %llu, deaths %llu, protected refused %llu, team damage "
				"dropped %llu\n",
			p_row, p_checks.team_slots[1], p_checks.team_slots[2], p_checks.team_slots[0], (unsigned long long)p_checks.gunplay.shots,
			(unsigned long long)p_checks.gunplay.hits, (unsigned long long)p_checks.gunplay.deaths, (unsigned long long)p_checks.gunplay.protected_refused,
			(unsigned long long)p_checks.gunplay.team_damage_dropped);
	for (uint8_t team = 1; team <= 2 && p_slots; ++team) {
		const double sn = std::max<double>(p_checks.spawn_n[team], 1.0), dn = std::max<double>(p_checks.death_n[team], 1.0);
		std::printf("%s: team %u: %u spawns around (%.1f, %.1f), %u deaths around (%.1f, %.1f)\n", p_row, unsigned(team), p_checks.spawn_n[team],
				p_checks.spawn_x[team] / sn, p_checks.spawn_z[team] / sn, p_checks.death_n[team], p_checks.death_x[team] / dn, p_checks.death_z[team] / dn);
		std::printf("%s: team %u slot:kit:kills/deaths:", p_row, unsigned(team));
		for (const net::PlayerRow &row : p_checks.players) {
			if (row.team == team) {
				std::printf(" %u:%u:%u/%u", unsigned(row.slot), unsigned(row.kit), unsigned(row.kills), unsigned(row.deaths));
			}
		}
		std::printf("\n");
		for (const net::PlayerRow &row : p_checks.players) {
			if (row.team == team && row.kills == 0 && row.deaths == 0 && row.slot < p_checks.last_position.size()) {
				const sim::Vec3 &at = p_checks.last_position[row.slot];
				std::printf("%s:   slot %u never killed nor died: at (%.1f, %.1f, %.1f), %s\n", p_row, unsigned(row.slot), at[0], at[1], at[2],
						host::tdm_bot_activity_name(p_checks.last[row.slot]));
			}
		}
	}
	for (const tt::BotChecks::StuckReport &st : p_checks.stuck_reports) {
		std::printf("%s: stuck slot %u at tick %u, (%.1f, %.1f, %.1f), farthest %.2f m; window ticks:", p_row, unsigned(st.slot), st.tick, st.position[0],
				st.position[1], st.position[2], st.farthest);
		for (size_t i = 0; i < st.acts.size(); ++i) {
			if (st.acts[i] != 0) {
				std::printf(" %s %u", host::tdm_bot_activity_name(host::TdmBotActivity(i)), st.acts[i]);
			}
		}
		std::printf("\n");
	}
	if (p_checks.stats != nullptr) {
		const host::TdmBotStats &s = *p_checks.stats;
		const auto v = [](const auto &p_a) { return (unsigned long long)p_a.load(std::memory_order_relaxed); };
		std::printf("%s: stats: walk unavailable %llu, retargets %llu, bursts %llu, blind %llu, grenades %llu, revive attempts %llu / shots %llu / "
					"aborts %llu, retreats %llu, reloads %llu, sidearm %llu, knife %llu, walker resets %llu, heat goals %llu, heard %llu, hunts given up %llu, off-main bot-ticks %llu\n",
				p_row, v(s.walk_unavailable), v(s.retargets), v(s.bursts), v(s.blind_fire), v(s.grenades), v(s.revive_attempts), v(s.revive_shots),
				v(s.revive_aborts), v(s.retreats), v(s.reloads), v(s.sidearm_switches), v(s.knife_attacks), v(s.walker_resets), v(s.heat_goals), v(s.heard), v(s.hunts_given_up), v(s.off_main_ticks));
		std::printf("%s: brain: %llu of %llu bots on AiBotSource, %llu decisions, %llu of them on a sense change\n",
				p_row, v(s.bf2_bots), v(s.bots), v(s.decisions), v(s.unplanned_decisions));
	}
}

using bf3::core::nearest_rank;
}

TEST_SUITE("host-tdm-round") {
	TEST_CASE("E1: a TDM round to 100 kills through the interpreter, 1 peer + 31 bots, then the restart in place, "
			  "which resets the squads' AI once") {
		if constexpr (!kRuNtLanded) {
			pending_skip("host.tdm.round");
		} else {
			tt::TdmLevel *level = tt::load_tdm_level_once();
			if (level == nullptr) {
				return;
			}
			tt::TdmRunConfig c = base_config(1, 31, true, 0);
			c.max_ticks = 21600 + 3600 + 900;
			c.after_round_ticks = 3600 + 840;

			std::vector<sim::logic::RoundNatives::NativeCoverage> coverage;
			std::vector<net::MatchState> peer_states;
			std::optional<net::MatchState> server_over;
			uint64_t peer_decode_errors = 0;
			const core::gameplay::LogicGraph *graph = level->shared->logic.get();
			size_t timeline_seen = 0;
			std::vector<sim::logic::NativeTimelineEntry> spawn_inputs;
			sim::Tick unspawn_seen = 0;
			sim::Tick restart_seen = 0;
			sim::Tick restart_announced = 0;
			sim::Tick first_tick = 0;
			std::optional<int32_t> score_at_start, score_after_restart;
			c.on_tick = [&](sim::Tick p_tick, host::GameServer &r_server, tt::ScriptedPeer *p_peer) {
				if (const host::TdmRules *rules = r_server.rules(); rules != nullptr) {
					const auto all_scores = [&] {
						int32_t sum = 0;
						for (const net::PlayerRow &row : rules->players()) {
							sum += row.score;
						}
						return sum;
					};
					first_tick = first_tick == 0 ? p_tick : first_tick;
					if (!score_at_start && p_tick >= first_tick + 2u) {
						score_at_start = all_scores();
					}
					if (!score_after_restart && restart_seen != 0 && p_tick >= restart_seen + 2u) {
						score_after_restart = all_scores();
					}
					if (unspawn_seen == 0 && rules->match_state().unspawn_tick != 0) {
						unspawn_seen = rules->match_state().unspawn_tick;
						restart_announced = rules->match_state().restart_tick;
					}
					if (unspawn_seen != 0 && restart_seen == 0 && rules->phase() != net::MatchPhase::RoundOver) {
						restart_seen = p_tick;
					}
					const std::span<const sim::logic::RoundNatives::NativeCoverage> cov = rules->natives().coverage();
					coverage.assign(cov.begin(), cov.end());
					if (!server_over && rules->phase() == net::MatchPhase::RoundOver) {
						server_over = rules->match_state();
					}

					const std::span<const sim::logic::NativeTimelineEntry> tl = rules->natives().timeline();
					for (; timeline_seen < tl.size(); ++timeline_seen) {
						const sim::logic::NativeTimelineEntry &e = tl[timeline_seen];
						if (e.what == sim::logic::NativeTimelineEntry::What::Input && graph != nullptr && e.node < graph->nodes().size() &&
								graph->nodes()[e.node].type == core::gameplay::LogicTypeId::CharacterSpawn && spawn_inputs.size() < 16) {
							spawn_inputs.push_back(e);
						}
					}
				}
				if (p_peer != nullptr) {
					for (size_t i = peer_states.size(); i < p_peer->match_states.size(); ++i) {
						peer_states.push_back(p_peer->match_states[i]);
					}
					peer_decode_errors = p_peer->decode_errors;
				}
			};
			const std::shared_ptr<tt::BotChecks> checks = tt::attach_bot_checks(c, level);
			core::Result<tt::TdmRunResult> r = tt::run_tdm(*level, c);
			REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
			if (!r.ok()) {
				return;
			}
			tt::apply_bot_checks(*checks, *r);
			REQUIRE(score_at_start.has_value());
			REQUIRE(score_after_restart.has_value());
			std::printf("host.tdm.round: scores %d two ticks into the round, %d two ticks after the restart\n",
					*score_at_start, *score_after_restart);
			CHECK(*score_at_start == 0);
			CHECK(*score_after_restart == 0);
			REQUIRE(checks->stats != nullptr);
			CHECK(checks->stats->squad_resets.load() == 1u);
			print_result("host.tdm.round", *r);
			print_checks("host.tdm.round", *checks, false);
			CHECK(checks->missionless_hunts == 0u);
			CHECK(r->failure.empty());
			CHECK_FALSE(r->runtime_faulted);
			CHECK(r->rules.runtime_faults == 0u);

			using LT = core::gameplay::LogicTypeId;
			const LT tdm_types[] = { LT::KillCounter, LT::PreRound, LT::RoundOver, LT::HumanPlayer, LT::AutoTeam, LT::InputRestriction, LT::LevelControl,
				LT::CharacterSpawn, LT::AlternateSpawn };
			CHECK_FALSE(coverage.empty());
			uint32_t tdm_handled = 0, tdm_recorded = 0, other_recorded = 0;
			for (const sim::logic::RoundNatives::NativeCoverage &row : coverage) {
				const bool tdm = std::find(std::begin(tdm_types), std::end(tdm_types), row.type) != std::end(tdm_types);
				if (!tdm) {
					other_recorded += row.recorded;
					continue;
				}
				tdm_handled += row.handled;
				tdm_recorded += row.recorded;
				CHECK_MESSAGE(row.recorded == 0u, "LogicTypeId " << int(row.type) << " recorded " << row.recorded);
			}
			std::printf("host.tdm.round: natives coverage: %zu types, TDM deliveries handled %u, recorded %u; other types recorded %u\n", coverage.size(),
					tdm_handled, tdm_recorded, other_recorded);
			for (const sim::logic::NativeTimelineEntry &e : spawn_inputs) {
				std::printf("host.tdm.round: CharacterSpawn node %u input port %lld at tick %u went to the stubs\n", e.node, (long long)e.value, e.tick);
			}
			CHECK(tdm_handled > 0u);
			CHECK(peer_decode_errors == 0u);
			REQUIRE(r->round_over);
			REQUIRE((r->winner == 1 || r->winner == 2));
			if (!r->round_over || (r->winner != 1 && r->winner != 2)) {
				return;
			}
			CHECK(r->round_over_tick <= 21600u);
			CHECK(r->rules.rounds == 1u);
			CHECK(r->rules.restarts >= 1u);

			REQUIRE(server_over.has_value());
			if (!server_over) {
				return;
			}
			const int w = int(r->winner) - 1;
			CHECK(server_over->winner == r->winner);
			CHECK(server_over->kills[size_t(w)] >= 100);
			CHECK(server_over->kills[size_t(1 - w)] < 100);

			const auto over = std::find_if(peer_states.begin(), peer_states.end(), [](const net::MatchState &p_s) { return p_s.phase == net::MatchPhase::RoundOver; });
			REQUIRE(over != peer_states.end());
			if (over == peer_states.end()) {
				return;
			}
			CHECK(over->winner == server_over->winner);
			CHECK(over->kills == server_over->kills);
			const auto restarted = std::find_if(over, peer_states.end(), [](const net::MatchState &p_s) { return p_s.phase != net::MatchPhase::RoundOver; });
			REQUIRE(restarted != peer_states.end());
			if (restarted == peer_states.end()) {
				return;
			}
			std::printf("host.tdm.round: rules at RoundOver: winner %u, %d / %d; peer MatchStates %zu: RoundOver winner %u, %d / %d; first after the "
						"restart: phase %d, %d / %d (run end %d / %d)\n",
					unsigned(server_over->winner), server_over->kills[0], server_over->kills[1], peer_states.size(), unsigned(over->winner), over->kills[0],
					over->kills[1], int(restarted->phase), restarted->kills[0], restarted->kills[1], peer_states.back().kills[0], peer_states.back().kills[1]);
			CHECK(restarted->kills[0] == 0);
			CHECK(restarted->kills[1] == 0);

			REQUIRE(level->shared->eor != nullptr);
			const sim::Tick eor_ticks =
					sim::Tick(std::lround(double(level->shared->eor->restart_delay_s) * double(sim::kSimHz)));
			std::printf("host.tdm.round: unspawn at %u, restart announced for %u, the restart in place at %u "
						"(end-of-round delay %.1f s from "
						"uiendofroundlogic)\n",
					unspawn_seen, restart_announced, restart_seen, double(level->shared->eor->restart_delay_s));
			CHECK(unspawn_seen != 0u);
			CHECK(restart_announced == unspawn_seen + eor_ticks);
			CHECK(restart_seen == restart_announced);
		}
	}
	TEST_CASE("host-tdm-round: install unchanged") {
		if constexpr (kRuNtLanded) {
			tt::TdmLevel *level = tt::load_tdm_level_once();
			if (level != nullptr) {
				tt::check_install_unchanged(*level);
			}
		} else {
			pending_skip("host.tdm.round");
		}
	}
}

TEST_SUITE("host-tdm-bots") {
	TEST_CASE("E2: bots-only TDM, seeds 1-3 to 50 kills: kills, team K/D reported, no sight through walls, no stuck "
			  "bot, no hunt by a bot whose squad holds no accepted mission, revives") {
		if constexpr (!kRuNtLanded) {
			pending_skip("host.tdm.bots");
		} else {
			tt::TdmLevel *level = tt::load_tdm_level_once();
			if (level == nullptr) {
				return;
			}
			struct Run {
				std::string error;
				tt::TdmRunResult result;
				uint32_t stuck_m2a = 0;
				std::shared_ptr<tt::BotChecks> checks;
				std::shared_ptr<GadgetUse> gadgets;
			};
			const std::vector<Run> runs = core::parallel_map<Run>(3, [&](size_t i) {
				Run run;
				tt::TdmRunConfig c = base_config(uint64_t(i + 1), 32, false, 50);
				c.after_round_ticks = 0;
				run.gadgets = watch_gadgets(c);
				const std::shared_ptr<tt::BotChecks> checks = tt::attach_bot_checks(c, level);
				core::Result<tt::TdmRunResult> r = tt::run_tdm(*level, c);
				if (!r) {
					run.error = r.error().message;
					return run;
				}
				run.result = std::move(*r);
				tt::apply_bot_checks(*checks, run.result, &run.stuck_m2a);
				run.checks = checks;
				return run;
			}, 3);
			int32_t k1 = 0, k2 = 0;
			uint32_t revives = 0;
			uint64_t medkits = 0, ammo_bags = 0, heal_ticks = 0, rounds_refilled = 0, calls = 0;
			for (size_t i = 0; i < runs.size(); ++i) {
				REQUIRE_MESSAGE(runs[i].error.empty(), runs[i].error);
				const tt::TdmRunResult &r = runs[i].result;
				std::printf("host.tdm.bots seed %zu: ", i + 1);
				print_result("", r);
				const GadgetUse &g = *runs[i].gadgets;
				std::printf("  gadgets: %llu medkits and %llu ammo bags thrown, %llu heal ticks (%.0f HP), %llu ammo "
							"ticks (%llu rounds)\n",
						(unsigned long long)g.medkits, (unsigned long long)g.ammo_bags,
						(unsigned long long)g.stats.heal_ticks, g.stats.healed, (unsigned long long)g.stats.ammo_ticks,
						(unsigned long long)g.stats.rounds_refilled);
				medkits += g.medkits;
				ammo_bags += g.ammo_bags;
				heal_ticks += g.stats.heal_ticks;
				rounds_refilled += g.stats.rounds_refilled;
				std::printf("  (run_tdm's own stuck count, without the exemptions: %u)\n", runs[i].stuck_m2a);
				if (runs[i].checks != nullptr) {
					print_checks("  checks", *runs[i].checks);
					const host::TdmBotStats &st = *runs[i].checks->stats;
					std::printf(
							"  support: %llu medkit and %llu ammo bag throws, %llu calls for a medic, %llu answered, "
							"%llu mates given up\n",
							(unsigned long long)st.medkit_throws.load(), (unsigned long long)st.ammo_throws.load(),
							(unsigned long long)st.medic_calls.load(), (unsigned long long)st.calls_answered.load(),
							(unsigned long long)st.assists_given_up.load());
					calls += st.medic_calls.load();
					const uint64_t entries[] = { st.infantry_move_entries.load(),
						st.infantry_move_object_entries.load(), st.infantry_pose_entries.load(),
						st.infantry_trigger_entries.load(), st.infantry_sense_entries.load() };
					std::printf("  infantry plan entries: EntryInfanteryMoveTo %llu, EntryInfanteryMoveToObject %llu, "
								"EntrySoldierPose %llu, EntryTrigger %llu, EntrySense %llu\n",
							(unsigned long long)entries[0], (unsigned long long)entries[1],
							(unsigned long long)entries[2], (unsigned long long)entries[3],
							(unsigned long long)entries[4]);
					for (const uint64_t dispatched : entries) {
						CHECK(dispatched > 0u);
					}
					CHECK(runs[i].checks->missionless_hunts == 0u);
				}
				CHECK(runs[i].checks != nullptr);
				CHECK(r.failure.empty());
				CHECK(r.round_over);
				CHECK(r.sight_violations == 0u);
				CHECK(r.stale_aim_shots == 0u);
				CHECK(r.stuck_bots == 0u);
				CHECK(r.spawns_enemy_within_10m == 0u);
				k1 += r.kills[1];
				k2 += r.kills[2];
				revives += std::max<uint32_t>(r.revives, uint32_t(r.rules.revives));
			}
			const double kd = k2 > 0 ? double(k1) / double(k2) : 0.0;
			std::printf("host.tdm.bots pooled: kills %d / %d, team K/D %.3f, revives %u\n", k1, k2, kd, revives);
			CHECK(revives >= 1u);
			std::printf("host.tdm.bots pooled gadgets: %llu medkits, %llu ammo bags, %llu heal ticks, %llu rounds "
						"refilled\n",
					(unsigned long long)medkits, (unsigned long long)ammo_bags, (unsigned long long)heal_ticks,
					(unsigned long long)rounds_refilled);
			CHECK(medkits >= 1u);
			CHECK(ammo_bags >= 1u);
			CHECK(heal_ticks > 0u);
			CHECK(rounds_refilled > 0u);
			CHECK(calls >= 1u);
		}
	}
	TEST_CASE("the bots' AI scripts: a level's own StrategicAreas.ai reaches the bots' strategic world, which refuses "
			  "an area the level does not have") {
		tt::TdmLevel *level = tt::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		REQUIRE(level->bots != nullptr);
		ai::AiConfig derived;
		REQUIRE(ai::run_ai_script(level->bots->ai_areas, "derived", derived).ok());
		REQUIRE_FALSE(derived.strategic_areas.empty());
		const std::filesystem::path shipped = host::bot_ai_root(OPENBF3_BOT_TUNING_CFG);
		const bf3::test::ScratchDir scratch("bot-areas");
		const std::filesystem::path root = scratch.path();
		const std::filesystem::path ai_root = root / "ai";
		const std::filesystem::path areas_file = ai::level_strategic_areas_script(ai_root, level->shared->level);
		std::filesystem::create_directories(root / "config");
		std::filesystem::create_directories(areas_file.parent_path());
		std::filesystem::copy_file(OPENBF3_BOT_TUNING_CFG, root / "config" / "bot_tuning.cfg");
		std::filesystem::copy_file(shipped / ai::kAiDefaultScript, ai_root / ai::kAiDefaultScript);
		std::filesystem::copy_file(shipped / ai::kAiBehavioursScript, ai_root / ai::kAiBehavioursScript);
		const std::string tuning = (root / "config" / "bot_tuning.cfg").string();
		const auto init = [&](std::span<const ai::StrategicAreaDef> p_areas) {
			std::ofstream(areas_file, std::ios::binary) << ai::format_strategic_areas(p_areas);
			tt::TdmRunConfig c = base_config(1, 4, false, 50);
			c.max_ticks = 1;
			c.after_round_ticks = 0;
			c.hashes = false;
			c.configure_bots = [&](host::TdmBotConfig &r_bots) { r_bots.tuning_cfg = tuning; };
			core::Result<tt::TdmRunResult> r = tt::run_tdm(*level, c);
			return r ? r->failure : r.error().message;
		};
		const std::string own = init(derived.strategic_areas);
		std::vector<ai::StrategicAreaDef> renamed = derived.strategic_areas;
		const std::string old_name = renamed[0].name;
		for (ai::StrategicAreaDef &d : renamed) {
			std::replace(d.neighbours.begin(), d.neighbours.end(), old_name, std::string("XP9_Nowhere"));
		}
		renamed[0].name = "XP9_Nowhere";
		const std::string refused = init(renamed);
		std::error_code ec;
		std::filesystem::remove_all(root, ec);
		CHECK_MESSAGE(own.empty(), own);
		CHECK_MESSAGE(refused.find("'" + old_name + "' has no area of its name") != std::string::npos, refused);
	}
	TEST_CASE("host-tdm-bots: install unchanged") {
		if constexpr (kRuNtLanded) {
			tt::TdmLevel *level = tt::load_tdm_level_once();
			if (level != nullptr) {
				tt::check_install_unchanged(*level);
			}
		} else {
			pending_skip("host.tdm.bots");
		}
	}
}

TEST_SUITE("host-tdm-replay") {
	TEST_CASE("E6: two runs of one seed replay tick for tick, bot commands included, and match the recorded hashes; another seed differs") {
		if constexpr (!kRuNtLanded) {
			pending_skip("host.tdm.replay");
		} else {
			tt::TdmLevel *level = tt::load_tdm_level_once();
			if (level == nullptr) {
				return;
			}
			const uint64_t seeds[3] = { 11, 11, 12 };
			constexpr int kReplayKillLimit = 20;
			struct Run {
				std::string error;
				tt::TdmRunResult result;
			};
			const std::vector<Run> runs = core::parallel_map<Run>(3, [&](size_t i) {
				Run run;
				tt::TdmRunConfig c = base_config(seeds[i], 32, true, kReplayKillLimit);
				c.after_round_ticks = 600;
				c.hashes = true;
				c.record_decisions = true;
				core::Result<tt::TdmRunResult> r = tt::run_tdm(*level, c);
				if (!r) {
					run.error = r.error().message;
				} else {
					run.result = std::move(*r);
				}
				return run;
			}, 3);
			for (const Run &run : runs) {
				REQUIRE_MESSAGE(run.error.empty(), run.error);
				CHECK(run.result.round_over);
			}
			const tt::TdmRunResult &a = runs[0].result, &b = runs[1].result, &c = runs[2].result;
			size_t differ = 0;
			const size_t n = std::min(a.world_hashes.size(), b.world_hashes.size());
			for (size_t t = 0; t < n; ++t) {
				differ += a.world_hashes[t] != b.world_hashes[t] ? 1u : 0u;
			}
			size_t differ_other = 0;
			for (size_t t = 0; t < std::min(a.world_hashes.size(), c.world_hashes.size()); ++t) {
				differ_other += a.world_hashes[t] != c.world_hashes[t] ? 1u : 0u;
			}
			std::printf("host.tdm.replay: %zu / %zu ticks differ (same seed), %zu differ (other seed); trace %016llx / %016llx / %016llx; match bytes "
						"%016llx / %016llx\n",
					differ, n, differ_other, (unsigned long long)a.trace_hash, (unsigned long long)b.trace_hash, (unsigned long long)c.trace_hash,
					(unsigned long long)a.match_bytes_hash, (unsigned long long)b.match_bytes_hash);
			CHECK(n > 0u);
			CHECK(a.world_hashes.size() == b.world_hashes.size());
			CHECK(differ == 0u);
			CHECK(a.trace_hash == b.trace_hash);
			CHECK(a.match_bytes_hash == b.match_bytes_hash);
			CHECK(a.kills == b.kills);
			CHECK(std::max(a.kills[1], a.kills[2]) == kReplayKillLimit);
			CHECK(differ_other > 0u);

			const size_t decision_ticks = std::min(a.decision_hashes.size(), b.decision_hashes.size());
			size_t decisions_differ = 0;
			for (size_t t = 0; t < decision_ticks; ++t) {
				decisions_differ += a.decision_hashes[t] != b.decision_hashes[t] ? 1u : 0u;
			}
			size_t decisions_differ_other = 0;
			for (size_t t = 0; t < std::min(a.decision_hashes.size(), c.decision_hashes.size()); ++t) {
				decisions_differ_other += a.decision_hashes[t] != c.decision_hashes[t] ? 1u : 0u;
			}
			const auto digest = [](const std::vector<uint64_t> &p_hashes) {
				uint64_t h = 0xcbf29ce484222325ull;
				for (const uint64_t x : p_hashes) {
					for (size_t i = 0; i < sizeof(x); ++i) {
						h ^= (x >> (8 * i)) & 0xFFu;
						h *= 0x100000001b3ull;
					}
				}
				return h;
			};
			std::printf("host.tdm.replay: seed %llu, %u ticks, round over at %u, US %d - RU %d: %llu bot commands over "
						"%zu ticks, %zu / %zu ticks differ "
						"(same seed), %zu differ (other seed); decisions %016llx / %016llx / %016llx; world %016llx\n",
					(unsigned long long)seeds[0], a.ticks, a.round_over_tick, int(a.kills[1]), int(a.kills[2]),
					(unsigned long long)a.decisions, a.decision_hashes.size(), decisions_differ, decision_ticks,
					decisions_differ_other, (unsigned long long)a.decision_hash, (unsigned long long)b.decision_hash,
					(unsigned long long)c.decision_hash, (unsigned long long)digest(a.world_hashes));
			CHECK(decision_ticks > 0u);
			CHECK(a.decision_hashes.size() == b.decision_hashes.size());
			CHECK(decisions_differ == 0u);
			CHECK(a.decision_hash == b.decision_hash);
			CHECK(a.decisions == b.decisions);
			CHECK(decisions_differ_other > 0u);
			CHECK(a.decision_hash == kReplayDecisionHash);
			CHECK(digest(a.world_hashes) == kReplayWorldHash);
		}
	}
	TEST_CASE("host-tdm-replay: install unchanged") {
		if constexpr (kRuNtLanded) {
			tt::TdmLevel *level = tt::load_tdm_level_once();
			if (level != nullptr) {
				tt::check_install_unchanged(*level);
			}
		} else {
			pending_skip("host.tdm.replay");
		}
	}
}

TEST_SUITE("host-tdm-perf") {
	TEST_CASE("E8: 64 bots TDM, 120 s: perception <= 0.2 ms, brains <= 1.5 ms, server tick <= 4 ms at p99") {
		if constexpr (!kRuNtLanded) {
			pending_skip("host.tdm.perf");
		} else {
			tt::TdmLevel *level = tt::load_tdm_level_once();
			if (level == nullptr) {
				return;
			}
			tt::TdmRunConfig c = base_config(5, 64, false, 100000);
			c.rules.max_players = 64;
			c.max_ticks = 600 + 7200;
			c.after_round_ticks = 0;
			c.hashes = false;
			const std::shared_ptr<tt::BotChecks> checks = tt::attach_bot_checks(c, level);
			core::Result<tt::TdmRunResult> r = tt::run_tdm(*level, c);
			REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
			if (!r.ok()) {
				return;
			}
			tt::apply_bot_checks(*checks, *r);
			const auto window = [](const std::vector<double> &p_v) {
				return p_v.size() > 600 ? std::vector<double>(p_v.begin() + 600, p_v.end()) : p_v;
			};
			const double perception = nearest_rank(window(r->perception_ms), 0.99);
			const double brains = nearest_rank(window(r->brains_ms), 0.99);
			const double tick = nearest_rank(window(r->tick_ms), 0.99);
			std::printf("host.tdm.perf: 64 bots, %u ticks: p99 perception %.3f ms, brains %.3f ms, server tick %.3f ms; kills %d / %d\n", r->ticks, perception,
					brains, tick, r->kills[1], r->kills[2]);
#if !defined(OPENBF3_TIMING_REPORT_ONLY)
			CHECK(perception <= 0.2);
			CHECK(brains <= 1.5);
			CHECK(tick <= 4.0);
#endif
		}
	}
	TEST_CASE("host-tdm-perf: install unchanged") {
		if constexpr (kRuNtLanded) {
			tt::TdmLevel *level = tt::load_tdm_level_once();
			if (level != nullptr) {
				tt::check_install_unchanged(*level);
			}
		} else {
			pending_skip("host.tdm.perf");
		}
	}
}
