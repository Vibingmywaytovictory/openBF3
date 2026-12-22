#pragma once

#include "bf3/core/cache/cached_convert.h"
#include "bf3/core/level/census.h"
#include "bf3/core/level/level_transform.h"
#include "bf3/core/math.h"
#include "bf3/core/result.h"
#include "bf3/render/edge_light_map.h"
#include "bf3/render/level_lights.h"
#include "bf3/render/light_probe.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/screen_effect.h"
#include "bf3/render/look_materials.h"
#include "bf3/render/material_lookup.h"
#include "bf3/render/mesh_cache.h"
#include "bf3/render/object_probe.h"
#include "bf3/render/placed_decals.h"
#include "bf3/render/roads.h"
#include "bf3/render/surface_decals.h"
#include "bf3/render/surface_light.h"
#include "bf3/render/terrain_look.h"
#include "bf3/render/terrain_scatter.h"
#include "bf3/render/texture_prep.h"
#include "bf3/render/tree_wind.h"
#include "bf3/render/water.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace bf3::core {
class Cache;
class EbxResolver;
class LevelMount;
}
namespace bf3::core::level {
class LoadedLevel;
class World;
struct MeshCensus;
}

namespace bf3::render {

struct SceneMeshRequest {
	std::string res;
	MeshRequest request;
	std::vector<uint32_t> variants;
};
std::vector<SceneMeshRequest> scene_mesh_requests(const core::level::MeshCensus &p_census);

enum class SceneLook : uint8_t {
	M1,
	L1,
};

struct ScenePlanOptions {
	bool include_hidden_start = false;
	uint32_t max_lod = 0;
	bool include_terrain = true;
	SceneLook look = SceneLook::L1;

	const core::LevelMount *mount = nullptr;
};

struct SceneTerrainPlan {
	uint32_t object = 0;
	std::string asset;
	core::level::LevelTransform transform;
	// STAND-IN: the flat terrain's colour where no terrain look is drawn. Settle: every terrain's look drawn.
	std::array<float, 3> color{ 0.36f, 0.33f, 0.27f };
	std::vector<SceneTerrainCombo> combos;
	std::optional<TerrainSurfaceLanes> surface;
	SceneScatterPlan scatter;
	std::vector<SceneDecalShader> decals;
	std::vector<SceneWaterShader> water;
	std::vector<SceneWaterShader> surface_decals;
};
struct SceneTerrainOptions {
	// STAND-IN: the drawn terrain grid is about 4 m apart. Settle: the heightfield drawn at its own finest spacing.
	float spacing = 4.0f;
};

struct SceneTexturePlan {
	std::string name;
	TextureRole role = TextureRole::Color;
};

struct SceneMaterialPlan {
	MaterialSlot slot;
	std::vector<int32_t> textures;

	int32_t albedo = -1;
	int32_t normal = -1;
	bool alpha_test = false;
	bool double_sided = false;

	uint8_t albedo_uv = kLookUv0;
	float albedo_scale = 1.0f;
	uint8_t normal_uv = kLookUv0;
	float normal_scale = 1.0f;
	bool blend = false;
	bool glass = false;
	bool edge_model = false;
	std::optional<LookMaterial> look;
	std::vector<int32_t> layers;
	int32_t program = -1;
	std::vector<int32_t> program_textures;
	int32_t glow_program = -1;
	std::vector<int32_t> glow_program_textures;
};

inline constexpr uint32_t kSceneUndrawnMaterial = 0xFFFFFFFFu;

struct SceneUndrawnMaterial {
	MaterialSlot slot;
	std::string refusal;
};

struct SceneMeshPlan {
	uint32_t request = 0;
	uint32_t census_mesh = 0;
	std::vector<uint16_t> hidden_parts;
	std::optional<std::array<core::Vec3, 3>> bake;
	std::vector<uint32_t> surface_materials;
	// SOURCE: notes R21-EN-forward32 checker 4, 7: the composite plain draw sets only the probe slot and ignores
	// the light-map entry; rigid and skinned plain draws take the light map when the instance has an entry.
	bool composite = false;
	// SOURCE: notes R21-EN-forward32 A3, A8: a rigid/skinned Static draw without a light-map entry takes the probe
	// variant, or None when probes are off; this is the same slot's material for that draw.
	std::vector<uint32_t> fallback_materials;
	bool world_kind = false;
	uint32_t instances = 0;
	core::Guid asset;
	std::optional<std::array<core::Vec3, 2>> local_box;
	EnlightenType enlighten_type = EnlightenType::Dynamic;
	MeshLod lod;
	bool edge_model = false;
};

struct EdgeBuildingPlan {
	std::string building;
	std::string resource;
	uint32_t max_instance_count = 0;
	EdgeModelTable table;
	std::vector<core::res::Vec4> light_map_uvs;
	std::vector<uint32_t> mesh;
};

inline constexpr uint32_t kNoEdgeInstance = 0xFFFFFFFFu;

struct EdgePlacementPlan {
	uint32_t asset = 0;
	uint32_t instance = kNoEdgeInstance;
	core::level::LevelTransform transform;
	std::optional<LightMapEntry> light_map;
	bool visible_at_start = true;
	// SOURCE: notes R21-MT-edgedraw L2 and checker 12: no active-list creator was found; empty ranges draw nothing
	// when use_active_list is set, while the default false draws all slots as a STAND-IN until a source is traced.
	bool use_active_list = false;
	std::vector<EdgeActiveRange> active_ranges;
};

struct EdgeModelPlan {
	std::vector<EdgeBuildingPlan> assets;
	std::vector<EdgePlacementPlan> placements;
	uint64_t asset_slots = 0;
	uint64_t placed_slots = 0;
};

inline constexpr uint32_t kNoSceneDrivers = 0xFFFFFFFFu;
inline constexpr uint32_t kNoSceneTree = 0xFFFFFFFFu;

struct SceneInstancePlan {
	uint32_t mesh = 0;
	core::level::LevelTransform transform;
	bool visible_at_start = true;
	uint32_t drivers = kNoSceneDrivers;
	uint32_t tree = kNoSceneTree;
	std::optional<LightMapEntry> light_map;
	bool casts_sun_shadow = true;
	bool screen_culled = false;
};

// STAND-IN: the plain look's sun, sky and fog defaults below, for a level with no visual environment.
// Settle: such a level drawn against retail.
struct SceneEnvironment {
	bool from_data = false;
	core::Vec3 sun_direction{ -0.35f, -0.8f, 0.45f };
	core::Vec3 sun_color{ 1.0f, 0.96f, 0.9f };
	float sun_energy = 1.0f;
	core::Vec3 sky_color{ 0.45f, 0.55f, 0.7f };
	core::Vec3 ground_color{ 0.25f, 0.24f, 0.22f };
	float ambient_energy = 0.6f;
	float fog_start = 0.0f;
	float fog_end = 0.0f;
	core::Vec3 fog_color{ 0.6f, 0.65f, 0.7f };
};

struct SceneSkyEnvmap {
	std::string name;
	int32_t texture = -1;
	bool srgb = false;
};

struct LevelScenePlan {
	std::vector<SceneMeshRequest> requests;
	std::vector<SceneMeshPlan> meshes;
	std::vector<SceneInstancePlan> instances;
	std::vector<core::level::LogicDriverRef> drivers;
	std::vector<std::vector<uint32_t>> driver_sets;
	std::vector<SceneMaterialPlan> materials;
	std::vector<SceneTexturePlan> textures;
	std::vector<std::shared_ptr<const GraphProgram>> programs;
	std::vector<SceneUndrawnMaterial> undrawn;
	std::vector<SceneTerrainPlan> terrains;
	SceneEnvironment environment;
	std::vector<std::pair<std::string, std::string>> failures;
	double seconds = 0.0;
	SceneLook look = SceneLook::L1;
	LookStats look_stats;

	LookEnvironment look_environment;
	GlobalProbe probe;
	ProbeField probe_field;
	LightMapSet light_maps;
	LevelTrees trees;
	int32_t sky_panorama = -1, sky_panorama_alpha = -1, sky_gradient = -1;
	std::vector<SceneSkyEnvmap> sky_envmaps;
	SceneTerrainTexture custom_envmap;
	std::vector<std::pair<std::string, int32_t>> look_textures;
	std::map<std::string, bool> look_texture_srgb;
	std::vector<ScreenEffectProgram> screen_effects;
	PlacedDecalPlan placed_decals;
	SceneLightPlan lights;
	EdgeModelPlan edges;
};
core::Result<LevelScenePlan> plan_level_scene(const core::EbxResolver &p_resolver, const core::level::World &p_world,
		const core::level::MeshCensus &p_census, const ScenePlanOptions &p_options = {});
core::Result<LevelScenePlan> plan_level_scene(const core::level::LoadedLevel &p_level, const core::level::World &p_world,
		const core::level::MeshCensus &p_census, const ScenePlanOptions &p_options = {});

struct PreparedSceneMesh {
	uint32_t mesh = 0;
	PreparedMesh lod0;
	uint32_t lod0_index = 0;
	std::vector<std::pair<uint32_t, PreparedMesh>> lods;
	core::CachedItem item;
};

core::Result<PreparedSceneMesh> prepare_scene_mesh(core::Cache *p_cache, const core::LevelMount &p_mount, const LevelScenePlan &p_plan,
		uint32_t p_mesh, const PreparedMeshSet &p_blob);

core::Result<CachedMesh> load_scene_request(core::Cache *p_cache, const core::LevelMount &p_mount, const LevelScenePlan &p_plan, uint32_t p_request);

core::Result<PreparedTexture> prepare_scene_texture(const core::LevelMount &p_mount, const LevelScenePlan &p_plan, uint32_t p_texture);

struct PreparedTerrain {
	PreparedMesh mesh;
	std::optional<TerrainLook> look;
	std::string look_error;
	std::shared_ptr<const TerrainScatter> scatter;
	std::vector<std::pair<std::string, std::string>> scatter_failures;
	std::shared_ptr<const TerrainDetailSource> detail;
	TerrainDecalStats decals;
	TerrainWaterStats water;
	TerrainSurfaceDecalStats surface_decals;
};

core::Result<PreparedTerrain> prepare_scene_terrain(const core::LevelMount &p_mount, const LevelScenePlan &p_plan,
		uint32_t p_terrain, const SceneTerrainOptions &p_options = {});

uint64_t estimate_scene_bytes(const LevelScenePlan &p_plan, const core::LevelMount &p_mount);

struct SceneLaneOptions {
	unsigned lanes = 8;
	unsigned texture_lanes = 6;

	uint64_t max_inflight_bytes = 256ull << 20;
};

class SceneSink {
public:
	virtual ~SceneSink() = default;
	virtual void mesh(PreparedSceneMesh &&p_mesh, uint64_t p_bytes) = 0;
	virtual void texture(uint32_t p_texture, PreparedTexture &&p_data, uint64_t p_bytes) = 0;
	virtual void terrain(uint32_t p_terrain, PreparedTerrain &&p_terrain_data, uint64_t p_bytes) = 0;
	virtual void failure(const std::string &p_item, const std::string &p_error) = 0;
};

struct SceneLaneStats {
	double wall_seconds = 0.0;
	double mesh_seconds = 0.0;
	double texture_seconds = 0.0;
	double terrain_seconds = 0.0;
	uint64_t mesh_items = 0, texture_items = 0, terrain_items = 0;
	uint64_t mesh_bytes = 0, texture_bytes = 0, terrain_bytes = 0;
	uint64_t peak_inflight_bytes = 0;
	uint64_t cache_hits = 0, cache_converted = 0;
	uint64_t failures = 0;
};

class SceneLanes {
public:
	SceneLanes();
	~SceneLanes();
	SceneLanes(const SceneLanes &) = delete;
	SceneLanes &operator=(const SceneLanes &) = delete;

	core::Status start(const LevelScenePlan &p_plan, const core::LevelMount &p_mount, core::Cache *p_cache, const SceneLaneOptions &p_options,
			SceneSink &p_sink);
	void release_bytes(uint64_t p_bytes);
	void cancel();
	bool done() const;
	core::Result<SceneLaneStats> wait();

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

struct LevelGlossCensus {
	size_t materials = 0;
	size_t gbuffer = 0;
	size_t drawn = 0;
	std::map<std::string, size_t> residue;
	std::vector<std::pair<size_t, std::string>> residue_materials;
	std::map<std::string, size_t> outside;
};

std::string gloss_residue(const LookMaterial &p_look);
LevelGlossCensus level_gloss_census(const LevelScenePlan &p_plan);
}
