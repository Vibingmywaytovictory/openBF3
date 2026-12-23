#include "bf3/host/vehicle_minimap.h"

#include "bf3/core/math.h"
#include "bf3/host/hud_feed.h"
#include "bf3/sim/commo.h"
#include "bf3/sim/vehicles/vehicle_armament.h"

#include <algorithm>

namespace bf3::host {

namespace {

const net::PlayerRow *player_row(const PresentationFrame &p_frame, uint8_t p_slot) {
	const size_t n = std::min<size_t>(p_frame.player_count, p_frame.players.size());
	for (size_t i = 0; i < n; ++i) {
		if (p_frame.players[i].slot == p_slot) {
			return &p_frame.players[i];
		}
	}
	return nullptr;
}

}

size_t minimap_vehicles(const PresentationFrame &p_frame, uint8_t p_viewer_team, double p_render_ticks,
		bool p_no_minimap_spotting, bool p_no_3d_spotting, std::span<MinimapVehicle> r_out) {
	if (p_viewer_team == 0) {
		return 0;
	}
	size_t out = 0;
	const size_t n = std::min<size_t>(p_frame.vehicle_count, p_frame.vehicles.size());
	for (size_t i = 0; i < n && out < r_out.size(); ++i) {
		const PresentedVehicle &v = p_frame.vehicles[i];
		// INFERRED: an exploded hull is no longer drawn, and a team-0 hull is no one's vehicle. Settle: a note on the
		// minimap's vehicle draw after a kill and its team test for a neutral hull.
		if (v.exploded || v.team == 0) {
			continue;
		}
		MinimapVehicle m;
		m.spawner = v.spawner;
		if (v.team == p_viewer_team) {
			// INFERRED: every alive friendly vehicle is drawn on the minimap, occupied or empty. Settle: footage of
			// empty friendly vehicles on the minimap.
			const PresentedVehiclePose pose = vehicle_pose_at(v, p_render_ticks);
			const core::Transform hull = sim::vehicles::hull_transform(pose.rotation, core::Vec3{});
			m.position = pose.com_position;
			m.yaw = forward_yaw_deg(hull.forward) * core::kDegToRadF;
			m.side = MinimapVehicleSide::Friendly;
			m.minimap = true;
			r_out[out++] = m;
			continue;
		}
		if (p_frame.vehicle_spots[i].vehicle != v.spawner) {
			continue;
		}
		// INFERRED: the driver soldier is the occupant of seat 0. Settle: a note naming the driver query of R2-E1 C.
		const uint8_t driver = v.seat_count > 0 ? v.occupants[0] : net::kNoVehicleOccupant;
		const sim::spotting::SpotState driver_state =
				driver < p_frame.spots.size() ? p_frame.spots[driver].state : sim::spotting::SpotState::None;
		const net::VehicleSpotRow &row = p_frame.vehicle_spots[i];
		const bool minimap = sim::commo::minimap_shows_enemy_vehicle(row.state, driver_state, p_no_minimap_spotting);
		uint8_t kind = 0;
		if (row.state == sim::spotting::SpotState::Active && row.spotter != sim::spotting::kNoSpotter) {
			const net::PlayerRow *spotter = player_row(p_frame, row.spotter);
			sim::commo::SpotKind k;
			k.active = true;
			k.spotter_known = true;
			k.spotter_team = spotter != nullptr ? spotter->team : uint8_t(0);
			k.spotter_leads_squad = spotter != nullptr && spotter->leader;
			// STAND-IN: the per-player flag that selects spotted kind 3 is not carried in PlayerRow. Settle: a note on
			// that player flag.
			k.spotter_flagged = false;
			kind = sim::commo::spotted_kind(k, p_viewer_team, p_no_3d_spotting);
		}
		if (!minimap && kind == 0) {
			continue;
		}
		const PresentedVehiclePose pose = vehicle_pose_at(v, p_render_ticks);
		const core::Transform hull = sim::vehicles::hull_transform(pose.rotation, core::Vec3{});
		m.position = pose.com_position;
		m.yaw = forward_yaw_deg(hull.forward) * core::kDegToRadF;
		m.side = MinimapVehicleSide::Enemy;
		m.minimap = minimap;
		m.spotted_kind = kind;
		r_out[out++] = m;
	}
	return out;
}

}
