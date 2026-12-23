#pragma once

#include "bf3/core/result.h"
#include "bf3/render/dxbc.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bf3::render {

enum class TextureAddress : uint32_t {
	Wrap = 1,
	Mirror = 2,
	Clamp = 3,
	Border = 4,
	MirrorOnce = 5,
};

struct TextureSampler {
	uint32_t slot = 0;
	std::array<uint32_t, 3> address{ 1, 1, 1 };
	std::array<float, 4> border{};
};

struct PixelTranslation {
	std::string body;
	uint32_t temps = 0;
	uint32_t outputs = 0;
	std::vector<uint32_t> inputs;
	std::vector<uint32_t> textures;
	std::vector<uint32_t> clamped;
	std::vector<std::pair<uint32_t, uint32_t>> constant_buffers;
	uint64_t instructions = 0;
};

core::Result<PixelTranslation> translate_pixel_program(
		const dxbc::Program &p_program, std::span<const TextureSampler> p_samplers = {});

enum class ProgramTarget : uint8_t {
	Deferred,
	Forward,
	DeferredDecal,
};

enum class ProgramBlend : uint8_t {
	Mix,
	Add,
	Multiply,
	Premultiplied,
};

ProgramBlend solution_program_blend(uint8_t p_blend_mode);

struct ProgramConstantLane {
	std::string value;
	uint8_t component = 0;
	bool engine = false;
};

// WHY: a double-sided deferred program that reads no SV_IsFrontFace writes its vertex normal on both faces, so this undoes
// Godot's back-face flip.
inline constexpr std::string_view kFaceBlindNormal = "\tNORMAL = FRONT_FACING ? NORMAL : -NORMAL;\n";

inline constexpr std::array<std::string_view, 3> kEngineGlobals{ "outdoorLightHemisphereDir", "outdoorLightTopColor",
	"outdoorLightBottomColor" };
// SOURCE: notes R17-EN-forward-params "Short answer" and checker C1, C2: the renderer fills one outdoor block per view
// from the blended visual environment and binds it to every forward draw of that view.
inline constexpr std::array<std::pair<std::string_view, std::string_view>, 4> kOutdoorBlockGlobals{ {
		{ "outdoorLightDir", "bf3_outdoor_light_dir" },
		{ "outdoorLightKeyColor", "bf3_outdoor_key_color" },
		{ "outdoorLightKeySpecularColorAndHemisphereVisibility", "bf3_outdoor_key_specular" },
		{ "outdoorLightSkyEnvmap8BitTexInvScale", "bf3_outdoor_envmap_inv_scale" },
} };
inline constexpr std::string_view kTransparentFadeGlobal = "bf3_transparent_fade";
inline constexpr std::string_view kSkyEnvmapBinding = "texture_outdoorLightSkyEnvmap";
// SOURCE: notes R17-VE-blend R4 c and its checker: the sky's StaticEnvmapTexture is taken from the last visible VE
// with a Sky component; the water shader samples it through this shared global so an area's own envmap replaces it.
inline constexpr std::string_view kSkyEnvmapGlobal = "bf3_sky_envmap";
inline constexpr std::string_view kSkyEnvmapScaleGlobal = "bf3_sky_envmap_scale";
inline constexpr std::string_view kSkyEnvmapSrgbGlobal = "bf3_sky_envmap_srgb_view";
inline constexpr std::string_view kSkyEnvmapSrgbWeightGlobal = "bf3_sky_envmap_srgb";

struct ProgramConstant {
	std::string uniform;
	std::array<ProgramConstantLane, 4> lanes;
};

struct VertexInputLane {
	uint8_t usage = 0;
	uint8_t lane = 0;
	bool instance = false;
	uint8_t instance_slot = 0;
};

using VertexInputLanes = std::array<VertexInputLane, 4>;

struct ProgramAnalysis {
	bool sliced = false;
	std::vector<uint32_t> textures;
	std::vector<uint32_t> mask_only;
};

struct ProgramRequest {
	const dxbc::Program *pixel = nullptr;
	const dxbc::Program *vertex = nullptr;
	std::span<const uint32_t> vertex_formats;
	std::span<const VertexInputLanes> vertex_lanes;
	std::span<const uint32_t> bound_textures;
	ProgramTarget target = ProgramTarget::Deferred;
	ProgramBlend blend = ProgramBlend::Mix;
	bool double_sided = false;
	bool translucent = false;
	bool light_map_variant = false;
	float view_pull = 0.0f;
	bool decal_on_terrain = false;
	bool decal_writes_normal = true;
	bool decal_surface_light = false;
	// SOURCE: notes R17-MT-decals D7 and its checker: a placed-decal solution's ShaderBlendMode (0, 4, 5, 6, 7, 8).
	// 255 is a terrain or surface decal outside the placed-decal blend table.
	uint8_t decal_blend_mode = 255;
	bool emissive = false;
	std::function<bool(uint32_t)> srgb;
	std::function<uint32_t(uint32_t)> texture_usage;
	ProgramAnalysis *analysis = nullptr;
	std::span<const std::string_view> engine_globals = kEngineGlobals;
	bool page_hidden = false;
	bool transparent_list = false;
	bool sky_envmap_srgb_views = false;
	bool viewmodel = false;
	bool edge_decoration = false;
	// INFERRED: a track material's UVs shift by a per-material uv_offset uniform, as the fallback look shader does.
	// Settle: the retail track shader's UV channel, scroll axis and uniform name.
	bool uv_offset = false;
	// WHY: a texture sampled through a shared engine global sampler (the water's sky envmap) has one producer, not a
	// per-material binding; the callback returns the global's name for a texture register, empty for a material one.
	std::function<std::string(uint32_t)> sampler_global;
	// WHY: an engine global constant that follows the blended environment per frame is declared as a global uniform
	// of that name; the callback returns the name, empty leaves it a per-material uniform.
	std::function<std::string(std::string_view)> engine_global;
	// SOURCE: notes R17-VE-post P9 and its checker: a ShaderParams entry of this name is set every frame as a global
	// shader constant that any shader declaring external_<name> receives; empty leaves it a per-material uniform.
	std::function<std::string(std::string_view)> external_global;
};

struct TranslatedProgram {
	std::string code;
	std::vector<uint32_t> textures;
	std::vector<uint32_t> cubes;
	std::vector<uint32_t> arrays;
	std::vector<ProgramConstant> constants;
	size_t instructions = 0;
	bool terrain_pages = false;
	bool gloss = false;
	std::string gloss_refusal;
	bool translucent = false;
	std::string translucency_refusal;
	float lighting_model_id = 0.0f;
	bool subsurface = false;
	bool probe = false;
	bool emissive = false;
};

// SOURCE: notes R17-EN-skyvis L5 and its checker: a full-surface G-buffer shader's lighting-model id is target 2 .w,
// and ids in (1.5/255, 2.5/255) take the sun sub-surface add.
float pixel_lighting_model_id(const dxbc::Program &p_program);
bool lighting_model_is_subsurface(float p_id);

inline constexpr uint32_t kDxgiR32G32B32A32Float = 2;
inline constexpr uint32_t kDxgiR16G16B16A16Float = 10;
inline constexpr uint32_t kDxgiR32G32Float = 16;
inline constexpr uint32_t kDxgiR8G8B8A8Unorm = 28;
inline constexpr uint32_t kDxgiR16G16Float = 34;
inline constexpr uint32_t kDxgiR16G16Unorm = 35;
inline constexpr uint32_t kDxgiR16G16Snorm = 37;
inline constexpr uint32_t kDxgiB8G8R8A8Unorm = 87;

core::Result<TranslatedProgram> translate_program(const ProgramRequest &p_request);

std::string hold_shader_time(std::string_view p_code, std::string_view p_held);

}
