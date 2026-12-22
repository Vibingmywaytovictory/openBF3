#include <doctest/doctest.h>

#include "bf3/core/gameplay/logic_graph.h"
#include "bf3/core/gameplay/logic_types.h"
#include "bf3/core/gameplay/logic_world.h"
#include "bf3/core/install_snapshot.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/spawn_points.h"
#include "bf3/core/level/world.h"
#include "bf3/host/message_entity_feed.h"
#include "bf3/sim/logic/conquest_data.h"
#include "bf3/sim/logic/conquest_natives.h"
#include "bf3/sim/logic/logic_runtime.h"
#include "bf3/sim/logic/round_natives.h"
#include "test_support.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <tuple>
#include <vector>

using namespace bf3;
using namespace bf3::core::gameplay;
using namespace bf3::sim::logic;

namespace {

struct ConquestLevel {
	std::unique_ptr<core::level::LoadedLevel> level;
	std::unique_ptr<core::level::World> world;
	std::shared_ptr<const LogicGraph> graph;
	std::shared_ptr<const ConquestParams> params;
};

std::optional<ConquestLevel> load_conquest(
		test::Mounted &p_mount, const std::string &p_level, const std::string &p_mode) {
	ConquestLevel out;
	core::Result<std::unique_ptr<core::level::LoadedLevel>> loaded =
			core::level::load_level(p_mount.install, p_level, p_mode);
	REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
	out.level = std::move(*loaded);
	core::Result<std::unique_ptr<core::level::World>> world = core::level::World::traverse(*out.level);
	REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error().message));
	out.world = std::move(*world);
	LogicWorldOptions wo;
	wo.mode = out.level->mode;
	wo.expand_root_objects = true;
	core::Result<LogicWorld> lw = LogicWorld::build(out.level->db(), out.level->root(), wo);
	REQUIRE_MESSAGE(lw.ok(), (lw.ok() ? std::string() : lw.error().message));
	LogicGraphOptions go;
	go.mode = out.level->mode;
	go.side = LogicSide::Server;
	core::Result<LogicGraph> g = build_logic_graph(*lw, go);
	REQUIRE_MESSAGE(g.ok(), (g.ok() ? std::string() : g.error().message));
	out.graph = std::make_shared<const LogicGraph>(std::move(*g));
	core::Result<std::shared_ptr<const ConquestParams>> params = read_conquest_params(*lw, *out.graph, out.world.get());
	REQUIRE_MESSAGE(params.ok(), (params.ok() ? std::string() : params.error().message));
	out.params = *params;
	for (const std::string &n : out.params->notes) {
		std::printf("%s %s: %s\n", p_level.c_str(), p_mode.c_str(), n.c_str());
	}
	return out;
}

struct Match {
	std::optional<LogicRuntime> runtime;
	std::optional<RoundNatives> natives;
	sim::Tick tick = 0;

	void step(std::span<const ConquestPlayerSample> p_players) {
		REQUIRE(natives->step(p_players, {}, *runtime).ok());
		REQUIRE_FALSE(runtime->faulted());
		tick = runtime->tick();
	}
};

Match start_match(const ConquestLevel &p_level, const ConquestOptions &p_options = {}) {
	Match m;
	core::Result<LogicRuntime> rt = LogicRuntime::create(p_level.graph, LogicRuntimeOptions{});
	REQUIRE(rt.ok());
	auto params = std::make_shared<RoundNativeParams>();
	params->conquest = p_level.params;
	RoundNativeConfig config;
	config.params = params;
	config.min_players_override = 2;
	config.preround_override_s = 0.0f;
	config.conquest = p_options;
	core::Result<RoundNatives> natives = RoundNatives::create(p_level.graph, config);
	REQUIRE_MESSAGE(natives.ok(), (natives.ok() ? std::string() : natives.error().message));
	m.runtime.emplace(std::move(*rt));
	m.natives.emplace(std::move(*natives));
	m.natives->attach(*m.runtime);
	REQUIRE(m.runtime->start().ok());
	return m;
}

const ConquestPointData *hq_of(const ConquestParams &p_params, uint8_t p_team) {
	for (const ConquestPointData &p : p_params.points) {
		if (p.params.type == CapturableType::UnableToChangeTeam && p.params.initial_owner == p_team) {
			return &p;
		}
	}
	return nullptr;
}

}

TEST_SUITE("logic-conquest") {
	TEST_CASE("logic.conquest: MP_007 ConquestSmall0 reads 4 flags, 2 HQs, 2 ticket counters and 2 team combat areas "
			  "from the mode, and each flag's focus-point marker (notes R13-SO-a data)") {
		test::Mounted *mount = test::shared_mount_or_skip();
		if (mount == nullptr) {
			return;
		}
		const std::optional<ConquestLevel> l = load_conquest(*mount, "MP_007", "ConquestSmall0");
		const ConquestParams &p = *l->params;
		size_t flags = 0, hqs = 0;
		std::vector<std::string> names;
		for (const ConquestPointData &d : p.points) {
			CHECK(d.placed);
			names.push_back(d.location_sid);
			if (d.params.type == CapturableType::UnableToChangeTeam) {
				++hqs;
				CHECK_FALSE(d.params.start_at_bottom);
				CHECK(d.params.area_value == 0.0f);
				CHECK_FALSE(d.params.focus.present);
				continue;
			}
			++flags;
			CHECK(d.params.focus.present);
			CHECK(d.params.focus.is_focus_point);
			CHECK(d.params.focus.enabled);
			CHECK_FALSE(d.params.focus.flag_control_marker);
			CHECK_FALSE(d.params.focus.base_icon);
			CHECK(d.params.focus.radius == doctest::Approx(50.0f));
			CHECK(pickable_focus_point(d.params.focus));
			CHECK(d.params.time_to_get_control == 20);
			CHECK(d.params.time_to_lose_control == 20);
			CHECK(d.params.max_capture_multiplier == 4);
			CHECK(d.params.min_nr_to_take_control == 1);
			CHECK(d.params.added_multiplier_per_player == doctest::Approx(0.34f));
			CHECK(d.params.return_multiplier == doctest::Approx(1.0f));
			CHECK(d.params.seesaw);
			CHECK(d.params.start_at_bottom);
			CHECK(d.params.area_value == doctest::Approx(34.0f));
			CHECK(d.params.initial_owner == 0);
			CHECK_FALSE(d.params.volumes.empty());
			CHECK(capture_point_contains(d.params, d.params.position));
			size_t character = 0;
			for (const uint32_t s : d.spawners) {
				const ConquestSpawnerData *sp = p.spawner(s);
				REQUIRE(sp != nullptr);
				if (!sp->vehicle) {
					++character;
					CHECK(sp->gate.locked_team);
					CHECK_FALSE(sp->gate.enabled);
				}
			}
			CHECK(character == 2);
		}
		CHECK(flags == 4);
		CHECK(hqs == 2);
		std::sort(names.begin(), names.end());
		CHECK(names ==
				std::vector<std::string>{ "ID_H_MAP_MP_007_CHECKPOINT", "ID_H_MAP_MP_007_FOREST",
						"ID_H_MAP_MP_007_GAS_STATION", "ID_H_MAP_MP_007_HILLTOP", "ID_H_MAP_MP_RU_DEPLOYMENT",
						"ID_H_MAP_MP_US_DEPLOYMENT" });
		REQUIRE(p.counters.size() == 2);
		for (const ConquestCounterData &c : p.counters) {
			CHECK(c.params.initial_ticket_count == 150);
			CHECK(c.params.loss_per_min == doctest::Approx(15.0f));
			CHECK(c.params.loss_start == doctest::Approx(100.0f));
			CHECK(c.params.loss_when_lost_all == doctest::Approx(999.0f));
			CHECK(c.params.halt_on_equal_point_count);
			CHECK(c.params.decrease == TicketDecrease::OnRespawned);
			CHECK_FALSE(c.params.spawn_always_allowed);
			CHECK(c.params.percentages.empty());
		}
		CHECK(p.counters[0].params.team != p.counters[1].params.team);
		REQUIRE(p.areas.size() == 2);
		for (const ConquestAreaData &a : p.areas) {
			CHECK(a.params.time_to_return == 10);
			CHECK(a.params.team_specific);
			CHECK(a.params.ai_allowed_outside);
			CHECK(a.polygon.size() >= 3);
		}
		CHECK(p.areas[0].params.team != p.areas[1].params.team);
		const core::SnapshotDiff diff = core::diff_snapshots(mount->before, mount->reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
		std::printf("install.unchanged: %s\n", diff.clean() ? "clean" : diff.summary().c_str());
	}

	TEST_CASE("logic.conquest: MP_007 ConquestSmall0 through the retail graph: US takes every flag, RU bleeds out, the "
			  "graph ends the round for US; the natives' points keep the params' order, which a squad order's marker "
			  "index names") {
		test::Mounted *mount = test::shared_mount_or_skip();
		if (mount == nullptr) {
			return;
		}
		const std::optional<ConquestLevel> l = load_conquest(*mount, "MP_007", "ConquestSmall0");
		Match m = start_match(*l);
		const ConquestPointData *us_hq = hq_of(*l->params, 1);
		const ConquestPointData *ru_hq = hq_of(*l->params, 2);
		REQUIRE(us_hq != nullptr);
		REQUIRE(ru_hq != nullptr);
		REQUIRE(m.natives->conquest() != nullptr);
		const std::span<const ConquestPointView> views = m.natives->conquest()->points();
		REQUIRE(views.size() == l->params->points.size());
		for (size_t i = 0; i < views.size(); ++i) {
			CHECK(views[i].node == l->params->points[i].node);
			CHECK(views[i].focus.radius == l->params->points[i].params.focus.radius);
		}
		REQUIRE(m.natives->player_enter_team(0, true, 1, *m.runtime).ok());
		REQUIRE(m.natives->player_enter_team(1, true, 2, *m.runtime).ok());
		std::vector<ConquestPlayerSample> players{ { 0, 1, true, true, us_hq->params.position },
			{ 1, 2, true, true, ru_hq->params.position } };
		REQUIRE(m.natives->player_spawned(0, 1, false, *m.runtime).ok());
		REQUIRE(m.natives->player_spawned(1, 2, false, *m.runtime).ok());
		for (int i = 0; i < 10 && m.natives->phase() != RoundPhase::InRound; ++i) {
			m.step(players);
		}
		m.step(players);
		REQUIRE(m.natives->phase() == RoundPhase::InRound);
		const ConquestNatives &c = *m.natives->conquest();
		CHECK(c.tickets(1) == 150);
		CHECK(c.tickets(2) == 150);
		CHECK(c.spawn_allowed(1));
		CHECK(c.spawn_allowed(2));
		for (const uint32_t s : us_hq->spawners) {
			if (!l->params->spawner(s)->vehicle) {
				CHECK(c.spawner_open(s, 1));
				CHECK_FALSE(c.spawner_open(s, 2));
			}
		}
		for (const ConquestCounterData &counter : l->params->counters) {
			const std::optional<LogicValue> shown = m.runtime->output(counter.node, logic_port_id("Tickets"));
			REQUIRE(shown.has_value());
			CHECK(shown->i == 150);
		}
		REQUIRE(m.natives->player_spawned(1, 2, false, *m.runtime).ok());
		CHECK(c.tickets(2) == 149);
		uint64_t capture_ticks_total = 0;
		for (const ConquestPointData &flag : l->params->points) {
			if (flag.params.type == CapturableType::UnableToChangeTeam) {
				continue;
			}
			for (const uint32_t s : flag.spawners) {
				CHECK_FALSE(c.spawner_open(s, 1));
				CHECK_FALSE(c.spawner_open(s, 2));
			}
			players[0].position = flag.params.position;
			const sim::Tick from = m.tick;
			bool taken = false;
			for (int i = 0; i < 1300 && !taken; ++i) {
				m.step(players);
				for (const ConquestPointView &v : c.points()) {
					taken |= v.node == flag.node && v.controlled && v.team == 1;
				}
			}
			REQUIRE(taken);
			capture_ticks_total += m.tick - from;
			CHECK(m.tick - from >= 1200);
			CHECK(m.tick - from <= 1202);
			size_t open_us = 0, open_ru = 0;
			for (const uint32_t s : flag.spawners) {
				if (!l->params->spawner(s)->vehicle) {
					open_us += c.spawner_open(s, 1) ? 1 : 0;
					open_ru += c.spawner_open(s, 2) ? 1 : 0;
				}
			}
			CHECK(open_us == 1);
			CHECK(open_ru == 0);
		}
		CHECK(c.stats().captures == 4);
		CHECK(c.tickets(1) == 150);
		CHECK(c.bleeding(2));
		CHECK(c.stats().enemy_holds_all_events == 1);
		size_t all_held_edges = 0;
		for (const ConquestCounterData &counter : l->params->counters) {
			for (const LogicEdge &e : l->graph->events_from(counter.node)) {
				all_held_edges += e.source_port == kOnEnemyHoldsAllPort ? 1u : 0u;
			}
		}
		CHECK(all_held_edges == 2);
		const int64_t ru_before = c.tickets(2);
		for (int i = 0; i < 600; ++i) {
			m.step(players);
		}
		CHECK(double(ru_before - c.tickets(2)) == doctest::Approx(3.4).epsilon(0.35));
		CHECK(c.tickets(1) == 150);
		int guard = 0;
		while (m.natives->phase() == RoundPhase::InRound && guard < 60 * 600) {
			m.step(players);
			++guard;
		}
		std::printf("logic.conquest: 4 captures in %llu ticks, RU bled from %lld to %lld, round over after %d more "
					"ticks, winner %u, "
					"unhandled conquest inputs %llu\n",
				static_cast<unsigned long long>(capture_ticks_total), static_cast<long long>(ru_before),
				static_cast<long long>(c.tickets(2)), guard, unsigned(m.natives->winner()),
				static_cast<unsigned long long>(c.stats().unhandled_inputs));
		CHECK(m.natives->phase() == RoundPhase::RoundOver);
		CHECK(m.natives->winner() == 1);
		CHECK(c.tickets(2) == 0);
		for (const auto &[node, port] : c.stats().unhandled) {
			std::printf("logic.conquest: unhandled input port %d into node %u (%s)\n", port, node,
					std::string(logic_type_info(l->graph->nodes()[node].type).ebx_type).c_str());
		}
		CHECK(c.stats().unhandled_inputs == 0);
	}

	TEST_CASE(
			"logic.conquest: MP_007 ConquestSmall0 through the retail graph: a redeploy between ticks takes RU's last "
			"ticket in the tick US would bleed below 1; US wins holding 1 (notes R10-vectors case 1b, messages "
			"first as take_forced infers)") {
		test::Mounted *mount = test::shared_mount_or_skip();
		if (mount == nullptr) {
			return;
		}
		const std::optional<ConquestLevel> l = load_conquest(*mount, "MP_007", "ConquestSmall0");
		const ConquestPointData *us_hq = hq_of(*l->params, 1);
		const ConquestPointData *ru_hq = hq_of(*l->params, 2);
		REQUIRE(us_hq != nullptr);
		REQUIRE(ru_hq != nullptr);
		ConquestOptions two_tickets;
		two_tickets.game_mode_counter_modifier = 0.0134;
		const auto shown = [&](const Match &p_match, uint8_t p_team) {
			for (const ConquestCounterData &counter : l->params->counters) {
				if (counter.params.team == p_team) {
					const std::optional<LogicValue> v = p_match.runtime->output(counter.node, logic_port_id("Tickets"));
					return v ? v->i : int64_t(-1);
				}
			}
			return int64_t(-1);
		};
		const auto run = [&](int p_respawn_at) {
			Match m = start_match(*l, two_tickets);
			REQUIRE(m.natives->player_enter_team(0, true, 1, *m.runtime).ok());
			REQUIRE(m.natives->player_enter_team(1, true, 2, *m.runtime).ok());
			std::vector<ConquestPlayerSample> players{ { 0, 1, true, true, us_hq->params.position },
				{ 1, 2, true, true, ru_hq->params.position } };
			REQUIRE(m.natives->player_spawned(0, 1, false, *m.runtime).ok());
			REQUIRE(m.natives->player_spawned(1, 2, false, *m.runtime).ok());
			for (int i = 0; i < 10 && m.natives->phase() != RoundPhase::InRound; ++i) {
				m.step(players);
			}
			REQUIRE(m.natives->phase() == RoundPhase::InRound);
			const ConquestNatives &c = *m.natives->conquest();
			REQUIRE(c.tickets(1) == 2);
			REQUIRE(c.tickets(2) == 2);
			m.step(players);
			REQUIRE(m.natives->player_spawned(1, 2, false, *m.runtime).ok());
			REQUIRE(c.tickets(2) == 1);
			size_t taken_flags = 0;
			for (const ConquestPointData &flag : l->params->points) {
				if (flag.params.type == CapturableType::UnableToChangeTeam || taken_flags == 3) {
					continue;
				}
				++taken_flags;
				players[1].position = flag.params.position;
				bool taken = false;
				for (int i = 0; i < 1300 && !taken; ++i) {
					m.step(players);
					for (const ConquestPointView &v : c.points()) {
						taken |= v.node == flag.node && v.controlled && v.team == 2;
					}
				}
				REQUIRE(taken);
			}
			players[1].position = ru_hq->params.position;
			REQUIRE(c.bleeding(1));
			int crossed = -1;
			for (int i = 0; i < 2000 && m.natives->phase() == RoundPhase::InRound; ++i) {
				if (i == p_respawn_at) {
					REQUIRE(m.natives->player_spawned(1, 2, false, *m.runtime).ok());
				}
				m.step(players);
				if (crossed < 0 && c.tickets(1) == 0) {
					crossed = i;
				}
			}
			for (int i = 0; i < 300; ++i) {
				m.step(players);
			}
			return std::make_tuple(crossed, m.natives->winner(), c.tickets(1), c.tickets(2), shown(m, 1), shown(m, 2));
		};
		const int crossing = std::get<0>(run(-1));
		REQUIRE(crossing > 0);
		const auto [crossed, winner, us, ru, us_shown, ru_shown] = run(crossing);
		std::printf("logic.conquest: US bleeds below 1 on bleed tick %d; with RU's redeploy just before it the winner "
					"is %u with tickets %lld / %lld\n",
				crossing, unsigned(winner), static_cast<long long>(us), static_cast<long long>(ru));
		CHECK(crossed == -1);
		CHECK(winner == 1);
		CHECK(us == 1);
		CHECK(ru == 0);
		CHECK(us_shown == 1);
		CHECK(ru_shown == 0);
	}

	TEST_CASE("logic.conquest: MP_007 ConquestSmall0 opens only the HQ's spawn points at round start and a flag's "
			  "own-team points once taken") {
		test::Mounted *mount = test::shared_mount_or_skip();
		if (mount == nullptr) {
			return;
		}
		const std::optional<ConquestLevel> l = load_conquest(*mount, "MP_007", "ConquestSmall0");
		core::Result<core::level::LevelSpawns> spawns = core::level::read_level_spawns(*l->world);
		REQUIRE(spawns.ok());
		Match m = start_match(*l);
		const ConquestPointData *us_hq = hq_of(*l->params, 1);
		const ConquestPointData *ru_hq = hq_of(*l->params, 2);
		REQUIRE(us_hq != nullptr);
		REQUIRE(ru_hq != nullptr);
		REQUIRE(m.natives->player_enter_team(0, true, 1, *m.runtime).ok());
		REQUIRE(m.natives->player_enter_team(1, true, 2, *m.runtime).ok());
		std::vector<ConquestPlayerSample> players{ { 0, 1, true, true, us_hq->params.position },
			{ 1, 2, true, true, ru_hq->params.position } };
		m.step(players);
		const ConquestNatives &c = *m.natives->conquest();
		const auto open_points = [&](uint8_t p_team) {
			size_t n = 0;
			for (const core::level::SpawnPointDef &p : spawns->points) {
				n += c.spawn_point_open(p.spawner, p_team) ? 1 : 0;
			}
			return n;
		};
		const auto points_of = [&](const ConquestPointData &p_point, uint8_t p_team) {
			size_t n = 0;
			for (const uint32_t s : p_point.spawners) {
				const ConquestSpawnerData *sp = l->params->spawner(s);
				if (sp == nullptr || sp->vehicle || sp->gate.data_team != p_team) {
					continue;
				}
				for (const core::level::SpawnPointDef &pt : spawns->points) {
					n += pt.spawner == sp->level_object ? 1 : 0;
				}
			}
			return n;
		};
		size_t linked = 0;
		for (const core::level::SpawnPointDef &p : spawns->points) {
			linked += p.spawner != core::level::kNoSpawner ? 1 : 0;
		}
		CHECK(linked == spawns->points.size());
		const size_t us_start = open_points(1), ru_start = open_points(2);
		CHECK(us_start == points_of(*us_hq, 1));
		CHECK(ru_start == points_of(*ru_hq, 2));
		CHECK(us_start > 0);
		CHECK(ru_start > 0);
		const ConquestPointData *flag = nullptr;
		for (const ConquestPointData &p : l->params->points) {
			if (p.params.type != CapturableType::UnableToChangeTeam && flag == nullptr) {
				flag = &p;
			}
		}
		REQUIRE(flag != nullptr);
		players[0].position = flag->params.position;
		for (int i = 0; i < 1210; ++i) {
			m.step(players);
		}
		const size_t flag_us = points_of(*flag, 1);
		CHECK(flag_us > 0);
		CHECK(open_points(1) == us_start + flag_us);
		CHECK(open_points(2) == ru_start);
		std::printf(
				"logic.conquest: spawn points open at start US %zu RU %zu of %zu; the first flag adds %zu US points\n",
				us_start, ru_start, spawns->points.size(), flag_us);
	}
	TEST_CASE("logic.conquest: MP_007 ConquestSmall0 kills a US soldier 10 s after he leaves the US combat area") {
		test::Mounted *mount = test::shared_mount_or_skip();
		if (mount == nullptr) {
			return;
		}
		const std::optional<ConquestLevel> l = load_conquest(*mount, "MP_007", "ConquestSmall0");
		Match m = start_match(*l);
		const ConquestPointData *us_hq = hq_of(*l->params, 1);
		REQUIRE(us_hq != nullptr);
		REQUIRE(m.natives->player_enter_team(0, false, 1, *m.runtime).ok());
		REQUIRE(m.natives->player_enter_team(1, true, 2, *m.runtime).ok());
		std::vector<ConquestPlayerSample> players{ { 0, 1, true, false, us_hq->params.position },
			{ 1, 2, true, true, { 50000.0f, 0.0f, 50000.0f } } };
		for (int i = 0; i < 120; ++i) {
			m.step(players);
		}
		ConquestNatives &c = *m.natives->conquest();
		CHECK(c.take_kills().empty());
		CHECK(c.deserters(1).empty());
		players[0].position = { 50000.0f, 0.0f, 50000.0f };
		int killed_after = -1;
		for (int i = 1; i <= 700 && killed_after < 0; ++i) {
			m.step(players);
			const std::vector<uint8_t> kills = c.take_kills();
			if (!kills.empty()) {
				CHECK(kills.size() == 1);
				CHECK(kills.front() == 0);
				killed_after = i;
			}
		}
		CHECK(killed_after >= 599);
		CHECK(killed_after <= 601);
		CHECK(c.stats().strikes == 1);
	}

	TEST_CASE("logic.conquest: MP_007 ConquestSmall0's combat-area test for a squad spawn: a point inside only one "
			  "team's area counts for that team alone, and not while the area is disabled (notes R16-RQ-squadspawn D "
			  "g)") {
		test::Mounted *mount = test::shared_mount_or_skip();
		if (mount == nullptr) {
			return;
		}
		const std::optional<ConquestLevel> l = load_conquest(*mount, "MP_007", "ConquestSmall0");
		Match m = start_match(*l);
		ConquestNatives &c = *m.natives->conquest();
		const auto inside_other = [&](const ConquestAreaData &p_area, float p_x, float p_z) {
			for (const ConquestAreaData &a : l->params->areas) {
				if (&a != &p_area && a.polygon.size() >= 3u && polygon_contains(a.polygon, p_x, p_z)) {
					return true;
				}
			}
			return false;
		};
		size_t checked = 0;
		for (const ConquestAreaData &a : l->params->areas) {
			if (!a.params.team_specific || a.polygon.size() < 3u || (a.params.team != 1 && a.params.team != 2)) {
				continue;
			}
			std::optional<sim::Vec3> only;
			for (const std::array<float, 2> &v : a.polygon) {
				for (const float f : { 0.05f, 0.2f }) {
					float cx = 0.0f, cz = 0.0f;
					for (const std::array<float, 2> &w : a.polygon) {
						cx += w[0] / float(a.polygon.size());
						cz += w[1] / float(a.polygon.size());
					}
					const float x = v[0] + f * (cx - v[0]), z = v[1] + f * (cz - v[1]);
					if (!only && polygon_contains(a.polygon, x, z) && !inside_other(a, x, z)) {
						only = sim::Vec3{ x, 0.0f, z };
					}
				}
			}
			REQUIRE(only.has_value());
			if (!only) {
				continue;
			}
			const uint8_t own = a.params.team, other = uint8_t(3 - own);
			const bool own_before = c.in_combat_area(*only, own), other_before = c.in_combat_area(*only, other);
			LogicEffect off;
			off.node = a.node;
			off.port = core::gameplay::logic_port::kDisable;
			REQUIRE(c.effect(off, *m.runtime).ok());
			const bool own_disabled = c.in_combat_area(*only, own);
			LogicEffect on = off;
			on.port = core::gameplay::logic_port::kEnable;
			REQUIRE(c.effect(on, *m.runtime).ok());
			std::printf("logic.conquest: a point inside only team %u's area at (%.1f, %.1f): for team %u %d, for team "
						"%u %d, for team %u with the area disabled %d\n",
					unsigned(own), double((*only)[0]), double((*only)[2]), unsigned(own), int(own_before),
					unsigned(other), int(other_before), unsigned(own), int(own_disabled));
			CHECK(own_before);
			CHECK_FALSE(other_before);
			CHECK_FALSE(own_disabled);
			CHECK(c.in_combat_area(*only, own));
			++checked;
		}
		CHECK(checked == 2u);
	}

	TEST_CASE("logic.conquest: the server settings: GameModeCounterModifier 2 doubles the tickets, IsDesertingAllowed "
			  "tracks nobody, DisableTicketBleed holds the tickets and SuperFastBleed bleeds 100 times faster") {
		test::Mounted *mount = test::shared_mount_or_skip();
		if (mount == nullptr) {
			return;
		}
		const std::optional<ConquestLevel> l = load_conquest(*mount, "MP_007", "ConquestSmall0");
		const auto bleed_over = [&](const ConquestOptions &p_options, size_t p_flags, int p_ticks, int64_t &r_start) {
			Match m = start_match(*l, p_options);
			REQUIRE(m.natives->player_enter_team(0, false, 1, *m.runtime).ok());
			REQUIRE(m.natives->player_enter_team(1, true, 2, *m.runtime).ok());
			const ConquestPointData *ru_hq = hq_of(*l->params, 2);
			REQUIRE(ru_hq != nullptr);
			std::vector<ConquestPlayerSample> players{ { 0, 1, true, false, { 50000.0f, 0.0f, 50000.0f } },
				{ 1, 2, true, true, ru_hq->params.position } };
			REQUIRE(m.natives->player_spawned(0, 1, false, *m.runtime).ok());
			REQUIRE(m.natives->player_spawned(1, 2, false, *m.runtime).ok());
			for (int i = 0; i < 10 && m.natives->phase() != RoundPhase::InRound; ++i) {
				m.step(players);
			}
			REQUIRE(m.natives->phase() == RoundPhase::InRound);
			ConquestNatives &c = *m.natives->conquest();
			r_start = c.tickets(2);
			size_t taken_flags = 0;
			for (const ConquestPointData &flag : l->params->points) {
				if (flag.params.type == CapturableType::UnableToChangeTeam || taken_flags == p_flags) {
					continue;
				}
				++taken_flags;
				players[0].position = flag.params.position;
				bool taken = false;
				for (int i = 0; i < 1300 && !taken; ++i) {
					m.step(players);
					for (const ConquestPointView &v : c.points()) {
						taken |= v.node == flag.node && v.controlled && v.team == 1;
					}
				}
				REQUIRE(taken);
			}
			players[0].position = { 50000.0f, 0.0f, 50000.0f };
			const int64_t before = c.tickets(2);
			for (int i = 0; i < p_ticks && m.natives->phase() == RoundPhase::InRound; ++i) {
				m.step(players);
			}
			CHECK(c.take_kills().empty());
			CHECK(c.deserters(1).empty());
			CHECK(c.deserters(2).empty());
			CHECK(c.stats().strikes == 0);
			return before - c.tickets(2);
		};
		ConquestOptions doubled;
		doubled.game_mode_counter_modifier = 2.0;
		doubled.deserting_allowed = true;
		int64_t start = 0;
		const int64_t doubled_bled = bleed_over(doubled, 4, 600, start);
		CHECK(start == 300);
		ConquestOptions held;
		held.bleed_disabled = true;
		held.deserting_allowed = true;
		const int64_t held_bled = bleed_over(held, 4, 600, start);
		CHECK(start == 150);
		ConquestOptions fast;
		fast.bleed_scale = 100.0;
		fast.deserting_allowed = true;
		const int64_t fast_bled = bleed_over(fast, 3, 60, start);
		std::printf("logic.conquest: settings: RU of 300 bled %lld in 10 s on 4 flags, with the bleed off %lld, super "
					"fast %lld in 1 s on 3 flags\n",
				static_cast<long long>(doubled_bled), static_cast<long long>(held_bled),
				static_cast<long long>(fast_bled));
		CHECK(double(doubled_bled) == doctest::Approx(3.4).epsilon(0.35));
		CHECK(held_bled == 0);
		CHECK(double(fast_bled) == doctest::Approx(25.5).epsilon(0.05));
	}

	TEST_CASE("logic.conquest: MapMarkerEntityData beyond flags - MP_007 and MP_011 ConquestLarge0 each read the 5 "
			  "flag markers with their fields and CapturePoint wiring") {
		test::Mounted *mount = test::shared_mount_or_skip();
		if (mount == nullptr) {
			return;
		}
		for (const char *level : { "MP_007", "MP_011" }) {
			CAPTURE(level);
			const std::optional<ConquestLevel> l = load_conquest(*mount, level, "ConquestLarge0");
			const ConquestParams &p = *l->params;
			REQUIRE(p.markers.size() == 5);
			const auto node_type = [&](uint32_t p_n) { return l->graph->nodes()[p_n].type; };
			for (const MapMarkerParams &m : p.markers) {
				CHECK(m.kind == MapMarkerKind::Flag);
				CHECK(m.marker_type == "MMTMissionObjective");
				CHECK(m.visible_for_team == "TeamNeutral");
				CHECK(m.owner_team == 0);
				CHECK(m.hud_icon == "UIHudIcon_ObjectiveGeneral");
				CHECK(m.sid.empty());
				CHECK_FALSE(m.is_visible);
				CHECK(m.nr_of_passengers == 0);
				CHECK(m.nr_of_entries == 0);
				CHECK(m.sid.empty());
				CHECK(m.vertical_offset == doctest::Approx(0.0f));
				CHECK(m.show_radius == doctest::Approx(0.0f));
				CHECK(m.hide_radius == doctest::Approx(0.0f));
				CHECK(m.blink_time == doctest::Approx(5.0f));
				CHECK(m.show_air_target_box);
				CHECK(m.focus.present);
				CHECK(m.focus.is_focus_point);
				CHECK(m.focus.enabled);
				CHECK_FALSE(m.focus.base_icon);
				CHECK_FALSE(m.focus.flag_control_marker);
				CHECK(m.focus.radius == doctest::Approx(50.0f));
				CHECK(m.snap);
				CHECK_FALSE(m.only_show_snapped);
				CHECK(m.use_marker_transform);
				CHECK_FALSE(m.show_progress);
				CHECK(m.progress_time == doctest::Approx(80.0f));
				CHECK(m.progress == doctest::Approx(0.0f));
				CHECK(m.tracked_players_in_range == 0);
				CHECK(m.tracking_player_range == doctest::Approx(10.0f));
				CHECK(m.instant_flag_return_radius == doctest::Approx(0.0f));
				CHECK(m.progress_player_speed_up_percentage == doctest::Approx(10.0f));
				CHECK(m.progress_time1_player == doctest::Approx(0.0f));
				CHECK(m.progress_min_time == doctest::Approx(15.0f));
				CHECK(m.owner_team_from_capture_point);
				CHECK(node_type(m.owner_team_source) == LogicTypeId::CapturePoint);
				CHECK(m.owner_team_port == logic_port_id("OwnerTeam"));
				CHECK(m.owner_team_source_port == logic_port_id("CurrentOwnerTeam"));
				CHECK(m.linked_capture_point);
				CHECK(m.capture_point_node == m.owner_team_source);
				CHECK(m.capture_point_link_port == 0);
				CHECK(m.disable_sources.empty());
				CHECK_FALSE(m.enabled_from_bool);
				CHECK(m.interaction_nodes.empty());
				REQUIRE(m.focus_targets.size() == 1);
				CHECK(node_type(m.focus_targets[0]) == LogicTypeId::EventSplitter);
			}
			size_t linked = 0;
			for (const ConquestPointData &pt : p.points) {
				if (pt.params.type == CapturableType::UnableToChangeTeam) {
					continue;
				}
				const MapMarkerParams *m = nullptr;
				for (const MapMarkerParams &x : p.markers) {
					if (x.capture_point_node == pt.node) {
						m = &x;
					}
				}
				REQUIRE(m != nullptr);
				++linked;
				CHECK(pt.params.focus.present == m->focus.present);
				CHECK(pt.params.focus.enabled == m->focus.enabled);
				CHECK(pt.params.focus.is_focus_point == m->focus.is_focus_point);
				CHECK(pt.params.focus.radius == m->focus.radius);
				CHECK(pickable_focus_point(pt.params.focus));
			}
			CHECK(linked == 5);
			std::printf("logic.conquest markers %s ConquestLarge0: %zu markers, %zu flagged, 5 focus outputs -> "
						"EventSplitter, 0 with 0x161ADF96\n",
					level, p.markers.size(), linked);
		}
	}

	TEST_CASE("logic.conquest: MP_011 RushLarge0 reads 20 MapMarkerEntityData - 10 prefab M-COM markers (DelayTrigger "
			  "Disable, two GameInteraction links, focus output) and 10 level markers (SyncedBool Enabled)") {
		test::Mounted *mount = test::shared_mount_or_skip();
		if (mount == nullptr) {
			return;
		}
		const std::optional<ConquestLevel> l = load_conquest(*mount, "MP_011", "RushLarge0");
		const ConquestParams &p = *l->params;
		REQUIRE(p.markers.size() == 20);
		const auto node_type = [&](uint32_t p_n) { return l->graph->nodes()[p_n].type; };
		size_t prefab = 0, level = 0, radius80 = 0, matching = 0;
		std::vector<uint32_t> interactions;
		std::map<std::pair<uint32_t, uint32_t>, size_t> synced_bools;
		for (const MapMarkerParams &m : p.markers) {
			CHECK(m.marker_type == "MMTMissionObjective");
			CHECK(m.focus.present);
			CHECK(m.focus.is_focus_point);
			CHECK_FALSE(m.focus.flag_control_marker);
			radius80 += m.focus.radius == doctest::Approx(80.0f) ? 1 : 0;
			if (m.kind == MapMarkerKind::RushMcomPrefab) {
				++prefab;
				CHECK(m.focus.enabled);
				CHECK_FALSE(m.focus.base_icon);
				REQUIRE(m.disable_sources.size() == 1);
				CHECK(node_type(m.disable_sources[0]) == LogicTypeId::DelayTrigger);
				CHECK(m.disable_networked);
				REQUIRE(m.interaction_nodes.size() == 2);
				CHECK(m.interaction_link_port == 0);
				for (const uint32_t n : m.interaction_nodes) {
					CHECK(node_type(n) == LogicTypeId::GameInteraction);
					interactions.push_back(n);
				}
				REQUIRE(m.focus_targets.size() == 1);
				CHECK(node_type(m.focus_targets[0]) == LogicTypeId::EventSplitter);
				CHECK_FALSE(m.owner_team_from_capture_point);
				CHECK_FALSE(m.enabled_from_bool);
				CHECK_FALSE(m.linked_capture_point);
				MapMarkerState s;
				CHECK(map_marker_focus_pickable(m, s));
				map_marker_disable(s);
				CHECK_FALSE(map_marker_focus_pickable(m, s));
			} else {
				REQUIRE(m.kind == MapMarkerKind::RushMcomLevel);
				++level;
				CHECK_FALSE(m.focus.enabled);
				CHECK(m.focus.base_icon);
				CHECK(m.enabled_from_bool);
				CHECK(node_type(m.enabled_source) == LogicTypeId::SyncedBool);
				CHECK(m.enabled_source_port == logic_port_id("Out"));
				++synced_bools[{ m.enabled_source, m.enabled_source_port }];
				CHECK(m.interaction_nodes.empty());
				CHECK(m.disable_sources.empty());
				CHECK(m.focus_targets.empty());
				MapMarkerState s;
				s.enabled = false;
				CHECK_FALSE(map_marker_focus_pickable(m, s));
				s.enabled = true;
				CHECK_FALSE(map_marker_focus_pickable(m, s));
			}
		}
		CHECK(prefab == 10);
		CHECK(level == 10);
		CHECK(radius80 == 20);
		std::sort(interactions.begin(), interactions.end());
		interactions.erase(std::unique(interactions.begin(), interactions.end()), interactions.end());
		CHECK(interactions.size() == 20);
		CHECK(synced_bools.size() == 5);
		for (const auto &[key, count] : synced_bools) {
			CHECK(count == 2);
		}
		CHECK(p.points.empty());
			std::printf("logic.conquest markers MP_011 RushLarge0: 20 markers, 10 prefab (2 interaction links each, 20 "
						"distinct GameInteraction, 1 DelayTrigger Disable, 1 focus EventSplitter, Enabled true), 10 level "
						"(5 SyncedBool x 2, base icons with Enabled false), %zu FocusPointRadius 80\n",
					radius80);
	}

	TEST_CASE("logic.conquest: MessageEntityData wiring - 37 on MP_007 and MP_011 ConquestLarge0 (36 "
			  "OnTriggeredByMatchingTeam + 1 Delay.Out) and 80 on MP_011 RushLarge0 (56 OnTriggerOnlyForSpecifiedTeam)") {
		test::Mounted *mount = test::shared_mount_or_skip();
		if (mount == nullptr) {
			return;
		}
		struct Case {
			const char *level;
			const char *mode;
			size_t nodes;
			size_t enabled;
			size_t matching;
			size_t specified;
			size_t delay;
		};
		for (const Case c : { Case{ "MP_007", "ConquestLarge0", 37, 37, 36, 0, 1 },
					 Case{ "MP_011", "ConquestLarge0", 37, 37, 36, 0, 1 },
					 Case{ "MP_011", "RushLarge0", 80, 56, 0, 56, 0 } }) {
			CAPTURE(c.level);
			CAPTURE(c.mode);
			const std::optional<ConquestLevel> l = load_conquest(*mount, c.level, c.mode);
			const host::MessageEntityFeed feed = host::MessageEntityFeed::bind(l->level->db(), *l->graph);
			CHECK(feed.entities().size() == c.nodes);
			CHECK(feed.stats().nodes == c.nodes);
			CHECK(feed.stats().enabled_nodes == c.enabled);
			CHECK(feed.stats().unknown_types == 0);
			std::map<int, size_t> kinds;
			bool you_lost = false, go_go_go = false, you_lost_30 = false, go_go_go_2 = false;
			size_t empty_sid = 0, extra = 0;
			for (const host::MessageEntityDef &d : feed.entities()) {
				++kinds[int(d.type)];
				CHECK(d.entry_input_action == "EIAUndefined");
				empty_sid += d.message_sid.empty() ? 1 : 0;
				if (!d.enabled) {
					continue;
				}
				CHECK(d.display_time > 0.0f);
				extra += d.additional_messages.empty() ? 0 : 1;
				if (d.message_sid == "ID_H_MES_UI_CONQUEST_SCREENS_YOU_LOST") {
					you_lost = true;
					you_lost_30 = d.display_time == doctest::Approx(30.0f);
				}
				if (d.message_sid == "ID_H_MES_GAMEMODES_GO_GO_GO") {
					go_go_go = true;
					go_go_go_2 = d.display_time == doctest::Approx(2.0f);
				}
			}
			CHECK(empty_sid == 0);
			CHECK(extra == 0);
			std::map<std::pair<LogicTypeId, int32_t>, size_t> sources;
			size_t edges = 0, delay_targets = 0, event_edges_in = 0;
			uint32_t delay_target = core::gameplay::kNoLogicIndex;
			const auto tally = [&](const LogicEdge &p_e, bool p_networked_list) {
				if (p_e.target >= l->graph->nodes().size() ||
						l->graph->nodes()[p_e.target].type != LogicTypeId::Message ||
						p_e.target_port != host::kMessageEntitySendPort) {
					return;
				}
				++edges;
				if (p_networked_list) {
					CHECK(p_e.networked);
					CHECK(p_e.target_type == LogicEventTarget::NetworkedClient);
				}
				const std::pair<LogicTypeId, int32_t> key{ l->graph->nodes()[p_e.source].type, p_e.source_port };
				++sources[key];
				if (key == std::make_pair(LogicTypeId::Delay, logic_port_id("Out"))) {
					++delay_targets;
					delay_target = p_e.target;
				}
			};
			for (const LogicEdge &e : l->graph->networked_edges()) {
				tally(e, true);
			}
			for (const LogicEdge &e : l->graph->event_edges()) {
				if (e.target < l->graph->nodes().size() && l->graph->nodes()[e.target].type == LogicTypeId::Message &&
						e.target_port == host::kMessageEntitySendPort) {
					++event_edges_in;
				}
				tally(e, false);
			}
			CHECK(event_edges_in == 0);
			CHECK(edges == c.matching + c.specified + c.delay);
			CHECK(sources[{ LogicTypeId::TeamFilter, logic_port_id("OnTriggeredByMatchingTeam") }] == c.matching);
			CHECK(sources[{ LogicTypeId::TeamFilter, logic_port_id("OnTriggerOnlyForSpecifiedTeam") }] == c.specified);
			CHECK(sources[{ LogicTypeId::Delay, logic_port_id("Out") }] == c.delay);
			if (std::string_view(c.mode) == "ConquestLarge0") {
				CHECK(kinds[int(host::UiMessageEntityType::Message)] == c.nodes);
				CHECK(you_lost);
				CHECK(go_go_go);
				CHECK(you_lost_30);
				CHECK(go_go_go_2);
				REQUIRE(delay_targets == 1);
				const host::MessageEntityDef *delayed = feed.entity(delay_target);
				REQUIRE(delayed != nullptr);
				CHECK(delayed->message_sid == "ID_H_MES_GAMEMODES_GO_GO_GO");
			} else {
				CHECK(kinds[int(host::UiMessageEntityType::Tooltip)] == 80);
				std::printf("logic.conquest messages %s %s types: Message %zu, Tooltip %zu, Subtitle %zu, other %zu, "
							"enabled %zu of %zu\n",
						c.level, c.mode, kinds[int(host::UiMessageEntityType::Message)],
						kinds[int(host::UiMessageEntityType::Tooltip)], kinds[int(host::UiMessageEntityType::Subtitle)],
						kinds[int(host::UiMessageEntityType::Unknown)], feed.stats().enabled_nodes,
						feed.entities().size());
			}
			std::printf("logic.conquest messages %s %s: %zu MessageEntityData, %zu SendMessage edges = %zu "
						"OnTriggeredByMatchingTeam + %zu OnTriggerOnlyForSpecifiedTeam + %zu Delay.Out\n",
					c.level, c.mode, feed.entities().size(), edges, c.matching, c.specified, c.delay);
		}
	}
}
