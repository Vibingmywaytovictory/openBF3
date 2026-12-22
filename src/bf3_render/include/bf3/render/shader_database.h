#pragma once

#include "bf3/core/result.h"
#include "bf3/render/shader_translate.h"

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bf3::render {

inline constexpr uint32_t kShaderDatabaseResType = 0x36F3F2C0u;
inline constexpr uint32_t kShaderDatabaseVersion = 182;
// SOURCE: notes R13-VG-leaf-srgb S2 and S3: a solution's flags bit of value 2 binds sRGB texture views, 1 culls none.
// INFERRED: the byte the renderer tests is the solution record's byte 8. Settle: the record's reader traced.
inline constexpr uint8_t kSolutionCullNone = 1;
inline constexpr uint8_t kSolutionSrgbViews = 2;

enum class SurfaceShaderType : uint8_t {
	Opaque = 0,
	OpaqueAlphaTest = 1,
	OpaqueAlphaTestSimple = 2,
	Transparent = 3,
	TransparentDecal = 4,
	Other = 255,
};
SurfaceShaderType surface_shader_type(uint32_t p_value);
inline bool is_alpha_tested(SurfaceShaderType p_type) {
	return p_type == SurfaceShaderType::OpaqueAlphaTest || p_type == SurfaceShaderType::OpaqueAlphaTestSimple;
}
inline bool is_transparent(SurfaceShaderType p_type) {
	return p_type == SurfaceShaderType::Transparent || p_type == SurfaceShaderType::TransparentDecal;
}

inline constexpr uint32_t kCoordWorld = 2;
inline constexpr uint32_t kTextureSlotRegister = 0xFF;
inline constexpr uint32_t kUsageTexCoord0 = 33;
inline constexpr uint32_t kUsageTexCoord1 = 34;
inline constexpr uint32_t kUsageTexCoord2 = 35;

struct ShaderTexture {
	std::string name;
	uint32_t coord_type = 0;
	uint32_t vertex_usage = 0;
	float factor = 1.0f;
};

struct ShaderTextureParameter {
	std::string name;
	uint32_t id = 0;
	uint32_t coord_type = 0;
	uint32_t vertex_usage = 0;
	float factor = 1.0f;
};

struct ShaderValue {
	std::string name;
	std::array<float, 4> value{};
};

struct ShaderVertexProgram {
	std::vector<uint8_t> bytes;
	std::vector<uint32_t> element_formats;
	std::vector<VertexInputLanes> element_lanes;
};

// SOURCE: notes R17-MT-programs P0 and its checker: a solution's pixel constant block lists every parameter the engine
// sets by name hash with the register it binds; the upper half of the register word flags matrices and 3D textures.
struct ShaderParameterBinding {
	std::string name;
	uint32_t hash = 0;
	uint32_t reg = 0;
	uint32_t flags = 0;
};

// SOURCE: notes R17-MT-programs Data fields and its checker: x = 5381, then x = (x * 33) XOR c per lower-cased
// character, 32 bits; the engine's parameter-name hash.
uint32_t shader_parameter_hash(std::string_view p_name);

struct ShaderConstants {
	std::vector<std::pair<uint32_t, std::string>> textures;
	std::vector<ShaderValue> values;
	std::vector<TextureSampler> samplers;
	std::vector<ShaderParameterBinding> parameters;
};

struct ShaderSolution {
	uint64_t state_hash = 0;
	uint8_t flags = 0;
	SurfaceShaderType surface_type = SurfaceShaderType::Opaque;
	uint8_t blend_mode = 0;
	// SOURCE: notes R21-EN-forward32 A6, B2 and checker 13, 16: state byte 12 is the pass and byte 16 the
	// object-lighting variant (0 None, 1 LightProbe, 2 LightMap); 0xFF marks a solution built without state bytes.
	uint8_t pass = 0xFF;
	uint8_t object_lighting = 0;
	std::shared_ptr<const std::vector<uint8_t>> pixel_program;
	std::shared_ptr<const ShaderVertexProgram> vertex_program;
	std::shared_ptr<const ShaderConstants> pixel_constants;
};

struct SurfaceShader {
	uint32_t name_hash = 0;
	SurfaceShaderType surface_type = SurfaceShaderType::Opaque;
	uint8_t flags = 0;
	std::vector<ShaderTexture> textures;
	std::vector<ShaderTextureParameter> texture_parameters;
	std::vector<std::string> sampled_textures;
	std::vector<std::pair<uint32_t, std::string>> texture_slots;
	std::vector<ShaderValue> values;
	std::vector<ShaderSolution> solutions;

	bool double_sided() const;
	const ShaderTextureParameter *parameter(std::string_view p_name) const;
	const ShaderValue *value(std::string_view p_name) const;
};

struct ShaderDatabase {
	uint32_t render_path = 0;
	std::vector<SurfaceShader> shaders;
};

inline constexpr uint64_t kShaderWorkPerByte = 4;
inline constexpr uint64_t kShaderWorkBase = uint64_t(1) << 20;

core::Result<std::vector<ShaderDatabase>> parse_shader_database(
		std::span<const uint8_t> p_res, uint64_t *r_work = nullptr, bool p_keep_programs = false);

ShaderDatabase merge_first_wins(std::vector<std::vector<SurfaceShader>> p_lists);

class ShaderLookup {
public:
	ShaderLookup() = default;
	explicit ShaderLookup(ShaderDatabase p_database);

	const SurfaceShader *by_name(std::string_view p_partition) const;
	size_t size() const { return database_.shaders.size(); }
	std::span<const SurfaceShader> all() const { return database_.shaders; }
	bool empty() const { return database_.shaders.empty(); }

private:
	ShaderDatabase database_;
	std::vector<std::pair<uint32_t, size_t>> by_hash_;
};

}
