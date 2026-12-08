#pragma once

#include "bf3/core/ids.h"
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

// SOURCE: notes R15-EN-surfaces "Data fields" and checker C7: a terrain light-map tile is its world box, UvTransform
// and UvTranslation.
struct EnlightenTerrainTile {
	Vec3 min{};
	Vec3 max{};
	Vec4 uv_transform{};
	Vec2 uv_translation{};
};

// SOURCE: notes R15-EN-surfaces "Data fields" and checker C7: a static-mesh entry is the MeshAsset's instance GUID,
// the instance's right, up, forward and translation rows, UvTransform and UvTranslation.
struct EnlightenMeshInstance {
	Guid mesh;
	std::array<Vec3, 4> rows{};
	Vec4 uv_transform{};
	Vec2 uv_translation{};
};

struct EnlightenDatabase {
	bool valid = false;
	bool dynamic = false;
	std::vector<EnlightenTerrainTile> terrain_tiles;
	std::vector<EnlightenMeshInstance> mesh_instances;
	std::vector<std::string> probe_sets;
	uint32_t probe_count = 0;

	static ResError parse(Bytes p_payload, EnlightenDatabase &r_out);
};

// SOURCE: notes R15-EN-object-probe "Data fields" and checker C11: A takes local to world and B world to local, as
// rows with the point as a row vector; grid cell (i, j, k) is table entry (k ny + j) nx + i, relative to start.
struct EnlightenProbeSet {
	std::array<Vec4, 4> local_to_world{};
	std::array<Vec4, 4> world_to_local{};
	Vec3 box_min{};
	Vec3 box_max{};
	float blend_distance = 0.0f;
	std::array<uint32_t, 3> grid{};
	int32_t priority = 0;
	uint32_t count = 0;
	uint32_t start = 0;
	bool list = false;
	bool always_valid = false;
	std::vector<uint32_t> cells;
	std::vector<Vec3> positions;

	static ResError parse(Bytes p_payload, EnlightenProbeSet &r_out);
};

Result<StaticEnlightenDatabase> load_static_enlighten_database(const LevelMount &p_mount, std::string_view p_name);
Result<EnlightenDatabase> load_enlighten_database(const LevelMount &p_mount, std::string_view p_name);
Result<EnlightenProbeSet> load_enlighten_probe_set(const LevelMount &p_mount, std::string_view p_name);

}
