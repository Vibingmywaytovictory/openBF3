#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/ids.h"
#include "bf3/core/level/level_transform.h"
#include "bf3/core/math.h"
#include "bf3/core/res/enlighten.h"
#include "bf3/core/result.h"
#include "bf3/render/light_probe.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::core {
class LevelMount;
}
namespace bf3::render {

enum class EnlightenType : uint8_t {
	Dynamic = 0,
	LightProbe = 1,
	Static = 2,
};

struct LightMapSet {
	bool on = false;
	std::string database;
	std::string chroma, luma, direction, sky_visibility;
	std::vector<core::res::EnlightenTerrainTile> tiles;
	std::vector<core::res::EnlightenMeshInstance> instances;
	std::vector<std::string> notes;
};

struct LightMapImage {
	uint32_t width = 0;
	uint32_t height = 0;
	std::vector<std::array<float, 4>> texels;
};

struct LightMapImages {
	LightMapImage chroma, luma, direction;
};

core::Result<LightMapSet> read_light_maps(
		const core::EbxResolver &p_db, const core::LevelMount &p_mount, const GlobalProbe &p_global);

core::Result<LightMapImages> load_light_map_images(const core::LevelMount &p_mount, const LightMapSet &p_set);

std::optional<uint32_t> match_light_map(
		const LightMapSet &p_set, const core::Guid &p_mesh, const core::level::LevelTransform &p_transform);

std::array<float, 4> sample_light_map(const LightMapImage &p_image, float p_u, float p_v);

std::optional<std::array<float, 3>> terrain_light_map_irradiance(
		const LightMapSet &p_set, const LightMapImages &p_images, float p_x, float p_z, float p_normal_y);

std::array<float, 2> light_map_uv(const core::res::EnlightenMeshInstance &p_entry, float p_u, float p_v);

std::array<float, 3> mesh_light_map_irradiance(
		const LightMapImages &p_images, float p_u, float p_v, const core::Vec3 &p_normal);

std::array<float, 3> target3_round_trip(const std::array<float, 3> &p_e);

}
