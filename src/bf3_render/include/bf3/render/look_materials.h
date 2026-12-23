#pragma once

#include "bf3/core/res/dx_texture.h"
#include "bf3/core/result.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/material_lookup.h"
#include "bf3/render/shader_database.h"
#include "bf3/render/shader_translate.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

namespace bf3::core {
class LevelMount;
}

namespace bf3::render {

inline constexpr size_t kLookMaxGraphCandidates = 64;

enum class LookTier : uint8_t {
	Parameter,
	Graph,
	Neighbour,
};
const char *look_tier_name(LookTier p_tier);

inline constexpr uint8_t kLookUv0 = 0;
inline constexpr uint8_t kLookUv1 = 1;
inline constexpr uint8_t kLookUvOverlay = 2;
inline constexpr uint8_t kLookUvProjected = 3;

// STAND-IN: glass draws at 30 % opacity under a 0.25 grey tint. Settle: the glass shaders' programs translated.
inline constexpr float kLookGlassOpacity = 0.3f;
inline constexpr float kLookGlassTint = 0.25f;

struct LookTexture {
	std::string name;
	std::string parameter;
	LookTier tier = LookTier::Parameter;
	uint8_t channel = kLookUv0;
	float scale = 1.0f;
	uint8_t quality = 0;
};

enum class LookBlend : uint8_t {
	Opaque,
	AlphaTest,
	Blend,
};

enum class LookProgram : uint8_t {
	Standard,
	CharacterBackdrop,
	LightCone,
};
const char *look_program_name(LookProgram p_program);

enum class LookLayerRole : uint8_t {
	Base,
	Lit,
	Noise,
	Flow,
	Mask,
	Dust,
};
const char *look_layer_role_name(LookLayerRole p_role);

struct LookLayer {
	LookLayerRole role = LookLayerRole::Base;
	std::string name;
};

enum class LookPrograms : uint8_t {
	Masks,
	Deferred,
};

// SOURCE: notes R21-EN-forward32 A6 and checker 1, 2: the key's object-lighting byte is 1 for a probe slot, 2 for a
// light-map slot and 0 for neither.
enum class LookLighting : uint8_t {
	None = 0,
	LightProbe = 1,
	LightMap = 2,
};

struct GraphProgram {
	TranslatedProgram translated;
};

struct LookMaterial {
	std::optional<LookTexture> color;
	std::optional<LookTexture> normal;
	LookBlend blend = LookBlend::Opaque;
	bool double_sided = false;
	bool shader_in_database = false;
	bool drawn = true;
	size_t color_candidates = 0;
	size_t normal_candidates = 0;
	bool glass = false;
	LookProgram program = LookProgram::Standard;
	std::vector<LookLayer> layers;
	std::optional<uint8_t> solution_blend;
	std::vector<ShaderValue> values;
	std::shared_ptr<const GraphProgram> graph;
	std::vector<std::string> graph_textures;
	std::vector<std::string> graph_parameters;
	std::vector<std::array<float, 4>> graph_constants;
	std::string graph_refusal;
	std::optional<float> alpha_cut;
	bool graph_plain = false;
	bool graph_mask_colour = false;
	std::optional<std::array<float, 3>> flat_colour;
	bool flat_unlit = false;
	bool gbuffer_lanes = false;
	bool shader_transparent = false;
	bool shader_decal = false;
	bool light_map_variant = false;
	LookLighting lighting = LookLighting::LightProbe;
	// SOURCE: notes R21-EN-forward32 B1 to B4: an opaque shader's pass-5 additive solution is a second, unlit,
	// unfogged additive draw; its program, texture names and constants are kept beside the opaque G-buffer look.
	std::shared_ptr<const GraphProgram> glow;
	std::vector<std::string> glow_textures;
	std::vector<std::array<float, 4>> glow_constants;
	std::string glow_refusal;
};

struct LookStats {
	size_t shader_databases = 0;
	size_t shaders = 0;
	uint64_t shader_work = 0;
	size_t texture_headers = 0;
	size_t texture_headers_failed = 0;
	size_t graph_candidates_max = 0;
	size_t graph_candidates_dropped = 0;
	size_t programs_translated = 0;
	size_t programs_refused = 0;
	double seconds_programs = 0.0;
	uint64_t resolve_work = 0;
	double seconds_database = 0.0;
	double seconds_resolve = 0.0;
};

class LookResolver {
public:

	static std::unique_ptr<LookResolver> open(const core::LevelMount &p_mount);

	struct HeaderInfo {
		core::res::TextureKind kind = core::res::TextureKind::Texture2D;
		core::res::TextureFormat format = core::res::TextureFormat::Dxt1;
		bool srgb = false;
	};
	LookResolver(ShaderLookup p_shaders, std::map<std::string, HeaderInfo> p_headers, std::vector<std::string> p_texture_names = {});
	~LookResolver();

	LookMaterial resolve(const MaterialSlot &p_slot, std::string_view p_mesh,
			LookPrograms p_programs = LookPrograms::Masks, LookLighting p_lighting = LookLighting::LightProbe,
			bool p_viewmodel = false, bool p_uv_scroll = false);

	const ShaderLookup &shaders() const { return shaders_; }
	const std::vector<std::pair<std::string, std::string>> &failures() const { return failures_; }
	void set_viewmodel_projection(bool p_viewmodel) { viewmodel_ = p_viewmodel; }
	void set_shader_params(std::vector<LookShaderParam> p_params);
	const std::shared_ptr<LookShaderParamSource> &shader_param_source() const { return shader_params_; }
	LookStats stats() const { return stats_; }

	struct GraphInfo;
	struct FolderIndex;
	struct ProgramInfo;

private:
	LookResolver();
	const HeaderInfo *header(const std::string &p_name);
	const std::vector<std::string> &folder(const std::string &p_folder);
	const GraphInfo &graph_info(const SurfaceShader &p_shader);
	const FolderIndex &folder_index(const std::string &p_folder);
	ProgramInfo &program_info(const SurfaceShader &p_shader, LookLighting p_lighting, bool p_glow = false,
			bool p_viewmodel = false, bool p_uv_scroll = false);
	bool writes_gbuffer(const SurfaceShader &p_shader);
	core::Result<TranslatedProgram> translate(
			const ProgramInfo &p_info, uint64_t p_srgb, ProgramAnalysis *r_analysis = nullptr);
	void attach_program(LookMaterial &r_out, const SurfaceShader &p_shader, const MaterialSlot &p_slot,
			LookPrograms p_programs = LookPrograms::Masks, LookLighting p_lighting = LookLighting::LightProbe,
			bool p_viewmodel = false, bool p_uv_scroll = false);
	void attach_glow(
			LookMaterial &r_out, const SurfaceShader &p_shader, const MaterialSlot &p_slot, bool p_viewmodel = false);

	const core::LevelMount *mount_ = nullptr;
	ShaderLookup shaders_;
	std::shared_ptr<LookShaderParamSource> shader_params_;
	std::map<std::string, std::optional<HeaderInfo>> headers_;
	std::vector<std::string> texture_names_;
	std::map<std::string, std::vector<std::string>> folders_;
	bool folders_built_ = false;
	std::map<const SurfaceShader *, std::unique_ptr<GraphInfo>> graphs_;
	std::map<std::string, std::unique_ptr<FolderIndex>> folder_indices_;
	std::map<std::tuple<const SurfaceShader *, uint8_t, bool, bool, bool>, std::unique_ptr<ProgramInfo>> programs_;
	std::map<const SurfaceShader *, bool> gbuffer_writers_;
	std::vector<std::pair<std::string, std::string>> failures_;
	LookStats stats_;
	bool viewmodel_ = false;
};

struct NameRole {
	uint8_t role = 0;
	uint8_t quality = 0;
};
// SOURCE: notes R17-VE-post P9 and its checker: every shader declaring external_<name> for a ShaderParams entry of
// the shared source reads that entry from a global vec4 uniform set every frame.
void use_shader_param_globals(ProgramRequest &r_request, const std::shared_ptr<LookShaderParamSource> &p_source);

std::optional<NameRole> suffix_role(std::string_view p_name);
std::optional<NameRole> graph_role(std::string_view p_name);
bool placeholder_texture(std::string_view p_name);
bool mask_texture(std::string_view p_name);
// SOURCE: bf3dump on the MP_007 and XP4_FD shader databases: the characterroot_skin and characterroot_eye programs
// write target 2 .w = 2/255 (the sub-surface lighting-model id); characterroot and characterroot_lod write 0.
bool shader_writes_subsurface(std::string_view p_shader);

}
