#include <doctest/doctest.h>

#include "bf3/core/ebx.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/install_snapshot.h"
#include "bf3/core/level/census.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/world.h"
#include "bf3/core/res/res_loader.h"
#include "bf3/core/util/text.h"
#include "bf3/fx/effect_library.h"
#include "bf3/fx/triggers.h"
#include "bf3/render/dxbc.h"
#include "bf3/render/level_scene.h"
#include "bf3/render/light_pass.h"
#include "bf3/render/look_ao.h"
#include "bf3/render/look_bloom.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/look_exposure.h"
#include "bf3/render/look_materials.h"
#include "bf3/render/look_shader.h"
#include "bf3/render/shader_database.h"
#include "bf3/render/surface_light.h"
#include "bf3/render/water.h"
#include "dxbc_test_support.h"
#include "test_support.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace bf3::core;
using namespace bf3::render;
namespace fx = bf3::fx;
namespace present = bf3::present;

namespace {

void put32(std::vector<uint8_t> &r_out, uint32_t p_v) {
	for (int i = 0; i < 4; ++i) {
		r_out.push_back(uint8_t(p_v >> (8 * i)));
	}
}
void put16(std::vector<uint8_t> &r_out, uint16_t p_v) {
	r_out.push_back(uint8_t(p_v));
	r_out.push_back(uint8_t(p_v >> 8));
}
void putf(std::vector<uint8_t> &r_out, float p_v) {
	uint32_t u;
	std::memcpy(&u, &p_v, 4);
	put32(r_out, u);
}
void put_cstr(std::vector<uint8_t> &r_out, const char *p_s) {
	r_out.insert(r_out.end(), p_s, p_s + std::strlen(p_s) + 1);
}
void set64(std::vector<uint8_t> &r_out, size_t p_at, uint64_t p_v) {
	for (int i = 0; i < 8; ++i) {
		r_out[p_at + size_t(i)] = uint8_t(p_v >> (8 * i));
	}
}

constexpr const char *kShaderName = "levels/test/shaders/wallshader";

std::vector<uint8_t> constant_block(uint8_t p_textures, const char *p_texture_name, uint8_t p_samplers = 0) {
	const size_t header = 0x40, textures_at = header, values_at = textures_at + size_t(p_textures) * 0x98;
	const size_t samplers_at = values_at + 0x3C;
	std::vector<uint8_t> b(samplers_at + size_t(p_samplers) * 64, 0);
	const uint32_t size = uint32_t(b.size());
	std::memcpy(b.data(), &size, 4);
	set64(b, 0x10, textures_at);
	set64(b, 0x18, values_at);
	set64(b, 0x28, samplers_at);
	b[0x35] = p_textures;
	b[0x36] = 1;
	b[0x38] = p_samplers;
	for (uint8_t k = 0; k < p_samplers; ++k) {
		const uint32_t fields[5] = { k, 0x55, k + 1u, 1, 3 };
		std::memcpy(b.data() + samplers_at + 64 * k, fields, sizeof(fields));
		const float border[4] = { 0.25f * float(k), 0.0f, 0.0f, 1.0f };
		std::memcpy(b.data() + samplers_at + 64 * k + 32, border, sizeof(border));
	}
	for (size_t t = 0; t < p_textures; ++t) {
		std::string name = p_texture_name;
		if (p_textures > 1) {
			name += std::to_string(t);
		}
		std::memcpy(b.data() + textures_at + 0x98 * t + 8, name.data(), std::min<size_t>(name.size(), 0x7F));
	}
	std::memcpy(b.data() + values_at, "Tint", 4);
	const float v[4] = { 0.25f, 0.5f, 0.75f, 1.0f };
	std::memcpy(b.data() + values_at + 0x2C, v, 16);
	return b;
}

std::vector<uint8_t> synthetic_database(uint8_t p_block_textures = 1, uint32_t p_uses = 1, uint8_t p_solution_flags = 1,
		uint8_t p_surface = 0, uint8_t p_samplers = 0, uint8_t p_pass = 0, uint8_t p_lighting = 0) {
	std::vector<uint8_t> body;
	put32(body, kShaderDatabaseVersion);
	put32(body, 0);
	put32(body, 1);
	const std::vector<uint8_t> block =
			constant_block(p_block_textures, "levels/test/textures/wall_grime_mask", p_samplers);
	body.insert(body.end(), block.begin(), block.end());
	put32(body, 0);
	put32(body, 0);
	put32(body, 0);
	put32(body, 0);
	put32(body, 0);
	put32(body, 1);
	{
		std::vector<uint8_t> s(64, 0);
		s[0] = 0x11;
		s[8] = p_solution_flags;
		s[9] = p_surface;
		s[10] = 0;
		set64(s, 32, 0);
		set64(s, 56, 0);
		body.insert(body.end(), s.begin(), s.end());
	}
	put32(body, 1);
	std::vector<uint8_t> state(32, 0);
	state[12] = p_pass;
	state[16] = p_lighting;
	body.insert(body.end(), state.begin(), state.end());
	put32(body, 0);
	put32(body, 1);
	put32(body, ebx_name_hash(kShaderName));
	put32(body, p_surface);
	body.push_back(0);
	body.insert(body.end(), 35, 0);
	put32(body, 1);
	put_cstr(body, "levels/test/textures/wall_d");
	put32(body, 1);
	put32(body, kUsageTexCoord0);
	putf(body, 0.5f);
	put32(body, 1);
	put_cstr(body, "Normal");
	put32(body, 7);
	put32(body, 1);
	put32(body, kUsageTexCoord1);
	putf(body, 1.0f);
	put32(body, p_uses);
	for (uint32_t u = 0; u < p_uses; ++u) {
		put16(body, 0);
	}
	std::vector<uint8_t> res;
	put32(res, 1);
	put32(res, 3);
	put32(res, uint32_t(body.size()));
	res.insert(res.end(), body.begin(), body.end());
	return res;
}

bool near(float p_a, float p_b, float p_eps = 1e-4f) {
	return std::fabs(p_a - p_b) <= p_eps;
}

SurfaceShader graph_shader(const char *p_name, SurfaceShaderType p_type, std::vector<ShaderTexture> p_textures, std::vector<ShaderTextureParameter> p_parameters = {}) {
	SurfaceShader s;
	s.name_hash = ebx_name_hash(p_name);
	s.surface_type = p_type;
	s.textures = std::move(p_textures);
	s.texture_parameters = std::move(p_parameters);
	return s;
}

// SOURCE: notes R17-VE-post P9: a pixel program declaring external_RimLightColor and reading it into its output.
std::vector<uint8_t> shader_param_pixel_program() {
	using namespace dxbct;
	return container({ { "RDEF", rdef({ { "externalConstants", 0, 1 } }, "externalConstants", { { "external_RimLightColor", 0, 12 } }) },
			{ "ISGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF }, { "TEXCOORD", 1, 0, 2, 0x3 } }) },
			{ "OSGN", signature({ { "SV_Target", 0, 0, 0, 0xF } }) },
			{ "SHDR", code_chunk(0, 1,
							   { ins(54, { dst(kTemp, 0, 0xF), cb(1, 0, swz(0, 0, 0, 0)) }),
									   ins(54, { dst(kOutput, 0, 0xF), src(kTemp, 0) }) }) } });
}

std::vector<uint8_t> shader_param_vertex_program() {
	using namespace dxbct;
	return container({ { "RDEF", rdef({}, nullptr, {}) },
			{ "ISGN", signature({ { "TEXCOORD", 0, 0, 0, 0xF }, { "TEXCOORD", 1, 0, 1, 0x3 } }) },
			{ "OSGN",
					signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF },
							{ "TEXCOORD", 1, 0, 2, 0xF } }) },
			{ "SHDR", code_chunk(1, 1,
							   { ins(54, { dst(kOutput, 0, 0xF), src(kInput, 0) }),
									   ins(54, { dst(kOutput, 1, 0xF), src(kInput, 0) }),
									   ins(54, { dst(kOutput, 2, 0x3), src(kInput, 1, swz(0, 1, 0, 0)) }) }) } });
}

std::vector<uint8_t> decal_pixel_program() {
	using namespace dxbct;
	return container({ { "RDEF", rdef({ { "texture_Texture", 2, 1 } }, nullptr, {}) },
			{ "ISGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "OSGN", signature({ { "SV_Target", 0, 0, 0, 0xF }, { "SV_Target", 1, 0, 1, 0xF } }) },
			{ "SHDR", code_chunk(0, 1,
							   { ins(69, { dst(kTemp, 0, 0xF), src(kInput, 1, swz(0, 1, 0, 0)), src(kResource, 1),
												 sampler(0) }),
									   ins(54, { dst(kOutput, 0, 0xF), src(kTemp, 0) }),
									   ins(54, { dst(kOutput, 1, 0xF), src(kTemp, 0) }) }) } });
}

std::vector<uint8_t> decal_vertex_program() {
	using namespace dxbct;
	return container({ { "RDEF", rdef({}, nullptr, {}) },
			{ "ISGN", signature({ { "TEXCOORD", 0, 0, 0, 0xF } }) },
			{ "OSGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "SHDR", code_chunk(1, 1,
							   { ins(54, { dst(kOutput, 0, 0xF), src(kInput, 0) }),
									   ins(54, { dst(kOutput, 1, 0xF), src(kInput, 0) }) }) } });
}

}

TEST_SUITE("render-look-unit") {
	TEST_CASE("render.look.unit: shader database fields, sampled textures and values") {
		const std::vector<uint8_t> res = synthetic_database();
		uint64_t work = 0;
		Result<std::vector<ShaderDatabase>> db = parse_shader_database(res, &work);
		REQUIRE(db.ok());
		REQUIRE(db->size() == 1);
		CHECK((*db)[0].render_path == 3);
		REQUIRE((*db)[0].shaders.size() == 1);
		const SurfaceShader &s = (*db)[0].shaders[0];
		CHECK(s.name_hash == ebx_name_hash(kShaderName));
		CHECK(s.surface_type == SurfaceShaderType::Opaque);
		REQUIRE(s.textures.size() == 1);
		CHECK(s.textures[0].name == "levels/test/textures/wall_d");
		CHECK(s.textures[0].vertex_usage == kUsageTexCoord0);
		CHECK(near(s.textures[0].factor, 0.5f));
		REQUIRE(s.texture_parameters.size() == 1);
		CHECK(s.parameter("NORMAL") != nullptr);
		CHECK(s.parameter("NORMAL")->vertex_usage == kUsageTexCoord1);
		REQUIRE(s.sampled_textures.size() == 1);
		CHECK(s.sampled_textures[0] == "levels/test/textures/wall_grime_mask");
		REQUIRE(s.value("tint") != nullptr);
		CHECK(near(s.value("tint")->value[2], 0.75f));
		CHECK(s.double_sided());
		CHECK(work == 1 + 1 + 1);

		ShaderLookup lookup((*db)[0]);
		CHECK(lookup.by_name("Levels/Test/Shaders/WallShader") != nullptr);
		CHECK(lookup.by_name("levels/test/shaders/other") == nullptr);
	}

	TEST_CASE("render.look.unit: a solution's state bytes 12 and 16 are its pass and object-lighting variant") {
		Result<std::vector<ShaderDatabase>> db =
				parse_shader_database(synthetic_database(1, 1, 1, 0, 0, 5, 2));
		REQUIRE(db.ok());
		const ShaderSolution &solution = (*db)[0].shaders.at(0).solutions.at(0);
		CHECK(solution.pass == 5);
		CHECK(solution.object_lighting == 2);
		Result<std::vector<ShaderDatabase>> zero = parse_shader_database(synthetic_database());
		REQUIRE(zero.ok());
		CHECK((*zero)[0].shaders.at(0).solutions.at(0).pass == 0);
		CHECK((*zero)[0].shaders.at(0).solutions.at(0).object_lighting == 0);
	}

	TEST_CASE("render.look.unit: a constant block's sampler states: slot, three address modes and a border colour") {
		Result<std::vector<ShaderDatabase>> db =
				parse_shader_database(synthetic_database(1, 1, 1, 0, 4), nullptr, true);
		REQUIRE(db.ok());
		REQUIRE((*db)[0].shaders.size() == 1);
		const ShaderSolution &solution = (*db)[0].shaders[0].solutions.at(0);
		REQUIRE(solution.pixel_constants != nullptr);
		const std::vector<TextureSampler> &samplers = solution.pixel_constants->samplers;
		REQUIRE(samplers.size() == 4);
		for (uint32_t k = 0; k < 4; ++k) {
			CHECK(samplers[k].slot == k);
			CHECK(samplers[k].address == std::array<uint32_t, 3>{ k + 1u, 1u, 3u });
			CHECK(samplers[k].border == std::array<float, 4>{ 0.25f * float(k), 0.0f, 0.0f, 1.0f });
		}
		std::vector<uint8_t> overrun = synthetic_database(1, 1, 1, 0, 1);
		const size_t count_at = 12 + 12 + 0x38;
		REQUIRE(overrun[count_at] == 1);
		overrun[count_at] = 2;
		CHECK_FALSE(parse_shader_database(overrun, nullptr, true).ok());
	}

	TEST_CASE("render.look.unit: shader database truncations and mutations fail cleanly") {
		const std::vector<uint8_t> res = synthetic_database(3, 4);
		REQUIRE(parse_shader_database(res).ok());

		size_t truncation_errors = 0;
		for (size_t n = 0; n < res.size(); ++n) {
			std::vector<uint8_t> cut(res.begin(), res.begin() + std::ptrdiff_t(n));
			truncation_errors += parse_shader_database(cut).ok() ? 0 : 1;
		}
		CHECK(truncation_errors == res.size());

		size_t parsed = 0, failed = 0;
		for (size_t at = 0; at < res.size(); ++at) {
			for (uint8_t v : { uint8_t(0x00), uint8_t(0x7F), uint8_t(0x80), uint8_t(0xFF) }) {
				std::vector<uint8_t> m = res;
				m[at] = v;
				uint64_t work = 0;
				Result<std::vector<ShaderDatabase>> r = parse_shader_database(m, &work);
				(r.ok() ? parsed : failed) += 1;
				CHECK(work <= kShaderWorkBase + kShaderWorkPerByte * m.size());
			}
		}
		std::printf("render.look.unit shader database mutations: %zu bytes x 4 values, %zu parsed, %zu errors\n", res.size(), parsed, failed);
		CHECK(failed > 0);

		std::vector<uint8_t> huge = res;
		std::memset(huge.data(), 0xFF, 4);
		CHECK(!parse_shader_database(huge).ok());
		CHECK(!parse_shader_database({}).ok());
	}

	TEST_CASE("render.look.unit: shader database work budget") {

		const std::vector<uint8_t> res = synthetic_database(255, 20000);
		uint64_t work = 0;
		Result<std::vector<ShaderDatabase>> r = parse_shader_database(res, &work);
		REQUIRE(!r.ok());
		CHECK(r.error().message.find("work budget") != std::string::npos);
		CHECK(work <= kShaderWorkBase + kShaderWorkPerByte * res.size() + 512);

		CHECK(parse_shader_database(synthetic_database(255, 3)).ok());
	}

	TEST_CASE("render.look.unit: texture name roles and placeholders") {
		REQUIRE(suffix_role("levels/a/wall_d"));
		CHECK(suffix_role("levels/a/wall_d")->role == 0);
		CHECK(suffix_role("levels/a/wall_d")->quality == 0);
		CHECK(suffix_role("levels/a/wall_n")->role == 1);
		CHECK(suffix_role("levels/a/wall_nm01")->role == 1);
		CHECK(suffix_role("levels/a/wall_m")->quality == 1);
		CHECK(suffix_role("levels/a/wall_s")->role == 2);
		CHECK(!suffix_role("levels/a/wall"));
		REQUIRE(graph_role("levels/a/water_d_01"));
		CHECK(graph_role("levels/a/water_d_01")->role == 0);
		REQUIRE(graph_role("levels/a/concrete"));
		CHECK(graph_role("levels/a/concrete")->quality == 2);
		CHECK(!graph_role("levels/a/wall_dirtmask"));
		CHECK(placeholder_texture("levels/a/defaultnormal"));
		CHECK(placeholder_texture("levels/a/black"));
		CHECK(!placeholder_texture("levels/a/wall_d"));
		CHECK(mask_texture("levels/a/water_rgb"));
		CHECK(mask_texture("levels/a/wash_01_m"));
		CHECK(mask_texture("levels/a/wall_dirtmask"));
		CHECK(!mask_texture("levels/a/rock_01c_d"));
		CHECK(!mask_texture("levels/a/rock_01c_n"));
	}

	TEST_CASE(
			"render.look.unit: a transparent graph that samples only masks is not drawn, a glass pane keeps its tint") {
		using F = res::TextureFormat;
		ShaderDatabase db;
		db.shaders.push_back(graph_shader("levels/t/wash", SurfaceShaderType::Transparent,
				{ { "levels/t/water_rgb", 1, kUsageTexCoord0, 1.0f },
						{ "levels/t/wash_01_m", 1, kUsageTexCoord0, 1.0f } }));
		db.shaders.push_back(graph_shader("levels/t/pane", SurfaceShaderType::Transparent,
				{ { "levels/t/pane_01_m", 1, kUsageTexCoord0, 1.0f } }));
		db.shaders.push_back(graph_shader("levels/t/roof_glass", SurfaceShaderType::Transparent,
				{ { "levels/t/roof_glass_rgb", 1, kUsageTexCoord0, 1.0f } }));
		db.shaders.push_back(graph_shader("levels/t/rock", SurfaceShaderType::Opaque,
				{ { "levels/t/rock_d", 1, kUsageTexCoord0, 1.0f }, { "levels/t/rock_n", 1, kUsageTexCoord0, 1.0f } }));
		std::map<std::string, LookResolver::HeaderInfo> headers;
		headers["levels/t/water_rgb"] = { res::TextureKind::Texture2D, F::Dxt1 };
		headers["levels/t/wash_01_m"] = { res::TextureKind::Texture2D, F::Dxt1 };
		headers["levels/t/pane_01_m"] = { res::TextureKind::Texture2D, F::Dxt5 };
		headers["levels/t/roof_glass_rgb"] = { res::TextureKind::Texture2D, F::Dxt1 };
		headers["levels/t/rock_d"] = { res::TextureKind::Texture2D, F::Dxt1 };
		headers["levels/t/rock_n"] = { res::TextureKind::Texture2D, F::NormalDxn };
		LookResolver resolver(ShaderLookup(std::move(db)), headers);

		MaterialSlot wash;
		wash.shader = "levels/t/wash";
		CHECK(!resolver.resolve(wash, "levels/t/wash_mesh").drawn);

		MaterialSlot pane;
		pane.shader = "levels/t/pane";
		const LookMaterial p = resolver.resolve(pane, "levels/t/pane_mesh");
		CHECK(p.drawn);
		CHECK(p.blend == LookBlend::Blend);

		MaterialSlot roof;
		roof.shader = "levels/t/roof_glass";
		const LookMaterial g = resolver.resolve(roof, "levels/t/roof_mesh");
		CHECK(g.drawn);
		CHECK(g.glass);
		CHECK(!g.color);

		MaterialSlot rock;
		rock.shader = "levels/t/rock";
		const LookMaterial r = resolver.resolve(rock, "levels/t/rock_mesh");
		CHECK(r.drawn);
		REQUIRE(r.color);
		CHECK(r.color->name == "levels/t/rock_d");
		REQUIRE(r.normal);
		CHECK(r.normal->name == "levels/t/rock_n");
	}

	TEST_CASE("render.look.unit: a surface type 4 decal resolves as a deferred decal lit by its instance's surface "
			  "light, not unshaded forward") {
		using F = res::TextureFormat;
		ShaderDatabase db;
		SurfaceShader decal = graph_shader("levels/t/decal", SurfaceShaderType::TransparentDecal,
				{ { "levels/t/decal_d", 1, kUsageTexCoord0, 1.0f } });
		ShaderSolution solution;
		solution.surface_type = SurfaceShaderType::TransparentDecal;
		solution.pixel_program = std::make_shared<const std::vector<uint8_t>>(decal_pixel_program());
		auto vertex = std::make_shared<ShaderVertexProgram>();
		vertex->bytes = decal_vertex_program();
		vertex->element_formats = { 10 };
		vertex->element_lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		solution.vertex_program = vertex;
		auto constants = std::make_shared<ShaderConstants>();
		constants->textures = { { 1, "levels/t/decal_d" } };
		solution.pixel_constants = constants;
		decal.solutions.push_back(solution);
		SurfaceShader pane = graph_shader("levels/t/pane", SurfaceShaderType::Transparent,
				{ { "levels/t/pane_d", 1, kUsageTexCoord0, 1.0f } });
		ShaderSolution pane_solution = solution;
		pane_solution.surface_type = SurfaceShaderType::Transparent;
		auto pane_constants = std::make_shared<ShaderConstants>();
		pane_constants->textures = { { 1, "levels/t/pane_d" } };
		pane_solution.pixel_constants = pane_constants;
		pane.solutions.push_back(pane_solution);
		db.shaders.push_back(decal);
		db.shaders.push_back(pane);
		std::map<std::string, LookResolver::HeaderInfo> headers;
		headers["levels/t/decal_d"] = { res::TextureKind::Texture2D, F::Dxt5 };
		headers["levels/t/pane_d"] = headers["levels/t/decal_d"];
		LookResolver resolver(ShaderLookup(std::move(db)), headers);
		MaterialSlot slot;
		slot.shader = "levels/t/decal";
		const LookMaterial look = resolver.resolve(slot, "levels/t/decal_mesh", LookPrograms::Deferred);
		CHECK(look.drawn);
		CHECK(look.shader_decal);
		CHECK(look.light_map_variant);
		REQUIRE(look.graph != nullptr);
		const std::string &code = look.graph->translated.code;
		CHECK(!unshaded(code));
		CHECK(uses_light_pass(code));
		CHECK(replaces_sky_ambient(code));
		CHECK(code.find("decal_cover") != std::string::npos);
		CHECK(code.find("bf3_decal_surface_n") != std::string::npos);
		CHECK(code.find(surface_light_map_branch()) != std::string::npos);
		CHECK(code.find(surface_light_vertex()) != std::string::npos);
		slot.shader = "levels/t/pane";
		const LookMaterial glass = resolver.resolve(slot, "levels/t/pane_mesh", LookPrograms::Deferred);
		CHECK(glass.drawn);
		CHECK(!glass.shader_decal);
		REQUIRE(glass.graph != nullptr);
		CHECK(unshaded(glass.graph->translated.code));
		CHECK(!uses_light_pass(glass.graph->translated.code));
	}

	TEST_CASE("render.look.unit: resolver tiers, normal pairing, glass and undrawn shaders") {
		using F = res::TextureFormat;
		ShaderDatabase db;
		db.shaders.push_back(graph_shader("levels/t/facade", SurfaceShaderType::Opaque,
				{ { "levels/t/facade_d", 1, kUsageTexCoord1, 0.5f }, { "levels/t/facade_n", 1, kUsageTexCoord1, 0.5f }, { "levels/t/tile_n", 1, kUsageTexCoord0, 0.25f } }));
		db.shaders.push_back(graph_shader("levels/t/uvsplit", SurfaceShaderType::Opaque,
				{ { "levels/t/main_d", 1, kUsageTexCoord1, 1.0f }, { "levels/t/tile_n", 1, kUsageTexCoord0, 0.25f } }));
		db.shaders.push_back(graph_shader("levels/t/window_glass", SurfaceShaderType::Transparent, { { "levels/t/window_d", 1, kUsageTexCoord0, 1.0f } }));
		db.shaders.push_back(graph_shader("levels/t/cutout", SurfaceShaderType::OpaqueAlphaTest, { { "levels/t/leaf_d", 1, kUsageTexCoord0, 1.0f } }));
		std::map<std::string, LookResolver::HeaderInfo> headers;
		headers["levels/t/facade_d"] = { res::TextureKind::Texture2D, F::Dxt1 };
		headers["levels/t/facade_n"] = { res::TextureKind::Texture2D, F::NormalDxn };
		headers["levels/t/tile_n"] = { res::TextureKind::Texture2D, F::NormalDxn };
		headers["levels/t/main_d"] = { res::TextureKind::Texture2D, F::Dxt1 };
		headers["levels/t/window_d"] = { res::TextureKind::Texture2D, F::Dxt1 };
		headers["levels/t/leaf_d"] = { res::TextureKind::Texture2D, F::Dxt5 };
		headers["levels/t/param_d"] = { res::TextureKind::Texture2D, F::Dxt1 };
		LookResolver resolver(ShaderLookup(std::move(db)), headers);

		MaterialSlot slot;
		slot.shader = "Levels/T/Facade";
		LookMaterial m = resolver.resolve(slot, "levels/t/mesh");
		CHECK(m.shader_in_database);
		REQUIRE(m.color);
		CHECK(m.color->name == "levels/t/facade_d");
		CHECK(m.color->tier == LookTier::Graph);
		CHECK(m.color->channel == kLookUv1);
		CHECK(near(m.color->scale, 2.0f));
		REQUIRE(m.normal);
		CHECK(m.normal->name == "levels/t/facade_n");
		CHECK(m.blend == LookBlend::Opaque);

		slot.textures = { { "Diffuse", "levels/t/param_d" } };
		m = resolver.resolve(slot, "levels/t/mesh");
		REQUIRE(m.color);
		CHECK(m.color->name == "levels/t/param_d");
		CHECK(m.color->tier == LookTier::Parameter);

		MaterialSlot split;
		split.shader = "levels/t/uvsplit";
		m = resolver.resolve(split, "levels/t/mesh");
		REQUIRE(m.color);
		CHECK(m.color->channel == kLookUv1);
		REQUIRE(m.normal);
		CHECK(m.normal->name == "levels/t/tile_n");
		CHECK(m.normal->channel == kLookUv0);
		CHECK(near(m.normal->scale, 4.0f));

		MaterialSlot glass;
		glass.shader = "levels/t/window_glass";
		m = resolver.resolve(glass, "levels/t/mesh");
		CHECK(m.glass);
		CHECK(m.blend == LookBlend::Blend);
		REQUIRE(m.color);
		CHECK(m.color->name == "levels/t/window_d");

		MaterialSlot cut;
		cut.shader = "levels/t/cutout";
		m = resolver.resolve(cut, "levels/t/mesh");
		CHECK(m.blend == LookBlend::AlphaTest);
		CHECK(!m.glass);

		MaterialSlot hidden;
		hidden.shader = "levels/t/invisible_collision";
		CHECK(!resolver.resolve(hidden, "levels/t/mesh").drawn);

		MaterialSlot unknown;
		unknown.shader = "levels/t/unknown";
		m = resolver.resolve(unknown, "levels/t/mesh");
		CHECK(!m.shader_in_database);
		CHECK(!m.color);
	}

	TEST_CASE("render.look.unit: duplicate shaders and wide graphs stay near-linear") {
		using F = res::TextureFormat;
		std::vector<std::vector<SurfaceShader>> lists(2);
		constexpr uint32_t kDistinct = 100000;
		for (std::vector<SurfaceShader> &list : lists) {
			list.reserve(kDistinct);
			for (uint32_t i = 0; i < kDistinct; ++i) {
				SurfaceShader s;
				s.name_hash = i * 2654435761u;
				s.flags = uint8_t(&list == &lists[0] ? 1 : 2);
				list.push_back(std::move(s));
			}
		}
		const auto t0 = std::chrono::steady_clock::now();
		ShaderDatabase merged = merge_first_wins(std::move(lists));
		CHECK(merged.shaders.size() == kDistinct);
		CHECK(std::all_of(merged.shaders.begin(), merged.shaders.end(), [](const SurfaceShader &s) { return s.flags == 1; }));

		constexpr size_t kWide = 20000;
		const auto name = [](const char *p_prefix, size_t p_i, const char *p_suffix) {
			char buf[64];
			std::snprintf(buf, sizeof(buf), "levels/w/%s%05zu%s", p_prefix, p_i, p_suffix);
			return std::string(buf);
		};
		std::map<std::string, LookResolver::HeaderInfo> headers;
		std::vector<ShaderTexture> textures;
		SurfaceShader wide = graph_shader("levels/w/wide", SurfaceShaderType::Opaque, {});
		for (size_t i = 0; i < kWide; ++i) {
			const bool normal = (i % 2) == 1;
			const std::string n = name("t", i, normal ? "_n" : "_d");
			wide.textures.push_back(ShaderTexture{ n, 1, kUsageTexCoord0, 1.0f });
			headers[n] = { res::TextureKind::Texture2D, normal ? F::NormalDxn : F::Dxt1 };

			wide.sampled_textures.push_back((i % 2) == 0 ? n : name("r", i, "_d"));
			headers[name("r", i, "_d")] = { res::TextureKind::Texture2D, F::Dxt1 };
		}
		ShaderDatabase db;
		db.shaders.push_back(std::move(wide));
		LookResolver resolver(ShaderLookup(std::move(db)), headers);
		constexpr size_t kSlots = 2000;
		MaterialSlot slot;
		slot.shader = "levels/w/wide";
		for (size_t i = 0; i < kSlots; ++i) {
			slot.textures = { { "Diffuse", name("p", i, "_x") } };
			const LookMaterial m = resolver.resolve(slot, "levels/w/mesh");
			REQUIRE(m.color);
			CHECK(m.color->name == "levels/w/t00000_d");
			REQUIRE(m.normal);
			CHECK(m.normal->name == "levels/w/t00001_n");
		}
		const LookStats st = resolver.stats();
		CHECK(st.graph_candidates_max == kWide + kWide / 2);
		CHECK(st.graph_candidates_dropped == st.graph_candidates_max - kLookMaxGraphCandidates);

		CHECK(st.resolve_work <= 3 * kWide + kSlots * (1 + kLookMaxGraphCandidates));
		const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
		std::printf("render.look.unit: %u duplicate-hash shaders merged and %zu slots of a %zu-texture graph resolved in %.3f s\n", kDistinct * 2, kSlots,
				kWide, seconds);
	}

	TEST_CASE("render.look.unit: neighbour tier picks the longest shared file-name prefix") {
		using F = res::TextureFormat;
		std::map<std::string, LookResolver::HeaderInfo> headers;
		const std::vector<std::string> names = { "levels/n/barrel_d", "levels/n/crate_01_d", "levels/n/crate_01_n", "levels/n/crate_02_d", "levels/n/crate_d",
			"levels/n/crate_mask", "levels/m/crate_01_d" };
		for (const std::string &n : names) {
			headers[n] = { res::TextureKind::Texture2D, n.ends_with("_n") ? F::NormalDxn : F::Dxt1 };
		}
		LookResolver resolver(ShaderLookup(ShaderDatabase{}), headers, names);
		MaterialSlot slot;
		slot.shader = "levels/n/unknown_shader";
		LookMaterial m = resolver.resolve(slot, "levels/n/crate_01_mesh");
		REQUIRE(m.color);
		CHECK(m.color->tier == LookTier::Neighbour);
		CHECK(m.color->name == "levels/n/crate_01_d");
		REQUIRE(m.normal);
		CHECK(m.normal->name == "levels/n/crate_01_n");
		m = resolver.resolve(slot, "levels/n/crate_02");
		REQUIRE(m.color);
		CHECK(m.color->name == "levels/n/crate_02_d");
		m = resolver.resolve(slot, "levels/n/crate_09");
		REQUIRE(m.color);
		CHECK(m.color->name == "levels/n/crate_01_d");
		m = resolver.resolve(slot, "levels/n/zzz");
		REQUIRE(m.color);
		CHECK(m.color->name == "levels/n/barrel_d");
	}

	TEST_CASE("render.look.unit: look_cubic and fog_fit") {
		CHECK(near(look_cubic({ 1.0f, 2.0f, 3.0f, 4.0f }, 0.5f), 0.125f + 0.5f + 1.5f + 4.0f));
		float density = -1.0f, curve = -1.0f, end = -1.0f;

		const LookCubic linear{ 0.0f, 0.0f, 1.0f, 0.0f };
		fog_fit(linear, 1.0f, density, curve, end);
		CHECK(density > 0.5f);
		CHECK(density <= 1.0f);
		CHECK(curve >= 0.05f);
		CHECK(curve <= 16.0f);
		CHECK(end > 0.0f);
		CHECK(end <= 1.0f);
		double error = 0.0;
		for (int i = 0; i <= 64; ++i) {
			const float t = float(i) / 64.0f;
			const float x = std::clamp(t / end, 0.0f, 1.0f);
			const double got = double(density) * std::pow(double(x) * x * (3.0 - 2.0 * x), double(curve));
			error += std::fabs(got - double(t));
		}
		error /= 65.0;
		std::printf("render.look.unit fog_fit linear: density %.3f curve %.3f end %.3f, mean error %.4f\n", double(density), double(curve), double(end), error);

		CHECK(error < 0.06);

		fog_fit(LookCubic{ 0.0f, 0.0f, 0.0f, 0.0f }, 1.0f, density, curve, end);
		CHECK(density == 0.0f);
		const float nan = std::numeric_limits<float>::quiet_NaN();
		fog_fit(LookCubic{ nan, nan, nan, nan }, nan, density, curve, end);
		CHECK(density == 0.0f);
		CHECK(curve == 1.0f);
		fog_fit(LookCubic{ 1e30f, -1e30f, 1e30f, 0.0f }, 1e30f, density, curve, end);
		CHECK(std::isfinite(density));
		CHECK(std::isfinite(curve));
	}

	TEST_CASE("render.look.unit: area weights") {
		LookArea box;
		box.volume.kind = bf3::core::level::AreaVolume::Kind::Box;
		box.volume.center = { 10, 0, 0 };
		box.volume.half = { 1, 1, 1 };
		box.fade = 2.0f;
		CHECK(look_area_weight(box, { 10, 0, 0 }) == 1.0f);
		CHECK(near(look_area_weight(box, { 12, 0, 0 }), 0.5f));
		CHECK(look_area_weight(box, { 14, 0, 0 }) == 0.0f);
		const float nan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
		CHECK(look_area_weight(box, { nan, 0, 0 }) == 0.0f);
		CHECK(look_area_weight(box, { inf, 0, 0 }) == 0.0f);
		box.fade = 0.0f;
		CHECK(look_area_weight(box, { 11.5f, 0, 0 }) == 0.0f);

		LookArea poly;
		poly.volume.outline = { { 0, 0 }, { 10, 0 }, { 10, 10 }, { 0, 10 } };
		poly.volume.floor = 0.0f;
		poly.volume.height = 5.0f;
		poly.fade = 4.0f;
		CHECK(look_area_weight(poly, { 5, 2, 5 }) == 1.0f);
		CHECK(near(look_area_weight(poly, { 5, 7, 5 }), 0.5f));
		CHECK(near(look_area_weight(poly, { 12, 2, 5 }), 0.5f));
		CHECK(look_area_weight(poly, { 30, 2, 5 }) == 0.0f);
		CHECK(look_area_weight(poly, { nan, nan, nan }) == 0.0f);
		poly.volume.outline.resize(2);
		CHECK(look_area_weight(poly, { 5, 2, 5 }) == 0.0f);
		poly.volume.outline.clear();
		CHECK(look_area_weight(poly, { 5, 2, 5 }) == 0.0f);

		const std::array<Vec3, 4> uneven{ Vec3{ 0, 0, 0 }, Vec3{ 10, 2, 0 }, Vec3{ 10, 2, 10 }, Vec3{ 0, 0, 10 } };
		LookArea slope;
		slope.volume = bf3::core::level::AreaVolume::prism(uneven, Vec3{ 0, 1, 0 }, 5.0f);
		slope.fade = 4.0f;
		CHECK(look_area_weight(slope, { 5, 4, 5 }) == 1.0f);
		CHECK(near(look_area_weight(slope, { 5, 7, 5 }), 0.5f));
		CHECK(near(look_area_weight(slope, { 12, 2, 5 }), 0.5f));
	}

	TEST_CASE("render.look.unit: look_frame base and area blend") {
		LookEnvironment env;
		env.base.light = true;
		env.base.sun_color = { 4.0f, 3.0f, 2.0f };
		env.base.sun_rotation_x = 0.0f;
		env.base.sun_rotation_y = 90.0f;
		env.base.enlighten = true;
		env.base.sky_color = { 0.1f, 0.2f, 0.3f };
		env.base.ground_color = { 0.1f, 0.1f, 0.1f };
		env.base.tonemap = true;
		env.base.middle_gray = 0.2f;
		env.base.min_exposure = 0.5f;
		env.base.max_exposure = 4.0f;
		LookArea area;
		area.volume.kind = bf3::core::level::AreaVolume::Kind::Box;
		area.volume.half = { 1, 1, 1 };
		area.fade = 2.0f;
		area.state.light = true;
		area.state.sun_color = { 8.0f, 6.0f, 4.0f };
		area.state.sun_rotation_x = 0.0f;
		area.state.sun_rotation_y = 90.0f;
		area.state.correction = true;
		area.state.lut = 0;
		env.areas.push_back(area);

		const LookFrame out = look_frame(env, { 100, 0, 0 });
		CHECK(near(out.sun_energy, 4.0f));
		CHECK(near(out.sun_color[0], 1.0f));
		CHECK(near(out.sun_color[1], 0.75f));
		CHECK(near(out.sun_direction[1], -1.0f));

		CHECK(near(out.ambient_up[0], 0.1f));
		CHECK(near(out.ambient_up[2], 0.3f));
		CHECK(near(out.ambient_horizon[1], 0.15f));
		CHECK(near(out.ambient_down[2], 0.1f));
		CHECK(out.exposure >= 0.5f);
		CHECK(out.exposure <= 4.0f);
		CHECK(out.lut == -1);
		const LookFrame in = look_frame(env, { 0, 0, 0 });
		CHECK(near(in.sun_energy, 8.0f));
		CHECK(in.lut == 0);
		const LookFrame half = look_frame(env, { 2, 0, 0 });
		CHECK(near(half.sun_energy, 6.0f));
		CHECK(half.lut == 0);
		CHECK(!out.fog);

		LookEnvState dark;
		dark.sun_color = { 0, 0, 0 };
		const LookFrame d = look_frame_of(dark);
		CHECK(d.sun_energy == 0.0f);
		CHECK(std::isfinite(d.exposure));
	}

	TEST_CASE("render.look.unit: the outdoor light's hemisphere tilts up toward the sun by SkyLightAngleFactor") {
		// SOURCE: notes R5-VG1 test vectors and its checker: SunRotation (135, 24) gives H = (0.421, 0.778, -0.421)
		// at factor 0.452 and (0.646, 0.083, -0.646) at factor 1, unnormalised; factor 0 gives up.
		const struct {
			float factor;
			LookVec3 h;
		} vectors[] = { { 0.452f, { 0.421f, 0.778f, -0.421f } }, { 1.0f, { 0.646f, 0.083f, -0.646f } },
			{ 0.0f, { 0.0f, 1.0f, 0.0f } } };
		for (const auto &v : vectors) {
			const LookVec3 h = look_hemisphere_direction(135.0f, 24.0f, v.factor);
			for (size_t c = 0; c < 3; ++c) {
				CHECK_MESSAGE(std::fabs(h[c] - v.h[c]) <= 6e-4f, "factor ", v.factor, " lane ", c);
			}
		}
		LookEnvState state;
		state.light = true;
		state.sun_rotation_x = 135.0f;
		state.sun_rotation_y = 24.0f;
		state.sky_light_angle_factor = 0.452f;
		state.outdoor_sky = { 0.258f, 0.384f, 0.511f };
		state.outdoor_ground = { 0.013f, 0.013f, 0.013f };
		const LookFrame lit = look_frame_of(state);
		CHECK(lit.hemisphere_top == state.outdoor_sky);
		CHECK(lit.hemisphere_bottom == state.outdoor_ground);
		CHECK(std::fabs(lit.hemisphere_direction[1] - 0.778f) <= 6e-4f);
		const std::optional<std::array<float, 4>> engine = look_engine_global(state, "outdoorLightHemisphereDir");
		REQUIRE(engine.has_value());
		for (size_t c = 0; c < 3; ++c) {
			CHECK((*engine)[c] == lit.hemisphere_direction[c]);
		}
		// SOURCE: notes R5-VG1 1 and 4: without the outdoor light the hemisphere's colours are zero.
		state.light = false;
		const LookFrame off = look_frame_of(state);
		CHECK(off.hemisphere_top == LookVec3{});
		CHECK(off.hemisphere_bottom == LookVec3{});
	}

	TEST_CASE("render.look.unit: the camera ViewDistance blends by area weight over the drawn diagonal when the base "
			  "has none") {
		LookEnvironment env;
		LookArea area;
		area.volume.kind = bf3::core::level::AreaVolume::Kind::Box;
		area.volume.half = { 1, 1, 1 };
		area.fade = 2.0f;
		area.state.view = true;
		area.state.view_distance = 275.0f;
		area.state.view_share = 1.0f;
		env.areas.push_back(area);
		CHECK(look_frame(env, { 100, 0, 0 }).view_share == 0.0f);
		CHECK(look_view_distance(look_frame(env, { 100, 0, 0 }), 23786.0f) == 23786.0f);
		CHECK(near(look_view_distance(look_frame(env, { 0, 0, 0 }), 23786.0f), 275.0f));
		CHECK(near(look_view_distance(look_frame(env, { 2, 0, 0 }), 23786.0f), 0.5f * (275.0f + 23786.0f)));
		env.base.view = true;
		env.base.view_distance = 2900.0f;
		env.base.view_share = 1.0f;
		CHECK(near(look_view_distance(look_frame(env, { 100, 0, 0 }), 23786.0f), 2900.0f));
		CHECK(near(look_view_distance(look_frame(env, { 2, 0, 0 }), 23786.0f), 0.5f * (275.0f + 2900.0f)));
		CHECK(near(look_view_distance(look_frame(env, { 0, 0, 0 }), 23786.0f), 275.0f));
	}

	TEST_CASE("render.look.unit: the Enlighten sky box lobes light a sunless state") {
		LookEnvState night;
		night.light = true;
		night.sun_color = { 0.0f, 0.0f, 0.0f };
		night.sun_rotation_x = 90.0f;
		night.sun_rotation_y = 0.0f;
		night.enlighten = true;
		night.sky_color = { 0.036f, 0.046f, 0.056f };
		night.ground_color = { 0.007f, 0.01f, 0.013f };
		night.skybox_sun = { 0.678f, 1.331f, 2.0f };
		night.skybox_sun_size = 0.5f;
		night.skybox_back = { 0.1f, 0.2f, 0.3f };
		night.skybox_back_size = 0.25f;
		night.back_rotation_x = 270.0f;
		night.back_rotation_y = 0.0f;
		night.tonemap = true;
		night.middle_gray = 0.025f;
		night.min_exposure = 1.0f;
		night.max_exposure = 4.0f;

		const LookFrame f = look_frame_of(night);
		CHECK(f.sun_energy == 0.0f);
		CHECK(near(f.sun_lobe.axis[0], 1.0f));
		CHECK(near(f.sun_lobe.axis[1], 0.0f));
		CHECK(near(f.sun_lobe.color[2], 2.0f));
		CHECK(near(f.sun_lobe.size, 0.5f));
		CHECK(near(f.back_lobe.axis[0], -1.0f));
		CHECK(near(f.back_lobe.size, 0.25f));
		const float edge = std::cos(0.5f);
		CHECK(near(look_lobe_weight(f.sun_lobe, { 1.0f, 0.0f, 0.0f }), 1.0f));
		CHECK(near(look_lobe_weight(f.sun_lobe, { std::cos(0.25f), std::sin(0.25f), 0.0f }),
				(std::cos(0.25f) - edge) / (1.0f - edge)));
		CHECK(look_lobe_weight(f.sun_lobe, { std::cos(0.6f), std::sin(0.6f), 0.0f }) == 0.0f);
		CHECK(look_lobe_weight(f.sun_lobe, { 0.0f, 1.0f, 0.0f }) == 0.0f);
		CHECK(look_lobe_weight(f.sun_lobe, { -1.0f, 0.0f, 0.0f }) == 0.0f);
		CHECK(near(look_lobe_mean(f.sun_lobe), (1.0f - edge) * 0.25f));
		CHECK(look_lobe_weight(LookSkyLobe{}, { 0.0f, 1.0f, 0.0f }) == 0.0f);
		CHECK(look_lobe_mean(LookSkyLobe{}) == 0.0f);

		LookEnvState no_lobes = night;
		no_lobes.skybox_sun_size = 0.0f;
		no_lobes.skybox_back_size = 0.0f;
		const LookFrame bare = look_frame_of(no_lobes);
		CHECK(bare.exposure > f.exposure);
		CHECK(f.exposure > night.min_exposure);
		CHECK(f.exposure < night.max_exposure);

		LookEnvState no_enlighten = night;
		no_enlighten.enlighten = false;
		CHECK(look_frame_of(no_enlighten).sun_lobe.size == 0.0f);

		LookEnvironment env;
		env.base = no_lobes;
		LookArea area;
		area.volume.kind = bf3::core::level::AreaVolume::Kind::Box;
		area.volume.half = { 1, 1, 1 };
		area.fade = 2.0f;
		area.state = night;
		env.areas.push_back(area);
		const LookFrame half = look_frame(env, { 2, 0, 0 });
		CHECK(near(half.sun_lobe.size, 0.25f));
		CHECK(near(half.sun_lobe.color[2], 2.0f));
		CHECK(near(look_frame(env, { 0, 0, 0 }).back_lobe.size, 0.25f));
	}

	TEST_CASE("render.look.unit: a logic visual environment blends by its weight") {
		LookEnvironment env;
		env.base.light = true;
		env.base.sun_color = { 4.0f, 3.0f, 2.0f };
		env.base.tonemap = true;
		env.base.middle_gray = 0.2f;
		LookLogicEnvironment showroom;
		showroom.name = "levels/frontend/lighting/visualenvironment_frontendcustomize";
		showroom.state.light = true;
		showroom.state.sun_color = { 8.0f, 6.0f, 4.0f };
		showroom.state.tonemap = true;
		showroom.state.middle_gray = 0.05f;
		showroom.state.correction = true;
		showroom.state.lut = 0;
		env.logic.push_back(showroom);
		REQUIRE(look_logic_index(env, "Levels/FrontEnd/Lighting/VisualEnvironment_FrontEndCustomize").has_value());
		CHECK(!look_logic_index(env, "levels/other").has_value());
		const LookLogicWeight off[] = { { 0, 0.0f } };
		const LookLogicWeight half[] = { { 0, 0.5f } };
		const LookLogicWeight full[] = { { 0, 1.0f } };
		const LookLogicWeight over[] = { { 0, 3.0f }, { 7, 1.0f } };
		CHECK(near(look_frame(env, { 0, 0, 0 }, off).sun_energy, 4.0f));
		CHECK(look_frame(env, { 0, 0, 0 }, off).lut == -1);
		CHECK(near(look_frame(env, { 0, 0, 0 }, half).sun_energy, 6.0f));
		CHECK(look_frame(env, { 0, 0, 0 }, half).lut == 0);
		CHECK(near(look_frame(env, { 0, 0, 0 }, full).middle_gray, 0.05f));
		CHECK(near(look_frame(env, { 0, 0, 0 }, over).sun_energy, 8.0f));
		CHECK(near(look_frame(env, { 0, 0, 0 }).sun_energy, 4.0f));
	}

	// SOURCE: notes R17-VE-blend R1, R3, R4 b-c and its checker: logic raises a placed environment's Visibility and
	// excludes it by Disable; logic environments take Priority + 10,000,000 and blend in key order.
	TEST_CASE("render.look.unit: logic drives placed environments and logic environments blend in key order") {
		LookEnvironment env;
		env.base.tonemap = true;
		env.base.middle_gray = 0.2f;
		LookArea plain;
		plain.name = "levels/x/ve_plain";
		plain.priority = 2000;
		plain.everywhere = true;
		plain.visibility = 0.0f;
		plain.state.tonemap = true;
		plain.state.middle_gray = 0.6f;
		LookArea fog = plain;
		fog.name = "levels/x/ve_fog";
		fog.priority = 3000;
		fog.logic = true;
		env.areas = { plain, fog };
		CHECK(near(look_frame(env, { 0, 0, 0 }).middle_gray, 0.2f));
		const std::vector<size_t> driven = look_logic_areas(env, "Levels/X/VE_Fog");
		REQUIRE(driven.size() == 1);
		CHECK(driven[0] == 1);
		CHECK(look_logic_areas(env, "levels/x/ve_plain").empty());
		const LookAreaDrive half[] = { { 1, 0.5f, false } };
		const LookAreaDrive excluded[] = { { 1, 1.0f, true } };
		const LookAreaDrive not_logic[] = { { 0, 1.0f, false } };
		const LookAreaDrive over[] = { { 1, 4.0f, false } };
		const LookAreaDrive kept[] = { { 1, std::nullopt, false } };
		CHECK(near(look_frame(env, { 0, 0, 0 }, {}, half).middle_gray, 0.4f));
		CHECK(near(look_frame(env, { 0, 0, 0 }, {}, excluded).middle_gray, 0.2f));
		CHECK(near(look_frame(env, { 0, 0, 0 }, {}, not_logic).middle_gray, 0.2f));
		CHECK(near(look_frame(env, { 0, 0, 0 }, {}, over).middle_gray, 0.6f));
		CHECK(near(look_frame(env, { 0, 0, 0 }, {}, kept).middle_gray, 0.2f));
		env.areas[1].visibility = 1.0f;
		CHECK(near(look_frame(env, { 0, 0, 0 }).middle_gray, 0.6f));
		CHECK(near(look_frame(env, { 0, 0, 0 }, {}, excluded).middle_gray, 0.2f));
		LookLogicEnvironment high;
		high.name = "levels/x/ve_high";
		high.priority = kLogicEnvironmentKey + 5;
		high.state.correction = true;
		high.state.brightness = { 1.1f, 1.0f, 1.0f };
		high.state.tonemap = true;
		high.state.middle_gray = 0.7f;
		LookLogicEnvironment low;
		low.name = "levels/x/ve_low";
		low.priority = kLogicEnvironmentKey + 1;
		low.state.correction = true;
		low.state.brightness = { 0.9f, 1.0f, 1.0f };
		low.state.tonemap = true;
		low.state.middle_gray = 1.0f;
		high.state.lut = look_lut_index(env, high.state);
		low.state.lut = look_lut_index(env, low.state);
		REQUIRE(high.state.lut >= 0);
		REQUIRE(low.state.lut >= 0);
		CHECK(high.state.lut != low.state.lut);
		env.logic = { high, low };
		const LookLogicWeight both[] = { { 0, 1.0f }, { 1, 1.0f } };
		const LookLogicWeight twice[] = { { 1, 0.5f }, { 1, 0.5f } };
		const LookFrame both_frame = look_frame(env, { 0, 0, 0 }, both);
		CHECK(both_frame.lut == high.state.lut);
		CHECK(near(both_frame.middle_gray, 0.7f));
		REQUIRE(both_frame.lut >= 0);
		CHECK(size_t(both_frame.lut) < env.luts.size());
		CHECK(near(look_frame(env, { 0, 0, 0 }, twice).middle_gray, 0.9f));
	}

	// SOURCE: notes R17-VE-blend R1 and its checker: an effect-spawned VE takes Priority + 10,000,000, starts at
	// visibility 0 and blends at the maximum over its instances, after every placed environment.
	TEST_CASE("render.look.unit: effect-spawned environments blend at their key beyond the placed ones") {
		LookEnvironment env;
		env.base.tonemap = true;
		env.base.middle_gray = 0.2f;
		LookEffectEnvironment effect;
		effect.name = "fx/visualenviroments/explosion/ve_blast";
		effect.source = "fx/explosions/fx_blast";
		effect.priority = kLogicEnvironmentKey + 3;
		effect.state.tonemap = true;
		effect.state.middle_gray = 0.8f;
		env.effects = { effect };
		CHECK(near(look_frame(env, { 0, 0, 0 }).middle_gray, 0.2f));
		const std::vector<size_t> from = look_effect_environments(env, "FX/Explosions/FX_Blast");
		REQUIRE(from.size() == 1);
		CHECK(from[0] == 0);
		CHECK(look_effect_environments(env, "fx/other").empty());
		const LookLogicWeight live[] = { { 0, 1.0f } };
		CHECK(near(look_frame(env, { 0, 0, 0 }, {}, {}, live).middle_gray, 0.8f));
		const LookLogicWeight off[] = { { 0, 0.0f } };
		CHECK(near(look_frame(env, { 0, 0, 0 }, {}, {}, off).middle_gray, 0.2f));
		LookArea late;
		late.name = "levels/x/ve_late";
		late.everywhere = true;
		late.priority = 5000;
		late.state.tonemap = true;
		late.state.middle_gray = 0.5f;
		env.areas = { late };
		CHECK(near(look_frame(env, { 0, 0, 0 }).middle_gray, 0.5f));
		CHECK(near(look_frame(env, { 0, 0, 0 }, {}, {}, live).middle_gray, 0.8f));
	}

	// SOURCE: notes R18-VE-effectve R2, R8 and the checker: a visible effect VE blends its floats by its weight; outside
	// CullDistance (d > CullDistance) or past Lifetime (t > 1) it contributes nothing.
	TEST_CASE("render.look.unit: an effect-spawned environment outside CullDistance or past Lifetime gives no grading swap") {
		fx::EffectComponentDef c;
		c.kind = fx::ComponentKind::VisualEnvironment;
		c.cull_distance = 10.0f;
		c.lifetime = 1.0f;
		c.lifetime_curve = { 0, 0, -1, 1 };
		c.cull_distance_curve = { 0, -1, 0, 1 };
		c.cull_angle_curve = { 0, 0, 0, 1 };
		LookEnvironment env;
		env.base.correction = true;
		env.base.brightness = { 1.0f, 1.0f, 1.0f };
		env.base.lut = look_lut_index(env, env.base);
		CHECK(env.base.lut == 0);
		env.base.tonemap = true;
		env.base.middle_gray = 0.2f;
		env.grade_cubes["levels/x/cube_effect"] =
				std::vector<uint8_t>(kGradeLutSide * kGradeLutSide * kGradeLutSide * 4, 64);
		env.base.lut = look_lut_index(env, env.base);
		REQUIRE(env.base.lut >= 0);
		LookEffectEnvironment effect;
		effect.name = "fx/visualenviroments/fire/ve_fire_screenintensity";
		effect.source = "fx/ambient/generic/firesmoke/fire/generic/fx_amb_generic_fire_l_01";
		effect.priority = kLogicEnvironmentKey;
		effect.state.correction = true;
		effect.state.grading_enable = true;
		effect.state.grade_cube = "levels/x/cube_effect";
		effect.state.brightness = { 0.5f, 0.5f, 0.5f };
		effect.state.lut = look_lut_index(env, effect.state);
		REQUIRE(effect.state.lut >= 0);
		CHECK(effect.state.lut != env.base.lut);
		effect.state.tonemap = true;
		effect.state.middle_gray = 0.8f;
		env.effects = { effect };
		const fx::FxView view{ { 0, 0, 0 }, { 0, 0, 1 } };
		const auto weights = [&](const bf3::fx::Vec3 &p_position, float p_age) {
			std::vector<LookLogicWeight> out;
			const float w = fx::effect_environment_visibility(c, p_age, p_position, view);
			if (w > 1e-6f) {
				out.push_back(LookLogicWeight{ 0, w });
			}
			return out;
		};
		const std::vector<LookLogicWeight> near_w = weights({ 0, 0, 5 }, 0.0f);
		REQUIRE(near_w.size() == 1);
		const LookEnvState near_state = look_state(env, { 0, 0, 0 }, {}, {}, near_w);
		const LookFrame near_frame = look_frame(env, { 0, 0, 0 }, {}, {}, near_w);
		CHECK(near_frame.lut != env.base.lut);
		REQUIRE(near_frame.lut >= 0);
		REQUIRE(size_t(near_frame.lut) < env.luts.size());
		const LookVec3 near_probe{ 16.5f / float(kGradeLutSide), 16.5f / float(kGradeLutSide),
			16.5f / float(kGradeLutSide) };
		const LookVec3 near_want = look_grade_state(env, near_state, near_probe);
		const size_t near_at = ((size_t(16) * kGradeLutSide + 16) * kGradeLutSide + 16) * 4;
		for (size_t k = 0; k < 3; ++k) {
			const uint8_t byte = env.luts[size_t(near_frame.lut)][near_at + k];
			CHECK(std::abs(int(byte) - int(std::lround(std::clamp(near_want[k], 0.0f, 1.0f) * 255.0f))) <= 1);
		}
		const std::vector<LookLogicWeight> far_w = weights({ 0, 0, 10.01f }, 0.0f);
		CHECK(far_w.empty());
		const LookFrame far_frame = look_frame(env, { 0, 0, 0 }, {}, {}, far_w);
		CHECK(far_frame.lut == env.base.lut);
		CHECK(near(far_frame.middle_gray, 0.2f));
		const std::vector<LookLogicWeight> expired_w = weights({ 0, 0, 5 }, 1.01f);
		CHECK(expired_w.empty());
		const LookFrame expired_frame = look_frame(env, { 0, 0, 0 }, {}, {}, expired_w);
		CHECK(expired_frame.lut == env.base.lut);
		CHECK(near(expired_frame.middle_gray, 0.2f));
	}

	// SOURCE: notes R17-VE-post P6, TV5 and their checker: ScreenEffect is not blended; the last visible VE supplies the
	// shader, frame block, position and visibility w; Angle / 360 rounds to quarter turns; default FrameWidth 0.5.
	TEST_CASE("render.look.unit: the ScreenEffect is taken from the last visible environment and its frame is built") {
		CHECK(!look_screen_effect(look_frame_of(LookEnvState{})).on);
		CHECK(LookScreenEffect{}.frame_width == 0.5f);
		CHECK(LookScreenEffect{}.outer_opacity == 1.0f);
		CHECK(LookScreenEffect{}.inner_opacity == 1.0f);
		LookEnvironment env;
		LookArea a;
		a.name = "levels/x/ve_rain";
		a.priority = 1000;
		a.everywhere = true;
		a.state.screen = true;
		a.state.screen_effect.shader = "levels/mp_001/lighting/ve_mp001_screenraindrops_01";
		a.state.screen_effect.frame_width = 1.0f;
		a.state.screen_effect.angle = 44.0f;
		a.logic = true;
		LookArea b = a;
		b.name = "levels/x/ve_frame";
		b.priority = 2000;
		b.state.screen_effect.shader = "levels/x/frame";
		b.state.screen_effect.frame_type = 2;
		b.state.screen_effect.frame_width = 0.25f;
		b.state.screen_effect.outer_opacity = 0.25f;
		b.state.screen_effect.inner_opacity = 0.75f;
		b.state.screen_effect.angle = 90.0f;
		b.state.screen_effect.params = { 1.0f, 2.0f, 3.0f, 4.0f };
		b.state.screen_effect.position = { 5.0f, 6.0f, 7.0f };
		env.areas = { a, b };
		const LookAreaDrive b_zero[] = { { 1, 0.0f, false } };
		const LookScreenPass only_a = look_screen_effect(look_frame(env, { 0, 0, 0 }, {}, b_zero));
		CHECK(only_a.on);
		CHECK(only_a.shader == "levels/mp_001/lighting/ve_mp001_screenraindrops_01");
		CHECK(only_a.quarter_turns == 0);
		CHECK(near(only_a.visibility, 1.0f));
		CHECK(look_screen_effect_quads(only_a).size() == 8);
		const LookScreenPass both = look_screen_effect(look_frame(env, { 0, 0, 0 }));
		CHECK(both.shader == "levels/x/frame");
		CHECK(both.frame_type == 2);
		CHECK(both.quarter_turns == 1);
		CHECK(near(both.frame_width, 0.25f));
		CHECK(near(both.outer_opacity, 0.25f));
		CHECK(near(both.inner_opacity, 0.75f));
		CHECK(near(both.params[3], 4.0f));
		CHECK(near(both.position[2], 7.0f));
		CHECK(both.visibility == 1.0f);
		const LookAreaDrive b_low[] = { { 1, 0.25f, false } };
		const LookScreenPass w = look_screen_effect(look_frame(env, { 0, 0, 0 }, {}, b_low));
		CHECK(w.shader == "levels/x/frame");
		CHECK(near(w.visibility, 0.25f));
		CHECK(look_screen_effect_quads(w).size() == 1);
		LookScreenPass plain;
		plain.on = true;
		plain.frame_width = 0.5f;
		plain.inner_opacity = 0.2f;
		plain.outer_opacity = 0.8f;
		const std::vector<LookScreenQuad> quads = look_screen_effect_quads(plain);
		REQUIRE(quads.size() == 8);
		CHECK(near(quads[0].clip[0][0], -0.5f));
		CHECK(near(quads[0].clip[0][1], 0.5f));
		CHECK(near(quads[0].clip[2][0], 1.0f));
		CHECK(near(quads[0].opacity[0], 0.2f));
		CHECK(near(quads[0].opacity[2], 0.8f));
		CHECK(near(quads[0].uv[0][0], 0.25f));
		CHECK(near(quads[0].uv[0][1], 0.25f));
		CHECK(near(quads[0].uv[2][0], 1.0f));
		CHECK(quads[0].uv[2][1] == 0.0f);
		plain.quarter_turns = 1;
		const std::vector<LookScreenQuad> turned = look_screen_effect_quads(plain);
		CHECK(near(turned[0].clip[0][0], -0.5f));
		CHECK(near(turned[0].clip[0][1], -0.5f));
		CHECK(near(turned[0].uv[0][0], 0.25f));
		for (const float angle : { 90.0f, 179.9f, 270.0f, -90.0f, 360.0f }) {
			env.areas[0].state.screen_effect.angle = angle;
			const LookScreenPass pass = look_screen_effect(look_frame(env, { 0, 0, 0 }, {}, b_zero));
			const int32_t want = angle == 90.0f ? 1 : angle == 179.9f ? 2 : angle == 270.0f ? 3 : angle == -90.0f ? 3 : 0;
			CHECK(pass.quarter_turns == want);
		}
	}

	// SOURCE: notes R17-VE-post P9 and its checker: a blended ShaderParams entry is a global shader constant of its
	// name, so a translated constant lane named like it reads the global uniform instead of a material value.
	TEST_CASE("render.look.unit: a translated constant lane named like a ShaderParam reads the global uniform") {
		const std::vector<uint8_t> ps_blob = shader_param_pixel_program(), vs_blob = shader_param_vertex_program();
		Result<dxbc::Program> pixel = dxbc::parse(ps_blob);
		Result<dxbc::Program> vertex = dxbc::parse(vs_blob);
		REQUIRE(pixel.ok());
		REQUIRE(vertex.ok());
		ProgramRequest request;
		request.pixel = &*pixel;
		request.vertex = &*vertex;
		const std::vector<uint32_t> formats{ kDxgiR16G16B16A16Float, kDxgiR16G16Float };
		request.vertex_formats = formats;
		request.target = ProgramTarget::Forward;
		Result<TranslatedProgram> plain = translate_program(request);
		REQUIRE_MESSAGE(plain.ok(), (plain.ok() ? std::string() : plain.error().message));
		bool lane = false;
		for (const ProgramConstant &c : plain->constants) {
			for (const ProgramConstantLane &l : c.lanes) {
				lane = lane || l.value == "RimLightColor";
			}
		}
		CHECK(lane);
		CHECK(plain->code.find("uniform vec4 x1_0;") != std::string::npos);
		CHECK(plain->code.find("vec4 cb1_0 = vec4(x1_0.x, 0.0, 0.0, 0.0);") != std::string::npos);
		const std::vector<LookShaderParam> params{ LookShaderParam{ "RimLightColor", { 2.0f, 2.0f, 2.0f, 2.0f } } };
		const std::vector<std::string> declared{ "RimLightColor" };
		LookShaderParamSource::shared()->set(params, declared);
		use_shader_param_globals(request, LookShaderParamSource::shared());
		Result<TranslatedProgram> filled = translate_program(request);
		REQUIRE_MESSAGE(filled.ok(), (filled.ok() ? std::string() : filled.error().message));
		const auto line_of = [](const std::string &p_code, std::string_view p_part) {
			const size_t at = p_code.find(p_part);
			if (at == std::string::npos) {
				return std::string("(none)");
			}
			const size_t start = p_code.rfind('\n', at);
			const size_t end = p_code.find('\n', at);
			return p_code.substr(start == std::string::npos ? 0 : start + 1, end - (start == std::string::npos ? 0 : start + 1));
		};
		std::printf("render.look.unit: ShaderParam lane plain: %s | filled: %s\n", line_of(plain->code, "cb1_0").c_str(),
				line_of(filled->code, "cb1_0").c_str());
		CHECK(filled->code.find("global uniform vec4 RimLightColor;") != std::string::npos);
		CHECK(filled->code.find("vec4 cb1_0 = vec4(RimLightColor.x, 0.0, 0.0, 0.0);") != std::string::npos);
		CHECK(filled->code.find("uniform vec4 x1_0;") == std::string::npos);
		for (const ProgramConstant &c : filled->constants) {
			for (const ProgramConstantLane &l : c.lanes) {
				CHECK(l.value != "RimLightColor");
			}
		}
		CHECK(LookShaderParamSource::shared()->declares("rimlightcolor"));
		CHECK(!LookShaderParamSource::shared()->declares("OtherParam"));
		CHECK(look_shader_param_global_name("RimLightColor") == "RimLightColor");
		CHECK(look_shader_param_global_name("2 bad-name") == "bf3_sp_2_bad_name");
		LookShaderParamSource::shared()->set({}, {});
	}

	// SOURCE: notes R17-VE-post TV4 and R17-VE-blend R4 c with their checkers: a ShaderParams name is inserted as it is
	// by the first visible environment, lerped by later ones, and at most 16 names are kept.
	TEST_CASE("render.look.unit: ShaderParams blend by name") {
		LookEnvironment env;
		LookArea a;
		a.name = "levels/x/ve_a";
		a.priority = 1000;
		a.everywhere = true;
		a.logic = true;
		a.state.shader_params.push_back(LookShaderParam{ "RimLightColor", { 2.0f, 2.0f, 2.0f, 2.0f } });
		LookArea b = a;
		b.name = "levels/x/ve_b";
		b.priority = 2000;
		b.visibility = 0.25f;
		b.state.shader_params = { LookShaderParam{ "RimLightColor", { 0.0f, 0.0f, 0.0f, 0.0f } } };
		env.areas = { a, b };
		const LookEnvState both = look_state(env, { 0, 0, 0 });
		const std::optional<std::array<float, 4>> blended = look_shader_param(both, "RimLightColor");
		REQUIRE(blended.has_value());
		for (float v : *blended) {
			CHECK(near(v, 1.5f));
		}
		const LookAreaDrive a_off[] = { { 0, 0.0f, false } };
		const std::optional<std::array<float, 4>> only_b =
				look_shader_param(look_state(env, { 0, 0, 0 }, {}, a_off), "RimLightColor");
		REQUIRE(only_b.has_value());
		for (float v : *only_b) {
			CHECK(v == 0.0f);
		}
		LookEnvironment many;
		LookArea full;
		full.name = "levels/x/ve_full";
		full.everywhere = true;
		for (size_t i = 0; i < kMaxShaderParams; ++i) {
			full.state.shader_params.push_back(LookShaderParam{ "P" + std::to_string(i), { float(i), 0, 0, 0 } });
		}
		LookArea extra = full;
		extra.name = "levels/x/ve_extra";
		extra.priority = 1;
		extra.state.shader_params = { LookShaderParam{ "P3", { 9.0f, 0, 0, 0 } },
			LookShaderParam{ "Q", { 1, 1, 1, 1 } } };
		many.areas = { full, extra };
		const LookEnvState capped = look_state(many, { 0, 0, 0 });
		CHECK(capped.shader_params.size() == kMaxShaderParams);
		CHECK(near((*look_shader_param(capped, "P3"))[0], 9.0f));
		CHECK(!look_shader_param(capped, "Q").has_value());
		const std::vector<std::string> names = look_shader_param_names(many);
		CHECK(names.size() == kMaxShaderParams + 1);
	}

	TEST_CASE("render.look.unit: the HDR exposure rule: Rec.601 luminance, key over luminance plus 0.001, clamp, "
			  "adaptation") {
		CHECK(near(exposure_luminance({ 1, 0, 0 }), 0.30f));
		CHECK(near(exposure_luminance({ 0, 1, 0 }), 0.59f));
		CHECK(near(exposure_luminance({ 0, 0, 1 }), 0.11f));
		CHECK(near(exposure_luminance({ 1, 1, 1 }), 1.0f));
		// SOURCE: notes R18-VE-bloom-exposure P2-P4 and its checker: log input is ln(lum + 1e-5), the CPU takes
		// natural exp, guards are 1e-5 <= L <= 10000.0098.
		const LookVec3 black_white[] = { { 0, 0, 0 }, { 1, 1, 1 } };
		CHECK(near(exposure_log_average(black_white),
				std::sqrt(kExposureLogOffset * (1.0f + kExposureLogOffset)), 1e-6f));
		CHECK(near(exposure_log_luminance({ 0, 0, 0 }), std::log(kExposureLogOffset), 1e-6f));
		CHECK(near(exposure_log_luminance({ 0.5f, 0.5f, 0.5f }), std::log(0.5f + kExposureLogOffset), 1e-6f));
		const LookVec3 reds[] = { { 1, 0, 0 }, { 1, 0, 0 } };
		CHECK(near(exposure_log_average(reds), 0.30f + kExposureLogOffset, 1e-6f));
		const LookVec3 red_green[] = { { 1, 0, 0 }, { 0, 1, 0 } };
		CHECK(near(exposure_log_average(red_green), std::sqrt(0.30001f * 0.59001f), 1e-5f));
		CHECK(near(exposure_log_average(std::span<const LookVec3>()), 0.0f));
		CHECK(!exposure_luminance_valid(0.000005f));
		CHECK(!exposure_luminance_valid(20000.0f));
		CHECK(!exposure_luminance_valid(10000.02f));
		CHECK(!exposure_luminance_valid(std::numeric_limits<float>::quiet_NaN()));
		CHECK(exposure_luminance_valid(0.00001f));
		CHECK(exposure_luminance_valid(10000.0f));
		CHECK(exposure_luminance_valid(kExposureMaxLuminance));
		const LookExposure open{ 0.18f, 0.01f, 100.0f, 0.8f };
		CHECK(near(exposure_target(0.179f, open), 1.0f));
		CHECK(near(exposure_target(0.0f, open), 100.0f));
		const LookExposure caspian{ 0.12f, 1.1f, 3.0f, 0.8f };
		CHECK(near(exposure_target(0.5f, caspian), 1.1f));
		CHECK(near(exposure_target(0.01f, caspian), 3.0f));
		CHECK(near(exposure_target(0.059f, caspian), 2.0f));

		const ExposureState first = exposure_step(ExposureState{}, 0.059f, caspian, 0.016f, false);
		CHECK(first.measured);
		CHECK(near(first.exposure, 2.0f));
		CHECK(near(first.luminance, 0.059f));
		const ExposureState held = exposure_step(first, 0.000005f, caspian, 0.016f, false);
		CHECK(held.exposure == first.exposure);
		CHECK(held.luminance == first.luminance);
		CHECK(!exposure_step(ExposureState{}, 20000.0f, caspian, 0.016f, false).measured);
		const ExposureState half = exposure_step(first, 0.5f, caspian, 0.4f, false);
		CHECK(near(half.exposure, 1.55f));
		CHECK(near(exposure_step(first, 0.5f, caspian, 0.8f, false).exposure, 1.1f));
		CHECK(near(exposure_step(first, 0.5f, caspian, 5.0f, false).exposure, 1.1f));
		CHECK(near(exposure_step(first, 0.5f, caspian, 0.4f, true).exposure, 1.1f));
		const LookExposure instant{ 0.12f, 1.1f, 3.0f, 0.01f };
		CHECK(near(exposure_step(first, 0.5f, instant, 0.001f, false).exposure, 1.1f));
		ExposureState low_prev;
		low_prev.exposure = 0.1f;
		low_prev.smoothed_target = 0.1f;
		low_prev.measured = true;
		const LookExposure clamped{ 0.18f, 0.3f, 3.0f, 2.0f };
		CHECK(near(exposure_step(low_prev, 0.9f, clamped, 1.0f / 60.0f, false).exposure, 0.3f, 1e-6f));
		LookExposure forced_exp = caspian;
		forced_exp.force_exposure = 0.7f;
		CHECK(near(exposure_step(first, 0.0f, forced_exp, 1.0f / 60.0f, false).exposure, 0.7f, 1e-6f));
		CHECK(near(exposure_step(first, 0.000005f, caspian, 1.0f / 60.0f, false).exposure, first.exposure, 1e-6f));
	}

	TEST_CASE("render.look.unit: the tonemap method is taken from any visible environment and reaches the frame") {
		LookEnvironment env;
		env.base.tonemap = true;
		env.base.tonemap_method = LookTonemap::FilmicNeutral;
		env.base.exposure_time = 0.8f;
		LookArea area;
		area.volume.kind = level::AreaVolume::Kind::Box;
		area.volume.half = { 1.0f, 1.0f, 1.0f };
		area.fade = 2.0f;
		area.state.tonemap = true;
		area.state.tonemap_method = LookTonemap::Filmic;
		area.state.exposure_time = 0.4f;
		env.areas.push_back(area);
		const LookFrame inside = look_frame(env, { 0, 0, 0 });
		CHECK(inside.tonemap == LookTonemap::Filmic);
		CHECK(near(inside.exposure_time, 0.4f));
		const LookFrame outside = look_frame(env, { 10, 0, 0 });
		CHECK(outside.tonemap == LookTonemap::FilmicNeutral);
		CHECK(near(outside.exposure_time, 0.8f));
		CHECK(look_frame(env, { 2.5f, 0, 0 }).tonemap == LookTonemap::Filmic);
		CHECK(look_frame(env, { 2.99f, 0, 0 }).tonemap == LookTonemap::Filmic);
		CHECK(look_frame(env, { 3.0f, 0, 0 }).tonemap == LookTonemap::FilmicNeutral);
		CHECK(look_frame(env, { 1.5f, 0, 0 }).tonemap == LookTonemap::Filmic);
		const LookExposure e = look_exposure_of(inside);
		CHECK(near(e.adjust_time, 0.4f));
		CHECK(near(e.middle_gray, inside.middle_gray));
		CHECK(std::string(look_tonemap_name(LookTonemap::Filmic)) == "Filmic");
		CHECK(std::string(look_tonemap_name(LookTonemap::FilmicNeutral)) == "FilmicNeutral");
	}

	TEST_CASE("render.look.unit: environments blend from the manager defaults in key order, everywhere ones at their "
			  "visibility") {
		// SOURCE: notes R17-VE-blend R6 and its checker: the default Tonemap block.
		const LookFrame none = look_frame(LookEnvironment{}, { 0, 0, 0 });
		CHECK(near(none.middle_gray, 0.25f));
		CHECK(near(none.min_exposure, 0.3f));
		CHECK(near(none.max_exposure, 3.0f));
		CHECK(near(none.exposure_time, 2.0f));
		CHECK(none.tonemap == LookTonemap::FilmicNeutral);
		CHECK(near(none.bloom[0], 0.05f));
		CHECK(near(none.bloom[2], 0.05f));

		LookEnvironment env;
		env.base.tonemap = true;
		env.base.max_exposure = 5.0f;
		LookArea box;
		box.priority = 100;
		box.volume.kind = level::AreaVolume::Kind::Box;
		box.volume.half = { 1.0f, 1.0f, 1.0f };
		box.fade = 1.0f;
		box.state.tonemap = true;
		box.state.max_exposure = 7.0f;
		box.state.tonemap_method = LookTonemap::Filmic;
		LookArea late;
		late.priority = 200;
		late.everywhere = true;
		late.visibility = 0.5f;
		late.state.tonemap = true;
		late.state.max_exposure = 9.0f;
		late.state.tonemap_method = LookTonemap::FilmicNeutral;
		env.areas = { box, late };
		CHECK(look_area_weight(late, { 1000, 0, 0 }) == 0.5f);
		const LookFrame inside = look_frame(env, { 0, 0, 0 });
		CHECK(near(inside.max_exposure, 8.0f));
		CHECK(inside.tonemap == LookTonemap::FilmicNeutral);
		const LookFrame outside = look_frame(env, { 10, 0, 0 });
		CHECK(near(outside.max_exposure, 7.0f));
		env.areas[1].visibility = 1e-7f;
		CHECK(look_frame(env, { 0, 0, 0 }).tonemap == LookTonemap::Filmic);

		// SOURCE: notes R17-VE-blend R4 d: the blended SunRotationY is clamped to [0, 180] degrees.
		LookEnvState high;
		high.light = true;
		high.sun_rotation_x = 0.0f;
		high.sun_rotation_y = 200.0f;
		LookEnvState top = high;
		top.sun_rotation_y = 180.0f;
		CHECK(near(look_frame_of(high).sun_direction[1], look_frame_of(top).sun_direction[1]));
		CHECK(near(look_frame_of(high).sun_direction[2], look_frame_of(top).sun_direction[2]));
	}

	// SOURCE: notes R18-VE-effectve R8 and its checker: ColorCorrection's Brightness, Contrast and Saturation lerp by
	// weight; Enable, ColorGradingEnable and ColorGradingTexture take the VE's value; grading pairs blend by weight.
	TEST_CASE("render.look.unit: color correction lerps its floats and takes the grading texture only when enabled") {
		const size_t n = kGradeLutSide;
		const auto cube_of = [&](uint8_t p_add) {
			std::vector<uint8_t> cube(n * n * n * 4);
			for (size_t b = 0; b < n; ++b) {
				for (size_t g = 0; g < n; ++g) {
					for (size_t r = 0; r < n; ++r) {
						const size_t at = ((b * n + g) * n + r) * 4;
						cube[at + 0] = uint8_t(std::min(255, int(r * 255 / (n - 1)) + p_add));
						cube[at + 1] = uint8_t(std::min(255, int(g * 255 / (n - 1)) + p_add));
						cube[at + 2] = uint8_t(std::min(255, int(b * 255 / (n - 1)) + p_add));
						cube[at + 3] = 255;
					}
				}
			}
			return cube;
		};
		LookEnvironment env;
		env.base.correction = true;
		env.base.brightness = { 1.0f, 0.8f, 0.6f };
		env.base.contrast = { 0.9f, 1.0f, 1.1f };
		env.base.saturation = { 1.0f, 0.5f, 0.25f };
		env.base.grading_enable = true;
		env.base.grade_cube = "levels/x/cube_night";
		env.base.grade_pairs = { LookGradePair{ 1.0f, "levels/x/cube_night" } };
		env.grade_cubes["levels/x/cube_night"] = cube_of(0);
		env.base.lut = look_lut_index(env, env.base);
		CHECK(env.base.lut == 0);
		LookArea fire;
		fire.volume.kind = level::AreaVolume::Kind::Box;
		fire.volume.half = { 1.0f, 1.0f, 1.0f };
		fire.fade = 2.0f;
		fire.state.correction = true;
		fire.state.brightness = { 0.2f, 0.2f, 0.2f };
		fire.state.contrast = { 1.0f, 1.0f, 1.0f };
		fire.state.saturation = { 1.0f, 1.0f, 1.0f };
		fire.state.grading_enable = false;
		env.areas = { fire };
		const LookEnvState half = look_state(env, { 2.0f, 0.0f, 0.0f });
		REQUIRE(half.correction);
		CHECK(near(half.brightness[0], 0.6f));
		CHECK(near(half.brightness[1], 0.5f));
		CHECK(near(half.brightness[2], 0.4f));
		CHECK(near(half.contrast[0], 0.95f));
		CHECK(near(half.saturation[0], 1.0f));
		CHECK(half.grade_cube.empty());
		REQUIRE(half.grade_pairs.size() == 1);
		CHECK(half.grade_pairs[0].cube == "levels/x/cube_night");
		const LookFrame half_frame = look_frame(env, { 2.0f, 0.0f, 0.0f });
		REQUIRE(half_frame.lut >= 0);
		CHECK(half_frame.lut != env.base.lut);
		REQUIRE(size_t(half_frame.lut) < env.luts.size());
		const LookVec3 display{ (15.5f) / float(n), (7.5f) / float(n), (23.5f) / float(n) };
		const LookVec3 want = look_grade_state(env, half, display);
		const size_t cell = ((23 * n + 7) * n + 15) * 4;
		for (size_t k = 0; k < 3; ++k) {
			const uint8_t byte = env.luts[size_t(half_frame.lut)][cell + k];
			CHECK(std::abs(int(byte) - int(std::lround(std::clamp(want[k], 0.0f, 1.0f) * 255.0f))) <= 1);
		}
		fire.state.grading_enable = true;
		fire.state.grade_cube = "levels/x/cube_fire";
		env.grade_cubes["levels/x/cube_fire"] = cube_of(40);
		env.areas = { fire };
		const LookEnvState lit = look_state(env, { 2.0f, 0.0f, 0.0f });
		REQUIRE(lit.correction);
		CHECK(near(lit.brightness[0], 0.6f));
		CHECK(lit.grade_cube == "levels/x/cube_fire");
		REQUIRE(lit.grade_pairs.size() == 2);
		CHECK(lit.grade_pairs[0].cube == "levels/x/cube_night");
		CHECK(near(lit.grade_pairs[1].weight, 0.5f));
		CHECK(lit.grade_pairs[1].cube == "levels/x/cube_fire");
		const LookFrame lit_frame = look_frame(env, { 2.0f, 0.0f, 0.0f });
		REQUIRE(lit_frame.lut >= 0);
		REQUIRE(size_t(lit_frame.lut) < env.luts.size());
		CHECK(lit_frame.lut != half_frame.lut);
		const LookVec3 lit_want = look_grade_state(env, lit, display);
		for (size_t k = 0; k < 3; ++k) {
			const uint8_t byte = env.luts[size_t(lit_frame.lut)][cell + k];
			CHECK(std::abs(int(byte) - int(std::lround(std::clamp(lit_want[k], 0.0f, 1.0f) * 255.0f))) <= 1);
		}
		fire.state.grading_enable = false;
		fire.state.grade_cube = "";
		fire.state.brightness = env.base.brightness;
		fire.state.contrast = env.base.contrast;
		fire.state.saturation = env.base.saturation;
		env.areas = { fire };
		const LookEnvState same = look_state(env, { 2.0f, 0.0f, 0.0f });
		CHECK(same.grade_cube.empty());
		REQUIRE(same.grade_pairs.size() == 1);
		CHECK(same.grade_pairs[0].cube == "levels/x/cube_night");
		CHECK(look_frame(env, { 2.0f, 0.0f, 0.0f }).lut == env.base.lut);
	}

	// SOURCE: notes R17-VE-blend R4 c and BF3 ve_fire_screenintensity's ColorCorrection (ColorGradingEnable false,
	// Brightness (1, 0.521, 0.311), Contrast 1.5, Saturation 1.25): the floats fade by weight over the kept cube.
	TEST_CASE("render.look.unit: an effect VE's grading fades in by its blend weight like the fire VE") {
		const size_t n = kGradeLutSide;
		std::vector<uint8_t> identity(n * n * n * 4);
		for (size_t b = 0; b < n; ++b) {
			for (size_t g = 0; g < n; ++g) {
				for (size_t r = 0; r < n; ++r) {
					const size_t at = ((b * n + g) * n + r) * 4;
					identity[at + 0] = uint8_t(std::lround((float(r) / float(n - 1)) * 255.0f));
					identity[at + 1] = uint8_t(std::lround((float(g) / float(n - 1)) * 255.0f));
					identity[at + 2] = uint8_t(std::lround((float(b) / float(n - 1)) * 255.0f));
					identity[at + 3] = 255;
				}
			}
		}
		const std::string forest = "levels/mp_007/lighting/colorcube_linear_forest";
		LookEnvironment env;
		env.base.correction = true;
		env.base.saturation = { 0.85f, 0.85f, 0.85f };
		env.base.grading_enable = true;
		env.base.grade_cube = forest;
		env.base.grade_pairs = { LookGradePair{ 1.0f, forest } };
		env.grade_cubes.emplace(forest, identity);
		env.base.lut = look_lut_index(env, env.base);
		CHECK(env.base.lut == 0);
		LookEffectEnvironment fire;
		fire.name = "fx/visualenviroments/fire/ve_fire_screenintensity";
		fire.source = "fx/ambient/generic/firesmoke/fire/generic/fx_amb_generic_fire_l_01";
		fire.priority = kLogicEnvironmentKey;
		fire.state.correction = true;
		fire.state.lut = 1;
		fire.state.brightness = { 1.0f, 0.521f, 0.311f };
		fire.state.contrast = { 1.5f, 1.5f, 1.5f };
		fire.state.saturation = { 1.25f, 1.25f, 1.25f };
		env.effects = { fire };
		const auto state_at = [&](float p_w) {
			const LookLogicWeight live[] = { { 0, p_w } };
			return p_w > 0.0f ? look_state(env, { 0, 0, 0 }, {}, {}, live) : look_state(env, { 0, 0, 0 });
		};
		const auto frame_at = [&](float p_w) {
			const LookLogicWeight live[] = { { 0, p_w } };
			return p_w > 0.0f ? look_frame(env, { 0, 0, 0 }, {}, {}, live) : look_frame(env, { 0, 0, 0 });
		};
		const auto value_at = [&](const LookFrame &p_f, size_t p_channel) {
			REQUIRE(p_f.lut >= 0);
			REQUIRE(size_t(p_f.lut) < env.luts.size());
			return int(env.luts[size_t(p_f.lut)][((size_t(16) * n + size_t(16)) * n + size_t(16)) * 4 + p_channel]);
		};
		const LookEnvState base_state = state_at(0.0f);
		const LookEnvState full_state = state_at(1.0f);
		const LookFrame base_frame = frame_at(0.0f);
		const LookFrame full_frame = frame_at(1.0f);
		CHECK(base_state.correction);
		CHECK(full_state.correction);
		CHECK(near(base_state.brightness[1], 1.0f));
		CHECK(near(full_state.brightness[1], 0.521f));
		CHECK(near(full_state.contrast[0], 1.5f));
		CHECK(near(full_state.saturation[0], 1.25f));
		// SOURCE: notes R18-VE-effectve R8 and its checker: the fire VE takes the CC fields (grading disabled, no
		// texture) while the base VE's grading pair stays in the weighted blend list.
		CHECK(full_state.grade_cube.empty());
		CHECK(!full_state.grading_enable);
		REQUIRE(full_state.grade_pairs.size() == 1);
		CHECK(full_state.grade_pairs[0].cube == forest);
		CHECK(near(full_state.grade_pairs[0].weight, 1.0f));
		CHECK(near(state_at(0.25f).brightness[1], 1.0f + (0.521f - 1.0f) * 0.25f));
		CHECK(near(state_at(0.5f).contrast[0], 1.25f));
		CHECK(near(state_at(0.5f).saturation[0], 0.85f + (1.25f - 0.85f) * 0.5f));
		CHECK(near(state_at(0.75f).saturation[0], 0.85f + (1.25f - 0.85f) * 0.75f));
		const LookVec3 probe{ 16.5f / 32.0f, 16.5f / 32.0f, 16.5f / 32.0f };
		int previous_green = 300;
		for (const float w : { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f }) {
			const LookFrame f = frame_at(w);
			const LookEnvState st = state_at(w);
			const LookVec3 expected = look_grade_state(env, st, probe);
			for (size_t k = 0; k < 3; ++k) {
				const int got = value_at(f, k);
				CHECK(std::abs(got - int(std::lround(expected[k] * 255.0f))) <= 1);
			}
			const int green = value_at(f, 1);
			CHECK(green < previous_green);
			previous_green = green;
		}
		const int base_blue = value_at(base_frame, 2);
		const int half_blue = value_at(frame_at(0.5f), 2);
		const int full_blue = value_at(full_frame, 2);
		CHECK(half_blue < base_blue);
		CHECK(full_blue < half_blue);
		const LookEnvState tiny_state = state_at(1e-4f);
		const LookFrame tiny = frame_at(1e-4f);
		CHECK(tiny.lut == 0);
		CHECK(near(tiny_state.brightness[1], 1.0f));
		CHECK(value_at(tiny, 1) == value_at(base_frame, 1));
		LookEnvironment bare;
		bare.effects = { fire };
		const LookLogicWeight half_live[] = { { 0, 0.5f } };
		const LookEnvState bare_half = look_state(bare, { 0, 0, 0 }, {}, {}, half_live);
		REQUIRE(bare_half.correction);
		CHECK(near(bare_half.brightness[1], 1.0f + (0.521f - 1.0f) * 0.5f));
		REQUIRE(bare_half.lut >= 0);
		REQUIRE(size_t(bare_half.lut) < bare.luts.size());
		const int bare_green = int(bare.luts[size_t(bare_half.lut)]
				[((size_t(16) * n + size_t(16)) * n + size_t(16)) * 4 + 1]);
		CHECK(bare_green < int(std::lround((16.5f / 32.0f) * 255.0f)));
		CHECK(bare_green > value_at(full_frame, 1));
		// SOURCE: notes R18-VE-effectve R8 and its checker: a grading-enabled VE at fractional weight appends its pair,
		// so the cube blends with the base VE's cube by quantised weight instead of snapping whole.
		std::vector<uint8_t> shifted(n * n * n * 4);
		for (size_t i = 0; i < n * n * n; ++i) {
			shifted[i * 4 + 0] = uint8_t((i % 240) + 10);
			shifted[i * 4 + 1] = uint8_t((i % 230) + 5);
			shifted[i * 4 + 2] = uint8_t((i % 220) + 1);
			shifted[i * 4 + 3] = 255;
		}
		fire.state.grading_enable = true;
		fire.state.grade_cube = "levels/x/cube_fire";
		env.grade_cubes["levels/x/cube_fire"] = shifted;
		env.effects = { fire };
		const LookLogicWeight half_effect[] = { { 0, 0.5f } };
		const LookEnvState cube_state = look_state(env, { 0, 0, 0 }, {}, {}, half_effect);
		CHECK(cube_state.grade_cube == "levels/x/cube_fire");
		REQUIRE(cube_state.grade_pairs.size() == 2);
		CHECK(near(cube_state.grade_pairs[1].weight, 0.5f));
		const LookFrame cube_frame = frame_at(0.5f);
		REQUIRE(cube_frame.lut >= 0);
		REQUIRE(size_t(cube_frame.lut) < env.luts.size());
		const LookVec3 cube_want = look_grade_state(env, cube_state, probe);
		for (size_t k = 0; k < 3; ++k) {
			const int got = value_at(cube_frame, k);
			CHECK(std::abs(got - int(std::lround(cube_want[k] * 255.0f))) <= 1);
		}
	}

	// WHY: notes R17-VE-blend R4 c lerps floats and R18-VE-effectve R8 quantises pairs, so the 1/64 float key plus
	// round(w*256) pair key reuses LUTs within a step and the 64-slot cache evicts LRU beyond that.
	TEST_CASE("render.look.unit: a fire fade caches its blended LUTs in 1/64 steps and reuses them") {
		const std::string forest = "levels/mp_007/lighting/colorcube_linear_forest";
		LookEnvironment env;
		env.base.correction = true;
		env.base.saturation = { 0.85f, 0.85f, 0.85f };
		env.base.grading_enable = true;
		env.base.grade_cube = forest;
		env.base.grade_pairs = { LookGradePair{ 1.0f, forest } };
		env.grade_cubes.emplace(forest, std::vector<uint8_t>(kGradeLutSide * kGradeLutSide * kGradeLutSide * 4, 128));
		env.base.lut = look_lut_index(env, env.base);
		LookEffectEnvironment fire;
		fire.name = "fx/visualenviroments/fire/ve_fire_screenintensity";
		fire.source = "fx/ambient/generic/firesmoke/fire/generic/fx_amb_generic_fire_l_01";
		fire.priority = kLogicEnvironmentKey;
		fire.state.correction = true;
		fire.state.lut = 1;
		fire.state.brightness = { 1.0f, 0.521f, 0.311f };
		fire.state.contrast = { 1.5f, 1.5f, 1.5f };
		fire.state.saturation = { 1.25f, 1.25f, 1.25f };
		env.effects = { fire };
		const auto fade = [&](int p_frames) {
			std::vector<int32_t> luts;
			for (int k = 0; k <= p_frames; ++k) {
				const LookLogicWeight live[] = { { 0, float(k) / float(p_frames) } };
				luts.push_back(look_frame(env, { 0, 0, 0 }, {}, {}, live).lut);
			}
			return luts;
		};
		const uint64_t builds_start = env.lut_builds;
		const size_t start = env.luts.size();
		const std::vector<int32_t> first = fade(60);
		const uint64_t built = env.lut_builds - builds_start;
		const size_t added = env.luts.size() - start;
		CHECK(built > 0);
		CHECK(built < 60);
		CHECK(added <= built);
		for (const int32_t lut : first) {
			CHECK(lut >= 0);
			REQUIRE(size_t(lut) < env.luts.size());
		}
		const uint64_t sweep_start = env.lut_builds;
		for (int k = 0; k <= 256; ++k) {
			const LookLogicWeight live[] = { { 0, float(k) / 256.0f } };
			look_frame(env, { 0, 0, 0 }, {}, {}, live);
		}
		const size_t cached = env.luts.size();
		const uint64_t sweep_built = env.lut_builds - sweep_start;
		std::printf("render.look.unit fire fade: 61 frames built %llu LUTs, 0..1 sweep built %llu, cached %zu slots of "
					"%zu bytes, %llu evictions\n",
				(unsigned long long)built, (unsigned long long)sweep_built, cached,
				static_cast<size_t>(kGradeLutSide) * kGradeLutSide * kGradeLutSide * 4,
				(unsigned long long)env.lut_evictions);
		CHECK(cached == kLookLutCacheCap);
		CHECK(sweep_built > 0);
		CHECK(env.lut_evictions > 0);
		const uint64_t again_start = env.lut_builds;
		const std::vector<int32_t> again = fade(60);
		CHECK(env.luts.size() == cached);
		for (const int32_t lut : again) {
			CHECK(lut >= 0);
			REQUIRE(size_t(lut) < env.luts.size());
		}
		CHECK(env.lut_builds > again_start);
		for (int round = 0; round < 2; ++round) {
			fade(60);
		}
		CHECK(env.luts.size() == cached);
	}

	// WHY: alternating Metro area VEs and a fire can produce hundreds of distinct 1/64 keys, and each LUT is
	// 128 KiB on the CPU and another 128 KiB uploaded; the cache keeps at most 64 entries.
	TEST_CASE("render.look.unit: the LUT cache caps at 64 entries, evicts LRU and pins the active frame") {
		const size_t n = kGradeLutSide;
		std::vector<uint8_t> cube(n * n * n * 4);
		for (size_t b = 0; b < n; ++b) {
			for (size_t g = 0; g < n; ++g) {
				for (size_t r = 0; r < n; ++r) {
					const size_t at = ((b * n + g) * n + r) * 4;
					cube[at + 0] = uint8_t(std::lround((float(r) / float(n - 1)) * 255.0f));
					cube[at + 1] = uint8_t(std::lround((float(g) / float(n - 1)) * 255.0f));
					cube[at + 2] = uint8_t(std::lround((float(b) / float(n - 1)) * 255.0f));
					cube[at + 3] = 255;
				}
			}
		}
		const std::string cube_name = "levels/x/cube_cycle";
		const auto with_brightness = [](LookEnvState p_state, float p_v) {
			p_state.brightness = { p_v, 1.0f, 1.0f };
			return p_state;
		};
		// WHY: the cache key rounds each float to 1/64, so a hit's LUT can come from a state up to half a step away
		// from the queried one; 6/255 covers that step over contrast, brightness and saturation.
		const auto check_lut = [&](const LookEnvironment &p_env, const LookEnvState &p_state, int32_t p_index) {
			REQUIRE(p_index >= 0);
			REQUIRE(size_t(p_index) < p_env.luts.size());
			REQUIRE(p_env.luts[size_t(p_index)].size() == n * n * n * 4);
			const size_t at = ((size_t(16) * n + 16) * n + 16) * 4;
			const LookVec3 probe{ 16.5f / 32.0f, 16.5f / 32.0f, 16.5f / 32.0f };
			const LookVec3 want = look_grade(p_state, cube, probe);
			for (size_t k = 0; k < 3; ++k) {
				CHECK(std::abs(int(p_env.luts[size_t(p_index)][at + k]) -
							   int(std::lround(std::clamp(want[k], 0.0f, 1.0f) * 255.0f))) <= 6);
			}
		};
		LookEnvironment env;
		env.base.correction = true;
		env.base.grading_enable = true;
		env.base.grade_cube = cube_name;
		env.grade_cubes[cube_name] = cube;
		constexpr int kStates = 96;
		for (int i = 0; i < kStates; ++i) {
			const LookEnvState s = with_brightness(env.base, 1.0f + float(i) / 64.0f);
			const int32_t index = look_lut_index(env, s);
			check_lut(env, s, index);
			CHECK(env.luts.size() <= kLookLutCacheCap);
		}
		CHECK(env.luts.size() == kLookLutCacheCap);
		CHECK(env.lut_builds == kStates);
		CHECK(env.lut_evictions == uint64_t(kStates) - kLookLutCacheCap);
		for (int round = 0; round < 3; ++round) {
			const uint64_t builds = env.lut_builds;
			for (int i = 0; i < kStates; ++i) {
				const LookEnvState s = with_brightness(env.base, 1.0f + float(i) / 64.0f);
				const int32_t index = look_lut_index(env, s);
				check_lut(env, s, index);
				CHECK(env.luts.size() <= kLookLutCacheCap);
			}
			CHECK(env.luts.size() == kLookLutCacheCap);
			CHECK(env.lut_builds > builds);
		}
		const uint64_t hit_builds = env.lut_builds;
		const LookEnvState hot = with_brightness(env.base, 1.0f + 95.0f / 64.0f);
		const int32_t hit_a = look_lut_index(env, hot);
		const int32_t hit_b = look_lut_index(env, hot);
		CHECK(hit_a == hit_b);
		CHECK(env.lut_builds == hit_builds);

		LookEnvironment lru;
		lru.base = env.base;
		lru.grade_cubes = env.grade_cubes;
		for (int i = 0; i < int(kLookLutCacheCap); ++i) {
			CHECK(look_lut_index(lru, with_brightness(lru.base, 1.0f + float(i) / 64.0f)) == i);
		}
		CHECK(lru.luts.size() == kLookLutCacheCap);
		CHECK(lru.lut_evictions == 0);
		const uint64_t lru_builds = lru.lut_builds;
		const LookEnvState lru_zero = with_brightness(lru.base, 1.0f);
		CHECK(look_lut_index(lru, lru_zero) == 0);
		CHECK(lru.lut_builds == lru_builds);
		CHECK(look_lut_index(lru, with_brightness(lru.base, 2.0f)) == 1);
		CHECK(lru.lut_evictions == 1);
		const uint64_t after_evict = lru.lut_builds;
		CHECK(look_lut_index(lru, lru_zero) == 0);
		CHECK(lru.lut_builds == after_evict);
		check_lut(lru, with_brightness(lru.base, 1.0f + 1.0f / 64.0f),
				look_lut_index(lru, with_brightness(lru.base, 1.0f + 1.0f / 64.0f)));
		CHECK(lru.lut_builds == after_evict + 1);
		CHECK(lru.lut_evictions == 2);

		LookEnvironment pinned;
		pinned.base = env.base;
		pinned.grade_cubes = env.grade_cubes;
		for (int i = 0; i < int(kLookLutCacheCap); ++i) {
			look_lut_index(pinned, with_brightness(pinned.base, 1.0f + float(i) / 64.0f));
		}
		const LookEnvState pinned_state = with_brightness(pinned.base, 1.0f + 5.0f / 64.0f);
		const int32_t pin_slot = look_lut_index(pinned, pinned_state);
		CHECK(pin_slot == 5);
		const std::string pin_key = pinned.lut_keys[size_t(pin_slot)];
		const std::vector<uint8_t> pin_bytes = pinned.luts[size_t(pin_slot)];
		look_lut_pin(pinned, pin_slot);
		for (int i = 0; i < 100; ++i) {
			const LookEnvState s = with_brightness(pinned.base, 4.0f + float(i) / 64.0f);
			const int32_t index = look_lut_index(pinned, s);
			REQUIRE(index >= 0);
			CHECK(index != pin_slot);
			CHECK(size_t(index) < kLookLutCacheCap);
			CHECK(pinned.luts.size() == kLookLutCacheCap);
		}
		CHECK(pinned.lut_keys[size_t(pin_slot)] == pin_key);
		CHECK(pinned.luts[size_t(pin_slot)] == pin_bytes);
		const uint64_t pin_builds = pinned.lut_builds;
		CHECK(look_lut_index(pinned, pinned_state) == pin_slot);
		CHECK(pinned.lut_builds == pin_builds);
		look_lut_pin(pinned, -1);
		for (int i = 0; i < int(kLookLutCacheCap); ++i) {
			look_lut_index(pinned, with_brightness(pinned.base, 6.0f + float(i) / 64.0f));
		}
		CHECK(pinned.luts.size() == kLookLutCacheCap);
		const uint64_t unpinned_builds = pinned.lut_builds;
		const int32_t rebuilt = look_lut_index(pinned, pinned_state);
		CHECK(pinned.lut_builds == unpinned_builds + 1);
		check_lut(pinned, pinned_state, rebuilt);

		LookEnvironment blend;
		blend.base = env.base;
		blend.base.brightness = { 1.0f, 0.85f, 0.8f };
		blend.base.saturation = { 0.85f, 0.85f, 0.85f };
		blend.grade_cubes = env.grade_cubes;
		blend.base.lut = look_lut_index(blend, blend.base);
		REQUIRE(blend.base.lut >= 0);
		LookEffectEnvironment fire;
		fire.name = "fx/visualenviroments/fire/ve_fire_screenintensity";
		fire.source = "fx/ambient/generic/firesmoke/fire/generic/fx_amb_generic_fire_l_01";
		fire.priority = kLogicEnvironmentKey;
		fire.state.correction = true;
		fire.state.brightness = { 1.0f, 0.521f, 0.311f };
		fire.state.contrast = { 1.5f, 1.5f, 1.5f };
		fire.state.saturation = { 1.25f, 1.25f, 1.25f };
		blend.effects = { fire };
		int32_t pinned_index = blend.base.lut;
		std::string pinned_key = blend.lut_keys[size_t(pinned_index)];
		std::vector<uint8_t> pinned_bytes = blend.luts[size_t(pinned_index)];
		size_t distinct = 0;
		std::string last_key;
		const int frames = 600;
		for (int k = 0; k <= frames; ++k) {
			const LookLogicWeight live[] = { { 0, float(k) / float(frames) } };
			look_lut_pin(blend, pinned_index);
			CHECK(blend.lut_keys[size_t(pinned_index)] == pinned_key);
			CHECK(blend.luts[size_t(pinned_index)] == pinned_bytes);
			const LookFrame f = look_frame(blend, { 0.0f, 0.0f, 0.0f }, {}, {}, live);
			REQUIRE(f.lut >= 0);
			REQUIRE(size_t(f.lut) < blend.luts.size());
			CHECK(blend.luts.size() <= kLookLutCacheCap);
			const LookEnvState st = look_state(blend, { 0.0f, 0.0f, 0.0f }, {}, {}, live);
			CHECK(st.lut == f.lut);
			check_lut(blend, st, f.lut);
			if (blend.lut_keys[size_t(f.lut)] != last_key) {
				last_key = blend.lut_keys[size_t(f.lut)];
				++distinct;
			}
			pinned_index = f.lut;
			pinned_key = blend.lut_keys[size_t(pinned_index)];
			pinned_bytes = blend.luts[size_t(pinned_index)];
		}
		CHECK(distinct > kLookLutCacheCap);
		CHECK(blend.lut_evictions > 0);
		CHECK(blend.luts.size() == kLookLutCacheCap);

		LookEnvironment cycle;
		cycle.base = blend.base;
		cycle.grade_cubes = blend.grade_cubes;
		cycle.effects = blend.effects;
		cycle.base.lut = look_lut_index(cycle, cycle.base);
		const LookLogicWeight cold[] = { { 0, 0.0f } };
		const LookLogicWeight warm[] = { { 0, 1.0f } };
		REQUIRE(look_frame(cycle, { 0, 0, 0 }, {}, {}, cold).lut >= 0);
		REQUIRE(look_frame(cycle, { 0, 0, 0 }, {}, {}, warm).lut >= 0);
		const size_t cycle_slots = cycle.luts.size();
		const uint64_t cycle_builds = cycle.lut_builds;
		const uint64_t cycle_evictions = cycle.lut_evictions;
		for (int k = 0; k < 200; ++k) {
			CHECK(look_frame(cycle, { 0, 0, 0 }, {}, {}, (k & 1) == 0 ? cold : warm).lut >= 0);
		}
		CHECK(cycle.luts.size() == cycle_slots);
		CHECK(cycle.lut_builds == cycle_builds);
		CHECK(cycle.lut_evictions == cycle_evictions);
		std::printf("render.look.unit LUT cache: 96 states -> %llu builds, %llu evictions; fire sweep %d frames -> %zu "
					"slots, %zu keys, %llu builds, %llu evictions\n",
				(unsigned long long)env.lut_builds, (unsigned long long)env.lut_evictions, frames, blend.luts.size(),
				distinct, (unsigned long long)blend.lut_builds, (unsigned long long)blend.lut_evictions);
	}

	// WHY: walking in and out of Metro's area VEs while a fire fades cycles more than 64 blended grading states
	// and the cache must stay bounded and keep each frame's pinned LUT valid.
	TEST_CASE("render.look.unit: alternating area VEs and fire weights keep the LUT cache bounded") {
		const size_t n = kGradeLutSide;
		std::vector<uint8_t> cube(n * n * n * 4);
		for (size_t b = 0; b < n; ++b) {
			for (size_t g = 0; g < n; ++g) {
				for (size_t r = 0; r < n; ++r) {
					const size_t at = ((b * n + g) * n + r) * 4;
					cube[at + 0] = uint8_t(std::lround((float(r) / float(n - 1)) * 255.0f));
					cube[at + 1] = uint8_t(std::lround((float(g) / float(n - 1)) * 255.0f));
					cube[at + 2] = uint8_t(std::lround((float(b) / float(n - 1)) * 255.0f));
					cube[at + 3] = 255;
				}
			}
		}
		const std::string cube_name = "levels/mp_subway/lighting/colorcube_cycle";
		LookEnvironment env;
		env.base.correction = true;
		env.base.grading_enable = true;
		env.base.grade_cube = cube_name;
		env.grade_cubes[cube_name] = cube;
		env.base.lut = look_lut_index(env, env.base);
		LookArea city;
		city.name = "levels/mp_subway/lighting/ve_mp_subway_city_01";
		city.volume.kind = level::AreaVolume::Kind::Box;
		city.volume.center = { 0.0f, 0.0f, 0.0f };
		city.volume.half = { 2.0f, 10.0f, 2.0f };
		city.fade = 1.0f;
		city.state.correction = true;
		city.state.brightness = { 1.1f, 1.05f, 0.95f };
		city.state.contrast = { 1.1f, 1.2f, 1.3f };
		city.state.saturation = { 0.9f, 1.0f, 1.1f };
		LookArea station = city;
		station.name = "levels/mp_subway/lighting/ve_mp_subway_subway_02";
		station.volume.center = { 20.0f, 0.0f, 0.0f };
		station.fade = 2.0f;
		station.state.brightness = { 0.9f, 0.95f, 1.05f };
		station.state.contrast = { 1.3f, 1.1f, 1.0f };
		station.state.saturation = { 1.1f, 0.9f, 1.0f };
		env.areas = { city, station };
		LookEffectEnvironment fire;
		fire.name = "fx/visualenviroments/fire/ve_fire_screenintensity";
		fire.source = "fx/ambient/generic/firesmoke/fire/generic/fx_amb_generic_fire_l_01";
		fire.priority = kLogicEnvironmentKey;
		fire.state.correction = true;
		fire.state.brightness = { 1.0f, 0.521f, 0.311f };
		fire.state.contrast = { 1.5f, 1.5f, 1.5f };
		fire.state.saturation = { 1.25f, 1.25f, 1.25f };
		env.effects = { fire };
		const int steps = 240;
		std::set<std::string> keys;
		int32_t pinned = env.base.lut;
		std::string pinned_key = env.lut_keys[size_t(pinned)];
		std::vector<uint8_t> pinned_bytes = env.luts[size_t(pinned)];
		for (int pass = 0; pass < 2; ++pass) {
			for (int step = 0; step <= steps; ++step) {
				const float t = float(step) / float(steps);
				const float x = pass == 0 ? -3.5f + 24.0f * t : 20.5f - 24.0f * t;
				const LookLogicWeight live[] = { { 0, t } };
				look_lut_pin(env, pinned);
				CHECK(env.lut_keys[size_t(pinned)] == pinned_key);
				CHECK(env.luts[size_t(pinned)] == pinned_bytes);
				const int32_t held = pinned;
				const std::string held_key = pinned_key;
				const std::vector<uint8_t> held_bytes = pinned_bytes;
				const LookFrame f = look_frame(env, { x, 0.0f, 0.0f }, {}, {}, live);
				REQUIRE(f.lut >= 0);
				REQUIRE(size_t(f.lut) < env.luts.size());
				CHECK(env.luts.size() <= kLookLutCacheCap);
				CHECK(env.lut_keys[size_t(held)] == held_key);
				CHECK(env.luts[size_t(held)] == held_bytes);
				keys.insert(env.lut_keys[size_t(f.lut)]);
				pinned = f.lut;
				pinned_key = env.lut_keys[size_t(pinned)];
				pinned_bytes = env.luts[size_t(pinned)];
			}
		}
		std::printf("render.look.unit alternating area VEs + fire: %zu distinct keys, %zu slots, %llu builds, %llu "
					"evictions\n",
				keys.size(), env.luts.size(), (unsigned long long)env.lut_builds,
				(unsigned long long)env.lut_evictions);
		CHECK(keys.size() > kLookLutCacheCap);
		CHECK(env.luts.size() == kLookLutCacheCap);
		CHECK(env.lut_evictions > 0);
	}

	// SOURCE: notes R18-VE-effectve R8 and its checker: up to 8 (w, texture) pairs in blend order, cleared by a
	// grading-enabled VE with no texture or w 1.0; cubes blend by weight round(w * 256), empty list is default.
	TEST_CASE("render.look.unit: grading-enabled VEs blend their cubes by quantised weight and clear on w 1 or no texture") {
		const size_t n = kGradeLutSide;
		const auto solid_cube = [&](int p_r, int p_g, int p_b) {
			std::vector<uint8_t> cube(n * n * n * 4);
			for (size_t i = 0; i < n * n * n; ++i) {
				cube[i * 4 + 0] = uint8_t(p_r);
				cube[i * 4 + 1] = uint8_t(p_g);
				cube[i * 4 + 2] = uint8_t(p_b);
				cube[i * 4 + 3] = 255;
			}
			return cube;
		};
		LookEnvironment env;
		env.base.correction = true;
		env.base.grading_enable = true;
		env.base.grade_cube = "levels/x/cube_base";
		env.base.grade_pairs = { LookGradePair{ 1.0f, "levels/x/cube_base" } };
		env.grade_cubes["levels/x/cube_base"] = solid_cube(10, 20, 30);
		env.grade_cubes["levels/x/cube_a"] = solid_cube(240, 30, 60);
		env.grade_cubes["levels/x/cube_b"] = solid_cube(20, 220, 100);
		env.base.lut = look_lut_index(env, env.base);
		REQUIRE(env.base.lut == 0);
		const size_t cell = ((size_t(10) * n + size_t(12)) * n + size_t(14)) * 4;
		const LookVec3 probe{ 14.5f / float(n), 12.5f / float(n), 10.5f / float(n) };
		const auto bytes_of = [&](int32_t p_lut) {
			std::array<int, 3> out{};
			for (size_t k = 0; k < 3; ++k) {
				out[k] = int(env.luts[size_t(p_lut)][cell + k]);
			}
			return out;
		};
		const auto close_bytes = [](const std::array<int, 3> &p_got, const LookVec3 &p_want) {
			for (size_t k = 0; k < 3; ++k) {
				CHECK(std::abs(p_got[k] - int(std::lround(std::clamp(p_want[k], 0.0f, 1.0f) * 255.0f))) <= 1);
			}
		};
		const LookVec3 cube_base{ 10.0f / 255.0f, 20.0f / 255.0f, 30.0f / 255.0f };
		const LookVec3 cube_a{ 240.0f / 255.0f, 30.0f / 255.0f, 60.0f / 255.0f };
		const LookVec3 cube_b{ 20.0f / 255.0f, 220.0f / 255.0f, 100.0f / 255.0f };
		close_bytes(bytes_of(env.base.lut), cube_base);
		LookEffectEnvironment a;
		a.name = "fx/visualenviroments/test/ve_a";
		a.source = "fx/a";
		a.priority = kLogicEnvironmentKey + 1;
		a.state.correction = true;
		a.state.grading_enable = true;
		a.state.grade_cube = "levels/x/cube_a";
		env.effects = { a };
		const LookLogicWeight wa[] = { { 0, 0.5f } };
		const LookEnvState state_a = look_state(env, { 0, 0, 0 }, {}, {}, wa);
		REQUIRE(state_a.grade_pairs.size() == 2);
		CHECK(state_a.grade_pairs[0].cube == "levels/x/cube_base");
		CHECK(state_a.grade_pairs[1].cube == "levels/x/cube_a");
		CHECK(near(state_a.grade_pairs[1].weight, 0.5f));
		const LookFrame frame_a = look_frame(env, { 0, 0, 0 }, {}, {}, wa);
		REQUIRE(frame_a.lut >= 0);
		REQUIRE(frame_a.lut != env.base.lut);
		close_bytes(bytes_of(frame_a.lut), look_grade_state(env, state_a, probe));
		const std::array<int, 3> base_bytes = bytes_of(env.base.lut);
		const std::array<int, 3> a_bytes = bytes_of(frame_a.lut);
		CHECK(a_bytes[0] > base_bytes[0]);
		CHECK(a_bytes[1] > base_bytes[1]);
		CHECK(a_bytes[0] < int(std::lround(cube_a[0] * 255.0f)));
		const LookLogicWeight wa_same[] = { { 0, 0.501f } };
		CHECK(look_frame(env, { 0, 0, 0 }, {}, {}, wa_same).lut == frame_a.lut);
		const LookLogicWeight wa_next[] = { { 0, 0.503f } };
		const LookFrame frame_next = look_frame(env, { 0, 0, 0 }, {}, {}, wa_next);
		CHECK(frame_next.lut != frame_a.lut);
		close_bytes(bytes_of(frame_next.lut), look_grade_state(env, look_state(env, { 0, 0, 0 }, {}, {}, wa_next), probe));
		LookEffectEnvironment b = a;
		b.name = "fx/visualenviroments/test/ve_b";
		b.source = "fx/b";
		b.priority = kLogicEnvironmentKey + 2;
		b.state.grade_cube = "levels/x/cube_b";
		env.effects = { a, b };
		const LookLogicWeight wab[] = { { 0, 0.5f }, { 1, 0.25f } };
		const LookEnvState state_ab = look_state(env, { 0, 0, 0 }, {}, {}, wab);
		REQUIRE(state_ab.grade_pairs.size() == 3);
		CHECK(state_ab.grade_pairs[0].cube == "levels/x/cube_base");
		CHECK(state_ab.grade_pairs[1].cube == "levels/x/cube_a");
		CHECK(state_ab.grade_pairs[2].cube == "levels/x/cube_b");
		CHECK(near(state_ab.grade_pairs[2].weight, 0.25f));
		const LookFrame frame_ab = look_frame(env, { 0, 0, 0 }, {}, {}, wab);
		REQUIRE(frame_ab.lut >= 0);
		close_bytes(bytes_of(frame_ab.lut), look_grade_state(env, state_ab, probe));
		for (size_t k = 0; k < 3; ++k) {
			const int lo_between = std::min({ base_bytes[k], int(std::lround(cube_a[k] * 255.0f)),
					int(std::lround(cube_b[k] * 255.0f)) });
			const int hi_between = std::max({ base_bytes[k], int(std::lround(cube_a[k] * 255.0f)),
					int(std::lround(cube_b[k] * 255.0f)) });
			CHECK(bytes_of(frame_ab.lut)[k] >= lo_between - 1);
			CHECK(bytes_of(frame_ab.lut)[k] <= hi_between + 1);
		}
		const LookLogicWeight wfull[] = { { 0, 0.5f }, { 1, 1.0f } };
		const LookEnvState state_full = look_state(env, { 0, 0, 0 }, {}, {}, wfull);
		REQUIRE(state_full.grade_pairs.size() == 1);
		CHECK(state_full.grade_pairs[0].cube == "levels/x/cube_b");
		CHECK(state_full.grade_pairs[0].weight == 1.0f);
		const LookFrame frame_full = look_frame(env, { 0, 0, 0 }, {}, {}, wfull);
		REQUIRE(frame_full.lut >= 0);
		close_bytes(bytes_of(frame_full.lut), cube_b);
		env.effects[1].state.grade_cube.clear();
		const LookEnvState state_clear = look_state(env, { 0, 0, 0 }, {}, {}, wab);
		CHECK(state_clear.grade_pairs.empty());
		const LookFrame frame_clear = look_frame(env, { 0, 0, 0 }, {}, {}, wab);
		REQUIRE(frame_clear.lut >= 0);
		close_bytes(bytes_of(frame_clear.lut), probe);
	}

	TEST_CASE("render.look.unit: bloom runs on BloomScale alone, per channel, over six levels") {
		// SOURCE: notes R17-VE-bloom-ao TV3: BloomScale (0, 0, 0) runs no bloom pass, (0, 0, 0.001) runs bloom.
		LookFrame f;
		f.bloom = { 0.0f, 0.0f, 0.0f };
		CHECK(!look_glow(f).on);
		f.bloom = { 0.0f, 0.0f, 0.001f };
		const LookGlow blue = look_glow(f);
		CHECK(blue.on);
		CHECK(near(blue.intensity, 0.001f));
		CHECK(near(blue.tint[0], 0.0f));
		CHECK(near(blue.tint[2], 1.0f));
		f.bloom = { 0.032f, 0.029f, 0.025f };
		const LookGlow caspian = look_glow(f);
		CHECK(near(caspian.intensity, 0.032f));
		CHECK(near(caspian.tint[1] * caspian.intensity, 0.029f));
		CHECK(near(caspian.tint[2] * caspian.intensity, 0.025f));
		float sum = 0.0f;
		for (size_t level = 0; level < 6; ++level) {
			CHECK(near(caspian.levels[level], 1.0f / 6.0f));
			sum += caspian.levels[level];
		}
		CHECK(caspian.levels[6] == 0.0f);
		CHECK(near(sum, 1.0f));
		f.bloom = { std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f };
		CHECK(!look_glow(f).on);
	}

	TEST_CASE("render.look.unit: dynamic AO is on by default and takes the blended DynamicAO block") {
		// SOURCE: notes R17-VE-blend R6 and TV5: with no DynamicAO component the default block is on, HBAO radius 1,
		// attenuation 0.7, contrast 1.4; notes R17-VE-bloom-ao A2: footprint min(0.1, 0.05).
		const LookAo none = look_ao(look_frame_of(LookEnvState{}));
		CHECK(none.on);
		CHECK(near(none.radius, 1.0f));
		CHECK(near(none.attenuation, 0.7f));
		CHECK(near(none.contrast, 1.4f));
		CHECK(near(none.power, 1.0f));
		CHECK(near(none.footprint, 0.05f));
		CHECK(none.directions == 6);
		CHECK(none.steps == 3);
		LookEnvironment env;
		LookArea off;
		off.volume.kind = level::AreaVolume::Kind::Box;
		off.volume.half = { 1.0f, 1.0f, 1.0f };
		off.fade = 2.0f;
		off.state.ao = true;
		off.state.dynamic_ao.enable = false;
		off.state.dynamic_ao.hbao_radius = 3.0f;
		env.areas.push_back(off);
		const LookFrame band = look_frame(env, { 2.0f, 0, 0 });
		CHECK(!look_ao(band).on);
		CHECK(near(band.dynamic_ao.hbao_radius, 2.0f));
		CHECK(look_ao(look_frame(env, { 10.0f, 0, 0 })).on);
	}

	TEST_CASE("render.look.unit: AO gate, method selector and frame pass order follow notes R18-VE-ao A1/A3") {
		// SOURCE: notes R18-VE-ao TV1-TV4 and its checker: gate is manager, DynamicAOEnable, view flag,
		// OverrideDynamicAO; method 1 HBAO default, 0 SSAO; mode 18 forces AO from DynamicAOEnable alone.
		const LookGlobalPostProcessSettings post{};
		const LookWorldRenderSettings world{};
		CHECK(post.dynamic_ao_enable);
		CHECK(post.dynamic_ao_method == kDynamicAOMethodHbao);
		CHECK(post.hbao_half_res_enable);
		CHECK(post.hbao_half_res_depth_enable);
		CHECK(world.view_mode == 0);
		CHECK(world.override_dynamic_ao);
		CHECK(world.bilateral_half_res_composite_enable);
		const LookViewFeatures base = look_view_features(post, world, true, true);
		CHECK(base.ao);
		CHECK(base.method == kDynamicAOMethodHbao);
		CHECK(base.ao_multiply_scene);
		CHECK(!look_view_features(post, world, true, false).ao);
		CHECK(!look_view_features(post, world, false, true).ao);
		LookGlobalPostProcessSettings no_enable = post;
		no_enable.dynamic_ao_enable = false;
		CHECK(!look_view_features(no_enable, world, true, true).ao);
		LookWorldRenderSettings no_override = world;
		no_override.override_dynamic_ao = false;
		CHECK(!look_view_features(post, no_override, true, true).ao);

		const LookFrame frame = look_frame_of(LookEnvState{});
		const LookAo hbao = look_ao(frame);
		CHECK(hbao.on);
		CHECK(hbao.hbao);
		CHECK(!hbao.ssao_compute);
		CHECK(!hbao.ssao_apply);
		CHECK(hbao.method == kDynamicAOMethodHbao);
		CHECK(hbao.multiply_scene);
		const std::vector<LookAoFramePass> hbao_passes = look_ao_frame_passes(hbao, false);
		CHECK(hbao_passes == std::vector<LookAoFramePass>{ LookAoFramePass::LightPass, LookAoFramePass::HbaoApply });
		const std::vector<LookAoFramePass> shared_passes = look_ao_frame_passes(hbao, true);
		CHECK(shared_passes == std::vector<LookAoFramePass>{ LookAoFramePass::SharedDepthPrepass,
			LookAoFramePass::LightPass, LookAoFramePass::HbaoApply });

		LookGlobalPostProcessSettings ssao_post = post;
		ssao_post.dynamic_ao_method = kDynamicAOMethodSsao;
		const LookAo ssao = look_ao(frame, ssao_post, world);
		CHECK(ssao.on);
		CHECK(!ssao.hbao);
		CHECK(ssao.ssao_compute);
		CHECK(ssao.ssao_apply);
		CHECK(ssao.method == kDynamicAOMethodSsao);
		CHECK(look_ao_frame_passes(ssao, false) ==
				std::vector<LookAoFramePass>{ LookAoFramePass::SharedDepthPrepass, LookAoFramePass::SsaoCompute,
					LookAoFramePass::LightPass, LookAoFramePass::SsaoApply });
		LookFrame ssao_off = frame;
		ssao_off.dynamic_ao.ssao_fade = 0.0f;
		const LookAo faded = look_ao(ssao_off, ssao_post, world);
		CHECK(faded.on);
		CHECK(!faded.hbao);
		CHECK(!faded.ssao_compute);
		CHECK(!faded.ssao_apply);
		CHECK(look_ao_frame_passes(faded, false) ==
				std::vector<LookAoFramePass>{ LookAoFramePass::SharedDepthPrepass, LookAoFramePass::LightPass });
		ssao_post.dynamic_ao_method = kDynamicAOMethodHbao;
		CHECK(look_ao(ssao_off, ssao_post, world).hbao);

		LookWorldRenderSettings mode = world;
		mode.view_mode = 18;
		mode.override_dynamic_ao = false;
		const auto eleven_cleared = [](const LookViewFeatures &f) {
			return !f.draw_transparent && !f.draw_transparent_decal && !f.half_res_enable && !f.light_pass &&
					!f.shadowmaps_enable && !f.dynamic_envmap && !f.planar_reflection && !f.z_pass_enable &&
					!f.foreground_transparent && !f.emissive_enable && !f.sky_enable;
		};
		const auto keeps_fxaa_blur_unlit = [](const LookViewFeatures &f) {
			return f.motion_blur_enable && f.unlit_enable && f.fxaa_enable;
		};
		const LookViewFeatures debug_ao = look_view_features(post, mode, true, false);
		CHECK(debug_ao.ao);
		CHECK(debug_ao.method == kDynamicAOMethodHbao);
		CHECK(debug_ao.render_scene);
		CHECK(!debug_ao.ao_multiply_scene);
		CHECK(eleven_cleared(debug_ao));
		CHECK(keeps_fxaa_blur_unlit(debug_ao));
		const LookViewFeatures debug_off_ao = look_view_features(no_enable, mode, true, false);
		CHECK(!debug_off_ao.ao);
		CHECK(!debug_off_ao.render_scene);
		CHECK(keeps_fxaa_blur_unlit(debug_off_ao));
		CHECK(eleven_cleared(debug_off_ao));
		CHECK(!look_ao(frame, post, mode).multiply_scene);
		CHECK(look_ao(frame, post, mode).on);
		for (int32_t radiosity = 20; radiosity <= 22; ++radiosity) {
			mode.view_mode = radiosity;
			const LookViewFeatures off = look_view_features(post, mode, true, false);
			CHECK(!off.ao);
			CHECK(!off.render_scene);
			CHECK(eleven_cleared(off));
			CHECK(keeps_fxaa_blur_unlit(off));
		}
		for (const int32_t off_mode : { 17, 5, 3, 4, 6, 7 }) {
			mode.view_mode = off_mode;
			CHECK(!look_view_features(post, mode, true, true).ao);
		}
		mode.override_dynamic_ao = true;
		mode.view_mode = 5;
		const LookViewFeatures emissive = look_view_features(post, mode, true, true);
		CHECK(!emissive.draw_transparent);
		CHECK(!emissive.draw_transparent_decal);
		CHECK(!emissive.half_res_enable);
		CHECK(!emissive.light_pass);
		CHECK(!emissive.shadowmaps_enable);
		CHECK(!emissive.dynamic_envmap);
		CHECK(!emissive.planar_reflection);
		mode.view_mode = 12;
		const LookViewFeatures light_indirect = look_view_features(post, mode, true, true);
		CHECK(light_indirect.ao);
		CHECK(!light_indirect.draw_transparent);
		CHECK(!light_indirect.emissive_enable);
		CHECK(!light_indirect.foreground_transparent);
		CHECK(!light_indirect.sky_enable);
		CHECK(!light_indirect.shadowmaps_enable);
		for (const int32_t keep_mode : { 9, 10, 11, 13 }) {
			mode.view_mode = keep_mode;
			const LookViewFeatures keep = look_view_features(post, mode, true, true);
			CHECK(keep.ao);
			CHECK(!keep.draw_transparent);
			CHECK(!keep.emissive_enable);
			CHECK(!keep.foreground_transparent);
			CHECK(!keep.sky_enable);
			CHECK(keep.shadowmaps_enable);
			CHECK(!look_view_features(post, mode, true, false).ao);
		}
		mode = world;
		mode.gbuffer_layout = 1;
		CHECK(!look_view_features(post, mode, true, true).emissive_enable);
		mode.gbuffer_layout = 0;
		CHECK(look_view_features(post, mode, true, true).emissive_enable);
		CHECK(look_world_view_mode_name(18) == "DynamicAO");
		CHECK(look_world_view_mode_name(12) == "LightIndirect");
		CHECK(look_world_view_mode_name(0) == "Default");
	}

	TEST_CASE("render.look.unit: HBAO step plan, basis, quality 1 and 2 horizon accumulation match R18-VE-ao TVs") {
		// SOURCE: notes R18-VE-ao A2.4, TV5-TV9 and its checker: pixel-rounded steps, true elevations, tangent
		// pre-loop for quality 1, telescoping diff for quality 2, contrast C / (1 - sin(bias)).
		const float focal_y = 1.0f / std::tan(30.0f * kDegToRadF);
		const float focal_x = focal_y * 720.0f / 1280.0f;
		CHECK(near(focal_y, 1.73205f, 1e-4f));
		CHECK(near(focal_x, 0.97428f, 1e-4f));
		const float s100 = hbao_screen_radius(focal_x, 1.0f, 1280, 100.0f);
		CHECK(near(s100, 6.235f, 2e-3f));
		const float s700 = hbao_screen_radius(focal_x, 1.0f, 1280, 700.0f);
		CHECK(near(s700, 0.891f, 2e-3f));
		CHECK(hbao_step_plan(s700, 3.0f, 0.05f, 1280, 0.5f).early_out);
		const HbaoStepPlan far_plan = hbao_step_plan(s100, 3.0f, 0.05f, 1280, 0.5f);
		CHECK(!far_plan.early_out);
		CHECK(near(far_plan.n, 3.0f));
		CHECK(near(far_plan.step_px, s100 / 4.0f, 1e-4f));
		const float s5 = hbao_screen_radius(focal_x, 1.0f, 1280, 5.0f);
		CHECK(near(s5, 124.707f, 1e-2f));
		const HbaoStepPlan near_a = hbao_step_plan(s5, 3.0f, 0.05f, 1280, 0.2f);
		const HbaoStepPlan near_b = hbao_step_plan(s5, 3.0f, 0.05f, 1280, 0.8f);
		CHECK(near(near_a.n, 2.0f));
		CHECK(near(near_a.step_px, 32.0f, 1e-3f));
		CHECK(near(near_b.n, 3.0f));
		CHECK(near(near_b.step_px, 64.0f / 3.0f, 1e-3f));

		const HbaoBasis flat = hbao_basis({ 0, 0, 2 }, { -0.1f, 0, 2 }, { 0.1f, 0, 2 }, { 0, 0.1f, 2 }, { 0, -0.1f, 2 }, 1.0f);
		CHECK(near(hbao_basis_length(flat), 0.1f, 1e-5f));
		CHECK(near(hbao_tangent_tan(flat, 1.0f, 0.0f), 0.0f, 1e-6f));
		CHECK(near(hbao_tan_bias(0.0f), 1e-5f, 1e-7f));
		CHECK(near(hbao_contrast_factor(1.4f, 0.0f), 1.4f, 1e-6f));
		CHECK(near(hbao_contrast_factor(1.4f, 30.0f), 1.4f / (1.0f - 0.5f), 1e-4f));
		CHECK(near(hbao_sin_from_tan(1.0f), 0.70710678f, 1e-5f));
		CHECK(near(hbao_tan_elevation(2.0f, 1.5f, 0.5f), 1.0f, 1e-6f));

		const HbaoSample flat_samples[2] = { HbaoSample{ true, 0.0f, 0.65f, 1, 0 },
			HbaoSample{ true, 0.0f, 0.65f, 2, 0 } };
		CHECK(near(hbao_direction_quality1(flat, 1, 0, std::span<const HbaoSample>(flat_samples), 0.0f), 0.0f, 1e-6f));
		CHECK(near(hbao_direction_quality1(flat, 1, 0, std::span<const HbaoSample>(flat_samples), hbao_tan_bias(20.0f)),
				0.0f, 1e-6f));
		const HbaoSample occluder = HbaoSample{ true, 1.0f, 0.65f, 1, 0 };
		const float acc_dir = hbao_direction_quality1(flat, 1, 0, std::span<const HbaoSample>(&occluder, 1), 0.0f);
		CHECK(near(acc_dir, 0.4596194f, 1e-4f));
		CHECK(near(hbao_ao_quality12(6.0f * acc_dir, 1.4f, 0.0f), 0.35653f, 1e-4f));

		const auto q2_tan = [](float p_sin) { return p_sin / std::sqrt(1.0f - p_sin * p_sin); };
		const HbaoQuality2Sample q2_samples[2] = { HbaoQuality2Sample{ true, q2_tan(0.5f), 0.0f, 0.8f },
			HbaoQuality2Sample{ true, q2_tan(0.7f), 0.0f, 0.5f } };
		CHECK(near(hbao_direction_quality2(flat, 1, 0, std::span<const HbaoQuality2Sample>(q2_samples), 0.0f),
				0.5f, 1e-5f));

		CHECK(near(hbao_pack_depth(1.5f, 8.0f), 48.0f, 1e-4f));
		CHECK(near(hbao_pack_depth(2.5f, 8.0f), 50.0f, 1e-4f));
		CHECK(near(hbao_pack_depth(10.0f, 8.0f), 80.0f, 1e-4f));

		const std::vector<HbaoBlurTap> taps = hbao_blur_taps(4);
		REQUIRE(taps.size() == 6);
		const float expected_offsets[6] = { 1.0f, 2.0f, 3.0f, 4.0f, 5.5f, 7.5f };
		const int expected_m[6] = { 1, 2, 3, 4, 5, 7 };
		for (size_t i = 0; i < taps.size(); ++i) {
			CHECK(near(taps[i].offset, expected_offsets[i], 1e-5f));
			CHECK(taps[i].m == expected_m[i]);
		}
		CHECK(hbao_blur_taps(3).size() == 5);
		CHECK(near(hbao_blur_taps(3)[4].offset, 6.5f, 1e-5f));
		CHECK(near(hbao_blur_taps(7).back().offset, 14.5f, 1e-5f));

		CHECK(near(hbao_blur_k(1, 4), 0.024691f, 1e-6f));
		CHECK(near(hbao_blur_k(2, 4), 0.098765f, 1e-6f));
		CHECK(near(hbao_blur_k(3, 4), 0.222222f, 1e-6f));
		CHECK(near(hbao_blur_k(4, 4), 0.395062f, 1e-6f));
		CHECK(near(hbao_blur_k(5, 4), 0.617284f, 1e-6f));
		CHECK(near(hbao_blur_k(7, 4), 1.209877f, 1e-6f));
		const float expected_w[6] = { 0.975610f, 0.905988f, 0.800737f, 0.673600f, 0.539271f, 0.298194f };
		float sum_w = 1.0f;
		for (int i = 0; i < 6; ++i) {
			CHECK(near(hbao_blur_weight(0.0f, expected_m[i], 4), expected_w[i], 2e-4f));
			sum_w += 2.0f * hbao_blur_weight(0.0f, expected_m[i], 4);
		}
		CHECK(near(sum_w, 9.38680f, 1e-3f));
		CHECK(near(1.0f / sum_w, 0.106533f, 1e-4f));
		CHECK(near(hbao_blur_weight(0.5f, 1, 4), std::exp(-0.25f - hbao_blur_k(1, 4)), 1e-6f));
		CHECK(near(hbao_vertical_power(0.106533f, 1.0f), 0.106533f, 1e-5f));
		CHECK(near(hbao_vertical_power(0.25f, 2.0f), 0.0625f, 1e-6f));

		const float low_ao[9] = { 0.04f, 0.04f, 0.04f, 0.04f, 0.04f, 0.04f, 0.04f, 0.04f, 0.04f };
		CHECK(hbao_noise_mask(low_ao, 0.05f));
		const float high_ao[9] = { 0.04f, 0.04f, 0.04f, 0.04f, 0.05f, 0.04f, 0.04f, 0.04f, 0.04f };
		CHECK(!hbao_noise_mask(high_ao, 0.05f));

		const HbaoTemporalBlend blend =
				hbao_temporal_blend(0.8f, 3.0f / 255.0f, 0.6f, true, 8);
		CHECK(near(blend.ao, 0.75f, 1e-6f));
		CHECK(near(blend.count, 4.0f, 1e-5f));
		CHECK(near(blend.count / 255.0f, 0.015686f, 1e-5f));
		const HbaoTemporalBlend capped = hbao_temporal_blend(0.8f, 8.0f / 255.0f, 0.6f, true, 8);
		CHECK(near(capped.ao, (8.0f * 0.8f + 0.6f) / 9.0f, 1e-6f));
		CHECK(near(capped.count, 8.0f, 1e-5f));
		const HbaoTemporalBlend rejected = hbao_temporal_blend(0.8f, 5.0f / 255.0f, 0.6f, false, 8);
		CHECK(near(rejected.ao, 0.6f, 1e-6f));
		CHECK(rejected.count == 0.0f);
		CHECK(near(hbao_temporal_depth_error(10.5f, 10.0f), -0.05f, 1e-5f));
		CHECK(near(hbao_temporal_depth_error(8.5f, 10.0f), 0.15f, 1e-5f));
		CHECK(hbao_temporal_accept(0.0f, 10.5f, 10.0f, 0.1f));
		CHECK(!hbao_temporal_accept(0.0f, 8.5f, 10.0f, 0.1f));
		CHECK(!hbao_temporal_accept(1.0f, 10.5f, 10.0f, 0.1f));
		CHECK(!hbao_temporal_accept(0.0f, 10.5f, 0.0f, 0.1f));
		CHECK(near(hbao_reprojected_uv_x(0.5f, 1.0f), 0.75f, 1e-6f));
		CHECK(near(hbao_reprojected_uv_y(0.5f, 1.0f), 0.25f, 1e-6f));
		CHECK(near(hbao_reprojected_transform_depth(10.0f, 2.0f), 5.0f, 1e-6f));

		const std::vector<HbaoRandomTexel> random = hbao_random_texture(6.0f);
		REQUIRE(random.size() == 4096);
		for (const HbaoRandomTexel &texel : random) {
			const float x = hbao_texel_to_unit(texel.x);
			const float y = hbao_texel_to_unit(texel.y);
			const float z = hbao_texel_to_unit(texel.z);
			CHECK(texel.w == 0);
			CHECK(z >= 0.0f);
			CHECK(z <= 1.0f);
			CHECK(near(x * x + y * y, 1.0f, 2e-3f));
			const float angle = std::atan2(y, x);
			CHECK(angle >= -1e-3f);
			CHECK(angle <= 1.04719755f + 1e-3f);
			CHECK(std::fabs(x - std::cos(angle)) < 2e-3f);
			CHECK(std::fabs(y - std::sin(angle)) < 2e-3f);
		}
		CHECK(near(hbao_random_angle(1.0f, 6.0f), 1.04719755f, 1e-6f));
	}

	TEST_CASE("render.look.unit: SSAO fixed random table, crossed pair, offsets, AO and apply match R18-VE-ao TVs") {
		// SOURCE: notes R18-VE-ao A3 and its checker: angle multiplier 3.14/16, perm table, offsets as screen-height
		// fractions, crossed nested-lerp pair (TV15 pair sum 0.755), AO = sat(0.5 + min(acc0, acc1) / 6), apply m^3.
		const std::array<std::array<uint8_t, 4>, 16> table = ssao_random_texture();
		CHECK(table[0] == std::array<uint8_t, 4>{ 218, 218, 0, 0 });
		CHECK(table[5] == std::array<uint8_t, 4>{ 234, 58, 0, 0 });
		CHECK(table[8] == std::array<uint8_t, 4>{ 245, 80, 0, 0 });
		CHECK(table[9] == std::array<uint8_t, 4>{ 177, 245, 0, 0 });
		CHECK(near(kSsaoAngleStep, 3.14f / 16.0f, 1e-7f));
		CHECK(ssao_random_texel(11) == std::array<uint8_t, 4>{ 234, 58, 0, 0 });
		CHECK(ssao_random_texel(4) == std::array<uint8_t, 4>{ 218, 218, 0, 0 });
		const std::array<float, 2> v0 = ssao_random_vector(table[0]);
		CHECK(near(v0[0], 0.7098f, 1e-4f));
		CHECK(near(v0[1], 0.7098f, 1e-4f));
		const std::array<float, 2> zero_texel = ssao_random_vector({ 128, 128, 0, 0 });
		CHECK(near(zero_texel[0], 0.00392f, 1e-5f));

		const std::array<SsaoKernelOffset, 3> offsets = ssao_kernel_offsets();
		CHECK(offsets[0].x == 0.0f);
		CHECK(offsets[0].y == 0.0390625f);
		CHECK(offsets[1].x == 0.05f);
		CHECK(offsets[1].y == 0.0296875f);
		CHECK(offsets[2].x == 0.015625f);
		CHECK(offsets[2].y == -0.0078125f);
		const std::array<float, 2> slots = ssao_radius_slots(1.0f);
		CHECK(near(slots[0], 5.0f));
		CHECK(near(slots[1], kSsaoSecondRadiusScale));
		CHECK(near(kSsaoPaddingRadiusScale, 2.0f));
		CHECK(near(ssao_radius_scale(0.5f, 0.5f, slots[0]), 1.5f));
		CHECK(near(ssao_radius_scale(0.5f, 0.5f, slots[1]), 0.0f));
		CHECK(near(ssao_max_distance(0.5f, 1.0f), 0.5f));
		const std::array<float, 2> v_tv16{ 0.00392157f, 1.0f };
		const std::array<float, 2> off0 = ssao_pixel_offset(v_tv16, offsets[0], 1.5f, 720.0f);
		const std::array<float, 2> off1 = ssao_pixel_offset(v_tv16, offsets[1], 1.5f, 720.0f);
		const std::array<float, 2> off2 = ssao_pixel_offset(v_tv16, offsets[2], 1.5f, 720.0f);
		CHECK(near(off0[0], 0.17f, 0.05f));
		CHECK(near(off0[1], 42.19f, 0.05f));
		CHECK(near(off1[0], 54.13f, 0.05f));
		CHECK(near(off1[1], 31.85f, 0.05f));
		CHECK(near(off2[0], 16.84f, 0.05f));
		CHECK(near(off2[1], -8.50f, 0.05f));

		const std::array<float, 2> st = ssao_st_from_d(-0.01f, 0.5f);
		CHECK(near(st[0], 0.25f, 1e-6f));
		CHECK(near(st[1], 0.98f, 1e-5f));
		CHECK(near(ssao_pair_from_st(0.25f, 0.98f, 0.5f, 1.0f), 0.755f, 1e-5f));
		CHECK(near(ssao_sample_pair(-0.01f, 0.0f, 0.5f), 0.755f, 1e-5f));
		CHECK(near(ssao_sample_pair(0.0f, 0.0f, 0.5f), 1.0f, 1e-6f));
		float acc0 = 0.0f;
		for (int i = 0; i < 3; ++i) {
			acc0 += ssao_sample_pair(0.0f, 0.0f, 0.5f);
		}
		CHECK(near(acc0, 3.0f, 1e-5f));
		CHECK(near(ssao_ao(acc0, 3.0f), 1.0f, 1e-6f));
		CHECK(near(ssao_ao(0.0f, 3.0f), 0.5f, 1e-6f));
		CHECK(near(ssao_ao(2.4f, 3.0f), 0.9f, 1e-5f));
		CHECK(near(ssao_ao(6.0f, 6.0f), 1.0f, 1e-6f));

		CHECK(near(ssao_apply_from_min(0.5f, 1.0f), 0.125f, 1e-6f));
		CHECK(near(ssao_apply_from_min(0.5f, 0.5f), 0.5625f, 1e-6f));
		CHECK(near(ssao_apply_from_min(1.0f, 1.0f), 1.0f, 1e-6f));
		CHECK(near(ssao_apply_from_values(0.5f, 0.6f, 0.8f, 0.9f, 1.0f), 0.125f, 1e-6f));
		const std::array<int, 2> taps4 = ssao_apply_half_taps(4);
		const std::array<int, 2> taps0 = ssao_apply_half_taps(0);
		const std::array<int, 2> taps2 = ssao_apply_half_taps(2);
		CHECK(taps4 == std::array<int, 2>{ 2, 1 });
		CHECK(taps0 == std::array<int, 2>{ 0, -1 });
		CHECK(taps2 == std::array<int, 2>{ 1, 0 });
	}

	TEST_CASE("render.look.unit: bloom pyramid plan, downsample, combine, blur and composite match R18 TVs") {
		// SOURCE: notes R18-VE-bloom-pyramid P1-P8, TV1-TV6 and its checker: first weight 1/(N-s), single bilinear
		// Tex2d downsample, quarter exact 4x4 box, additive combine, Gaussian 15 sigma 3 zero-border blur, final level.
		LookFrame frame;
		frame.bloom = { 0.032f, 0.029f, 0.025f };
		const LookGlobalPostProcessSettings post{};
		const LookBloomPlan plan = look_bloom_plan(frame, post);
		CHECK(plan.on);
		CHECK(plan.pyramid);
		CHECK(!plan.quarter_res);
		CHECK(plan.level_count == 6);
		CHECK(plan.first_level == 0);
		CHECK(plan.final_level == 0);
		CHECK(plan.blur_on);
		CHECK(plan.blur_iterations == 1);
		CHECK(near(plan.frame_factor, 1.0f));
		CHECK(near(plan.first_weight, 1.0f / 6.0f, 1e-6f));
		for (size_t c = 0; c < 3; ++c) {
			CHECK(near(plan.composite_scale[c], frame.bloom[c], 1e-6f));
		}
		LookFrame zero_bloom = frame;
		zero_bloom.bloom = { 0.0f, 0.0f, 0.0f };
		CHECK(!look_bloom_plan(zero_bloom, post).on);
		LookGlobalPostProcessSettings post_force = post;
		post_force.force_bloom_scale = { 0.1f, 0.2f, 0.3f, 0.0f };
		const LookBloomPlan forced = look_bloom_plan(frame, post_force);
		CHECK(forced.on);
		CHECK(near(forced.bloom_scale[0], 0.1f));
		CHECK(near(forced.composite_scale[2], 0.3f, 1e-6f));
		LookGlobalPostProcessSettings post_off = post;
		post_off.bloom_enable = false;
		CHECK(!look_bloom_plan(frame, post_off).on);
		const LookBloomPlan factor_two = look_bloom_plan(frame, post, 2.0f);
		CHECK(near(factor_two.first_weight, 2.0f / 6.0f, 1e-6f));
		for (size_t c = 0; c < 3; ++c) {
			CHECK(near(factor_two.first_weight * factor_two.composite_scale[c],
					plan.first_weight * plan.composite_scale[c], 1e-6f));
		}
		LookGlobalPostProcessSettings post_quarter = post;
		post_quarter.bloom_quarter_res_enable = true;
		const LookBloomPlan quarter = look_bloom_plan(frame, post_quarter);
		CHECK(quarter.first_level == 1);
		CHECK(quarter.final_level == 1);
		CHECK(near(quarter.first_weight, 1.0f / 5.0f, 1e-6f));
		post_quarter.bloom_pyramid_final_level = 2;
		CHECK(look_bloom_plan(frame, post_quarter).final_level == 2);
		LookGlobalPostProcessSettings post_hdr_off = post;
		post_hdr_off.hdr_bloom_enable = false;
		const LookBloomPlan hdr_off = look_bloom_plan(frame, post_hdr_off);
		CHECK(near(hdr_off.first_weight, 1.0f / (6.0f * post.ldr_bloom_range), 1e-4f));
		CHECK(near(hdr_off.composite_scale[0], frame.bloom[0] * post.ldr_bloom_range, 1e-6f));

		BloomImage two = bloom_image(2, 2, 0.0f);
		two.at(0, 0) = 1.0f;
		two.at(1, 0) = 2.0f;
		two.at(0, 1) = 3.0f;
		two.at(1, 1) = 4.0f;
		const BloomImage two_mean = bloom_downsample_tex2d(two, 1, 1, 1.0f);
		CHECK(near(two_mean.at(0, 0), 2.5f, 1e-6f));
		BloomImage bright = bloom_image(4, 4, 0.0f);
		bright.at(0, 0) = 4.0f;
		const BloomImage level0 = bloom_downsample_tex2d(bright, 2, 2, 1.0f / 6.0f);
		CHECK(near(level0.at(0, 0), 1.0f / 6.0f, 1e-6f));
		CHECK(level0.at(1, 0) == 0.0f);
		CHECK(level0.at(0, 1) == 0.0f);
		CHECK(level0.at(1, 1) == 0.0f);
		const BloomImage quarter_cell = bloom_downsample_quarter(bright, 1, 1, 1.0f / 5.0f);
		CHECK(near(quarter_cell.at(0, 0), 4.0f / 16.0f / 5.0f, 1e-6f));

		BloomImage combine_dst = bloom_image(2, 2, 0.10f);
		const BloomImage combine_src = bloom_image(1, 2, 0.05f);
		bloom_upsample_add(combine_dst, combine_src);
		CHECK(near(combine_dst.at(0, 0), 0.15f, 1e-6f));
		CHECK(near(combine_dst.at(1, 1), 0.15f, 1e-6f));
		BloomImage nonuniform = bloom_image(2, 2, 0.0f);
		nonuniform.at(0, 0) = 1.0f;
		nonuniform.at(1, 0) = 2.0f;
		nonuniform.at(0, 1) = 3.0f;
		nonuniform.at(1, 1) = 4.0f;
		bloom_upsample_add(nonuniform, bloom_image(1, 1, 10.0f));
		CHECK(nonuniform.at(0, 0) == 11.0f);
		CHECK(nonuniform.at(1, 0) == 12.0f);
		CHECK(nonuniform.at(0, 1) == 13.0f);
		CHECK(nonuniform.at(1, 1) == 14.0f);
		BloomImage mismatch = bloom_image(4, 1, 0.0f);
		BloomImage pair_src = bloom_image(2, 1, 0.0f);
		pair_src.at(0, 0) = 3.0f;
		pair_src.at(1, 0) = 5.0f;
		bloom_upsample_add(mismatch, pair_src);
		CHECK(near(mismatch.at(0, 0), 3.0f, 1e-5f));
		CHECK(near(mismatch.at(1, 0), 3.5f, 1e-5f));
		CHECK(near(mismatch.at(2, 0), 4.5f, 1e-5f));
		CHECK(near(mismatch.at(3, 0), 5.0f, 1e-5f));

		const std::array<float, kBloomBlurTaps> gw = bloom_gaussian_weights();
		const float expected_g[15] = { 0.008847f, 0.018216f, 0.033562f, 0.055335f, 0.081638f, 0.107778f,
			0.127325f, 0.134598f, 0.127325f, 0.107778f, 0.081638f, 0.055335f, 0.033562f, 0.018216f, 0.008847f };
		for (size_t i = 0; i < 15; ++i) {
			CHECK(near(gw[i], expected_g[i], 2e-6f));
		}
		const std::array<BloomFoldedTap, 8> folded = bloom_folded_taps();
		const float expected_fold_off[8] = { -6.32690f, -4.37754f, -2.43100f, -0.48611f, 1.45843f, 3.40398f,
			5.35181f, 7.0f };
		const float expected_fold_w[8] = { 0.027063f, 0.088897f, 0.189416f, 0.261923f, 0.235103f, 0.136973f,
			0.051778f, 0.008847f };
		float fold_sum = 0.0f;
		float fold_moment = 0.0f;
		float fold_var = 0.0f;
		for (size_t i = 0; i < 8; ++i) {
			CHECK(near(folded[i].offset, expected_fold_off[i], 5e-4f));
			CHECK(near(folded[i].weight, expected_fold_w[i], 5e-6f));
			fold_sum += folded[i].weight;
			fold_moment += folded[i].offset * folded[i].weight;
			fold_var += folded[i].offset * folded[i].offset * folded[i].weight;
		}
		CHECK(near(fold_sum, 1.0f, 1e-5f));
		CHECK(near(fold_moment, 0.0f, 1e-4f));
		CHECK(near(fold_var, 7.97186f, 2e-3f));
		BloomImage fold_src = bloom_image(2, 2, 0.0f);
		fold_src.at(0, 0) = 1.0f;
		fold_src.at(1, 0) = 2.0f;
		(void)fold_src;

		BloomImage row = bloom_image(32, 1, 0.0f);
		row.at(16, 0) = 1.0f;
		bloom_blur_1d(row, true);
		CHECK(near(row.at(16, 0), 0.134598f, 1e-5f));
		CHECK(near(row.at(17, 0), 0.127325f, 1e-5f));
		CHECK(near(row.at(9, 0), 0.008847f, 1e-5f));
		CHECK(near(row.at(8, 0), 0.0f, 1e-6f));
		CHECK(near(row.at(23, 0), 0.008847f, 1e-5f));

		BloomImage impulse = bloom_image(32, 32, 0.0f);
		impulse.at(16, 16) = 4.0f;
		bloom_blur(impulse);
		CHECK(near(impulse.at(16, 16), 4.0f * 0.134598f * 0.134598f, 5e-5f));
		CHECK(near(impulse.at(17, 16), 4.0f * 0.134598f * 0.127325f, 5e-5f));
		CHECK(near(impulse.at(23, 23), 4.0f * 0.008847f * 0.008847f, 5e-6f));
		CHECK(impulse.at(24, 24) == 0.0f);

		BloomImage constant = bloom_image(32, 32, 1.0f);
		bloom_blur(constant);
		CHECK(near(constant.at(16, 16), 1.0f, 1e-5f));
		CHECK(near(constant.at(16, 0), 0.567299f, 2e-4f));
		CHECK(near(constant.at(0, 16), 0.567299f, 2e-4f));
		CHECK(near(constant.at(0, 0), 0.321828f, 3e-4f));
		BloomImage negative = bloom_image(16, 16, 0.0f);
		negative.at(8, 8) = -1.0f;
		bloom_blur(negative);
		float max_negative = 0.0f;
		for (float v : negative.data) {
			max_negative = std::max(max_negative, v);
		}
		CHECK(max_negative == 0.0f);

		LookBloomParams params;
		params.blur_enable = false;
		BloomImage flat_scene = bloom_image(64, 64, 0.5f);
		const std::vector<BloomImage> flat_levels = bloom_build_pyramid(flat_scene, params);
		REQUIRE(flat_levels.size() == 6);
		CHECK(flat_levels[0].width == 32);
		CHECK(flat_levels[1].width == 16);
		CHECK(flat_levels[2].width == 8);
		CHECK(flat_levels[3].width == 4);
		CHECK(flat_levels[4].width == 2);
		CHECK(flat_levels[5].width == 1);
		CHECK(near(flat_levels[5].at(0, 0), 0.5f / 6.0f, 1e-6f));
		CHECK(near(flat_levels[4].at(0, 0), 0.5f / 3.0f, 1e-6f));
		CHECK(near(flat_levels[3].at(0, 0), 0.25f, 1e-6f));
		CHECK(near(flat_levels[2].at(0, 0), 1.0f / 3.0f, 1e-6f));
		CHECK(near(flat_levels[1].at(0, 0), 5.0f / 12.0f, 1e-6f));
		CHECK(near(flat_levels[0].at(8, 8), 0.5f, 1e-6f));
		LookBloomParams no_attenuate = params;
		no_attenuate.attenuate_enable = false;
		const std::vector<BloomImage> bright_levels = bloom_build_pyramid(flat_scene, no_attenuate);
		CHECK(near(bright_levels[5].at(0, 0), 0.5f, 1e-6f));
		CHECK(near(bright_levels[4].at(0, 0), 1.0f, 1e-6f));
		CHECK(near(bright_levels[0].at(8, 8), 3.0f, 1e-6f));
		LookBloomParams quarter_params = params;
		quarter_params.quarter_res_enable = true;
		const std::vector<BloomImage> quarter_levels = bloom_build_pyramid(flat_scene, quarter_params);
		REQUIRE(quarter_levels.size() == 6);
		CHECK(quarter_levels[0].width == 0);
		CHECK(quarter_levels[1].width == 16);
		CHECK(near(quarter_levels[1].at(8, 8), 0.5f, 1e-6f));

		BloomImage scene_bright = bloom_image(64, 64, 0.0f);
		scene_bright.at(0, 0) = 4.0f;
		const std::vector<BloomImage> chain = bloom_build_pyramid(scene_bright, params);
		const float expected_chain[6] = { 1365.0f / 6144.0f, 341.0f / 6144.0f, 85.0f / 6144.0f, 21.0f / 6144.0f,
			5.0f / 6144.0f, 1.0f / 6144.0f };
		for (int l = 0; l < 6; ++l) {
			CHECK(near(chain[size_t(l)].at(0, 0), expected_chain[l], 2e-5f));
		}
		const float bloom_texel = bloom_sample_bilinear(chain[0], 0.5f / 64.0f, 0.5f / 64.0f);
		CHECK(near(bloom_texel, 1365.0f / 6144.0f, 2e-5f));
		CHECK(near(bloom_composite_channel(0.2f, 3.0f, plan.composite_scale[0], 2.0f), 0.592f, 1e-5f));
		CHECK(near(bloom_composite_channel(0.2f, 3.0f, plan.composite_scale[1], 2.0f), 0.574f, 1e-5f));
		CHECK(near(bloom_composite_channel(0.2f, 3.0f, plan.composite_scale[2], 2.0f), 0.550f, 1e-5f));

		BloomImage constant_scene = bloom_image(64, 64, 0.4f);
		LookBloomParams on_params = params;
		const std::vector<BloomImage> on_levels = bloom_build_pyramid(constant_scene, on_params);
		LookBloomParams off_params = params;
		off_params.hdr_bloom_enable = false;
		off_params.ldr_bloom_range = post.ldr_bloom_range;
		const std::vector<BloomImage> off_levels = bloom_build_pyramid(constant_scene, off_params);
		const float on_out = bloom_composite_channel(0.4f, on_levels[0].at(0, 0), plan.composite_scale[0], 1.0f);
		const float off_out = bloom_composite_channel(0.4f, off_levels[0].at(0, 0), hdr_off.composite_scale[0], 1.0f);
		CHECK(near(on_out, off_out, 1e-4f));
		BloomImage scene_flat = bloom_image(8, 8, 0.5f);
		const BloomImage non_pyramid = bloom_build_non_pyramid(scene_flat, params);
		CHECK(non_pyramid.width == 4);
		CHECK(non_pyramid.height == 4);
		CHECK(near(non_pyramid.at(2, 2), 0.5f, 1e-6f));
	}

	TEST_CASE("render.look.unit: exposure bloom source, single-tap pass 0, geometric mean, ring latency and overrides") {
		// SOURCE: notes R18-VE-bloom-exposure P1-P7, TV1-TV7 and its checker: single bilinear pass 0 at 256x128
		// centres, add 1e-5 before natural log, 4-slot ring, ForceMiddleGray/Direct/Clamp/ForceExposure overrides.
		LookFrame frame;
		frame.bloom = { 0.032f, 0.029f, 0.025f };
		LookGlobalPostProcessSettings post{};
		const LookBloomPlan plan = look_bloom_plan(frame, post);
		const LookExposureMeterSource source = look_exposure_meter_source(plan, post);
		CHECK(source.metered);
		CHECK(source.from_bloom);
		CHECK(source.bloom_level == 0);
		CHECK(near(source.luminance_scale, 1.0f));
		CHECK(source.log_mode);
		LookFrame no_bloom = frame;
		no_bloom.bloom = { 0.0f, 0.0f, 0.0f };
		const LookBloomPlan off_plan = look_bloom_plan(no_bloom, post);
		const LookExposureMeterSource off_source = look_exposure_meter_source(off_plan, post);
		CHECK(!off_source.from_bloom);
		CHECK(near(off_source.luminance_scale, 1.0f));
		LookGlobalPostProcessSettings post_scene = post;
		post_scene.downsample_average_from_bloom_enable = false;
		CHECK(!look_exposure_meter_source(plan, post_scene).from_bloom);
		LookGlobalPostProcessSettings post_hdr_off = post;
		post_hdr_off.hdr_bloom_enable = false;
		const LookBloomPlan hdr_off_plan = look_bloom_plan(frame, post_hdr_off);
		const LookExposureMeterSource hdr_off_source = look_exposure_meter_source(hdr_off_plan, post_hdr_off);
		CHECK(hdr_off_source.from_bloom);
		CHECK(near(hdr_off_source.luminance_scale, post_hdr_off.ldr_bloom_range));
		LookGlobalPostProcessSettings post_non_pyramid = post;
		post_non_pyramid.bloom_pyramid_enable = false;
		post_non_pyramid.hdr_bloom_enable = false;
		const LookExposureMeterSource non_pyramid_source =
				look_exposure_meter_source(look_bloom_plan(frame, post_non_pyramid), post_non_pyramid);
		CHECK(non_pyramid_source.from_bloom);
		CHECK(near(non_pyramid_source.luminance_scale, 1.0f));
		LookGlobalPostProcessSettings post_quarter = post;
		post_quarter.bloom_quarter_res_enable = true;
		const LookExposureMeterSource quarter_source =
				look_exposure_meter_source(look_bloom_plan(frame, post_quarter), post_quarter);
		CHECK(quarter_source.from_bloom);
		CHECK(quarter_source.bloom_level == 1);
		LookGlobalPostProcessSettings post_force = post;
		post_force.force_exposure = 0.7f;
		CHECK(!look_exposure_meter_source(plan, post_force).metered);

		const LookVec3 grey{ 0.5f, 0.5f, 0.5f };
		const std::array<LookVec3, 1> grey_one{ grey };
		CHECK(near(exposure_log_luminance({ 0, 0, 0 }), std::log(1e-5f), 1e-6f));
		CHECK(near(exposure_log_average(grey_one), std::exp(std::log(0.5f + 1e-5f)), 1e-6f));
		CHECK(near(exposure_half_round(std::log(0.50001f)), -0.693359f, 1e-5f));
		CHECK(near(std::exp(exposure_half_round(std::log(0.50001f))), 0.499894f, 2e-5f));
		CHECK(near(exposure_half_round(std::log(0.18001f)), -1.714844f, 1e-5f));
		CHECK(near(std::exp(exposure_half_round(std::log(0.18001f))), 0.179992f, 2e-5f));
		CHECK(near(std::exp(exposure_half_round(std::log(0.00101f))), 0.00100936f, 1e-6f));
		const float black_half = exposure_half_round(std::log(1e-5f));
		CHECK(std::exp(black_half) < 1e-5f);
		const LookVec3 dark{ 1e-6f, 1e-6f, 1e-6f };
		CHECK(near(std::exp(exposure_log_luminance(dark)), 1.1e-5f, 1e-7f));
		const LookVec3 two_pixels[2] = { { 0.2f, 0.2f, 0.2f }, { 0.4f, 0.4f, 0.4f } };
		CHECK(near(exposure_log_average(two_pixels), std::sqrt(0.20001f * 0.40001f), 1e-5f));
		const LookVec3 mixed[2] = { { 1, 0, 0 }, { 0, 1, 0 } };
		CHECK(near(exposure_plain_average(mixed), 0.3f * 0.5f + 0.59f * 0.5f, 1e-5f));
		const LookVec3 flat_plain[1] = { { 0.5f, 0.25f, 0.75f } };
		CHECK(near(exposure_plain_average(flat_plain), 0.38f, 1e-5f));
		CHECK(near(exposure_plain_average(std::span<const LookVec3>()), 0.0f));

		ExposureImage strip = exposure_image(2, 1);
		strip.at(0, 0) = { 0, 0, 0 };
		strip.at(1, 0) = { 1, 1, 1 };
		const std::vector<LookVec3> pass0 = exposure_pass0_values(strip, true);
		REQUIRE(pass0.size() == 256u * 128u);
		CHECK(near(pass0[0][0], std::log(1e-5f), 1e-5f));
		CHECK(near(pass0[0][1], pass0[0][0], 1e-7f));
		const std::vector<LookVec3> pass0_plain = exposure_pass0_values(strip, false);
		CHECK(near(pass0_plain[0][0], 0.0f, 1e-6f));
		ExposureImage constant_source = exposure_image(4, 4, grey);
		const std::vector<LookVec3> constant_pass0 = exposure_pass0_values(constant_source, true, 1.0f);
		CHECK(near(constant_pass0[0][0], std::log(0.50001f), 1e-5f));
		// SOURCE: notes R18-VE-bloom-exposure P2 and its checker: pass 0 stores half floats, so the constant scene's
		// log reads back as the half value -0.693359 and exp gives 0.499894; passes 1..8 round to half per stage.
		CHECK(kExposureReductionPasses == 9);
		CHECK(near(exposure_reduce_chain_luminance(constant_pass0, true), 0.499894f, 2e-5f));
		std::vector<LookVec3> single(256u * 128u, LookVec3{ 0.0f, 0.0f, 0.0f });
		single[10u * 256u + 20u] = LookVec3{ std::log(4.0f), std::log(4.0f), std::log(4.0f) };
		CHECK(near(exposure_reduce_chain_luminance(single, true),
				float(std::exp(std::log(4.0f) / double(256 * 128))), 1e-5f));
		std::vector<LookVec3> plain_constant(256u * 128u, LookVec3{ 0.5f, 0.25f, 0.75f });
		CHECK(near(exposure_reduce_chain_luminance(plain_constant, false), 0.38f, 1e-5f));
		std::vector<LookVec3> plain_rounded(256u * 128u, LookVec3{ 0.30003f, 0.25007f, 0.75011f });
		CHECK(near(exposure_reduce_chain_luminance(plain_rounded, false), 0.32001466f, 1e-6f));
		std::vector<LookVec3> plain_pattern(256u * 128u);
		for (int y = 0; y < 128; ++y) {
			for (int x = 0; x < 256; ++x) {
				plain_pattern[size_t(y) * 256u + size_t(x)] = LookVec3{ (x + y) % 2 == 0 ? 0.1f : 1.0f,
					(x * 3 + y) % 2 == 0 ? 0.25f : 0.75f, (x + y * 5) % 2 == 0 ? 0.5f : 0.0625f };
			}
		}
		CHECK(near(exposure_reduce_chain_luminance(plain_pattern, false), 0.49087888f, 1e-6f));
		CHECK(near(exposure_box_average_2x2(1, 2, 3, 4), 2.5f));
		CHECK(near(exposure_box_average_2x1(2, 4), 3.0f));

		ExposureRing ring;
		for (int f = 0; f < 8; ++f) {
			const std::array<float, 3> produced{ float(f + 1), float(f + 2), float(f + 3) };
			const std::array<float, 3> read = exposure_ring_step(ring, produced);
			if (f < 4) {
				CHECK(read == std::array<float, 3>{ 0.0f, 0.0f, 0.0f });
			} else {
				CHECK(read == std::array<float, 3>{ float(f - 3), float(f - 2), float(f - 1) });
			}
		}
		CHECK(ring.index == 0);
		CHECK(near(exposure_readback_luminance({ std::log(0.5f), 0.0f, 0.0f }, true), 0.5f, 1e-6f));
		CHECK(near(exposure_readback_luminance({ 0.5f, 0.25f, 0.75f }, false), 0.38f, 1e-6f));

		LookExposure exp{ 0.25f, 0.3f, 3.0f, 2.0f };
		CHECK(near(exposure_target_raw(0.499894f, exp), 0.25f / 0.500894f, 1e-5f));
		CHECK(near(exposure_target(0.499894f, exp), 0.499108f, 2e-5f));
		CHECK(near(exposure_target(0.9f, exp), 0.3f, 1e-5f));
		const ExposureState first = exposure_step(ExposureState{}, 0.499894f, exp, 1.0f / 60.0f, false);
		CHECK(first.measured);
		CHECK(near(first.exposure, 0.499108f, 2e-5f));
		CHECK(near(first.smoothed_target, 0.499108f, 2e-5f));
		const ExposureState same = exposure_step(first, 0.499894f, exp, 1.0f / 60.0f, false);
		CHECK(near(same.exposure, first.exposure, 1e-5f));
		const ExposureState moved = exposure_step(first, 0.9f, exp, 1.0f / 60.0f, false);
		CHECK(near(moved.exposure, 0.499108f * (119.0f / 120.0f) + 0.3f / 120.0f, 1e-4f));
		const float raw_09 = exposure_target_raw(0.9f, exp);
		CHECK(near(moved.smoothed_target, 0.499108f * (119.0f / 120.0f) + raw_09 / 120.0f, 1e-4f));
		LookExposure direct = exp;
		direct.direct_exposure_enable = true;
		CHECK(near(exposure_step(first, 0.9f, direct, 1.0f / 60.0f, false).exposure, 0.3f, 1e-6f));
		LookExposure instant = exp;
		instant.adjust_time = 0.005f;
		CHECK(near(exposure_step(first, 0.9f, instant, 1e-4f, false).exposure, 0.3f, 1e-6f));
		LookExposure no_clamp = exp;
		no_clamp.exposure_clamp_enable = false;
		CHECK(near(exposure_target(0.9f, no_clamp), 0.25f / 0.901f, 1e-5f));
		LookExposure force_mg = exp;
		force_mg.force_middle_gray = 0.15f;
		CHECK(near(exposure_target_raw(0.499894f, force_mg), 0.15f / 0.500894f, 2e-5f));
		CHECK(near(exposure_target(0.499894f, force_mg), 0.3f, 1e-6f));
		LookExposure force_mg_open = force_mg;
		force_mg_open.exposure_clamp_enable = false;
		CHECK(near(exposure_target(0.499894f, force_mg_open), 0.15f / 0.500894f, 2e-5f));
		LookExposure force_exp = exp;
		force_exp.force_exposure = 0.7f;
		const ExposureState forced = exposure_step(first, 0.0f, force_exp, 1.0f / 60.0f, false);
		CHECK(near(forced.exposure, 0.7f, 1e-6f));
		CHECK(near(forced.smoothed_target, 0.7f, 1e-6f));
		ExposureState low_prev;
		low_prev.exposure = 0.1f;
		low_prev.luminance = 0.05f;
		low_prev.measured = true;
		low_prev.smoothed_target = 0.1f;
		const ExposureState held = exposure_step(low_prev, 0.0f, exp, 1.0f / 60.0f, false);
		CHECK(near(held.exposure, 0.3f, 1e-6f));
		CHECK(near(held.luminance, 0.05f));
		CHECK(held.measured);
		CHECK(near(exposure_step(low_prev, 0.0f, no_clamp, 1.0f / 60.0f, false).exposure, 0.1f, 1e-6f));
		CHECK(near(exposure_step(first, 0.9f, exp, 0.01f, true).exposure, 0.3f, 1e-6f));
	}

	TEST_CASE("render.look.unit: cloud shadows run on the blended flag and texture and shape the texel") {
		// SOURCE: notes R18-EN-clouds TV1-TV3 and its checker: s = saturate(texel + 1 - Coverage)^Exponent.
		CHECK(near(look_cloud_factor(0.0f, 0.198f, 3.0f), 0.51585f, 1e-4f));
		CHECK(near(look_cloud_factor(0.1f, 0.198f, 3.0f), 0.73387f, 1e-4f));
		CHECK(near(look_cloud_factor(0.198f, 0.198f, 3.0f), 1.0f));
		CHECK(near(look_cloud_factor(0.95f, 0.198f, 3.0f), 1.0f));
		CHECK(near(look_cloud_factor(0.1f, 0.757f, 1.5f), 0.20088f, 1e-4f));
		CHECK(near(look_cloud_factor(0.0f, 0.4f, 10.0f), 0.00605f, 1e-5f));
		CHECK(near(look_cloud_factor(0.2f, 0.4f, 10.0f), 0.10737f, 1e-4f));
		// SOURCE: notes R18-EN-clouds TV1, TV2: O = (fmod(c + v t + 0.5 a, a)) / a and S = 1 / a.
		const std::array<float, 3> o0 = look_cloud_offset_scale(1200.0f, { 6.0f, 6.0f }, { 0.0f, 0.0f, 0.0f }, 0.0);
		CHECK(near(o0[0], 0.5f, 1e-6f));
		CHECK(near(o0[1], 0.5f, 1e-6f));
		CHECK(near(o0[2], 1.0f / 1200.0f, 1e-9f));
		const std::array<float, 3> o10 = look_cloud_offset_scale(1200.0f, { 6.0f, 6.0f }, { 0.0f, 0.0f, 0.0f }, 10.0);
		CHECK(near(o10[0], 0.55f, 1e-6f));
		CHECK(near(o10[1], 0.55f, 1e-6f));
		const std::array<float, 3> oc =
				look_cloud_offset_scale(1200.0f, { 6.0f, 6.0f }, { 300.0f, 0.0f, -450.0f }, 0.0);
		CHECK(near(oc[0], 0.75f, 1e-6f));
		CHECK(near(oc[1], 0.125f, 1e-6f));
		const std::array<float, 3> os = look_cloud_offset_scale(500.0f, { 2.0f, 2.0f }, { 0.0f, 0.0f, 0.0f }, 0.0);
		CHECK(near(os[2], 0.002f, 1e-7f));
		LookFrame f;
		f.sun_direction = { 0.0f, -1.0f, 0.0f };
		f.cloud_shadow.enable = true;
		f.cloud_shadow.texture = "textures/sky/cloudprojection";
		f.cloud_shadow.size = 1200.0f;
		f.cloud_shadow.speed = { 6.0f, 6.0f };
		f.cloud_shadow.coverage = 0.198f;
		f.cloud_shadow.exponent = 3.0f;
		const LookCloudPass on = look_cloud_pass(f, { 0.0f, 100.0f, 0.0f }, 10.0);
		CHECK(on.on);
		CHECK(near(on.offset_scale[2], 1.0f / 1200.0f));
		CHECK(near(on.offset_scale[0], 0.55f, 1e-5f));
		CHECK(near(on.offset_scale[1], 0.55f, 1e-5f));
		CHECK(near(on.coverage_exponent[0], 0.802f, 1e-6f));
		CHECK(near(on.coverage_exponent[1], 3.0f));
		CHECK(near(on.light[1], 1.0f));
		// SOURCE: notes R18-EN-clouds TV5: P = (10, 2, 5), camera y 100, L = (0.5, 0.6, -0.5), size 1200,
		// O = (0.55, 0.55) gives uv (0.600833, 0.511667).
		LookCloudPass tv5 = on;
		tv5.offset_scale = { 0.55f, 0.55f, 1.0f / 1200.0f };
		const std::array<float, 2> uv =
				look_cloud_shadow_uv({ 10.0f, 2.0f, 5.0f }, 100.0f, { 0.5f, 0.6f, -0.5f }, tv5);
		CHECK(near(uv[0], 0.600833f, 1e-5f));
		CHECK(near(uv[1], 0.511667f, 1e-5f));
		f.cloud_shadow.texture.clear();
		CHECK(!look_cloud_pass(f, {}, 0.0).on);
		f.cloud_shadow.texture = "textures/sky/cloudprojection";
		f.cloud_shadow.enable = false;
		CHECK(!look_cloud_pass(f, {}, 0.0).on);
	}

	TEST_CASE("render.look.unit: cloud layer transforms, gradient and panoramic UVs") {
		// SOURCE: notes R18-EN-clouds TV6-TT9 and its checker: M = R(Rotation) T(Speed t) R(WindDirection) S(s).
		LookCloudLayer synthetic;
		synthetic.tile = 1.0f;
		synthetic.altitude = 1.0f;
		synthetic.speed = 1.0f;
		synthetic.rotation = 90.0f;
		const std::array<float, 2> tv6 = look_cloud_layer_uv(synthetic, 0.0f, 1.0, 0.2f, 0.1f);
		CHECK(near(tv6[0], 0.1f, 1e-5f));
		CHECK(near(tv6[1], -1.2f, 1e-5f));
		synthetic.rotation = 0.0f;
		synthetic.speed = 0.0f;
		const std::array<float, 2> tv7 = look_cloud_layer_uv(synthetic, 90.0f, 0.0, 0.2f, 0.1f);
		CHECK(near(tv7[0], 0.1f, 1e-5f));
		CHECK(near(tv7[1], -0.2f, 1e-5f));
		LookCloudLayer skybar1;
		skybar1.rotation = 124.364f;
		skybar1.tile = 0.16f;
		skybar1.altitude = 100000.0f;
		skybar1.speed = 0.004f;
		const std::array<float, 2> tv8a = look_cloud_layer_uv(skybar1, 202.5f, 10.0, 10.0f, 5.0f);
		CHECK(near(tv8a[0], -0.0225689f, 2e-5f));
		CHECK(near(tv8a[1], -0.0330033f, 2e-5f));
		LookCloudLayer skybar2;
		skybar2.rotation = 128.727f;
		skybar2.tile = 0.1f;
		skybar2.altitude = 1000.0f;
		skybar2.speed = 0.004f;
		const std::array<float, 2> tv8b = look_cloud_layer_uv(skybar2, 202.5f, 10.0, 10.0f, 5.0f);
		CHECK(near(tv8b[0], -0.0243886f, 2e-5f));
		CHECK(near(tv8b[1], -0.0302858f, 2e-5f));
		LookCloudLayer mp001;
		mp001.rotation = 148.475f;
		mp001.tile = 0.1f;
		mp001.altitude = 300.0f;
		mp001.speed = -0.005f;
		const std::array<float, 2> tv9 = look_cloud_layer_uv(mp001, 37.593f, 10.0, 10.0f, 5.0f);
		CHECK(near(tv9[0], 0.0391298f, 2e-5f));
		CHECK(near(tv9[1], 0.0248386f, 2e-5f));
		// SOURCE: notes R18-EN-clouds C2.7, C3.1 and its checker: gradient at (azimuth + PanoramicRotation,
		// 1 - acos LUT); panorama and mask UV from the ranges and the doubled elevation input.
		const std::array<float, 2> grad = look_sky_gradient_uv(0.25f, 0.5f, 0.25f);
		CHECK(near(grad[0], 0.75f, 1e-6f));
		CHECK(near(grad[1], 0.75f, 1e-6f));
		const std::array<float, 4> ranges = look_sky_uv_ranges(-0.25f, 0.75f, 0.1f, 0.9f);
		CHECK(near(ranges[0], 1.0f, 1e-6f));
		CHECK(near(ranges[1], -0.25f, 1e-6f));
		CHECK(near(ranges[2], 0.8f, 1e-6f));
		CHECK(near(ranges[3], 0.1f, 1e-6f));
		const std::array<float, 2> pano = look_sky_panorama_uv(0.25f, 0.75f, 0.5f, 2.0f, ranges);
		CHECK(near(pano[0], 1.0f, 1e-5f));
		CHECK(near(pano[1], 0.5f, 1e-5f));
		LookFrame f;
		f.uv_min_x = -0.25f;
		f.uv_max_x = 0.75f;
		f.uv_min_y = 0.1f;
		f.uv_max_y = 0.9f;
		f.panoramic_tile = 2.0f;
		const LookSkyPass pass = look_sky_pass(f);
		CHECK(near(pass.uv_ranges[0], 1.0f, 1e-6f));
		CHECK(near(pass.uv_ranges[1], -0.25f, 1e-6f));
		CHECK(near(pass.uv_ranges[2], 0.8f, 1e-6f));
		CHECK(near(pass.uv_ranges[3], 0.1f, 1e-6f));
		CHECK(near(pass.tile_factor, 2.0f));
	}

	TEST_CASE("render.look.unit: the sky's sun disc and cloud layers") {
		// SOURCE: notes R17-VE-sky-clouds TV1 and its checker: SunSize 0.007 clips to 1 out to 1.376 degrees, falls
		// to 0.1 at 3.06 and 0.01 at 6.64 degrees, and floors at (1 - g^2)^2 / (4 pi) past about 60 degrees.
		const auto at = [](float p_degrees) { return std::cos(p_degrees * 3.14159265f / 180.0f); };
		CHECK(look_sun_phase(0.007f, at(0.0f)) == 1.0f);
		CHECK(look_sun_phase(0.007f, at(1.3f)) == 1.0f);
		CHECK(near(look_sun_phase(0.007f, at(3.06f)), 0.1f, 2e-3f));
		CHECK(near(look_sun_phase(0.007f, at(6.64f)), 0.01f, 2e-4f));
		CHECK(near(look_sun_phase(0.007f, at(90.0f)), 1.5e-5f, 1e-6f));
		// SOURCE: notes R17-VE-sky-clouds TV3: SunLightIntensity 4, SunLightPower 8.
		CHECK(near(look_cloud_light(4.0f, 8.0f, 1.0f), 53.60f, 0.01f));
		CHECK(near(look_cloud_light(4.0f, 8.0f, 0.5f), 0.4925f, 1e-3f));
		CHECK(near(look_cloud_light(4.0f, 8.0f, 0.0f), 0.0157f, 1e-3f));
		CHECK(look_cloud_light(4.0f, 8.0f, -1.0f) == 0.0f);
		CHECK(near(look_cloud_light(4.0f, 50.0f, 0.5f), 0.0f, 1e-4f));
		// SOURCE: notes R17-VE-sky-clouds TV4: Altitude 10,000 m; at u = 0.1 the formula gives 93,253.6 m (the note's
		// 93,256 sums rounded terms).
		CHECK(near(look_cloud_shell(10000.0f, 1.0f), 10000.0f, 0.5f));
		CHECK(near(look_cloud_shell(10000.0f, 0.1f), 93253.6f, 1.0f));
		CHECK(near(look_cloud_shell(10000.0f, 0.0f), 357099.0f, 2.0f));

		LookFrame f;
		f.sun_key = { 4.0f, 3.0f, 2.0f };
		f.sky_clouds.sun_size = 0.007f;
		f.sky_clouds.sun_scale = 2.0f;
		f.sky_clouds.layers[1].texture = "two";
		f.sky_clouds.layers[1].alpha_mul = 0.5f;
		f.sky_clouds.layers[1].altitude = 10000.0f;
		f.sky_clouds.layers[1].ambient = 0.2f;
		f.sky_clouds.layers[0].texture = "one";
		f.sky_clouds.layers[0].alpha_mul = 0.0f;
		f.sky_clouds.layers[0].altitude = 10000.0f;
		const LookSkyPass lone = look_sky_pass(f);
		CHECK(lone.sun);
		CHECK(near(lone.sun_color[0], 8.0f));
		CHECK(near(lone.sun_color[2], 4.0f));
		CHECK(lone.layers == 1);
		CHECK(lone.slots[0].texture == "two");
		CHECK(near(lone.slots[0].ambient, 0.2f));
		f.sky_clouds.layers[0].alpha_mul = 1.0f;
		const LookSkyPass both = look_sky_pass(f);
		CHECK(both.layers == 2);
		CHECK(both.slots[0].texture == "one");
		CHECK(both.slots[1].texture == "two");
		f.sky_clouds.sun_scale = 0.0f;
		CHECK(!look_sky_pass(f).sun);
	}

	TEST_CASE("render.look.unit: the vignette and film grain of the blended blocks") {
		// SOURCE: notes R17-VE-post TV1-TV3 and its checker: Metro park_01, MP_007 and an unclamped corner.
		LookFrame f;
		f.post.vignette = true;
		f.post.vignette_scale = { 2.0f, 2.0f };
		f.post.vignette_exponent = 1.5f;
		f.post.vignette_opacity = 0.292f;
		f.post.vignette_color = { 0.0f, 0.004f, 0.021f };
		const LookPost park = look_post(f);
		const LookVec3 corner = look_vignette(park, 0.0f, 0.0f);
		CHECK(near(corner[0], 0.174f, 1e-3f));
		CHECK(near(corner[1], 0.177f, 1e-3f));
		CHECK(near(corner[2], 0.191f, 1e-3f));
		CHECK(near(look_vignette(park, 0.25f, 0.25f)[0], 0.897f, 1e-3f));
		CHECK(near(look_vignette(park, 0.5f, 0.5f)[0], 1.0f));
		f.post.vignette_scale = { 1.2f, 1.2f };
		f.post.vignette_opacity = 0.8f;
		f.post.vignette_color = {};
		CHECK(near(look_vignette(look_post(f), 0.0f, 0.0f)[0], 0.511f, 1e-3f));
		CHECK(near(look_vignette(look_post(f), 0.5f, 0.0f)[0], 0.827f, 1e-3f));
		f.post.vignette_scale = { 2.0f, 2.0f };
		CHECK(near(look_vignette(look_post(f), 0.0f, 0.0f)[0], -1.26f, 1e-2f));
		f.post.vignette = false;
		CHECK(look_vignette(look_post(f), 0.0f, 0.0f)[0] == 1.0f);

		// SOURCE: notes R17-VE-post P2 checker: no enabled FilmGrain block runs the global grain at 0.005, not random.
		const LookPost global = look_post(LookFrame{});
		CHECK(global.grain);
		CHECK(global.grain_texture == "systems/postprocess/filmgrainnoise");
		CHECK(near(global.grain_color[1], 0.005f));
		CHECK(!global.grain_random);
		CHECK(near(global.grain_texture_scale[0], 1.0f));
		LookFrame own;
		own.post.grain = true;
		own.post.grain_texture = "fx/grain";
		own.post.grain_color = { 0.1f, 0.2f, 0.3f };
		own.post.dof_blur_add = 0.5f;
		const LookPost mine = look_post(own);
		CHECK(mine.grain_texture == "fx/grain");
		CHECK(near(mine.grain_color[2], 0.15f));
		CHECK(mine.grain_random);
	}

	TEST_CASE("render.look.unit: look_grade") {
		LookEnvState identity;
		const LookVec3 c{ 0.2f, 0.5f, 0.9f };
		const LookVec3 plain = look_grade(identity, {}, c);
		CHECK(near(plain[0], 0.2f));
		CHECK(near(plain[2], 0.9f));

		const size_t n = kGradeLutSide;
		std::vector<uint8_t> cube(n * n * n * 4);
		for (size_t b = 0; b < n; ++b) {
			for (size_t g = 0; g < n; ++g) {
				for (size_t r = 0; r < n; ++r) {
					uint8_t *p = cube.data() + ((b * n + g) * n + r) * 4;
					p[0] = uint8_t(std::lround(255.0 * double(r) / double(n - 1)));
					p[1] = uint8_t(std::lround(255.0 * double(g) / double(n - 1)));
					p[2] = uint8_t(std::lround(255.0 * double(b) / double(n - 1)));
					p[3] = 255;
				}
			}
		}
		const LookVec3 graded = look_grade(identity, cube, c);
		for (size_t k = 0; k < 3; ++k) {
			CHECK(near(graded[k], c[k], 1.0f / 255.0f));
		}

		LookEnvState flat;
		flat.contrast = { 0, 0, 0 };
		CHECK(near(look_grade(flat, {}, c)[1], 0.5f));
		LookEnvState grey;
		grey.saturation = { 0, 0, 0 };
		const float luma = 0.2f * 0.299f + 0.5f * 0.587f + 0.9f * 0.114f;
		CHECK(near(look_grade(grey, {}, c)[0], luma));

		CHECK(near(look_grade(identity, std::vector<uint8_t>(17, 0), c)[1], 0.5f));
	}
}

TEST_SUITE("render-look") {
	TEST_CASE("render.look: Metro shader database, resolver, EOR backdrop and light cone, and visual environment") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(*install, "MP_Subway", "TeamDeathMatch0");
		REQUIRE(loaded.ok());
		const level::LoadedLevel &lvl = **loaded;

		using Clock = std::chrono::steady_clock;
		Clock::time_point t0 = Clock::now();
		Result<res::RawRes> raw = res::read_raw_res(lvl.mount(), "levels/mp_subway/mp_subway/shaderdb");
		REQUIRE(raw.ok());
		CHECK(raw->res_type == kShaderDatabaseResType);
		uint64_t work = 0;
		Result<std::vector<ShaderDatabase>> db = parse_shader_database(raw->bytes(), &work);
		REQUIRE_MESSAGE(db.ok(), (db.ok() ? std::string() : db.error().message));
		const double seconds = std::chrono::duration<double>(Clock::now() - t0).count();
		size_t shaders = 0, textures = 0, sampled = 0;
		for (const ShaderDatabase &d : *db) {
			shaders += d.shaders.size();
			for (const SurfaceShader &s : d.shaders) {
				textures += s.textures.size();
				sampled += s.sampled_textures.size();
			}
		}
		const uint64_t limit = kShaderWorkBase + kShaderWorkPerByte * raw->bytes().size();
		std::printf("render.look shaderdb: %zu bytes, %zu render paths, %zu shaders, %zu graph textures, %zu sampled textures; work %llu units of a "
					"budget of %llu (%.1f %%); %.3f s\n",
				raw->bytes().size(), db->size(), shaders, textures, sampled, (unsigned long long)work, (unsigned long long)limit,
				100.0 * double(work) / double(limit), seconds);
		CHECK(!db->empty());
		CHECK(shaders > 0);
		CHECK(work < limit);
		Result<std::vector<ShaderDatabase>> kept = parse_shader_database(raw->bytes(), nullptr, true);
		REQUIRE(kept.ok());
		size_t solutions = 0, with_programs = 0, registered = 0, path_programs = 0, sampler_bindings = 0,
			   sampler_states = 0;
		for (size_t p = 0; p < kept->size(); ++p) {
			for (const SurfaceShader &s : (*kept)[p].shaders) {
				for (const ShaderSolution &sol : s.solutions) {
					if (p > 0) {
						path_programs += sol.pixel_program || sol.vertex_program ? 1 : 0;
						continue;
					}
					++solutions;
					const bool dxbc = sol.pixel_program && sol.vertex_program && sol.pixel_program->size() > 4 &&
							std::memcmp(sol.pixel_program->data(), "DXBC", 4) == 0 &&
							sol.vertex_program->bytes.size() > 4 &&
							std::memcmp(sol.vertex_program->bytes.data(), "DXBC", 4) == 0;
					with_programs += dxbc ? 1 : 0;
					if (sol.pixel_constants) {
						for (const auto &[reg, name] : sol.pixel_constants->textures) {
							registered += reg > 0 && !name.empty() ? 1 : 0;
						}
					}
					if (dxbc && sol.pixel_constants) {
						Result<bf3::render::dxbc::Program> program = bf3::render::dxbc::parse(*sol.pixel_program);
						REQUIRE(program.ok());
						for (const bf3::render::dxbc::Binding &b : program->bindings) {
							if (b.type != uint32_t(bf3::render::dxbc::BindingType::Sampler)) {
								continue;
							}
							++sampler_bindings;
							const std::vector<TextureSampler> &states = sol.pixel_constants->samplers;
							const auto state = std::find_if(states.begin(), states.end(),
									[&](const TextureSampler &t) { return t.slot == b.bind_point; });
							sampler_states += state != states.end() &&
											std::all_of(state->address.begin(), state->address.end(),
													[](uint32_t a) { return a >= 1 && a <= 5; })
									? 1
									: 0;
						}
					}
				}
			}
		}
		std::printf("render.look shaderdb programs: %zu of %zu first-path solutions keep DXBC pixel and vertex "
					"programs, %zu registered "
					"textures\n",
				with_programs, solutions, registered);
		std::printf(
				"render.look shaderdb samplers: %zu of %zu sampler bindings have a state with address modes 1 to 5\n",
				sampler_states, sampler_bindings);
		CHECK(with_programs == solutions);
		CHECK(registered > 0);
		CHECK(sampler_bindings > 0);
		CHECK(sampler_states == sampler_bindings);
		CHECK(path_programs == 0);
		CHECK(db->front().shaders.front().solutions.front().pixel_program == nullptr);

		std::unique_ptr<LookResolver> resolver = LookResolver::open(lvl.mount());
		REQUIRE(resolver != nullptr);
		const LookStats stats = resolver->stats();
		std::printf("render.look resolver: %zu shader databases, %zu shaders, work %llu, %zu failures\n", stats.shader_databases, stats.shaders,
				(unsigned long long)stats.shader_work, resolver->failures().size());
		CHECK(stats.shader_databases >= 1);
		CHECK(resolver->failures().empty());

		MaterialSlot backdrop_slot;
		backdrop_slot.shader = "Objects/UI_CharacterBackdrop/Shaders/CharBackdrop_01";
		const LookMaterial backdrop =
				resolver->resolve(backdrop_slot, "objects/ui_characterbackdrop/ui_characterbackdrop_01_mesh");
		const SurfaceShader *backdrop_graph =
				resolver->shaders().by_name("objects/ui_characterbackdrop/shaders/charbackdrop_01");
		REQUIRE(backdrop_graph != nullptr);
		std::printf("render.look eor backdrop: %s, %zu layers, %zu values, %zu texture parameters, %zu solutions, "
					"first blend %d\n",
				look_program_name(backdrop.program), backdrop.layers.size(), backdrop.values.size(),
				backdrop_graph->texture_parameters.size(), backdrop_graph->solutions.size(),
				backdrop.solution_blend ? int(*backdrop.solution_blend) : -1);
		CHECK(backdrop.drawn);
		CHECK(backdrop.program == LookProgram::CharacterBackdrop);
		const std::vector<std::pair<LookLayerRole, std::string>> backdrop_layers = {
			{ LookLayerRole::Base, "objects/ui_characterbackdrop/textures/characterbackdrop_02_d" },
			{ LookLayerRole::Lit, "objects/ui_characterbackdrop/textures/characterbackdrop_01_d" },
			{ LookLayerRole::Noise, "textures/perlin" },
			{ LookLayerRole::Flow, "objects/ui_characterbackdrop/textures/characterbackdrop_flow_01" },
			{ LookLayerRole::Mask, "objects/ui_characterbackdrop/textures/characterbackdrop_01_mask" },
		};
		REQUIRE(backdrop.layers.size() == backdrop_layers.size());
		for (size_t i = 0; i < backdrop_layers.size(); ++i) {
			std::printf("render.look eor backdrop layer %s %s\n", look_layer_role_name(backdrop.layers[i].role),
					backdrop.layers[i].name.c_str());
			CHECK(backdrop.layers[i].role == backdrop_layers[i].first);
			CHECK(backdrop.layers[i].name == backdrop_layers[i].second);
		}
		CHECK(backdrop.values.empty());
		CHECK(backdrop_graph->texture_parameters.empty());
		CHECK(backdrop.blend == LookBlend::Opaque);

		MaterialSlot cone_slot;
		cone_slot.shader = "objects/UI_CharacterBackdrop/Shaders/LightCone_Particles_01";
		const LookMaterial cone =
				resolver->resolve(cone_slot, "objects/ui_characterbackdrop/lightcone_particles_01_mesh");
		std::printf("render.look eor light cone: drawn %d, %s, blend %d, solution blend %d, %zu layers, %zu values\n",
				int(cone.drawn), look_program_name(cone.program), int(cone.blend),
				cone.solution_blend ? int(*cone.solution_blend) : -1, cone.layers.size(), cone.values.size());
		CHECK(cone.drawn);
		CHECK(cone.blend == LookBlend::Blend);
		CHECK(cone.program == LookProgram::LightCone);
		REQUIRE(cone.solution_blend.has_value());
		CHECK(*cone.solution_blend == 1);
		REQUIRE(cone.layers.size() == 2);
		CHECK(cone.layers[0].role == LookLayerRole::Dust);
		CHECK(cone.layers[0].name == "objects/ui_characterbackdrop/textures/lightdust_01_d");
		CHECK(cone.layers[1].role == LookLayerRole::Base);
		CHECK(cone.layers[1].name == "levels/sp_earthquake/props/lightcone/lightcone_01");
		REQUIRE(cone.values.size() == 2);
		CHECK(cone.values[0].name == "ParticleSpeed");
		CHECK(cone.values[0].value[0] == -0.01f);
		CHECK(cone.values[1].name == "Color");
		CHECK(cone.values[1].value[2] == 0.272f);

		Result<std::unique_ptr<level::World>> world = level::World::traverse(lvl);
		REQUIRE(world.ok());
		Result<LookEnvironment> env = read_look_environment(lvl.db(), **world);
		REQUIRE(env.ok());
		decode_look_textures(lvl.mount(), *env);
		std::printf("render.look environment: from_data %d, base %s, %zu areas, %zu LUTs, horizon decoded %d\n", int(env->from_data),
				env->base.source.c_str(), env->areas.size(), env->luts.size(), int(env->base.horizon_decoded));
		for (const LookArea &a : env->areas) {
			std::printf("render.look area %s: priority %lld, %s, fade %.1f, view distance %.0f\n", a.name.c_str(),
					(long long)a.priority, a.volume.kind == bf3::core::level::AreaVolume::Kind::Box ? "box" : "polygon",
					double(a.fade), double(a.state.view_distance));
		}
		std::printf("render.look environment: base view distance %.0f\n", double(env->base.view_distance));
		for (const std::string &note : env->notes) {
			std::printf("render.look note: %s\n", note.c_str());
		}
		CHECK(env->from_data);
		CHECK(env->base.light);
		CHECK(env->areas.size() == 3);
		CHECK(env->base.view);
		CHECK(env->base.view_distance == 2000.0f);
		for (const LookArea &a : env->areas) {
			const bool city = a.name == "levels/mp_subway/lighting/ve_mp_subway_city_01";
			const bool subway = a.name == "levels/mp_subway/lighting/ve_mp_subway_subway_01";
			CHECK(a.state.view == (city || subway));
			CHECK(a.state.view_distance == (city ? 2900.0f : subway ? 275.0f : 0.0f));
		}
		// SOURCE: notes R17-VE-blend TV1-TV4 and its checker: city_01 (Enabled false) blends inside its box at w = 1
		// and at 1 - d / 1.0 m outside it, every flag and texture taken from the last visible environment.
		const LookArea *city = nullptr;
		const LookArea *subway_02 = nullptr;
		for (const LookArea &a : env->areas) {
			city = a.name == "levels/mp_subway/lighting/ve_mp_subway_city_01" ? &a : city;
			subway_02 = a.name == "levels/mp_subway/lighting/ve_mp_subway_subway_02" ? &a : subway_02;
		}
		REQUIRE(city != nullptr);
		REQUIRE(subway_02 != nullptr);
		REQUIRE(city->volume.kind == bf3::core::level::AreaVolume::Kind::Box);
		CHECK(city->fade == 1.0f);
		const auto beside_city = [&](float p_d) {
			const Vec3 &c = city->volume.center;
			const Vec3 &x = city->volume.axes[0];
			const float reach = city->volume.half[0] + p_d;
			return Vec3{ c[0] + x[0] * reach, c[1] + x[1] * reach, c[2] + x[2] * reach };
		};
		for (const float d : { 0.0f, 0.4f, 0.7f, 1.0f }) {
			for (const LookArea &a : env->areas) {
				std::printf("render.look Metro %.1f m beside city_01: %s weight %.3f\n", double(d), a.name.c_str(),
						double(look_area_weight(a, beside_city(d))));
			}
		}
		const LookFrame inside = look_frame(*env, city->volume.center);
		const LookFrame band = look_frame(*env, beside_city(0.4f));
		const LookFrame edge = look_frame(*env, beside_city(0.7f));
		const LookFrame park = look_frame(*env, beside_city(1.5f));
		std::printf("render.look Metro city_01: inside exposure %.3f..%.3f lut %d; 0.4 m %.3f..%.3f lut %d; 0.7 m "
					"%.3f..%.3f lut %d; park %.3f..%.3f lut %d\n",
				double(inside.min_exposure), double(inside.max_exposure), inside.lut, double(band.min_exposure),
				double(band.max_exposure), band.lut, double(edge.min_exposure), double(edge.max_exposure), edge.lut,
				double(park.min_exposure), double(park.max_exposure), park.lut);
		CHECK(near(inside.min_exposure, 1.0f));
		CHECK(near(inside.max_exposure, 7.0f));
		CHECK(near(inside.middle_gray, 0.3f));
		CHECK(near(inside.sun_energy, 6.0f));
		CHECK(near(band.max_exposure, 6.2f));
		CHECK(near(band.min_exposure, 0.64f));
		CHECK(near(band.sun_energy, 5.2f));
		CHECK(near(inside.bloom[0], 0.034f));
		CHECK(near(inside.bloom[1], 0.056f));
		CHECK(near(inside.bloom[2], 0.076f));
		CHECK(near(band.bloom[0], 0.0212f));
		CHECK(near(band.bloom[1], 0.0520f));
		CHECK(near(band.bloom[2], 0.0728f));
		CHECK(look_glow(band).on);
		CHECK(look_ao(inside).on);
		CHECK(near(inside.dynamic_ao.hbao_radius, 1.577f));
		CHECK(near(inside.dynamic_ao.hbao_contrast, 0.3f));
		CHECK(near(inside.dynamic_ao.hbao_power, 5.0f));
		CHECK(near(look_ao(inside).footprint, 0.05f));
		// SOURCE: notes R18-EN-clouds TV3 and its checker: park_01's cloud shadows (cloudprojection, 0.4, 10,
		// 200 m) are off inside city_01 and in its band, which take its CloudShadowEnable false and its empty texture.
		const LookCloudPass park_cloud = look_cloud_pass(park, {}, 0.0);
		CHECK(park_cloud.on);
		CHECK(park_cloud.texture == "textures/sky/cloudprojection");
		CHECK(near(park_cloud.coverage_exponent[0], 0.6f));
		CHECK(near(park_cloud.coverage_exponent[1], 10.0f));
		CHECK(near(park_cloud.offset_scale[2], 1.0f / 200.0f));
		CHECK(!look_cloud_pass(inside, {}, 0.0).on);
		CHECK(!look_cloud_pass(edge, {}, 0.0).on);
		CHECK(inside.cloud_shadow.texture.empty());
		// SOURCE: notes R17-VE-sky-clouds TV1: Metro's sun disc is SunSize 0.007 at SunScale 1; no layer is drawn
		// (layer 1 at AlphaMul 0, layer 2 without a texture).
		const LookSkyPass park_sky = look_sky_pass(park);
		CHECK(park_sky.sun);
		CHECK(near(park_sky.sun_size, 0.007f));
		CHECK(park_sky.layers == 0);
		// SOURCE: notes R17-VE-post TV1: park_01's vignette corner is (0.174, 0.177, 0.191); the grain is the global
		// one.
		const LookPost park_post = look_post(park);
		CHECK(park_post.vignette);
		CHECK(near(look_vignette(park_post, 0.0f, 0.0f)[2], 0.191f, 1e-3f));
		CHECK(park_post.grain_texture == "systems/postprocess/filmgrainnoise");
		const std::optional<std::array<uint32_t, 2>> grain = look_texture_size(*env, park_post.grain_texture);
		REQUIRE(grain.has_value());
		std::printf("render.look Metro: global film grain %ux%u\n", (*grain)[0], (*grain)[1]);
		CHECK((*grain)[0] > 0);
		// SOURCE: notes R17-VE-blend R4 c and its checker: the Sky's StaticEnvmapTexture is taken from the last visible
		// VE with a Sky component; park_01's envmap outside city_01, sp_paris's (scale 0.5) inside and fading in.
		std::printf("render.look Metro envmap: park %s x%.2f | inside %s x%.2f | band %s x%.2f | edge %s x%.2f\n",
				park.static_envmap.c_str(), double(park.static_envmap_scale), inside.static_envmap.c_str(),
				double(inside.static_envmap_scale), band.static_envmap.c_str(), double(band.static_envmap_scale),
				edge.static_envmap.c_str(), double(edge.static_envmap_scale));
		CHECK(park.static_envmap == "levels/mp_subway/lighting/mp_subway_envmap_park_01");
		CHECK(near(park.static_envmap_scale, 3.0f));
		CHECK(inside.static_envmap == "levels/sp_paris/lighting/sp_paris_static_envmap");
		CHECK(near(inside.static_envmap_scale, 0.5f));
		CHECK(band.static_envmap == "levels/sp_paris/lighting/sp_paris_static_envmap");
		CHECK(near(band.static_envmap_scale, 1.5f));
		CHECK(edge.static_envmap == "levels/sp_paris/lighting/sp_paris_static_envmap");
		CHECK(near(edge.static_envmap_scale, 2.25f));
		CHECK(near(edge.max_exposure, 5.6f));
		CHECK(near(park.max_exposure, 5.0f));
		CHECK(near(park.min_exposure, 0.1f));
		// SOURCE: notes R18-VE-effectve R8 and its checker: city_01 appends its grading pair at its fractional weight
		// while Brightness, Contrast and Saturation lerp between park_01 and city_01.
		const float band_w = look_area_weight(*city, beside_city(0.4f));
		const float edge_w = look_area_weight(*city, beside_city(0.7f));
		REQUIRE(near(band_w, 0.6f));
		REQUIRE(near(edge_w, 0.3f));
		const LookEnvState band_state = look_state(*env, beside_city(0.4f));
		const LookEnvState edge_state = look_state(*env, beside_city(0.7f));
		REQUIRE(city->state.correction);
		CHECK(band_state.grade_cube == city->state.grade_cube);
		CHECK(edge_state.grade_cube == city->state.grade_cube);
		for (size_t k = 0; k < 3; ++k) {
			CHECK(near(band_state.contrast[k], env->base.contrast[k] * (1.0f - band_w) + city->state.contrast[k] * band_w));
			CHECK(near(band_state.saturation[k],
					env->base.saturation[k] * (1.0f - band_w) + city->state.saturation[k] * band_w));
			CHECK(near(edge_state.contrast[k], env->base.contrast[k] * (1.0f - edge_w) + city->state.contrast[k] * edge_w));
		}
		CHECK(inside.lut != park.lut);
		CHECK(band.lut != inside.lut);
		CHECK(edge.lut != inside.lut);
		CHECK(band.lut != park.lut);
		REQUIRE(size_t(band.lut) < env->luts.size());
		const LookVec3 band_cell{ 15.5f / float(kGradeLutSide), 15.5f / float(kGradeLutSide),
			15.5f / float(kGradeLutSide) };
		const LookVec3 band_graded = look_grade_state(*env, band_state, band_cell);
		const size_t band_at = ((15 * kGradeLutSide + 15) * kGradeLutSide + 15) * 4;
		for (size_t k = 0; k < 3; ++k) {
			const uint8_t byte = env->luts[size_t(band.lut)][band_at + k];
			CHECK(std::abs(int(byte) - int(std::lround(std::clamp(band_graded[k], 0.0f, 1.0f) * 255.0f))) <= 1);
		}
		const LookFrame station = look_frame(*env, subway_02->volume.centre());
		std::printf("render.look Metro subway_02 centre weight %.3f, sun x %.3f\n",
				double(look_area_weight(*subway_02, subway_02->volume.centre())), double(station.sun_energy));
		// SOURCE: notes R18-EN-clouds TV2: inside subway_02 cloud shadows are on again (0.757, 1.5, 500 m, C =
		// 1 - 0.757) with the sun at (0, 0, 0).
		REQUIRE(look_area_weight(*subway_02, subway_02->volume.centre()) == 1.0f);
		const LookCloudPass station_cloud = look_cloud_pass(station, {}, 0.0);
		CHECK(station_cloud.on);
		CHECK(near(station_cloud.coverage_exponent[0], 0.243f));
		CHECK(near(station_cloud.coverage_exponent[1], 1.5f));
		CHECK(near(station_cloud.offset_scale[2], 1.0f / 500.0f));
		CHECK(station.sun_energy == 0.0f);
		const std::optional<size_t> showroom =
				look_logic_index(*env, "levels/frontend/lighting/visualenvironment_frontendcustomize");
		REQUIRE(showroom.has_value());
		const LookEnvState &lve = env->logic[*showroom].state;
		std::printf("render.look environment: %zu logic visual environments; frontendcustomize %s, lut %d\n",
				env->logic.size(), lve.source.c_str(), lve.lut);
		CHECK(lve.light);
		CHECK(!lve.enlighten);
		CHECK(!lve.sky);
		CHECK(!lve.fog);
		CHECK(lve.tonemap);
		CHECK(lve.middle_gray == 0.05f);
		CHECK(lve.correction);
		CHECK(lve.grade_cube == "objects/ui_characterbackdrop/lighting/colorcube_frontend");
		CHECK(lve.lut >= 0);
		CHECK(size_t(lve.lut) < env->luts.size());
		CHECK(env->luts.size() >= 1);
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("render.look: MP_003's dusk has no sun and lights through its Enlighten sky box lobes") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(*install, "MP_003", "TeamDeathMatch0");
		REQUIRE(loaded.ok());
		Result<std::unique_ptr<level::World>> world = level::World::traverse(**loaded);
		REQUIRE(world.ok());
		Result<LookEnvironment> env = read_look_environment((*loaded)->db(), **world);
		REQUIRE(env.ok());
		const LookEnvState &dusk = env->base;
		const LookFrame f = look_frame_of(dusk);
		std::printf("render.look MP_003: base %s; sun x %.2f; sky box sun lobe (%.3f %.3f %.3f) size %.3f, back lobe "
					"(%.3f %.3f %.3f) size %.3f; "
					"exposure %.2f (%.2f..%.2f)\n",
				dusk.source.c_str(), double(f.sun_energy), double(f.sun_lobe.color[0]), double(f.sun_lobe.color[1]),
				double(f.sun_lobe.color[2]), double(f.sun_lobe.size), double(f.back_lobe.color[0]),
				double(f.back_lobe.color[1]), double(f.back_lobe.color[2]), double(f.back_lobe.size),
				double(f.exposure), double(f.min_exposure), double(f.max_exposure));
		CHECK(env->from_data);
		CHECK(env->areas.empty());
		CHECK(dusk.light);
		CHECK(dusk.enlighten);
		CHECK(f.sun_energy == 0.0f);
		CHECK(near(f.sun_lobe.color[0], 0.678f));
		CHECK(near(f.sun_lobe.color[1], 1.331f));
		CHECK(near(f.sun_lobe.color[2], 2.0f));
		CHECK(near(f.sun_lobe.size, 0.5f));
		CHECK(near(f.back_lobe.color[1], 0.247f));
		CHECK(near(f.back_lobe.size, 0.528f));
		CHECK(near(f.sun_lobe.axis[1], -f.sun_direction[1]));
		CHECK(f.exposure > f.min_exposure);
		CHECK(f.exposure < f.max_exposure);
		const LookSkyPass sky = look_sky_pass(f);
		std::printf("render.look MP_003: sun disc %d size %.4f, %u cloud layers (%s x %.3f, %s x %.3f), mask %s\n",
				int(sky.sun), double(sky.sun_size), sky.layers, sky.slots[0].texture.c_str(),
				double(sky.slots[0].alpha_mul), sky.slots[1].texture.c_str(), double(sky.slots[1].alpha_mul),
				sky.mask.c_str());
		for (const std::string &name : { sky.slots[0].texture, sky.slots[1].texture, sky.mask }) {
			Result<res::LoadedTexture> t = res::load_texture((*loaded)->mount(), name);
			REQUIRE_MESSAGE(t.ok(), name);
			std::printf("render.look MP_003: %s format %d, sRGB %d, %ux%u\n", name.c_str(), int(t->texture.format),
					int(t->texture.is_srgb()), t->texture.width, t->texture.height);
		}
		CHECK(sky.sun);
		CHECK(near(sky.sun_size, 0.001f));
		CHECK(sky.layers == 2);
		CHECK(sky.slots[0].texture == "levels/mp_003/sky/sky_07_starlayer_mp003_d");
		CHECK(near(sky.slots[0].alpha_mul, 0.314f));
		CHECK(sky.slots[1].texture == "levels/mp_003/sky/sky_01_cloudlayer_mp003_d");
		CHECK(near(sky.slots[1].alpha_mul, 0.418f));
		CHECK(sky.mask == "levels/mp_003/sky/sky_01_mp03_cloudlayermask_a");
		// SOURCE: notes R17-VE-blend TV5: MP_003's dusk has no DynamicAO component, so AO runs on the defaults.
		CHECK(!dusk.ao);
		CHECK(look_ao(f).on);
		CHECK(near(look_ao(f).contrast, 1.4f));
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	// SOURCE: notes R17-VE-blend R4 c: MP_003 fire screen-intensity ColorCorrection has grading disabled and
	// non-default Brightness/Contrast/Saturation; it keeps the night cube and lerps its floats by weight.
	TEST_CASE("render.look: MP_003's fire screen-intensity ColorCorrection lerps over the night grading cube") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(*install, "MP_003", "TeamDeathMatch0");
		REQUIRE(loaded.ok());
		Result<std::unique_ptr<level::World>> world = level::World::traverse(**loaded);
		REQUIRE(world.ok());
		Result<LookEnvironment> env = read_look_environment((*loaded)->db(), **world);
		REQUIRE(env.ok());
		decode_look_textures((*loaded)->mount(), *env);
		const LookVec3 spawn{ -402.27f, 258.729f, -278.87f };
		const LookFrame quiet = look_frame(*env, spawn);
		std::printf("render.look MP_003 night: base lut %d, quiet lut %d, %zu LUTs, %zu effects\n", env->base.lut,
				quiet.lut, env->luts.size(), env->effects.size());
		CHECK(env->base.lut >= 0);
		CHECK(quiet.lut == env->base.lut);
		const LookEffectEnvironment *fire = nullptr;
		for (const LookEffectEnvironment &e : env->effects) {
			if (fire == nullptr && e.name == "fx/visualenviroments/fire/ve_fire_screenintensity") {
				fire = &e;
			}
		}
		REQUIRE(fire != nullptr);
		REQUIRE(fire->state.correction);
		CHECK(!fire->state.grading_enable);
		CHECK(fire->state.grade_cube.empty());
		CHECK(!near(fire->state.brightness[1], env->base.brightness[1]));
		REQUIRE(fire->state.lut >= 0);
		CHECK(fire->state.lut != env->base.lut);
		const size_t fire_index = size_t(fire - env->effects.data());
		const LookLogicWeight half[] = { { fire_index, 0.5f } };
		const LookEnvState blended = look_state(*env, spawn, {}, {}, half);
		REQUIRE(blended.correction);
		for (size_t k = 0; k < 3; ++k) {
			CHECK(near(blended.brightness[k], 0.5f * (env->base.brightness[k] + fire->state.brightness[k])));
			CHECK(near(blended.contrast[k], 0.5f * (env->base.contrast[k] + fire->state.contrast[k])));
			CHECK(near(blended.saturation[k], 0.5f * (env->base.saturation[k] + fire->state.saturation[k])));
		}
		CHECK(blended.grade_cube.empty());
		REQUIRE(!env->base.grade_pairs.empty());
		REQUIRE(blended.grade_pairs.size() == env->base.grade_pairs.size());
		for (size_t i = 0; i < blended.grade_pairs.size(); ++i) {
			CHECK(blended.grade_pairs[i].cube == env->base.grade_pairs[i].cube);
			CHECK(blended.grade_pairs[i].weight == env->base.grade_pairs[i].weight);
		}
		const LookFrame frame = look_frame(*env, spawn, {}, {}, half);
		std::printf("render.look MP_003 night: fire lut %d over the night cube at half weight: blended lut %d, brightness "
					"%.3f %.3f %.3f, base %.3f %.3f %.3f, fire %.3f %.3f %.3f\n",
				fire->state.lut, frame.lut, double(blended.brightness[0]), double(blended.brightness[1]),
				double(blended.brightness[2]), double(env->base.brightness[0]), double(env->base.brightness[1]),
				double(env->base.brightness[2]), double(fire->state.brightness[0]), double(fire->state.brightness[1]),
				double(fire->state.brightness[2]));
		REQUIRE(frame.lut >= 0);
		REQUIRE(size_t(frame.lut) < env->luts.size());
		CHECK(frame.lut != fire->state.lut);
		const LookVec3 cell{ 15.5f / float(kGradeLutSide), 15.5f / float(kGradeLutSide),
			15.5f / float(kGradeLutSide) };
		const LookVec3 want = look_grade_state(*env, blended, cell);
		const size_t at = ((15 * kGradeLutSide + 15) * kGradeLutSide + 15) * 4;
		for (size_t k = 0; k < 3; ++k) {
			const uint8_t byte = env->luts[size_t(frame.lut)][at + k];
			CHECK(std::abs(int(byte) - int(std::lround(std::clamp(want[k], 0.0f, 1.0f) * 255.0f))) <= 1);
		}
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("render.look: shipped level VE post census holds the default engine settings and AO/Tonemap values") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		std::vector<std::string> superbundles;
		for (const std::string &name : (*install)->superbundle_names()) {
			const std::string lower = to_lower_ascii(name);
			if (lower.rfind("win32/levels/mp_", 0) == 0 || lower.rfind("win32/levels/xp", 0) == 0 ||
					lower.rfind("win32/levels/frontend", 0) == 0 || lower == "win32/globals" ||
					lower == "win32/weapons" || lower == "win32/ui" || lower == "win32/default_settings_win32") {
				superbundles.push_back(name);
			}
		}
		REQUIRE(!superbundles.empty());
		Result<std::unique_ptr<EbxLibrary>> lib = EbxLibrary::open(*install, superbundles);
		REQUIRE(lib.ok());
		// SOURCE: notes R18-VE-ao A1.5 and R17-VE-bloom-ao: GlobalPostProcessSettings and WorldRenderSettings are
		// constructor-only engine defaults with no data instance; level VEs supply only the block values below.
		const std::array<const char *, 11> ao_fields{ "Enable", "SsaoFade", "SsaoRadius", "SsaoMaxDistanceInner",
			"SsaoMaxDistanceOuter", "HbaoRadius", "HbaoAttenuation", "HbaoAngleBias", "HbaoPowerExponent",
			"HbaoContrast", "HbaoMaxFootprintRadius" };
		const std::array<const char *, 6> tm_fields{ "BloomScale", "MiddleGray", "MinExposure", "MaxExposure",
			"ExposureAdjustTime", "TonemapMethod" };
		std::array<std::map<std::string, uint64_t>, 11> ao_hist;
		std::array<std::map<std::string, uint64_t>, 6> tm_hist;
		size_t partitions = 0, ao_instances = 0, tonemap_instances = 0, engine_settings_instances = 0;
		size_t mpxp_partitions = 0, frontend_partitions = 0, mpxp_ao = 0, frontend_ao = 0, mpxp_tm = 0, frontend_tm = 0;
		std::set<std::string> visited;
		std::set<std::string> partition_names;
		std::set<std::string> levels_seen;
		for (size_t sb = 0; sb < (*lib)->superbundle_count(); ++sb) {
			for (const std::string &name : (*lib)->mount(sb).ebx_names()) {
				const std::string lower = to_lower_ascii(name);
				if (lower.rfind("levels/", 0) != 0 || lower.find("/lighting/") == std::string::npos) {
					continue;
				}
				if (!visited.insert(lower).second) {
					continue;
				}
				const EbxPartition *part = (*lib)->partition_by_name(name);
				if (part == nullptr || !part->primary().is_a("VisualEnvironmentBlueprint")) {
					continue;
				}
				++partitions;
				const bool is_frontend = lower.rfind("levels/frontend/", 0) == 0;
				++(is_frontend ? frontend_partitions : mpxp_partitions);
				partition_names.insert(lower);
				const size_t level_end = lower.find('/', lower.find('/', 7) + 1);
				levels_seen.insert(lower.substr(0, level_end));
				for (size_t k = 0; k < part->instance_count(); ++k) {
					const std::optional<EbxInstance> inst = part->instance(k);
					if (!inst) {
						continue;
					}
					if (inst->is_a("GlobalPostProcessSettings") || inst->is_a("WorldRenderSettings")) {
						++engine_settings_instances;
					}
					if (inst->type_name() == "DynamicAOComponentData") {
						++ao_instances;
						++(is_frontend ? frontend_ao : mpxp_ao);
						for (size_t f = 0; f < ao_fields.size(); ++f) {
							const std::optional<EbxValue> v = inst->get(ao_fields[f]);
							std::string key = "<absent>";
							if (const std::optional<bool> b = v ? v->as_bool() : std::nullopt) {
								key = *b ? "true" : "false";
							} else if (const std::optional<float> x = v ? v->as_f32() : std::nullopt) {
								char buf[32];
								std::snprintf(buf, sizeof(buf), "%.4g", double(*x));
								key = buf;
							}
							++ao_hist[f][key];
						}
					} else if (inst->type_name() == "TonemapComponentData") {
						++tonemap_instances;
						++(is_frontend ? frontend_tm : mpxp_tm);
						for (size_t f = 0; f < tm_fields.size(); ++f) {
							const std::optional<EbxValue> v = inst->get(tm_fields[f]);
							std::string key = "<absent>";
							if (const std::optional<std::string_view> e = v ? v->enum_name() : std::nullopt) {
								key = std::string(*e);
							} else if (const std::optional<bf3::core::Vec3> c = v ? v->as_vec3() : std::nullopt) {
								char buf[96];
								std::snprintf(buf, sizeof(buf), "(%.4g,%.4g,%.4g)", double((*c)[0]), double((*c)[1]),
										double((*c)[2]));
								key = buf;
							} else if (const std::optional<float> x = v ? v->as_f32() : std::nullopt) {
								char buf[32];
								std::snprintf(buf, sizeof(buf), "%.4g", double(*x));
								key = buf;
							}
							++tm_hist[f][key];
						}
					}
				}
			}
		}
		std::printf("render.look census: %zu levels, %zu VE partitions (%zu MP/XP, %zu frontend), %zu DynamicAO (%zu "
					"MP/XP, %zu frontend), %zu Tonemap (%zu MP/XP, %zu frontend), %zu engine-settings instances\n",
				levels_seen.size(), partitions, mpxp_partitions, frontend_partitions, ao_instances, mpxp_ao, frontend_ao,
				tonemap_instances, mpxp_tm, frontend_tm, engine_settings_instances);
		for (const std::string &name : partition_names) {
			std::printf("render.look census partition %s\n", name.c_str());
		}
		const auto print_hist = [](const char *p_name, const std::map<std::string, uint64_t> &p_hist) {
			std::string line = std::string(p_name) + ":";
			for (const auto &[value, count] : p_hist) {
				line += " " + value + " x" + std::to_string(count);
			}
			std::printf("render.look census %s\n", line.c_str());
		};
		for (size_t f = 0; f < ao_fields.size(); ++f) {
			print_hist(ao_fields[f], ao_hist[f]);
		}
		for (size_t f = 0; f < tm_fields.size(); ++f) {
			print_hist(tm_fields[f], tm_hist[f]);
		}
		CHECK(partitions == 47);
		CHECK(levels_seen.size() == 30);
		CHECK(mpxp_partitions == 43);
		CHECK(frontend_partitions == 4);
		CHECK(ao_instances == 31);
		CHECK(mpxp_ao == 31);
		CHECK(frontend_ao == 0);
		CHECK(tonemap_instances == 40);
		CHECK(mpxp_tm == 36);
		CHECK(frontend_tm == 4);
		CHECK(engine_settings_instances == 0);
		CHECK(ao_hist[0] == std::map<std::string, uint64_t>{ { "true", 31 } });
		CHECK(ao_hist[1] == std::map<std::string, uint64_t>{ { "1", 31 } });
		CHECK(ao_hist[2] == std::map<std::string, uint64_t>{ { "1", 31 } });
		CHECK(ao_hist[3] == std::map<std::string, uint64_t>{ { "1", 30 }, { "3", 1 } });
		CHECK(ao_hist[4] == std::map<std::string, uint64_t>{ { "1", 30 }, { "6", 1 } });
		CHECK(ao_hist[5] == std::map<std::string, uint64_t>{ { "1", 11 }, { "1.031", 1 }, { "1.25", 7 },
			{ "1.577", 2 }, { "2.439", 1 }, { "5.946", 1 }, { "8", 4 }, { "10", 1 }, { "12", 3 } });
		CHECK(ao_hist[6] == std::map<std::string, uint64_t>{ { "0.5", 7 }, { "0.7", 12 }, { "1", 2 }, { "2", 2 },
			{ "2.02", 7 }, { "3.061", 1 } });
		CHECK(ao_hist[7] == std::map<std::string, uint64_t>{ { "0", 23 }, { "10", 7 }, { "9.408", 1 } });
		CHECK(ao_hist[8] == std::map<std::string, uint64_t>{ { "0.5", 4 }, { "0.6", 1 }, { "1", 24 }, { "5", 2 } });
		CHECK(ao_hist[9] == std::map<std::string, uint64_t>{ { "0.3", 2 }, { "1", 1 }, { "1.3", 7 }, { "1.4", 19 },
			{ "1.5", 1 }, { "1.761", 1 } });
		CHECK(ao_hist[10] == std::map<std::string, uint64_t>{ { "0.1", 31 } });
		CHECK(tm_hist[0].size() == 36);
		CHECK(tm_hist[0]["(0,0,0)"] == 3);
		uint64_t bloom_positive = 0;
		for (const auto &[value, count] : tm_hist[0]) {
			if (!value.empty() && value.front() == '(' && value != "(0,0,0)") {
				bloom_positive += count;
			}
		}
		CHECK(bloom_positive == 37);
		CHECK(tm_hist[1].size() == 20);
		CHECK(tm_hist[2] == std::map<std::string, uint64_t>{ { "0", 3 }, { "0.02", 1 }, { "0.1", 1 }, { "0.2", 3 },
			{ "0.25", 1 }, { "0.4", 1 }, { "0.5", 5 }, { "0.6", 2 }, { "0.75", 5 }, { "0.8", 1 }, { "0.85", 1 },
			{ "0.9", 1 }, { "1", 10 }, { "1.1", 1 }, { "1.2", 1 }, { "1.25", 1 }, { "2", 1 }, { "2.2", 1 } });
		CHECK(tm_hist[3] == std::map<std::string, uint64_t>{ { "1", 2 }, { "1.4", 2 }, { "1.5", 2 }, { "1.6", 1 },
			{ "2", 3 }, { "2.2", 2 }, { "3", 8 }, { "3.2", 1 }, { "4", 5 }, { "4.5", 2 }, { "5", 6 }, { "6", 1 },
			{ "7", 1 }, { "8", 2 }, { "10", 1 }, { "30", 1 } });
		CHECK(tm_hist[4] == std::map<std::string, uint64_t>{ { "0", 1 }, { "0.25", 4 }, { "0.33", 1 }, { "0.4", 3 },
			{ "0.5", 21 }, { "0.6", 7 }, { "0.8", 2 }, { "1", 1 } });
		CHECK(tm_hist[5] == std::map<std::string, uint64_t>{ { "TonemapMethod_Filmic", 3 },
			{ "TonemapMethod_FilmicNeutral", 36 }, { "TonemapMethod_None", 1 } });
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("render.look: the tonemap components' method, key, exposure range and adjust time and the camera "
			  "ViewDistance: MP_007 FilmicNeutral with none (-1), MP_018 Filmic at 20000 m") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		struct Expected {
			const char *level;
			const char *mode;
			LookTonemap method;
			float middle_gray, min_exposure, max_exposure, adjust_time, view_distance, wind_direction, wind_strength;
			std::array<float, 3> translucency;
		};
		// SOURCE: notes R5-VG1 MP_007 test vector: keyColor (4.1, 3.996, 3.788) x TranslucencyAmbient 0.05.
		const Expected expected[] = {
			{ "MP_007", "ConquestSmall0", LookTonemap::FilmicNeutral, 0.12f, 1.1f, 3.0f, 0.8f, 0.0f, 91.485f, 2.0f,
					{ 0.205f, 0.1998f, 0.1894f } },
			{ "MP_018", "TeamDeathMatch0", LookTonemap::Filmic, 0.25f, 1.25f, 3.0f, 0.5f, 20000.0f, 211.258f, 2.0f,
					{ -1.0f, -1.0f, -1.0f } },
		};
		for (const Expected &e : expected) {
			Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(*install, e.level, e.mode);
			REQUIRE(loaded.ok());
			Result<std::unique_ptr<level::World>> world = level::World::traverse(**loaded);
			REQUIRE(world.ok());
			Result<LookEnvironment> env = read_look_environment((*loaded)->db(), **world);
			REQUIRE(env.ok());
			const LookFrame f = look_frame_of(env->base);
			std::printf("render.look %s: tonemap %s, middle grey %.3f, exposure %.2f..%.2f over %.2f s (%s)\n", e.level,
					look_tonemap_name(f.tonemap), double(f.middle_gray), double(f.min_exposure), double(f.max_exposure),
					double(f.exposure_time), env->base.source.c_str());
			std::printf("render.look %s: wind %.3f degrees at %.2f\n", e.level, double(env->base.wind_direction),
					double(env->base.wind_strength));
			CHECK(env->base.wind);
			CHECK(near(env->base.wind_direction, e.wind_direction));
			CHECK(near(env->base.wind_strength, e.wind_strength));
			std::printf("render.look %s: leaf translucency multiplier %.4f %.4f %.4f\n", e.level,
					double(f.translucency[0]), double(f.translucency[1]), double(f.translucency[2]));
			for (size_t c = 0; c < 3 && e.translucency[c] >= 0.0f; ++c) {
				CHECK(near(f.translucency[c], e.translucency[c]));
			}
			CHECK(env->base.tonemap);
			CHECK(f.tonemap == e.method);
			CHECK(near(f.middle_gray, e.middle_gray));
			CHECK(near(f.min_exposure, e.min_exposure));
			CHECK(near(f.max_exposure, e.max_exposure));
			CHECK(near(f.exposure_time, e.adjust_time));
			CHECK(env->base.view == (e.view_distance > 0.0f));
			CHECK(f.view_distance == e.view_distance);
			CHECK(look_view_distance(f, 23786.0f) == (e.view_distance > 0.0f ? e.view_distance : 23786.0f));
			const LookExposure x = look_exposure_of(f);
			CHECK(near(x.adjust_time, e.adjust_time));
		}
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	// SOURCE: notes R17-VE-post P9 and bf3dump types ShaderParamsComponentData: XP4_FD names four RimLight parameters,
	// 186 of its pixel programs declare them as external constants, and none a placed material draws reads one.
	TEST_CASE("render.look: XP4_FD's ShaderParams, the programs that declare them and the drawn ones that read them") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(*install, "XP4_FD", "TeamDeathMatchC0");
		REQUIRE(loaded.ok());
		Result<std::unique_ptr<level::World>> world = level::World::traverse(**loaded);
		REQUIRE(world.ok());
		Result<level::MeshCensus> census = level::mesh_census(**loaded, **world);
		REQUIRE(census.ok());
		Result<LevelScenePlan> plan = plan_level_scene(**loaded, **world, *census);
		REQUIRE(plan.ok());
		const LookEnvState &base = plan->look_environment.base;
		const std::vector<std::string> names = look_shader_param_names(plan->look_environment);
		std::string listed;
		for (const std::string &n : names) {
			listed += " " + n;
		}
		std::printf("render.look XP4_FD: ShaderParams%s\n", listed.c_str());
		CHECK(names.size() == 4);
		const std::optional<std::array<float, 4>> colour = look_shader_param(base, "RimLightColor");
		REQUIRE(colour.has_value());
		CHECK(*colour == std::array<float, 4>{ 2.0f, 2.0f, 2.0f, 2.0f });
		const std::optional<std::array<float, 4>> direction = look_shader_param(base, "RimLightDirection");
		REQUIRE(direction.has_value());
		CHECK(*direction == std::array<float, 4>{ 0.0f, -2.0f, -0.5f, 0.0f });
		size_t lanes = 0, filled = 0, given = 0;
		for (const SceneMaterialPlan &m : plan->materials) {
			if (!m.look || !m.look->graph) {
				continue;
			}
			const std::vector<ProgramConstant> &constants = m.look->graph->translated.constants;
			for (size_t c = 0; c < constants.size() && c < m.look->graph_constants.size(); ++c) {
				for (size_t lane = 0; lane < 4; ++lane) {
					const ProgramConstantLane &l = constants[c].lanes[lane];
					const std::optional<std::array<float, 4>> param =
							l.engine ? std::nullopt : look_shader_param(base, l.value);
					if (!param) {
						continue;
					}
					++lanes;
					if (m.slot.vector(l.value) != nullptr) {
						++given;
						continue;
					}
					filled += m.look->graph_constants[c][lane] == (*param)[l.component] ? 1 : 0;
				}
			}
		}
		std::unique_ptr<LookResolver> resolver = LookResolver::open((*loaded)->mount());
		REQUIRE(resolver != nullptr);
		CHECK(resolver->shader_param_source() == LookShaderParamSource::shared());
		std::map<uint32_t, std::string> shader_names;
		for (const std::string &ebx : (*loaded)->mount().ebx_names()) {
			const std::string lower = to_lower_ascii(ebx);
			shader_names.emplace(ebx_name_hash(lower), lower);
		}
		size_t programs = 0, declaring = 0;
		std::map<std::string, size_t> owners;
		for (const SurfaceShader &shader : resolver->shaders().all()) {
			for (const ShaderSolution &sol : shader.solutions) {
				Result<dxbc::Program> p = sol.pixel_program ? dxbc::parse(*sol.pixel_program)
															: Result<dxbc::Program>(make_error("no pixel program"));
				if (!p) {
					continue;
				}
				++programs;
				std::string found;
				for (const dxbc::ConstantBuffer &cb : p->constant_buffers) {
					for (const dxbc::Variable &v : cb.variables) {
						for (const std::string &n : names) {
							if (found.empty() && iequals_ascii(v.name, "external_" + n)) {
								found = n;
							}
						}
					}
				}
				if (!found.empty()) {
					++declaring;
					const auto named = shader_names.find(shader.name_hash);
					const std::string shader_name = named != shader_names.end() ? named->second : std::string("?");
					++owners[shader_name];
				}
			}
		}
		std::string owner_list;
		for (const auto &[owner, count] : owners) {
			owner_list += " " + owner + " x" + std::to_string(count);
		}
		std::printf(
				"render.look XP4_FD: %zu of %zu pixel programs declare an external ShaderParams constant; %zu drawn "
				"program lanes read one, %zu given by their material, %zu filled from the blend; owning shaders "
				"(%zu):%s\n",
				declaring, programs, lanes, given, filled, owners.size(), owner_list.c_str());
		CHECK(declaring == 186);
		CHECK(lanes == 0);
		CHECK(filled == lanes - given);
		// WHY: the 186 declaring programs belong to the three soldier character root shaders, and soldiers draw
		// through the L1 look shader (look_shader.cpp), not these graph programs, so no drawn lane is filled in game.
		CHECK(owners.size() == 3);
		CHECK(owners["shaders/root/characterroot_xp4"] == 48);
		CHECK(owners["shaders/root/characterroot_skin_xp4"] == 78);
		CHECK(owners["shaders/root/characterroot_lod_xp4"] == 60);
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	// SOURCE: notes R17-VE-blend R1, R3 and its checker: MP_017's ve_mp_017_indoor_fog has Visibility 0 in the data and
	// a logic MathOp feeding it (bf3dump logic), so it stays a live area at 0 instead of being left out.
	TEST_CASE("render.look: MP_017's logic-fed indoor fog stays a live area until logic raises its Visibility") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(*install, "MP_017", "TeamDeathMatch0");
		REQUIRE(loaded.ok());
		Result<std::unique_ptr<level::World>> world = level::World::traverse(**loaded);
		REQUIRE(world.ok());
		Result<LookEnvironment> env = read_look_environment((*loaded)->db(), **world);
		REQUIRE(env.ok());
		const std::vector<size_t> fog = look_logic_areas(*env, "levels/mp_017/lighting/ve_mp_017_indoor_fog");
		REQUIRE(fog.size() == 1);
		const LookArea &a = env->areas[fog[0]];
		std::printf("render.look MP_017: indoor fog area %zu of %zu, logic %d, everywhere %d, visibility %.2f\n",
				fog[0], env->areas.size(), int(a.logic), int(a.everywhere), double(a.visibility));
		CHECK(a.logic);
		CHECK(a.everywhere);
		CHECK(a.visibility == 0.0f);
		CHECK(a.state.fog);
		const LookVec3 at{ 0.0f, 0.0f, 0.0f };
		const LookAreaDrive raised[] = { { fog[0], 1.0f, false } };
		const LookFrame off = look_frame(*env, at);
		const LookFrame on = look_frame(*env, at, {}, raised);
		std::printf("render.look MP_017: middle grey %.3f with the fog at 0, %.3f raised\n", double(off.middle_gray),
				double(on.middle_gray));
		CHECK(near(off.middle_gray, look_frame_of(env->base).middle_gray));
		CHECK(near(on.middle_gray, look_frame_of(a.state).middle_gray));
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	// SOURCE: notes R17-VE-blend R4 c and its checker: the Sky textures are taken from the last visible environment,
	// and XP2_Office's base has none and its ve_office box brings XP1_003's (bf3dump looks).
	TEST_CASE("render.look: XP2_Office's sky textures come from its ve_office box, planned and taken inside it") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		Result<std::unique_ptr<level::LoadedLevel>> loaded =
				level::load_level(*install, "XP2_Office", "TeamDeathMatchC0");
		REQUIRE(loaded.ok());
		Result<std::unique_ptr<level::World>> world = level::World::traverse(**loaded);
		REQUIRE(world.ok());
		Result<level::MeshCensus> census = level::mesh_census(**loaded, **world);
		REQUIRE(census.ok());
		Result<LevelScenePlan> plan = plan_level_scene(**loaded, **world, *census);
		REQUIRE(plan.ok());
		const std::array<std::string, 3> wanted{ "levels/xp1_003/lighting/sky_xp1_003_panorama_d",
			"levels/xp1_003/lighting/sky_xp1_003_panorama_a", "levels/xp1_003/lighting/sky_xp1_003_gradient_d" };
		const LookFrame inside = look_frame(plan->look_environment, { -6.369f, 52.021f, -19.472f });
		const LookFrame outside = look_frame(plan->look_environment, { -150.0f, 260.0f, -800.0f });
		std::printf("render.look XP2_Office: sky inside ve_office %s | %s | %s; outside %s | %s | %s\n",
				inside.sky_textures[0].c_str(), inside.sky_textures[1].c_str(), inside.sky_textures[2].c_str(),
				outside.sky_textures[0].c_str(), outside.sky_textures[1].c_str(), outside.sky_textures[2].c_str());
		CHECK(plan->look_environment.base.panorama.empty());
		for (size_t i = 0; i < wanted.size(); ++i) {
			CHECK(inside.sky_textures[i] == wanted[i]);
			CHECK(outside.sky_textures[i].empty());
			const auto planned = std::find_if(plan->look_textures.begin(), plan->look_textures.end(),
					[&](const std::pair<std::string, int32_t> &p_t) { return p_t.first == wanted[i]; });
			REQUIRE(planned != plan->look_textures.end());
			CHECK(planned->second >= 0);
		}
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE(
			"render.look: MP_007's river water wash draws only through its program and no blend material draws a mask "
			"as its colour") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(*install, "MP_007", "TeamDeathMatchC0");
		REQUIRE(loaded.ok());
		Result<std::unique_ptr<level::World>> world = level::World::traverse(**loaded);
		REQUIRE(world.ok());
		Result<level::MeshCensus> census = level::mesh_census(**loaded, **world);
		REQUIRE(census.ok());
		Result<LevelScenePlan> plan = plan_level_scene(**loaded, **world, *census);
		REQUIRE(plan.ok());

		std::unique_ptr<LookResolver> resolver = LookResolver::open((*loaded)->mount());
		REQUIRE(resolver != nullptr);
		MaterialSlot wash;
		wash.shader = "Levels/MP_007/Props/M_MP007_WaterWash_01";
		const LookMaterial wash_look = resolver->resolve(wash, "levels/mp_007/props/mp007_waterwash_01_mesh");
		std::printf("render.look MP_007 water wash: drawn %d, blend %d, colour %s\n", int(wash_look.drawn),
				int(wash_look.blend), wash_look.color ? wash_look.color->name.c_str() : "-");
		CHECK(wash_look.drawn);
		CHECK(wash_look.graph != nullptr);

		size_t drawn_slots = 0, blend_slots = 0;
		for (const SceneMeshPlan &m : plan->meshes) {
			for (uint32_t s : m.surface_materials) {
				if (s == kSceneUndrawnMaterial) {
					continue;
				}
				REQUIRE(s < plan->materials.size());
				const SceneMaterialPlan &mat = plan->materials[s];
				++drawn_slots;
				CHECK((to_lower_ascii(mat.slot.shader) != "levels/mp_007/props/m_mp007_waterwash_01" ||
						mat.program >= 0));
				if (!mat.blend || mat.glass || mat.albedo < 0) {
					continue;
				}
				++blend_slots;
				const std::string &albedo = plan->textures[size_t(mat.albedo)].name;
				CHECK_MESSAGE(
						!mask_texture(albedo), (mat.slot.shader + " draws the mask " + albedo + " as its colour"));
			}
		}
		std::printf("render.look MP_007 plan: %zu materials, %zu drawn slots, %zu blend slots with an albedo\n",
				plan->materials.size(), drawn_slots, blend_slots);
		CHECK(blend_slots > 0);
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}
}

namespace {

struct GlossExpectation {
	const char *level;
	const char *mode;
	size_t materials;
	size_t gbuffer;
	size_t drawn;
	std::vector<std::pair<std::string, size_t>> residue;
	std::vector<std::pair<std::string, size_t>> outside;
};

std::string engine_texture_residue(uint32_t p_register, const char *p_name) {
	return "no program: texture t" + std::to_string(p_register) + " (texture_" + p_name + ") is not a material texture";
}

}

TEST_SUITE("render-level-gloss") {
	TEST_CASE(
			"render.level_gloss: every MP_007 and MP_Subway level material whose shader writes the G-buffer draws its "
			"program's smoothness and specular lanes, except the named residue") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		// SOURCE: notes R21-EN-forward32 A3, A8 and checker 4, 7: composite Static glass draws the LightProbe forward
		// variant, merging with dynamic probe slots and splitting from the LightMap variant on MP_Subway's levels.
		const std::vector<GlossExpectation> expected = {
			{ "MP_007", "TeamDeathMatchC0", 323, 306, 268,
					{ { "drawn as the character backdrop", 1 }, { engine_texture_residue(1, "diffuseAtlas"), 13 },							{ engine_texture_residue(10, "distanceFieldTexture"), 5 },
							{ engine_texture_residue(4, "distanceFieldTexture"), 3 },
							{ engine_texture_residue(5, "distanceFieldTexture"), 2 },
							{ engine_texture_residue(8, "distanceFieldTexture"), 4 },
							{ engine_texture_residue(9, "distanceFieldTexture"), 10 } },
					{ { "no shader in the database", 2 }, { "no solution writes the G-buffer", 2 },
							{ "transparent shader, lit forward", 13 } } },
			{ "MP_Subway", "TeamDeathMatchC0", 672, 619, 599,					{ { "drawn as the character backdrop", 1 },
							{ "lanes refused: vertex input v2.x reads usage 4 lane 0", 1 },
							{ engine_texture_residue(10, "distanceFieldTexture"), 2 },
							{ engine_texture_residue(4, "distanceFieldTexture"), 10 },
							{ engine_texture_residue(9, "distanceFieldTexture"), 3 },
							{ "no program: vertex input v5.x reads usage 0 lane 0", 1 },
							{ "one colour texture, no lanes", 2 } },
					{ { "no shader in the database", 9 }, { "no solution writes the G-buffer", 1 },
							{ "transparent shader, lit forward", 43 } } },
		};
		for (const GlossExpectation &e : expected) {
			Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(*install, e.level, e.mode);
			REQUIRE(loaded.ok());
			Result<std::unique_ptr<level::World>> world = level::World::traverse(**loaded);
			REQUIRE(world.ok());
			Result<level::MeshCensus> census = level::mesh_census(**loaded, **world);
			REQUIRE(census.ok());
			Result<LevelScenePlan> plan = plan_level_scene(**loaded, **world, *census);
			REQUIRE(plan.ok());
			const LevelGlossCensus gloss = level_gloss_census(*plan);
			std::printf("render.level_gloss %s %s: %zu of %zu G-buffer materials draw their lanes, of %zu\n", e.level,
					e.mode, gloss.drawn, gloss.gbuffer, gloss.materials);
			for (const auto &[why, count] : gloss.residue) {
				std::printf("render.level_gloss %s residue %zu: %s\n", e.level, count, why.c_str());
			}
			CHECK(gloss.materials == e.materials);
			CHECK(gloss.gbuffer == e.gbuffer);
			CHECK(gloss.drawn == e.drawn);
			std::map<std::string, size_t> want;
			for (const auto &[why, count] : e.residue) {
				want[why] = count;
			}
			CHECK(gloss.residue == want);
			std::map<std::string, size_t> want_outside;
			for (const auto &[why, count] : e.outside) {
				want_outside[why] = count;
			}
			for (const auto &[why, count] : gloss.outside) {
				std::printf("render.level_gloss %s outside the G-buffer %zu: %s\n", e.level, count, why.c_str());
			}
			CHECK(gloss.outside == want_outside);
		}
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	// SOURCE: notes R17-VE-post P6, TV5 and their checker: MP_001's lens rain is a placed polygon area at Visibility 1
	// (logic 1), XP3_Alborz's snow a placed polygon area (logic 0), XP3_Desert's drops a logic VE placed by 21 prefabs.
	TEST_CASE("render.look: the ScreenEffect VEs, their placed area or logic selection, and translated screen-pass programs") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		struct Case {
			const char *level;
			const char *mode;
			const char *ve;
			const char *shader;
			bool logic;
		};
		const Case cases[] = {
			{ "MP_001", "TeamDeathMatch0", "levels/mp_001/lighting/ve_mp_001_lensrain_01",
				"levels/mp_001/lighting/ve_mp001_screenraindrops_01", false },
			{ "XP3_Alborz", "TeamDeathMatchC0", "levels/mp_whitepeak/lighting/ve_mp_andrew_02_screensnow",
				"levels/mp_whitepeak/lighting/screensnow", false },
			{ "XP3_Desert", "TeamDeathMatchC0", "levels/xp3_desert/lighting/ve_lenswaterdrops",
				"levels/xp3_desert/lighting/ve_lenswaterdrops_shader", true },
		};
		for (const Case &c : cases) {
			Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(*install, c.level, c.mode);
			REQUIRE(loaded.ok());
			Result<std::unique_ptr<level::World>> world = level::World::traverse(**loaded);
			REQUIRE(world.ok());
			Result<LookEnvironment> env = read_look_environment((*loaded)->db(), **world);
			REQUIRE(env.ok());
			Result<level::MeshCensus> census = level::mesh_census(**loaded, **world);
			REQUIRE(census.ok());
			Result<LevelScenePlan> plan = plan_level_scene(**loaded, **world, *census);
			REQUIRE(plan.ok());
			const ScreenEffectProgram *program = nullptr;
			for (const ScreenEffectProgram &p : plan->screen_effects) {
				if (p.shader == c.shader) {
					program = &p;
				}
			}
			REQUIRE(program != nullptr);
			const LookEnvState *state = nullptr;
			LookFrame frame;
			LookScreenPass pass;
			if (c.logic) {
				const std::optional<size_t> logic_at = look_logic_index(*env, c.ve);
				REQUIRE_MESSAGE(logic_at.has_value(), c.ve);
				const LookLogicEnvironment &logic = env->logic[*logic_at];
				state = &logic.state;
				std::printf("render.look %s: ScreenEffect logic VE %s priority %lld shader %s, width %.2f "
							"opacities %.2f/%.2f angle %.1f\n",
						c.level, logic.name.c_str(), (long long)logic.priority, logic.state.screen_effect.shader.c_str(),
						double(logic.state.screen_effect.frame_width), double(logic.state.screen_effect.outer_opacity),
						double(logic.state.screen_effect.inner_opacity), double(logic.state.screen_effect.angle));
				CHECK(!look_screen_effect(look_frame(*env, { 0, 0, 0 })).on);
				const LookLogicWeight live[] = { { *logic_at, 1.0f } };
				frame = look_frame(*env, { 0, 0, 0 }, live);
				pass = look_screen_effect(frame);
				CHECK(near(pass.visibility, 1.0f));
			} else {
				size_t index = env->areas.size();
				for (size_t i = 0; i < env->areas.size(); ++i) {
					if (env->areas[i].name == c.ve) {
						index = i;
					}
				}
				REQUIRE_MESSAGE(index != env->areas.size(), c.ve);
				const LookArea &area = env->areas[index];
				const LookVec3 at = area.everywhere ? LookVec3{ 0, 0, 0 } : area.volume.centre();
				state = &area.state;
				std::printf("render.look %s: ScreenEffect VE %s priority %lld logic %d %s, width %.2f "
							"opacities %.2f/%.2f angle %.1f weight %.2f, shader %s\n",
						c.level, area.name.c_str(), (long long)area.priority, int(area.logic),
						area.volume.kind == bf3::core::level::AreaVolume::Kind::Box ? "box" : "polygon",
						double(area.state.screen_effect.frame_width), double(area.state.screen_effect.outer_opacity),
						double(area.state.screen_effect.inner_opacity), double(area.state.screen_effect.angle),
						double(look_area_weight(area, at)), area.state.screen_effect.shader.c_str());
				CHECK(look_area_weight(area, at) > 0.99f);
				frame = look_frame(*env, at);
				pass = look_screen_effect(frame);
				if (area.logic) {
					const LookAreaDrive excluded[] = { { index, std::nullopt, true } };
					CHECK(!look_screen_effect(look_frame(*env, at, {}, excluded)).on);
				}
			}
			REQUIRE(state != nullptr);
			CHECK(state->screen);
			CHECK(state->screen_effect.shader == c.shader);
			CHECK(state->screen_effect.frame_type == 0);
			CHECK(near(state->screen_effect.frame_width, 1.0f));
			CHECK(near(state->screen_effect.outer_opacity, 1.0f));
			CHECK(near(state->screen_effect.inner_opacity, 1.0f));
			CHECK(pass.on);
			CHECK(pass.shader == c.shader);
			CHECK(pass.frame_type == 0);
			CHECK(pass.quarter_turns == 0);
			CHECK(look_screen_effect_quads(pass).size() == 8);
			std::string externals;
			bool visibility = false;
			for (const ScreenEffectExternalValue &e : program->externals) {
				externals += " " + e.name + "(" + std::to_string(int(e.kind)) + ")";
				visibility = visibility || e.kind == ScreenEffectExternal::Visibility;
			}
			std::string textures;
			for (const ScreenEffectTexture &t : program->textures) {
				textures += " " + std::to_string(t.slot) + ":" + t.name + (t.srgb ? "*" : "");
				const auto planned = std::find_if(plan->look_textures.begin(), plan->look_textures.end(),
						[&](const std::pair<std::string, int32_t> &p_t) { return p_t.first == t.name; });
				const bool found = planned != plan->look_textures.end();
				CHECK(found);
				CHECK(found ? planned->second >= 0 : false);
			}
			std::printf("render.look %s screen effect %s: %zu bytes, blend byte %u, externals:%s, textures:%s, "
						"views %u, slots %u/%u\n",
					c.level, program->shader.c_str(), program->code.size(), unsigned(program->blend),
					externals.c_str(), textures.c_str(), program->view_regs, program->external_slot, program->view_slot);
			CHECK(program->code.find("shader_type canvas_item;") != std::string::npos);
			CHECK(program->code.find("void vertex()") != std::string::npos);
			CHECK(program->code.find("void fragment()") != std::string::npos);
			CHECK(program->code.find("COLOR = o0;") != std::string::npos);
			CHECK(program->code.find("cb1[") == std::string::npos);
			CHECK(program->code.find("cb2[") == std::string::npos);
			CHECK(program->code.find("cb2_1") != std::string::npos);
			CHECK(program->code.find("VERTEX = vec2((o0.x * 0.5 + 0.5) * screen_px.x") != std::string::npos);
			CHECK(!program->textures.empty());
			CHECK(program->external_regs >= 1);
			CHECK(program->view_regs > 1);
			CHECK(std::any_of(program->externals.begin(), program->externals.end(),
					[](const ScreenEffectExternalValue &e) { return e.kind == ScreenEffectExternal::ViewDirection; }));
		}
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}


	// SOURCE: notes R18-EN-skyenvmap E3.1-E3.3, R19-EN-lm-bind Q4 and checkers: the forward water program samples the
	// linear runtime sky envmap global and its inverse 8-bit scale; the static envmap is composited into that cube.
	TEST_CASE("render.look: Metro's water samples the runtime sky envmap through the shared global") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(*install, "MP_Subway", "TeamDeathMatch0");
		REQUIRE(loaded.ok());
		Result<std::unique_ptr<level::World>> world = level::World::traverse(**loaded);
		REQUIRE(world.ok());
		Result<level::MeshCensus> census = level::mesh_census(**loaded, **world);
		REQUIRE(census.ok());
		Result<LevelScenePlan> plan = plan_level_scene(**loaded, **world, *census);
		REQUIRE(plan.ok());
		REQUIRE(!plan->terrains.empty());
		REQUIRE(!plan->terrains[0].water.empty());
		const SceneWaterShader &water = plan->terrains[0].water.front();
		Result<TerrainMaterial> material = terrain_water_material(water, plan->look_environment.base, { 16000.0f, 16000.0f, 0.0f, 0.0f });
		REQUIRE_MESSAGE(material.ok(), (material.ok() ? std::string() : material.error().message));
		const std::string envmap_decl = "global uniform samplerCube bf3_sky_envmap : filter_linear_mipmap;";
		std::printf("render.look Metro water: shader %s, %zu bytes of code, global envmap %d, linear hint %d, "
					"global scale %d\n",
				water.shader.c_str(), material->code.size(),
				int(material->code.find("global uniform samplerCube bf3_sky_envmap") != std::string::npos),
				int(material->code.find(envmap_decl) != std::string::npos),
				int(material->code.find("global uniform float bf3_sky_envmap_scale") != std::string::npos));
		CHECK(material->code.find(envmap_decl) != std::string::npos);
		CHECK(material->code.find("global uniform samplerCube bf3_sky_envmap : source_color") == std::string::npos);
		CHECK(material->code.find("global uniform float bf3_sky_envmap_scale") != std::string::npos);
		for (const TerrainTextureBinding &b : material->textures) {
			CHECK(!b.global);
		}
		// SOURCE: notes R19-EN-lm-bind Q4/T4 and checker: Metro's env_02_256_d / _atifix custom envmaps are DXT5
		// flags 3 (header sRGB with an sRGB twin), so the constant-handle binder's view[1] decodes their RGB.
		std::set<std::string> custom_names;
		const auto collect_custom = [&](const LookEnvState &p_s) {
			if (!p_s.custom_envmap.empty()) {
				custom_names.insert(p_s.custom_envmap);
			}
		};
		collect_custom(plan->look_environment.base);
		for (const LookArea &a : plan->look_environment.areas) {
			collect_custom(a.state);
		}
		for (const LookLogicEnvironment &l : plan->look_environment.logic) {
			collect_custom(l.state);
		}
		for (const LookEffectEnvironment &e : plan->look_environment.effects) {
			collect_custom(e.state);
		}
		size_t metro_customs = 0;
		for (const std::string &name : custom_names) {
			Result<res::LoadedTexture> cube = res::load_texture((*loaded)->mount(), name);
			REQUIRE_MESSAGE(cube.ok(), name);
			CHECK(cube->texture.kind == res::TextureKind::Cube);
			const bool expected = res::texture_srgb_view(cube->texture);
			const auto flag = plan->look_texture_srgb.find(name);
			REQUIRE_MESSAGE(flag != plan->look_texture_srgb.end(), name);
			CHECK(flag->second == expected);
			if (name.find("env_02_256_d") != std::string::npos) {
				++metro_customs;
				CHECK(cube->texture.format == res::TextureFormat::Dxt5);
				CHECK((cube->texture.flags & res::DxTexture::kFlagSrgb) != 0);
				CHECK(expected);
				Result<PreparedTexture> prepared = prepare_cube_texture(*cube, TextureRole::Color);
				REQUIRE_MESSAGE(prepared.ok(), name);
				CHECK(prepared->stored_levels == 9);
				CHECK(prepared->levels == 9);
			}
		}
		std::printf("render.look Metro custom envmaps: %zu states, %zu env_02_256_d cubes\n", custom_names.size(),
				metro_customs);
		CHECK(metro_customs > 0);
		for (const char *want : { "levels/mp_subway/lighting/mp_subway_envmap_park_01",
				 "levels/sp_paris/lighting/sp_paris_static_envmap" }) {
			const auto found = std::find_if(plan->look_textures.begin(), plan->look_textures.end(),
					[&](const std::pair<std::string, int32_t> &p_t) { return p_t.first == want; });
			REQUIRE_MESSAGE(found != plan->look_textures.end(), want);
			CHECK(found->second >= 0);
		}
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	// SOURCE: notes R17-VE-blend R1 and its checker: VisualEnvironmentEffectEntityData in an EffectBlueprint spawns a
	// VE keyed Priority + 10,000,000 at visibility 0, raised by every live instance of the effect the world holds.
	TEST_CASE("render.look: every effect blueprint's VE is planned and a FxTriggers-started effect's VE blends") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		const std::shared_ptr<const Install> opened = *install;
		Result<std::unique_ptr<EbxLibrary>> library =
				EbxLibrary::open(opened, expand_superbundles(*opened, "@all-mp"));
		REQUIRE(library.ok());
		const EbxLibrary::LoadReport load = (*library)->load_all();
		std::printf("render.look effect VEs: @all-mp loaded %zu partitions (%zu failed, %zu parsed)\n", load.partitions,
				load.failed, load.parsed);
		size_t effect_blueprints = 0, carrying = 0, entities = 0, unresolved = 0;
		std::map<std::string, size_t> targets;
		std::vector<std::string> carrying_effects;
		for (const EbxLibrary::Entry &entry : (*library)->entries()) {
			if (entry.partition == nullptr) {
				continue;
			}
			const EbxPartition &partition = *entry.partition;
			if (!partition.primary().is_a("EffectBlueprint")) {
				continue;
			}
			++effect_blueprints;
			const std::vector<EbxInstance> ves = partition.instances_of("VisualEnvironmentEffectEntityData");
			if (ves.empty()) {
				continue;
			}
			++carrying;
			carrying_effects.emplace_back(entry.name);
			entities += ves.size();
			for (const EbxInstance &entity : ves) {
				const std::optional<EbxInstance> blueprint = (*library)->follow(entity.data(), "VisualEnvironment");
				const std::optional<EbxInstance> ve = blueprint ? (*library)->follow(blueprint->data(), "Object") : std::nullopt;
				if (!blueprint || !ve) {
					++unresolved;
					continue;
				}
				const std::optional<std::string_view> name = (*library)->name_of(blueprint->partition().guid());
				++targets[name ? std::string(*name) : std::string("?")];
			}
		}
		std::string listed, effects_listed;
		for (const auto &[name, count] : targets) {
			listed += " " + name + " x" + std::to_string(count);
		}
		for (const std::string &name : carrying_effects) {
			if (name.find("levelspecific") != std::string::npos) {
				effects_listed += " " + name;
			}
		}
		std::printf("render.look effect VEs: %zu effect blueprints, %zu carry a VisualEnvironmentEffectEntityData "
					"(%zu entities, %zu unresolved), %zu VE blueprints:%s; level-specific effects:%s\n",
				effect_blueprints, carrying, entities, unresolved, targets.size(), listed.c_str(),
				effects_listed.c_str());
		CHECK(effect_blueprints > carrying);
		CHECK(carrying == 70);
		CHECK(entities == 88);
		CHECK(unresolved == 0);
		CHECK(targets["fx/visualenviroments/fire/ve_fire_screenintensity"] == 20);
		CHECK(targets["fx/visualenviroments/explosion/ve_exp_blast_bright_m"] == 30);
		for (const char *effect : { "fx/ambient/levelspecific/mp_011/fx_amb_mp11_fire_l",
				 "fx/ambient/levelspecific/mp_013/fx_amb_mp_013_parachute_venv",
				 "fx/ambient/levelspecific/mp_07/fx_amb_mp_07_missile_groundhit",
				 "fx/dlc/xp2/ambient/levelspecific/mp_skybar/fx_dlc_amb_mpskybar_elevator_smoke" }) {
			CHECK(std::find(carrying_effects.begin(), carrying_effects.end(), effect) != carrying_effects.end());
		}

		Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(*install, "MP_011", "TeamDeathMatchC0");
		REQUIRE(loaded.ok());
		Result<std::unique_ptr<level::World>> world = level::World::traverse(**loaded);
		REQUIRE(world.ok());
		size_t level_blueprints = 0, level_carrying = 0, level_entities = 0;
		const EbxDb &level_db = (*loaded)->db();
		for (size_t i = 0; i < level_db.size(); ++i) {
			const EbxPartition &partition = level_db.partition_at(i);
			if (!partition.primary().is_a("EffectBlueprint")) {
				continue;
			}
			++level_blueprints;
			const std::vector<EbxInstance> ves = partition.instances_of("VisualEnvironmentEffectEntityData");
			if (!ves.empty()) {
				++level_carrying;
				level_entities += ves.size();
			}
		}
		std::printf("render.look MP_011: the loaded level database holds %zu effect blueprints, %zu carry a "
					"VisualEnvironmentEffectEntityData (%zu entities)\n",
				level_blueprints, level_carrying, level_entities);
		Result<LookEnvironment> env = read_look_environment(level_db, **world);
		REQUIRE(env.ok());
		std::set<std::string> effect_sources;
		std::string effects, runtime_listed;
		size_t runtime_sources = 0, wreck_like = 0;
		for (const LookEffectEnvironment &e : env->effects) {
			effects += " " + e.name + "<-" + e.source + " key " + std::to_string(e.priority);
			effect_sources.insert(e.source);
			if (e.source.find("levelspecific") == std::string::npos) {
				++runtime_sources;
				if (runtime_listed.size() < 600) {
					runtime_listed += " " + e.source + "->" + e.name;
				}
				if (e.source.find("wreck") != std::string::npos || e.source.find("vehicle") != std::string::npos) {
					++wreck_like;
				}
			}
			CHECK(e.priority >= kLogicEnvironmentKey);
			CHECK(!e.state.source.empty());
		}
		std::printf("render.look MP_011: %zu effect-spawned VE entries from %zu effect blueprints (%zu runtime "
					"entries, %zu wreck/vehicle entries):%s\n",
				env->effects.size(), effect_sources.size(), runtime_sources, wreck_like, effects.c_str());
		std::printf("render.look MP_011 runtime effect VEs:%s\n", runtime_listed.c_str());
		CHECK(level_carrying > 0);
		CHECK(level_carrying < carrying);
		CHECK(effect_sources.size() == level_carrying);
		CHECK(env->effects.size() == level_entities);
		CHECK(wreck_like > 0);
		for (const char *source : { "fx/impacts/sand/fx_impact_sand_01_l", "fx/weapons/gadgets/c4/fx_c4_02_new",
					 "fx/weapons/gadgets/fx_claymore_02new", "fx/weapons/gadgets/repairtool/fx_repairtool_repairglow",
					 "fx/vehicles/vehiclesdestruction/fx_vdest_armored",
					 "fx/vehicles/damagestates/wreck/tank/fx_vehicledestruction_wreck_tank_01_fire_m_01" }) {
			const std::vector<size_t> matching = look_effect_environments(*env, source);
			CHECK_MESSAGE(!matching.empty(), source);
			if (std::string_view(source) == "fx/impacts/sand/fx_impact_sand_01_l") {
				CHECK(matching.size() == 2);
				std::set<std::string> names;
				for (const size_t index : matching) {
					names.insert(env->effects[index].name);
				}
				CHECK(names.contains("fx/visualenviroments/explosion/ve_exp_blast_bright_m"));
				CHECK(names.contains("fx/visualenviroments/explosion/ve_blackout_01"));
			}
		}
		const std::vector<size_t> fires = look_effect_environments(*env, "fx/ambient/levelspecific/mp_011/fx_amb_mp11_fire_l");
		CHECK(!fires.empty());
		CHECK(look_frame(*env, { 0, 0, 0 }).middle_gray == look_frame_of(env->base).middle_gray);
		fx::EffectLibrary::Sources fx_sources;
		fx_sources.fx.db = &(*loaded)->db();
		fx::EffectLibrary fx_library(fx_sources);
		auto fire_table = std::make_shared<fx::FireEffectTable>();
		fx::WeaponFireEffects impact_book;
		impact_book.detonation = "fx/impacts/sand/fx_impact_sand_01_l";
		fire_table->defs.push_back(impact_book);
		fx::FxWorld fx_world;
		fx::FxTriggerConfig trigger_config;
		trigger_config.match_seed = 0x5eed;
		fx::FxTriggers trigger(fx_world, fx_library, fire_table, trigger_config);
		present::PresentEvent detonation;
		detonation.kind = present::PresentKind::Detonation;
		detonation.timeline = present::PresentTimeline::Immediate;
		detonation.slot = 1;
		detonation.id = 11;
		detonation.def = 0;
		detonation.dir[1] = 1.0f;
		present::PresentClock trigger_clock;
		const fx::FxView trigger_view{ { 0, 2, 0 }, { 0, 0, 1 } };
		trigger.on_events(std::span<const present::PresentEvent>(&detonation, 1), trigger_clock, trigger_view);
		REQUIRE(trigger.stats().detonations == 1);
		const std::map<std::string, uint32_t> active = fx_world.active_effect_blueprints();
		uint32_t launched = 0;
		for (const auto &[source, count] : active) {
			if (iequals_ascii(source, impact_book.detonation)) {
				launched += count;
			}
		}
		CHECK(launched == 1);
		fx_world.step(0.1f, trigger_view);
		const auto weights_from = [&](const std::vector<fx::EffectEnvironmentVisibility> &p_list) {
			std::vector<LookLogicWeight> out;
			for (size_t index = 0; index < env->effects.size(); ++index) {
				const LookEffectEnvironment &e = env->effects[index];
				if (!iequals_ascii(e.source, impact_book.detonation)) {
					continue;
				}
				float w = 0.0f;
				for (const fx::EffectEnvironmentVisibility &v : p_list) {
					if (iequals_ascii(v.source, e.source) && iequals_ascii(v.environment, e.name)) {
						w = std::max(w, v.visibility);
					}
				}
				if (w > 1e-6f) {
					out.push_back(LookLogicWeight{ index, w });
				}
			}
			return out;
		};
		const fx::FxView near_ve_view{ { 0, 0, 4 }, { 0, 0, -1 } };
		const std::vector<LookLogicWeight> live = weights_from(fx_world.active_effect_environments(near_ve_view));
		REQUIRE(live.size() == 2);
		float live_weight = 0.0f;
		for (const LookLogicWeight &l : live) {
			CHECK(l.weight > 0.0f);
			CHECK(l.weight < 1.0f);
			live_weight = std::max(live_weight, l.weight);
		}
		const LookEnvState quiet = look_state(*env, { 0, 0, 0 });
		const LookEnvState live_state = look_state(*env, { 0, 0, 0 }, {}, {}, live);
		const LookFrame quiet_frame = look_frame_of(quiet);
		const LookFrame blended_frame = look_frame_of(live_state);
		const fx::FxView far_ve_view{ { 0, 0, 100 }, { 0, 0, -1 } };
		const std::vector<LookLogicWeight> far = weights_from(fx_world.active_effect_environments(far_ve_view));
		CHECK(far.empty());
		const LookEnvState far_state = look_state(*env, { 0, 0, 0 }, {}, {}, far);
		CHECK(near(far_state.brightness[0], quiet.brightness[0]));
		CHECK(near(far_state.post.vignette_opacity, quiet.post.vignette_opacity));
		fx_world.step(1.2f, near_ve_view);
		const std::vector<LookLogicWeight> expired = weights_from(fx_world.active_effect_environments(near_ve_view));
		CHECK(expired.empty());
		std::printf("render.look MP_011 FxTriggers impact VE: %s, %zu effect environments (max weight %.3f); baseline "
					"brightness %.3f %.3f %.3f vignette %.3f; live brightness %.3f %.3f %.3f vignette %.3f; far %zu, expired %zu\n",
				impact_book.detonation.c_str(), live.size(), double(live_weight), double(quiet.brightness[0]),
				double(quiet.brightness[1]), double(quiet.brightness[2]), double(quiet.post.vignette_opacity),
				double(live_state.brightness[0]), double(live_state.brightness[1]), double(live_state.brightness[2]),
				double(live_state.post.vignette_opacity), far.size(), expired.size());
		const bool state_moved = !near(quiet.brightness[0], live_state.brightness[0]) ||
				!near(quiet.post.vignette_opacity, live_state.post.vignette_opacity);
		const bool frame_moved = !near(quiet_frame.post.vignette_opacity, blended_frame.post.vignette_opacity) ||
				!near(quiet_frame.post.vignette_scale[0], blended_frame.post.vignette_scale[0]) ||
				!near(quiet_frame.post.vignette_scale[1], blended_frame.post.vignette_scale[1]);
		CHECK(state_moved);
		CHECK(frame_moved);
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}
	TEST_CASE("render.level_gloss: MP_007's and MP_Subway's double-sided vegetation G-buffer programs light the "
			  "vertex normal on both faces, as their pixel programs write it without the face") {
		InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const InstallSnapshot before = reader.snapshot();
		Result<std::shared_ptr<Install>> install = Install::open(reader);
		REQUIRE(install.ok());
		const std::string_view vegetation = "objects/vegetation/shaders/vegetation";
		const std::string_view leaves = "objects/vegetation/shaders/vegetationtranslucentvertexpreset";
		const std::string_view face_blind = "void fragment() {\n\tNORMAL = FRONT_FACING ? NORMAL : -NORMAL;\n";
		for (const char *level_name : { "MP_007", "MP_Subway" }) {
			Result<std::unique_ptr<level::LoadedLevel>> loaded =
					level::load_level(*install, level_name, "TeamDeathMatchC0");
			REQUIRE(loaded.ok());
			Result<std::unique_ptr<level::World>> world = level::World::traverse(**loaded);
			REQUIRE(world.ok());
			Result<level::MeshCensus> census = level::mesh_census(**loaded, **world);
			REQUIRE(census.ok());
			Result<LevelScenePlan> plan = plan_level_scene(**loaded, **world, *census);
			REQUIRE(plan.ok());
			size_t double_sided = 0, unflipped = 0, leaf_materials = 0;
			for (const SceneMaterialPlan &mat : plan->materials) {
				const std::string shader = to_lower_ascii(mat.slot.shader);
				if (shader.rfind(vegetation, 0) != 0 || mat.program < 0) {
					continue;
				}
				REQUIRE(size_t(mat.program) < plan->programs.size());
				const std::string &code = plan->programs[size_t(mat.program)]->translated.code;
				if (code.find("cull_disabled") == std::string::npos ||
						code.find("void light() {") == std::string::npos) {
					continue;
				}
				++double_sided;
				leaf_materials += shader == leaves ? 1 : 0;
				const bool one_normal = code.find(face_blind) != std::string::npos;
				unflipped += one_normal ? 1 : 0;
				CHECK_MESSAGE(one_normal, (shader + " flips its normal on the back face"));
			}
			std::printf("render.level_gloss %s: %zu double-sided lit vegetation materials (%zu leaf), %zu light one "
						"normal on both faces\n",
					level_name, double_sided, leaf_materials, unflipped);
			CHECK(leaf_materials > 0);
			CHECK(unflipped == double_sided);
		}
		const SnapshotDiff diff = diff_snapshots(before, reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}
}
