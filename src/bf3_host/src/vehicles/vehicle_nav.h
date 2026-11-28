#pragma once

#include "bf3/host/bot_fill.h"
#include "bf3/sim/nav.h"

#include <optional>

namespace bf3::host {

struct LevelVehicles;
struct LevelVehicleKind;

inline constexpr int kInfantryNavMap = 0;
inline constexpr int kVehicleNavMap = 1;

enum class HullClass : uint8_t { Light = 0, Heavy = 1 };

bool land_vehicle_kind(const LevelVehicleKind &p_kind);
HullClass hull_class(const LevelVehicleKind &p_kind);
float hull_trace_clearance(const LevelVehicleKind &p_kind);

std::optional<sim::NavParams> vehicle_nav_params(
		const sim::NavParams &p_soldier, const LevelVehicles &p_vehicles, HullClass p_class);

int ai_vehicle_mesh(const BotLevel &p_level);

}
