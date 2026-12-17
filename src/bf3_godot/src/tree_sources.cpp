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

std::optional<render::TreeInfluence> tree_explosion_source(
		const core::gameplay::Explosion &p_explosion, const core::Vec3 &p_at) {
	if (!p_explosion.present) {
		return std::nullopt;
	}
	return render::explosion_influence(p_at, p_explosion.shockwave_radius, p_explosion.shockwave_impulse);
}

const core::gameplay::WeaponDef *tree_weapon_def(size_t p_index, std::span<const core::gameplay::WeaponDef> p_defs,
		std::span<const core::gameplay::WeaponDef> p_vehicle_defs) {
	return p_index < p_defs.size()							  ? &p_defs[p_index]
			: p_index - p_defs.size() < p_vehicle_defs.size() ? &p_vehicle_defs[p_index - p_defs.size()]
															  : nullptr;
}

// SOURCE: notes R18-VG-treerem H4 and its checker: client trees bend from an explosion only through this one-frame
// kind-4 record, never from the server's explosion or missile impact path; a missile's record stays inert.
// INFERRED: a dud's source is its DudExplosion's, as the server blasts that one. Settle: whether a dud's explosion
// registers a vegetation source (notes R13-VG-nodes L1 read the explosion's).
void tree_detonation_sources(std::span<const present::PresentEvent> p_events,
		std::span<const core::gameplay::WeaponDef> p_defs, std::span<const core::gameplay::WeaponDef> p_vehicle_defs,
		std::vector<render::TreeInfluence> &r_out) {
	for (const present::PresentEvent &e : p_events) {
		if (e.kind != present::PresentKind::Detonation) {
			continue;
		}
		const core::gameplay::WeaponDef *def = tree_weapon_def(e.def, p_defs, p_vehicle_defs);
		if (def == nullptr) {
			continue;
		}
		const bool dud = (e.flags & present::flags::kDud) != 0;
		const std::optional<render::TreeInfluence> source =
				tree_explosion_source(dud ? def->projectile.dud_explosion : def->projectile.explosion,
						core::Vec3{ e.pos[0], e.pos[1], e.pos[2] });
		if (source) {
			r_out.push_back(*source);
		}
	}
}

}
