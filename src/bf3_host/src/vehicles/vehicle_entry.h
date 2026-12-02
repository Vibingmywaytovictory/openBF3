#pragma once

#include "bf3/host/level_vehicles.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/soldier_state.h"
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

// SOURCE: notes R10-E-entry C2 (vehicles within 20 m, at most 10, searched every 0.2 s).
inline constexpr float kEnterSearchRadius = 20.0f;
inline constexpr size_t kEnterSearchVehicles = 10;
inline constexpr sim::Tick kEnterSearchTicks = sim::seconds_to_ticks(0.2f);

struct EnterView {
	sim::Vec3 eye{};
	sim::Vec3 aim_forward{};
	sim::Vec3 aim_up{};
	sim::Vec3 body_forward{};
};

EnterView enter_view(const sim::SoldierState &p_soldier, float p_eye_height);

float enter_score(const EnterView &p_view, const sim::Vec3 &p_centre);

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
