#include <doctest/doctest.h>

#include "bf3/ai/vehicle/car_control.h"
#include "bf3/core/math.h"
#include "bf3/host/bot_fill.h"
#include "bf3/host/game_server.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/server_view.h"
#include "bf3/host/tdm_brain.h"
#include "bf3/host/tdm_rules.h"
#include "bf3/sim/logic/conquest_data.h"
#include "bf3/sim/logic/round_natives.h"
#include "bf3/sim/vehicles/vehicle_armament.h"

#include "tdm_fixture.h"
#include "test_support.h"
#include "vehicles/server_vehicles.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using namespace bf3;
namespace tt = bf3::test::tdm;

namespace {

constexpr float kDriveSeconds = 300.0f;
constexpr float kStillMetresPerSecond = 0.5f;
constexpr float kTrackedMinMoveMetres = 25.0f;
constexpr float kStillRadiusMetres = 4.0f;
// WHY: each exit follows a walk to a seat and a ride; more than three in a minute is a bot getting in and out in place.
constexpr uint32_t kMostExitsPerBotMinute = 3;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotNavigation.cpp @c47317b (checkProgress: a vehicle that stays within
// 4 m for 20 s makes no progress).
constexpr float kProgressWindowSeconds = 20.0f;
// WHY: one progress window marks a hull that cannot get on stuck and a second lets BBChange get its driver out.
constexpr float kMostStaySeconds = 2.0f * kProgressWindowSeconds;
// STAND-IN: a hull shuffling in place reverses about once a second at most, so one reversal per second of the stay
// bound. Settle: the reversals of a retail bot hull boxed in by vehicles.
constexpr uint32_t kMostReversalsInPlace = uint32_t(kMostStaySeconds);
// STAND-IN: two drivers, each turning up to the move-to bound in both progress radii a stay can overlap and once more
// to be marked stuck, and the turn between them. Settle: the turns of a retail bot hull boxed in by vehicles.
constexpr uint32_t kMostAlternationsInPlace = 2u * (2u * ai::kMostDirectionTurnsInPlace + 1u) + 1u;

struct Drive {
	size_t vehicle = 0;
	uint8_t driver = net::kNoVehicleOccupant;
	sim::Tick start = 0;
	sim::Tick end = 0;
	sim::Vec3 from{};
	sim::Vec3 last{};
	int start_area = -1;
	float moved_m = 0.0f;
	float path_m = 0.0f;
	sim::Tick reached = 0;
	uint32_t still_ticks = 0;
	bool seat_hop = false;
	int mode = 0;
	uint32_t reversals = 0;
	int travel = 0;
	uint32_t travel_reversals = 0;
	uint32_t stay_reversals = 0;
	uint32_t most_stay_reversals = 0;
	uint32_t stay_alternations = 0;
	uint32_t most_stay_alternations = 0;
	sim::Vec3 anchor{};
	sim::Tick anchored = 0;
	uint32_t longest_wanting_still = 0;
};

struct HullStay {
	sim::Vec3 anchor{};
	bool anchored = false;
	uint32_t wanting_ticks = 0;
	uint32_t alternations = 0;
	uint32_t reversals = 0;
	int mode = 0;
	int travel = 0;
	uint32_t drives = 0;
	uint8_t last_driver = net::kNoVehicleOccupant;
};

struct HullWorst {
	size_t vehicle = 0;
	uint32_t wanting_ticks = 0;
	uint32_t alternations = 0;
	uint32_t reversals = 0;
	uint32_t drives = 0;
	sim::Tick at = 0;
};

struct KindDrive {
	std::string blueprint;
	bool tracked = false;
	uint32_t drives = 0;
	uint32_t seat_hops = 0;
	uint32_t reached = 0;
	float moved_m = 0.0f;
	float driven_moved_m = 0.0f;
	float path_m = 0.0f;
	double reach_s = 0.0;
	uint32_t still_ticks = 0;
};

struct DriveRun {
	std::string error;
	std::vector<Drive> drives;
	std::vector<KindDrive> kinds;
	sim::Tick in_round = 0;
	sim::Tick last_tick = 0;
	uint64_t drive_ticks = 0;
	uint64_t tank_reset_entries = 0;
	uint64_t car_reset_entries = 0;
	uint64_t tank_move_entries = 0;
	uint64_t car_move_entries = 0;
	uint64_t stuck_marks = 0;
	uint64_t get_outs = 0;
	uint32_t exits = 0;
	uint32_t exits_at_flag = 0;
	uint32_t exits_at_reached_flag = 0;
	uint64_t patrol_spots = 0;
	uint64_t patrol_redraws = 0;
	uint64_t defend_windows = 0;
	uint64_t window_orders = 0;
	uint64_t window_spots = 0;
	uint64_t outside_spots = 0;
	uint64_t avoid_get_outs = 0;
	uint64_t armed_driver_checks = 0;
	uint64_t side_owns_checks = 0;
	uint64_t side_owns_keeps = 0;
	uint64_t change_checks = 0;
	uint64_t enemy_known_checks = 0;
	uint64_t enemy_armour_checks = 0;
	std::vector<std::vector<sim::Tick>> exit_ticks;
	std::vector<HullStay> stays;
	HullWorst longest_stay;
	HullWorst most_alternations;
	HullWorst most_reversals;
};

void keep_worst(HullWorst &r_worst, const HullWorst &p_now, uint32_t HullWorst::*p_field) {
	if (p_now.*p_field > r_worst.*p_field) {
		r_worst = p_now;
	}
}

struct DriveWants final : host::TdmBotObserver {
	std::array<sim::Tick, 256> tick{};
	std::array<bool, 256> wants{};
	std::array<int8_t, 256> mode{};

	void drove(sim::Tick p_tick, uint8_t p_bot, bool p_wants_move, int8_t p_mode) override {
		tick[p_bot] = p_tick;
		wants[p_bot] = p_wants_move;
		mode[p_bot] = p_mode;
	}
};

uint32_t most_exits_in_a_minute(const DriveRun &p_run, uint8_t &r_slot) {
	const sim::Tick minute = sim::seconds_to_ticks(60.0f);
	uint32_t most = 0;
	for (size_t slot = 0; slot < p_run.exit_ticks.size(); ++slot) {
		const std::vector<sim::Tick> &ticks = p_run.exit_ticks[slot];
		size_t first = 0;
		for (size_t last = 0; last < ticks.size(); ++last) {
			while (ticks[last] - ticks[first] >= minute) {
				++first;
			}
			if (uint32_t(last - first + 1) > most) {
				most = uint32_t(last - first + 1);
				r_slot = uint8_t(slot);
			}
		}
	}
	return most;
}

int flag_at(const sim::logic::ConquestParams &p_conquest, const sim::Vec3 &p_at) {
	for (size_t i = 0; i < p_conquest.points.size(); ++i) {
		const sim::logic::CapturePointParams &p = p_conquest.points[i].params;
		if (p.type != sim::logic::CapturableType::UnableToChangeTeam && sim::logic::capture_point_contains(p, p_at)) {
			return int(i);
		}
	}
	return -1;
}

DriveRun run_drives(const tt::TdmLevel &p_level, uint64_t p_seed) {
	DriveRun out;
	const host::LevelVehicles &level = *p_level.shared->vehicles;
	const sim::logic::ConquestParams &conquest = *p_level.shared->logic_natives->conquest;
	for (const host::LevelVehicleKind &kind : level.kinds) {
		KindDrive k;
		k.blueprint = kind.blueprint;
		k.tracked = kind.model != nullptr && host::land_tracked(*kind.model);
		out.kinds.push_back(k);
	}
	auto stats = std::make_shared<host::TdmBotStats>();
	tt::TdmRunConfig c;
	c.seed = p_seed;
	c.bots = 32;
	c.peer = false;
	c.rules.mode = host::MatchRulesConfig::Mode::Tdm;
	c.rules.deploy_screen = false;
	c.rules.revive = true;
	c.rules.preround_override_s = 0.0f;
	c.rules.max_players = 32;
	c.max_ticks = sim::seconds_to_ticks(tt::latest_initial_delay(level) + kDriveSeconds) + 4u * sim::kSimHz;
	c.until = [&](sim::Tick p_tick) {
		return out.in_round != 0 && p_tick >= out.in_round + sim::seconds_to_ticks(kDriveSeconds);
	};
	c.after_round_ticks = 0;
	c.hashes = false;
	auto wants = std::make_shared<DriveWants>();
	c.configure_bots = [&](host::TdmBotConfig &r_bots) {
		r_bots.stats = stats;
		r_bots.observer = wants;
	};
	std::vector<std::optional<size_t>> open;
	std::vector<std::array<uint8_t, net::kMaxVehicleSeats>> seated;
	std::vector<std::array<int, net::kMaxVehicleSeats>> boarded;
	c.on_tick = [&](sim::Tick p_tick, host::GameServer &r_server, tt::ScriptedPeer *) {
		const host::ServerView &view = r_server.view();
		if (out.in_round == 0 && view.phase() == net::MatchPhase::InRound) {
			out.in_round = p_tick;
		}
		const host::ServerVehicles *live = view.server_vehicles();
		if (live == nullptr || out.in_round == 0) {
			return;
		}
		out.last_tick = p_tick;
		open.resize(live->vehicles().size());
		seated.resize(live->vehicles().size());
		boarded.resize(live->vehicles().size());
		for (size_t v = 0; v < live->vehicles().size(); ++v) {
			const host::ServerVehicle &vehicle = live->vehicles()[v];
			const sim::VehicleState state = live->world()->state(sim::VehicleSlot(v));
			const sim::Vec3 at = state.body.com_position;
			for (size_t s = 0; s < seated[v].size(); ++s) {
				const uint8_t was = seated[v][s];
				const uint8_t now = vehicle.live ? vehicle.occupants[s] : net::kNoVehicleOccupant;
				if (was != 0 && was - 1u != now && vehicle.live && view.bot(uint8_t(was - 1u)) &&
						view.alive(uint8_t(was - 1u)) && !live->seated(size_t(was - 1u))) {
					const int area = flag_at(conquest, at);
					out.exit_ticks.resize(std::max(out.exit_ticks.size(), size_t(was)));
					out.exit_ticks[was - 1u].push_back(p_tick);
					++out.exits;
					out.exits_at_flag += area >= 0 ? 1u : 0u;
					out.exits_at_reached_flag += area >= 0 && area != boarded[v][s] ? 1u : 0u;
				}
				if (now != net::kNoVehicleOccupant && was - 1u != now) {
					boarded[v][s] = flag_at(conquest, at);
				}
				seated[v][s] = now != net::kNoVehicleOccupant ? uint8_t(now + 1u) : 0u;
			}
			out.stays.resize(live->vehicles().size());
			HullStay &hull = out.stays[v];
			if (!vehicle.live || !hull.anchored ||
					core::vec::horizontal_distance(hull.anchor, at) > kStillRadiusMetres) {
				hull = HullStay{};
				hull.anchor = at;
				hull.anchored = vehicle.live;
			}
			const uint8_t driver = vehicle.live ? vehicle.occupants[0] : net::kNoVehicleOccupant;
			const bool bot_driver = driver != net::kNoVehicleOccupant && view.bot(driver);
			if (open[v] && (!bot_driver || out.drives[*open[v]].driver != driver)) {
				Drive &ended = out.drives[*open[v]];
				ended.end = p_tick;
				const std::optional<host::VehicleSeat> now_in = live->seat_of(ended.driver);
				ended.seat_hop = now_in && now_in->vehicle == v && now_in->seat != 0;
				open[v].reset();
			}
			if (!bot_driver) {
				continue;
			}
			if (!open[v]) {
				Drive d;
				d.vehicle = v;
				d.driver = driver;
				d.start = p_tick;
				d.from = at;
				d.last = at;
				d.start_area = flag_at(conquest, at);
				open[v] = out.drives.size();
				out.drives.push_back(d);
			}
			Drive &d = out.drives[*open[v]];
			d.path_m += core::vec::horizontal_distance(d.last, at);
			d.last = at;
			d.moved_m = std::max(d.moved_m, core::vec::horizontal_distance(d.from, at));
			const int area = flag_at(conquest, at);
			if (d.reached == 0 && area >= 0 && area != d.start_area) {
				d.reached = p_tick;
			}
			const float speed = std::hypot(state.body.linear_velocity[0], state.body.linear_velocity[2]);
			if (area < 0 && speed < kStillMetresPerSecond) {
				++d.still_ticks;
			}
			const bool fresh = wants->tick[driver] + 1u >= p_tick;
			const int mode = fresh ? wants->mode[driver] : 0;
			const uint32_t alternated = mode != 0 && d.mode != 0 && mode != d.mode ? 1u : 0u;
			d.reversals += alternated;
			d.mode = mode != 0 ? mode : d.mode;
			const float along = core::vec::dot(
					state.body.linear_velocity, sim::vehicles::hull_transform(state.body.rotation, at).forward);
			const int travel = along > kStillMetresPerSecond ? 1 : (-kStillMetresPerSecond > along ? -1 : 0);
			const uint32_t reversed = travel != 0 && d.travel != 0 && travel != d.travel ? 1u : 0u;
			d.travel_reversals += reversed;
			d.travel = travel != 0 ? travel : d.travel;
			if (!(fresh && wants->wants[driver]) || core::vec::horizontal_distance(d.anchor, at) > kStillRadiusMetres) {
				d.anchor = at;
				d.anchored = p_tick;
				d.stay_reversals = 0;
				d.stay_alternations = 0;
			}
			d.stay_reversals += reversed;
			d.most_stay_reversals = std::max(d.most_stay_reversals, d.stay_reversals);
			d.stay_alternations += alternated;
			d.most_stay_alternations = std::max(d.most_stay_alternations, d.stay_alternations);
			d.longest_wanting_still = std::max(d.longest_wanting_still, uint32_t(p_tick - d.anchored));
			if (fresh && wants->wants[driver]) {
				++hull.wanting_ticks;
				hull.alternations += mode != 0 && hull.mode != 0 && mode != hull.mode ? 1u : 0u;
				hull.mode = mode != 0 ? mode : hull.mode;
				hull.reversals += travel != 0 && hull.travel != 0 && travel != hull.travel ? 1u : 0u;
				hull.travel = travel != 0 ? travel : hull.travel;
				if (hull.last_driver != driver) {
					++hull.drives;
					hull.last_driver = driver;
				}
				const HullWorst now{ v, hull.wanting_ticks, hull.alternations, hull.reversals, hull.drives, p_tick };
				keep_worst(out.longest_stay, now, &HullWorst::wanting_ticks);
				keep_worst(out.most_alternations, now, &HullWorst::alternations);
				keep_worst(out.most_reversals, now, &HullWorst::reversals);
			}
		}
	};
	core::Result<tt::TdmRunResult> r = tt::run_tdm(p_level, c);
	if (!r) {
		out.error = r.error().message;
	}
	out.drive_ticks = stats->vehicle_drive_ticks.load();
	out.tank_reset_entries = stats->vehicle_tank_reset_entries.load();
	out.car_reset_entries = stats->vehicle_car_reset_entries.load();
	out.tank_move_entries = stats->vehicle_tank_move_entries.load();
	out.car_move_entries = stats->vehicle_car_move_entries.load();
	out.stuck_marks = stats->vehicle_stuck_marks.load();
	out.get_outs = stats->vehicle_get_outs.load();
	out.patrol_spots = stats->squad_patrol_spots.load();
	out.patrol_redraws = stats->squad_patrol_redraws.load();
	out.avoid_get_outs = stats->vehicle_avoid_get_outs.load();
	out.defend_windows = stats->squad_defend_windows.load();
	out.window_orders = stats->squad_window_orders.load();
	out.window_spots = stats->squad_window_spots.load();
	out.outside_spots = stats->squad_outside_spots.load();
	out.armed_driver_checks = stats->vehicle_armed_driver_checks.load();
	out.side_owns_checks = stats->vehicle_side_owns_checks.load();
	out.side_owns_keeps = stats->vehicle_side_owns_keeps.load();
	out.change_checks = stats->vehicle_change_checks.load();
	out.enemy_known_checks = stats->vehicle_enemy_known_checks.load();
	out.enemy_armour_checks = stats->vehicle_enemy_armour_checks.load();
	for (const Drive &d : out.drives) {
		KindDrive &k = out.kinds[level.spawners[d.vehicle].kind];
		++k.drives;
		k.moved_m = std::max(k.moved_m, d.moved_m);
		if (d.seat_hop) {
			++k.seat_hops;
		} else {
			k.driven_moved_m = std::max(k.driven_moved_m, d.moved_m);
		}
		k.path_m += d.path_m;
		k.still_ticks += d.still_ticks;
		if (d.reached != 0) {
			++k.reached;
			k.reach_s += double(d.reached - d.start) * double(sim::kTickSeconds);
		}
	}
	return out;
}

void report(const char *p_row, const DriveRun &p_run, uint64_t p_seed) {
	uint32_t reached = 0;
	for (const Drive &d : p_run.drives) {
		reached += d.reached != 0 ? 1u : 0u;
	}
	for (const KindDrive &k : p_run.kinds) {
		if (k.drives == 0) {
			continue;
		}
		std::printf("%s: seed %llu: %s%s: %u bot drives (%u ended by the driver changing seats), %u reached a capture "
					"point (mean %.1f s), farthest %.1f m from its start (%.1f m on a drive not ended so), %.1f m "
					"driven in "
					"all, %u still ticks outside a capture point\n",
				p_row, (unsigned long long)p_seed, k.blueprint.c_str(), k.tracked ? " (tracked)" : "", k.drives,
				k.seat_hops, k.reached, k.reached != 0 ? k.reach_s / double(k.reached) : -1.0, double(k.moved_m),
				double(k.driven_moved_m), double(k.path_m), k.still_ticks);
	}
	std::printf(
			"%s: seed %llu: %zu bot drives, %u reached a capture point; %llu driving ticks, %llu stuck-mark ticks, "
			"%llu get-outs; %u bot exits to foot, %u inside a capture point, %u inside one other than where the bot "
			"got in; %llu defend spots drawn, %llu drawn again in the same held area; %llu drive resets through the "
			"Car interpreter's EntryCarResetControls and %llu through the Tank one's EntryTankResetControls, %llu "
			"steering ticks through the Car interpreter's EntryCarMoveTo and %llu through the Tank one's "
			"EntryTankMoveTo\n",
			p_row, (unsigned long long)p_seed, p_run.drives.size(), reached, (unsigned long long)p_run.drive_ticks,
			(unsigned long long)p_run.stuck_marks, (unsigned long long)p_run.get_outs, p_run.exits, p_run.exits_at_flag,
			p_run.exits_at_reached_flag, (unsigned long long)p_run.patrol_spots,
			(unsigned long long)p_run.patrol_redraws, (unsigned long long)p_run.car_reset_entries,
			(unsigned long long)p_run.tank_reset_entries, (unsigned long long)p_run.car_move_entries,
			(unsigned long long)p_run.tank_move_entries);
	for (const Drive &d : p_run.drives) {
		std::printf("%s: seed %llu: drive of vehicle %zu by slot %u, ticks %u-%u: %u forward/reverse alternations, "
					"%u travel reversals, longest %.1f s within 4 m with a goal, at most %u travel reversals and %u "
					"alternations there, %.1f m from its start\n",
				p_row, (unsigned long long)p_seed, d.vehicle, unsigned(d.driver), d.start, d.end, d.reversals,
				d.travel_reversals, double(d.longest_wanting_still) * double(sim::kTickSeconds), d.most_stay_reversals,
				d.most_stay_alternations, double(d.moved_m));
	}
	for (const HullWorst *w : { &p_run.longest_stay, &p_run.most_alternations, &p_run.most_reversals }) {
		std::printf("%s: seed %llu: hull stay of vehicle %zu to tick %u over %u drives: %.1f s within 4 m with a goal, "
					"%u forward/reverse alternations, %u travel reversals\n",
				p_row, (unsigned long long)p_seed, w->vehicle, w->at, w->drives,
				double(w->wanting_ticks) * double(sim::kTickSeconds), w->alternations, w->reversals);
	}
	uint8_t slot = 0;
	const uint32_t most = most_exits_in_a_minute(p_run, slot);
	std::printf("%s: seed %llu: %llu get-outs by the avoid test at the squad's flag; at most %u exits to foot by one "
				"bot (slot %u) within a minute\n",
			p_row, (unsigned long long)p_seed, (unsigned long long)p_run.avoid_get_outs, most, unsigned(slot));
	std::printf(
			"%s: seed %llu: %llu defend windows (a squad defending its held area while the enemy holds no takeable "
			"point), %llu orders by a member inside the held area during one, %llu of them a spot in that area; %llu "
			"defend spots drawn outside one\n",
			p_row, (unsigned long long)p_seed, (unsigned long long)p_run.defend_windows,
			(unsigned long long)p_run.window_orders, (unsigned long long)p_run.window_spots,
			(unsigned long long)p_run.outside_spots);
	std::printf("%s: seed %llu: %llu evaluations of a bot driving an armed vehicle, side_owns_control_points true in "
				"%llu; %llu of them kept the driver seated where the avoid test would have sent him out\n",
			p_row, (unsigned long long)p_seed, (unsigned long long)p_run.armed_driver_checks,
			(unsigned long long)p_run.side_owns_checks, (unsigned long long)p_run.side_owns_keeps);
	std::printf("%s: seed %llu: %llu vehicle-change evaluations, %llu with an enemy known to the bot's SAI, %llu with "
				"a known enemy in a vehicle\n",
			p_row, (unsigned long long)p_seed, (unsigned long long)p_run.change_checks,
			(unsigned long long)p_run.enemy_known_checks, (unsigned long long)p_run.enemy_armour_checks);
}

void check_drives(const char *p_row, tt::TdmLevel *p_level, uint64_t p_seed, uint32_t p_least_reached) {
	if (p_level == nullptr) {
		return;
	}
	REQUIRE(p_level->shared->vehicles != nullptr);
	const DriveRun run = run_drives(*p_level, p_seed);
	CHECK_MESSAGE(run.error.empty(), run.error);
	CHECK(run.in_round != 0u);
	report(p_row, run, p_seed);
	CHECK(!run.drives.empty());
	uint32_t reached_tracked = 0;
	uint32_t reached_wheeled = 0;
	for (const KindDrive &k : run.kinds) {
		(k.tracked ? reached_tracked : reached_wheeled) += k.reached;
		// WHY: a drive the driver ends by moving to another seat of his vehicle says nothing about whether the hull
		// moves.
		if (k.tracked && k.drives > k.seat_hops) {
			CHECK_MESSAGE(k.driven_moved_m > kTrackedMinMoveMetres, k.blueprint);
		}
	}
	CHECK(reached_tracked > 0u);
	CHECK(reached_wheeled > 0u);
	CHECK(reached_tracked + reached_wheeled >= p_least_reached);
	// WHY: the pin's SquadCoordinator::update drops a squad defending its held area while the enemy holds a takeable
	// point, so a defend spot is due only inside the window it leaves, to a member ordering from inside that area.
	CHECK(run.outside_spots == 0u);
	CHECK(run.window_spots == run.window_orders);
	CHECK(run.exits_at_flag > 0u);
	CHECK(run.exits_at_reached_flag > 0u);
	CHECK(run.avoid_get_outs > 0u);
	CHECK(run.car_reset_entries > 0u);
	CHECK(run.tank_reset_entries > 0u);
	CHECK(run.car_move_entries > 0u);
	CHECK(run.tank_move_entries > 0u);
	CHECK(run.enemy_known_checks > 0u);
	CHECK(run.enemy_armour_checks > 0u);
	uint8_t slot = 0;
	CHECK(most_exits_in_a_minute(run, slot) <= kMostExitsPerBotMinute);
	for (const Drive &d : run.drives) {
		const std::string which = "vehicle " + std::to_string(d.vehicle) + " by slot " + std::to_string(d.driver);
		CHECK_MESSAGE(float(double(d.longest_wanting_still) * double(sim::kTickSeconds)) <= kMostStaySeconds, which);
		CHECK_MESSAGE(d.most_stay_reversals <= kMostReversalsInPlace, which);
		CHECK_MESSAGE(d.most_stay_alternations <= kMostAlternationsInPlace, which);
	}
	const std::string longest = "vehicle " + std::to_string(run.longest_stay.vehicle);
	CHECK_MESSAGE(
			float(double(run.longest_stay.wanting_ticks) * double(sim::kTickSeconds)) <= kMostStaySeconds, longest);
	const std::string alternating = "vehicle " + std::to_string(run.most_alternations.vehicle);
	CHECK_MESSAGE(run.most_alternations.alternations <= kMostAlternationsInPlace, alternating);
	const std::string reversing = "vehicle " + std::to_string(run.most_reversals.vehicle);
	CHECK_MESSAGE(run.most_reversals.reversals <= kMostReversalsInPlace, reversing);
}
}

TEST_SUITE("host-tdm-conquest-drive") {
	TEST_CASE("conquest drive seed 1: bot-driven vehicles on Caspian Conquest Small") {
		check_drives("host.tdm.conquest_drive", tt::load_conquest_bots_level_once(), 1, 6u);
	}
	TEST_CASE("conquest drive seed 2: bot-driven vehicles on Caspian Conquest Small") {
		check_drives("host.tdm.conquest_drive", tt::load_conquest_bots_level_once(), 2, 5u);
	}
	TEST_CASE("conquest drive seed 3: bot-driven vehicles on Caspian Conquest Small") {
		check_drives("host.tdm.conquest_drive", tt::load_conquest_bots_level_once(), 3, 7u);
	}
	TEST_CASE("conquest large drive seed 1: bot-driven vehicles on Caspian Conquest Large") {
		check_drives("host.tdm.conquest_large_drive", tt::load_conquest_large_bots_level_once(), 1, 11u);
	}
	TEST_CASE("conquest large drive seed 2: bot-driven vehicles on Caspian Conquest Large") {
		check_drives("host.tdm.conquest_large_drive", tt::load_conquest_large_bots_level_once(), 2, 12u);
	}
	TEST_CASE("conquest large drive seed 3: bot-driven vehicles on Caspian Conquest Large") {
		check_drives("host.tdm.conquest_large_drive", tt::load_conquest_large_bots_level_once(), 3, 12u);
	}
}
