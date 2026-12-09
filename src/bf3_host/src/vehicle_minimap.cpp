#include "bf3/host/vehicle_minimap.h"

#include "bf3/core/math.h"
#include "bf3/host/hud_feed.h"
#include "bf3/sim/commo.h"
#include "bf3/sim/vehicles/vehicle_armament.h"

#include <algorithm>

namespace bf3::host {

size_t minimap_enemy_vehicles(const PresentationFrame &p_frame, uint8_t p_viewer_team, double p_render_ticks,
		std::span<MinimapVehicle> r_out) {
	size_t out = 0;
	const size_t n = std::min<size_t>(p_frame.vehicle_count, p_frame.vehicles.size());
	for (size_t i = 0; i < n && out < r_out.size(); ++i) {
		const PresentedVehicle &v = p_frame.vehicles[i];
		// INFERRED: an exploded hull is no longer drawn, and a team-0 hull is no one's enemy. Settle: a note on the
		// minimap's vehicle draw after a kill and its team test for a neutral hull.
		if (v.exploded || v.team == 0 || p_viewer_team == 0 || v.team == p_viewer_team ||
				p_frame.vehicle_spots[i].vehicle != v.spawner) {
			continue;
		}
		// INFERRED: the driver soldier is the occupant of seat 0. Settle: a note naming the driver query of R2-E1 C.
		const uint8_t driver = v.seat_count > 0 ? v.occupants[0] : net::kNoVehicleOccupant;
		const sim::spotting::SpotState driver_state =
				driver < p_frame.spots.size() ? p_frame.spots[driver].state : sim::spotting::SpotState::None;
		// STAND-IN: SyncedBFSettings.NoMinimapSpotting is not read and stays off. Settle: read it from the level.
		if (!sim::commo::minimap_shows_enemy_vehicle(p_frame.vehicle_spots[i].state, driver_state, false)) {
			continue;
		}
		const PresentedVehiclePose pose = vehicle_pose_at(v, p_render_ticks);
		const core::Transform hull = sim::vehicles::hull_transform(pose.rotation, core::Vec3{});
		r_out[out++] = MinimapVehicle{ v.spawner, pose.com_position, forward_yaw_deg(hull.forward) * core::kDegToRadF };
	}
	return out;
}

}
