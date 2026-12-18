#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/level/level_transform.h"
#include "bf3/core/math.h"
#include "bf3/core/result.h"
#include "bf3/render/mesh_prep.h"
#include "bf3/render/terrain_look.h"
#include "bf3/render/water.h"

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bf3::core {
class LevelMount;
}

namespace bf3::core::level {
class World;
}

namespace bf3::render {

struct LevelScenePlan;
class ShaderLookup;

// SOURCE: notes R17-MT-decals D1 and its checker: a DecalEntityData with no Shader draws this one.
inline constexpr std::string_view kDefaultDecalShader = "systems/decal/defaultshader";
inline constexpr size_t kMaxPlacedDecals = size_t(1) << 14;
inline constexpr size_t kMaxDecalTriangles = size_t(1) << 20;

// SOURCE: notes R17-MT-decals checker: the ShaderBlendMode values the placed-decal solutions carry.
enum class DecalBlend : uint8_t {
	Lerp = 0,
	Additive = 1,
	Multiply = 2,
	LerpNoSpec = 4,
	LerpNormal = 5,
	LerpNormalMultiplyDiffuse = 6,
	LerpDiffuse = 7,
	LerpDiffuseNoSpec = 8,
};

struct DecalAtlasTile {
	float index_x = 0.0f;
	float index_y = 0.0f;
	float count_x = 1.0f;
	float count_y = 1.0f;
	bool flip_x = false;
	bool flip_y = false;
};

struct PlacedDecal {
	uint32_t object = 0;
	core::level::LevelTransform transform;
	std::string shader;
	DecalAtlasTile tile;
	uint8_t sorting_priority = 0;
	bool projected = true;
	bool enabled = true;
	int32_t material = -1;
	std::vector<uint32_t> instances;
};

struct PlacedDecalStats {
	size_t placed = 0;
	size_t projected = 0;
	size_t disabled = 0;
	size_t without_hit = 0;
	size_t hits = 0;
	size_t shaders = 0;
	size_t drawn_shaders = 0;
	size_t refused_decals = 0;
};

struct PlacedDecalPlan {
	std::vector<PlacedDecal> decals;
	std::vector<SceneWaterShader> shaders;
	std::vector<TerrainMaterial> materials;
	std::vector<std::pair<std::string, std::string>> refused;
	PlacedDecalStats stats;
};

float decal_radius(const core::level::LevelTransform &p_transform);

core::Result<std::vector<PlacedDecal>> read_placed_decals(
		const core::EbxResolver &p_db, const core::level::World &p_world);

void hit_decal_instances(const LevelScenePlan &p_plan, std::vector<PlacedDecal> &r_decals);

std::array<float, 2> decal_atlas_uv(const DecalAtlasTile &p_tile, float p_s, float p_t);

struct DecalClipStats {
	size_t triangles_in = 0;
	size_t triangles_out = 0;
	size_t back_facing = 0;
};

std::vector<bool> decal_receivers(const LevelScenePlan &p_plan, uint32_t p_mesh, const PreparedMesh &p_prepared);

DecalClipStats clip_decal(const PlacedDecal &p_decal, const PreparedMesh &p_mesh,
		const core::level::LevelTransform &p_instance, const std::vector<bool> &p_surface_receives,
		PreparedSurface &r_out);

// WHY: merged draws share one material, so each piece appends its vertices with its own surface-light slot while
// the receiver's colour and alpha stay intact.
void append_decal_piece(PreparedSurface &r_dst, const PreparedSurface &p_src, uint8_t p_decal_light_slot);

// WHY: mesh work finishes in worker order; sorting pieces by SortingPriority then a stable id keeps merged draws
// identical run to run, and lower priority draws first.
struct DecalDrawOrder {
	uint8_t sorting_priority = 0;
	uint32_t instance = 0;
	uint32_t decal = 0;
	uint32_t receiver_material = 0;
};

bool decal_draw_before(const DecalDrawOrder &p_a, const DecalDrawOrder &p_b);

void plan_placed_decals(const core::EbxResolver &p_db, const core::level::World &p_world,
		const core::LevelMount &p_mount, const ShaderLookup &p_shaders, const LookEnvState &p_look,
		const std::function<int32_t(const std::string &)> &p_texture, LevelScenePlan &r_plan);

core::Result<TerrainMaterial> placed_decal_material(
		const SceneWaterShader &p_shader, const LookEnvState &p_look, uint8_t p_sorting_priority);

struct DecalGloss {
	float smoothness = 0.0f;
	float specular = 0.0f;
};

// SOURCE: notes R17-MT-decals D7 and its checker: modes 0/5/6/7 keep the receiver's smoothness and specular; modes
// 4 and 8 scale both by (1 - a), where a is the decal's cover alpha.
DecalGloss decal_receiver_gloss(DecalBlend p_blend, float p_receiver_smoothness, float p_receiver_specular, float p_alpha);

// SOURCE: notes R17-MT-decals D7 and its checker: folds the receiver material's gloss lanes into a placed-decal
// shader; empty receiver code keeps the fallback receiver gloss uniforms.
std::string placed_decal_combined_code(
		const std::string &p_decal_code, const std::string &p_receiver_code, bool p_receiver_glossed);

}
