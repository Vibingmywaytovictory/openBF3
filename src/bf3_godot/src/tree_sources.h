#pragma once

#include "bf3/core/gameplay/weapon_def.h"
#include "bf3/present/presentation_events.h"
#include "bf3/render/tree_wind.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace bf3::host {
struct PresentationFrame;
}

namespace bf3::godot_side {

std::vector<bf3::render::TreeInfluence> tree_soldier_sources(
		const bf3::host::PresentationFrame *p_frame, uint64_t p_now_ns);
std::optional<bf3::render::TreeInfluence> tree_explosion_source(
		const bf3::core::gameplay::Explosion &p_explosion, const bf3::core::Vec3 &p_at);
const bf3::core::gameplay::WeaponDef *tree_weapon_def(size_t p_index,
		std::span<const bf3::core::gameplay::WeaponDef> p_defs,
		std::span<const bf3::core::gameplay::WeaponDef> p_vehicle_defs);
void tree_missile_sources(const bf3::host::PresentationFrame *p_frame,
		std::span<const bf3::core::gameplay::WeaponDef> p_defs,
		std::span<const bf3::core::gameplay::WeaponDef> p_vehicle_defs, std::vector<bf3::render::TreeInfluence> &r_out);
void tree_detonation_sources(std::span<const bf3::present::PresentEvent> p_events,
		std::span<const bf3::core::gameplay::WeaponDef> p_defs,
		std::span<const bf3::core::gameplay::WeaponDef> p_vehicle_defs, std::vector<bf3::render::TreeInfluence> &r_out);

}
