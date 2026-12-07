#include "tree_sources.h"

#include "bf3/host/client_session.h"
#include "bf3/host/presented_vehicle.h"

#include <array>
#include <span>

namespace bf3::godot_side {

namespace render = bf3::render;

// INFERRED: every living soldier, the local one too, is a source; seated ones are not. Settle: the soldier code that
// registers the source traced (notes R13-VG-nodes L1 names its owner inferred-strong).
std::vector<render::TreeInfluence> tree_soldier_sources(const host::PresentationFrame *p_frame, uint64_t p_now_ns) {
	std::vector<render::TreeInfluence> out;
	if (p_frame == nullptr || !p_frame->valid) {
		return out;
	}
	const auto at = [](const bf3::sim::Vec3 &p_v) { return bf3::core::Vec3{ p_v[0], p_v[1], p_v[2] }; };
	const std::span<const host::PresentedVehicle> vehicles(p_frame->vehicles.data(), p_frame->vehicle_count);
	if (host::present_own_alive(*p_frame) && !host::vehicle_seat_of(vehicles, p_frame->stats.slot)) {
		out.push_back(render::soldier_influence(at(p_frame->own_curr.position)));
	}
	std::array<host::PresentedSoldier, bf3::net::kMaxSlots> others{};
	const size_t n = host::present_others(*p_frame, p_now_ns, others);
	for (size_t i = 0; i < n; ++i) {
		if (others[i].mode != bf3::sim::MoveMode::Dead && !host::vehicle_seat_of(vehicles, others[i].slot)) {
			out.push_back(render::soldier_influence(at(others[i].position)));
		}
	}
	return out;
}

}
