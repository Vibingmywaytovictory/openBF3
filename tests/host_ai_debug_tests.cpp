#include <doctest/doctest.h>

#include "bf3/core/thread_pool.h"
#include "bf3/host/ai_debug.h"
#include "bf3/host/game_server.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/server_view.h"
#include "bf3/host/tdm_brain.h"

#include "tdm_fixture.h"
#include "test_support.h"
#include "vehicles/server_vehicles.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

using namespace bf3;
namespace tt = bf3::test::tdm;

namespace {

// WHY: two minutes of Caspian Conquest Small give the bots time to board, path and drive a few hulls.
constexpr float kRunSeconds = 120.0f;
// WHY: the on run switches the debugger off for two seconds half a minute in, as F11 does in game.
constexpr float kOffAtSeconds = 30.0f;
constexpr float kOffForSeconds = 2.0f;

struct DebugRun {
	std::string error;
	tt::TdmRunResult result;
	uint64_t stream = 0;
	uint64_t vehicles = 0;
	uint32_t snapshots = 0;
	bool found = false;
	host::AiDebugVehicle vehicle;
	host::AiDebugBot driver;
	std::string vehicle_label;
	std::string bot_label;
	std::array<uint32_t, 7> states{};
	uint32_t stuck_on_corridor = 0;
	uint32_t stuck_with_path = 0;
	std::array<uint32_t, 2> parked{};
	std::array<uint32_t, 2> parked_with_path{};
	bool stuck_found = false;
	host::AiDebugBot stuck_driver;
	std::string stuck_label;
	uint32_t duplicate_slots = 0;
	uint32_t after_toggle = 0;
	uint32_t seats_at_toggle = 0;
	double most_still_s = 0.0;
	uint32_t most_alternations = 0;
	double most_still_at_stuck_s = 0.0;
	std::array<uint32_t, 7> events{};
	std::vector<std::string> lines;
};

bool carries_path(const host::AiDriveRecord &p_d) {
	return p_d.corner_count > 0 && p_d.corner_count <= p_d.corners.size() && p_d.has_target &&
			p_d.current < p_d.corner_count && p_d.target == p_d.corners[p_d.current];
}

bool complete(const host::AiDebugBot &p_bot) {
	const host::AiDriveRecord &d = p_bot.drive;
	return d.driver && d.has_goal && d.corner_count > 0 && d.has_target && d.current < d.corner_count &&
			d.arrive_m > 0.0f && (d.state == host::AiDriveState::Driving || d.state == host::AiDriveState::Reversing) &&
			d.path_requests > 0 && p_bot.change.evaluated && !p_bot.behaviour.empty();
}

DebugRun run_debug(const tt::TdmLevel &p_level, uint64_t p_seed, bool p_debug) {
	DebugRun out;
	const auto channel = std::make_shared<host::AiDebugChannel>();
	channel->set_enabled(p_debug);
	tt::TdmRunConfig c;
	c.seed = p_seed;
	c.bots = 31;
	c.peer = true;
	c.rules.mode = host::MatchRulesConfig::Mode::Tdm;
	c.rules.deploy_screen = false;
	c.rules.revive = true;
	c.rules.preround_override_s = 0.0f;
	c.rules.max_players = 32;
	sim::Tick in_round = 0;
	c.max_ticks = sim::seconds_to_ticks(tt::latest_initial_delay(*p_level.shared->vehicles) + kRunSeconds);
	c.after_round_ticks = 0;
	c.hashes = true;
	c.record_decisions = true;
	c.configure_bots = [&](host::TdmBotConfig &r_bots) {
		if (p_debug) {
			r_bots.ai_debug = channel;
		}
	};
	tt::detail::Fnv stream;
	c.on_out = [&](const host::GameServer &, std::span<const host::OutDatagram> p_out) {
		for (const host::OutDatagram &d : p_out) {
			stream.add(d.peer);
			stream.add(d.channel);
			stream.bytes(d.bytes.data(), d.bytes.size());
		}
	};
	tt::detail::Fnv vehicles;
	host::AiDebugSnapshot snapshot;
	uint64_t seen = 0;
	c.on_tick = [&](sim::Tick p_tick, host::GameServer &r_server, tt::ScriptedPeer *) {
		const host::ServerView &view = r_server.view();
		if (in_round == 0 && view.phase() == net::MatchPhase::InRound) {
			in_round = p_tick;
		}
		if (const host::ServerVehicles *live = view.server_vehicles()) {
			for (size_t v = 0; v < live->vehicles().size(); ++v) {
				const sim::VehicleState s = live->world()->state(sim::VehicleSlot(v));
				for (int k = 0; k < 3; ++k) {
					vehicles.add(s.body.com_position[size_t(k)]);
					vehicles.add(s.body.linear_velocity[size_t(k)]);
				}
				for (const uint8_t o : live->vehicles()[v].occupants) {
					vehicles.add(o);
				}
			}
		}
		if (p_debug && in_round != 0) {
			const sim::Tick off = in_round + sim::seconds_to_ticks(kOffAtSeconds);
			if (p_tick == off) {
				channel->set_enabled(false);
			} else if (p_tick == off + sim::seconds_to_ticks(kOffForSeconds)) {
				channel->set_enabled(true);
			}
		}
		if (!p_debug || !channel->copy_snapshot(snapshot)) {
			return;
		}
		++out.snapshots;
		if (in_round != 0 && p_tick > in_round + sim::seconds_to_ticks(kOffAtSeconds + kOffForSeconds)) {
			++out.after_toggle;
		}
		for (size_t i = 1; i < snapshot.bots.size(); ++i) {
			out.duplicate_slots += snapshot.bots[i].slot <= snapshot.bots[i - 1].slot ? 1u : 0u;
		}
		for (const host::AiDebugVehicle &v : snapshot.vehicles) {
			out.most_still_s = std::max(out.most_still_s, v.still_with_goal_s);
			out.most_alternations = std::max(out.most_alternations, v.alternations);
		}
		std::vector<host::AiDebugEvent> fresh;
		seen = channel->copy_events(seen, fresh);
		for (const host::AiDebugEvent &e : fresh) {
			++out.events[size_t(e.kind)];
			const sim::Tick back_on = in_round + sim::seconds_to_ticks(kOffAtSeconds + kOffForSeconds);
			out.seats_at_toggle +=
					e.kind == host::AiDebugEventKind::Seat && e.tick >= back_on && e.tick <= back_on + 2u ? 1u : 0u;
			const host::AiDebugBot *stuck = e.kind == host::AiDebugEventKind::Stuck ? snapshot.bot(e.slot) : nullptr;
			if (const host::AiDebugVehicle *v = stuck != nullptr ? snapshot.vehicle(stuck->vehicle) : nullptr) {
				out.most_still_at_stuck_s = std::max(out.most_still_at_stuck_s, v->still_with_goal_s);
			}
			if (out.lines.size() < 40) {
				out.lines.push_back(host::ai_debug_event_line(e));
			}
		}
		for (const host::AiDebugBot &b : snapshot.bots) {
			if (!b.drive.driver) {
				continue;
			}
			++out.states[size_t(b.drive.state)];
			if (b.drive.state == host::AiDriveState::Parked) {
				++out.parked[b.drive.following ? 1 : 0];
				out.parked_with_path[b.drive.following ? 1 : 0] += carries_path(b.drive) ? 1u : 0u;
			}
			if (b.drive.state == host::AiDriveState::Stuck && b.drive.following) {
				++out.stuck_on_corridor;
				out.stuck_with_path += carries_path(b.drive) ? 1u : 0u;
				if (!out.stuck_found && carries_path(b.drive) && b.drive.has_goal && b.vehicle >= 0) {
					if (const host::AiDebugVehicle *v = snapshot.vehicle(b.vehicle)) {
						out.stuck_found = true;
						out.stuck_driver = b;
						out.stuck_label = host::ai_debug_vehicle_label(snapshot, *v);
					}
				}
			}
		}
		if (out.found) {
			return;
		}
		for (const host::AiDebugVehicle &v : snapshot.vehicles) {
			const host::AiDebugBot *driver = v.bot_driven ? snapshot.bot(v.driver) : nullptr;
			if (driver != nullptr && complete(*driver) && driver->vehicle == int(v.index) && driver->seat == 0) {
				out.found = true;
				out.vehicle = v;
				out.driver = *driver;
				out.vehicle_label = host::ai_debug_vehicle_label(snapshot, v);
				out.bot_label = host::ai_debug_bot_label(*driver);
				break;
			}
		}
	};
	c.until = [&](sim::Tick p_tick) {
		return in_round != 0 && p_tick >= in_round + sim::seconds_to_ticks(kRunSeconds);
	};
	core::Result<tt::TdmRunResult> r = tt::run_tdm(p_level, c);
	if (!r) {
		out.error = r.error().message;
	} else {
		out.result = std::move(*r);
		out.error = out.result.failure;
	}
	out.stream = stream.h;
	out.vehicles = vehicles.h;
	return out;
}

uint64_t digest(const std::vector<uint64_t> &p_hashes) {
	tt::detail::Fnv h;
	for (const uint64_t v : p_hashes) {
		h.add(v);
	}
	return h.h;
}

void check_same(const char *p_what, const DebugRun &p_a, const DebugRun &p_b) {
	INFO(p_what);
	CHECK(p_a.result.world_hashes == p_b.result.world_hashes);
	CHECK(p_a.result.decision_hash == p_b.result.decision_hash);
	CHECK(p_a.result.trace_hash == p_b.result.trace_hash);
	CHECK(p_a.result.match_bytes_hash == p_b.result.match_bytes_hash);
	CHECK(p_a.stream == p_b.stream);
	CHECK(p_a.vehicles == p_b.vehicles);
}

}

TEST_SUITE("host-tdm-ai-debug") {
	TEST_CASE("ai debug: Caspian Conquest Small bots fill the snapshot, and the run replays alike with it on and off") {
		tt::TdmLevel *level = tt::load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		const std::array<bool, 3> debug{ false, false, true };
		const std::vector<DebugRun> runs = core::parallel_map<DebugRun>(
				debug.size(), [&](size_t i) { return run_debug(*level, 1, debug[i]); }, debug.size());
		for (const DebugRun &r : runs) {
			REQUIRE_MESSAGE(r.error.empty(), r.error);
		}
		const DebugRun &off = runs[0], &control = runs[1], &on = runs[2];
		std::printf("host.tdm.ai_debug: %u ticks; world %016llx, decisions %016llx, trace %016llx, match %016llx, "
					"stream %016llx / %016llx / %016llx, vehicles %016llx / %016llx / %016llx\n",
				on.result.ticks, (unsigned long long)digest(on.result.world_hashes),
				(unsigned long long)on.result.decision_hash, (unsigned long long)on.result.trace_hash,
				(unsigned long long)on.result.match_bytes_hash, (unsigned long long)off.stream,
				(unsigned long long)control.stream, (unsigned long long)on.stream, (unsigned long long)off.vehicles,
				(unsigned long long)control.vehicles, (unsigned long long)on.vehicles);
		CHECK(off.result.world_hashes.size() > 0u);
		check_same("off against off: the fixture replays", off, control);
		check_same("on against off: the debugger changes nothing", off, on);
		CHECK(off.snapshots == 0u);
		CHECK(on.snapshots > 0u);
		std::printf(
				"host.tdm.ai_debug: %u snapshots (%u after the off-on toggle); drive states off %u driving %u "
				"reversing %u released %u stuck %u parked %u changing %u; events seat %u get-out %u stuck %u path %u "
				"path-failed %u corner %u strategy %u; most still with a goal %.1f s (%.1f s at a stuck mark), most "
				"alternations in 10 s %u\n",
				on.snapshots, on.after_toggle, on.states[0], on.states[1], on.states[2], on.states[3], on.states[4],
				on.states[5], on.states[6], on.events[0], on.events[1], on.events[2], on.events[3], on.events[4],
				on.events[5], on.events[6], on.most_still_s, on.most_still_at_stuck_s, on.most_alternations);
		for (const std::string &l : on.lines) {
			std::printf("host.tdm.ai_debug event %s\n", l.c_str());
		}
		REQUIRE(on.found);
		std::printf("host.tdm.ai_debug vehicle label:\n%s\nhost.tdm.ai_debug driver label:\n%s\n",
				on.vehicle_label.c_str(), on.bot_label.c_str());
		const host::AiDriveRecord &d = on.driver.drive;
		CHECK(on.vehicle.bot_driven);
		CHECK(on.vehicle.driver == int(on.driver.slot));
		CHECK(!on.vehicle.name.empty());
		CHECK(on.driver.team != 0);
		CHECK(d.corner_count <= d.corners.size());
		CHECK(d.has_goal);
		CHECK(d.arrive_m > 0.0f);
		CHECK(d.has_target);
		CHECK(d.target == d.corners[d.current]);
		CHECK(d.path_requests > 0u);
		CHECK(on.driver.change.evaluated);
		CHECK(on.driver.change.best >= 0.0f);
		CHECK(!on.driver.behaviour.empty());
		for (const char *field : { "throttle", "steer", "goal", "arrive", "alternations", "still with a goal", "stuck",
					 "corners", "path requests", "BBChange current", "best", "get-out", "m/s" }) {
			CHECK_MESSAGE(on.vehicle_label.find(field) != std::string::npos, field);
		}
		for (const char *field : { "team", "seat", "m/s", "BBChange current" }) {
			CHECK_MESSAGE(on.bot_label.find(field) != std::string::npos, field);
		}
		CHECK(on.states[size_t(host::AiDriveState::Driving)] > 0u);
		CHECK(on.duplicate_slots == 0u);
		CHECK(on.after_toggle > 0u);
		CHECK(on.seats_at_toggle == 0u);
		CHECK(on.most_still_s > 0.0);
		if (on.events[size_t(host::AiDebugEventKind::Stuck)] > 0u) {
			CHECK(on.most_still_at_stuck_s >= 1.0);
		}
		CHECK(on.events[size_t(host::AiDebugEventKind::Seat)] > 0u);
		CHECK(on.events[size_t(host::AiDebugEventKind::PathRequest)] > 0u);
		CHECK(on.events[size_t(host::AiDebugEventKind::Corner)] > 0u);
		CHECK(on.events[size_t(host::AiDebugEventKind::Strategy)] > 0u);
		std::printf(
				"host.tdm.ai_debug: stuck samples on a live corridor %u, of them carrying the path %u; parked "
				"samples on a live corridor %u (%u carrying the path), without one %u (%u carrying the path left)\n",
				on.stuck_on_corridor, on.stuck_with_path, on.parked[1], on.parked_with_path[1], on.parked[0],
				on.parked_with_path[0]);
		CHECK(on.stuck_with_path == on.stuck_on_corridor);
		CHECK(on.parked_with_path[1] == on.parked[1]);
		REQUIRE(on.stuck_found);
		std::printf("host.tdm.ai_debug stuck vehicle label:\n%s\n", on.stuck_label.c_str());
		CHECK(on.stuck_driver.drive.stuck);
		CHECK(on.stuck_label.find("corners") != std::string::npos);
		tt::check_install_unchanged(*level);
	}
}
