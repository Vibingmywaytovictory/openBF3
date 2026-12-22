#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/ids.h"
#include "bf3/core/level/level_transform.h"
#include "bf3/core/math.h"
#include "bf3/core/res/dx_texture.h"
#include "bf3/core/res/enlighten.h"
#include "bf3/core/result.h"
#include "bf3/render/light_probe.h"
#include "bf3/render/object_probe.h"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bf3::core {
class LevelMount;
}
namespace bf3::render {

inline constexpr std::string_view kSurfaceLightGlobal = "bf3_surface_light";
inline constexpr std::string_view kLightMapGlobal = "bf3_light_map";
inline constexpr std::string_view kLightMapLumaGlobal = "bf3_light_map_luma";
inline constexpr std::string_view kLightMapChromaGlobal = "bf3_light_map_chroma";
inline constexpr std::string_view kLightMapDirectionGlobal = "bf3_light_map_direction";
inline constexpr std::string_view kLightMapSkyVisibilityGlobal = "bf3_light_map_sky_visibility";
inline constexpr std::string_view kTerrainTilesGlobal = "bf3_terrain_light_tiles";
inline constexpr std::string_view kTerrainTileCountGlobal = "bf3_terrain_light_tile_count";
inline constexpr std::array<std::string_view, 3> kObjectProbeInstance{ "bf3_object_probe_r", "bf3_object_probe_g",
	"bf3_object_probe_b" };
inline constexpr std::string_view kObjectProbeVisibilityInstance = "bf3_object_probe_o";
inline constexpr std::string_view kLightMapUvInstance = "bf3_light_map_uv";
inline constexpr std::string_view kLightMapOffsetInstance = "bf3_light_map_offset";
inline constexpr std::string_view kLightMapClampInstance = "bf3_light_map_clamp";
inline constexpr std::string_view kDecalSurfaceLightGlobal = "bf3_decal_surface_light";
inline constexpr std::string_view kDecalSurfaceLightBase = "decal_light_base";
inline constexpr std::string_view kDecalSurfaceLightUv = "bf3_decal_light_uv";
inline constexpr std::string_view kTerrainLightClampGlobal = "bf3_terrain_light_clamp";
inline constexpr std::string_view kTerrainPatchTilesUniform = "bf3_terrain_patch_tiles";
inline constexpr std::string_view kTerrainPatchGridUniform = "bf3_terrain_patch_grid";
inline constexpr std::string_view kTerrainPatchShapeUniform = "bf3_terrain_patch_shape";
inline constexpr std::string_view kTerrainPatchLocalXUniform = "bf3_terrain_patch_local_x";
inline constexpr std::string_view kTerrainPatchLocalZUniform = "bf3_terrain_patch_local_z";
inline constexpr uint32_t kTerrainTileTexels = 3;
inline constexpr std::string_view kSurfaceLightNormal = "bf3_mapped_normal";
inline constexpr std::string_view kLightMapLumaBinding = "texture_lightMapIrradianceLumaTexture";
inline constexpr std::array<std::pair<std::string_view, std::string_view>, 4> kLightMapBindings{ {
		{ kLightMapLumaBinding, kLightMapLumaGlobal },
		{ "texture_lightMapIrradianceChromaTexture", kLightMapChromaGlobal },
		{ "texture_lightMapDirectionTexture", kLightMapDirectionGlobal },
		{ "texture_lightMapSkyVisibilityTexture", kLightMapSkyVisibilityGlobal },
} };

enum class EnlightenType : uint8_t {
	Dynamic = 0,
	LightProbe = 1,
	Static = 2,
};

struct LightMapTexture {
	std::string name;
	core::res::TextureFormat format = core::res::TextureFormat::Dxt1;
	uint32_t width = 0;
	uint32_t height = 0;
	uint32_t mips = 0;
};

struct LightMapDatabase {
	std::string database;
	std::string partner;
	LightMapTexture chroma, luma, direction, sky_visibility;
	std::vector<core::res::EnlightenTerrainTile> tiles;
	std::vector<core::res::EnlightenMeshInstance> instances;

	bool textured() const;
};

struct LightMapAtlasRect {
	uint32_t x = 0;
	uint32_t y = 0;
	uint32_t width = 0;
	uint32_t height = 0;
};

struct LightMapAtlas {
	uint32_t width = 0;
	uint32_t height = 0;
	std::vector<std::optional<LightMapAtlasRect>> rects;
};

struct LightMapSet {
	bool on = false;
	std::vector<LightMapDatabase> databases;
	int32_t terrain = -1;
	LightMapAtlas atlas;
	std::vector<std::string> notes;
};

struct LightMapEntry {
	uint32_t database = 0;
	uint32_t entry = 0;

	bool operator==(const LightMapEntry &) const = default;
};

struct LightMapImage {
	uint32_t width = 0;
	uint32_t height = 0;
	std::vector<std::array<float, 4>> texels;
};

struct LightMapImages {
	LightMapImage chroma, luma, direction, sky_visibility;
};

core::Result<LightMapSet> read_light_maps(
		const core::EbxResolver &p_db, const core::LevelMount &p_mount, const GlobalProbe &p_global);

core::Result<std::vector<LightMapImages>> load_light_map_images(
		const core::LevelMount &p_mount, const LightMapSet &p_set);

std::optional<LightMapEntry> match_light_map(
		const LightMapSet &p_set, const core::Guid &p_mesh, const core::level::LevelTransform &p_transform);

core::Result<LightMapImages> load_light_map_atlas(const core::LevelMount &p_mount, const LightMapSet &p_set);

const core::res::EnlightenMeshInstance *light_map_entry(const LightMapSet &p_set, const LightMapEntry &p_entry);

LightMapAtlas plan_light_map_atlas(const std::vector<LightMapDatabase> &p_databases);

std::array<float, 2> atlas_uv(const LightMapAtlasRect &p_rect, const LightMapAtlas &p_atlas, float p_u, float p_v);

std::array<float, 4> atlas_clamp(const LightMapAtlasRect &p_rect, const LightMapAtlas &p_atlas);

LightMapImage pack_light_map_atlas(const LightMapAtlas &p_atlas, const std::vector<LightMapImages> &p_images,
		LightMapImage LightMapImages::*p_map);

std::array<float, 4> sample_light_map(const LightMapImage &p_image, float p_u, float p_v);

std::array<float, 4> sample_light_map_clamped(
		const LightMapImage &p_image, float p_u, float p_v, const std::array<float, 4> &p_clamp);

struct TerrainPatchAxes {
	std::array<float, 4> local_x{};
	std::array<float, 4> local_z{};
};

int32_t terrain_tile_at(const LightMapSet &p_set, float p_x, float p_z);
// SOURCE: notes R17-EN-lm-decals D3 and R17-EN-lm-multi M5: the patch-tile table holds a tile index or -1 for none.
// The shader decodes the float texel with floor(x + 0.5), so -1 stays negative (no hit) and a tile k stays k.
int32_t terrain_patch_tile_decode(float p_stored);
std::vector<int16_t> terrain_patch_tiles(const LightMapSet &p_set, const std::array<float, 2> &p_origin,
		float p_patch, uint32_t p_columns, uint32_t p_rows, const core::level::LevelTransform &p_transform);
TerrainPatchAxes terrain_patch_local_axes(const core::level::LevelTransform &p_transform);
std::optional<std::array<float, 3>> terrain_light_map_irradiance(const LightMapSet &p_set,
		const std::vector<LightMapImages> &p_images, int32_t p_tile, float p_x, float p_z, float p_normal_y);

std::array<float, 2> light_map_uv(const core::res::EnlightenMeshInstance &p_entry, float p_u, float p_v);

std::array<float, 3> mesh_light_map_irradiance(
		const LightMapImages &p_images, float p_u, float p_v, const core::Vec3 &p_normal);

std::array<float, 4> target3_rgbm(const std::array<float, 3> &p_e);

std::array<float, 3> target3_round_trip(const std::array<float, 3> &p_e);

std::vector<std::array<float, 4>> terrain_tile_texels(const LightMapSet &p_set);

std::array<float, 4> terrain_light_clamp(const LightMapSet &p_set);

struct LevelScenePlan;
struct SceneInstancePlan;
struct SurfaceShader;

bool has_light_map_variant(const SurfaceShader &p_shader);

struct ObjectSurfaceLight {
	bool probe = false;
	ProbeRows rows{};
	bool light_map = false;
	core::res::Vec4 uv_transform{};
	core::res::Vec2 uv_translation{};
	std::array<float, 4> uv_clamp{};
};

core::Vec3 instance_probe_position(const LevelScenePlan &p_plan, const SceneInstancePlan &p_instance);

ObjectSurfaceLight instance_surface_light(const LevelScenePlan &p_plan, const SceneInstancePlan &p_instance);

std::string terrain_light_map_sampler_hints();

std::string surface_light_head(bool p_decal_rows = false, bool p_terrain = false);

std::string decal_surface_light_fragment();

std::string decal_surface_light_vertex();

std::string surface_light_vertex();

std::string surface_light_map_branch(std::string_view p_radiosity_uv = "bf3_radiosity_uv");

std::string surface_light_fragment(std::string_view p_normal, bool p_light_map, std::string_view p_light_map_gate = {},
		bool p_record_flag = false, bool p_decal_rows = false);

std::string edge_light_map_head();

std::string edge_light_map_fragment();

std::string terrain_light_fragment(std::string_view p_world_normal);

bool replaces_sky_ambient(std::string_view p_code);
}
