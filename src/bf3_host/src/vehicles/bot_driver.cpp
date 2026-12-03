#include "bot_driver.h"

#include "../tdm_bot_movement.h"
#include "../tdm_bot_shared.h"
#include "bf3/core/math.h"
#include "bf3/host/bot_fill.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/server_view.h"
#include "bf3/sim/vehicles/vehicle_armament.h"
#include "bot_crew.h"
#include "server_vehicles.h"
#include "vehicle_nav.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace bf3::host {

namespace {

ai::Vec2 flat(const sim::Vec3 &p_v) {
	const float length = std::hypot(p_v[0], p_v[2]);
	return length > 0.0f ? ai::Vec2{ p_v[0] / length, p_v[2] / length } : ai::Vec2{};
}

struct Trace {
	float distance = 0.0f;
	bool clear = false;
};

Trace trace(sim::NavQuery &r_query, sim::NavPolyRef p_poly, const sim::Vec3 &p_origin, const sim::Vec3 &p_direction,
		float p_length) {
	Trace t;
	// INFERRED: the nav raycast's clear flag stands for IAIPathfinding::trace's status 4.
	// Settle: OpenBF2's trace status values against a Detour raycast.
	sim::Vec3 reached{};
	if (!r_query.raycast(p_poly, p_origin, core::vec::add(p_origin, core::vec::scale(p_direction, p_length)), &reached,
				&t.clear)) {
		return t;
	}
	const sim::Vec3 d = core::vec::sub(reached, p_origin);
	t.distance = core::vec::length(d);
	return t;
}

sim::Vec3 diagonal(const sim::Vec3 &p_ahead, const sim::Vec3 &p_right, float p_half_width, float p_half_length) {
	return core::vec::normalize(core::vec::add(
			core::vec::scale(p_ahead, 2.0f * p_half_length), core::vec::scale(p_right, 2.0f * p_half_width)));
}

ai::CarSpace car_space(sim::NavQuery &r_query, sim::NavPolyRef p_poly, const sim::Vec3 &p_origin,
		const sim::Vec3 &p_front_left, const sim::Vec3 &p_front_right, const sim::Vec3 &p_ahead,
		const sim::Vec3 &p_right, float p_reach) {
	ai::CarSpace s;
	const auto back = [](const sim::Vec3 &p_v) { return sim::Vec3{ -p_v[0], -p_v[1], -p_v[2] }; };
	s.front = trace(r_query, p_poly, p_origin, p_ahead, p_reach).distance;
	for (const sim::Vec3 &d : { p_front_left, p_front_right }) {
		const Trace t = trace(r_query, p_poly, p_origin, d, p_reach);
		if (!t.clear && t.distance > 0.0f) {
			s.front = std::min(t.distance, s.front);
		}
	}
	s.back = trace(r_query, p_poly, p_origin, back(p_ahead), p_reach).distance;
	for (const sim::Vec3 &d : { p_front_left, p_front_right }) {
		const Trace t = trace(r_query, p_poly, p_origin, back(d), p_reach);
		if (!t.clear && t.distance > 0.0f) {
			s.back = std::min(t.distance, s.back);
		}
	}
	const Trace right = trace(r_query, p_poly, p_origin, p_right, p_reach);
	s.right = right.clear ? p_reach : right.distance;
	const Trace left = trace(r_query, p_poly, p_origin, back(p_right), p_reach);
	s.left = left.clear ? p_reach : left.distance;
	return s;
}

double seconds_at(sim::Tick p_tick) {
	return double(p_tick) * double(sim::kTickSeconds);
}

// WHY: a soldier in the pin's obstacle list only feeds the horn, which is not ported, so the list holds vehicles.
// STAND-IN: the list is rebuilt on every driving tick, where BotManager refreshes size/16 + 1 bots' lists an update.
// Settle: BotManager::actionUpdateNavPoints' rate at the pin.
void gather_obstacles(const ServerVehicles &p_vehicles, const ServerView &p_view, size_t p_self, const sim::Vec3 &p_at,
		std::vector<ai::VehicleObstacle> &r_out) {
	r_out.clear();
	const std::span<const ServerVehicle> list = p_vehicles.vehicles();
	for (size_t v = 0; v < list.size(); ++v) {
		if (v == p_self || !list[v].live) {
			continue;
		}
		const sim::VehicleState state = p_vehicles.world()->state(sim::VehicleSlot(v));
		const sim::Vec3 &at = state.body.com_position;
		if (core::vec::length(core::vec::sub(at, p_at)) > ai::kVehicleObstacleRadius) {
			continue;
		}
		const LevelVehicleKind &kind = p_vehicles.level()->kinds[p_vehicles.level()->spawners[v].kind];
		ai::VehicleObstacle o;
		o.handle = uint32_t(v);
		o.position = at;
		o.velocity = state.body.linear_velocity;
		o.radius = change_vehicle_radius(kind);
		o.smallest_radius = change_vehicle_smallest_radius(kind);
		const uint8_t driver = list[v].occupants[0];
		o.human_driver = driver != net::kNoVehicleOccupant && !p_view.bot(driver);
		r_out.push_back(o);
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotNavigation.cpp @c47317b (optimizePoints: a path point on its portal
// edge stays max(0.8 x the smallest radius, 1 m), at most half the edge, from the edge's ends).
void keep_off_portal_end(
		sim::NavQuery &r_query, const sim::NavCorridor &p_corridor, float p_margin, sim::NavCorner &r_corner) {
	sim::Vec3 left{}, right{};
	if (!p_corridor.portal_of(r_query, r_corner, &left, &right)) {
		return;
	}
	const float length = core::vec::horizontal_distance(left, right);
	if (!(length > 0.0f)) {
		return;
	}
	const float keep = std::min(p_margin, 0.5f * length);
	const bool at_left = core::vec::horizontal_distance(r_corner.position, left) <=
			core::vec::horizontal_distance(r_corner.position, right);
	const sim::Vec3 &end = at_left ? left : right;
	const sim::Vec3 &other = at_left ? right : left;
	if (core::vec::horizontal_distance(r_corner.position, end) >= keep) {
		return;
	}
	r_corner.position = core::vec::add(end, core::vec::scale(core::vec::sub(other, end), keep / length));
}

ai::VehicleSideRoom side_room(
		sim::NavQuery &r_query, const sim::Vec3 &p_axis, const ai::VehicleObstacle &p_other, float p_reach) {
	ai::VehicleSideRoom room;
	const float probe = 2.0f * p_other.radius;
	sim::NavPolyRef poly = 0;
	if (!r_query.nearest(p_other.position, { probe, kNavProbeHeight, probe }, &poly, &room.at) || poly == 0) {
		return room;
	}
	room.on_nav = true;
	room.right = trace(r_query, poly, room.at, p_axis, p_reach).distance;
	room.left = trace(r_query, poly, room.at, core::vec::scale(p_axis, -1.0f), p_reach).distance;
	return room;
}
}

void BotDriver::new_life() {
	path_goal_.reset();
	corridor_.clear();
	requested_ = false;
	following_ = false;
	stuck_ = false;
	memory_ = {};
	progress_ = {};
	checked_ = 0;
	angles_ = {};
}

// STAND-IN: the progress clock runs only on ticks the driver checks it, driving with a goal; the pin's runs on while
// it follows a path and restarts with each path. Settle: BF2's progress clock for a hull that stops or loses its goal.
bool BotDriver::progressing(sim::Tick p_tick, const sim::Vec3 &p_position, float p_throttle, float p_turn) {
	if (checked_ != 0 && p_tick > checked_ + 1u) {
		progress_.resume(seconds_at(p_tick - checked_ - 1u));
	}
	checked_ = p_tick;
	return progress_.check(seconds_at(p_tick), p_position, p_throttle, p_turn);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryCarMoveTo.cpp and EntryTankMoveTo.cpp @c47317b (a move
// that stops resets the drive controls through the vehicle's reset with the forward speed).
void BotDriver::release(TdmShared &r_shared, sim::Command &r_cmd) {
	bool ok = false;
	bool finished = false;
	if (plan_.run(stop_, ok, finished) && ok) {
		r_shared.count(plan_.vehicle() == ai::PlanVehicle::Tank ? &TdmBotStats::vehicle_tank_reset_entries
																: &TdmBotStats::vehicle_car_reset_entries);
	}
	plan_.drive(r_cmd);
}

void BotDriver::trace(AiDriveRecord *r_trace, AiDriveState p_state, const std::optional<sim::Vec3> &p_goal,
		float p_arrive_m, float p_to_goal, const sim::Command &p_cmd) const {
	if (r_trace == nullptr) {
		return;
	}
	r_trace->driver = true;
	r_trace->state = p_state;
	r_trace->has_goal = p_goal.has_value();
	r_trace->goal = p_goal.value_or(sim::Vec3{});
	r_trace->arrive_m = p_arrive_m;
	r_trace->to_goal_m = p_to_goal;
	r_trace->throttle = sim::axis_value(p_cmd.move_forward);
	r_trace->steer = sim::axis_value(p_cmd.move_right);
	r_trace->mode = mode_;
	r_trace->requested = requested_;
	r_trace->following = following_;
	r_trace->stuck = stuck_;
	r_trace->wants_move = wants_move_;
	r_trace->path_requests = path_requests_;
	r_trace->path_failures = path_failures_;
}

// WHY: a hull class without a mesh (no land kind of it, or the bake switched off) paths on the infantry mesh.
sim::NavQuery &drive_query(BotNav &r_nav, const LevelVehicleKind &p_kind) {
	const std::unique_ptr<sim::NavQuery> &query = r_nav.vehicle_queries[size_t(hull_class(p_kind))];
	return query != nullptr ? *query : *r_nav.query;
}

namespace {

// INFERRED: a hull is on its path while its centre lies within its mesh's erosion radius of it, over the walkable
// surface the mesh was eroded from. Settle: BF2's off-path rule for a vehicle.
float drive_slack(const BotNav &p_nav, const LevelVehicleKind &p_kind) {
	const sim::NavWorld *mesh =
			p_nav.level != nullptr ? p_nav.level->vehicle_navs[size_t(hull_class(p_kind))].get() : nullptr;
	return mesh != nullptr ? std::max(mesh->params().agent_radius, sim::kNavCorridorSlack) : sim::kNavCorridorSlack;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotNavigation.cpp @c47317b (initPathfinding starts a search from the
// vehicle's last valid position while the vehicle is within 10 m of it, and marks the bot stuck when it is not).
constexpr float kPathStartReachMetres = 10.0f;

enum class OffPath : uint8_t { OnPath, LeftCorridor, OffMesh, Unreachable };

// INFERRED: a hull's last valid position is the nearest point of its mesh; off the mesh it follows its path from where
// the corridor holds it. Settle: the last valid position BF2's engine keeps for a vehicle off its map.
OffPath off_path(sim::NavQuery &r_query, const sim::Vec3 &p_position, const sim::Vec3 &p_on_path, float p_slack) {
	sim::NavPolyRef poly = 0;
	sim::Vec3 valid{};
	const sim::Vec3 extent{ kPathStartReachMetres, kNavProbeHeight, kPathStartReachMetres };
	if (!r_query.nearest(p_position, extent, &poly, &valid) || poly == 0 ||
			core::vec::length(core::vec::sub(valid, p_position)) > kPathStartReachMetres) {
		return OffPath::Unreachable;
	}
	if (core::vec::horizontal_distance(valid, p_position) <= p_slack ||
			core::vec::length(core::vec::sub(p_on_path, p_position)) > kPathStartReachMetres) {
		return OffPath::LeftCorridor;
	}
	return OffPath::OffMesh;
}

void trace_corners(AiDriveRecord *r_trace, const std::array<sim::NavCorner, sim::kMaxNavCorners> &p_corners,
		uint32_t p_count, uint32_t p_first) {
	r_trace->corner_count = uint8_t(p_count);
	for (uint32_t i = 0; i < p_count; ++i) {
		r_trace->corners[i] = p_corners[i].position;
	}
	r_trace->current = uint8_t(p_first);
	r_trace->has_target = p_count > 0;
	r_trace->target = p_count > 0 ? p_corners[p_first].position : sim::Vec3{};
}

}

uint32_t BotDriver::steer_corners(sim::NavQuery &r_query, const LevelVehicleKind &p_kind, const sim::Vec3 &p_position,
		float p_arrive_m, std::array<sim::NavCorner, sim::kMaxNavCorners> &r_corners, uint32_t &r_first) {
	r_first = 0;
	const uint32_t count = corridor_.corners(r_query, r_corners.data(), uint32_t(r_corners.size()));
	if (count == 0) {
		return 0;
	}
	// INFERRED: Detour's corners stand for the pin's path points, each moved off its portal's ends as optimizePoints
	// does once per path. Settle: optimizePoints against a BF3 vehicle path.
	const float margin = std::max(0.8f * change_vehicle_smallest_radius(p_kind), 1.0f);
	for (uint32_t i = 0; i < count; ++i) {
		if (!r_corners[i].end) {
			keep_off_portal_end(r_query, corridor_, margin, r_corners[i]);
		}
	}
	// INFERRED: the squad arrive distance BotDriver gets stands for the vehicle path's arrive distance. Settle: the
	// arrive distance BAPAMoveToFinding hands initPathfinding for a vehicle @c47317b.
	const float pass = std::max(p_arrive_m, 1.0f);
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotNavigation.cpp @c47317b (checkArrivedAtPoint: a vehicle is at a
	// path point within that distance, at least 1 m, and 3 m in height; updatePath then takes the next one).
	r_first = count > 1 && core::vec::horizontal_distance(r_corners[0].position, p_position) < pass &&
					std::fabs(r_corners[0].position[1] - p_position[1]) <= 3.0f
			? 1u
			: 0u;
	return count;
}

// WHY: a stopped, stuck or re-asking hull still holds the corridor it was on, and the debugger shows that path; the
// corner read changes no corridor or query state, so the run plays alike with the debugger on.
void BotDriver::trace_path(AiDriveRecord *r_trace, sim::NavQuery &r_query, const LevelVehicleKind &p_kind,
		const sim::Vec3 &p_position, float p_arrive_m) {
	if (r_trace == nullptr || corridor_.empty()) {
		return;
	}
	std::array<sim::NavCorner, sim::kMaxNavCorners> corners{};
	uint32_t first = 0;
	const uint32_t count = steer_corners(r_query, p_kind, p_position, p_arrive_m, corners, first);
	trace_corners(r_trace, corners, count, first);
}

sim::bots::PathService &drive_paths(BotNav &r_nav, const LevelVehicleKind &p_kind) {
	const std::unique_ptr<sim::bots::PathService> &paths = r_nav.vehicle_paths[size_t(hull_class(p_kind))];
	return paths != nullptr ? *paths : *r_nav.paths;
}

void BotDriver::request(TdmShared &r_shared, uint8_t p_slot, const LevelVehicleKind &p_kind, const sim::Vec3 &p_from,
		float p_radius, const sim::Vec3 &p_goal) {
	sim::NavQuery &query = drive_query(*r_shared.nav, p_kind);
	const sim::Vec3 extent{ 2.0f * p_radius, kNavProbeHeight, 2.0f * p_radius };
	sim::NavPolyRef start = 0, goal = 0;
	sim::Vec3 start_at{}, goal_at{};
	requested_ = query.nearest(p_from, extent, &start, &start_at) && start != 0 &&
			query.nearest(p_goal, extent, &goal, &goal_at) && goal != 0;
	following_ = false;
	corridor_.clear();
	++path_requests_;
	if (requested_) {
		drive_paths(*r_shared.nav, p_kind).request(kVehiclePathKey + p_slot, start, start_at, goal, goal_at);
	} else {
		++path_failures_;
	}
}

bool BotDriver::drive(TdmShared &r_shared, uint8_t p_slot, sim::Tick p_tick, const std::optional<sim::Vec3> &p_goal,
		float p_arrive_m, sim::Command &r_cmd, AiDriveRecord *r_trace) {
	wants_move_ = false;
	mode_ = 0;
	const ServerVehicles *const vehicles = r_shared.host.view->server_vehicles();
	const std::optional<VehicleSeat> seat = vehicles != nullptr ? vehicles->seat_of(p_slot) : std::nullopt;
	if (!seat || seat->seat != 0 || r_shared.nav == nullptr || r_shared.nav->query == nullptr ||
			r_shared.nav->paths == nullptr) {
		stuck_ = false;
		following_ = false;
		return false;
	}
	const LevelVehicleKind &kind = vehicles->level()->kinds[vehicles->level()->spawners[seat->vehicle].kind];
	const sim::VehicleState state = vehicles->world()->state(sim::VehicleSlot(seat->vehicle));
	const sim::Vec3 position = state.body.com_position;
	const core::Transform hull = sim::vehicles::hull_transform(state.body.rotation, position);
	const ai::Vec2 forward = flat(hull.forward);
	// WHY: a positive steer turns the hull away from its right axis, so the controller's normal is -right.
	const ai::Vec2 normal = flat({ -hull.right[0], -hull.right[1], -hull.right[2] });
	const sim::Vec3 &velocity = state.body.linear_velocity;
	const float forward_speed = core::vec::dot(velocity, hull.forward);
	const double now = seconds_at(p_tick);
	const float radius = change_vehicle_radius(kind);
	const bool tracked = kind.model != nullptr && land_tracked(*kind.model);
	VehiclePlanBot::Hull plan_hull;
	plan_hull.transform = hull;
	plan_hull.velocity = velocity;
	plan_hull.angular_velocity = state.body.angular_velocity;
	plan_hull.radius = radius;
	plan_hull.smallest_radius = change_vehicle_smallest_radius(kind);
	plan_hull.max_speed = r_shared.vehicle_max_speed(kind);
	plan_hull.side = int(r_shared.host.view->team(p_slot));
	// INFERRED: a tracked hull runs BF2's Tank interpreter and a wheeled one its Car interpreter. Settle: the BF2
	// vehicle type a BF3 hull class stands for.
	plan_.place(tracked ? ai::PlanVehicle::Tank : ai::PlanVehicle::Car, p_tick, plan_hull);
	if (!p_goal) {
		stuck_ = false;
		following_ = false;
		// WHY: a goal that comes back unmoved would otherwise wait on a path answer already taken, so a lapsed goal
		// drops the request and the next one asks again.
		requested_ = false;
		path_goal_.reset();
		corridor_.clear();
		release(r_shared, r_cmd);
		trace(r_trace, AiDriveState::Released, p_goal, p_arrive_m, 0.0f, r_cmd);
		return true;
	}
	// INFERRED: a driver repaths once its goal moves more than the walker's 8 m goal-move distance.
	// Settle: the goal move that restarts BAPAMoveToFinding's vehicle path at the pin.
	if (!path_goal_ || core::vec::horizontal_distance(*path_goal_, *p_goal) > tdm_bot::kGoalMoveMetres) {
		// STAND-IN: a new path keeps the progress clock (the pin's initPathfinding clears it), so a boxed-in hull whose
		// squad goal moves or lapses is still marked stuck. Settle: when BAPAMoveToFinding repaths a hull.
		if (checked_ == 0) {
			progress_.clear(now);
		}
		path_goal_ = p_goal;
		memory_.status = 0;
		request(r_shared, p_slot, kind, position, radius, *p_goal);
	}
	sim::NavQuery &query = drive_query(*r_shared.nav, kind);
	r_shared.nav->run_once(p_tick);
	if (requested_ && !following_) {
		const sim::NavPathStatus st = drive_paths(*r_shared.nav, kind).take(kVehiclePathKey + p_slot, polys_);
		if (st == sim::NavPathStatus::Done || st == sim::NavPathStatus::Partial) {
			corridor_.reset(polys_, position, *p_goal);
			following_ = !corridor_.empty();
			requested_ = following_;
		} else if (st == sim::NavPathStatus::Failed) {
			requested_ = false;
			++path_failures_;
		}
	}
	const float to_goal = core::vec::horizontal_distance(*p_goal, position);
	wants_move_ = to_goal > p_arrive_m;
	if (!following_ || to_goal <= p_arrive_m) {
		stuck_ = false;
		release(r_shared, r_cmd);
		trace_path(r_trace, query, kind, position, p_arrive_m);
		trace(r_trace, wants_move_ ? AiDriveState::Parked : AiDriveState::Released, p_goal, p_arrive_m, to_goal, r_cmd);
		return true;
	}
	if (stuck_) {
		release(r_shared, r_cmd);
		// STAND-IN: a stuck hull stays stopped and marked until it leaves its progress radius; the pin's restamps after
		// 0.5 s stopped and drives the same spot again. Settle: BF2's plan after a failed vehicle move.
		stuck_ = !progress_.left(position);
		if (!stuck_) {
			progress_.clear(now);
		}
		trace_path(r_trace, query, kind, position, p_arrive_m);
		trace(r_trace, stuck_ ? AiDriveState::Stuck : AiDriveState::Parked, p_goal, p_arrive_m, to_goal, r_cmd);
		return true;
	}
	const float slack = drive_slack(*r_shared.nav, kind);
	const OffPath off = corridor_.move_position(query, position, slack)
			? OffPath::OnPath
			: off_path(query, position, corridor_.position(), slack);
	if (off == OffPath::Unreachable) {
		release(r_shared, r_cmd);
		stuck_ = true;
		trace_path(r_trace, query, kind, position, p_arrive_m);
		trace(r_trace, AiDriveState::Stuck, p_goal, p_arrive_m, to_goal, r_cmd);
		return true;
	}
	if (off == OffPath::LeftCorridor) {
		trace_path(r_trace, query, kind, position, p_arrive_m);
		request(r_shared, p_slot, kind, position, radius, *p_goal);
		release(r_shared, r_cmd);
		// WHY: a hull on its mesh but off its fresh corridor asks again every tick and never moves; as a wanted move it
		// is marked stuck like a hull that cannot drive on, and BBChange gets its driver out.
		stuck_ = !progressing(p_tick, position, 1.0f, 0.0f);
		trace(r_trace, stuck_ ? AiDriveState::Stuck : AiDriveState::Parked, p_goal, p_arrive_m, to_goal, r_cmd);
		return true;
	}
	std::array<sim::NavCorner, sim::kMaxNavCorners> corners{};
	uint32_t first = 0;
	const uint32_t count = steer_corners(query, kind, position, p_arrive_m, corners, first);
	if (count == 0) {
		release(r_shared, r_cmd);
		trace(r_trace, AiDriveState::Parked, p_goal, p_arrive_m, to_goal, r_cmd);
		return true;
	}
	const float smallest = change_vehicle_smallest_radius(kind);
	std::array<sim::Vec3, sim::kMaxNavCorners> points{};
	for (uint32_t i = first; i < count; ++i) {
		points[i - first] = corners[i].position;
	}
	const uint32_t ahead_count = count - first;
	const sim::Vec3 &target = points[0];
	if (r_trace != nullptr) {
		trace_corners(r_trace, corners, count, first);
	}
	const float speed = core::vec::length(velocity);
	const float largest = angles_.largest(now, position, forward, speed, std::span(points.data(), ahead_count));

	gather_obstacles(*vehicles, *r_shared.host.view, seat->vehicle, position, obstacles_);
	const sim::Vec3 ahead{ forward.x, 0.0f, forward.y };
	const sim::Vec3 right{ normal.x, 0.0f, normal.y };
	const std::array<sim::Vec3, 3> back_axes{ ahead, diagonal(ahead, right, -kind.box.half[0], kind.box.half[2]),
		diagonal(ahead, right, kind.box.half[0], kind.box.half[2]) };
	ai::CarSituation situation;
	situation.tracked = tracked;
	situation.self = uint32_t(seat->vehicle);
	situation.radius = radius;
	situation.smallest_radius = smallest;
	situation.max_speed = r_shared.vehicle_max_speed(kind);
	situation.position = position;
	situation.facing = hull.forward;
	situation.velocity = velocity;
	situation.forward = forward;
	situation.normal = normal;
	situation.goal = { (*p_goal)[0], (*p_goal)[2] };
	situation.goal_distance = to_goal;
	situation.forward_speed = forward_speed;
	situation.obstacles = obstacles_;
	situation.back_axes = back_axes;
	// INFERRED: CarControl's space traces run on the pin's trace map, which BF2's AI pathfinding config names as the
	// infantry map. Settle: a BF3 rule for the mesh a vehicle bot traces its room on.
	sim::NavQuery &trace_query = *r_shared.nav->query;
	situation.side_room = [&trace_query, &right](const ai::VehicleObstacle &p_other, float p_reach) {
		return side_room(trace_query, right, p_other, p_reach);
	};
	sim::NavPolyRef poly = 0;
	if (trace_query.nearest(
				position, { 2.0f * radius, kNavProbeHeight, 2.0f * radius }, &poly, &situation.space_origin) &&
			poly != 0) {
		situation.space = car_space(trace_query, poly, situation.space_origin, back_axes[1], back_axes[2], ahead, right,
				ai::car_trace_length(radius));
	}
	move_context_.situation = situation;
	move_context_.memory = &memory_;
	move_context_.command = {};
	move_.set({ target[0], target[2] }, largest);
	plan_.set_vehicle_move(&move_context_);
	bool ok = false;
	bool finished = false;
	if (plan_.run(move_, ok, finished) && ok) {
		r_shared.count(tracked ? &TdmBotStats::vehicle_tank_move_entries : &TdmBotStats::vehicle_car_move_entries);
	}
	plan_.set_vehicle_move(nullptr);
	const ai::CarCommand &command = move_context_.command;
	if (command.mode == ai::kCarArrivedMode) {
		// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryCarMoveTo.cpp @c47317b (666 resets the controls
		// and finishes the move).
		wants_move_ = false;
		release(r_shared, r_cmd);
		trace(r_trace, AiDriveState::Released, p_goal, p_arrive_m, to_goal, r_cmd);
		return true;
	}
	const ai::CarControls controls{ plan_.controls().input(ai::PlayerInputMap::Yaw),
		plan_.controls().input(ai::PlayerInputMap::Throttle) };
	mode_ = command.mode > 0.0f ? int8_t(1) : (command.mode < 0.0f ? int8_t(-1) : int8_t(0));
	progress_.commanded(mode_);
	stuck_ = !progressing(p_tick, position, controls.throttle, controls.turn);
	plan_.drive(r_cmd);
	trace(r_trace, stuck_ ? AiDriveState::Stuck : (mode_ < 0 ? AiDriveState::Reversing : AiDriveState::Driving), p_goal,
			p_arrive_m, to_goal, r_cmd);
	return true;
}
}
