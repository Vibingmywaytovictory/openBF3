#include "bf3/core/gameplay/soldier_decals.h"

#include "ebx_fields.h"

#include <vector>

namespace bf3::core::gameplay {

using detail::Fields;

Result<SoldierDecalDef> read_soldier_decals(const EbxResolver &p_db, std::string_view p_soldier) {
	Fields f(p_db);
	const EbxPartition *part = p_db.partition_by_name(p_soldier);
	if (part == nullptr) {
		return make_error(std::string(p_soldier) + ": partition not found");
	}
	const std::vector<EbxInstance> components = part->instances_of("SoldierDecalComponentData");
	if (components.size() != 1) {
		return make_error(std::string(p_soldier) + ": " + std::to_string(components.size()) +
				" SoldierDecalComponentData, expected one");
	}
	const EbxStruct c = components.front().data();
	const auto decal = [&](std::string_view p_field) {
		const std::optional<EbxRef> r = f.ref(c, p_field);
		if (!r || r->is_null()) {
			f.fail(f.where(c, p_field) + ": no decal");
			return std::string();
		}
		return f.target_partition(*part, *r);
	};
	SoldierDecalDef out;
	out.splash_decal = decal("SplashDecal");
	out.splash_ray_length = f.f32(c, "SplashRayLength");
	out.pool_decal = decal("PoolDecal");
	out.pool_ray_y_offset = f.f32(c, "PoolRayYOffset");
	out.pool_ray_length = f.f32(c, "PoolRayLength");
	if (!f.ok()) {
		return f.error();
	}
	return out;
}

}
