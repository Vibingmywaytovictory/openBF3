#pragma once

#include "bf3/core/math.h"
#include "bf3/core/res/enlighten.h"
#include "bf3/core/result.h"
#include "bf3/render/light_probe.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace bf3::core {
class LevelMount;
}

namespace bf3::render {

using ProbeRows = core::res::EnlightenProbe;

struct ProbeVolume {
	std::string name;
	core::res::EnlightenProbeSet set;
	uint32_t records = 0;
};

struct ProbeField {
	bool on = false;
	ProbeRows global{};
	std::vector<ProbeVolume> volumes;
	std::vector<ProbeRows> records;
	std::vector<std::string> notes;
};

struct ProbeWeight {
	uint32_t volume = 0;
	float weight = 0.0f;
	bool inside = false;
};

struct ProbeSample {
	ProbeRows rows{};
	std::vector<ProbeWeight> weights;
	float global_weight = 0.0f;
};

core::Result<ProbeField> read_probe_field(const GlobalProbe &p_global, const core::LevelMount &p_mount);

ProbeSample sample_probe_field(const ProbeField &p_field, const core::Vec3 &p_position);

ProbeRows nearest_authored_probe(const ProbeField &p_field, const core::Vec3 &p_position);

std::array<float, 3> probe_irradiance(const ProbeRows &p_rows, const core::Vec3 &p_normal);

}
