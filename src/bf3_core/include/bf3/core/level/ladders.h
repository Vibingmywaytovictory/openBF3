#pragma once

#include "bf3/core/math.h"
#include "bf3/core/result.h"

#include <cstddef>
#include <string>
#include <vector>

namespace bf3::core::level {

class LoadedLevel;
class World;

inline constexpr size_t kMaxLadders = 256;

struct LadderPlacement {
	std::string res;
	Transform frame;
	Vec3 local_min{};
	Vec3 local_max{};
	size_t triangles = 0;
};

struct LadderRead {
	std::vector<LadderPlacement> ladders;
	size_t hidden = 0;
	size_t unbuilt = 0;
};

Result<LadderRead> read_ladders(const LoadedLevel &p_level, const World &p_world);
}
