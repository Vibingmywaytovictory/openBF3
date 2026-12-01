#include "vehicle_entry.h"

#include <algorithm>

namespace bf3::host {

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
