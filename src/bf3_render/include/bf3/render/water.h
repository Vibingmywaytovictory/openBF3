#pragma once

#include "bf3/core/res/terrain_decals.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/mesh_prep.h"
#include "bf3/render/shader_database.h"
#include "bf3/render/shader_translate.h"
#include "bf3/render/terrain_look.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bf3::core {
class LevelMount;
}

namespace bf3::render {

inline constexpr std::array<std::string_view, 6> kWaterGlobals{ "outdoorLightHemisphereDir", "outdoorLightTopColor",
	"outdoorLightBottomColor", "outdoorLightDir", "outdoorLightKeySpecularColorAndHemisphereVisibility",
	"outdoorLightSkyEnvmap8BitTexInvScale" };
// SOURCE: notes R17-VE-blend R4 c and its checker: the sky's StaticEnvmapTexture is taken from the last visible VE
// with a Sky component; the water shader samples it through this shared global so an area's own envmap replaces it.
inline constexpr std::string_view kSkyEnvmapGlobal = "bf3_sky_envmap";
inline constexpr std::string_view kSkyEnvmapScaleGlobal = "bf3_sky_envmap_scale";

struct SceneWaterShader {
	std::string shader;
	std::vector<ShaderSolution> solutions;
	std::vector<SceneTerrainTexture> textures;
};

std::vector<SceneWaterShader> plan_terrain_water(const core::LevelMount &p_mount, const ShaderLookup &p_shaders,
		std::string_view p_asset, const std::function<int32_t(const std::string &)> &p_texture,
		std::vector<std::pair<std::string, std::string>> &r_failures);

enum class TerrainDecalGroup : uint8_t { Surface, Water };

std::vector<SceneWaterShader> plan_terrain_record_shaders(const core::LevelMount &p_mount,
		const ShaderLookup &p_shaders, std::string_view p_asset, TerrainDecalGroup p_group,
		const std::function<bool(const std::string &)> &p_keep,
		const std::function<int32_t(const std::string &)> &p_texture,
		std::vector<std::pair<std::string, std::string>> &r_failures);

struct SolutionBinding {
	std::array<float, 4> height_uv{};
	std::array<float, 4> height_pixel{};
	ProgramBlend blend = ProgramBlend::Premultiplied;
	ProgramTarget target = ProgramTarget::Forward;
	int32_t render_priority = 0;
	float view_pull = 0.0f;
	bool decal_on_terrain = false;
	bool decal_writes_normal = true;
	bool decal_surface_light = false;
	bool shader_defaults = false;
};

core::Result<TerrainMaterial> terrain_solution_material(const SceneWaterShader &p_shader,
		const ShaderSolution &p_solution, const LookEnvState &p_look, const SolutionBinding &p_binding);

struct TerrainWaterStats {
	uint32_t records = 0;
	uint32_t drawn_records = 0;
	uint32_t shaders = 0;
	uint32_t drawn_shaders = 0;
	uint32_t surfaces = 0;
	uint64_t triangles = 0;
	std::vector<std::pair<std::string, std::string>> undrawn;
};

core::Result<TerrainMaterial> terrain_water_material(const SceneWaterShader &p_shader, const LookEnvState &p_look,
		const std::array<float, 4> &p_height_uv);

TerrainWaterStats add_terrain_water(const core::res::TerrainDecals &p_decals,
		std::span<const SceneWaterShader> p_shaders, const LookEnvState &p_look, TerrainLook &r_look, PreparedMesh &r_mesh);

}
