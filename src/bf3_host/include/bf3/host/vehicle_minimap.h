#pragma once

#include "bf3/host/client_session.h"
#include "bf3/sim/sim_types.h"

#include <cstddef>
#include <cstdint>
#include <span>

namespace bf3::host {

enum class MinimapVehicleSide : uint8_t { Friendly = 0, Enemy = 1 };

struct MinimapVehicle {
	uint16_t spawner = 0;
	sim::Vec3 position{};
	float yaw = 0.0f;
	MinimapVehicleSide side = MinimapVehicleSide::Enemy;
	bool minimap = false;
	uint8_t spotted_kind = 0;
};

size_t minimap_vehicles(const PresentationFrame &p_frame, uint8_t p_viewer_team, double p_render_ticks,
		bool p_no_minimap_spotting, bool p_no_3d_spotting, std::span<MinimapVehicle> r_out);

}
