#pragma once

#include "bf3/core/res/res_types.h"
#include "bf3/core/result.h"
#include "bf3/core/superbundle_mount.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::core::res {

// SOURCE: notes R14-EN-probe-data D1: a light-probe record is four 4-vectors of floats, rows R, G, B and O.
inline constexpr size_t kEnlightenProbeRows = 4;
inline constexpr size_t kEnlightenProbeBytes = kEnlightenProbeRows * 16;
inline constexpr size_t kMaxEnlightenProbes = 1u << 20;

using EnlightenProbe = std::array<Vec4, kEnlightenProbeRows>;

struct StaticEnlightenDatabase {
	bool valid = false;
	// INFERRED: the two integers are the static light maps' size (notes R14-EN-probe-data D1).
	// Settle: the reader's use of them traced.
	uint32_t size_a = 0;
	uint32_t size_b = 0;
	std::vector<EnlightenProbe> probes;

	static ResError parse(Bytes p_payload, StaticEnlightenDatabase &r_out);
};

struct EnlightenDatabase {
	bool valid = false;
	bool dynamic = false;
	std::vector<std::string> probe_sets;
	uint32_t probe_count = 0;

	static ResError parse(Bytes p_payload, EnlightenDatabase &r_out);
};

struct EnlightenProbeSet {
	uint32_t count = 0;
	uint32_t start = 0;

	static ResError parse(Bytes p_payload, EnlightenProbeSet &r_out);
};

Result<StaticEnlightenDatabase> load_static_enlighten_database(const LevelMount &p_mount, std::string_view p_name);
Result<EnlightenDatabase> load_enlighten_database(const LevelMount &p_mount, std::string_view p_name);
Result<EnlightenProbeSet> load_enlighten_probe_set(const LevelMount &p_mount, std::string_view p_name);

}
