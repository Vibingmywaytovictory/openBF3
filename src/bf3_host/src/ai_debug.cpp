#include "bf3/host/ai_debug.h"

#include "bf3/core/math.h"
#include "bf3/core/util/format.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/server_view.h"
#include "bf3/sim/vehicles/vehicle_armament.h"
#include "vehicles/server_vehicles.h"
#include "vehicles/vehicle_nav.h"

#include <algorithm>
#include <cmath>
#include <span>
#include <utility>

namespace bf3::host {

using core::fmt;

namespace {

std::string short_name(const std::string &p_blueprint) {
	const size_t slash = p_blueprint.find_last_of('/');
	return slash == std::string::npos ? p_blueprint : p_blueprint.substr(slash + 1);
}

std::string seat_text(int p_vehicle, int p_seat) {
	return p_vehicle < 0 ? std::string("on foot") : fmt("v%d seat %d", p_vehicle, p_seat);
}

std::string target_text(const AiChangeRecord &p_change) {
	return p_change.target_vehicle < 0 ? std::string("on foot")
									   : fmt("v%d s%u", p_change.target_vehicle, unsigned(p_change.target_seat));
}

std::string change_text(const AiChangeRecord &p_change) {
	if (!p_change.evaluated) {
		return "BBChange not evaluated";
	}
	return fmt("BBChange current %.2f, best %s %.2f, get-out %.2f%s%s%s", double(p_change.current),
			target_text(p_change).c_str(), double(p_change.best), double(p_change.get_out_score),
			p_change.get_out ? ", get-out wins" : "",
			p_change.booked ? fmt(", booked v%d s%u", p_change.booked_vehicle, unsigned(p_change.booked_seat)).c_str()
							: "",
			p_change.step.empty() ? "" : (", step " + p_change.step).c_str());
}

std::string at_text(const sim::Vec3 &p_at) {
	return fmt("(%.0f, %.0f)", double(p_at[0]), double(p_at[2]));
}

const AiChangeRecord &deciding_change(const AiDebugBot *p_before, const AiDebugBot &p_now) {
	return p_before != nullptr && p_before->change.evaluated ? p_before->change : p_now.change;
}

}

std::string_view ai_drive_state_name(AiDriveState p_state) {
	switch (p_state) {
		case AiDriveState::Off:
			return "off";
		case AiDriveState::Driving:
			return "driving";
		case AiDriveState::Reversing:
			return "reversing";
		case AiDriveState::Released:
			return "released";
		case AiDriveState::Stuck:
			return "stuck";
		case AiDriveState::Parked:
			return "parked with a goal";
		case AiDriveState::Changing:
			return "changing seats";
	}
	return "off";
}

std::string_view ai_debug_event_kind_name(AiDebugEventKind p_kind) {
	switch (p_kind) {
		case AiDebugEventKind::Seat:
			return "seat";
		case AiDebugEventKind::GetOut:
			return "get-out";
		case AiDebugEventKind::Stuck:
			return "stuck";
		case AiDebugEventKind::PathRequest:
			return "path";
		case AiDebugEventKind::PathFailed:
			return "path failed";
		case AiDebugEventKind::Corner:
			return "corner";
		case AiDebugEventKind::Strategy:
			return "strategy";
	}
	return "event";
}

const AiDebugBot *AiDebugSnapshot::bot(int p_slot) const {
	const auto it = std::lower_bound(bots.begin(), bots.end(), p_slot,
			[](const AiDebugBot &p_bot, int p_key) { return int(p_bot.slot) < p_key; });
	return it != bots.end() && int(it->slot) == p_slot ? &*it : nullptr;
}

const AiDebugVehicle *AiDebugSnapshot::vehicle(int p_index) const {
	const auto it = std::lower_bound(vehicles.begin(), vehicles.end(), p_index,
			[](const AiDebugVehicle &p_vehicle, int p_key) { return int(p_vehicle.index) < p_key; });
	return it != vehicles.end() && int(it->index) == p_index ? &*it : nullptr;
}

double ai_debug_seconds(sim::Tick p_tick) {
	return double(p_tick) * double(sim::kTickSeconds);
}

std::string ai_debug_bot_label(const AiDebugBot &p_bot) {
	return fmt("#%u team %u, %s, %.1f m/s\n%s %.2f\n%s", unsigned(p_bot.slot), unsigned(p_bot.team),
			seat_text(p_bot.vehicle, p_bot.seat).c_str(), double(p_bot.speed), p_bot.behaviour.c_str(),
			double(p_bot.behaviour_score), change_text(p_bot.change).c_str());
}

std::string ai_debug_vehicle_label(const AiDebugSnapshot &p_snapshot, const AiDebugVehicle &p_vehicle) {
	const AiDebugBot *driver = p_snapshot.bot(p_vehicle.driver);
	const AiDriveRecord *drive = driver != nullptr && driver->drive.driver ? &driver->drive : nullptr;
	std::string out = fmt("v%u %s, team %u, %.1f m/s, %s", unsigned(p_vehicle.index), p_vehicle.name.c_str(),
			unsigned(p_vehicle.team), double(p_vehicle.speed),
			std::string(ai_drive_state_name(drive != nullptr ? drive->state : AiDriveState::Off)).c_str());
	if (drive != nullptr) {
		out += fmt("\nthrottle %+.2f, steer %+.2f, goal %s %.0f m (arrive %.0f m)", double(drive->throttle),
				double(drive->steer), drive->has_goal ? at_text(drive->goal).c_str() : "none", double(drive->to_goal_m),
				double(drive->arrive_m));
		out += fmt("\n%u alternations in %.0f s, %.0f s still with a goal, stuck %s, %u corners, %u path requests, %u "
				   "failed",
				unsigned(p_vehicle.alternations), kAiDebugWindowSeconds, p_vehicle.still_with_goal_s,
				drive->stuck ? "MARKED" : "no", unsigned(drive->corner_count), unsigned(drive->path_requests),
				unsigned(drive->path_failures));
	}
	for (size_t k = 0; k < p_vehicle.seats && k < p_vehicle.occupants.size(); ++k) {
		const uint8_t slot = p_vehicle.occupants[k];
		if (slot == net::kNoVehicleOccupant) {
			continue;
		}
		const AiDebugBot *bot = p_snapshot.bot(slot);
		if (bot == nullptr) {
			out += fmt("\nseat %zu: #%u (player)", k, unsigned(slot));
			continue;
		}
		out += fmt("\nseat %zu: #%u team %u, %s %.2f, %s", k, unsigned(slot), unsigned(bot->team),
				bot->behaviour.c_str(), double(bot->behaviour_score), change_text(bot->change).c_str());
	}
	return out;
}

std::string ai_debug_event_line(const AiDebugEvent &p_event) {
	return fmt("%8.1f s  #%u %s: %s", ai_debug_seconds(p_event.tick), unsigned(p_event.slot),
			std::string(ai_debug_event_kind_name(p_event.kind)).c_str(), p_event.text.c_str());
}

void AiDebugChannel::record_bot(sim::Tick p_tick, AiDebugBot p_bot) {
	if (building_tick_ != p_tick) {
		building_.clear();
		building_tick_ = p_tick;
	}
	building_.push_back(std::move(p_bot));
}

void AiDebugChannel::push(sim::Tick p_tick, uint8_t p_slot, AiDebugEventKind p_kind, std::string p_text) {
	AiDebugEvent e;
	e.seq = next_seq_++;
	e.tick = p_tick;
	e.slot = p_slot;
	e.kind = p_kind;
	e.text = std::move(p_text);
	pending_.push_back(std::move(e));
}

void AiDebugChannel::record_event(sim::Tick p_tick, uint8_t p_slot, AiDebugEventKind p_kind, std::string p_text) {
	push(p_tick, p_slot, p_kind, std::move(p_text));
}

void AiDebugChannel::diff_events(sim::Tick p_tick, const AiDebugSnapshot &p_now) {
	const auto vehicle_name = [&](int p_index) {
		const AiDebugVehicle *v = p_now.vehicle(p_index);
		return v != nullptr ? v->name : std::string("?");
	};
	for (const AiDebugBot &b : p_now.bots) {
		const AiDebugBot *was = last_.bot(b.slot);
		const bool moved_seat = was != nullptr ? (was->vehicle != b.vehicle || was->seat != b.seat) : b.vehicle >= 0;
		if (moved_seat && b.vehicle >= 0) {
			const std::string from = was != nullptr && was->vehicle >= 0 ? seat_text(was->vehicle, was->seat) + " to "
																		 : std::string("enters ");
			push(p_tick, b.slot, AiDebugEventKind::Seat,
					fmt("%s%s %s | %s", from.c_str(), seat_text(b.vehicle, b.seat).c_str(),
							vehicle_name(b.vehicle).c_str(), change_text(deciding_change(was, b)).c_str()));
		} else if (moved_seat && was != nullptr && was->vehicle >= 0) {
			push(p_tick, b.slot, AiDebugEventKind::GetOut,
					fmt("out of %s %s%s | %s", seat_text(was->vehicle, was->seat).c_str(),
							vehicle_name(was->vehicle).c_str(), was->drive.stuck ? " (stuck mark)" : "",
							change_text(deciding_change(was, b)).c_str()));
		}
		const AiDriveRecord &d = b.drive;
		if (!d.driver) {
			continue;
		}
		const AiDriveRecord *pd =
				was != nullptr && was->drive.driver && was->vehicle == b.vehicle ? &was->drive : nullptr;
		if (d.stuck && (pd == nullptr || !pd->stuck)) {
			push(p_tick, b.slot, AiDebugEventKind::Stuck,
					fmt("v%d %s marked stuck at %s, goal %s %.0f m away", b.vehicle, vehicle_name(b.vehicle).c_str(),
							at_text(b.position).c_str(), at_text(d.goal).c_str(), double(d.to_goal_m)));
		}
		if (pd != nullptr && d.path_requests > pd->path_requests) {
			push(p_tick, b.slot, AiDebugEventKind::PathRequest,
					fmt("v%d path request from %s to %s (%u so far)", b.vehicle, at_text(b.position).c_str(),
							at_text(d.goal).c_str(), unsigned(d.path_requests)));
		}
		if (pd != nullptr && d.path_failures > pd->path_failures) {
			push(p_tick, b.slot, AiDebugEventKind::PathFailed,
					fmt("v%d no path from %s to %s (%u failed so far)", b.vehicle, at_text(b.position).c_str(),
							at_text(d.goal).c_str(), unsigned(d.path_failures)));
		}
		if (pd != nullptr && pd->has_target && d.has_target && pd->has_goal && d.has_goal &&
				pd->path_requests == d.path_requests && core::vec::horizontal_distance(pd->goal, d.goal) < 0.5f &&
				core::vec::horizontal_distance(pd->target, d.target) > 1.0f) {
			push(p_tick, b.slot, AiDebugEventKind::Corner,
					fmt("v%d passed corner %s, next %s, %u corners ahead", b.vehicle, at_text(pd->target).c_str(),
							at_text(d.target).c_str(), unsigned(d.corner_count - d.current)));
		}
	}
}

void AiDebugChannel::publish(sim::Tick p_tick, const ServerView &p_view) {
	AiDebugSnapshot now;
	now.tick = p_tick;
	const bool recorded = building_tick_ == p_tick;
	if (recorded) {
		now.bots = std::move(building_);
	}
	building_.clear();
	std::sort(now.bots.begin(), now.bots.end(),
			[](const AiDebugBot &p_a, const AiDebugBot &p_b) { return p_a.slot < p_b.slot; });
	// WHY: the tick a debugger switches the channel on publishes no bots, and diffing against it would log every
	// seated bot as entering its seat.
	const bool continuous = last_.revision != 0 && last_.tick + 1u == p_tick && last_recorded_ && recorded;
	if (!continuous) {
		hulls_.clear();
	}
	if (const ServerVehicles *vehicles = p_view.server_vehicles(); vehicles != nullptr && vehicles->on()) {
		const std::span<const ServerVehicle> list = vehicles->vehicles();
		hulls_.resize(list.size());
		const sim::Tick window = sim::Tick(std::lround(kAiDebugWindowSeconds / double(sim::kTickSeconds)));
		for (size_t i = 0; i < list.size(); ++i) {
			const ServerVehicle &v = list[i];
			Hull &h = hulls_[i];
			if (!v.live) {
				h = Hull{};
				continue;
			}
			const LevelVehicleKind &kind = vehicles->level()->kinds[vehicles->level()->spawners[i].kind];
			const sim::VehicleState state = vehicles->world()->state(sim::VehicleSlot(i));
			const core::Transform hull = sim::vehicles::hull_transform(state.body.rotation, state.body.com_position);
			AiDebugVehicle d;
			d.index = uint16_t(i);
			d.name = short_name(kind.blueprint);
			d.hull_class = uint8_t(hull_class(kind));
			d.team = v.team;
			d.position = state.body.com_position;
			d.forward = hull.forward;
			d.right = hull.right;
			d.speed = core::vec::length(state.body.linear_velocity);
			d.seats = kind.seats;
			d.occupants = v.occupants;
			const uint8_t driver = v.occupants[0];
			d.driver = driver != net::kNoVehicleOccupant ? int(driver) : -1;
			d.bot_driven = d.driver >= 0 && p_view.bot(driver);
			const AiDebugBot *bot = d.bot_driven ? now.bot(d.driver) : nullptr;
			const AiDriveRecord *drive = bot != nullptr && bot->drive.driver ? &bot->drive : nullptr;
			const bool wanting = drive != nullptr && drive->wants_move;
			if (!h.anchored || core::vec::horizontal_distance(h.anchor, d.position) > kAiDebugStillMetres) {
				h.anchored = true;
				h.anchor = d.position;
				h.wanting_ticks = 0;
			}
			const int8_t mode = drive != nullptr ? drive->mode : int8_t(0);
			if (wanting) {
				++h.wanting_ticks;
				if (mode != 0 && h.mode != 0 && mode != h.mode) {
					h.flips.push_back(p_tick);
				}
				h.mode = mode != 0 ? mode : h.mode;
			}
			d.still_with_goal_s = ai_debug_seconds(h.wanting_ticks);
			while (!h.flips.empty() && p_tick - h.flips.front() > window) {
				h.flips.pop_front();
			}
			d.alternations = uint32_t(h.flips.size());
			now.vehicles.push_back(std::move(d));
		}
	}
	if (continuous) {
		diff_events(p_tick, now);
	}
	now.revision = last_.revision + 1u;
	last_ = now;
	last_recorded_ = recorded;
	{
		std::lock_guard lock(mutex_);
		shared_ = std::move(now);
		for (AiDebugEvent &e : pending_) {
			ring_.push_back(std::move(e));
		}
		while (ring_.size() > kAiDebugEventRing) {
			ring_.pop_front();
		}
	}
	pending_.clear();
	published_.store(last_.revision, std::memory_order_release);
}

bool AiDebugChannel::copy_snapshot(AiDebugSnapshot &r_out) const {
	std::lock_guard lock(mutex_);
	if (shared_.revision == r_out.revision) {
		return false;
	}
	r_out = shared_;
	return true;
}

uint64_t AiDebugChannel::copy_events(uint64_t p_after, std::vector<AiDebugEvent> &r_out) const {
	std::lock_guard lock(mutex_);
	uint64_t last = p_after;
	for (const AiDebugEvent &e : ring_) {
		if (e.seq > p_after) {
			r_out.push_back(e);
			last = e.seq;
		}
	}
	return last;
}

}
