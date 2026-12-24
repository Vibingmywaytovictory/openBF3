#pragma once

#include "bf3/anim/skinning.h"
#include "bf3/render/mesh_prep.h"

#include <span>
#include <string>
#include <vector>

namespace bf3::render {

struct WeaponDetailResult {
	bool applied = false;
	size_t triangles_before = 0;
	size_t triangles_after = 0;
	std::string error;
};

// WHY: the detail is cut from the mesh the install holds at load, so no decoded vertex is stored or shipped, and it
// runs after the cache so the cached blob stays the retail mesh.
// WHY: tape and cloth are wound over the solid parts, and must stay over them once both are smoothed.
enum class DetailSurface { Retail, Solid, Wrap };

WeaponDetailResult apply_weapon_detail(
		PreparedMesh &r_mesh, std::span<const anim::SkinBind> p_binds, std::span<const DetailSurface> p_surfaces);

}
