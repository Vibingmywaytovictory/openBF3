#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/math.h"
#include "bf3/core/res/enlighten.h"
#include "bf3/core/result.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace bf3::core {
class LevelMount;
}
namespace bf3::core::level {
class World;
}

namespace bf3::render {

struct ProbeDatabase {
	std::string database;
	std::string partner;
	int64_t priority = 0;
	bool dynamic = false;
	uint32_t probe_count = 0;
};

struct GlobalProbe {
	bool runtime_enable = true;
	bool probe_enable = true;
	bool environment_enable = true;
	bool light_maps_enable = true;
	bool probe_jobs = true;
	bool probe_force_update = false;
	bool sky_visibility_pass = false;
	std::vector<ProbeDatabase> databases;
	int32_t chosen = -1;
	std::string probe_set;
	uint32_t record = 0;
	bool on = false;
	core::res::EnlightenProbe rows{};
	std::vector<std::string> notes;
};

core::Result<GlobalProbe> read_global_probe(
		const core::EbxResolver &p_db, const core::level::World &p_world, const core::LevelMount &p_mount);

std::array<float, 3> probe_irradiance(const GlobalProbe &p_probe, const core::Vec3 &p_normal);

}
