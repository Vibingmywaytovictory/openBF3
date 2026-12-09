#pragma once

#include "bf3/host/client_session.h"
#include "bf3/sim/sim_types.h"

#include <cstddef>
#include <cstdint>
#include <span>

namespace bf3::host {

struct MinimapVehicle {
	uint16_t spawner = 0;
	sim::Vec3 position{};
	float yaw = 0.0f;
};

size_t minimap_enemy_vehicles(const PresentationFrame &p_frame, uint8_t p_viewer_team, double p_render_ticks,
		std::span<MinimapVehicle> r_out);

}
