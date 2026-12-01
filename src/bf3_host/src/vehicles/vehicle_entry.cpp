#include "vehicle_entry.h"

#include "bf3/sim/command.h"

#include <algorithm>
#include <cmath>

namespace bf3::host {

// INFERRED: the eye is the feet plus the pose's eye height, and the body faces the view yaw on the ground plane.
// Settle: a note on the soldier eye point and body facing of the enter search.
EnterView enter_view(const sim::SoldierState &p_soldier, float p_eye_height) {
	EnterView out;
	out.eye = { p_soldier.position[0], p_soldier.position[1] + p_eye_height, p_soldier.position[2] };
	const float yaw = sim::yaw_radians(p_soldier.yaw);
	const float pitch = sim::pitch_radians(p_soldier.pitch);
	const float sy = std::sin(yaw), cy = std::cos(yaw), sp = std::sin(pitch), cp = std::cos(pitch);
	out.aim_forward = { sy * cp, sp, cy * cp };
	out.aim_up = { -sy * sp, cp, -cy * sp };
	out.body_forward = { sy, 0.0f, cy };
	return out;
}

// SOURCE: notes R10-E-entry C2 and its checker (score = K / d + 2.5 (f . u + 1) + 5 (1 - |n . u|), K 10).
// INFERRED: every vehicle takes K 10, as the class that takes 15 is not identified. Settle: that entity class.
float enter_score(const EnterView &p_view, const sim::Vec3 &p_centre) {
	const sim::Vec3 v = { p_centre[0] - p_view.eye[0], p_centre[1] - p_view.eye[1], p_centre[2] - p_view.eye[2] };
	const float d = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
	if (!(d > 0.0f)) {
		return 0.0f;
	}
	const auto dot = [&](const sim::Vec3 &p_a) { return (p_a[0] * v[0] + p_a[1] * v[1] + p_a[2] * v[2]) / d; };
	return 10.0f / d + 2.5f * (dot(p_view.aim_forward) + 1.0f) + 5.0f * (1.0f - std::fabs(dot(p_view.aim_up)));
}

// SOURCE: notes R10-E-entry A2 (a neutral vehicle or one of the rider's team).
bool team_admits(uint8_t p_vehicle_team, uint8_t p_rider_team) {
	return p_vehicle_team == 0 || p_vehicle_team == p_rider_team;
}

bool vehicle_empty(const std::array<uint8_t, net::kMaxVehicleSeats> &p_occupants) {
	return std::all_of(
			p_occupants.begin(), p_occupants.end(), [](uint8_t p_o) { return p_o == net::kNoVehicleOccupant; });
}

// SOURCE: notes R10-E-entry A (one test for the use key, the seat keys and every bot entry; the vehicle's own
// team, not its seats or crew, gates the entry).
bool may_take_seat(const LevelVehicleKind &p_kind, const LevelVehicleSpawner &p_spawner, const EntryVehicle &p_vehicle,
		uint8_t p_seat, const VehicleRider &p_rider) {
	if (p_seat >= p_kind.seats || p_seat >= p_vehicle.occupants.size() || p_seat >= p_kind.seat_defs.size() ||
			!p_vehicle.live || p_vehicle.condition == sim::vehicles::VehicleCondition::Destroyed) {
		return false;
	}
	if (!team_admits(p_vehicle.team, p_rider.team)) {
		return false;
	}
	// SOURCE: notes R10-E-entry A3 (an empty seat, or a human taking a bot's seat).
	if (p_vehicle.occupants[p_seat] != net::kNoVehicleOccupant && (p_rider.ai || !p_vehicle.ai_occupants[p_seat])) {
		return false;
	}
	const core::gameplay::VehicleSeatDef &seat = p_kind.seat_defs[p_seat];
	if (!p_rider.ai &&
			(seat.forbidden_for_human || (p_spawner.only_primary_entry && seat.entry_class != kPrimaryEntryClass))) {
		return false;
	}
	if (p_kind.max_players != -1) {
		int others = 0;
		for (size_t k = 0; k < p_vehicle.occupants.size(); ++k) {
			others += k != p_seat && p_vehicle.occupants[k] != net::kNoVehicleOccupant ? 1 : 0;
		}
		if (others >= p_kind.max_players) {
			return false;
		}
	}
	return true;
}

// SOURCE: notes R10-E-entry D1 (the first seat in EntryOrderNumber order that passes rule A; the loader keeps the
// seats in that order).
std::optional<uint8_t> entry_seat(const LevelVehicleKind &p_kind, const LevelVehicleSpawner &p_spawner,
		const EntryVehicle &p_vehicle, const VehicleRider &p_rider) {
	for (uint8_t k = 0; k < p_kind.seats; ++k) {
		if (may_take_seat(p_kind, p_spawner, p_vehicle, k, p_rider)) {
			return k;
		}
	}
	return std::nullopt;
}

// SOURCE: notes R10-E-entry D2 (the next seat after the current one in entry order that passes rule A, wrapping).
std::optional<uint8_t> next_entry_seat(const LevelVehicleKind &p_kind, const LevelVehicleSpawner &p_spawner,
		const EntryVehicle &p_vehicle, uint8_t p_from, const VehicleRider &p_rider) {
	for (uint8_t step = 1; step < p_kind.seats; ++step) {
		const uint8_t k = uint8_t((p_from + step) % p_kind.seats);
		if (may_take_seat(p_kind, p_spawner, p_vehicle, k, p_rider)) {
			return k;
		}
	}
	return std::nullopt;
}

// SOURCE: notes R10-E-entry B1 (ControllableEntityData.DefaultTeam, then the spawner's team when SetTeamOnSpawn).
uint8_t spawned_vehicle_team(
		const LevelVehicleKind &p_kind, const LevelVehicleSpawner &p_spawner, uint8_t p_spawner_team) {
	return p_spawner.set_team_on_spawn ? p_spawner_team : p_kind.default_team;
}

// SOURCE: notes R10-E-entry B2 and B5 (the first entrant's team, set before he is seated; a destroyed vehicle keeps
// its team).
std::optional<uint8_t> team_on_entry(const EntryVehicle &p_vehicle, const VehicleRider &p_rider) {
	if (p_vehicle.condition == sim::vehicles::VehicleCondition::Destroyed || !vehicle_empty(p_vehicle.occupants)) {
		return std::nullopt;
	}
	return p_rider.team;
}

// SOURCE: notes R10-E-entry B3 and B5 (back to DefaultTeam when the last occupant leaves and
// ResetTeamOnLastPlayerExits is set, never once destroyed).
std::optional<uint8_t> team_on_last_exit(const LevelVehicleKind &p_kind, const EntryVehicle &p_vehicle) {
	if (p_vehicle.condition == sim::vehicles::VehicleCondition::Destroyed || !p_kind.reset_team_on_last_exit ||
			!vehicle_empty(p_vehicle.occupants)) {
		return std::nullopt;
	}
	return p_kind.default_team;
}

}
