#include "minimap_vehicle_check.h"

#include "level_session.h"
#include "minimap_debug.h"
#include "native_hud.h"

#include "bf3/core/util/format.h"
#include "bf3/host/client_session.h"
#include "bf3/host/level_load.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/spotting.h"

#include <godot_cpp/variant/utility_functions.hpp>

#include <cmath>

namespace bf3::godot_side {

using namespace godot;
using bf3::core::fmt;

namespace {

constexpr double kScreenTimeout = 60.0;
constexpr double kDeployTimeout = 30.0;
constexpr double kFirstDeployPress = 1.0;
constexpr double kDeployPressEvery = 2.0;
constexpr double kSeekTimeout = 150.0;
constexpr double kHoldSettle = 2.0;
constexpr uint32_t kHoldTicks = net::kMaxTraceTicks;
constexpr double kMoveTimeout = 10.0;
constexpr double kBeforeSeconds = 1.0;
constexpr double kSpotTimeout = 5.0;
constexpr double kAfterTimeout = 10.0;
constexpr double kAfterSettle = 0.5;
// WHY: the player stands in the enemy deployment, out of the combat area, so the row ends well inside the
// out-of-area countdown that kills him.
constexpr uint32_t kRadarTicks = 60;
constexpr float kStandOff = 25.0f;
constexpr float kStandRise = 3.0f;
constexpr int kStandHeadings = 8;
constexpr float kInPlace = 1.0f;
constexpr float kDrawnWithin = 2.0f;

float horizontal(const sim::Vec3 &p_a, const sim::Vec3 &p_b) {
	return std::hypot(p_a[0] - p_b[0], p_a[2] - p_b[2]);
}

}

MinimapVehicleRun::MinimapVehicleRun(std::string p_shot) : shot_(std::move(p_shot)) {}

void MinimapVehicleRun::row(const std::string &p_name, bool p_pass, const std::string &p_detail) {
	++rows_;
	failures_ += p_pass ? 0 : 1;
	UtilityFunctions::print(String::utf8(
			("MINIMAP VEHICLE ROW " + p_name + " " + (p_pass ? "PASS" : "FAIL") + " " + p_detail).c_str()));
}

void MinimapVehicleRun::enter(Phase p_phase) {
	phase_ = p_phase;
	t_ = 0.0;
	next_press_ = 0.0;
}

bool MinimapVehicleRun::fail(const std::string &p_name, const std::string &p_detail) {
	row(p_name, false, p_detail);
	phase_ = Phase::Done;
	return true;
}

void MinimapVehicleRun::send(
		Bf3LevelSession &r_session, uint8_t p_kind, uint8_t p_slot, uint32_t p_index, const sim::Vec3 &p_at) {
	host::ClientSession *client = r_session.client();
	if (client == nullptr) {
		return;
	}
	net::DebugRequest q;
	q.kind = net::DebugKind(p_kind);
	q.id = ++request_id_;
	q.slot = p_slot;
	q.index = p_index;
	q.position = p_at;
	q.pose = sim::Pose::Stand;
	q.ticks = p_kind == uint8_t(net::DebugKind::Hold) ? kHoldTicks : kRadarTicks;
	client->send_debug(q);
}

bool MinimapVehicleRun::seek(Bf3LevelSession &r_session, const MinimapVehicleInputs &p_in) {
	const host::LevelVehicles *lv = p_in.level != nullptr ? p_in.level->vehicles.get() : nullptr;
	const host::PresentationFrame &f = r_session.frame();
	if (lv == nullptr) {
		return false;
	}
	for (size_t i = 0; i < f.vehicle_count && i < f.vehicles.size(); ++i) {
		const host::PresentedVehicle &v = f.vehicles[i];
		if (v.spawner >= lv->spawners.size() || v.team == 0 || v.team == team_ || v.exploded || v.seat_count == 0 ||
				v.occupants[0] == net::kNoVehicleOccupant) {
			continue;
		}
		const host::LevelVehicleKind &kind = lv->kinds[lv->spawners[v.spawner].kind];
		if (!kind.spot_target.has_value() || kind.minimap_icon.empty()) {
			continue;
		}
		spawner_ = v.spawner;
		icon_ = kind.minimap_icon;
		hull_ = v.com_position;
		UtilityFunctions::print(String::utf8(fmt("MINIMAP VEHICLE target: spawner %u %s (team %u, driver slot %u, %s)",
				unsigned(v.spawner), kind.blueprint.c_str(), unsigned(v.team), unsigned(v.occupants[0]), icon_.c_str())
						.c_str()));
		return true;
	}
	return false;
}

bool MinimapVehicleRun::stand_near(const MinimapVehicleInputs &p_in) {
	if (p_in.world == nullptr) {
		return false;
	}
	for (int k = 0; k < kStandHeadings; ++k) {
		const float a = float(k) * 6.2831853f / float(kStandHeadings);
		const sim::Vec3 above{ hull_[0] + std::sin(a) * kStandOff, hull_[1] + 10.0f,
			hull_[2] + std::cos(a) * kStandOff };
		sim::StaticHit ground;
		if (p_in.world->ground_below(above, 30.0f, sim::query_mask::kMovement, &ground) &&
				std::fabs(ground.position[1] - hull_[1]) < kStandRise) {
			stand_ = ground.position;
			return true;
		}
	}
	return false;
}

int MinimapVehicleRun::presented(Bf3LevelSession &r_session) const {
	const host::PresentationFrame &f = r_session.frame();
	for (size_t i = 0; i < f.vehicle_count && i < f.vehicles.size(); ++i) {
		const host::PresentedVehicle &v = f.vehicles[i];
		if (v.spawner == spawner_ && v.team != 0 && v.team != team_ && !v.exploded) {
			return int(i);
		}
	}
	return -1;
}

bool MinimapVehicleRun::drawn(const MinimapVehicleInputs &p_in, std::string &r_detail) const {
	r_detail.clear();
	if (p_in.hud == nullptr) {
		return false;
	}
	size_t enemies = 0;
	for (const MinimapDebugHit &h : p_in.hud->minimap_debug().hits) {
		if (h.kind != MinimapDebugKind::Enemy) {
			continue;
		}
		++enemies;
		const float off = std::hypot(h.world_x - hull_[0], h.world_z - hull_[2]);
		if (h.icon == icon_ && off <= kDrawnWithin) {
			r_detail = fmt("%s drawn as an enemy icon %.2f m from the hull at minimap (%.1f, %.1f)", h.icon.c_str(),
					double(off), double(h.local_x), double(h.local_y));
			return true;
		}
	}
	r_detail = fmt(
			"%zu enemy icons drawn, none %s within %.1f m of the hull", enemies, icon_.c_str(), double(kDrawnWithin));
	return false;
}

bool MinimapVehicleRun::step(Bf3LevelSession &r_session, const MinimapVehicleInputs &p_in, double p_delta) {
	const host::PresentationFrame &f = r_session.frame();
	t_ += p_delta;
	if (host::ClientSession *client = r_session.client()) {
		net::DebugReport report;
		while (client->take_debug_report(report)) {
			++reports_;
			confirmed_ += report.ok ? 1u : 0u;
			UtilityFunctions::print(String::utf8(
					("MINIMAP VEHICLE " + std::string(report.ok ? "confirmed: " : "refused: ") + report.text).c_str()));
		}
	}
	const int at = phase_ >= Phase::Holding ? presented(r_session) : -1;
	if (at >= 0) {
		hull_ = f.vehicles[size_t(at)].com_position;
	}
	const sim::spotting::SpotState state = at >= 0 ? f.vehicle_spots[size_t(at)].state : sim::spotting::SpotState::None;
	const uint32_t paints = p_in.hud != nullptr ? p_in.hud->paint_stats().minimap_vehicles : 0u;
	const uint32_t maps = p_in.hud != nullptr ? p_in.hud->paint_stats().minimap_maps : 0u;
	std::string detail;
	switch (phase_) {
		case Phase::WaitScreen: {
			const bool in_round = f.match_valid && f.match.phase == net::MatchPhase::InRound;
			if (!in_round || !p_in.spawn_screen || p_in.alive) {
				return t_ > kScreenTimeout ? fail("spawn_screen", fmt("no spawn screen after %.0f s", kScreenTimeout))
										   : false;
			}
			uint8_t team = f.own_team;
			for (size_t i = 0; i < f.player_count && i < f.players.size() && team == 0; ++i) {
				team = f.players[i].slot == f.stats.slot ? f.players[i].team : uint8_t(0);
			}
			if (team == 0) {
				return t_ > kScreenTimeout ? fail("team", "no team for the own slot") : false;
			}
			team_ = team;
			r_session.mapper().set_scripted(true);
			r_session.mapper().release_all();
			enter(Phase::Deploying);
			next_press_ = kFirstDeployPress;
			return false;
		}
		case Phase::Deploying:
			if (!p_in.alive) {
				if (p_in.spawn_screen && t_ >= next_press_) {
					p_in.deploy();
					next_press_ = t_ + kDeployPressEvery;
				}
				return t_ > kDeployTimeout ? fail("deploy", fmt("not alive %.0f s after the screen", kDeployTimeout))
										   : false;
			}
			if (p_in.hud == nullptr) {
				return fail("hud", "no native HUD");
			}
			p_in.hud->set_minimap_debug_record(true);
			enter(Phase::Seek);
			return false;
		case Phase::Seek: {
			if (!seek(r_session, p_in)) {
				return t_ > kSeekTimeout
						? fail("seek", fmt("no enemy-driven spottable vehicle presented after %.0f s", kSeekTimeout))
						: false;
			}
			uint32_t held = 0;
			for (size_t i = 0; i < f.player_count && i < f.players.size(); ++i) {
				if (f.players[i].bot) {
					send(r_session, uint8_t(net::DebugKind::Hold), f.players[i].slot, 0, hull_);
					++held;
				}
			}
			UtilityFunctions::print(String::utf8(fmt("MINIMAP VEHICLE holding %u bots", held).c_str()));
			enter(Phase::Holding);
			return false;
		}
		case Phase::Holding:
			if (t_ < kHoldSettle) {
				return false;
			}
			if (at < 0) {
				return fail("hold", fmt("spawner %u is no longer an enemy-driven hull", unsigned(spawner_)));
			}
			if (!stand_near(p_in)) {
				return fail("stand", "no ground 20 m around the held hull");
			}
			send(r_session, uint8_t(net::DebugKind::Teleport), 0, 0, stand_);
			enter(Phase::Moving);
			return false;
		case Phase::Moving:
			if (horizontal(f.own_curr.position, stand_) > kInPlace || at < 0) {
				return t_ > kMoveTimeout
						? fail("move",
								  fmt("%.2f m from the stand point, the vehicle %s after %.0f s",
										  double(horizontal(f.own_curr.position, stand_)),
										  at >= 0 ? "presented" : "not presented as an enemy hull", kMoveTimeout))
						: false;
			}
			paints_before_ = paints;
			enter(Phase::Before);
			return false;
		case Phase::Before:
			if (t_ < kBeforeSeconds) {
				return false;
			}
			row("before", paints == paints_before_ && state == sim::spotting::SpotState::None && !drawn(p_in, detail),
					fmt("spot state %u, %u vehicle icons painted in %.1f s; %s", unsigned(state),
							paints - paints_before_, kBeforeSeconds, detail.c_str()));
			send(r_session, uint8_t(net::DebugKind::VehicleRadar), 0, spawner_, stand_);
			enter(Phase::Spotted);
			return false;
		case Phase::Spotted:
			if (state != sim::spotting::SpotState::Radar || paints == paints_before_ || !drawn(p_in, detail)) {
				return t_ > kSpotTimeout
						? fail("drawn",
								  fmt("spot state %u, %u vehicle icons painted after %.0f s; %s", unsigned(state),
										  paints - paints_before_, kSpotTimeout, detail.c_str()))
						: false;
			}
			row("drawn", true, fmt("Radar after %.2f s; %s", t_, detail.c_str()));
			row("capture", !shot_.empty() && p_in.shot && p_in.shot(shot_), "saved to " + shot_);
			enter(Phase::After);
			return false;
		case Phase::After:
			if (state != sim::spotting::SpotState::None) {
				none_since_ = -1.0;
				return t_ > kAfterTimeout
						? fail("gone", fmt("spot state %u %.0f s after the drawn icon", unsigned(state), kAfterTimeout))
						: false;
			}
			if (none_since_ < 0.0) {
				none_since_ = t_;
			}
			if (t_ - none_since_ < kAfterSettle) {
				return false;
			}
			if (!marked_) {
				marked_ = true;
				paints_before_ = paints;
				maps_before_ = maps;
				return false;
			}
			if (t_ - none_since_ < 2.0 * kAfterSettle) {
				return false;
			}
			row("gone", p_in.alive && maps > maps_before_ && paints == paints_before_ && !drawn(p_in, detail),
					fmt("spot state None, player %s; %u minimap paints and %u vehicle icons in the last %.1f s; %s",
							p_in.alive ? "alive" : "dead", maps - maps_before_, paints - paints_before_, kAfterSettle,
							detail.c_str()));
			p_in.hud->set_minimap_debug_record(false);
			r_session.mapper().release_all();
			phase_ = Phase::Done;
			return true;
		case Phase::Done:
			return true;
	}
	return true;
}

}
