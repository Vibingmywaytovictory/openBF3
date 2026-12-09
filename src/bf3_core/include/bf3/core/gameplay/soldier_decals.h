#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/soldier_sound.h"
#include "bf3/core/result.h"

#include <string>
#include <string_view>

namespace bf3::core::gameplay {

struct SoldierDecalDef {
	std::string splash_decal;
	float splash_ray_length = 0.0f;
	std::string pool_decal;
	float pool_ray_y_offset = 0.0f;
	float pool_ray_length = 0.0f;
};

Result<SoldierDecalDef> read_soldier_decals(const EbxResolver &p_db, std::string_view p_soldier = kMpSoldier);

}
