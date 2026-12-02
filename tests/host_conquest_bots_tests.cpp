#include <doctest/doctest.h>

#include "bf3/host/game_server.h"
#include "bf3/host/squads.h"
#include "bf3/host/tdm_brain.h"
#include "bf3/host/tdm_rules.h"
#include "bf3/sim/logic/conquest_natives.h"

#include "squad_focus_orders.h"
#include "tdm_fixture.h"
#include "tdm_strategy.h"
#include "test_support.h"
#include "vehicle_weapon_hits.h"
#include "vehicles/server_vehicles.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace bf3;
namespace tt = bf3::test::tdm;

namespace {

constexpr uint32_t kRoundTicks = 60u * 60u * 25u;
constexpr sim::Tick kHeldBeforeOrderTicks = 120;
constexpr float kSpawnMatchMetres = 3.0f;
constexpr uint32_t kMaxDefendRepeatsPerMinute = 10;
constexpr double kTicketModifier = 0.5;

using tt::load_conquest_bots_level_once;

float flat_distance(const sim::Vec3 &p_a, const sim::Vec3 &p_b) {
	return std::hypot(p_a[0] - p_b[0], p_a[2] - p_b[2]);
}

int point_of_spawn(const host::SharedLevel &p_shared, size_t p_spawn) {
	const sim::logic::ConquestParams &params = *p_shared.logic_natives->conquest;
	const uint32_t object = p_shared.spawn_spawners[p_spawn];
	for (const sim::logic::ConquestSpawnerData &spawner : params.spawners) {
		if (spawner.level_object != object) {
			continue;
		}
		for (size_t p = 0; p < params.points.size(); ++p) {
			const std::vector<uint32_t> &own = params.points[p].spawners;
			if (std::find(own.begin(), own.end(), spawner.node) != own.end()) {
				return int(p);
			}
		}
	}
	return -1;
}

uint8_t holder(const sim::logic::ConquestPointView &p_point) {
	return p_point.controlled ? p_point.team : uint8_t(0);
}

struct OrderSeen {
	sim::Tick tick = 0;
	uint8_t team = 0;
	net::SquadOrderKind kind = net::SquadOrderKind::None;
	int point = -1;
	uint8_t held_by = 0;
	bool held_long = false;
	float progress = 0.0f;
	sim::Tick held_for = 0;
};

struct ConquestRun {
	tt::TdmRunResult result;
	std::string error;
	std::array<int64_t, 3> tickets{};
	std::array<uint32_t, 3> captures{};
	uint32_t hands_changed = 0;
	uint32_t attack_ends = 0, attack_ends_untaken = 0, defend_repeats = 0;
	std::vector<OrderSeen> orders;
	uint32_t bot_spawns = 0, flag_spawns = 0, hq_spawns = 0, other_spawns = 0;
	uint64_t squad_spawns = 0;
	uint64_t runtime_faults = 0;
	uint64_t seat_fire_ticks = 0, seat_shots = 0, seat_hits = 0;
	uint64_t patrol_spots = 0;
	uint64_t patrol_redraws = 0;
	uint64_t routed_orders = 0;
	uint64_t defend_windows = 0, window_orders = 0, window_spots = 0, window_drops = 0, outside_spots = 0;
	std::array<uint64_t, 5> infantry_entries{};
	std::vector<int> area_point;
	std::vector<std::string> log;
};

ConquestRun run_conquest(const tt::TdmLevel &p_level, uint64_t p_seed) {
	ConquestRun out;
	const host::SharedLevel &shared = *p_level.shared;
	const host::BotLevel &bots = *p_level.bots;
	tt::TdmRunConfig c;
	c.seed = p_seed;
	c.bots = 32;
	c.peer = false;
	c.rules.mode = host::MatchRulesConfig::Mode::Tdm;
	c.rules.deploy_screen = false;
	c.rules.revive = true;
	c.rules.preround_override_s = 0.0f;
	c.rules.max_players = 32;
	c.rules.conquest.game_mode_counter_modifier = kTicketModifier;
	c.max_ticks = kRoundTicks;
	c.after_round_ticks = 0;
	c.hashes = false;
	std::shared_ptr<host::TdmBotStats> stats;
	auto seat_hits = std::make_shared<bf3::test::VehicleWeaponHits>();
	c.configure_server = [&](host::GameServerConfig &r_cfg) { r_cfg.gunplay.observer = seat_hits; };
	c.configure_bots = [&](host::TdmBotConfig &r_bots) {
		r_bots.tuning_cfg = OPENBF3_BOT_TUNING_CFG;
		stats = r_bots.stats;
	};
	std::vector<uint8_t> last_holder;
	std::vector<uint8_t> last_team;
	std::vector<sim::Tick> held_since;
	std::array<std::array<host::SquadOrderState, net::kMaxSquads + 1>, host::kSquadTeams + 1> orders{};
	std::array<std::array<host::SquadOrderState, net::kMaxSquads + 1>, host::kSquadTeams + 1> last_order{};
	std::array<uint32_t, 64> seen_life{};
	c.on_tick = [&](sim::Tick p_tick, host::GameServer &r_server, tt::ScriptedPeer *) {
		if (const host::ServerVehicles *vehicles = r_server.view().server_vehicles()) {
			out.seat_shots = vehicles->gunnery().stats().shots;
			out.seat_hits = seat_hits->hits();
		}
		const host::TdmRules *rules = r_server.rules();
		const sim::logic::ConquestNatives *cq = rules != nullptr ? rules->natives().conquest() : nullptr;
		if (cq == nullptr) {
			return;
		}
		const std::span<const sim::logic::ConquestPointView> points = cq->points();
		if (out.area_point.empty() && !points.empty()) {
			out.area_point = host::match_control_points(bots.areas, points);
			last_holder.assign(points.size(), 0);
			last_team.assign(points.size(), 0);
			held_since.assign(points.size(), 0);
			for (size_t i = 0; i < points.size(); ++i) {
				last_holder[i] = holder(points[i]);
				last_team[i] = last_holder[i];
			}
		}
		for (size_t i = 0; i < points.size() && i < last_holder.size(); ++i) {
			const uint8_t now = holder(points[i]);
			if (now != last_holder[i]) {
				if (now == 1 || now == 2) {
					++out.captures[now];
					out.hands_changed += last_team[i] != 0 && last_team[i] != now ? 1u : 0u;
					last_team[i] = now;
					out.log.push_back("tick " + std::to_string(p_tick) + ": point " + std::to_string(i) + " to team " +
							std::to_string(now));
				}
				if (now != 0) {
					held_since[i] = p_tick;
				}
				last_holder[i] = now;
			}
		}
		for (uint8_t team = 1; team <= host::kSquadTeams; ++team) {
			for (uint8_t q = 1; q <= net::kMaxSquads; ++q) {
				const host::SquadOrderState &o = rules->squads().order(team, q);
				host::SquadOrderState &before = orders[team][q];
				if (o.kind == before.kind && o.area == before.area) {
					continue;
				}
				if (before.kind == net::SquadOrderKind::Attack && before.area < out.area_point.size() &&
						out.area_point[before.area] >= 0) {
					++out.attack_ends;
					out.attack_ends_untaken += holder(points[size_t(out.area_point[before.area])]) != team ? 1u : 0u;
				}
				host::SquadOrderState &last = last_order[team][q];
				if (o.kind == net::SquadOrderKind::Defend && last.kind == o.kind && last.area == o.area) {
					++out.defend_repeats;
				}
				if (o.kind != net::SquadOrderKind::None) {
					last = o;
				}
				before = o;
				if (o.kind != net::SquadOrderKind::Attack && o.kind != net::SquadOrderKind::Defend) {
					continue;
				}
				OrderSeen seen;
				seen.tick = p_tick;
				seen.team = team;
				seen.kind = o.kind;
				seen.point = o.area < out.area_point.size() ? out.area_point[o.area] : -1;
				if (seen.point >= 0) {
					seen.held_by = holder(points[size_t(seen.point)]);
					seen.progress = points[size_t(seen.point)].progress;
					seen.held_for = p_tick - held_since[size_t(seen.point)];
					seen.held_long =
							seen.held_by != 0 && p_tick >= held_since[size_t(seen.point)] + kHeldBeforeOrderTicks;
				}
				out.orders.push_back(seen);
			}
		}
		const std::span<const sim::SoldierState> states = r_server.view().states();
		for (const net::PlayerRow &row : rules->players()) {
			if (!row.bot || row.slot >= seen_life.size() || row.slot >= states.size() ||
					!r_server.view().alive(row.slot) || seen_life[row.slot] == states[row.slot].life + 1u) {
				continue;
			}
			seen_life[row.slot] = states[row.slot].life + 1u;
			++out.bot_spawns;
			int spawn = -1;
			float best = kSpawnMatchMetres;
			for (size_t s = 0; s < shared.spawns.size(); ++s) {
				const float d = flat_distance(shared.spawns[s].position, states[row.slot].position);
				if (d < best) {
					best = d;
					spawn = int(s);
				}
			}
			const int point = spawn >= 0 ? point_of_spawn(shared, size_t(spawn)) : -1;
			if (point < 0 || size_t(point) >= points.size()) {
				++out.other_spawns;
			} else if (points[size_t(point)].hq) {
				++out.hq_spawns;
			} else {
				++out.flag_spawns;
			}
		}
		const sim::logic::ConquestNatives &n = *cq;
		out.tickets[1] = n.tickets(1);
		out.tickets[2] = n.tickets(2);
		out.squad_spawns = rules->stats().squad_spawns;
		out.runtime_faults = rules->stats().runtime_faults;
	};
	core::Result<tt::TdmRunResult> r = tt::run_tdm(p_level, c);
	out.seat_fire_ticks = stats != nullptr ? stats->vehicle_fire_ticks.load() : 0;
	out.patrol_spots = stats != nullptr ? stats->squad_patrol_spots.load() : 0;
	out.patrol_redraws = stats != nullptr ? stats->squad_patrol_redraws.load() : 0;
	out.routed_orders = stats != nullptr ? stats->squad_routed_orders.load() : 0;
	out.defend_windows = stats != nullptr ? stats->squad_defend_windows.load() : 0;
	out.window_orders = stats != nullptr ? stats->squad_window_orders.load() : 0;
	out.window_spots = stats != nullptr ? stats->squad_window_spots.load() : 0;
	out.window_drops = stats != nullptr ? stats->squad_window_drops.load() : 0;
	out.outside_spots = stats != nullptr ? stats->squad_outside_spots.load() : 0;
	if (stats != nullptr) {
		out.infantry_entries = { stats->infantry_move_entries.load(), stats->infantry_move_object_entries.load(),
			stats->infantry_pose_entries.load(), stats->infantry_trigger_entries.load(),
			stats->infantry_sense_entries.load() };
	}
	if (!r) {
		out.error = r.error().message;
		return out;
	}
	out.result = std::move(*r);
	return out;
}

void check_orders(const ConquestRun &p_run, uint64_t p_seed) {
	const size_t defends = size_t(std::count_if(p_run.orders.begin(), p_run.orders.end(),
			[](const OrderSeen &o) { return o.kind == net::SquadOrderKind::Defend; }));
	std::printf("host.tdm.conquest_bots: seed %llu: winner %u at tick %u, tickets US %lld RU %lld, captures US %u RU "
				"%u, flag spawns %u of %u, attack orders ended %u (%u before the flag was taken), defend orders %zu "
				"repeated %u\n",
			(unsigned long long)p_seed, unsigned(p_run.result.winner), unsigned(p_run.result.round_over_tick),
			(long long)p_run.tickets[1], (long long)p_run.tickets[2], p_run.captures[1], p_run.captures[2],
			p_run.flag_spawns, p_run.bot_spawns, p_run.attack_ends, p_run.attack_ends_untaken, defends,
			p_run.defend_repeats);
	CHECK_MESSAGE(p_run.error.empty(), p_run.error);
	CHECK(p_run.result.round_over);
	CHECK(p_run.runtime_faults == 0u);
	CHECK(p_run.attack_ends > 0u);
	CHECK(p_run.attack_ends_untaken * 3u <= p_run.attack_ends * 2u);
	CHECK(uint64_t(p_run.defend_repeats) * 60u * sim::kSimHz <=
			uint64_t(kMaxDefendRepeatsPerMinute) * p_run.result.round_over_tick);
	std::printf("host.tdm.conquest_bots: seed %llu: %llu WPMoveTo goals handed to members defending a held area, %llu "
				"of them drawn again in the same area; %llu member orders routed through the strategic areas\n",
			(unsigned long long)p_seed, (unsigned long long)p_run.patrol_spots,
			(unsigned long long)p_run.patrol_redraws, (unsigned long long)p_run.routed_orders);
	std::printf(
			"host.tdm.conquest_bots: seed %llu: %llu defend windows (a squad defending its held area while the "
			"enemy holds no takeable point), %llu orders by a member inside the held area during one, %llu of them a "
			"spot in that area, %llu spots dropped at a path check inside one, %llu defend spots drawn outside one\n",
			(unsigned long long)p_seed, (unsigned long long)p_run.defend_windows,
			(unsigned long long)p_run.window_orders, (unsigned long long)p_run.window_spots,
			(unsigned long long)p_run.window_drops, (unsigned long long)p_run.outside_spots);
	CHECK(p_run.routed_orders > 0u);
	// WHY: the pin's SquadCoordinator::update drops a squad defending its held area while the enemy holds a takeable
	// point, so a defend spot is due only inside the window it leaves, to a member ordering from inside that area.
	CHECK(p_run.outside_spots == 0u);
	CHECK(p_run.window_spots == p_run.window_orders);
	if (p_run.window_drops > 0u) {
		CHECK(p_run.patrol_redraws > 0u);
	}
}

void check_seat_fire(const ConquestRun &p_run, uint64_t p_seed) {
	std::printf(
			"host.tdm.conquest_bots: seed %llu: seated bots held a seat's trigger %llu ticks; vehicle weapons fired "
			"%llu shots and hit soldiers %llu times\n",
			(unsigned long long)p_seed, (unsigned long long)p_run.seat_fire_ticks, (unsigned long long)p_run.seat_shots,
			(unsigned long long)p_run.seat_hits);
	CHECK(p_run.seat_fire_ticks > 0u);
	CHECK(p_run.seat_shots > 0u);
	CHECK(p_run.seat_hits > 0u);
}

void check_infantry_entries(const ConquestRun &p_run, uint64_t p_seed) {
	const std::array<uint64_t, 5> &e = p_run.infantry_entries;
	std::printf("host.tdm.conquest_bots: seed %llu: the infantry plans ran EntryInfanteryMoveTo %llu, "
				"EntryInfanteryMoveToObject %llu, EntrySoldierPose %llu, EntryTrigger %llu and EntrySense %llu times\n",
			(unsigned long long)p_seed, (unsigned long long)e[0], (unsigned long long)e[1], (unsigned long long)e[2],
			(unsigned long long)e[3], (unsigned long long)e[4]);
	for (const uint64_t dispatched : e) {
		CHECK(dispatched > 0u);
	}
}

void check_seed(uint64_t p_seed) {
	tt::TdmLevel *level = load_conquest_bots_level_once();
	if (level == nullptr) {
		return;
	}
	const ConquestRun run = run_conquest(*level, p_seed);
	check_orders(run, p_seed);
	CHECK((run.result.winner == 1 || run.result.winner == 2));
	check_seat_fire(run, p_seed);
	check_infantry_entries(run, p_seed);
}
}

TEST_SUITE("host-tdm-conquest-bots-unit") {
	TEST_CASE(
			"conquest bots: a seated player is tested at his vehicle's own x and z, raised by its box's centre height "
			"(notes M-CQ1 1), not at his seat") {
		sim::logic::CapturePointParams flag;
		flag.position = { 0.0f, 0.0f, 0.0f };
		flag.capture_radius = 5.0f;
		sim::vehicles::HullBox box;
		box.centre = { 0.0f, 1.2f, -3.0f };
		const sim::Vec3 origin{ 4.0f, 0.5f, 0.0f };
		const sim::Vec3 point = host::vehicle_capture_point(origin, box);
		CHECK(point[0] == 4.0f);
		CHECK(point[1] == doctest::Approx(1.7f));
		CHECK(point[2] == 0.0f);
		const sim::Vec3 rear_seat{ 4.0f, 1.7f, -3.5f };
		CHECK_FALSE(sim::logic::capture_point_contains(flag, rear_seat));
		CHECK(sim::logic::capture_point_contains(flag, point));
	}
	TEST_CASE("conquest bots: a capture point's owner and take-over counter for the bots' strategic areas") {
		sim::logic::ConquestPointView held;
		held.team = 2;
		held.controlled = true;
		held.progress = sim::logic::kFlagTop;
		const host::ControlPointState full = host::control_point_state(held);
		CHECK(full.owner == 2);
		CHECK(full.take_over == doctest::Approx(1.0f));
		held.team = 1;
		held.progress = 45.0f;
		const host::ControlPointState pulled = host::control_point_state(held);
		CHECK(pulled.owner == 1);
		CHECK(pulled.take_over == doctest::Approx(0.45f));
		sim::logic::ConquestPointView rising;
		rising.team = 2;
		rising.controlled = false;
		rising.progress = 60.0f;
		const host::ControlPointState neutral = host::control_point_state(rising);
		CHECK(neutral.owner == 0);
		CHECK(neutral.take_over == doctest::Approx(1.0f));
	}
	TEST_CASE("conquest bots: flag and HQ areas find the capture point placed by their objective's level object, "
			  "wherever it stands; TDM areas and unplaced objectives none") {
		std::vector<host::BotStrategicArea> areas(5);
		areas[0].kind = host::BotStrategicArea::Kind::Flag;
		areas[0].level_object = 40;
		areas[0].centre = { 0.0f, 5.0f, 0.0f };
		areas[1].kind = host::BotStrategicArea::Kind::Hq;
		areas[1].level_object = 7;
		areas[1].centre = { 100.0f, 0.0f, 0.0f };
		areas[2].kind = host::BotStrategicArea::Kind::TdmCluster;
		areas[2].level_object = 12;
		areas[2].centre = { 20.0f, 0.0f, 20.0f };
		areas[3].kind = host::BotStrategicArea::Kind::Flag;
		areas[3].level_object = 12;
		areas[3].centre = { 500.0f, 0.0f, 500.0f };
		areas[4].kind = host::BotStrategicArea::Kind::Flag;
		areas[4].level_object = 99;
		areas[4].centre = { 101.0f, 0.0f, 0.0f };
		std::vector<sim::logic::ConquestPointView> points(4);
		points[0].hq = true;
		points[0].level_object = 7;
		points[0].position = { 101.0f, 0.0f, 0.0f };
		points[1].level_object = 40;
		points[1].position = { 2.0f, 30.0f, 1.0f };
		points[2].level_object = 12;
		points[2].position = { 20.0f, 0.0f, 20.0f };
		points[3].position = { 0.0f, 5.0f, 0.0f };
		const std::vector<int> matched = host::match_control_points(areas, points);
		REQUIRE(matched.size() == areas.size());
		CHECK(matched[0] == 1);
		CHECK(matched[1] == 0);
		CHECK(matched[2] == -1);
		CHECK(matched[3] == 2);
		CHECK(matched[4] == -1);
		CHECK(host::match_control_points(areas, {}) == std::vector<int>(areas.size(), -1));
	}
}

TEST_SUITE("host-tdm-conquest-bots") {
	TEST_CASE("conquest bots: MP_007 ConquestSmall0 with 32 bots: squads attack the flags their team does not hold and "
			  "defend the ones it holds, flags change hands, bots spawn on flags and on squad mates, a team wins on "
			  "tickets") {
		tt::TdmLevel *level = load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		REQUIRE(level->bots != nullptr);
		REQUIRE(level->shared->logic_natives != nullptr);
		REQUIRE(level->shared->logic_natives->conquest != nullptr);
		const ConquestRun run = run_conquest(*level, 1);
		check_orders(run, 1);
		check_seat_fire(run, 1);
		check_infantry_entries(run, 1);
		REQUIRE_MESSAGE(run.error.empty(), run.error);
		std::vector<int> paired;
		for (size_t i = 0; i < level->bots->areas.size(); ++i) {
			const host::BotStrategicArea::Kind kind = level->bots->areas[i].kind;
			if (kind == host::BotStrategicArea::Kind::Flag || kind == host::BotStrategicArea::Kind::Hq) {
				CHECK_MESSAGE(i < run.area_point.size(), "area ", i, " has no capture point");
				if (i < run.area_point.size()) {
					CHECK_MESSAGE(run.area_point[i] >= 0, "area ", i, " has no capture point");
					paired.push_back(run.area_point[i]);
				}
			}
		}
		std::sort(paired.begin(), paired.end());
		CHECK(std::adjacent_find(paired.begin(), paired.end()) == paired.end());
		CHECK(paired.size() == level->shared->logic_natives->conquest->points.size());
		for (const std::string &line : run.log) {
			std::printf("host.tdm.conquest_bots: %s\n", line.c_str());
		}
		uint32_t attack = 0, defend = 0, attack_held = 0, defend_held = 0, defend_other = 0;
		for (const OrderSeen &o : run.orders) {
			if (o.kind == net::SquadOrderKind::Attack) {
				++attack;
				attack_held += o.held_long && o.held_by == o.team ? 1u : 0u;
				if (o.held_long && o.held_by == o.team) {
					std::printf(
							"host.tdm.conquest_bots: tick %u team %u attack on point %d held %u ticks, progress %.1f\n",
							unsigned(o.tick), unsigned(o.team), o.point, unsigned(o.held_for), o.progress);
				}
			} else {
				++defend;
				defend_held += o.held_by == o.team ? 1u : 0u;
				defend_other += o.held_long && o.held_by != o.team ? 1u : 0u;
			}
		}
		std::string mapping;
		for (const int p : run.area_point) {
			mapping += " " + std::to_string(p);
		}
		std::printf(
				"host.tdm.conquest_bots: areas to points%s; round over %d at tick %u, winner %u; tickets US %lld RU "
				"%lld; captures US %u RU %u, %u from the other team; orders attack %u (on a flag the team held %u), "
				"defend %u (on a held "
				"flag %u, on another %u); bot spawns %u: HQ %u, flag %u, other %u; squad spawns %llu; kills %d / %d; "
				"runtime faults %llu; attack orders ended %u, %u before the flag was taken; defend orders repeated "
				"%u; %.1f s\n",
				mapping.c_str(), int(run.result.round_over), unsigned(run.result.round_over_tick),
				unsigned(run.result.winner), (long long)run.tickets[1], (long long)run.tickets[2], run.captures[1],
				run.captures[2], run.hands_changed, attack, attack_held, defend, defend_held, defend_other,
				run.bot_spawns, run.hq_spawns, run.flag_spawns, run.other_spawns, (unsigned long long)run.squad_spawns,
				run.result.kills[1], run.result.kills[2], (unsigned long long)run.runtime_faults, run.attack_ends,
				run.attack_ends_untaken, run.defend_repeats, run.result.seconds_run);
		CHECK(run.result.failure.empty());
		CHECK(run.result.round_over);
		CHECK((run.result.winner == 1 || run.result.winner == 2));
		if (run.result.winner == 1 || run.result.winner == 2) {
			CHECK(run.tickets[run.result.winner] > 0);
			CHECK(run.tickets[3 - run.result.winner] == 0);
		}
		CHECK(run.captures[1] > 0u);
		CHECK(run.captures[2] > 0u);
		CHECK(run.hands_changed > 0u);
		CHECK(attack > 0u);
		CHECK(attack_held == 0u);
		CHECK(defend_held > 0u);
		CHECK(defend_other == 0u);
		CHECK(run.flag_spawns > 0u);
		CHECK(run.squad_spawns > 0u);
		CHECK(run.runtime_faults == 0u);
	}
	TEST_CASE("conquest bots: seed 2: attack orders last until the flag is taken, defence is not re-sent while the "
			  "enemy holds a takeable flag, a team wins on tickets") {
		check_seed(2);
	}
	TEST_CASE("conquest bots: seed 3: attack orders last until the flag is taken, defence is not re-sent while the "
			  "enemy holds a takeable flag, a team wins on tickets") {
		check_seed(3);
	}
	TEST_CASE("host-tdm-conquest-bots: install unchanged") {
		tt::TdmLevel *level = load_conquest_bots_level_once();
		if (level != nullptr) {
			tt::check_install_unchanged(*level);
		}
	}
}

TEST_SUITE("host-tdm-conquest-orders") {
	TEST_CASE(
			"conquest squad orders (notes R13-SO-a B): a squad's order on a flag is kept per flag under its team and "
			"squad, a new one replaces it, a base takes none, every drained order reaches the squad's AI (a member's "
			"as a leader's), and a bot leader's accepted order is his order on its flag; a player's FocusPointRequest "
			"writes it") {
		tt::TdmLevel *level = load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		tt::TdmRunConfig c;
		c.seed = 1;
		c.bots = 31;
		c.peer = true;
		c.rules.mode = host::MatchRulesConfig::Mode::Tdm;
		c.rules.deploy_screen = false;
		c.rules.preround_override_s = 0.0f;
		c.rules.max_players = 32;
		c.max_ticks = 600;
		c.after_round_ticks = 0;
		c.hashes = false;
		std::shared_ptr<host::TdmBotStats> stats;
		c.configure_bots = [&](host::TdmBotConfig &r_bots) {
			r_bots.tuning_cfg = OPENBF3_BOT_TUNING_CFG;
			stats = r_bots.stats;
		};
		struct Seen {
			int flag_a = -1, flag_b = -1, base = -1;
			uint8_t team = 0, squad = 0, leader = 0, member = 0;
			bool base_taken = true, first_kept = false, replaced = false, member_kept = false;
			uint64_t events_before = 0, drained_before = 0, member_serial = 0, forwarded = 0, drained_count = 0;
			bool member_checked = false;
			bool bot_issued = false;
			int peer_slot = -1, peer_flag = -1;
			uint8_t peer_team = 0, peer_squad = 0;
			bool peer_sent = false, peer_kept = false, peer_base_taken = true;
		} seen;
		c.on_tick = [&](sim::Tick p_tick, host::GameServer &r_server, tt::ScriptedPeer *p_peer) {
			host::TdmRules *rules = r_server.rules();
			const sim::logic::ConquestNatives *cq = rules != nullptr ? rules->natives().conquest() : nullptr;
			if (cq == nullptr || rules->phase() != net::MatchPhase::InRound || stats == nullptr) {
				return;
			}
			const std::span<const sim::logic::ConquestPointView> points = cq->points();
			if (p_peer != nullptr && p_peer->slot() >= 0 && seen.flag_b >= 0 && !seen.peer_kept) {
				const uint8_t slot = uint8_t(p_peer->slot());
				if (!seen.peer_sent) {
					seen.peer_slot = slot;
					seen.peer_team = rules->team_of(slot);
					seen.peer_squad = rules->squads().squad_of(slot);
					seen.peer_flag = seen.flag_b;
					r_server.on_receive(p_peer->peer(), net::kChannelReliable,
							net::encode_focus_point_request({ uint16_t(seen.base) }));
					seen.peer_base_taken = rules->focus_orders().issuer(uint32_t(seen.base), seen.peer_team,
												   seen.peer_squad) == std::optional<uint8_t>(slot);
					r_server.on_receive(p_peer->peer(), net::kChannelReliable,
							net::encode_focus_point_request({ uint16_t(seen.peer_flag) }));
					seen.peer_sent = true;
				}
				seen.peer_kept = rules->focus_orders().issuer(uint32_t(seen.peer_flag), seen.peer_team,
										 seen.peer_squad) == std::optional<uint8_t>(slot);
			}
			if (seen.squad == 0) {
				for (size_t i = 0; i < points.size(); ++i) {
					int &slot = points[i].hq ? seen.base : seen.flag_a < 0 ? seen.flag_a : seen.flag_b;
					slot = slot < 0 ? int(i) : slot;
				}
				const std::span<const uint8_t> members = rules->squads().members(1, 1);
				if (members.size() < 2 || seen.flag_b < 0 || seen.base < 0) {
					return;
				}
				seen.team = 1;
				seen.squad = 1;
				seen.leader = members[0];
				seen.member = members[1];
				seen.events_before = stats->squad_focus_orders.load();
				seen.drained_before = stats->squad_focus_serial.load();
				seen.base_taken = r_server.request_focus_order(seen.leader, uint32_t(seen.base));
				REQUIRE(r_server.request_focus_order(seen.leader, uint32_t(seen.flag_a)));
				return;
			}
			const host::SquadFocusOrders &orders = rules->focus_orders();
			for (uint8_t team = 1; team <= host::kSquadTeams; ++team) {
				for (uint8_t q = 1; q <= net::kMaxSquads; ++q) {
					seen.bot_issued =
							seen.bot_issued || ((team != seen.team || q != seen.squad) && orders.marker_of(team, q));
				}
			}
			if (!seen.first_kept) {
				seen.first_kept = orders.issuer(uint32_t(seen.flag_a), seen.team, seen.squad) ==
						std::optional<uint8_t>(seen.leader);
				REQUIRE(r_server.request_focus_order(seen.leader, uint32_t(seen.flag_b)));
				return;
			}
			if (!seen.replaced) {
				seen.replaced = !orders.issuer(uint32_t(seen.flag_a), seen.team, seen.squad).has_value() &&
						orders.issuer(uint32_t(seen.flag_b), seen.team, seen.squad) ==
								std::optional<uint8_t>(seen.leader);
				REQUIRE(r_server.request_focus_order(seen.member, uint32_t(seen.flag_a)));
				REQUIRE(orders.last().has_value());
				seen.member_serial = orders.last()->serial;
				seen.member_kept = orders.issuer(uint32_t(seen.flag_a), seen.team, seen.squad) ==
						std::optional<uint8_t>(seen.member);
				return;
			}
			const uint64_t drained = stats->squad_focus_serial.load();
			if (!seen.member_checked && drained >= seen.member_serial) {
				seen.forwarded = stats->squad_focus_orders.load() - seen.events_before;
				seen.drained_count = orders.since(seen.drained_before).size() - orders.since(drained).size();
				seen.member_checked = true;
			}
			(void)p_tick;
		};
		core::Result<tt::TdmRunResult> r = tt::run_tdm(*level, c);
		const std::string error = r ? std::string() : r.error().message;
		REQUIRE_MESSAGE(error.empty(), error);
		std::printf(
				"host.tdm.conquest_orders: squad %u/%u leader %u member %u, flags %d and %d, base %d; %llu squad-order "
				"events for %llu drained orders\n",
				unsigned(seen.team), unsigned(seen.squad), unsigned(seen.leader), unsigned(seen.member), seen.flag_a,
				seen.flag_b, seen.base, (unsigned long long)seen.forwarded, (unsigned long long)seen.drained_count);
		REQUIRE(seen.squad != 0);
		CHECK_FALSE(seen.base_taken);
		CHECK(seen.first_kept);
		CHECK(seen.replaced);
		CHECK(seen.member_checked);
		CHECK(seen.drained_count >= 3u);
		CHECK(seen.forwarded == seen.drained_count);
		CHECK(seen.member_kept);
		std::printf("host.tdm.conquest_orders: the player in slot %d (team %u, squad %u) ordered flag %d through a "
					"FocusPointRequest\n",
				seen.peer_slot, unsigned(seen.peer_team), unsigned(seen.peer_squad), seen.peer_flag);
		REQUIRE(seen.peer_team != 0);
		CHECK(seen.peer_sent);
		CHECK_FALSE(seen.peer_base_taken);
		CHECK(seen.peer_kept);
		CHECK(seen.bot_issued);
	}
}
