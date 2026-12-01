#pragma once

#include "bf3/host/level_vehicles.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/vehicles/vehicle_damage.h"

#include <array>
#include <cstdint>
#include <optional>

namespace bf3::host {

struct VehicleRider {
	uint8_t team = 0;
	bool ai = false;
};

struct EntryVehicle {
	bool live = false;
	uint8_t team = 0;
	sim::vehicles::VehicleCondition condition = sim::vehicles::VehicleCondition::Healthy;
	std::array<uint8_t, net::kMaxVehicleSeats> occupants{};
	std::array<bool, net::kMaxVehicleSeats> ai_occupants{};
};

bool team_admits(uint8_t p_vehicle_team, uint8_t p_rider_team);

bool vehicle_empty(const std::array<uint8_t, net::kMaxVehicleSeats> &p_occupants);

bool may_take_seat(const LevelVehicleKind &p_kind, const LevelVehicleSpawner &p_spawner, const EntryVehicle &p_vehicle,
		uint8_t p_seat, const VehicleRider &p_rider);

std::optional<uint8_t> entry_seat(const LevelVehicleKind &p_kind, const LevelVehicleSpawner &p_spawner,
		const EntryVehicle &p_vehicle, const VehicleRider &p_rider);

std::optional<uint8_t> next_entry_seat(const LevelVehicleKind &p_kind, const LevelVehicleSpawner &p_spawner,
		const EntryVehicle &p_vehicle, uint8_t p_from, const VehicleRider &p_rider);

uint8_t spawned_vehicle_team(
		const LevelVehicleKind &p_kind, const LevelVehicleSpawner &p_spawner, uint8_t p_spawner_team);

std::optional<uint8_t> team_on_entry(const EntryVehicle &p_vehicle, const VehicleRider &p_rider);

std::optional<uint8_t> team_on_last_exit(const LevelVehicleKind &p_kind, const EntryVehicle &p_vehicle);

}
