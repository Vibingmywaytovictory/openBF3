#pragma once

#include "bf3/anim/skinning.h"
#include "bf3/render/mesh_prep.h"

#include <span>
#include <string>
#include <string_view>

namespace bf3::render {

struct WeaponDetailResult {
	bool applied = false;
	size_t triangles_before = 0;
	size_t triangles_after = 0;
	std::string error;
};

bool has_weapon_detail(std::string_view p_mesh);

// WHY: the detail is cut from the mesh the install holds at load, so no decoded vertex is stored or shipped, and it
// runs after the cache so the cached blob stays the retail mesh.
WeaponDetailResult apply_weapon_detail(PreparedMesh &r_mesh, std::span<const anim::SkinBind> p_binds);

}
