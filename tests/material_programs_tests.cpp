#include <doctest/doctest.h>

#include "bf3/core/ebx.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/install_snapshot.h"
#include "bf3/core/level/census.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/world.h"
#include "bf3/core/res/dx_texture.h"
#include "bf3/core/res/res_loader.h"
#include "bf3/core/thread_pool.h"
#include "bf3/core/ui/hud_icons.h"
#include "bf3/core/util/text.h"
#include "bf3/render/dxbc.h"
#include "bf3/render/emitter_light.h"
#include "bf3/render/level_scene.h"
#include "bf3/render/light_pass.h"
#include "bf3/render/light_probe.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/look_materials.h"
#include "bf3/render/look_shader.h"
#include "bf3/render/mesh_cache.h"
#include "bf3/render/shader_database.h"
#include "bf3/render/shader_translate.h"
#include "bf3/render/surface_light.h"
#include "bf3/render/sky_visibility.h"
#include "bf3/render/texture_prep.h"
#include "bf3/render/water.h"
#include "dxbc_test_support.h"
#include "test_support.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace bf3::render;
using namespace dxbct;

namespace {

std::vector<uint8_t> layer_pixel_program() {
	return container({ { "RDEF",
							   rdef({ { "texture_Texture2", 2, 1 }, { "texture_Texture3", 2, 2 },
											{ "texture_Texture6", 2, 3 }, { "externalConstants", 0, 1 } },
									   "externalConstants", { { "external_Brightness", 0 } }) },
			{ "ISGN",
					signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0x7 },
							{ "TEXCOORD", 1, 0, 2, 0x3 } }) },
			{ "OSGN", signature({ { "SV_Target", 0, 0, 0, 0xF }, { "SV_Target", 1, 0, 1, 0xF } }) },
			{ "SHDR",
					code_chunk(0, 3,
							{ ins(69,
									  { dst(kTemp, 0, 0x7), src(kInput, 2, swz(0, 1, 0, 0)), src(kResource, 1),
											  sampler(0) }),
									ins(56, { dst(kTemp, 1, 0x3), src(kInput, 2, swz(0, 1, 0, 0)), imm(8, 8, 0, 0) }),
									ins(69,
											{ dst(kTemp, 2, 0x7), src(kTemp, 1, swz(0, 1, 0, 0)), src(kResource, 2),
													sampler(0) }),
									ins(69,
											{ dst(kTemp, 1, 0x7), src(kTemp, 1, swz(0, 1, 0, 0)), src(kResource, 3),
													sampler(0) }),
									ins(0,
											{ dst(kTemp, 1, 0x7), src(kTemp, 1),
													[] {
														std::vector<uint32_t> n = src(kTemp, 2);
														n[0] |= 1u << 31;
														n.insert(n.begin() + 1, 1u | 1u << 6);
														return n;
													}() }),
									ins(50,
											{ dst(kTemp, 1, 0x7), src(kTemp, 0, swz(1, 1, 1, 1)), src(kTemp, 1),
													src(kTemp, 2) }),
									ins(56, { dst(kTemp, 1, 0x7), src(kTemp, 1), src(kTemp, 0, swz(0, 0, 0, 0)) }),
									ins(56, { dst(kTemp, 1, 0x7), src(kTemp, 1), cb(1, 0, swz(0, 0, 0, 0)) }),
									ins(75, { dst(kOutput, 1, 0x7), src(kTemp, 1) }),
									ins(54, { dst(kOutput, 0, 0xF), src(kInput, 1) }) }) } });
}

std::vector<uint32_t> null_operand() {
	return { 2u | (13u << 12) | (0xFu << 4) };
}

std::vector<uint8_t> sincos_pixel_program(bool p_cos_dest) {
	return container({ { "RDEF", rdef({ { "viewConstants", 0, 0 } }, "viewConstants", { { "time", 0, 4 } }) },
			{ "ISGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "OSGN", signature({ { "SV_Target", 0, 0, 0, 0xF } }) },
			{ "SHDR",
					code_chunk(0, 2,
							{ ins(54, { dst(kTemp, 0, 0x1), cb(0, 0, swz(0, 0, 0, 0)) }),
									ins(56, { dst(kTemp, 0, 0x1), src(kTemp, 0, swz(0, 0, 0, 0)),
														imm(60.0f, 60.0f, 60.0f, 60.0f) }),
									ins(77, { dst(kTemp, 0, 0x1),
														p_cos_dest ? dst(kTemp, 1, 0x1) : null_operand(),
														src(kTemp, 0, swz(0, 0, 0, 0)) }),
									ins(56, { dst(kTemp, 0, 0x1), src(kTemp, 0, swz(0, 0, 0, 0)),
														imm(20.0f, 20.0f, 20.0f, 20.0f) }),
									ins(56, { dst(kTemp, 0, 0x1), src(kTemp, 0, swz(0, 0, 0, 0)),
														p_cos_dest ? src(kTemp, 1, swz(0, 0, 0, 0))
																   : imm(0.5f, 0.5f, 0.5f, 0.5f) }),
									ins(54, { dst(kOutput, 0, 0x1), src(kTemp, 0, swz(0, 0, 0, 0)) }) }) } });
}

std::vector<uint8_t> branch_pixel_program() {
	const uint32_t if_nz = 31u | 1u << 18;
	return container({ { "RDEF", rdef({ { "texture_Texture2", 2, 1 } }, nullptr, {}) },
			{ "ISGN",
					signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0x7 },
							{ "TEXCOORD", 1, 0, 2, 0x3 } }) },
			{ "OSGN", signature({ { "SV_Target", 0, 0, 0, 0xF }, { "SV_Target", 1, 0, 1, 0xF } }) },
			{ "SHDR",
					code_chunk(0, 4,
							{ ins(49,
									  { dst(kTemp, 0, 0x3), src(kInput, 2, swz(0, 1, 0, 0)),
											  src(kInput, 2, swz(1, 0, 0, 0)) }),
									ins(if_nz, { reg(kTemp, 0, 2, 0) }),
									ins(54, { dst(kTemp, 1, 0x3), src(kInput, 2, swz(0, 1, 0, 0)) }), ins(18, {}),
									ins(54, { dst(kTemp, 1, 0x1), src(kInput, 2, swz(1, 1, 1, 1)) }),
									ins(if_nz, { reg(kTemp, 0, 2, 1) }),
									ins(54, { dst(kTemp, 3, 0x1), src(kInput, 2, swz(0, 0, 0, 0)) }), ins(21, {}),
									ins(54, { dst(kTemp, 1, 0x2), src(kInput, 2, swz(0, 0, 0, 0)) }), ins(21, {}),
									ins(69,
											{ dst(kTemp, 2, 0x7), src(kTemp, 1, swz(0, 1, 0, 0)), src(kResource, 1),
													sampler(0) }),
									ins(54, { dst(kOutput, 1, 0x7), src(kTemp, 2) }),
									ins(54, { dst(kOutput, 0, 0xF), src(kInput, 1) }) }) } });
}

std::vector<uint32_t> cb_relative(uint32_t p_slot, uint32_t p_base, uint32_t p_swizzle, uint32_t p_temp) {
	return { 2u | kSwizzleMode << 2 | p_swizzle << 4 | kConstantBuffer << 12 | 2u << 20 | 3u << 25, p_slot, p_base,
		2u | 2u << 2 | kTemp << 12 | 1u << 20, p_temp };
}

std::vector<uint32_t> int_imm(uint32_t p_x, uint32_t p_y, uint32_t p_z, uint32_t p_w) {
	return { 2u | kImmediate << 12, p_x, p_y, p_z, p_w };
}

std::vector<uint8_t> world_pixel_program(uint32_t p_target = 1, uint32_t p_mask = 0x7) {
	return container({ { "RDEF", rdef({ { "texture_Texture", 2, 1 } }, nullptr, {}) },
			{ "ISGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "OSGN", signature({ { "SV_Target", 0, 0, 0, 0xF }, { "SV_Target", 1, 0, 1, 0xF } }) },
			{ "SHDR",
					code_chunk(0, 1,
							{ ins(69,
									  { dst(kTemp, 0, p_mask), src(kInput, 1, swz(0, 2, 0, 0)), src(kResource, 1),
											  sampler(0) }),
									ins(75, { dst(kOutput, p_target, p_mask), src(kTemp, 0) }) }) } });
}

std::vector<uint8_t> subsurface_pixel_program() {
	return container({ { "RDEF", rdef({}, nullptr, {}) },
			{ "ISGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "OSGN",
					signature({ { "SV_Target", 0, 0, 0, 0xF }, { "SV_Target", 1, 0, 1, 0xF },
							{ "SV_Target", 2, 0, 2, 0xF } }) },
			{ "SHDR",
					code_chunk(0, 1,
							{ ins(54, { dst(kOutput, 0, 0xF), src(kInput, 1) }),
									ins(54, { dst(kOutput, 1, 0xF), src(kInput, 1) }),
									ins(54, { dst(kOutput, 2, 0xF), imm(0, 0, 0, 2.0f / 255.0f) }) }) } });
}

std::vector<uint8_t> decal_pixel_program() {
	return container({ { "RDEF", rdef({ { "texture_Texture", 2, 1 } }, nullptr, {}) },
			{ "ISGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "OSGN", signature({ { "SV_Target", 0, 0, 0, 0xF }, { "SV_Target", 1, 0, 1, 0xF } }) },
			{ "SHDR",
					code_chunk(0, 1,
							{ ins(69, { dst(kTemp, 0, 0xF), src(kInput, 1, swz(0, 1, 0, 0)), src(kResource, 1),
											  sampler(0) }),
									ins(54, { dst(kOutput, 0, 0xF), src(kTemp, 0) }),
									ins(54, { dst(kOutput, 1, 0xF), src(kTemp, 0) }) }) } });
}

std::vector<uint8_t> array_pixel_program() {
	return container({ { "RDEF", rdef({ { "texture_Texture", 2, 1, dxbc::kDimensionTexture2DArray } }, nullptr, {}) },
			{ "ISGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "OSGN", signature({ { "SV_Target", 0, 0, 0, 0xF }, { "SV_Target", 1, 0, 1, 0xF } }) },
			{ "SHDR", code_chunk(0, 1,
							   { ins(69, { dst(kTemp, 0, 0xF), src(kInput, 1, swz(0, 1, 2, 0)), src(kResource, 1),
												 sampler(0) }),
									   ins(54, { dst(kOutput, 0, 0xF), src(kTemp, 0) }),
									   ins(54, { dst(kOutput, 1, 0xF), src(kTemp, 0) }) }) } });
}

std::vector<uint8_t> cube_pixel_program(const std::string &p_name = "texture_Texture4") {
	return container({ { "RDEF", rdef({ { p_name.c_str(), 2, 1, dxbc::kDimensionTextureCube } }, nullptr, {}) },
			{ "ISGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "OSGN", signature({ { "SV_Target", 0, 0, 0, 0xF } }) },
			{ "SHDR",
					code_chunk(0, 2,
							{ ins(54, { dst(kTemp, 1, 0x3), src(kInput, 1) }),
									ins(54, { dst(kTemp, 1, 0x4), src(kInput, 1, swz(2, 2, 2, 2)) }),
									ins(69,
											{ dst(kTemp, 0, 0xF), src(kTemp, 1, swz(0, 1, 2, 0)), src(kResource, 1),
													sampler(0) }),
									ins(54, { dst(kOutput, 0, 0xF), src(kTemp, 0) }) }) } });
}

std::vector<uint32_t> negated(std::vector<uint32_t> p_operand) {
	p_operand[0] |= 1u << 31;
	p_operand.insert(p_operand.begin() + 1, 1u | 1u << 6);
	return p_operand;
}

std::vector<uint8_t> fade_vertex_program() {
	return container({ { "RDEF",
							   rdef({ { "viewConstants", 0, 0 } }, "viewConstants",
									   { { "crViewProjMatrix", 240, 64 },
											   { "transparentStartAndEndAndClamp", 336, 12 } }) },
			{ "ISGN", signature({ { "TEXCOORD", 0, 0, 0, 0xF } }) },
			{ "OSGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "SHDR",
					code_chunk(1, 2,
							{ ins(54, { dst(kTemp, 0, 0x7), src(kInput, 0) }),
									ins(54, { dst(kTemp, 0, 0x8), imm(1, 1, 1, 1) }),
									ins(17, { dst(kTemp, 1, 0x1), src(kTemp, 0), cb(0, 18, kIdentity) }),
									ins(0,
											{ dst(kTemp, 1, 0x1), src(kTemp, 1, swz(0, 0, 0, 0)),
													negated(cb(0, 21, swz(0, 0, 0, 0))) }),
									ins(0,
											{ dst(kTemp, 0, 0x1), negated(cb(0, 21, swz(0, 0, 0, 0))),
													cb(0, 21, swz(1, 1, 1, 1)) }),
									ins(14,
											{ dst(kTemp, 0, 0x1), src(kTemp, 1, swz(0, 0, 0, 0)),
													src(kTemp, 0, swz(0, 0, 0, 0)) }),
									ins(52, { dst(kTemp, 0, 0x1), src(kTemp, 0, swz(0, 0, 0, 0)), imm(0, 0, 0, 0) }),
									ins(51,
											{ dst(kTemp, 0, 0x1), src(kTemp, 0, swz(0, 0, 0, 0)),
													cb(0, 21, swz(2, 2, 2, 2)) }),
									ins(0,
											{ dst(kOutput, 1, 0x8), negated(src(kTemp, 0, swz(0, 0, 0, 0))),
													imm(1, 1, 1, 1) }),
									ins(54, { dst(kOutput, 1, 0x7), src(kInput, 0) }),
									ins(54, { dst(kOutput, 0, 0xF), src(kTemp, 0) }) }) } });
}

std::vector<uint8_t> hemisphere_pixel_program(uint32_t p_first_register) {
	return container({ { "RDEF",
							   rdef({ { "$Globals", 0, 0 } }, "$Globals",
									   { { "outdoorLightDir", 0, 12 }, { "outdoorLightHemisphereDir", 16, 12 },
											   { "outdoorLightTopColor", 32, 12 },
											   { "outdoorLightBottomColor", 48, 12 } }) },
			{ "ISGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "OSGN", signature({ { "SV_Target", 0, 0, 0, 0xF } }) },
			{ "SHDR",
					code_chunk(0, 1,
							{ ins(50,
									  { dst(kTemp, 0, 0x7), cb(0, p_first_register, swz(1, 1, 1, 1)),
											  cb(0, 2, swz(0, 1, 2, 0)), cb(0, 3, swz(0, 1, 2, 0)) }),
									ins(56, { dst(kOutput, 0, 0x7), src(kTemp, 0), src(kInput, 1, swz(3, 3, 3, 3)) }),
									ins(54, { dst(kOutput, 0, 0x8), src(kInput, 1, swz(3, 3, 3, 3)) }) }) } });
}

std::vector<uint8_t> world_vertex_program() {
	return container({ { "RDEF", rdef({ { "$Globals", 0, 0 } }, "$Globals", { { "worldMatrix", 0, 64 } }) },
			{ "ISGN", signature({ { "TEXCOORD", 0, 0, 0, 0xF } }) },
			{ "OSGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "SHDR",
					code_chunk(1, 1,
							{ ins(54, { dst(kTemp, 0, 0x7), src(kInput, 0) }),
									ins(54, { dst(kTemp, 0, 0x8), imm(1, 1, 1, 1) }),
									ins(17, { dst(kOutput, 1, 0x1), src(kTemp, 0), cb(0, 0, kIdentity) }),
									ins(17, { dst(kOutput, 1, 0x2), src(kTemp, 0), cb(0, 1, kIdentity) }),
									ins(17, { dst(kOutput, 1, 0x4), src(kTemp, 0), cb(0, 2, kIdentity) }),
									ins(54, { dst(kOutput, 0, 0xF), src(kTemp, 0) }) }) } });
}

std::vector<uint8_t> instanced_vertex_program() {
	return container({ { "RDEF",
							   rdef({ { "instanceVectorBuffer", 2, 0 }, { "$Globals", 0, 0 } }, "$Globals",
									   { { "dxVectorBufferOffsets", 0, 16 }, { "boneVectors", 16, 2880 } }) },
			{ "ISGN",
					signature({ { "TEXCOORD", 0, 0, 0, 0xF }, { "TEXCOORD", 1, 0, 1, 0xF },
							{ "SV_InstanceID", 0, 8, 2, 0x1 } }) },
			{ "OSGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
			{ "SHDR",
					code_chunk(1, 6,
							{ ins(54, { dst(kTemp, 0, 0x1), src(kInput, 1, swz(0, 0, 0, 0)) }),
									ins(49,
											{ dst(kTemp, 0, 0x1), imm(0, 0, 0, 0),
													cb_relative(0, 1, swz(0, 0, 0, 0), 0) }),
									ins(31 | 1u << 18, { src(kTemp, 0, swz(0, 0, 0, 0)) }),
									ins(86, { dst(kTemp, 1, 0x1), src(kInput, 2, swz(0, 0, 0, 0)) }),
									ins(50,
											{ dst(kTemp, 1, 0x1), src(kTemp, 1, swz(0, 0, 0, 0)),
													cb(0, 0, swz(1, 1, 1, 1)), cb(0, 0, swz(0, 0, 0, 0)) }),
									ins(28, { dst(kTemp, 1, 0x1), src(kTemp, 1, swz(0, 0, 0, 0)) }),
									ins(30,
											{ dst(kTemp, 1, 0x6), src(kTemp, 1, swz(0, 0, 0, 0)),
													int_imm(0, 1, 2, 0) }),
									ins(45, { dst(kTemp, 2, 0xF), src(kTemp, 1, swz(0, 0, 0, 0)), src(kResource, 0) }),
									ins(45, { dst(kTemp, 3, 0xF), src(kTemp, 1, swz(1, 1, 1, 1)), src(kResource, 0) }),
									ins(45, { dst(kTemp, 4, 0xF), src(kTemp, 1, swz(2, 2, 2, 2)), src(kResource, 0) }),
									ins(54, { dst(kTemp, 5, 0x7), src(kInput, 0) }),
									ins(54, { dst(kTemp, 5, 0x8), imm(1, 1, 1, 1) }),
									ins(17, { dst(kOutput, 1, 0x1), src(kTemp, 5), src(kTemp, 2) }),
									ins(17, { dst(kOutput, 1, 0x2), src(kTemp, 5), src(kTemp, 3) }),
									ins(17, { dst(kOutput, 1, 0x4), src(kTemp, 5), src(kTemp, 4) }),
									ins(54, { dst(kOutput, 0, 0xF), src(kTemp, 5) }), ins(18, {}),
									ins(54, { dst(kOutput, 1, 0xF), imm(0, 0, 0, 0) }),
									ins(54, { dst(kOutput, 0, 0xF), imm(0, 0, 0, 0) }), ins(21, {}) }) } });
}

std::vector<uint8_t> cutout_pixel_program(uint32_t p_mask_reg) {
	return container({ { "RDEF", rdef({ { "texture_Texture", 2, 1 }, { "texture_Texture2", 2, 2 } }, nullptr, {}) },
			{ "ISGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 1, 0, 2, 0x3 } }) },
			{ "OSGN", signature({ { "SV_Target", 0, 0, 0, 0xF }, { "SV_Target", 1, 0, 1, 0xF } }) },
			{ "SHDR",
					code_chunk(0, 2,
							{ ins(69,
									  { dst(kTemp, 0, 0x1), src(kInput, 2, swz(0, 1, 0, 0)), src(kResource, 1),
											  sampler(0) }),
									ins(49,
											{ dst(kTemp, p_mask_reg, 0x1), imm(0.9f, 0.9f, 0.9f, 0.9f),
													src(kTemp, 0) }),
									ins(32,
											{ dst(kTemp, 0, 0x1), src(kTemp, 0, swz(0, 0, 0, 0)),
													int_imm(0, 0, 0, 0) }),
									ins(13 | 1u << 18, { src(kTemp, 0, swz(0, 0, 0, 0)) }),
									ins(69,
											{ dst(kTemp, 1, 0x7), src(kInput, 2, swz(0, 1, 0, 0)), src(kResource, 2),
													sampler(0) }),
									ins(75, { dst(kOutput, 1, 0x7), src(kTemp, 1) }) }) } });
}

std::vector<uint8_t> layer_vertex_program() {
	return container({ { "RDEF", rdef({}, nullptr, {}) },
			{ "ISGN", signature({ { "TEXCOORD", 0, 0, 0, 0xF }, { "TEXCOORD", 1, 0, 1, 0x3 } }) },
			{ "OSGN",
					signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF },
							{ "TEXCOORD", 1, 0, 2, 0xF } }) },
			{ "SHDR",
					code_chunk(1, 1,
							{ ins(54, { dst(kOutput, 0, 0xF), src(kInput, 0) }),
									ins(54, { dst(kOutput, 1, 0xF), src(kInput, 0) }),
									ins(54, { dst(kOutput, 2, 0x3), src(kInput, 1, swz(0, 1, 0, 0)) }) }) } });
}

}

TEST_SUITE("render-programs-unit") {
	TEST_CASE("render.programs.unit: a DXBC program decodes with its signatures, bindings and constants") {
		const std::vector<uint8_t> blob = layer_pixel_program();
		bf3::core::Result<dxbc::Program> p = dxbc::parse(blob);
		REQUIRE(p.ok());
		CHECK(p->kind == dxbc::kPixelProgram);
		CHECK(p->temps == 3);
		REQUIRE(p->code.size() == 11);
		CHECK(dxbc::format_instruction(p->code[0]) == "sample r0.xyz, v2.xyxx, t1.xyzw, s0");
		CHECK(dxbc::format_instruction(p->code[4]) == "add r1.xyz, r1.xyzw, -r2.xyzw");
		CHECK(dxbc::format_instruction(p->code[7]) == "mul r1.xyz, r1.xyzw, cb1[0].xxxx");
		REQUIRE(p->inputs.size() == 3);
		CHECK(p->inputs[1].name == "TEXCOORD");
		CHECK(p->inputs[0].system_value == 1);
		REQUIRE(p->constant_buffer(1) != nullptr);
		CHECK(p->constant_buffer(1)->variables.front().name == "external_Brightness");
		const dxbc::Binding *t2 = p->binding(dxbc::BindingType::Texture, 2);
		REQUIRE(t2 != nullptr);
		CHECK(t2->name == "texture_Texture3");
	}

	TEST_CASE("render.programs.unit: truncated and corrupt programs fail cleanly") {
		const std::vector<uint8_t> blob = layer_pixel_program();
		size_t failed = 0;
		for (size_t n = 0; n < blob.size(); n += 7) {
			failed += dxbc::parse(std::vector<uint8_t>(blob.begin(), blob.begin() + long(n))).ok() ? 0 : 1;
		}
		CHECK(failed > 0);
		std::vector<uint8_t> bad = blob;
		bad[0] = 'X';
		CHECK(!dxbc::parse(bad).ok());
		for (size_t at = 32; at < blob.size(); at += 3) {
			std::vector<uint8_t> m = blob;
			m[at] ^= 0xA5;
			(void)dxbc::parse(m);
		}
	}

	TEST_CASE("render.programs.unit: the albedo slice of a layer blend becomes a Godot program") {
		const std::vector<uint8_t> ps_blob = layer_pixel_program(), vs_blob = layer_vertex_program();
		bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(ps.ok());
		REQUIRE(vs.ok());
		const std::vector<uint32_t> formats = { 10, kDxgiR16G16Float };
		const std::vector<uint32_t> bound = { 1, 2, 3 };
		ProgramRequest request;
		request.pixel = &*ps;
		request.vertex = &*vs;
		request.vertex_formats = formats;
		request.bound_textures = bound;
		request.srgb = [](uint32_t p_reg) { return p_reg != 1; };
		bf3::core::Result<TranslatedProgram> t = translate_program(request);
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		CHECK(t->instructions == 9);
		CHECK(t->textures == std::vector<uint32_t>{ 1, 2, 3 });
		REQUIRE(t->constants.size() == 1);
		CHECK(t->constants[0].uniform == "x1_0");
		CHECK(t->constants[0].lanes[0].value == "Brightness");
		const std::string &code = t->code;
		CHECK(code.find("uniform sampler2D t1 : filter") != std::string::npos);
		CHECK(code.find("uniform sampler2D t2 : source_color,") != std::string::npos);
		CHECK(code.find("vec4 v2 = vec4((UV.x * 1.0 + 0.0), (UV.y * 1.0 + 0.0), 0.0, 0.0);") != std::string::npos);
		CHECK(code.find("r2.xyz = (texture(t2, (r1.xyxx).xy).xyzw).xyz;") != std::string::npos);
		CHECK(code.find("r1.xyz = ((r1.xyzw + (-r2.xyzw))).xyz;") != std::string::npos);
		CHECK(code.find("vec4 cb1_0 = vec4(x1_0.x, 0.0, 0.0, 0.0);") != std::string::npos);
		CHECK(code.find("o1.xyz = (sqrt(r1.xyzw)).xyz;") != std::string::npos);
		CHECK(code.find("ALBEDO = o1.xyz * o1.xyz;") != std::string::npos);
		CHECK(code.find("o0.") == std::string::npos);
		CHECK(code.find("v1") == std::string::npos);
		CHECK(code.find("//") == std::string::npos);
	}

	TEST_CASE("render.programs.unit: the sub-surface lighting-model id comes from target 2 .w and its sun term is "
			  "scaled by the shadow x cloud factor") {
		// SOURCE: notes R17-EN-skyvis L5 and its checker: id in (1.5/255, 2.5/255) takes the sub-surface add; notes
		// R17-VE-sky-clouds S4 checker: the combined shadow x cloud factor scales the sun sub-surface term.
		bf3::core::Result<dxbc::Program> ps = dxbc::parse(subsurface_pixel_program());
		REQUIRE(ps.ok());
		CHECK(pixel_lighting_model_id(*ps) == doctest::Approx(2.0f / 255.0f));
		CHECK(lighting_model_is_subsurface(pixel_lighting_model_id(*ps)));
		CHECK_FALSE(lighting_model_is_subsurface(0.0f));
		CHECK_FALSE(lighting_model_is_subsurface(1.5f / 255.0f));
		CHECK_FALSE(lighting_model_is_subsurface(4.0f / 255.0f));
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(world_vertex_program());
		REQUIRE(vs.ok());
		const std::vector<uint32_t> formats = { 10 };
		const std::vector<VertexInputLanes> lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		ProgramRequest request;
		request.pixel = &*ps;
		request.vertex = &*vs;
		request.vertex_formats = formats;
		request.vertex_lanes = lanes;
		request.target = ProgramTarget::Deferred;
		bf3::core::Result<TranslatedProgram> t = translate_program(request);
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		CHECK(t->subsurface);
		CHECK(t->lighting_model_id == doctest::Approx(2.0f / 255.0f));
		CHECK(t->code.find("uniform bool " + std::string(kSubsurfaceUniform) + " = false;") != std::string::npos);
		CHECK(shader_writes_subsurface("shaders/root/characterroot_skin"));
		CHECK(shader_writes_subsurface("shaders/root/characterroot_eye"));
		CHECK(shader_writes_subsurface("shaders/root/characterroot_skin_xp4"));
		CHECK_FALSE(shader_writes_subsurface("shaders/root/characterroot_lod"));
		CHECK_FALSE(shader_writes_subsurface("shaders/root/characterroot"));
		const std::string light = light_pass_code();
		const size_t at = light.find("if (" + std::string(kSubsurfaceUniform) + " && LIGHT_IS_DIRECTIONAL)");
		REQUIRE(at != std::string::npos);
		const std::string branch = light.substr(at);
		CHECK(branch.find("ATTENUATION * cloud") != std::string::npos);
		CHECK(branch.find("1.14989") != std::string::npos);
		CHECK(branch.find("- 2.14564") != std::string::npos);
		CHECK(branch.find("0.841609") != std::string::npos);
		CHECK(branch.find("0.154141") != std::string::npos);
		CHECK(branch.find("vec3(0.2, 0.1, 0.05)") != std::string::npos);
		CHECK(light_pass_translucency("o0.w").find("cloud") == std::string::npos);
		CHECK(light_pass_translucency("o0.w").find("ATTENUATION") == std::string::npos);
	}

	TEST_CASE("render.programs.unit: a surface type 4 decal material translates as a deferred decal lit by its "
			  "instance's surface light") {
		ShaderDatabase db;
		SurfaceShader decal;
		decal.name_hash = bf3::core::ebx_name_hash("levels/t/decal");
		decal.surface_type = SurfaceShaderType::TransparentDecal;
		decal.textures = { ShaderTexture{ "levels/t/decal_d", 0, kUsageTexCoord0, 1.0f } };
		ShaderSolution solution;
		solution.surface_type = SurfaceShaderType::TransparentDecal;
		solution.pixel_program = std::make_shared<const std::vector<uint8_t>>(decal_pixel_program());
		auto vertex = std::make_shared<ShaderVertexProgram>();
		vertex->bytes = world_vertex_program();
		vertex->element_formats = { 10 };
		vertex->element_lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		solution.vertex_program = vertex;
		auto constants = std::make_shared<ShaderConstants>();
		constants->textures = { { 1, "levels/t/decal_d" } };
		solution.pixel_constants = constants;
		decal.solutions.push_back(solution);
		SurfaceShader pane = decal;
		pane.name_hash = bf3::core::ebx_name_hash("levels/t/pane");
		pane.surface_type = SurfaceShaderType::Transparent;
		pane.solutions.front().surface_type = SurfaceShaderType::Transparent;
		for (ShaderTexture &t : pane.textures) {
			t.name = "levels/t/pane_d";
		}
		db.shaders.push_back(decal);
		db.shaders.push_back(pane);
		std::map<std::string, LookResolver::HeaderInfo> headers;
		headers["levels/t/decal_d"] = { bf3::core::res::TextureKind::Texture2D, bf3::core::res::TextureFormat::Dxt5 };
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
		CHECK(code.find("depth_draw_never") != std::string::npos);
		CHECK(code.find("ALBEDO = decal_colour * decal_colour;") != std::string::npos);
		slot.shader = "levels/t/pane";
		const LookMaterial glass = resolver.resolve(slot, "levels/t/pane_mesh", LookPrograms::Deferred);
		CHECK(glass.drawn);
		CHECK(!glass.shader_decal);
		REQUIRE(glass.graph != nullptr);
		CHECK(unshaded(glass.graph->translated.code));
		CHECK(!uses_light_pass(glass.graph->translated.code));
	}

	TEST_CASE("render.programs.unit: a 2D array texture sample binds a sampler2DArray with its slice coordinate") {
		ShaderDatabase db;
		SurfaceShader decal;
		decal.name_hash = bf3::core::ebx_name_hash("levels/t/arraydecal");
		decal.surface_type = SurfaceShaderType::TransparentDecal;
		decal.textures = { ShaderTexture{ "levels/t/arr_d", 0, kUsageTexCoord0, 1.0f } };
		ShaderSolution solution;
		solution.surface_type = SurfaceShaderType::TransparentDecal;
		solution.pixel_program = std::make_shared<const std::vector<uint8_t>>(array_pixel_program());
		auto vertex = std::make_shared<ShaderVertexProgram>();
		vertex->bytes = world_vertex_program();
		vertex->element_formats = { 10 };
		vertex->element_lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		solution.vertex_program = vertex;
		auto constants = std::make_shared<ShaderConstants>();
		constants->textures = { { 1, "levels/t/arr_d" } };
		solution.pixel_constants = constants;
		decal.solutions.push_back(solution);
		SurfaceShader pane = decal;
		pane.name_hash = bf3::core::ebx_name_hash("levels/t/arraypane");
		pane.surface_type = SurfaceShaderType::Transparent;
		pane.solutions.front().surface_type = SurfaceShaderType::Transparent;
		db.shaders.push_back(decal);
		db.shaders.push_back(pane);
		std::map<std::string, LookResolver::HeaderInfo> headers;
		headers["levels/t/arr_d"] = { bf3::core::res::TextureKind::Array2D, bf3::core::res::TextureFormat::Dxt1 };
		LookResolver resolver(ShaderLookup(std::move(db)), headers);
		MaterialSlot slot;
		slot.shader = "levels/t/arraydecal";
		const LookMaterial look = resolver.resolve(slot, "levels/t/arraydecal_mesh", LookPrograms::Deferred);
		CHECK(look.drawn);
		REQUIRE(look.graph != nullptr);
		const std::string &code = look.graph->translated.code;
		CHECK(code.find("uniform sampler2DArray t1") != std::string::npos);
		CHECK(code.find("texture(t1, (") != std::string::npos);
		CHECK(code.find(").xyz)") != std::string::npos);
		slot.shader = "levels/t/arraypane";
		const LookMaterial forward = resolver.resolve(slot, "levels/t/arraypane_mesh", LookPrograms::Deferred);
		CHECK(forward.graph == nullptr);
		CHECK(forward.graph_refusal.find("is a 2D array texture, not a 2D texture") != std::string::npos);
	}

	TEST_CASE("render.programs: a 2D array texture prepares its layers as an array and stays refused as a 2D one") {
		bf3::core::InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		bf3::core::Result<std::shared_ptr<bf3::core::Install>> install = bf3::core::Install::open(reader);
		REQUIRE(install.ok());
		bf3::core::Result<std::unique_ptr<bf3::core::level::LoadedLevel>> level =
				bf3::core::level::load_level(*install, "XP2_Office", "TeamDeathMatchC0");
		REQUIRE_MESSAGE(level.ok(), (level.ok() ? std::string() : level.error().message));
		bf3::core::Result<bf3::core::res::LoadedTexture> texture = bf3::core::res::load_texture(
				(*level)->mount(), "leveltestranges/oldvenice/level_02/ground/textures/lvl02_ground_01");
		REQUIRE_MESSAGE(texture.ok(), (texture.ok() ? std::string() : texture.error().message));
		CHECK(texture->texture.kind == bf3::core::res::TextureKind::Array2D);
		CHECK(texture->texture.faces() == 9);
		bf3::core::Result<PreparedTexture> array = prepare_array_texture(*texture, TextureRole::Data);
		REQUIRE_MESSAGE(array.ok(), (array.ok() ? std::string() : array.error().message));
		CHECK(array->array);
		CHECK(array->faces == 9);
		CHECK(array->width == texture->texture.width);
		CHECK(array->height == texture->texture.height);
		CHECK(!prepare_texture(*texture, TextureRole::Data).ok());
	}

	TEST_CASE("render.programs.unit: a G-buffer program's if / else / endif keeps both arms of a value it writes "
			  "and drops a branch that writes nothing read") {
		const std::vector<uint8_t> ps_blob = branch_pixel_program(), vs_blob = layer_vertex_program();
		bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(ps.ok());
		REQUIRE(vs.ok());
		const std::vector<uint32_t> formats = { 10, kDxgiR16G16Float };
		const std::vector<uint32_t> bound = { 1 };
		ProgramRequest request;
		request.pixel = &*ps;
		request.vertex = &*vs;
		request.vertex_formats = formats;
		request.bound_textures = bound;
		ProgramAnalysis analysis;
		request.analysis = &analysis;
		bf3::core::Result<TranslatedProgram> t = translate_program(request);
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		CHECK(analysis.sliced);
		const std::string &code = t->code;
		const std::vector<std::string> order = { "r0.xy = (vec4(lessThan(v2.xyxx, v2.yxxx))).xy;",
			"if ((r0.xxxx).x != 0.0) {", "r1.xy = ((v2.xyxx)).xy;", "} else {", "r1.x = ((v2.yyyy)).x;",
			"r1.y = ((v2.xxxx)).y;", "}", "r2.xyz = (texture(t1, (r1.xyxx).xy).xyzw).xyz;" };
		size_t at = 0;
		for (const std::string &line : order) {
			const size_t found = code.find("\t" + line + "\n", at);
			CHECK_MESSAGE(found != std::string::npos, line);
			at = found == std::string::npos ? at : found + line.size();
		}
		CHECK(code.find("r0.yyyy") == std::string::npos);
		CHECK(code.find("r3.") == std::string::npos);
		CHECK(t->instructions == 9);
	}

	TEST_CASE("render.programs.unit: a double-sided G-buffer program without the face input lights one normal on "
			  "both faces") {
		const std::vector<uint8_t> ps_blob = layer_pixel_program(), vs_blob = layer_vertex_program();
		bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(ps.ok());
		REQUIRE(vs.ok());
		const std::vector<uint32_t> formats = { 10, kDxgiR16G16Float };
		const std::vector<uint32_t> bound = { 1, 2, 3 };
		const std::string face_blind = "void fragment() {\n\tNORMAL = FRONT_FACING ? NORMAL : -NORMAL;\n";
		for (const bool double_sided : { false, true }) {
			ProgramRequest request;
			request.pixel = &*ps;
			request.vertex = &*vs;
			request.vertex_formats = formats;
			request.bound_textures = bound;
			request.double_sided = double_sided;
			bf3::core::Result<TranslatedProgram> t = translate_program(request);
			REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
			CHECK((t->code.find(", cull_disabled;") != std::string::npos) == double_sided);
			CHECK((t->code.find(face_blind) != std::string::npos) == double_sided);
		}
	}

	TEST_CASE("render.programs.unit: R17-EN-forward-programs F7: Lerp and LerpPremultiplied solutions blend "
			  "premultiplied, Additive adds and Multiply multiplies") {
		CHECK(solution_program_blend(0) == ProgramBlend::Premultiplied);
		CHECK(solution_program_blend(1) == ProgramBlend::Add);
		CHECK(solution_program_blend(2) == ProgramBlend::Multiply);
		CHECK(solution_program_blend(3) == ProgramBlend::Premultiplied);
		CHECK(solution_program_blend(4) == ProgramBlend::Mix);
	}

	TEST_CASE("render.programs.unit: a program reading what it cannot map is refused with the reason") {
		const std::vector<uint8_t> ps_blob = layer_pixel_program(), vs_blob = layer_vertex_program();
		bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(ps.ok());
		REQUIRE(vs.ok());
		const std::vector<uint32_t> formats = { 10, kDxgiR16G16Float };
		const std::vector<uint32_t> two = { 1, 2 };
		ProgramRequest request;
		request.pixel = &*ps;
		request.vertex = &*vs;
		request.vertex_formats = formats;
		request.bound_textures = two;
		ProgramAnalysis analysis;
		request.analysis = &analysis;
		bf3::core::Result<TranslatedProgram> unbound = translate_program(request);
		REQUIRE(!unbound.ok());
		CHECK(unbound.error().message.find("t3") != std::string::npos);
		CHECK(analysis.sliced);
		CHECK(analysis.mask_only == std::vector<uint32_t>{ 1 });
		request.analysis = nullptr;
		const std::vector<uint32_t> bound = { 1, 2, 3 };
		const std::vector<uint32_t> packed = { 10, 10 };
		request.bound_textures = bound;
		request.vertex_formats = packed;
		bf3::core::Result<TranslatedProgram> computed = translate_program(request);
		REQUIRE(!computed.ok());
		CHECK(computed.error().message.find("vertex input v1 has no element usage") != std::string::npos);
		request.vertex_formats = formats;
		request.target = ProgramTarget::Forward;
		bf3::core::Result<TranslatedProgram> forward = translate_program(request);
		REQUIRE(!forward.ok());
		CHECK(forward.error().message.find("interpolant v1.w is not declared") != std::string::npos);
	}

	TEST_CASE("render.programs.unit: a held shader time replaces each read of TIME and no longer name") {
		const std::string code = "\tvec4 cb2_0 = vec4(TIME, 0.0, 0.0, 0.0);\n"
								 "\tfloat s = sin(TIME*2.0) + TIME_SCALE + MY_TIME + TIMEX;\nTIME";
		CHECK(hold_shader_time(code, "0.0") ==
				"\tvec4 cb2_0 = vec4(0.0, 0.0, 0.0, 0.0);\n"
				"\tfloat s = sin(0.0*2.0) + TIME_SCALE + MY_TIME + TIMEX;\n0.0");
		CHECK(hold_shader_time("vec4(0.0)", "0.0") == "vec4(0.0)");
	}

	TEST_CASE("render.programs.unit: an interpolant the vertex program computes is a varying of the translated vertex "
			  "stage") {
		const std::vector<uint8_t> ps_blob = world_pixel_program(), vs_blob = world_vertex_program();
		bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(ps.ok());
		REQUIRE(vs.ok());
		const std::vector<uint32_t> formats = { 10 };
		const std::vector<VertexInputLanes> lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		const std::vector<uint32_t> bound = { 1 };
		ProgramRequest request;
		request.pixel = &*ps;
		request.vertex = &*vs;
		request.vertex_formats = formats;
		request.vertex_lanes = lanes;
		request.bound_textures = bound;
		bf3::core::Result<TranslatedProgram> t = translate_program(request);
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		const std::string &code = t->code;
		CHECK(code.find("varying vec4 vso1;\nvoid vertex() {\n") != std::string::npos);
		CHECK(code.find("vec4 v0 = vec4(VERTEX.x, VERTEX.y, VERTEX.z, 0.0);") != std::string::npos);
		CHECK(code.find("vec4 cb0_2 = vec4(MODEL_MATRIX[0][2], MODEL_MATRIX[1][2], MODEL_MATRIX[2][2], "
						"MODEL_MATRIX[3][2]);") != std::string::npos);
		CHECK(code.find("o1.z = (vec4(dot((r0.xyzw), (cb0_2.xyzw)))).z;") != std::string::npos);
		CHECK(code.find("\tvso1 = o1;\n}\n") != std::string::npos);
		CHECK(code.find("vec4 v1 = vec4(vso1.x, 0.0, vso1.z, 0.0);") != std::string::npos);
		const size_t vertex_at = code.find("void vertex() {"), fragment_at = code.find("void fragment() {");
		REQUIRE((vertex_at != std::string::npos && fragment_at > vertex_at));
		CHECK(code.substr(vertex_at, fragment_at - vertex_at).find("o0.") == std::string::npos);
		CHECK(code.find("bf3_smoothness = clamp(o0.w, 0.0, 1.0);") != std::string::npos);
		CHECK(code.find("bf3_specular = max(o1.w * o1.w, 0.0);") != std::string::npos);
		CHECK(code.find("void light() {") != std::string::npos);
		CHECK(t->gloss);
		const std::vector<uint8_t> forward_blob = world_pixel_program(0, 0xF);
		bf3::core::Result<dxbc::Program> forward_ps = dxbc::parse(forward_blob);
		REQUIRE(forward_ps.ok());
		ProgramRequest forward = request;
		forward.pixel = &*forward_ps;
		forward.target = ProgramTarget::Forward;
		bf3::core::Result<TranslatedProgram> f = translate_program(forward);
		REQUIRE_MESSAGE(f.ok(), (f.ok() ? std::string() : f.error().message));
		CHECK(f->code.find("depth_draw_never, unshaded") != std::string::npos);
		CHECK(f->code.find("varying vec4 vso1;\nvoid vertex() {\n") != std::string::npos);
		CHECK(f->code.find("o1.z = (vec4(dot((r0.xyzw), (cb0_2.xyzw)))).z;") != std::string::npos);
		CHECK(f->code.find("vec4 v1 = vec4(vso1.x, 0.0, vso1.z, 0.0);") != std::string::npos);
		CHECK(f->code.find("ALBEDO = o0.rgb;") != std::string::npos);
		const std::vector<VertexInputLanes> unknown(1);
		request.vertex_lanes = unknown;
		bf3::core::Result<TranslatedProgram> refused = translate_program(request);
		REQUIRE(!refused.ok());
		CHECK(refused.error().message.find("vertex input v0.x reads usage 0") != std::string::npos);
	}

	TEST_CASE("render.programs.unit: a sample of a cube resource reads a samplerCube with three coordinate lanes") {
		const std::vector<uint8_t> ps_blob = cube_pixel_program(), vs_blob = world_vertex_program();
		bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(ps.ok());
		REQUIRE(vs.ok());
		const dxbc::Binding *cube = ps->binding(dxbc::BindingType::Texture, 1);
		REQUIRE(cube != nullptr);
		CHECK(cube->dimension == dxbc::kDimensionTextureCube);
		const std::vector<uint32_t> formats = { 10 };
		const std::vector<VertexInputLanes> lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		const std::vector<uint32_t> bound = { 1 };
		ProgramRequest request;
		request.pixel = &*ps;
		request.vertex = &*vs;
		request.vertex_formats = formats;
		request.vertex_lanes = lanes;
		request.bound_textures = bound;
		request.target = ProgramTarget::Forward;
		request.srgb = [](uint32_t) { return true; };
		bf3::core::Result<TranslatedProgram> t = translate_program(request);
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		CHECK(t->textures == std::vector<uint32_t>{ 1 });
		CHECK(t->cubes == std::vector<uint32_t>{ 1 });
		const std::string &code = t->code;
		CHECK(code.find("uniform samplerCube t1 : source_color, filter_linear_mipmap;") != std::string::npos);
		CHECK(code.find("r0.xyzw = (texture(t1, (r1.xyzx).xyz).xyzw).xyzw;") != std::string::npos);
		CHECK(code.find("r1.z = ((v1.zzzz)).z;") != std::string::npos);
		CHECK(code.find("r1.xy = ((v1.xyzw)).xy;") != std::string::npos);
		CHECK(code.find("vec4 v1 = vec4(vso1.x, vso1.y, vso1.z, 0.0);") != std::string::npos);
		CHECK(code.find("sampler2D") == std::string::npos);
	}

	TEST_CASE("render.programs.unit: R22-EN-fxmesh opcode 77 splits into sine and cosine over one shared source") {
		const std::vector<uint32_t> formats = { 10 };
		const std::vector<VertexInputLanes> lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		const std::vector<uint8_t> vs_blob = world_vertex_program();
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(vs.ok());
		for (const bool cos_dest : { false, true }) {
			const std::vector<uint8_t> ps_blob = sincos_pixel_program(cos_dest);
			bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
			REQUIRE(ps.ok());
			ProgramRequest request;
			request.pixel = &*ps;
			request.vertex = &*vs;
			request.vertex_formats = formats;
			request.vertex_lanes = lanes;
			request.target = ProgramTarget::Forward;
			bf3::core::Result<TranslatedProgram> t = translate_program(request);
			REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
			const std::string &code = t->code;
			CHECK(code.find("TIME") != std::string::npos);
			const size_t sin_at = code.find("sin(");
			const size_t cos_at = code.find("cos(");
			CHECK(sin_at != std::string::npos);
			if (cos_dest) {
				CHECK(cos_at != std::string::npos);
				// SOURCE: notes R22-EN-fxmesh checker 18: both results use the old source, so an aliased cosine runs
				// before the sine overwrites the source register.
				CHECK(cos_at < sin_at);
			} else {
				CHECK(cos_at == std::string::npos);
			}
		}
		const float t0 = 0.0f, t1 = 3.14159265358979323846f / 120.0f, t2 = 3.14159265358979323846f / 240.0f;
		const float color = 1.0f, color2 = 0.148f;
		CHECK((20.0f * std::fabs(std::sin(60.0f * t0)) * color * color2) == doctest::Approx(0.0f));
		CHECK((20.0f * std::fabs(std::sin(60.0f * t1)) * color * color2) == doctest::Approx(2.96f));
		CHECK((20.0f * std::fabs(std::sin(60.0f * t2)) * color * color2) == doctest::Approx(2.0931f).epsilon(1e-4));
	}

	TEST_CASE("render.programs.unit: R22-EN-fxmesh C2 foreground transparent programs keep the constant default fade") {
		const std::vector<uint8_t> ps_blob = hemisphere_pixel_program(1), vs_blob = fade_vertex_program();
		bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(ps.ok());
		REQUIRE(vs.ok());
		const std::vector<uint32_t> formats = { 10 };
		const std::vector<VertexInputLanes> lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		ProgramRequest request;
		request.pixel = &*ps;
		request.vertex = &*vs;
		request.vertex_formats = formats;
		request.vertex_lanes = lanes;
		request.target = ProgramTarget::Forward;
		request.transparent_list = true;
		request.viewmodel = true;
		bf3::core::Result<TranslatedProgram> t = translate_program(request);
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		const std::string &code = t->code;
		CHECK(code.find("bf3_transparent_fade") == std::string::npos);
		CHECK(code.find("vec4 cb0_21 = vec4(0.0, 0.1, 0.0, 0.0);") != std::string::npos);
		request.viewmodel = false;
		bf3::core::Result<TranslatedProgram> main_list = translate_program(request);
		REQUIRE_MESSAGE(main_list.ok(), (main_list.ok() ? std::string() : main_list.error().message));
		CHECK(main_list->code.find("global uniform vec3 bf3_transparent_fade;") != std::string::npos);
		CHECK(main_list->code.find("vec4 cb0_21 = vec4(bf3_transparent_fade.x, bf3_transparent_fade.y, "
								   "bf3_transparent_fade.z, 0.0);") != std::string::npos);
	}

	TEST_CASE("render.programs.unit: R22-EN-fxmesh F10 emitter light constants, fallback rows, key factor and fade") {
		LookEnvState state;
		state.light = true;
		state.sun_color = { 4.1f, 3.996f, 3.788f };
		state.sun_rotation_x = 135.0f;
		state.sun_rotation_y = 24.0f;
		state.outdoor_sky = { 0.258f, 0.384f, 0.511f };
		state.outdoor_ground = { 0.013f, 0.013f, 0.013f };
		state.sky_light_angle_factor = 0.452f;
		state.fog = true;
		state.fog_enable = true;
		state.transparency_fade = { 100.0f, 5000.0f, 1.0f };
		const EmitterLightConstants c = emitter_light_constants(state);
		CHECK(c.key_color.x == doctest::Approx(4.1f));
		CHECK(c.key_color.y == doctest::Approx(3.996f));
		CHECK(c.key_color.z == doctest::Approx(3.788f));
		CHECK(c.top_color.x == doctest::Approx(0.258f));
		CHECK(c.bottom_color.x == doctest::Approx(0.013f));
		CHECK(c.ambient_light.x == doctest::Approx(0.1084f).epsilon(1e-5));
		CHECK(c.ambient_key_light.x == doctest::Approx(1.64f));
		CHECK(c.ambient_key_light.y == doctest::Approx(1.5984f));
		CHECK(c.ambient_key_light.z == doctest::Approx(1.5152f));
		CHECK(c.key_direction.x == doctest::Approx(-0.64597f).epsilon(1e-4));
		CHECK(c.key_direction.y == doctest::Approx(-0.40674f).epsilon(1e-4));
		CHECK(c.key_direction.z == doctest::Approx(0.64597f).epsilon(1e-4));
		const LookVec3 l{ -c.key_direction.x, -c.key_direction.y, -c.key_direction.z };
		CHECK(l.x == doctest::Approx(0.64597f).epsilon(1e-4));
		CHECK(l.y == doctest::Approx(0.40674f).epsilon(1e-4));
		CHECK(l.z == doctest::Approx(-0.64597f).epsilon(1e-4));
		CHECK(c.hemisphere_direction.x == doctest::Approx(0.42107f).epsilon(1e-4));
		CHECK(c.hemisphere_direction.y == doctest::Approx(0.77835f).epsilon(1e-4));
		CHECK(c.hemisphere_direction.z == doctest::Approx(-0.42107f).epsilon(1e-4));
		CHECK(c.fade[0] == doctest::Approx(100.0f));
		CHECK(c.fade[1] == doctest::Approx(5000.0f));
		CHECK(c.fade[2] == doctest::Approx(1.0f));
		LookEnvState fog_off = state;
		fog_off.fog_enable = false;
		const EmitterLightConstants c_off = emitter_light_constants(fog_off);
		CHECK(c_off.fade == std::array<float, 3>{ 0.0f, 0.0f, 0.0f });
		LookEnvState negative = state;
		negative.sun_color = { -1.0f, 2.0f, 4.0f };
		const EmitterLightConstants c_neg = emitter_light_constants(negative);
		CHECK(c_neg.key_color.x == doctest::Approx(-1.0f));
		CHECK(c_neg.ambient_key_light.x == doctest::Approx(-0.4f));
		CHECK(look_frame_of(negative).sun_key[0] == doctest::Approx(0.0f));
		const ProbeRows rows = emitter_hemisphere_rows(c.top_color, c.bottom_color, c.hemisphere_direction);
		CHECK(rows[0][0] == doctest::Approx(0.0590f).epsilon(2e-3));
		CHECK(rows[0][1] == doctest::Approx(0.1090f).epsilon(2e-3));
		CHECK(rows[0][2] == doctest::Approx(-0.0590f).epsilon(2e-3));
		CHECK(rows[0][3] == doctest::Approx(0.1201f).epsilon(2e-3));
		CHECK(rows[1][0] == doctest::Approx(0.0894f).epsilon(2e-3));
		CHECK(rows[1][1] == doctest::Approx(0.1651f).epsilon(2e-3));
		CHECK(rows[1][2] == doctest::Approx(-0.0894f).epsilon(2e-3));
		CHECK(rows[1][3] == doctest::Approx(0.1759f).epsilon(2e-3));
		CHECK(rows[2][0] == doctest::Approx(0.1199f).epsilon(2e-3));
		CHECK(rows[2][1] == doctest::Approx(0.2216f).epsilon(2e-3));
		CHECK(rows[2][2] == doctest::Approx(-0.1199f).epsilon(2e-3));
		CHECK(rows[2][3] == doctest::Approx(0.2322f).epsilon(2e-3));
		CHECK(rows[3] == bf3::core::res::Vec4{});
		const LookVec3 up{ 0.0f, 1.0f, 0.0f };
		const LookVec3 ambient = emitter_ambient_term(rows, up);
		CHECK(ambient.x == doctest::Approx(0.2291f).epsilon(2e-3));
		CHECK(ambient.y == doctest::Approx(0.3410f).epsilon(2e-3));
		CHECK(ambient.z == doctest::Approx(0.4538f).epsilon(2e-3));
		ProbeRows slot{};
		slot[0] = { 0.1f, 0.2f, 0.3f, 0.4f };
		slot[1] = { 0.5f, 0.6f, 0.7f, 0.8f };
		slot[2] = { 0.9f, 1.0f, 1.1f, 1.2f };
		slot[3] = { 1.0f, 1.0f, 1.0f, 1.0f };
		const ProbeRows from_slot = emitter_rows(true, slot, c.top_color, c.bottom_color, c.hemisphere_direction);
		CHECK(from_slot[0] == slot[0]);
		CHECK(from_slot[2] == slot[2]);
		CHECK(from_slot[3] == bf3::core::res::Vec4{});
		const ProbeRows fallback = emitter_rows(false, slot, c.top_color, c.bottom_color, c.hemisphere_direction);
		CHECK(fallback[0] == rows[0]);
		CHECK(emitter_key_factor(l, c.key_direction) == doctest::Approx(1.0f));
		CHECK(emitter_key_factor(c.key_direction, c.key_direction) == doctest::Approx(0.0f));
		const LookVec3 perpendicular{ 0.70710678f, 0.0f, 0.70710678f };
		CHECK(emitter_key_factor(perpendicular, c.key_direction) == doctest::Approx(0.25f));
		const LookVec3 key_l = emitter_key_term(c.key_color, l, c.key_direction, 1.0f);
		CHECK(key_l.x == doctest::Approx(4.1f));
		CHECK(key_l.y == doctest::Approx(3.996f));
		CHECK(key_l.z == doctest::Approx(3.788f));
		const LookVec3 key_perp = emitter_key_term(c.key_color, perpendicular, c.key_direction, 1.0f);
		CHECK(key_perp.x == doctest::Approx(1.025f));
		CHECK(key_perp.y == doctest::Approx(0.999f));
		CHECK(key_perp.z == doctest::Approx(0.947f));
		CHECK(emitter_key_term(c.key_color, c.key_direction, c.key_direction, 1.0f).x == doctest::Approx(0.0f));
		ProbeRows row_r{};
		row_r[0] = { 0.2f, 0.0f, 0.0f, 0.3f };
		EmitterLightConstants lit = c;
		lit.key_direction = { 1.0f, 0.0f, 0.0f };
		const LookVec3 color = emitter_lit_color(row_r, lit, up, 1.0f);
		CHECK(color.x == doctest::Approx(0.3f + 1.025f));
		CHECK(color.y == doctest::Approx(0.999f));
		CHECK(color.z == doctest::Approx(0.947f));
		CHECK(emitter_fade_smoothstep(2550.0f, 100.0f, 5000.0f, 1.0f) == doctest::Approx(0.5f));
		CHECK(emitter_fade_smoothstep(1325.0f, 100.0f, 5000.0f, 1.0f) == doctest::Approx(0.84375f));
		CHECK(emitter_fade_smoothstep(100.0f, 100.0f, 5000.0f, 1.0f) == doctest::Approx(1.0f));
		CHECK(emitter_fade_smoothstep(5000.0f, 100.0f, 5000.0f, 1.0f) == doctest::Approx(0.0f));
		CHECK(emitter_fade_smoothstep(5000.0f, 100.0f, 5000.0f, 0.5f) == doctest::Approx(0.5f));
		CHECK(emitter_fade_smoothstep(9000.0f, 0.0f, 0.1f, 0.0f) == doctest::Approx(1.0f));
		CHECK(emitter_fade_smoothstep(5000.0f, 0.0f, 0.1f, 2.0f) == doctest::Approx(0.0f));
		CHECK(emitter_fade_smoothstep(100000.0f, 100.0f, 5000.0f, 2.0f) == doctest::Approx(0.0f));
		CHECK(emitter_fade_smoothstep(1325.0f, 100.0f, 5000.0f, 2.0f) == doctest::Approx(0.84375f));
		CHECK(look_frame_of(fog_off).transparent_fade[1] == doctest::Approx(0.1f));
		const std::array<float, 4> size1 = emitter_screen_size_inv(1920.0f, 1080.0f, false);
		const std::array<float, 4> size2 = emitter_screen_size_inv(1920.0f, 1080.0f, true);
		CHECK(size1[0] == doctest::Approx(1.0f / 1920.0f));
		CHECK(size1[1] == doctest::Approx(1.0f / 1080.0f));
		CHECK(size2[0] == doctest::Approx(2.0f / 1920.0f));
		CHECK(size2[1] == doctest::Approx(2.0f / 1080.0f));
		const std::array<float, 4> near_plane =
				emitter_near_plane({ 0.1f, 0.2f, 0.3f }, LookVec3{ 10.0f, 20.0f, 30.0f });
		CHECK(near_plane[0] == doctest::Approx(-0.1f));
		CHECK(near_plane[1] == doctest::Approx(-0.2f));
		CHECK(near_plane[2] == doctest::Approx(-0.3f));
		CHECK(near_plane[3] == doctest::Approx(0.1f * 10.0f + 0.2f * 20.0f + 0.3f * 30.0f));
		CHECK(emitter_pixel_shader_id(0) == 0u);
		CHECK(emitter_pixel_shader_id(1) == 4u);
		CHECK(emitter_pixel_shader_id(2) == 2u);
		CHECK(emitter_pixel_shader_id(4) == 1u);
		CHECK(emitter_pixel_shader_id(8) == 8u);
		CHECK(emitter_pixel_shader_id(5) == 5u);
		CHECK(emitter_pixel_shader_id(10) == 10u);
		CHECK(emitter_pixel_shader_id(15) == 15u);
	}

	TEST_CASE("render.programs.unit: the outdoor light's hemisphere globals are engine constants, and the vertex stage "
			  "reads clip w and the transparent fade") {
		const std::vector<uint8_t> ps_blob = hemisphere_pixel_program(1), vs_blob = fade_vertex_program();
		bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(ps.ok());
		REQUIRE(vs.ok());
		const std::vector<uint32_t> formats = { 10 };
		const std::vector<VertexInputLanes> lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		ProgramRequest request;
		request.pixel = &*ps;
		request.vertex = &*vs;
		request.vertex_formats = formats;
		request.vertex_lanes = lanes;
		request.target = ProgramTarget::Forward;
		bf3::core::Result<TranslatedProgram> t = translate_program(request);
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		REQUIRE(t->constants.size() == 3);
		CHECK(t->constants[0].uniform == "x0_1");
		CHECK(t->constants[0].lanes[1].value == "outdoorLightHemisphereDir");
		CHECK(t->constants[0].lanes[1].component == 1);
		CHECK(t->constants[0].lanes[1].engine);
		CHECK(t->constants[0].lanes[0].value.empty());
		CHECK(t->constants[1].lanes[2].value == "outdoorLightTopColor");
		CHECK(t->constants[2].lanes[0].value == "outdoorLightBottomColor");
		const std::string &code = t->code;
		CHECK(code.find("uniform vec4 x0_2;") != std::string::npos);
		CHECK(code.find("vec4 cb0_1 = vec4(0.0, x0_1.y, 0.0, 0.0);") != std::string::npos);
		CHECK(code.find("vec4 cb0_18 = vec4((PROJECTION_MATRIX * VIEW_MATRIX)[0][3], (PROJECTION_MATRIX * "
						"VIEW_MATRIX)[1][3], (PROJECTION_MATRIX * VIEW_MATRIX)[2][3], dot(vec4(CAMERA_POSITION_WORLD, "
						"1.0), vec4((PROJECTION_MATRIX * VIEW_MATRIX)[0][3], (PROJECTION_MATRIX * VIEW_MATRIX)[1][3], "
						"(PROJECTION_MATRIX * VIEW_MATRIX)[2][3], (PROJECTION_MATRIX * VIEW_MATRIX)[3][3])));") !=
				std::string::npos);
		CHECK(code.find("global uniform vec3 bf3_transparent_fade;") != std::string::npos);
		CHECK(code.find("vec4 cb0_21 = vec4(bf3_transparent_fade.x, bf3_transparent_fade.y, bf3_transparent_fade.z, "
						"0.0);") != std::string::npos);
		CHECK(code.find("vec4 v1 = vec4(0.0, 0.0, 0.0, vso1.w);") != std::string::npos);
		for (std::string_view name : kEngineGlobals) {
			CHECK_MESSAGE(look_engine_global(LookEnvState{}, name).has_value(), name);
		}
		LookEnvState state;
		state.outdoor_sky = { 0.25f, 0.5f, 0.75f };
		CHECK(look_engine_global(state, "outdoorLightTopColor") == std::array<float, 4>{});
		state.light = true;
		CHECK(look_engine_global(state, "outdoorLightTopColor") == std::array<float, 4>{ 0.25f, 0.5f, 0.75f, 0.0f });
		for (std::string_view name : kWaterGlobals) {
			CHECK_MESSAGE(look_engine_global(LookEnvState{}, name).has_value(), name);
		}
		state.sun_rotation_x = 90.0f;
		state.sun_rotation_y = 0.0f;
		state.sun_color = { 1.0f, 2.0f, 3.0f };
		state.sun_specular_scale = 2.0f;
		state.static_envmap_scale = 4.0f;
		state.sky_envmap_8bit_scale = 0.25f;
		const std::optional<std::array<float, 4>> to_sun = look_engine_global(state, "outdoorLightDir");
		REQUIRE(to_sun.has_value());
		CHECK((*to_sun)[0] == doctest::Approx(1.0f));
		CHECK((*to_sun)[1] == doctest::Approx(0.0f));
		CHECK((*to_sun)[2] == doctest::Approx(0.0f).epsilon(1e-6));
		CHECK(look_engine_global(state, "outdoorLightKeySpecularColorAndHemisphereVisibility") ==
				std::array<float, 4>{ 1.0f, 2.0f, 3.0f, 1.0f });
		// SOURCE: notes R18-EN-skyenvmap E4.2 and TV3: the inverse is 1 / SkyEnvmap8BitTexScale, not the static
		// envmap scale.
		CHECK(look_engine_global(state, "outdoorLightSkyEnvmap8BitTexInvScale") ==
				std::array<float, 4>{ 4.0f, 0.0f, 0.0f, 0.0f });
		// SOURCE: notes R17-EN-forward-params P3 and checker C3: a transparent-list draw reads the light pass's
		// hemisphere globals.
		request.transparent_list = true;
		bf3::core::Result<TranslatedProgram> listed = translate_program(request);
		REQUIRE_MESSAGE(listed.ok(), (listed.ok() ? std::string() : listed.error().message));
		CHECK(listed->constants.empty());
		CHECK(listed->code.find("global uniform vec3 bf3_hemisphere_direction;") != std::string::npos);
		CHECK(listed->code.find("vec4 cb0_1 = vec4(0.0, bf3_hemisphere_direction.y, 0.0, 0.0);") != std::string::npos);
		CHECK(listed->code.find("fog_disabled") != std::string::npos);
		CHECK(code.find("fog_disabled") == std::string::npos);
		request.transparent_list = false;
		const std::vector<uint8_t> other_blob = hemisphere_pixel_program(0);
		bf3::core::Result<dxbc::Program> other = dxbc::parse(other_blob);
		REQUIRE(other.ok());
		request.pixel = &*other;
		bf3::core::Result<TranslatedProgram> refused = translate_program(request);
		REQUIRE(!refused.ok());
		CHECK(refused.error().message == "$Globals.outdoorLightDir");
		// SOURCE: notes R17-EN-forward-params "Short answer" and checker C1, C2: the outdoor block is the view's, the
		// same for every forward draw.
		request.transparent_list = true;
		request.engine_globals = {};
		bf3::core::Result<TranslatedProgram> block = translate_program(request);
		REQUIRE_MESSAGE(block.ok(), (block.ok() ? std::string() : block.error().message));
		CHECK(block->constants.empty());
		CHECK(block->code.find("global uniform vec4 bf3_outdoor_light_dir;") != std::string::npos);
		CHECK(block->code.find("vec4 cb0_0 = vec4(0.0, bf3_outdoor_light_dir.y, 0.0, 0.0);") != std::string::npos);
	}

	TEST_CASE("render.programs.unit: a program's if, else and endif translate; a value written in one arm stays live "
			  "through the other, and a branch that writes nothing used is dropped") {
		const std::vector<uint8_t> ps_blob = container({ { "RDEF", rdef({ { "texture_Texture", 2, 1 } }, nullptr, {}) },
				{ "ISGN", signature({ { "SV_Position", 0, 1, 0, 0xF }, { "TEXCOORD", 0, 0, 1, 0xF } }) },
				{ "OSGN", signature({ { "SV_Target", 0, 0, 0, 0xF } }) },
				{ "SHDR",
						code_chunk(0, 3,
								{ ins(54, { dst(kTemp, 0, 0x1), src(kInput, 1, swz(2, 2, 2, 2)) }),
										ins(54, { dst(kTemp, 1, 0xF), imm(0.25f, 0.25f, 0.25f, 0.25f) }),
										ins(31 | 1u << 18, { src(kTemp, 0, swz(0, 0, 0, 0)) }),
										ins(69,
												{ dst(kTemp, 1, 0xF), src(kInput, 1, swz(0, 1, 0, 0)),
														src(kResource, 1), sampler(0) }),
										ins(54, { dst(kTemp, 2, 0xF), imm(1.0f, 1.0f, 1.0f, 1.0f) }), ins(18, {}),
										ins(54, { dst(kTemp, 1, 0x1), imm(0.5f, 0.5f, 0.5f, 0.5f) }), ins(21, {}),
										ins(31 | 1u << 18, { src(kTemp, 0, swz(0, 0, 0, 0)) }),
										ins(54, { dst(kTemp, 2, 0xF), imm(0.0f, 0.0f, 0.0f, 0.0f) }), ins(21, {}),
										ins(54, { dst(kOutput, 0, 0xF), src(kTemp, 1) }) }) } });
		const std::vector<uint8_t> vs_blob = world_vertex_program();
		bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(ps.ok());
		REQUIRE(vs.ok());
		const std::vector<uint32_t> formats = { 10 };
		const std::vector<VertexInputLanes> lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		const std::vector<uint32_t> bound = { 1 };
		ProgramRequest request;
		request.pixel = &*ps;
		request.vertex = &*vs;
		request.vertex_formats = formats;
		request.vertex_lanes = lanes;
		request.bound_textures = bound;
		request.target = ProgramTarget::Forward;
		bf3::core::Result<TranslatedProgram> t = translate_program(request);
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		const std::string &code = t->code;
		CHECK(code.find("r1.xyzw = ((vec4(0.25, 0.25, 0.25, 0.25))).xyzw;") != std::string::npos);
		const size_t test = code.find("if ((r0.xxxx).x != 0.0) {");
		REQUIRE(test != std::string::npos);
		CHECK(code.find("if (", test + 1) == std::string::npos);
		CHECK(code.find("texture(t1, ") != std::string::npos);
		CHECK(code.find("} else {") != std::string::npos);
		CHECK(code.find("r1.x = ((vec4(0.5, 0.5, 0.5, 0.5))).x;") != std::string::npos);
		CHECK(code.find("r2.xyzw = ") == std::string::npos);
		CHECK(code.find("r0.x = ") != std::string::npos);
	}

	TEST_CASE("render.programs.unit: a transparent-list draw samples the view's sky envmap, through its sRGB view by "
			  "the bound texture's flag when the solution asks for sRGB views") {
		const std::vector<uint8_t> ps_blob = cube_pixel_program(std::string(kSkyEnvmapBinding)),
								   vs_blob = world_vertex_program();
		bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(ps.ok());
		REQUIRE(vs.ok());
		const std::vector<uint32_t> formats = { 10 };
		const std::vector<VertexInputLanes> lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
		ProgramRequest request;
		request.pixel = &*ps;
		request.vertex = &*vs;
		request.vertex_formats = formats;
		request.vertex_lanes = lanes;
		request.target = ProgramTarget::Forward;
		request.transparent_list = true;
		bf3::core::Result<TranslatedProgram> raw = translate_program(request);
		REQUIRE_MESSAGE(raw.ok(), (raw.ok() ? std::string() : raw.error().message));
		CHECK(raw->textures.empty());
		CHECK(raw->cubes.empty());
		CHECK(raw->code.find("global uniform samplerCube bf3_sky_envmap : filter_linear_mipmap;") != std::string::npos);
		CHECK(raw->code.find("r0.xyzw = (texture(bf3_sky_envmap, (r1.xyzx).xyz).xyzw).xyzw;") != std::string::npos);
		CHECK(raw->code.find("bf3_sky_envmap_srgb") == std::string::npos);
		request.sky_envmap_srgb_views = true;
		bf3::core::Result<TranslatedProgram> views = translate_program(request);
		REQUIRE_MESSAGE(views.ok(), (views.ok() ? std::string() : views.error().message));
		CHECK(views->code.find("global uniform samplerCube bf3_sky_envmap_srgb_view : source_color, "
							   "filter_linear_mipmap;") != std::string::npos);
		CHECK(views->code.find("global uniform float bf3_sky_envmap_srgb;") != std::string::npos);
		CHECK(views->code.find("r0.xyzw = (mix(texture(bf3_sky_envmap, (r1.xyzx).xyz).xyzw, "
							   "texture(bf3_sky_envmap_srgb_view, (r1.xyzx).xyz).xyzw, bf3_sky_envmap_srgb)).xyzw;") !=
				std::string::npos);
		request.viewmodel = true;
		bf3::core::Result<TranslatedProgram> lens = translate_program(request);
		REQUIRE_MESSAGE(lens.ok(), (lens.ok() ? std::string() : lens.error().message));
		CHECK(lens->code.find(viewmodel_projection_uniforms()) != std::string::npos);
		CHECK(lens->code.find(viewmodel_projection()) != std::string::npos);
		CHECK(views->code.find("fov_override") == std::string::npos);
		request.viewmodel = false;
		request.transparent_list = false;
		bf3::core::Result<TranslatedProgram> material = translate_program(request);
		REQUIRE(!material.ok());
	}

	TEST_CASE("render.programs.unit: instance vectors are the world rows, and a part's shown branch is the vertex "
			  "stage") {
		const std::vector<uint8_t> ps_blob = world_pixel_program(), vs_blob = instanced_vertex_program();
		bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(ps.ok());
		REQUIRE(vs.ok());
		CHECK(dxbc::format_instruction(vs->code[1]) ==
				"lt r0.x, l(0.000000, 0.000000, 0.000000, 0.000000), cb0[1+rel].xxxx");
		CHECK(dxbc::format_instruction(vs->code[7]) == "ld r2.xyzw, r1.xxxx, t0.xyzw");
		const std::vector<uint32_t> formats = { 10, 10 };
		const std::vector<VertexInputLanes> lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } },
			{ { { 50, 0 }, { 50, 1 }, { 50, 2 }, { 50, 3 } } } };
		const std::vector<uint32_t> bound = { 1 };
		ProgramRequest request;
		request.pixel = &*ps;
		request.vertex = &*vs;
		request.vertex_formats = formats;
		request.vertex_lanes = lanes;
		request.bound_textures = bound;
		bf3::core::Result<TranslatedProgram> t = translate_program(request);
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		const std::string &code = t->code;
		CHECK(code.find("r4.xyzw = (vec4(MODEL_MATRIX[0][2], MODEL_MATRIX[1][2], MODEL_MATRIX[2][2], "
						"MODEL_MATRIX[3][2]).xyzw).xyzw;") != std::string::npos);
		CHECK(code.find("o1.z = (vec4(dot((r5.xyzw), (r4.xyzw)))).z;") != std::string::npos);
		const size_t vertex_at = code.find("void vertex()");
		REQUIRE(vertex_at != std::string::npos);
		const std::string stage = code.substr(vertex_at, code.find("void fragment()") - vertex_at);
		CHECK(stage.find("if") == std::string::npos);
		CHECK(stage.find("r3.") == std::string::npos);
		CHECK(code.find("vec4(0.0, 0.0, 0.0, 0.0)") == std::string::npos);
		CHECK(code.find("cb0_") == std::string::npos);
		std::vector<uint8_t> hidden = vs_blob;
		const std::vector<uint8_t> lt =
				words(ins(49, { dst(kTemp, 0, 0x1), imm(0, 0, 0, 0), cb_relative(0, 1, 0, 0) }));
		const std::vector<uint8_t> ge =
				words(ins(29, { dst(kTemp, 0, 0x1), imm(0, 0, 0, 0), cb_relative(0, 1, 0, 0) }));
		const auto at = std::search(hidden.begin(), hidden.end(), lt.begin(), lt.end());
		REQUIRE(at != hidden.end());
		std::copy(ge.begin(), ge.end(), at);
		bf3::core::Result<dxbc::Program> other = dxbc::parse(hidden);
		REQUIRE(other.ok());
		request.vertex = &*other;
		bf3::core::Result<TranslatedProgram> refused = translate_program(request);
		REQUIRE(!refused.ok());
		CHECK(refused.error().message.find("vertex program branches on if_nz r0") != std::string::npos);
	}

	TEST_CASE(
			"render.programs.unit: ieq of a comparison mask and zero is its negation; of anything else it is refused") {
		const std::vector<uint8_t> vs_blob = layer_vertex_program();
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(vs.ok());
		const std::vector<uint32_t> formats = { 10, kDxgiR16G16Float };
		const std::vector<uint32_t> bound = { 1, 2 };
		for (uint32_t mask_reg : { 0u, 1u }) {
			const std::vector<uint8_t> ps_blob = cutout_pixel_program(mask_reg);
			bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
			REQUIRE(ps.ok());
			CHECK(dxbc::format_instruction(ps->code[2]) ==
					"ieq r0.x, r0.xxxx, l(0.000000, 0.000000, 0.000000, 0.000000)");
			ProgramRequest request;
			request.pixel = &*ps;
			request.vertex = &*vs;
			request.vertex_formats = formats;
			request.bound_textures = bound;
			bf3::core::Result<TranslatedProgram> t = translate_program(request);
			if (mask_reg == 0) {
				REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
				CHECK(t->code.find("r0.x = (vec4(equal(r0.xxxx, vec4(0.0)))).x;") != std::string::npos);
				CHECK(t->code.find("if ((r0.xxxx).x != 0.0) { discard; }") != std::string::npos);
			} else {
				REQUIRE(!t.ok());
				CHECK(t.error().message.find("ieq of what is not a comparison mask") != std::string::npos);
			}
		}
	}

	TEST_CASE("render.programs.unit: a texture read only by single channels is a mask, and texture usage picks the UV "
			  "set") {
		const std::vector<uint8_t> ps_blob = layer_pixel_program(), vs_blob = layer_vertex_program();
		bf3::core::Result<dxbc::Program> ps = dxbc::parse(ps_blob);
		bf3::core::Result<dxbc::Program> vs = dxbc::parse(vs_blob);
		REQUIRE(ps.ok());
		REQUIRE(vs.ok());
		const std::vector<uint32_t> formats = { 10, kDxgiR16G16B16A16Float };
		const std::vector<uint32_t> bound = { 1, 2, 3 };
		ProgramAnalysis analysis;
		ProgramRequest request;
		request.pixel = &*ps;
		request.vertex = &*vs;
		request.vertex_formats = formats;
		request.bound_textures = bound;
		request.texture_usage = [](uint32_t) { return kUsageTexCoord1; };
		request.analysis = &analysis;
		bf3::core::Result<TranslatedProgram> t = translate_program(request);
		REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
		CHECK(t->code.find("vec4 v2 = vec4((UV2.x * 1.0 + 0.0), (UV2.y * 1.0 + 0.0), 0.0, 0.0);") != std::string::npos);
		CHECK(analysis.sliced);
		CHECK(analysis.textures == std::vector<uint32_t>{ 1, 2, 3 });
		CHECK(analysis.mask_only == std::vector<uint32_t>{ 1 });
		const std::vector<uint32_t> colour = { 10, kDxgiB8G8R8A8Unorm };
		request.vertex_formats = colour;
		request.texture_usage = nullptr;
		bf3::core::Result<TranslatedProgram> c = translate_program(request);
		REQUIRE(c.ok());
		CHECK(c->code.find("vec4 v2 = vec4((COLOR.z * 1.0 + 0.0), (COLOR.y * 1.0 + 0.0), 0.0, 0.0);") !=
				std::string::npos);
	}

	TEST_CASE("render.programs.unit: a forward draw prefers a non-instanced exact variant, then an instanced exact one, "
			  "then a mismatched fallback") {
		using F = bf3::core::res::TextureFormat;
		const auto solution = [](const char *p_texture, uint8_t p_lighting, bool p_instanced) {
			ShaderSolution s;
			s.surface_type = SurfaceShaderType::Transparent;
			s.pass = 0;
			s.object_lighting = p_lighting;
			s.pixel_program = std::make_shared<const std::vector<uint8_t>>(decal_pixel_program());
			auto vertex = std::make_shared<ShaderVertexProgram>();
			vertex->bytes = p_instanced ? instanced_vertex_program() : world_vertex_program();
			if (p_instanced) {
				vertex->element_formats = { 10, 10 };
				vertex->element_lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } },
					{ { { 50, 0 }, { 50, 1 }, { 50, 2 }, { 50, 3 } } } };
			} else {
				vertex->element_formats = { 10 };
				vertex->element_lanes = { { { { 1, 0 }, { 1, 1 }, { 1, 2 }, { 9, 0 } } } };
			}
			s.vertex_program = vertex;
			auto constants = std::make_shared<ShaderConstants>();
			constants->textures = { { 1, p_texture } };
			s.pixel_constants = constants;
			return s;
		};
		const auto resolve_forward = [](std::vector<ShaderSolution> p_solutions, LookLighting p_lighting) {
			ShaderDatabase db;
			SurfaceShader shader;
			shader.name_hash = bf3::core::ebx_name_hash("levels/t/fwd");
			shader.surface_type = SurfaceShaderType::Transparent;
			shader.solutions = std::move(p_solutions);
			db.shaders.push_back(std::move(shader));
			std::map<std::string, LookResolver::HeaderInfo> headers;
			for (const char *name : { "levels/t/a_d", "levels/t/b_d", "levels/t/c_d", "levels/t/d_d" }) {
				headers[name] = { bf3::core::res::TextureKind::Texture2D, F::Dxt1 };
			}
			LookResolver resolver(ShaderLookup(std::move(db)), headers);
			MaterialSlot slot;
			slot.shader = "levels/t/fwd";
			return resolver.resolve(slot, "levels/t/fwd_mesh", LookPrograms::Deferred, p_lighting);
		};
		const LookMaterial mismatch_then_exact =
				resolve_forward({ solution("levels/t/a_d", 0, false), solution("levels/t/b_d", 1, true) },
						LookLighting::LightProbe);
		CHECK(mismatch_then_exact.lighting == LookLighting::LightProbe);
		CHECK(mismatch_then_exact.graph_textures == std::vector<std::string>{ "levels/t/b_d" });
		const LookMaterial instanced_then_plain =
				resolve_forward({ solution("levels/t/c_d", 1, true), solution("levels/t/d_d", 1, false) },
						LookLighting::LightProbe);
		CHECK(instanced_then_plain.lighting == LookLighting::LightProbe);
		CHECK(instanced_then_plain.graph_textures == std::vector<std::string>{ "levels/t/d_d" });
		const LookMaterial fallback =
				resolve_forward({ solution("levels/t/a_d", 1, false) }, LookLighting::LightMap);
		CHECK(fallback.lighting == LookLighting::LightProbe);
		CHECK(fallback.graph_textures == std::vector<std::string>{ "levels/t/a_d" });
	}
}

namespace {

constexpr const char *kCensusLevels[] = { "MP_001", "MP_003", "MP_007", "MP_011", "MP_012", "MP_013", "MP_017",
	"MP_018", "MP_Subway", "XP1_001", "XP1_002", "XP1_003", "XP1_004", "XP2_Factory", "XP2_Office", "XP2_Palace",
	"XP2_Skybar", "XP3_Alborz", "XP3_Desert", "XP3_Shield", "XP3_Valley", "XP4_FD", "XP4_Parl", "XP4_Quake",
	"XP4_Rubble", "XP5_001", "XP5_002", "XP5_003", "XP5_004" };
constexpr const char *kCensusMode = "TeamDeathMatchC0";
// SOURCE: notes R13-VG-vectors LV1 and LV2: the beech leaf atlas texel (756, 384) of mip 0, with vertex blue 1 and the
// note's Colorvariation (0.009, 0.006, 0).
constexpr std::string_view kBeechLeafAtlas = "levels/mp_007/props/mp_007_treebeechatlas_01_d";
constexpr uint32_t kBeechLeafTexelX = 756, kBeechLeafTexelY = 384;
constexpr float kLeafVariationWeight = 1.0f;
constexpr std::array<float, 3> kNoteColorVariation{ 0.009f, 0.006f, 0.0f };
constexpr std::string_view kBillboardTree = "mp_007_billboardtree_02";
constexpr const char *kPalaceEnvmap = "levels/xp2_palace/lighting/palaceenvmap_01";
constexpr float kEnvmapBrightShare = 0.95f;
constexpr float kEnvmapSunDegrees = 15.0f;
constexpr unsigned kCensusLanes = 4;
constexpr std::string_view kMaskColourLedger[] = {
	"architecture/shaders/facadepresetinterior_destrvolume_colorcontrol",
	"levels/xp5_001/objects/forestledge_01_top_alpha_normalfix",
	"levels/xp5_002/architecture/warehouse_02_xp5_002/ss_warehouse_02_destrvolume_xp5_002",
};
// WHY: the most opaque materials a level may draw on the generic path, so a family that gains its program stays off it.
constexpr std::pair<const char *, size_t> kGenericCeiling[] = { { "MP_001", 80 }, { "MP_003", 52 }, { "MP_007", 37 },
	{ "MP_011", 22 }, { "MP_012", 23 }, { "MP_013", 32 }, { "MP_017", 14 }, { "MP_018", 17 }, { "MP_Subway", 17 },
	{ "XP1_001", 40 }, { "XP1_002", 32 }, { "XP1_003", 31 }, { "XP1_004", 5 }, { "XP2_Factory", 1 },
	{ "XP2_Office", 19 }, { "XP2_Palace", 15 }, { "XP2_Skybar", 13 }, { "XP3_Alborz", 1 }, { "XP3_Desert", 10 },
	{ "XP3_Shield", 37 }, { "XP3_Valley", 12 }, { "XP4_FD", 21 }, { "XP4_Parl", 27 }, { "XP4_Quake", 14 },
	{ "XP4_Rubble", 25 }, { "XP5_001", 9 }, { "XP5_002", 11 }, { "XP5_003", 4 }, { "XP5_004", 8 } };
constexpr std::pair<const char *, std::string_view> kDrawnThroughPrograms[] = {
	{ "MP_007", "objects/signsborder_01/ss_led_signs_01" },
	{ "MP_007", "objects/signsborder_01/ss_led_signs_02" },
	{ "MP_017", "objects/airfield_runwaylights_01/ss_airfield_runwaylights_02" },
	{ "MP_007", "architecture/shaders/facadepreset2uvs" },
	{ "MP_Subway", "architecture/shaders/facadepreset2uvs" },
	{ "MP_018", "levels/mp_018/objects/rock01cluster_mp_018_shader" },
	{ "MP_018", "levels/mp_018/objects/rock_01b_mp_018_shader" },
	{ "MP_018", "levels/mp_018/objects/rock_01c_mp_018_shader" },
	{ "MP_018", "levels/mp_018/objects/rock_01d_mp_018_shader" },
	{ "MP_018", "levels/mp_018/objects/rock_01e_mp_018_shader" },
	{ "XP3_Alborz", "levels/mp_whitepeak/objects/rock_01_snow" },
	{ "XP3_Alborz", "levels/mp_whitepeak/objects/rock_01_wall_snow" },
	{ "XP3_Alborz", "levels/mp_whitepeak/objects/rock_01_wall_snow_lod" },
	{ "XP3_Desert", "levels/xp3_desert/objects/ss_backdropocean_fade" },
	{ "XP2_Skybar", "xp2/objects/skybarsigns/signs_shader" },
	{ "XP2_Palace", "xp2/objects/palacecourtyardground_01/ss_palacecourtyardground_01_water" },
	{ "XP2_Palace", "xp2/objects/palaceoldcellar/ss_cellarwall_01" },
	{ "XP2_Palace", "xp2/objects/cellarpoolarea_01/shaders/mosaictiles_1" },
	{ "MP_007", "levels/mp_007/props/m_mp007_waterwash_01" },
	{ "MP_Subway", "levels/mp_subway/messscattering/shader/mp_subway_grass_01" },
	{ "XP4_Quake", "levels/xp4_earthquake/terrain/shaders/asphalt_ms_ss" },
	{ "XP5_001", "levels/xp5_001/meshscatteringtypes/shaders/xp5_001_moorlandgrass01_" },
	{ "XP1_002", "levels/sp_tank/props/backdrop_wires_main" },
	{ "MP_Subway", "objects/shaders/proppreset_glass_emissive_cenvmap" },
	{ "XP2_Office", "objects/shaders/proppreset_glass_emissive_cenvmap" },
	{ "XP2_Factory", "levels/xp2_factory/objects/factory_decals_main" },
	{ "XP2_Factory", "levels/xp2_factory/objects/windowframe_glass_main_01" },
};

std::string ledger_name(const std::string &p_entry) {
	return p_entry.substr(0, p_entry.find(": "));
}

template <size_t N> bool in_ledger(const std::string_view (&p_ledger)[N], const std::string &p_name) {
	return std::find(std::begin(p_ledger), std::end(p_ledger), p_name) != std::end(p_ledger);
}

struct LevelCensus {
	std::string error;
	size_t drawn = 0, programs = 0, plain = 0, forward = 0, unclassified = 0;
	std::vector<std::string> mask_colours;
	std::vector<std::string> hidden;
	std::set<std::string> through_programs;
	GlobalProbe probe;
	size_t lit = 0, target3 = 0, blended_lit = 0;
	size_t decal_materials = 0, decal_programs = 0, decal_lit = 0, decal_target3 = 0, decal_unshaded = 0;
	size_t decal_branch = 0, decal_surface_light = 0;
	size_t decal_instances = 0, decal_light_mapped_instances = 0;
	size_t decal_submeshes = 0, decal_radiosity_submeshes = 0, decal_lod0_submeshes = 0, decal_lod0_radiosity = 0;
	size_t decal_light_mapped = 0, decal_light_mapped_variant = 0, decal_light_mapped_submeshes = 0;
	size_t decal_light_mapped_lod0_submeshes = 0, decal_light_mapped_radiosity = 0, decal_other_radiosity = 0;
	size_t static_meshes = 0, static_instances = 0, static_light_mapped_instances = 0;
	size_t light_mapped_static_slots = 0, light_mapped_no_variant_slots = 0, light_mapped_no_variant_cases = 0;
	size_t light_mapped_no_variant_instances = 0, light_mapped_decal_slots = 0;
	size_t static_slot_cases = 0, static_no_variant_cases = 0;
	size_t c1_cases = 0, c1_slots = 0, c1_instances = 0;
	size_t forward_no_lm_cases = 0, forward_no_lm_slots = 0, forward_no_lm_instances = 0;
	size_t missing_cases = 0, missing_slots = 0, missing_instances = 0;
	size_t empty_cases = 0, empty_slots = 0, empty_instances = 0;
	size_t other_no_lm_cases = 0, other_no_lm_slots = 0, other_no_lm_instances = 0;
	std::vector<std::string> light_map_slot_rows;
	std::vector<std::string> static_light_map_rows;
	std::vector<std::string> c1_rows;
	std::vector<std::string> destrvertex_rows;
	std::vector<std::string> tracked_slot_rows;
	std::vector<std::string> sky_kept;
	std::vector<std::string> blended_kept;
	std::map<std::string, bool> envmap_srgb;
	std::vector<std::string> occluded;
	PlacedDecalStats decals;
	std::vector<std::pair<std::string, std::string>> decal_refusals;
	std::vector<std::string> decal_rows;
};

LevelCensus level_census(const std::shared_ptr<bf3::core::Install> &p_install, const char *p_level) {
	using namespace bf3::core;
	LevelCensus out;
	Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(p_install, p_level, kCensusMode);
	if (!loaded) {
		out.error = loaded.error().message;
		return out;
	}
	Result<std::unique_ptr<level::World>> world = level::World::traverse(**loaded);
	if (!world) {
		out.error = world.error().message;
		return out;
	}
	Result<level::MeshCensus> census = level::mesh_census(**loaded, **world);
	if (!census) {
		out.error = census.error().message;
		return out;
	}
	Result<LevelScenePlan> plan = plan_level_scene(**loaded, **world, *census);
	if (!plan) {
		out.error = plan.error().message;
		return out;
	}
	out.probe = plan->probe;
	std::vector<const LookEnvState *> states{ &plan->look_environment.base };
	for (const LookArea &a : plan->look_environment.areas) {
		states.push_back(&a.state);
	}
	for (const LookLogicEnvironment &l : plan->look_environment.logic) {
		states.push_back(&l.state);
	}
	for (const LookEnvState *s : states) {
		if (s->static_envmap.empty() || out.envmap_srgb.count(s->static_envmap) != 0) {
			continue;
		}
		Result<res::RawRes> raw = res::read_raw_res((*loaded)->mount(), s->static_envmap);
		res::DxTexture texture;
		if (raw && raw->res_type == res::kResTypeDxTexture && res::DxTexture::parse(raw->bytes(), texture).ok() &&
				texture.kind == res::TextureKind::Cube) {
			out.envmap_srgb[s->static_envmap] = texture.is_srgb();
		} else {
			out.error = s->static_envmap + " is not a cube texture";
			return out;
		}
	}
	out.decals = plan->placed_decals.stats;
	out.decal_refusals = plan->placed_decals.refused;
	std::vector<size_t> mesh_instances(plan->meshes.size(), 0), mesh_light_mapped(plan->meshes.size(), 0);
	for (const SceneInstancePlan &inst : plan->instances) {
		if (inst.mesh >= plan->meshes.size()) {
			continue;
		}
		++mesh_instances[inst.mesh];
		mesh_light_mapped[inst.mesh] += inst.light_map ? 1 : 0;
	}
	std::map<std::string, std::optional<bf3::core::res::MeshSet>> decal_mesh_sets;
	const auto mesh_set_of = [&](const std::string &p_res) -> const bf3::core::res::MeshSet * {
		auto found = decal_mesh_sets.find(p_res);
		if (found == decal_mesh_sets.end()) {
			bf3::core::Result<bf3::core::res::LoadedMeshSet> loaded_mesh =
					bf3::core::res::load_mesh_set((*loaded)->mount(), p_res);
			std::optional<bf3::core::res::MeshSet> value;
			if (loaded_mesh) {
				value = std::move(loaded_mesh->mesh);
			}
			found = decal_mesh_sets.emplace(p_res, std::move(value)).first;
		}
		return found->second ? &*found->second : nullptr;
	};
	std::vector<bool> used(plan->materials.size(), false);
	for (const SceneMeshPlan &m : plan->meshes) {
		for (uint32_t s : m.surface_materials) {
			if (s < used.size()) {
				used[s] = true;
			}
		}
	}
	for (size_t i = 0; i < plan->materials.size(); ++i) {
		const SceneMaterialPlan &mat = plan->materials[i];
		if (!used[i] || !mat.look) {
			continue;
		}
		++out.drawn;
		if (mat.look->shader_decal) {
			++out.decal_materials;
			const std::string decal_code = mat.program >= 0 ? plan->programs[size_t(mat.program)]->translated.code
															: look_generic_code(look_generic_index(mat, false));
			out.decal_programs += mat.program >= 0 ? 1 : 0;
			out.decal_lit += uses_light_pass(decal_code) ? 1 : 0;
			out.decal_target3 += replaces_sky_ambient(decal_code) ? 1 : 0;
			out.decal_unshaded += unshaded(decal_code) ? 1 : 0;
			out.decal_branch += decal_code.find(surface_light_map_branch()) != std::string::npos ? 1 : 0;
			out.decal_surface_light += decal_code.find("bf3_decal_surface_n") != std::string::npos &&
					decal_code.find(surface_light_vertex()) != std::string::npos &&
					decal_code.find("decal_cover") != std::string::npos ? 1 : 0;
			size_t instances = 0, mapped = 0, submeshes = 0, radiosity = 0, lod0_submeshes = 0, lod0_radiosity = 0;
			for (size_t mi = 0; mi < plan->meshes.size(); ++mi) {
				const SceneMeshPlan &m = plan->meshes[mi];
				if (std::find(m.surface_materials.begin(), m.surface_materials.end(), uint32_t(i)) ==
						m.surface_materials.end()) {
					continue;
				}
				instances += mesh_instances[mi];
				mapped += mesh_light_mapped[mi];
				const bf3::core::res::MeshSet *set = mesh_set_of(plan->requests[m.request].res);
				if (set == nullptr) {
					continue;
				}
				for (size_t l = 0; l < set->lods.size(); ++l) {
					for (const bf3::core::res::MeshSubset &sub : set->lods[l].subsets) {
						if (sub.material_index >= m.surface_materials.size() ||
								m.surface_materials[sub.material_index] != i) {
							continue;
						}
						const bool has_radiosity =
								sub.declaration.find(bf3::core::res::VertexUsage::RadiosityTexCoord) != nullptr;
						++submeshes;
						radiosity += has_radiosity ? 1 : 0;
						if (l == 0) {
							++lod0_submeshes;
							lod0_radiosity += has_radiosity ? 1 : 0;
						}
					}
				}
			}
			out.decal_instances += instances;
			out.decal_light_mapped_instances += mapped;
			out.decal_submeshes += submeshes;
			out.decal_radiosity_submeshes += radiosity;
			out.decal_lod0_submeshes += lod0_submeshes;
			out.decal_lod0_radiosity += lod0_radiosity;
			out.decal_light_mapped_lod0_submeshes += mapped > 0 ? lod0_submeshes : 0;
			if (mapped > 0) {
				++out.decal_light_mapped;
				out.decal_light_mapped_variant += mat.look->light_map_variant ? 1 : 0;
				out.decal_light_mapped_submeshes += submeshes;
				out.decal_light_mapped_radiosity += radiosity;
			} else {
				out.decal_other_radiosity += radiosity;
			}
			out.decal_rows.push_back(p_level + std::string(" ") + to_lower_ascii(mat.slot.shader) + ": " +
					std::to_string(mapped) + " of " + std::to_string(instances) + " instances light-mapped; " +
					std::to_string(lod0_submeshes) + " LOD0 submeshes, " + std::to_string(lod0_radiosity) +
					" with RadiosityTexCoord (" + std::to_string(radiosity) + " of " + std::to_string(submeshes) +
					" over all LODs); program " + std::to_string(mat.program) + ", " +
					(unshaded(decal_code) ? "unshaded" : "lit"));
		}
		const std::string code = mat.program >= 0 ? plan->programs[size_t(mat.program)]->translated.code
												  : look_generic_code(look_generic_index(mat, false));
		// WHY: only a transparent surface shader draws in the forward pass, which writes no target 3.
		if (uses_light_pass(code)) {
			++out.lit;
			if (code.find(kLightPassRenderMode) == std::string::npos) {
				out.occluded.push_back(to_lower_ascii(mat.slot.shader));
			}
			if (replaces_sky_ambient(code)) {
				++out.target3;
			} else if (mat.blend && mat.look && mat.look->shader_transparent && !mat.look->shader_decal) {
				++out.blended_lit;
				out.blended_kept.push_back(to_lower_ascii(mat.slot.shader) + ": " + mat.look->graph_refusal);
			} else {
				out.sky_kept.push_back(to_lower_ascii(mat.slot.shader));
			}
		}
		if (mat.program >= 0) {
			++out.programs;
			out.through_programs.insert(
					to_lower_ascii(mat.slot.variation_shader.empty() ? mat.slot.shader : mat.slot.variation_shader));
			out.forward += mat.blend ? 1 : 0;
			continue;
		}
		out.plain += mat.look->graph_plain ? 1 : 0;
		out.unclassified +=
				!mat.blend && !mat.glass && !mat.look->graph_refusal.empty() && !mat.look->graph_mask_colour ? 1 : 0;
		if (!mat.blend && !mat.glass && mat.look->graph_mask_colour) {
			out.mask_colours.push_back(
					to_lower_ascii(mat.slot.variation_shader.empty() ? mat.slot.shader : mat.slot.variation_shader) +
					": " + mat.look->graph_refusal);
		}
	}
	for (size_t mi = 0; mi < plan->meshes.size(); ++mi) {
		const SceneMeshPlan &mesh = plan->meshes[mi];
		if (mesh.enlighten_type != EnlightenType::Static) {
			continue;
		}
		++out.static_meshes;
		out.static_instances += mesh_instances[mi];
		out.static_light_mapped_instances += mesh_light_mapped[mi];
		// SOURCE: notes R21-EN-forward32 A3 and checker 4, 7: a composite Static plain draw never sets the light-map
		// slot; its instances draw the probe variant even when the entity has a light-map entry.
		const size_t draw_mapped = mesh.composite ? 0 : mesh_light_mapped[mi];
		bool mesh_no_variant = false, mesh_c1 = false, mesh_forward = false, mesh_missing = false,
			 mesh_empty = false, mesh_other = false;
		for (uint32_t mat_index : mesh.surface_materials) {
			if (mat_index == kSceneUndrawnMaterial || mat_index >= plan->materials.size()) {
				continue;
			}
			const SceneMaterialPlan &mat = plan->materials[mat_index];
			if (!mat.look || !mat.look->drawn) {
				continue;
			}
			const bool decal = mat.look->shader_decal;
			bool has_light_map = false;
			const char *kind = "deferred";
			if (decal) {
				kind = "decal";
				has_light_map = true;
			} else if (!mat.look->shader_in_database) {
				kind = mat.slot.shader.empty() ? "empty" : "missing";
			} else if (mat.look->shader_transparent) {
				kind = "forward";
				has_light_map = mat.program >= 0 && size_t(mat.program) < plan->programs.size() &&
						plan->programs[size_t(mat.program)]->translated.code.find(std::string(kLightMapLumaGlobal)) !=
								std::string::npos;
			} else if (!mat.look->gbuffer_lanes) {
				kind = "other";
			} else {
				has_light_map = mat.look->light_map_variant;
			}
			if (draw_mapped > 0) {
				if (decal) {
					out.light_mapped_decal_slots += draw_mapped;
				} else {
					out.light_mapped_static_slots += draw_mapped;
					if (!has_light_map) {
						out.light_mapped_no_variant_slots += draw_mapped;
						++out.light_mapped_no_variant_cases;
						mesh_no_variant = true;
						const std::string k(kind);
						if (k == "deferred") {
							++out.c1_cases;
							out.c1_slots += draw_mapped;
							mesh_c1 = true;
						} else if (k == "forward") {
							++out.forward_no_lm_cases;
							out.forward_no_lm_slots += draw_mapped;
							mesh_forward = true;
						} else if (k == "missing") {
							++out.missing_cases;
							out.missing_slots += draw_mapped;
							mesh_missing = true;
						} else if (k == "empty") {
							++out.empty_cases;
							out.empty_slots += draw_mapped;
							mesh_empty = true;
						} else if (k == "other") {
							++out.other_no_lm_cases;
							out.other_no_lm_slots += draw_mapped;
							mesh_other = true;
						}
					}
				}
			}
			if (!decal) {
				++out.static_slot_cases;
				if (!has_light_map) {
					++out.static_no_variant_cases;
					std::string row = p_level + std::string(" ") + plan->requests[mesh.request].res + " '" +
							mat.slot.shader + "'";
					if (!mat.slot.variation_shader.empty() && mat.slot.variation_shader != mat.slot.shader) {
						row += " -> '" + mat.slot.variation_shader + "'";
					}
					row += std::string(" [") + kind + "] in_db=" + std::to_string(int(mat.look->shader_in_database)) +
							" gbuffer=" + std::to_string(int(mat.look->gbuffer_lanes)) + " instances=" +
							std::to_string(mesh_instances[mi]) + " light_mapped=" +
							std::to_string(mesh_light_mapped[mi]);
					out.static_light_map_rows.push_back(row);
					if (std::string_view(kind) == "deferred") {
						out.c1_rows.push_back(row);
					}
					if (mesh_light_mapped[mi] > 0) {
						out.light_map_slot_rows.push_back(row);
					}
				}
			}
			const std::string &res_name = plan->requests[mesh.request].res;
			if (res_name.find("rock_01wall") != std::string::npos ||
					res_name.find("storeroom_01") != std::string::npos) {
				std::string row = p_level + std::string(" ") + res_name + " '" + mat.slot.shader + "'";
				if (!mat.slot.variation_shader.empty() && mat.slot.variation_shader != mat.slot.shader) {
					row += " -> '" + mat.slot.variation_shader + "'";
				}
				row += std::string(" [") + kind + "] in_db=" + std::to_string(int(mat.look->shader_in_database)) +
						" light_map=" + std::to_string(int(has_light_map)) + " instances=" +
						std::to_string(mesh_instances[mi]) + " light_mapped=" + std::to_string(mesh_light_mapped[mi]);
				out.tracked_slot_rows.push_back(row);
			}
		}
		if (mesh_no_variant) {
			out.light_mapped_no_variant_instances += draw_mapped;
		}
		if (mesh_c1) {
			out.c1_instances += draw_mapped;
		}
		if (mesh_forward) {
			out.forward_no_lm_instances += draw_mapped;
		}
		if (mesh_missing) {
			out.missing_instances += draw_mapped;
		}
		if (mesh_empty) {
			out.empty_instances += draw_mapped;
		}
		if (mesh_other) {
			out.other_no_lm_instances += draw_mapped;
		}
	}
	for (size_t mi = 0; mi < plan->meshes.size(); ++mi) {
		const SceneMeshPlan &mesh = plan->meshes[mi];
		for (uint32_t mat_index : mesh.surface_materials) {
			if (mat_index == kSceneUndrawnMaterial || mat_index >= plan->materials.size()) {
				continue;
			}
			const SceneMaterialPlan &mat = plan->materials[mat_index];
			if (mat.slot.shader.find("destrvertex") == std::string::npos &&
					mat.slot.variation_shader.find("destrvertex") == std::string::npos) {
				continue;
			}
			std::string row = p_level + std::string(" ") + plan->requests[mesh.request].res + " " + mat.slot.shader;
			if (!mat.slot.variation_shader.empty() && mat.slot.variation_shader != mat.slot.shader) {
				row += " -> " + mat.slot.variation_shader;
			}
			row += " enlighten=" + std::to_string(int(mesh.enlighten_type)) + " instances=" +
					std::to_string(mesh_instances[mi]) + " light_mapped=" + std::to_string(mesh_light_mapped[mi]) +
					" drawn=" + std::to_string(int(mat.look && mat.look->drawn)) + " program=" +
					std::to_string(mat.program) + " light_map_variant=" +
					std::to_string(int(mat.look && mat.look->light_map_variant));
			out.destrvertex_rows.push_back(row);
		}
	}
	for (const SceneUndrawnMaterial &u : plan->undrawn) {
		if (!u.refusal.empty()) {
			out.hidden.push_back(to_lower_ascii(u.slot.shader) + ": " + u.refusal);
		}
	}
	return out;
}

}

TEST_SUITE("render-programs") {
	TEST_CASE(
			"render.programs: XP2_Palace's static envmap uploads as a six-face cube whose +Y face is the sky and whose "
			"brightest texels lie along the light's azimuth") {
		bf3::core::InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const bf3::core::InstallSnapshot before = reader.snapshot();
		bf3::core::Result<std::shared_ptr<bf3::core::Install>> install = bf3::core::Install::open(reader);
		REQUIRE(install.ok());
		bf3::core::Result<std::unique_ptr<bf3::core::level::LoadedLevel>> level =
				bf3::core::level::load_level(*install, "XP2_Palace", kCensusMode);
		REQUIRE_MESSAGE(level.ok(), (level.ok() ? std::string() : level.error().message));
		bf3::core::Result<std::unique_ptr<bf3::core::level::World>> world = bf3::core::level::World::traverse(**level);
		REQUIRE(world.ok());
		bf3::core::Result<LookEnvironment> env = read_look_environment((*level)->db(), **world);
		REQUIRE(env.ok());
		const bf3::core::Vec3 sun = look_frame_of(env->base).sun_direction;
		bf3::core::Result<bf3::core::res::LoadedTexture> cube =
				bf3::core::res::load_texture((*level)->mount(), kPalaceEnvmap);
		REQUIRE(cube.ok());
		CHECK(cube->texture.kind == bf3::core::res::TextureKind::Cube);
		bf3::core::Result<PreparedTexture> prepared = prepare_cube_texture(*cube, TextureRole::Data);
		REQUIRE_MESSAGE(prepared.ok(), (prepared.ok() ? std::string() : prepared.error().message));
		CHECK(prepared->faces == kCubeFaces);
		uint64_t face_bytes = 0;
		for (uint32_t i = 0, w = prepared->width, h = prepared->height; i < prepared->levels; ++i) {
			face_bytes += level_bytes(prepared->format, w, h);
			w = std::max(1u, w >> 1);
			h = std::max(1u, h >> 1);
		}
		CHECK(prepared->data.size() == face_bytes * kCubeFaces);
		CHECK(!prepare_texture(*cube, TextureRole::Data).ok());
		std::vector<bf3::core::res::MipSlice> mips;
		REQUIRE(cube->mips(mips).ok());
		std::array<double, kCubeFaces> mean{};
		std::vector<std::pair<float, bf3::core::Vec3>> lit;
		for (const bf3::core::res::MipSlice &m : mips) {
			std::vector<std::array<float, 4>> texels;
			if (m.mip != 0 || m.face >= kCubeFaces || !m.texels(cube->texture.format, texels)) {
				continue;
			}
			for (uint32_t y = 0; y < m.height; ++y) {
				for (uint32_t x = 0; x < m.width; ++x) {
					const std::array<float, 4> &t = texels[size_t(y) * m.width + x];
					const float luma = t[0] + t[1] + t[2];
					mean[m.face] += luma / double(m.width * m.height);
					const float u = 2.0f * (float(x) + 0.5f) / float(m.width) - 1.0f;
					const float v = 2.0f * (float(y) + 0.5f) / float(m.height) - 1.0f;
					const std::array<bf3::core::Vec3, kCubeFaces> faces{ bf3::core::Vec3{ 1.0f, -v, -u },
						bf3::core::Vec3{ -1.0f, -v, u }, bf3::core::Vec3{ u, 1.0f, v }, bf3::core::Vec3{ u, -1.0f, -v },
						bf3::core::Vec3{ u, -v, 1.0f }, bf3::core::Vec3{ -u, -v, -1.0f } };
					lit.emplace_back(luma, bf3::core::vec::normalize(faces[m.face]));
				}
			}
		}
		float brightest = 0.0f;
		for (const auto &[luma, d] : lit) {
			brightest = std::max(brightest, luma);
		}
		bf3::core::Vec3 toward{};
		size_t brightest_texels = 0;
		for (const auto &[luma, d] : lit) {
			if (luma >= kEnvmapBrightShare * brightest) {
				toward = bf3::core::vec::add(toward, d);
				++brightest_texels;
			}
		}
		toward = bf3::core::vec::normalize(toward);
		const float cosine = bf3::core::vec::dot(bf3::core::vec::normalize({ toward.x, 0.0f, toward.z }),
				bf3::core::vec::normalize({ sun.x, 0.0f, sun.z }));
		std::printf("render.programs envmap %s: %ux%u, %u levels, format %s; face means %.3f %.3f %.3f %.3f %.3f %.3f; "
					"%zu texels within %.2f of the brightest %.3f toward (%.3f, %.3f, %.3f), %.1f deg in azimuth from "
					"the light direction\n",
				kPalaceEnvmap, prepared->width, prepared->height, prepared->levels, gpu_format_name(prepared->format),
				mean[0], mean[1], mean[2], mean[3], mean[4], mean[5], brightest_texels, double(kEnvmapBrightShare),
				double(brightest), double(toward.x), double(toward.y), double(toward.z),
				double(std::acos(std::clamp(cosine, -1.0f, 1.0f)) * 180.0f / 3.14159265f));
		CHECK(mean[2] > mean[3]);
		CHECK(cosine >= std::cos(kEnvmapSunDegrees * 3.14159265f / 180.0f));
		const bf3::core::SnapshotDiff diff = bf3::core::diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("render.programs: R17-EN-forward-params TV4: MP_007's transparent fade is its fog's TransparencyFade "
			  "vector, and a level with the fog off fades nothing") {
		bf3::core::InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		bf3::core::Result<std::shared_ptr<bf3::core::Install>> install = bf3::core::Install::open(reader);
		REQUIRE(install.ok());
		bf3::core::Result<std::unique_ptr<bf3::core::level::LoadedLevel>> level =
				bf3::core::level::load_level(*install, "MP_007", "ConquestLarge0");
		REQUIRE_MESSAGE(level.ok(), (level.ok() ? std::string() : level.error().message));
		bf3::core::Result<std::unique_ptr<bf3::core::level::World>> world = bf3::core::level::World::traverse(**level);
		REQUIRE(world.ok());
		bf3::core::Result<LookEnvironment> env = read_look_environment((*level)->db(), **world);
		REQUIRE(env.ok());
		CHECK(env->base.fog_enable);
		const LookVec3 fade = look_frame_of(env->base).transparent_fade;
		CHECK(fade == LookVec3{ 100.0f, 5000.0f, 1.0f });
		const auto faded = [&](float p_w) {
			return 1.0f - std::min(std::max((p_w - fade[0]) / (fade[1] - fade[0]), 0.0f), fade[2]);
		};
		// SOURCE: notes R17-EN-forward-params TV4: w 50 -> 1.0, 600 -> 0.898, 2550 -> 0.5, 5000 -> 0.
		CHECK(faded(50.0f) == doctest::Approx(1.0f));
		CHECK(faded(600.0f) == doctest::Approx(0.898f).epsilon(1e-3));
		CHECK(faded(2550.0f) == doctest::Approx(0.5f));
		CHECK(faded(5000.0f) == doctest::Approx(0.0f));
		LookEnvState off = env->base;
		off.fog_enable = false;
		CHECK(look_frame_of(off).transparent_fade == kTransparentFadeOff);
		CHECK(look_frame_of(LookEnvState{}).transparent_fade == kTransparentFadeOff);
	}

	TEST_CASE("render.programs: R17-EN-forward-vectors: MP_007's booth window and delivery-truck window draw their "
			  "LightProbe forward programs, unlit and unfogged, with the slot record, outdoor block and sky envmap") {
		bf3::core::InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		bf3::core::Result<std::shared_ptr<bf3::core::Install>> install = bf3::core::Install::open(reader);
		REQUIRE(install.ok());
		bf3::core::Result<std::unique_ptr<bf3::core::level::LoadedLevel>> level =
				bf3::core::level::load_level(*install, "MP_007", "ConquestLarge0");
		REQUIRE_MESSAGE(level.ok(), (level.ok() ? std::string() : level.error().message));
		bf3::core::Result<std::unique_ptr<bf3::core::level::World>> world = bf3::core::level::World::traverse(**level);
		REQUIRE(world.ok());
		bf3::core::Result<bf3::core::level::MeshCensus> census = bf3::core::level::mesh_census(**level, **world);
		REQUIRE(census.ok());
		bf3::core::Result<LevelScenePlan> plan = plan_level_scene(**level, **world, *census);
		REQUIRE_MESSAGE(plan.ok(), (plan.ok() ? std::string() : plan.error().message));
		REQUIRE(plan->probe_field.on);
		const LookEnvState &base = plan->look_environment.base;
		REQUIRE(!base.static_envmap.empty());
		// SOURCE: notes R19-EN-lm-bind Q4/T4 and checker: MP_007's custom envmap (testrange ARGB8888 flags 0) stays
		// linear; its static envmap mp_007_envmap_01 (DXT3 flags 2) selects the sRGB view[1].
		CHECK(plan->custom_envmap.srgb == false);
		bf3::core::Result<bf3::core::res::LoadedTexture> custom_env =
				bf3::core::res::load_texture((*level)->mount(), base.custom_envmap);
		REQUIRE(custom_env.ok());
		CHECK(custom_env->texture.format == bf3::core::res::TextureFormat::Argb8888);
		CHECK(!custom_env->texture.is_srgb());
		// SOURCE: notes R19-EN-lm-bind T3: named envmap cube assets carry their full file mip chains (9 and 10 here)
		// and openBF3 uploads every stored level.
		bf3::core::Result<PreparedTexture> prepared_custom = prepare_cube_texture(*custom_env, TextureRole::Color);
		REQUIRE(prepared_custom.ok());
		CHECK(prepared_custom->stored_levels == 9);
		CHECK(prepared_custom->levels == 9);

		// SOURCE: notes R17-EN-forward-params TV1 and checker C3: Enlighten is on at MP_007, so the forward block's
		// top and bottom colours are zero.
		CHECK(plan->probe.sky_visibility_pass);
		const LightPassHemisphere hemisphere = light_pass_hemisphere_of(look_frame_of(base), true);
		CHECK(hemisphere.top == LookVec3{});
		CHECK(hemisphere.bottom == LookVec3{});

		// SOURCE: notes R17-EN-forward-vectors V1, V2 and checker C2 to C4: the placements, slot positions, slot
		// records, mapped normals, E, O . (n, 1), Fresnel and the truck's opacity.
		struct Window {
			const char *name;
			const char *mesh;
			const char *shader;
			bf3::core::Vec3 at;
			bf3::core::Vec3 slot;
			std::array<std::array<float, 4>, 4> rows;
			bf3::core::Vec3 n;
			std::array<float, 3> e;
			float vis;
			float fresnel;
			float sky_weight;
		};
		const Window windows[] = {
			{ "V1 booth window", "props/streetprops/securitybooth_01/securitybooth_01_mesh",
					"shaders/presets/glasspreset", { 68.651f, 132.002f, 139.219f }, { 68.333f, 133.435f, 139.219f },
					{ { { 0.011368f, 0.044159f, 0.006331f, 0.180893f }, { 0.003972f, 0.039698f, 0.032020f, 0.192111f },
							{ -0.001376f, 0.076009f, 0.056896f, 0.153380f },
							{ -0.023857f, 0.412515f, 0.003878f, 0.490192f } } },
					{ 1.0f, -0.003f, 0.0039f }, { 0.19215f, 0.19609f, 0.15200f }, 0.46512f, 0.36264f, 0.16867f },
			{ "V2 truck window", "props/vehicles/deliverytruck/deliverytruck_mesh",
					"vehicles/shaders/vehiclepreset_glass", { 84.953f, 132.002f, 147.898f },
					{ 84.957f, 133.266f, 147.894f },
					{ { { 0.010548f, 0.040089f, 0.008752f, 0.178528f }, { 0.003270f, 0.036059f, 0.032197f, 0.190236f },
							{ -0.000870f, 0.072960f, 0.054595f, 0.153934f },
							{ -0.052750f, 0.413378f, 0.015542f, 0.480997f } } },
					{ 0.7256f, 0.2035f, 0.6574f }, { 0.20009f, 0.22111f, 0.20404f }, 0.53705f, 0.05948f, 0.03195f },
		};
		for (const Window &w : windows) {
			const SceneInstancePlan *found = nullptr;
			for (const SceneInstancePlan &inst : plan->instances) {
				const bf3::core::Vec3 &t = inst.transform.trans;
				if (inst.mesh < plan->meshes.size() &&
						bf3::core::iequals_ascii(plan->requests[plan->meshes[inst.mesh].request].res, w.mesh) &&
						std::fabs(t.x - w.at.x) < 1e-2f && std::fabs(t.y - w.at.y) < 1e-2f &&
						std::fabs(t.z - w.at.z) < 1e-2f) {
					found = &inst;
				}
			}
			REQUIRE_MESSAGE(found != nullptr, w.name);
			const SceneMeshPlan &mesh = plan->meshes[found->mesh];
			CHECK_MESSAGE(mesh.enlighten_type == EnlightenType::Dynamic, w.name);
			const bf3::core::Vec3 slot = instance_probe_position(*plan, *found);
			CHECK_MESSAGE(std::fabs(slot.x - w.slot.x) < 2e-3f, w.name);
			CHECK_MESSAGE(std::fabs(slot.y - w.slot.y) < 2e-3f, w.name);
			CHECK_MESSAGE(std::fabs(slot.z - w.slot.z) < 2e-3f, w.name);
			const ObjectSurfaceLight light = instance_surface_light(*plan, *found);
			REQUIRE_MESSAGE(light.probe, w.name);
			for (size_t r = 0; r < 4; ++r) {
				for (size_t c = 0; c < 4; ++c) {
					CHECK_MESSAGE(std::fabs(light.rows[r][c] - w.rows[r][c]) <= 2e-6f, w.name, " row ", r, " lane ", c);
				}
			}
			const auto dot4 = [&](size_t p_row) {
				const auto &row = light.rows[p_row];
				return row[0] * w.n.x + row[1] * w.n.y + row[2] * w.n.z + row[3];
			};
			for (size_t c = 0; c < 3; ++c) {
				CHECK_MESSAGE(std::fabs(std::max(0.0f, dot4(c)) - w.e[c]) <= 2e-5f, w.name, " E lane ", c);
			}
			const float vis = dot4(3);
			CHECK_MESSAGE(std::fabs(vis - w.vis) <= 2e-5f, w.name, " O . (n, 1)");

			const SceneMaterialPlan *glass = nullptr;
			for (uint32_t m : mesh.surface_materials) {
				if (m < plan->materials.size() && bf3::core::iequals_ascii(plan->materials[m].slot.shader, w.shader)) {
					glass = &plan->materials[m];
				}
			}
			REQUIRE_MESSAGE(glass != nullptr, w.name);
			REQUIRE_MESSAGE(glass->look.has_value(), w.name);
			REQUIRE_MESSAGE(glass->program >= 0, w.name, " keeps the stand-in look: ", glass->look->graph_refusal);
			const TranslatedProgram &program = plan->programs[size_t(glass->program)]->translated;
			const std::string &code = program.code;
			for (const char *needle :
					{ "blend_premul_alpha", "unshaded", "fog_disabled", "instance uniform vec4 bf3_object_probe_r;",
							"instance uniform vec4 bf3_object_probe_g;", "instance uniform vec4 bf3_object_probe_b;",
							"instance uniform vec4 bf3_object_probe_o = vec4(0.0, 0.0, 0.0, 1.0);",
							"global uniform vec3 bf3_hemisphere_top;", "global uniform vec3 bf3_hemisphere_bottom;",
							"global uniform vec3 bf3_hemisphere_direction;",
							"global uniform vec3 bf3_transparent_fade;", "ALPHA = o0.a;" }) {
				CHECK_MESSAGE(code.find(needle) != std::string::npos, w.name, " lacks ", needle);
			}
			CHECK_MESSAGE(code.find("ALBEDO = ") != std::string::npos, w.name);
			// WHY: Godot indexes instance uniforms by declaration order; the deferred materials of the same instance
			// declare R, G, B, O, the light-map uv and offset rows in surface_light_head's order.
			size_t last = 0;
			for (const char *row : { "instance uniform vec4 bf3_object_probe_r;",
						 "instance uniform vec4 bf3_object_probe_g;", "instance uniform vec4 bf3_object_probe_b;",
						 "instance uniform vec4 bf3_object_probe_o", "instance uniform vec4 bf3_light_map_uv;",
						 "instance uniform vec4 bf3_light_map_offset;" }) {
				const size_t at = code.find(row);
				CHECK_MESSAGE((at != std::string::npos && at >= last), w.name, " declares ", row, " out of order");
				last = at == std::string::npos ? last : at;
			}
			// SOURCE: notes R17-EN-forward-params "Short answer" and P5: the view's outdoor block and sky envmap, bound
			// to every forward draw of the view.
			CHECK_MESSAGE(program.cubes.empty(), w.name);
			for (const char *needle : { "global uniform samplerCube bf3_sky_envmap : filter_linear_mipmap;",
						 "global uniform vec4 bf3_outdoor_key_specular;",
						 "global uniform vec4 bf3_outdoor_envmap_inv_scale;" }) {
				CHECK_MESSAGE(code.find(needle) != std::string::npos, w.name, " lacks ", needle);
			}
			const LookFrame frame = look_frame_of(base);
			CHECK(frame.static_envmap == bf3::core::to_lower_ascii(base.static_envmap));
			const auto planned = std::find_if(plan->sky_envmaps.begin(), plan->sky_envmaps.end(),
					[&](const SceneSkyEnvmap &p_e) { return p_e.name == frame.static_envmap; });
			REQUIRE(planned != plan->sky_envmaps.end());
			REQUIRE(planned->texture >= 0);
			CHECK(planned->srgb);
			bf3::core::Result<bf3::core::res::LoadedTexture> static_env =
					bf3::core::res::load_texture((*level)->mount(), base.static_envmap);
			REQUIRE(static_env.ok());
			CHECK(static_env->texture.format == bf3::core::res::TextureFormat::Dxt3);
			CHECK(static_env->texture.is_srgb());
			CHECK(bf3::core::res::texture_srgb_view(static_env->texture));
			bf3::core::Result<PreparedTexture> prepared_static = prepare_cube_texture(*static_env, TextureRole::Data);
			REQUIRE(prepared_static.ok());
			CHECK(prepared_static->stored_levels == 10);
			CHECK(prepared_static->levels == 10);
			const auto block = [&](std::string_view p_name) {
				for (size_t i = 0; i < kOutdoorBlockGlobals.size(); ++i) {
					if (kOutdoorBlockGlobals[i].first == p_name) {
						return frame.outdoor_block[i];
					}
				}
				return std::array<float, 4>{};
			};
			const float hemisphere_visibility = block("outdoorLightKeySpecularColorAndHemisphereVisibility")[3];
			const float inv_scale = block("outdoorLightSkyEnvmap8BitTexInvScale")[0];

			std::map<std::string, std::array<float, 4>> constants;
			for (size_t c = 0; c < program.constants.size() && c < glass->look->graph_constants.size(); ++c) {
				for (size_t lane = 0; lane < 4; ++lane) {
					const ProgramConstantLane &l = program.constants[c].lanes[lane];
					CHECK_MESSAGE(!l.engine, w.name, " reads ", l.value, " per material");
					if (!l.value.empty() && !l.engine) {
						constants[l.value][l.component] = glass->look->graph_constants[c][lane];
					}
				}
			}
			// SOURCE: notes R17-EN-forward-params P3, P4 and checker C4, C6 and R18-EN-skyenvmap E3.3, TV3:
			// hemisphere visibility 1.0 and the inverse 8-bit scale 1 / 0.25 = 4.0 that turns the cube into radiance.
			CHECK_MESSAGE(hemisphere_visibility == 1.0f, w.name);
			CHECK_MESSAGE(inv_scale == doctest::Approx(4.0f), w.name);
			const float sky_weight = vis * hemisphere_visibility * w.fresnel;
			CHECK_MESSAGE(std::fabs(sky_weight - w.sky_weight) <= 2e-5f, w.name, " weight on the sky radiance");
			std::printf("render.programs %s: %s through its program, slot (%.3f, %.3f, %.3f), E (%.5f, %.5f, %.5f), "
						"O . (n, 1) %.5f, sky weight %.5f, envmap %s x %.3f\n",
					w.name, w.shader, double(slot.x), double(slot.y), double(slot.z), double(std::max(0.0f, dot4(0))),
					double(std::max(0.0f, dot4(1))), double(std::max(0.0f, dot4(2))), double(vis), double(sky_weight),
					base.static_envmap.c_str(), double(inv_scale));
			if (std::string_view(w.shader) == "vehicles/shaders/vehiclepreset_glass") {
				// SOURCE: notes R17-EN-forward-vectors V2 and checker C1: the truck's authored MinOpacity 0.25 and
				// MaxOpacity 0.5 over the shader's ColorTint and OpacityMultiplier.
				CHECK(constants["MinOpacity"][0] == doctest::Approx(0.25f));
				CHECK(constants["MaxOpacity"][0] == doctest::Approx(0.5f));
				CHECK(constants["OpacityMultiplier"][0] == doctest::Approx(1.0f));
				CHECK(constants["ColorTint"][0] == doctest::Approx(0.079f));
				CHECK(constants["ColorTint"][1] == doctest::Approx(0.093f));
				CHECK(constants["ColorTint"][2] == doctest::Approx(0.117f));
				const float n_dot_v = 0.9814f;
				const float a = std::clamp((constants["MinOpacity"][0] +
												   (constants["MaxOpacity"][0] - constants["MinOpacity"][0]) *
														   std::min(std::sqrt(1.001f - n_dot_v), 1.0f)) *
								constants["OpacityMultiplier"][0],
						0.0f, 1.0f);
				CHECK(a == doctest::Approx(0.2850f).epsilon(1e-3));
			}
		}
	}

	TEST_CASE("render.programs: a solution's parameter list binds facadepreset2uvs's MainDiffuse, TileDiffuse and "
			  "TileNormal to t1, t2 and t3, and every entry's stored hash is its name's") {
		bf3::test::Mounted *m = bf3::test::shared_mount_or_skip();
		if (m == nullptr) {
			return;
		}
		bf3::core::Result<std::unique_ptr<bf3::core::level::LoadedLevel>> level =
				bf3::core::level::load_level(m->install, "MP_007", "ConquestLarge0");
		REQUIRE(level.ok());
		std::unique_ptr<LookResolver> resolver = LookResolver::open((*level)->mount());
		REQUIRE(resolver != nullptr);
		size_t entries = 0, hashed = 0, flagged = 0, agree = 0, disagree = 0;
		for (const SurfaceShader &s : resolver->shaders().all()) {
			for (const ShaderSolution &solution : s.solutions) {
				if (solution.pixel_constants == nullptr) {
					continue;
				}
				for (const ShaderParameterBinding &p : solution.pixel_constants->parameters) {
					++entries;
					hashed += p.hash == shader_parameter_hash(p.name) ? 1 : 0;
					flagged += p.flags != 0 ? 1 : 0;
					if (p.flags != 0 || solution.pixel_program == nullptr || s.parameter(p.name) == nullptr) {
						continue;
					}
					const bf3::core::Result<dxbc::Program> pixel = dxbc::parse(*solution.pixel_program);
					REQUIRE(pixel.ok());
					const dxbc::Binding *b = pixel->binding(dxbc::BindingType::Texture, p.reg);
					if (b == nullptr || !bf3::core::iequals_ascii(b->name.substr(0, 8), "texture_") ||
							s.parameter(b->name.substr(8)) == nullptr) {
						continue;
					}
					(bf3::core::iequals_ascii(b->name.substr(8), p.name) ? agree : disagree) += 1;
				}
			}
		}
		std::printf("render.programs MP_007 parameter lists: %zu entries, %zu whose stored hash is the name's, %zu "
					"flagged (matrices, 3D textures); %zu texture entries agree with the resource name, %zu do not\n",
				entries, hashed, flagged, agree, disagree);
		CHECK(entries > 0);
		CHECK(hashed == entries);
		CHECK(agree > 0);
		CHECK(disagree == 0);
		const SurfaceShader *facade = resolver->shaders().by_name("architecture/shaders/facadepreset2uvs");
		REQUIRE(facade != nullptr);
		size_t lists = 0, first_registers = 0;
		for (const ShaderSolution &solution : facade->solutions) {
			if (solution.pixel_constants == nullptr || solution.pixel_program == nullptr) {
				continue;
			}
			std::map<std::string, uint32_t> reg;
			for (const ShaderParameterBinding &p : solution.pixel_constants->parameters) {
				reg[p.name] = p.reg;
			}
			if (reg.count("MainDiffuse") == 0) {
				continue;
			}
			++lists;
			const bf3::core::Result<dxbc::Program> pixel = dxbc::parse(*solution.pixel_program);
			REQUIRE(pixel.ok());
			const auto resource = [&](const char *p_name) {
				const dxbc::Binding *b = pixel->binding(dxbc::BindingType::Texture, reg[p_name]);
				return b != nullptr ? b->name : std::string();
			};
			// SOURCE: notes R17-MT-programs P0 and TV6 and its checker: the program's resource names are not the
			// parameters; the list maps MainDiffuse, TileDiffuse and TileNormal to Texture, Texture2 and Texture3.
			CHECK(resource("MainDiffuse") == "texture_Texture");
			CHECK(resource("TileDiffuse") == "texture_Texture2");
			CHECK(resource("TileNormal") == "texture_Texture3");
			first_registers += reg["MainDiffuse"] == 1 && reg["TileDiffuse"] == 2 && reg["TileNormal"] == 3 ? 1 : 0;
		}
		std::printf("render.programs MP_007 facadepreset2uvs: %zu solutions list MainDiffuse, %zu at t1, t2 and t3\n",
				lists, first_registers);
		CHECK(lists > 0);
		CHECK(first_registers > 0);
	}

	TEST_CASE("render.programs: MP_007's LED signs draw their one-target program as unlit emission") {
		bf3::test::Mounted *m = bf3::test::shared_mount_or_skip();
		if (m == nullptr) {
			return;
		}
		bf3::core::Result<std::unique_ptr<bf3::core::level::LoadedLevel>> level =
				bf3::core::level::load_level(m->install, "MP_007", kCensusMode);
		REQUIRE(level.ok());
		bf3::core::Result<std::unique_ptr<bf3::core::level::World>> world = bf3::core::level::World::traverse(**level);
		REQUIRE(world.ok());
		bf3::core::Result<bf3::core::level::MeshCensus> census = bf3::core::level::mesh_census(**level, **world);
		REQUIRE(census.ok());
		bf3::core::Result<LevelScenePlan> plan = plan_level_scene(**level, **world, *census);
		REQUIRE(plan.ok());
		size_t signs = 0;
		for (const SceneMaterialPlan &mat : plan->materials) {
			if (bf3::core::to_lower_ascii(mat.slot.shader).find("ss_led_signs_0") == std::string::npos) {
				continue;
			}
			++signs;
			REQUIRE(mat.program >= 0);
			const TranslatedProgram &t = plan->programs[size_t(mat.program)]->translated;
			CHECK(t.emissive);
			CHECK(t.code.find("unshaded") != std::string::npos);
			CHECK(t.code.find("depth_draw_opaque") != std::string::npos);
			CHECK(t.code.find("ALBEDO = o0.rgb;") != std::string::npos);
			CHECK_FALSE(uses_light_pass(t.code));
			// SOURCE: notes R17-MT-programs P6 and its checker: the LED signs' colour multiplier peaks at 25.
			CHECK(t.code.find("25.0") != std::string::npos);
		}
		std::printf("render.programs MP_007 LED signs: %zu materials draw their emissive program\n", signs);
		CHECK(signs > 0);
	}

	TEST_CASE("render.programs: MP_007's destruction facades: the lookup's locked parts and the vertex damage the DA "
			  "facades start with") {
		bf3::test::Mounted *m = bf3::test::shared_mount_or_skip();
		if (m == nullptr) {
			return;
		}
		bf3::core::Result<std::unique_ptr<bf3::core::level::LoadedLevel>> level =
				bf3::core::level::load_level(m->install, "MP_007", kCensusMode);
		REQUIRE(level.ok());
		bf3::core::Result<std::unique_ptr<bf3::core::level::World>> world = bf3::core::level::World::traverse(**level);
		REQUIRE(world.ok());
		bf3::core::Result<bf3::core::level::MeshCensus> census = bf3::core::level::mesh_census(**level, **world);
		REQUIRE(census.ok());
		bf3::core::Result<LevelScenePlan> plan = plan_level_scene(**level, **world, *census);
		REQUIRE(plan.ok());
		// SOURCE: notes R17-MT-programs Data fields: the literal lookup the destruction programs read per part.
		bf3::core::Result<bf3::core::res::LoadedTexture> lookup =
				bf3::core::res::load_texture((*level)->mount(), "systems/decalvolume/destructionmasklookup");
		REQUIRE_MESSAGE(lookup.ok(), (lookup.ok() ? std::string() : lookup.error().message));
		bf3::core::Result<bf3::core::ui::Rgba8Image> image =
				bf3::core::ui::decode_rgba8_texture(lookup->texture, lookup->chunk.whole(), "destructionmasklookup");
		REQUIRE_MESSAGE(image.ok(), (image.ok() ? std::string() : image.error().message));
		// SOURCE: notes R17-MT-programs P1 and its checker: 32 rows, part k read at x = k / 256 + 0.002.
		CHECK(image->height == 32);
		size_t locked_columns = 0;
		for (uint32_t x = 0; x < image->width; ++x) {
			locked_columns += image->rgba[size_t(x) * 4 + 3] == 255 ? 1 : 0;
		}
		std::set<uint32_t> df_materials, da_materials;
		for (uint32_t i = 0; i < plan->materials.size(); ++i) {
			const SceneMaterialPlan &mat = plan->materials[i];
			if (!mat.look || mat.program >= 0) {
				continue;
			}
			if (mat.look->graph_refusal.find("texture_distanceFieldTexture") != std::string::npos) {
				df_materials.insert(i);
			} else if (mat.look->graph_refusal.find("texture_diffuseAtlas") != std::string::npos) {
				da_materials.insert(i);
			}
		}
		size_t da_vertices = 0, da_without_colour = 0, da_intact = 0;
		uint8_t da_lowest = 255;
		for (uint32_t mesh = 0; mesh < plan->meshes.size(); ++mesh) {
			const SceneMeshPlan &mp = plan->meshes[mesh];
			const bool wanted = std::any_of(mp.surface_materials.begin(), mp.surface_materials.end(),
					[&](uint32_t p_m) { return df_materials.count(p_m) != 0 || da_materials.count(p_m) != 0; });
			if (!wanted) {
				continue;
			}
			bf3::core::Result<CachedMesh> cached = load_scene_request(nullptr, (*level)->mount(), *plan, mp.request);
			REQUIRE(cached.ok());
			bf3::core::Result<PreparedSceneMesh> prepared =
					prepare_scene_mesh(nullptr, (*level)->mount(), *plan, mesh, cached->mesh);
			REQUIRE(prepared.ok());
			for (const PreparedSurface &surface : prepared->lod0.surfaces) {
				const uint32_t material = surface.material_index < mp.surface_materials.size()
						? mp.surface_materials[surface.material_index]
						: kSceneUndrawnMaterial;
				if (da_materials.count(material) != 0) {
					if (surface.colors.size() != surface.vertex_count() * 4) {
						da_without_colour += surface.vertex_count();
						continue;
					}
					for (size_t v = 0; v < surface.vertex_count(); ++v) {
						const uint8_t r = surface.colors[v * 4];
						++da_vertices;
						da_lowest = std::min(da_lowest, r);
						da_intact += r >= 128 ? 1 : 0;
					}
				}
			}
		}
		// WHY: the per-part index (SubMaterialIndex) is not read by openBF3's mesh reader, so only the lookup's own
		// locked columns can be counted, not which of them MP_007's DF parts use.
		std::printf("render.programs MP_007 destruction lookup %ux%u, %zu of its row 0 columns lock a part intact; DF "
					"facades: %zu materials; DA facades: %zu materials, %zu vertices with Color0 (lowest x %u, %zu at "
					"0.5 or more), %zu without\n",
				image->width, image->height, locked_columns, df_materials.size(), da_materials.size(), da_vertices,
				unsigned(da_lowest), da_intact, da_without_colour);
		CHECK_FALSE(df_materials.empty());
		CHECK(da_vertices > 0);
	}

	TEST_CASE("render.programs: no level draws a material's mask as its colour or hides a mask graph outside the "
			  "ledger of "
			  "programs the translator refuses") {
		bf3::core::InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const bf3::core::InstallSnapshot before = reader.snapshot();
		bf3::core::Result<std::shared_ptr<bf3::core::Install>> install = bf3::core::Install::open(reader);
		REQUIRE(install.ok());
		constexpr size_t kLevels = std::size(kCensusLevels);
		std::vector<LevelCensus> results(kLevels);
		bf3::core::parallel_for(
				kLevels, [&](size_t i) { results[i] = level_census(*install, kCensusLevels[i]); }, kCensusLanes);
		size_t drawn = 0, programs = 0, plain = 0, forward = 0, mask_colours = 0, unclassified = 0, hidden = 0;
		size_t decal_materials = 0, decal_programs = 0, decal_lit = 0, decal_target3 = 0, decal_unshaded = 0;
		size_t decal_branch = 0, decal_surface_light = 0;
		size_t decal_instances = 0, decal_light_mapped_instances = 0;
		size_t decal_submeshes = 0, decal_radiosity_submeshes = 0, decal_lod0_submeshes = 0, decal_lod0_radiosity = 0;
		size_t decal_light_mapped = 0, decal_light_mapped_variant = 0, decal_light_mapped_submeshes = 0;
		size_t decal_light_mapped_lod0_submeshes = 0, decal_light_mapped_radiosity = 0, decal_other_radiosity = 0;
		size_t static_meshes = 0, static_instances = 0, static_light_mapped_instances = 0;
		size_t light_mapped_static_slots = 0, light_mapped_no_variant_slots = 0, light_mapped_no_variant_cases = 0;
		size_t light_mapped_no_variant_instances = 0, light_mapped_decal_slots = 0;
		size_t static_slot_cases = 0, static_no_variant_cases = 0;
		size_t c1_cases = 0, c1_slots = 0, c1_instances = 0;
		size_t forward_no_lm_cases = 0, forward_no_lm_slots = 0, forward_no_lm_instances = 0;
		size_t missing_cases = 0, missing_slots = 0, missing_instances = 0;
		size_t empty_cases = 0, empty_slots = 0, empty_instances = 0;
		size_t other_no_lm_cases = 0, other_no_lm_slots = 0, other_no_lm_instances = 0;
		std::vector<std::string> mp007_destrvertex_rows;
		std::vector<std::string> mp007_tracked_rows;
		std::vector<std::string> c1_rows;
		std::map<std::string, size_t> reasons;
		std::set<std::string> seen_mask;
		for (size_t i = 0; i < kLevels; ++i) {
			const LevelCensus &c = results[i];
			REQUIRE_MESSAGE(c.error.empty(), kCensusLevels[i], ": ", c.error);
			drawn += c.drawn;
			programs += c.programs;
			plain += c.plain;
			forward += c.forward;
			mask_colours += c.mask_colours.size();
			unclassified += c.unclassified;
			hidden += c.hidden.size();
			decal_materials += c.decal_materials;
			decal_programs += c.decal_programs;
			decal_lit += c.decal_lit;
			decal_target3 += c.decal_target3;
			decal_unshaded += c.decal_unshaded;
			decal_branch += c.decal_branch;
			decal_surface_light += c.decal_surface_light;
			decal_instances += c.decal_instances;
			decal_light_mapped_instances += c.decal_light_mapped_instances;
			decal_submeshes += c.decal_submeshes;
			decal_radiosity_submeshes += c.decal_radiosity_submeshes;
			decal_lod0_submeshes += c.decal_lod0_submeshes;
			decal_lod0_radiosity += c.decal_lod0_radiosity;
			decal_light_mapped += c.decal_light_mapped;
			decal_light_mapped_variant += c.decal_light_mapped_variant;
			decal_light_mapped_submeshes += c.decal_light_mapped_submeshes;
			decal_light_mapped_lod0_submeshes += c.decal_light_mapped_lod0_submeshes;
			decal_light_mapped_radiosity += c.decal_light_mapped_radiosity;
			decal_other_radiosity += c.decal_other_radiosity;
			static_meshes += c.static_meshes;
			static_instances += c.static_instances;
			static_light_mapped_instances += c.static_light_mapped_instances;
			light_mapped_static_slots += c.light_mapped_static_slots;
			light_mapped_no_variant_slots += c.light_mapped_no_variant_slots;
			light_mapped_no_variant_cases += c.light_mapped_no_variant_cases;
			light_mapped_no_variant_instances += c.light_mapped_no_variant_instances;
			light_mapped_decal_slots += c.light_mapped_decal_slots;
			static_slot_cases += c.static_slot_cases;
			static_no_variant_cases += c.static_no_variant_cases;
			c1_cases += c.c1_cases;
			c1_slots += c.c1_slots;
			c1_instances += c.c1_instances;
			forward_no_lm_cases += c.forward_no_lm_cases;
			forward_no_lm_slots += c.forward_no_lm_slots;
			forward_no_lm_instances += c.forward_no_lm_instances;
			missing_cases += c.missing_cases;
			missing_slots += c.missing_slots;
			missing_instances += c.missing_instances;
			empty_cases += c.empty_cases;
			empty_slots += c.empty_slots;
			empty_instances += c.empty_instances;
			other_no_lm_cases += c.other_no_lm_cases;
			other_no_lm_slots += c.other_no_lm_slots;
			other_no_lm_instances += c.other_no_lm_instances;
			std::printf("render.programs static light-map census %s: %zu static meshes, %zu instances, %zu "
						"light-mapped; C1 %zu cases / %zu slots / %zu instances, forward %zu / %zu / %zu, missing %zu "
						"/ %zu / %zu, empty %zu / %zu / %zu, other %zu / %zu / %zu\n",
					kCensusLevels[i], c.static_meshes, c.static_instances, c.static_light_mapped_instances,
					c.c1_cases, c.c1_slots, c.c1_instances, c.forward_no_lm_cases, c.forward_no_lm_slots,
					c.forward_no_lm_instances, c.missing_cases, c.missing_slots, c.missing_instances, c.empty_cases,
					c.empty_slots, c.empty_instances, c.other_no_lm_cases, c.other_no_lm_slots,
					c.other_no_lm_instances);
			for (const std::string &row : c.static_light_map_rows) {
				std::printf("render.programs static light-map slot %s\n", row.c_str());
			}
			for (const std::string &row : c.c1_rows) {
				c1_rows.push_back(row);
			}
			if (std::string_view(kCensusLevels[i]) == "MP_007") {
				// SOURCE: notes R21-EN-forward32 A3 and checker 4: MP_007's four Static glass slots are composite plain
				// draws, which ignore their light-map entries and resolve the LightProbe variant.
				CHECK_MESSAGE(c.static_no_variant_cases == 4, "MP_007's four composite Static glass slots draw probe");
			}
			for (const std::string &row : c.destrvertex_rows) {
				std::printf("render.programs destrvertex %s\n", row.c_str());
				if (std::string_view(kCensusLevels[i]) == "MP_007") {
					mp007_destrvertex_rows.push_back(row);
				}
			}
			for (const std::string &row : c.tracked_slot_rows) {
				std::printf("render.programs D4 tracked %s\n", row.c_str());
				if (std::string_view(kCensusLevels[i]) == "MP_007") {
					mp007_tracked_rows.push_back(row);
				}
			}
			for (const std::string &row : c.decal_rows) {
				std::printf("render.programs decal mesh %s\n", row.c_str());
			}
			for (const std::string &r : c.mask_colours) {
				seen_mask.insert(ledger_name(r));
				CHECK_MESSAGE(in_ledger(kMaskColourLedger, ledger_name(r)), kCensusLevels[i], " draws the mask of ", r);
				++reasons[r.substr(r.find(": ") + 2)];
			}
			for (const std::string &h : c.hidden) {
				FAIL_CHECK(kCensusLevels[i], " hides ", h);
			}
			for (const auto &[name, srgb] : c.envmap_srgb) {
				std::printf(
						"render.programs %s sky envmap %s %s\n", kCensusLevels[i], name.c_str(), srgb ? "sRGB" : "raw");
			}
			const GlobalProbe &probe = c.probe;
			const ProbeDatabase *chosen = probe.chosen >= 0 && size_t(probe.chosen) < probe.databases.size()
					? &probe.databases[size_t(probe.chosen)]
					: nullptr;
			std::printf("render.programs %s global probe %s: %zu databases, %s with %s, record %u of %s; R constant "
						"%.5f\n",
					kCensusLevels[i], probe.on ? "on" : "off", probe.databases.size(),
					chosen ? chosen->database.c_str() : "-", chosen ? chosen->partner.c_str() : "-", probe.record,
					probe.probe_set.c_str(), double(probe.rows[0][3]));
			// SOURCE: notes R14-EN-probe-data TV4 and its checker: every MP and XP level pairs a non-dynamic database
			// with a static one, so its global probe is on and is record 0 of probe set 0.
			CHECK_MESSAGE(probe.on, kCensusLevels[i]);
			CHECK_MESSAGE(probe.record == 0, kCensusLevels[i]);
			CHECK_MESSAGE((chosen != nullptr && !chosen->partner.empty() && !chosen->dynamic), kCensusLevels[i]);
			// SOURCE: notes R14-EN-probe-data checker: MP_Subway's databases have Priority 1000 and 500, so its global
			// probe is record 0 of mp_subway_static_2.
			if (std::string_view(kCensusLevels[i]) == "MP_Subway") {
				CHECK(probe.databases.size() == 2);
				CHECK((chosen != nullptr && chosen->partner == "levels/mp_subway/lighting/mp_subway_static_2"));
			}
			std::printf(
					"render.programs %s: %zu lit drawn materials, %zu take target 3 in place of Godot's sky ambient, "
					"%zu blended with a transparent shader keep it, %zu others keep it\n",
					kCensusLevels[i], c.lit, c.target3, c.blended_lit, c.sky_kept.size());
			// SOURCE: notes R15-EN-surfaces S3, S10 and checker C5, C11: every G-buffer draw writes target 3, the whole
			// ambient of the light pass on these Enlighten-on levels.
			for (const std::string &kept : c.sky_kept) {
				FAIL_CHECK(kCensusLevels[i], " draws ", kept, " with Godot's sky ambient");
			}
			// SOURCE: notes R17-EN-forward-programs F1-F7: a lit transparent shader draws its own forward program.
			for (const std::string &kept : c.blended_kept) {
				FAIL_CHECK(kCensusLevels[i], " lights ", kept, " as Godot does");
			}
			// SOURCE: notes R17-EN-skyvis L3: the envmap term takes no factor from the ambient.
			for (const std::string &name : c.occluded) {
				FAIL_CHECK(kCensusLevels[i], " draws ", name, " with Godot's specular occlusion");
			}
			const PlacedDecalStats &d = c.decals;
			std::printf("render.programs %s placed decals: %zu, %zu without a mesh hit, %zu disabled; %zu of %zu "
						"shader and priority pairs drawn, %zu decals refused\n",
					kCensusLevels[i], d.placed, d.without_hit, d.disabled, d.drawn_shaders, d.shaders,
					d.refused_decals);
			for (const auto &[shader, why] : c.decal_refusals) {
				// SOURCE: notes R17-MT-decals D7 and its checker: DecalLerpNormalMultiplyDiffuse multiplies the albedo
				// target, which a forward draw over the lit surface cannot.
				CHECK_MESSAGE(why.find("blend mode 6") != std::string::npos, shader, ": ", why);
				std::printf("render.programs %s placed decal refused %s: %s\n", kCensusLevels[i], shader.c_str(),
						why.c_str());
			}
			const auto ceiling = std::find_if(std::begin(kGenericCeiling), std::end(kGenericCeiling),
					[&](const auto &p_c) { return std::string_view(p_c.first) == kCensusLevels[i]; });
			REQUIRE(ceiling != std::end(kGenericCeiling));
			CHECK_MESSAGE(c.unclassified <= ceiling->second, kCensusLevels[i], " draws ", c.unclassified,
					" materials on the generic path");
			std::printf("render.programs %s: %zu drawn materials, %zu through their programs (%zu forward), %zu plain, "
						"%zu draw a mask as "
						"colour, %zu refused unclassified, %zu hidden\n",
					kCensusLevels[i], c.drawn, c.programs, c.forward, c.plain, c.mask_colours.size(), c.unclassified,
					c.hidden.size());
		}
		std::printf("render.programs: %zu levels, %zu drawn materials, %zu through their programs (%zu forward), %zu "
					"plain, %zu draw a mask "
					"as colour, %zu refused unclassified, %zu hidden\n",
				kLevels, drawn, programs, forward, plain, mask_colours, unclassified, hidden);
		std::printf("render.programs decal mesh materials: %zu, %zu through translated decal programs, %zu lit, %zu "
					"taking target 3, %zu unshaded; %zu carry the light-map branch and %zu the surface light; %zu of "
					"%zu decal instances light-mapped; LOD0 %zu submeshes, %zu with RadiosityTexCoord, %zu "
					"light-mapped-material LOD0 submeshes; all LODs %zu submeshes, %zu with RadiosityTexCoord, %zu "
					"light-mapped-material submeshes, %zu with RadiosityTexCoord, %zu radiosity elsewhere; %zu "
					"light-mapped materials with the light-map flag\n",
				decal_materials, decal_programs, decal_lit, decal_target3, decal_unshaded, decal_branch,
				decal_surface_light, decal_light_mapped_instances, decal_instances, decal_lod0_submeshes,
				decal_lod0_radiosity, decal_light_mapped_lod0_submeshes, decal_submeshes, decal_radiosity_submeshes,
				decal_light_mapped_submeshes, decal_light_mapped_radiosity, decal_other_radiosity,
				decal_light_mapped_variant);
		std::printf("render.programs static light-map slots: %zu static meshes, %zu instances, %zu light-mapped; %zu "
					"light-mapped static material slots (%zu without a LightMap solution, %zu cases, %zu instances), "
					"%zu decal slots; %zu static slots, %zu without a LightMap solution; C1 deferred G-buffer no-LM %zu "
					"cases / %zu slots / %zu instances; forward no-LM %zu / %zu / %zu; missing %zu / %zu / %zu; empty "
					"%zu / %zu / %zu; other no-LM %zu / %zu / %zu\n",
				static_meshes, static_instances, static_light_mapped_instances, light_mapped_static_slots,
				light_mapped_no_variant_slots, light_mapped_no_variant_cases, light_mapped_no_variant_instances,
				light_mapped_decal_slots, static_slot_cases, static_no_variant_cases, c1_cases, c1_slots, c1_instances,
				forward_no_lm_cases, forward_no_lm_slots, forward_no_lm_instances, missing_cases, missing_slots,
				missing_instances, empty_cases, empty_slots, empty_instances, other_no_lm_cases, other_no_lm_slots,
				other_no_lm_instances);
		// SOURCE: notes R21-EN-forward32 A3, A8 and checker 4, 7: composite Static plain draws ignore the entity's
		// light-map entry, so only rigid and skinned Static draws with entries count as light-mapped draw slots.
		// SOURCE: notes R17-EN-lm-decals D4 and the shipped-install census: 5 deferred G-buffer static slots on
		// XP2_Palace and XP3_Desert lack a LightMap solution; MP_007's facade shaders are Dynamic and not light-mapped.
		CHECK(static_meshes == 2631);
		CHECK(static_instances == 31591);
		CHECK(static_light_mapped_instances == 30904);
		CHECK(light_mapped_static_slots == 38153);
		CHECK(light_mapped_no_variant_slots == 100);
		CHECK(light_mapped_no_variant_cases == 44);
		CHECK(light_mapped_no_variant_instances == 100);
		CHECK(light_mapped_decal_slots == 2);
		CHECK(static_slot_cases == 6578);
		CHECK(static_no_variant_cases == 195);
		CHECK(c1_cases == 5);
		CHECK(c1_slots == 18);
		CHECK(c1_instances == 18);
		CHECK(forward_no_lm_cases == 1);
		CHECK(forward_no_lm_slots == 3);
		CHECK(forward_no_lm_instances == 3);
		CHECK(missing_cases == 0);
		CHECK(missing_slots == 0);
		CHECK(missing_instances == 0);
		CHECK(empty_cases == 38);
		CHECK(empty_slots == 79);
		CHECK(empty_instances == 79);
		CHECK(other_no_lm_cases == 0);
		CHECK(other_no_lm_slots == 0);
		CHECK(other_no_lm_instances == 0);
		REQUIRE(c1_rows.size() == 5);
		CHECK(std::count_if(c1_rows.begin(), c1_rows.end(), [](const std::string &p_r) {
			return p_r.find("backdrop_01_alphashader") != std::string::npos;
		}) == 4);
		CHECK(std::count_if(c1_rows.begin(), c1_rows.end(), [](const std::string &p_r) {
			return p_r.find("ss_highwaywall_01_brokenconcrete") != std::string::npos;
		}) == 1);
		for (const std::string &row : c1_rows) {
			CHECK(row.find("gbuffer=1") != std::string::npos);
			CHECK(row.find("in_db=1") != std::string::npos);
			const bool palace_or_desert =
					row.find("XP2_Palace") != std::string::npos || row.find("XP3_Desert") != std::string::npos;
			CHECK(palace_or_desert);
		}
		const auto level_at = [&](std::string_view p_level) {
			return size_t(std::find_if(std::begin(kCensusLevels), std::end(kCensusLevels),
					[&](const char *p_l) { return std::string_view(p_l) == p_level; }) - std::begin(kCensusLevels));
		};
		REQUIRE(level_at("XP2_Palace") < kLevels);
		REQUIRE(level_at("XP3_Desert") < kLevels);
		CHECK(results[level_at("XP2_Palace")].c1_cases == 4);
		CHECK(results[level_at("XP2_Palace")].c1_slots == 17);
		CHECK(results[level_at("XP2_Palace")].c1_instances == 17);
		CHECK(results[level_at("XP3_Desert")].c1_cases == 1);
		CHECK(results[level_at("XP3_Desert")].c1_slots == 1);
		CHECK(results[level_at("XP3_Desert")].c1_instances == 1);
		for (size_t i = 0; i < kLevels; ++i) {
			if (std::string_view(kCensusLevels[i]) != "XP2_Palace" && std::string_view(kCensusLevels[i]) != "XP3_Desert") {
				CHECK_MESSAGE(results[i].c1_cases == 0, kCensusLevels[i]);
			}
		}
		// SOURCE: notes R17-EN-lm-decals D4: MP_007's static assets resolve their variations to LightMap shaders; the
		// two facade shaders without one belong to the Dynamic officebuilding02ruin model (3 instances, no slot).
		CHECK(mp007_tracked_rows.size() == 8);
		for (const std::string &row : mp007_tracked_rows) {
			CHECK(row.find("light_map=1") != std::string::npos);
		}
		CHECK(mp007_destrvertex_rows.size() == 3);
		bool mp007_facade1 = false, mp007_facade2 = false;
		for (const std::string &row : mp007_destrvertex_rows) {
			CHECK(row.find("enlighten=0 instances=3 light_mapped=0") != std::string::npos);
			mp007_facade1 = mp007_facade1 || row.find("facadepreset1uv_destrvertex") != std::string::npos;
			mp007_facade2 = mp007_facade2 || row.find("facadepreset2uvs_destrvertex") != std::string::npos;
		}
		CHECK(mp007_facade1);
		CHECK(mp007_facade2);
		// SOURCE: notes R17-EN-lm-decals D1, D2 and TV1, checker-confirmed: the 29 levels' decal mesh materials
		// draw translated decal programs lit by their instance's light map or probe, not unshaded forward.
		CHECK(decal_materials == 37);
		CHECK(decal_programs == decal_materials);
		CHECK(decal_lit == decal_materials);
		CHECK(decal_target3 == decal_materials);
		CHECK(decal_unshaded == 0);
		CHECK(decal_branch == decal_materials);
		CHECK(decal_surface_light == decal_materials);
		CHECK(decal_light_mapped == 2);
		CHECK(decal_light_mapped_variant == decal_light_mapped);
		CHECK(decal_light_mapped_submeshes == 3);
		CHECK(decal_light_mapped_radiosity == decal_light_mapped_submeshes);
		CHECK(decal_other_radiosity == 0);
		for (const auto &[why, n] : reasons) {
			std::printf("render.programs mask colour %zu: %s\n", n, why.c_str());
		}
		for (std::string_view name : kMaskColourLedger) {
			CHECK_MESSAGE(seen_mask.count(std::string(name)) == 1, name,
					" is in the mask colour ledger but no longer draws its mask as colour");
		}
		for (const auto &[level, shader] : kDrawnThroughPrograms) {
			const size_t at =
					size_t(std::find_if(std::begin(kCensusLevels), std::end(kCensusLevels), [&](const char *p_level) {
						return std::string_view(p_level) == level;
					}) - std::begin(kCensusLevels));
			REQUIRE(at < kLevels);
			CHECK_MESSAGE(results[at].through_programs.count(std::string(shader)) == 1, level, " does not draw ",
					shader, " through its program");
		}
		CHECK(programs > 0);
		const bf3::core::SnapshotDiff diff = bf3::core::diff_snapshots(before, reader.snapshot());
		std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("render.programs: MP_007's simple-surface leaf programs add R12-VG-leaf's translucency from their own "
			  "T, and no full surface does") {
		bf3::core::InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		bf3::core::Result<std::shared_ptr<bf3::core::Install>> install = bf3::core::Install::open(reader);
		REQUIRE(install.ok());
		bf3::core::Result<std::unique_ptr<bf3::core::level::LoadedLevel>> level =
				bf3::core::level::load_level(*install, "MP_007", kCensusMode);
		REQUIRE_MESSAGE(level.ok(), (level.ok() ? std::string() : level.error().message));
		bf3::core::Result<std::unique_ptr<bf3::core::level::World>> world = bf3::core::level::World::traverse(**level);
		REQUIRE(world.ok());
		bf3::core::Result<bf3::core::level::MeshCensus> census = bf3::core::level::mesh_census(**level, **world);
		REQUIRE(census.ok());
		bf3::core::Result<LevelScenePlan> plan = plan_level_scene(**level, **world, *census);
		REQUIRE_MESSAGE(plan.ok(), (plan.ok() ? std::string() : plan.error().message));
		const std::string add = light_pass_translucency("o0.w");
		size_t translucent = 0, opaque = 0, srgb = 0, refused = 0, leaf_cards = 0;
		std::set<std::string> leaves;
		for (const SceneMaterialPlan &mat : plan->materials) {
			if (mat.program < 0 || size_t(mat.program) >= plan->programs.size()) {
				continue;
			}
			const TranslatedProgram &p = plan->programs[size_t(mat.program)]->translated;
			const bool adds = p.code.find(add) != std::string::npos;
			CHECK(adds == p.translucent);
			refused += p.translucency_refusal.empty() ? 0 : 1;
			if (!p.translucent) {
				++opaque;
				CHECK(p.code.find(kTranslucencyGlobal) == std::string::npos);
				continue;
			}
			++translucent;
			CHECK(p.probe);
			CHECK(p.code.find(light_pass_probe()) != std::string::npos);
			std::string writes;
			for (size_t at = p.code.find("\to0."); at != std::string::npos; at = p.code.find("\to0.", at + 1)) {
				const std::string line = p.code.substr(at + 1, p.code.find('\n', at) - at - 1);
				const std::string lanes = line.substr(3, line.find(' ') - 3);
				if (lanes.find('w') != std::string::npos) {
					writes += " " + line;
				}
			}
			const std::string shader = bf3::core::to_lower_ascii(mat.slot.shader);
			const size_t v1 = p.code.find("\tvec4 v1 = ");
			const std::string v1_line =
					v1 == std::string::npos ? std::string() : p.code.substr(v1 + 1, p.code.find('\n', v1) - v1 - 1);
			if (leaves.insert(shader).second) {
				std::printf(
						"render.programs MP_007 T of %s:%s (%s)\n", shader.c_str(), writes.c_str(), v1_line.c_str());
			}
			CHECK(!writes.empty());
			if (shader.starts_with("objects/vegetation/shaders/vegetationtranslucentvertex")) {
				++leaf_cards;
				CHECK(writes.find("v1.yyyy") != std::string::npos);
				CHECK(v1_line.find("COLOR.") != std::string::npos);
			}
			srgb += p.code.find(": source_color,") != std::string::npos ? 1 : 0;
		}
		std::printf("render.programs MP_007: %zu materials add the translucency, %zu do not, %zu fell back without it; "
					"%zu translucent programs sample a colour with sRGB decode\n",
				translucent, opaque, refused, srgb);
		CHECK(leaf_cards > 0);
		CHECK(opaque > 0);
		CHECK(refused == 0);

		const std::string_view leaf_shader = "objects/vegetation/shaders/vegetationtranslucentvertex";
		auto leaf_material = [&](uint32_t p_material) {
			if (p_material >= plan->materials.size()) {
				return false;
			}
			const SceneMaterialPlan &mat = plan->materials[p_material];
			return bf3::core::to_lower_ascii(mat.slot.shader).starts_with(leaf_shader) && mat.program >= 0 &&
					size_t(mat.program) < plan->programs.size() &&
					plan->programs[size_t(mat.program)]->translated.translucent;
		};
		struct LeafColours {
			std::vector<uint8_t> t, blue;
			size_t surfaces = 0, uncoloured = 0, bark_half = 0, no_uv = 0;
		};
		std::map<std::pair<std::string, uint32_t>, LeafColours> leaf_colours;
		std::vector<uint8_t> atlas_t;
		auto uses_atlas = [&](uint32_t p_material) {
			const std::optional<LookMaterial> &look = plan->materials[p_material].look;
			return look &&
					std::find(look->graph_textures.begin(), look->graph_textures.end(), kBeechLeafAtlas) !=
					look->graph_textures.end();
		};
		size_t leaf_meshes = 0;
		std::array<size_t, 3> beech_l{}, beech_m{};
		std::set<uint32_t> requests;
		for (const SceneMeshPlan &mesh : plan->meshes) {
			if (std::none_of(mesh.surface_materials.begin(), mesh.surface_materials.end(), leaf_material) ||
					!requests.insert(mesh.request).second) {
				continue;
			}
			bf3::core::Result<CachedMesh> cached = load_scene_request(nullptr, (*level)->mount(), *plan, mesh.request);
			REQUIRE_MESSAGE(cached.ok(), (cached.ok() ? std::string() : cached.error().message));
			REQUIRE(!cached->mesh.meshes.empty());
			REQUIRE(cached->mesh.lods.size() == cached->mesh.meshes.size());
			++leaf_meshes;
			for (size_t m = 0; m < cached->mesh.meshes.size(); ++m) {
				for (const PreparedSurface &s : cached->mesh.meshes[m].surfaces) {
					if (s.material_index >= mesh.surface_materials.size() ||
							!leaf_material(mesh.surface_materials[s.material_index])) {
						continue;
					}
					const std::string shader = bf3::core::to_lower_ascii(
							plan->materials[mesh.surface_materials[s.material_index]].slot.shader);
					LeafColours &c = leaf_colours[{ shader.substr(shader.rfind('/') + 1), cached->mesh.lods[m] }];
					++c.surfaces;
					if (s.colors.size() != s.vertex_count() * 4) {
						++c.uncoloured;
						continue;
					}
					// SOURCE: notes R12-VG-leaf L1: the LOD preset writes T only on its atlas's leaf half, u <= 1.
					const bool halves = shader.ends_with("lodpreset");
					if (halves && s.uv0.size() != s.vertex_count() * 2) {
						++c.no_uv;
						continue;
					}
					const std::string &res = plan->requests[mesh.request].res;
					std::array<size_t, 3> *beech = nullptr;
					if (!halves && cached->mesh.lods[m] == 0) {
						beech = res.ends_with("treebeech_l_01_mesh")		   ? &beech_l
								: res.ends_with("treebeech_m_02_cluster_mesh") ? &beech_m
																			   : nullptr;
					}
					for (size_t v = 0; v < s.vertex_count(); ++v) {
						if (halves && s.uv0[v * 2] > 1.0f) {
							++c.bark_half;
							continue;
						}
						c.t.push_back(s.colors[v * 4 + 1]);
						c.blue.push_back(s.colors[v * 4 + 2]);
						if (beech != nullptr) {
							(*beech)[0] += 1;
							(*beech)[1] += s.colors[v * 4 + 1] > 0 ? 1 : 0;
							(*beech)[2] += s.colors[v * 4 + 2] > 0 ? 1 : 0;
						}
						if (!halves && uses_atlas(mesh.surface_materials[s.material_index])) {
							atlas_t.push_back(s.colors[v * 4 + 1]);
						}
					}
				}
			}
		}
		REQUIRE(!leaf_colours.empty());
		auto above = [](const std::vector<uint8_t> &p_v) {
			return size_t(std::count_if(p_v.begin(), p_v.end(), [](uint8_t p_x) { return p_x > 0; }));
		};
		auto median_of = [](std::vector<uint8_t> p_v) {
			std::sort(p_v.begin(), p_v.end());
			return p_v.empty() ? 0.0f : float(p_v[p_v.size() / 2]) / 255.0f;
		};
		size_t leaf_vertices = 0, lit = 0;
		for (const auto &[key, c] : leaf_colours) {
			std::printf(
					"render.programs MP_007 leaf colour of %s LOD %u: %zu surfaces, %zu vertices (%zu on the bark half "
					"skipped), T (green) above 0 on %zu, median %.3f, largest %.3f; colour-variation weight (blue) "
					"above 0 on %zu, median %.3f\n",
					key.first.c_str(), unsigned(key.second), c.surfaces, c.t.size(), c.bark_half, above(c.t),
					double(median_of(c.t)),
					c.t.empty() ? 0.0 : double(*std::max_element(c.t.begin(), c.t.end())) / 255.0, above(c.blue),
					double(median_of(c.blue)));
			CHECK_MESSAGE(c.uncoloured == 0, key.first);
			CHECK_MESSAGE(c.no_uv == 0, key.first);
			leaf_vertices += c.t.size();
			lit += above(c.t);
		}
		std::printf("render.programs MP_007 leaf T over %zu meshes, %zu vertices: %zu above 0 (%.1f %%)\n", leaf_meshes,
				leaf_vertices, lit, 100.0 * double(lit) / double(std::max<size_t>(leaf_vertices, 1)));
		CHECK(lit > 0);
		std::printf("render.programs MP_007 beech LOD0 leaves: L tree %zu vertices, T above 0 on %zu, b on %zu; M "
					"cluster %zu, %zu, %zu\n",
				beech_l[0], beech_l[1], beech_l[2], beech_m[0], beech_m[1], beech_m[2]);
		// SOURCE: notes R15-VG-leaf-vc and its checker: T is Color0 green and b blue; the L tree's 1960 LOD0 leaf
		// vertices have T on 745 and b on 189, the M cluster's 634 have both on 392.
		CHECK(beech_l == std::array<size_t, 3>{ 1960, 745, 189 });
		CHECK(beech_m == std::array<size_t, 3>{ 634, 392, 392 });

		bf3::core::Result<LookEnvironment> env = read_look_environment((*level)->db(), **world);
		REQUIRE(env.ok());
		const LookFrame frame = look_frame_of(env->base);
		namespace vec = bf3::core::vec;
		// SOURCE: notes R17-EN-skyvis data fields: ve_mp_007_day02's SkyVisibilityExponent 0.2, CustomEnvmapScale 1.0,
		// CustomEnvmapAmbient 0.0, SkyEnvmap8BitTexScale 0.25, SkyEnvmapShadowScale 0.2 and its custom envmap.
		CHECK(frame.sky_visibility_exponent == doctest::Approx(0.2f));
		CHECK(frame.custom_envmap_scale == doctest::Approx(1.0f));
		CHECK(frame.custom_envmap_ambient == doctest::Approx(0.0f));
		CHECK(frame.sky_envmap_8bit_scale == doctest::Approx(0.25f));
		CHECK(frame.sky_envmap_shadow_scale == doctest::Approx(0.2f));
		CHECK(env->base.custom_envmap == "levels/testrange_lighting/sky/env_02_256_d");
		CHECK(plan->custom_envmap.texture >= 0);
		bf3::core::Result<bf3::core::res::LoadedTexture> custom =
				bf3::core::res::load_texture((*level)->mount(), env->base.custom_envmap);
		REQUIRE(custom.ok());
		CHECK(custom->texture.kind == bf3::core::res::TextureKind::Cube);
		// SOURCE: notes R12-VG-leaf TV1 and TV3 with R5-VG1 Rule 7 (MP_007, red, per unit albedo, shadow 1, probe term
		// omitted): direct 3.746 and 0, hemisphere 0.209 and 0.0624 along H, translucency keyColor 4.1 x 0.05 x T.
		const LookVec3 toward_sun_card{ 0.70710678f, 0.0f, -0.70710678f }, away_card{ -0.70710678f, 0.0f, 0.70710678f };
		const LookVec3 note_h{ 0.421f, 0.778f, -0.421f };
		const float note_direct = 3.746f, note_toward = 0.209f, note_away = 0.0624f, note_add = 4.1f * 0.05f;
		const LookVec3 to_sun = vec::scale(frame.sun_direction, -1.0f);
		auto direct = [&](const LookVec3 &p_n) {
			return frame.sun_color[0] * frame.sun_energy * std::max(0.0f, vec::dot(p_n, to_sun));
		};
		auto hemisphere = [&](const LookVec3 &p_n) {
			const float t = 0.5f + 0.5f * vec::dot(p_n, note_h);
			return env->base.outdoor_ground[0] + (env->base.outdoor_sky[0] - env->base.outdoor_ground[0]) * t;
		};
		// WHY: Godot's sky ambient at a normal is a weighted mean of the sky's cube-pass radiance (look_bridge's bands
		// and lobes), so whatever its filter it lies between the lowest band and the highest band plus both lobes.
		const float ambient_low = std::min({ frame.ambient_up[0], frame.ambient_horizon[0], frame.ambient_down[0] });
		const float ambient_high = std::max({ frame.ambient_up[0], frame.ambient_horizon[0], frame.ambient_down[0] }) +
				frame.sun_lobe.color[0] + frame.back_lobe.color[0];
		std::printf("render.programs MP_007 leaf light (red, per unit albedo): direct %.4f toward the sun (note %.3f), "
					"%.4f away (note 0); BF3 hemisphere from the level's SkyColor and GroundColor %.4f toward, %.4f "
					"away (note %.3f, %.4f); Godot's sky ambient, on draws with no target 3 term, between %.4f and "
					"%.4f (bands up %.4f, horizon %.4f, down %.4f, lobes %.4f and %.4f); translucency %.4f x T\n",
				double(direct(toward_sun_card)), double(note_direct), double(direct(away_card)),
				double(hemisphere(toward_sun_card)), double(hemisphere(away_card)), double(note_toward),
				double(note_away), double(ambient_low), double(ambient_high), double(frame.ambient_up[0]),
				double(frame.ambient_horizon[0]), double(frame.ambient_down[0]), double(frame.sun_lobe.color[0]),
				double(frame.back_lobe.color[0]), double(frame.translucency[0]));
		CHECK(std::fabs(direct(toward_sun_card) - note_direct) <= 0.005f);
		CHECK(direct(away_card) == 0.0f);
		CHECK(std::fabs(hemisphere(toward_sun_card) - note_toward) <= 0.002f);
		CHECK(std::fabs(hemisphere(away_card) - note_away) <= 0.002f);
		CHECK(ambient_low >= hemisphere(away_card));
		CHECK(std::fabs(frame.translucency[0] - note_add) <= 1e-3f);

		const SceneMaterialPlan *beech_leaf = nullptr;
		for (uint32_t i = 0; i < plan->materials.size(); ++i) {
			if (beech_leaf == nullptr && leaf_material(i) && uses_atlas(i) &&
					!bf3::core::to_lower_ascii(plan->materials[i].slot.shader).ends_with("lodpreset")) {
				beech_leaf = &plan->materials[i];
			}
		}
		REQUIRE(beech_leaf != nullptr);
		const TranslatedProgram &leaf_program = plan->programs[size_t(beech_leaf->program)]->translated;
		const std::vector<std::string> &bound = beech_leaf->look->graph_textures;
		const size_t atlas_at = size_t(std::find(bound.begin(), bound.end(), kBeechLeafAtlas) - bound.begin());
		REQUIRE(atlas_at < leaf_program.textures.size());
		const std::string atlas_sampler = "uniform sampler2D t" + std::to_string(leaf_program.textures[atlas_at]);
		const size_t declared = leaf_program.code.find(atlas_sampler + " ");
		REQUIRE(declared != std::string::npos);
		const bool decoded = leaf_program.code.substr(declared, leaf_program.code.find('\n', declared) - declared)
									 .find("source_color") != std::string::npos;
		CHECK(leaf_program.code.find("ALBEDO = o1.xyz * o1.xyz;") != std::string::npos);
		bf3::core::Result<bf3::core::res::LoadedTexture> atlas =
				bf3::core::res::load_texture((*level)->mount(), std::string(kBeechLeafAtlas));
		REQUIRE(atlas.ok());
		std::vector<bf3::core::res::MipSlice> atlas_mips;
		REQUIRE(atlas->mips(atlas_mips).ok());
		std::vector<std::array<float, 4>> atlas_texels;
		REQUIRE((!atlas_mips.empty() && atlas_mips.front().mip == 0 &&
				atlas_mips.front().texels(atlas->texture.format, atlas_texels)));
		const std::array<float, 4> &texel =
				atlas_texels[size_t(kBeechLeafTexelY) * atlas_mips.front().width + kBeechLeafTexelX];
		const std::array<float, 4> *variation = beech_leaf->slot.vector("Colorvariation");
		REQUIRE(variation != nullptr);
		std::array<float, 3> sampled{}, stored{}, albedo{}, add_one{}, data_albedo{}, add_measured{};
		std::vector<uint8_t> sorted_t;
		std::copy_if(atlas_t.begin(), atlas_t.end(), std::back_inserter(sorted_t), [](uint8_t p_t) { return p_t > 0; });
		std::sort(sorted_t.begin(), sorted_t.end());
		REQUIRE(!sorted_t.empty());
		const float measured_t = float(sorted_t[sorted_t.size() / 2]) / 255.0f;
		for (size_t c = 0; c < 3; ++c) {
			sampled[c] = decoded ? srgb_to_linear(texel[c]) : texel[c];
			stored[c] = sampled[c] + kNoteColorVariation[c] * kLeafVariationWeight;
			albedo[c] = stored[c] * stored[c];
			add_one[c] = albedo[c] * frame.translucency[c];
			const float data_stored = sampled[c] + (*variation)[c] * kLeafVariationWeight;
			data_albedo[c] = data_stored * data_stored;
			add_measured[c] = data_albedo[c] * frame.translucency[c] * measured_t;
		}
		std::printf(
				"render.programs MP_007 beech leaf pixel: atlas texel (%u, %u) raw (%.4f, %.4f, %.4f) sampled %s; "
				"with the note's Colorvariation "
				"target 1 (%.4f, %.4f, %.4f), albedo (%.4f, %.4f, %.4f), translucency add at T 1 (%.5f, %.5f, %.5f); "
				"the material's own Colorvariation (%.3f, %.3f, %.3f), albedo (%.4f, %.4f, %.4f); its leaf T above 0 "
				"on %zu of %zu vertices, median of those %.3f, add "
				"(%.5f, %.5f, %.5f)\n",
				unsigned(kBeechLeafTexelX), unsigned(kBeechLeafTexelY), double(texel[0]), double(texel[1]),
				double(texel[2]), decoded ? "through sRGB decode" : "raw", double(stored[0]), double(stored[1]),
				double(stored[2]), double(albedo[0]), double(albedo[1]), double(albedo[2]), double(add_one[0]),
				double(add_one[1]), double(add_one[2]), double((*variation)[0]), double((*variation)[1]),
				double((*variation)[2]), double(data_albedo[0]), double(data_albedo[1]), double(data_albedo[2]),
				sorted_t.size(), atlas_t.size(), double(measured_t), double(add_measured[0]), double(add_measured[1]),
				double(add_measured[2]));
		// SOURCE: notes R13-VG-vectors LV1 to LV3: sampled (0.3871, 0.3810, 0.2581) within 0.004, target 1 (0.3961,
		// 0.3870, 0.2581), albedo (0.1569, 0.1497, 0.0666), translucency add at T 1 (0.03216, 0.02992, 0.01261).
		const std::array<float, 3> lv1{ 0.3871f, 0.3810f, 0.2581f };
		const std::array<float, 3> lv2{ 0.3961f, 0.3870f, 0.2581f }, lv3{ 0.1569f, 0.1497f, 0.0666f };
		const std::array<float, 3> lv3_add{ 0.03216f, 0.02992f, 0.01261f };
		CHECK(!decoded);
		for (size_t c = 0; c < 3; ++c) {
			CHECK_MESSAGE(std::fabs(sampled[c] - lv1[c]) <= 0.004f, "LV1 sampled channel " << c);
			CHECK_MESSAGE(std::fabs(stored[c] - lv2[c]) <= 0.004f, "LV2 target 1 channel " << c);
			CHECK_MESSAGE(std::fabs(albedo[c] - lv3[c]) <= 0.003f, "LV3 albedo channel " << c);
			CHECK_MESSAGE(std::fabs(add_one[c] - lv3_add[c]) <= 6e-4f, "LV3 translucency add channel " << c);
			CHECK(add_measured[c] > 0.0f);
		}
		CHECK(srgb == 0);
		// SOURCE: notes R15-VG-leaf-cv CV1: the beech atlas is treebeech_l_01's, whose leaf material carries
		// Colorvariation (0.055, 0.043, 0.028): a = (0.19545, 0.17974, 0.08183) at b 1.
		const std::array<float, 3> cv1{ 0.19545f, 0.17974f, 0.08183f };
		CHECK((*variation)[0] == doctest::Approx(0.055f));
		CHECK((*variation)[2] == doctest::Approx(0.028f));
		for (size_t c = 0; c < 3; ++c) {
			CHECK_MESSAGE(std::fabs(data_albedo[c] - cv1[c]) <= 2e-4f, "CV1 albedo channel " << c);
		}
		// SOURCE: notes R15-VG-leaf-cv CV2 and its checker: treebeech_m_02_cluster binds the linden atlas through its
		// variation and has no Colorvariation of its own, so the shader database's (0.009, 0.006, 0) applies.
		size_t cluster_leaves = 0;
		for (const SceneMeshPlan &mesh : plan->meshes) {
			if (!plan->requests[mesh.request].res.ends_with("treebeech_m_02_cluster_mesh")) {
				continue;
			}
			for (uint32_t m : mesh.surface_materials) {
				if (!leaf_material(m) ||
						bf3::core::to_lower_ascii(plan->materials[m].slot.shader).ends_with("lodpreset")) {
					continue;
				}
				const LookMaterial &look = *plan->materials[m].look;
				const std::vector<ProgramConstant> &constants = look.graph->translated.constants;
				++cluster_leaves;
				CHECK(std::find(look.graph_textures.begin(), look.graph_textures.end(),
							  "levels/mp_007/props/mp_007_treelindenatlas_01_d") != look.graph_textures.end());
				CHECK(plan->materials[m].slot.vector("Colorvariation") == nullptr);
				for (size_t k = 0; k < constants.size() && k < look.graph_constants.size(); ++k) {
					for (size_t lane = 0; lane < 4; ++lane) {
						const ProgramConstantLane &l = constants[k].lanes[lane];
						if (bf3::core::iequals_ascii(l.value, "Colorvariation") && l.component < 3) {
							CHECK(look.graph_constants[k][lane] == doctest::Approx(kNoteColorVariation[l.component]));
						}
					}
				}
			}
		}
		CHECK(cluster_leaves > 0);

		const GlobalProbe &probe = plan->probe;
		const ProbeDatabase *chosen = probe.chosen >= 0 && size_t(probe.chosen) < probe.databases.size()
				? &probe.databases[size_t(probe.chosen)]
				: nullptr;
		std::printf("render.programs MP_007 global probe %s: runtime %d, probes %d, environment %d, %zu databases, "
					"chosen %s with %s, record %u of %s; R (%.7f, %.7f, %.7f, %.7f) G (%.7f, %.7f, %.7f, %.7f) B "
					"(%.7f, %.7f, %.7f, %.7f)\n",
				probe.on ? "on" : "off", int(probe.runtime_enable), int(probe.probe_enable),
				int(probe.environment_enable), probe.databases.size(), chosen ? chosen->database.c_str() : "-",
				chosen ? chosen->partner.c_str() : "-", probe.record, probe.probe_set.c_str(), double(probe.rows[0][0]),
				double(probe.rows[0][1]), double(probe.rows[0][2]), double(probe.rows[0][3]), double(probe.rows[1][0]),
				double(probe.rows[1][1]), double(probe.rows[1][2]), double(probe.rows[1][3]), double(probe.rows[2][0]),
				double(probe.rows[2][1]), double(probe.rows[2][2]), double(probe.rows[2][3]));
		for (const std::string &note : probe.notes) {
			std::printf("render.programs MP_007 global probe note: %s\n", note.c_str());
		}
		// SOURCE: notes R14-EN-probe-data R4 to R6 and TV1 to TV3: the database levels/mp_007/lighting/enlighten
		// paired with mp_forest_static gives probe set 0's first record, 0.
		REQUIRE(probe.on);
		REQUIRE(chosen != nullptr);
		CHECK(chosen->database == "levels/mp_007/lighting/enlighten");
		CHECK(chosen->partner == "levels/mp_007/lighting/mp_forest_static");
		CHECK(chosen->priority == 2000);
		CHECK_FALSE(chosen->dynamic);
		CHECK(chosen->probe_count == 1952);
		CHECK(probe.probe_set == "levels/mp_007/lighting/enlightenprobeset0");
		CHECK(probe.record == 0);
		// SOURCE: notes R14-EN-probe-vectors PV1: g_shProbeR, g_shProbeG and g_shProbeB.
		const std::array<std::array<float, 4>, 3> pv1{ { { 0.022832016f, -0.034511145f, -0.018697711f, 0.27968410f },
				{ 0.014317766f, -0.055535208f, 0.014781088f, 0.31800905f },
				{ 0.0064185443f, -0.014978863f, 0.046775248f, 0.28460106f } } };
		for (size_t row = 0; row < 3; ++row) {
			for (size_t c = 0; c < 4; ++c) {
				CHECK_MESSAGE(std::fabs(probe.rows[row][c] - pv1[row][c]) <= 5e-7f, "PV1 row ", row, " lane ", c);
			}
		}
		CHECK(leaf_program.probe);
		CHECK(leaf_program.code.find(light_pass_probe_head()) != std::string::npos);
		CHECK(leaf_program.code.find(light_pass_probe()) != std::string::npos);
		// SOURCE: notes R15-VG-gbuf3 F1 and F3: the leaf's probe term goes through target 3's 8-bit store.
		CHECK(leaf_program.code.find("IRRADIANCE = vec4(bf3_target3(max(") != std::string::npos);
		// SOURCE: notes R14-EN-probe-vectors PV2 to PV5: E at up, down, +x and +z, the sun-facing card (PV3), the
		// away-facing card (PV4), and a x E for the two cards with R13-VG-vectors' leaf albedo.
		struct ProbeVector {
			const char *name;
			LookVec3 n;
			std::array<float, 3> e;
			std::array<float, 3> ae;
		};
		const ProbeVector vectors[] = {
			{ "PV2 up", { 0.0f, 1.0f, 0.0f }, { 0.24517f, 0.26247f, 0.26962f }, {} },
			{ "PV2 down", { 0.0f, -1.0f, 0.0f }, { 0.31420f, 0.37354f, 0.29958f }, {} },
			{ "PV2 +x", { 1.0f, 0.0f, 0.0f }, { 0.30252f, 0.33233f, 0.29102f }, {} },
			{ "PV2 +z", { 0.0f, 0.0f, 1.0f }, { 0.26099f, 0.33279f, 0.33138f }, {} },
			{ "PV3", toward_sun_card, { 0.30905f, 0.31768f, 0.25606f }, { 0.04849f, 0.04757f, 0.01705f } },
			{ "PV4", away_card, { 0.25032f, 0.31834f, 0.31314f }, { 0.03927f, 0.04767f, 0.02085f } },
		};
		for (const ProbeVector &v : vectors) {
			const std::array<float, 3> e = probe_irradiance(probe, v.n);
			std::printf("render.programs MP_007 probe %s: E (%.5f, %.5f, %.5f), a x E (%.5f, %.5f, %.5f)\n", v.name,
					double(e[0]), double(e[1]), double(e[2]), double(albedo[0] * e[0]), double(albedo[1] * e[1]),
					double(albedo[2] * e[2]));
			for (size_t c = 0; c < 3; ++c) {
				CHECK_MESSAGE(std::fabs(e[c] - v.e[c]) <= 6e-5f, v.name, " E channel ", c);
				if (v.ae[0] > 0.0f) {
					CHECK_MESSAGE(std::fabs(albedo[c] * e[c] - v.ae[c]) <= 1e-3f, v.name, " a x E channel ", c);
				}
			}
		}
		// SOURCE: notes R15-EN-object-probe TV1, TV2 and R15-EN-vectors V3: the tree takes set 52 alone, (-100, 147,
		// 700) set 139 at 0.0646 and set 79 at 0.9354; the bark's E at three normals.
		const ProbeField &field = plan->probe_field;
		REQUIRE(field.on);
		CHECK(field.volumes.size() == 153);
		CHECK(field.records.size() == 1952);
		const auto volume_name = [&](const ProbeWeight &p_w) { return field.volumes[p_w.volume].name; };
		const ProbeSample tree = sample_probe_field(field, { 89.3f, 135.2f, 413.5f });
		const ProbeSample blended = sample_probe_field(field, { -100.0f, 147.0f, 700.0f });
		std::printf("render.programs MP_007 object probe at the tree: %zu volumes, first %s at %.4f; at (-100, 147, "
					"700): %zu volumes, global %.4f\n",
				tree.weights.size(), tree.weights.empty() ? "-" : volume_name(tree.weights.front()).c_str(),
				tree.weights.empty() ? 0.0 : double(tree.weights.front().weight), blended.weights.size(),
				double(blended.global_weight));
		REQUIRE(tree.weights.size() == 1);
		CHECK(volume_name(tree.weights[0]) == "levels/mp_007/lighting/enlightenprobeset52");
		CHECK(tree.weights[0].inside);
		CHECK(tree.weights[0].weight == 1.0f);
		const std::array<std::array<float, 4>, 4> tv1{ { { 0.015073f, 0.051068f, -0.017849f, 0.163200f },
				{ 0.007019f, 0.046625f, 0.013033f, 0.176967f }, { 0.002438f, 0.082656f, 0.042652f, 0.139988f },
				{ -0.010646f, 0.431044f, -0.000943f, 0.543700f } } };
		const std::array<std::array<float, 4>, 4> tv2{ { { 0.018532f, 0.044726f, -0.014585f, 0.158525f },
				{ 0.011783f, 0.039807f, 0.014513f, 0.172131f }, { 0.005586f, 0.075042f, 0.042445f, 0.135511f },
				{ 0.000881f, 0.402611f, 0.003037f, 0.510175f } } };
		for (size_t row = 0; row < 4; ++row) {
			for (size_t c = 0; c < 4; ++c) {
				CHECK_MESSAGE(std::fabs(tree.rows[row][c] - tv1[row][c]) <= 2e-6f, "TV1 row ", row, " lane ", c);
				CHECK_MESSAGE(std::fabs(blended.rows[row][c] - tv2[row][c]) <= 5e-6f, "TV2 row ", row, " lane ", c);
			}
		}
		REQUIRE(blended.weights.size() == 2);
		CHECK(volume_name(blended.weights[0]) == "levels/mp_007/lighting/enlightenprobeset139");
		CHECK(blended.weights[0].weight == doctest::Approx(0.0646f).epsilon(2e-3));
		CHECK(volume_name(blended.weights[1]) == "levels/mp_007/lighting/enlightenprobeset79");
		CHECK(blended.weights[1].weight == doctest::Approx(0.9354f).epsilon(2e-4));
		CHECK(blended.global_weight == 0.0f);
		const std::pair<bf3::core::Vec3, std::array<float, 3>> bark[] = {
			{ { 0.7071f, 0.0f, -0.7071f }, { 0.18648f, 0.17271f, 0.11155f } },
			{ { -0.7071f, 0.0f, 0.7071f }, { 0.13992f, 0.18122f, 0.16842f } },
			{ { 0.0f, 1.0f, 0.0f }, { 0.21427f, 0.22359f, 0.22264f } },
		};
		for (const auto &[n, e] : bark) {
			const std::array<float, 3> got = probe_irradiance(tree.rows, n);
			for (size_t c = 0; c < 3; ++c) {
				CHECK_MESSAGE(std::fabs(got[c] - e[c]) <= 3e-5f, "V3 bark E channel ", c);
			}
		}
		// SOURCE: notes R15-EN-surfaces S3 and checker C13: the bark (vegetationpreset) program writes its object's
		// probe into target 3; the leaf takes the fixup's global probe and no object term.
		const auto bark_material =
				std::find_if(plan->materials.begin(), plan->materials.end(), [](const SceneMaterialPlan &p_m) {
					return bf3::core::to_lower_ascii(p_m.slot.shader).ends_with("/vegetationpreset") &&
							p_m.program >= 0;
				});
		REQUIRE(bark_material != plan->materials.end());
		const std::string &bark_code = plan->programs[size_t(bark_material->program)]->translated.code;
		CHECK(bark_code.find(surface_light_head()) != std::string::npos);
		CHECK(bark_code.find(surface_light_fragment(kSurfaceLightNormal, false, {}, true)) != std::string::npos);
		// SOURCE: notes R15-EN-surfaces S5 and S7: the bark's target 3 takes its normal-mapped normal.
		CHECK(bark_code.find(std::string(kSurfaceLightNormal) + " = normalize(TANGENT * bf3_nm_xy.x") !=
				std::string::npos);
		CHECK(bark_code.find(surface_light_fragment("NORMAL", false)) == std::string::npos);
		CHECK(bark_code.find(surface_light_map_branch()) == std::string::npos);
		CHECK(bark_code.find(surface_light_vertex()) != std::string::npos);
		CHECK(leaf_program.code.find(surface_light_fragment(kSurfaceLightNormal, false)) == std::string::npos);
		// SOURCE: notes R15-VG-gbuf3 GV1 and GV2: target 3's 8-bit round trip of PV3's and PV4's E.
		const std::pair<std::array<float, 3>, std::array<float, 3>> gv[] = {
			{ { 0.30905f, 0.31768f, 0.25606f }, { 0.30856f, 0.31803f, 0.25578f } },
			{ { 0.25032f, 0.31834f, 0.31314f }, { 0.25037f, 0.31803f, 0.31262f } },
		};
		for (const auto &[e, decoded] : gv) {
			const std::array<float, 3> got = target3_round_trip(e);
			for (size_t c = 0; c < 3; ++c) {
				CHECK_MESSAGE(std::fabs(got[c] - decoded[c]) <= 1e-5f, "GV target 3 channel ", c);
			}
		}
		const LightMapSet &light_maps = plan->light_maps;
		REQUIRE(light_maps.databases.size() == 1);
		const LightMapDatabase &maps = light_maps.databases.front();
		std::printf("render.programs MP_007 light maps %s from %s: %zu tiles, %zu mesh entries, %s, %s, %s; %zu of %zu "
					"instances light-mapped\n",
				light_maps.on ? "on" : "off", maps.database.c_str(), maps.tiles.size(), maps.instances.size(),
				maps.luma.name.c_str(), maps.chroma.name.c_str(), maps.direction.name.c_str(),
				size_t(std::count_if(plan->instances.begin(), plan->instances.end(),
						[](const SceneInstancePlan &p_i) { return p_i.light_map.has_value(); })),
				plan->instances.size());
		for (const std::string &note : light_maps.notes) {
			std::printf("render.programs MP_007 light maps note: %s\n", note.c_str());
		}
		REQUIRE(light_maps.on);
		CHECK(light_maps.terrain == 0);
		CHECK(maps.database == "levels/mp_007/lighting/enlighten");
		CHECK(maps.luma.name == "levels/mp_007/lighting/mp_forest_static_irradiancelumatexture");
		CHECK(maps.sky_visibility.name == "levels/mp_007/lighting/enlighten_skyvisibilitytexture");
		bf3::core::Result<std::vector<LightMapImages>> all_images =
				load_light_map_images((*level)->mount(), light_maps);
		REQUIRE_MESSAGE(all_images.ok(), (all_images.ok() ? std::string() : all_images.error().message));
		REQUIRE(all_images->size() == 1);
		const LightMapImages *images = &all_images->front();
		CHECK(images->luma.width == 512);
		CHECK(images->luma.height == 1024);
		// SOURCE: notes R15-EN-vectors V1: the terrain at (89.3, 413.5), tile 14, E (0.19607, 0.20426, 0.21246) facing
		// up and (0.16735, 0.17435, 0.18134) at n_y 0.7071; at (-100, 700), tile 23, (0.19096, 0.19468, 0.19865).
		const struct {
			float x, z, n_y;
			std::array<float, 3> e;
		} terrain[] = { { 89.3f, 413.5f, 1.0f, { 0.19607f, 0.20426f, 0.21246f } },
			{ 89.3f, 413.5f, 0.70710678f, { 0.16735f, 0.17435f, 0.18134f } },
			{ -100.0f, 700.0f, 1.0f, { 0.19096f, 0.19468f, 0.19865f } } };
		for (const auto &t : terrain) {
			const std::optional<std::array<float, 3>> e = terrain_light_map_irradiance(
					light_maps, *all_images, terrain_tile_at(light_maps, t.x, t.z), t.x, t.z, t.n_y);
			REQUIRE(e.has_value());
			std::printf("render.programs MP_007 terrain light map at (%.1f, %.1f) n_y %.4f: E (%.5f, %.5f, %.5f)\n",
					double(t.x), double(t.z), double(t.n_y), double((*e)[0]), double((*e)[1]), double((*e)[2]));
			for (size_t c = 0; c < 3; ++c) {
				CHECK_MESSAGE(std::fabs((*e)[c] - t.e[c]) <= 2e-5f, "V1 terrain E channel ", c);
			}
		}
		// SOURCE: notes R15-EN-vectors V2: the rock wall's first table entry at RadiosityTexCoord (0.11060, 0.95557),
		// uv (0.005184, 0.709723), world normal (0.7532, -0.4466, -0.4829): E (0.12159, 0.10657, 0.06649).
		REQUIRE(!maps.instances.empty());
		const std::array<float, 2> rock_uv = light_map_uv(maps.instances.front(), 0.11060f, 0.95557f);
		CHECK(rock_uv[0] == doctest::Approx(0.005184f).epsilon(1e-3));
		CHECK(rock_uv[1] == doctest::Approx(0.709723f).epsilon(1e-5));
		const std::array<float, 3> rock =
				mesh_light_map_irradiance(*images, rock_uv[0], rock_uv[1], { 0.7532f, -0.4466f, -0.4829f });
		const std::array<float, 3> rock_e{ 0.12159f, 0.10657f, 0.06649f };
		std::printf("render.programs MP_007 rock light map: uv (%.6f, %.6f) E (%.5f, %.5f, %.5f)\n", double(rock_uv[0]),
				double(rock_uv[1]), double(rock[0]), double(rock[1]), double(rock[2]));
		for (size_t c = 0; c < 3; ++c) {
			CHECK_MESSAGE(std::fabs(rock[c] - rock_e[c]) <= 1e-4f, "V2 rock E channel ", c);
		}
		// SOURCE: notes R15-EN-vectors V2 and R17-EN-skyvis test vectors: the rock pixel's sky visibility 0.3597,
		// stored as 92 / 255.
		const float rock_v = sample_light_map(images->sky_visibility, rock_uv[0], rock_uv[1])[0];
		std::printf("render.programs MP_007 rock sky visibility %.5f\n", double(rock_v));
		CHECK(std::fabs(rock_v - 0.3597f) <= 1e-4f);
		CHECK(target2_store(rock_v) == 92.0f / 255.0f);
		size_t rock_placed = 0, rock_matched = 0;
		for (const SceneInstancePlan &inst : plan->instances) {
			if (inst.mesh >= plan->meshes.size() || plan->meshes[inst.mesh].asset != maps.instances.front().mesh) {
				continue;
			}
			++rock_placed;
			rock_matched += inst.light_map ? 1 : 0;
			CHECK(plan->meshes[inst.mesh].enlighten_type == EnlightenType::Static);
		}
		std::printf("render.programs MP_007 rock wall: %zu placed, %zu light-mapped\n", rock_placed, rock_matched);
		CHECK(rock_placed > 0);
		CHECK(rock_matched == rock_placed);
		// SOURCE: notes R15-EN-vectors V2 and R15-EN-surfaces S4: the rock's vertex at local (-1.5527, 12.5625,
		// -4.0977) carries RadiosityTexCoord (0.11060, 0.95557).
		const auto rock_mesh = std::find_if(plan->meshes.begin(), plan->meshes.end(),
				[&](const SceneMeshPlan &p_m) { return p_m.asset == maps.instances.front().mesh; });
		REQUIRE(rock_mesh != plan->meshes.end());
		bf3::core::Result<CachedMesh> rock_cached =
				load_scene_request(nullptr, (*level)->mount(), *plan, rock_mesh->request);
		REQUIRE(rock_cached.ok());
		REQUIRE(!rock_cached->mesh.meshes.empty());
		size_t radiosity_vertices = 0, rock_vertex = 0;
		for (const PreparedSurface &s : rock_cached->mesh.meshes.front().surfaces) {
			radiosity_vertices += s.uv_radiosity.size() / 2;
			for (size_t v = 0; v < s.vertex_count() && s.uv_radiosity.size() == s.vertex_count() * 2; ++v) {
				if (std::fabs(s.positions[v * 3] + 1.5527f) < 2e-3f &&
						std::fabs(s.positions[v * 3 + 1] - 12.5625f) < 2e-3f &&
						std::fabs(s.positions[v * 3 + 2] + 4.0977f) < 2e-3f) {
					rock_vertex += std::fabs(s.uv_radiosity[v * 2] - 0.11060f) < 1e-4f &&
									std::fabs(s.uv_radiosity[v * 2 + 1] - 0.95557f) < 1e-4f
							? 1
							: 0;
				}
			}
		}
		std::printf(
				"render.programs MP_007 rock wall LOD0: %zu vertices with a RadiosityTexCoord, %zu at V2's vertex\n",
				radiosity_vertices, rock_vertex);
		CHECK(rock_vertex > 0);
		// SOURCE: notes R15-EN-object-probe P1 and checker C3: a mesh entity's probe slot sits at its local box centre
		// in the world; the rock wall's box is its MeshSet's stored bounds.
		bf3::core::Result<MeshHead> rock_head =
				read_mesh_head((*level)->mount(), plan->requests[rock_mesh->request].res);
		REQUIRE(rock_head.ok());
		REQUIRE(rock_mesh->local_box.has_value());
		const std::array<bf3::core::Vec3, 2> &rock_box = *rock_mesh->local_box;
		CHECK(rock_box[0].x == rock_head->mesh.bounds_min.x);
		CHECK(rock_box[1].y == rock_head->mesh.bounds_max.y);
		CHECK(rock_box[1].z == rock_head->mesh.bounds_max.z);
		bf3::core::Vec3 surface_lo{ 1e9f, 1e9f, 1e9f }, surface_hi{ -1e9f, -1e9f, -1e9f };
		for (const PreparedSurface &s : rock_cached->mesh.meshes.front().surfaces) {
			for (size_t v = 0; v < s.vertex_count(); ++v) {
				for (size_t a = 0; a < 3; ++a) {
					surface_lo[a] = std::min(surface_lo[a], s.positions[v * 3 + a]);
					surface_hi[a] = std::max(surface_hi[a], s.positions[v * 3 + a]);
				}
			}
		}
		const auto rock_instance = std::find_if(plan->instances.begin(), plan->instances.end(),
				[&](const SceneInstancePlan &p_i) { return p_i.mesh == size_t(rock_mesh - plan->meshes.begin()); });
		REQUIRE(rock_instance != plan->instances.end());
		const bf3::core::Vec3 centre{ 0.5f * (rock_box[0].x + rock_box[1].x), 0.5f * (rock_box[0].y + rock_box[1].y),
			0.5f * (rock_box[0].z + rock_box[1].z) };
		CHECK(!rock_mesh->bake.has_value());
		const bf3::core::Vec3 slot = rock_instance->transform.transform_point(centre);
		const bf3::core::Vec3 got_slot = instance_probe_position(*plan, *rock_instance);
		std::printf("render.programs MP_007 rock wall probe slot (%.3f, %.3f, %.3f) from the MeshSet box centre (%.3f, "
					"%.3f, %.3f); the LOD0 surfaces' box centre is (%.3f, %.3f, %.3f)\n",
				double(got_slot.x), double(got_slot.y), double(got_slot.z), double(centre.x), double(centre.y),
				double(centre.z), double(0.5f * (surface_lo.x + surface_hi.x)),
				double(0.5f * (surface_lo.y + surface_hi.y)), double(0.5f * (surface_lo.z + surface_hi.z)));
		CHECK(std::fabs(got_slot.x - slot.x) < 1e-4f);
		CHECK(std::fabs(got_slot.y - slot.y) < 1e-4f);
		CHECK(std::fabs(got_slot.z - slot.z) < 1e-4f);
		const ObjectSurfaceLight rock_light = instance_surface_light(*plan, *rock_instance);
		const ProbeSample rock_sample = sample_probe_field(field, slot);
		CHECK(rock_light.probe);
		CHECK(rock_light.light_map);
		for (size_t row = 0; row < 4; ++row) {
			for (size_t c = 0; c < 4; ++c) {
				CHECK(rock_light.rows[row][c] == doctest::Approx(rock_sample.rows[row][c]).epsilon(1e-5));
			}
		}
		// SOURCE: notes R15-EN-object-probe P1 and checker C3: the slot is the box centre's world position, so a baked
		// mesh's slot carries the bake's linear part as its baked surfaces do.
		size_t boxless = 0;
		std::vector<size_t> baked_instances(plan->meshes.size(), 0);
		for (const SceneInstancePlan &inst : plan->instances) {
			if (inst.tree != kNoSceneTree) {
				continue;
			}
			boxless += plan->meshes[inst.mesh].local_box ? 0 : 1;
			baked_instances[inst.mesh] += plan->meshes[inst.mesh].bake ? 1 : 0;
		}
		CHECK(boxless == 0);
		const size_t baked_mesh =
				size_t(std::max_element(baked_instances.begin(), baked_instances.end()) - baked_instances.begin());
		REQUIRE(baked_instances[baked_mesh] > 0);
		const SceneMeshPlan &washed = plan->meshes[baked_mesh];
		bf3::core::Result<CachedMesh> washed_cached =
				load_scene_request(nullptr, (*level)->mount(), *plan, washed.request);
		REQUIRE(washed_cached.ok());
		bf3::core::Result<PreparedSceneMesh> washed_baked =
				prepare_scene_mesh(nullptr, (*level)->mount(), *plan, uint32_t(baked_mesh), washed_cached->mesh);
		REQUIRE(washed_baked.ok());
		bf3::core::Vec3 baked_lo{ 1e9f, 1e9f, 1e9f }, baked_hi{ -1e9f, -1e9f, -1e9f };
		for (const PreparedSurface &s : washed_baked->lod0.surfaces) {
			for (size_t v = 0; v < s.vertex_count(); ++v) {
				for (size_t a = 0; a < 3; ++a) {
					baked_lo[a] = std::min(baked_lo[a], s.positions[v * 3 + a]);
					baked_hi[a] = std::max(baked_hi[a], s.positions[v * 3 + a]);
				}
			}
		}
		const auto washed_instance = std::find_if(plan->instances.begin(), plan->instances.end(),
				[&](const SceneInstancePlan &p_i) { return p_i.mesh == baked_mesh; });
		REQUIRE(washed_instance != plan->instances.end());
		const bf3::core::Vec3 baked_slot =
				washed_instance->transform.transform_point({ 0.5f * (baked_lo.x + baked_hi.x),
						0.5f * (baked_lo.y + baked_hi.y), 0.5f * (baked_lo.z + baked_hi.z) });
		const bf3::core::Vec3 washed_slot = instance_probe_position(*plan, *washed_instance);
		std::printf(
				"render.programs MP_007 baked mesh %s (%zu placed): slot (%.3f, %.3f, %.3f), baked surfaces' centre "
				"(%.3f, %.3f, %.3f)\n",
				plan->requests[washed.request].res.c_str(), baked_instances[baked_mesh], double(washed_slot.x),
				double(washed_slot.y), double(washed_slot.z), double(baked_slot.x), double(baked_slot.y),
				double(baked_slot.z));
		CHECK(std::fabs(washed_slot.x - baked_slot.x) < 0.01f);
		CHECK(std::fabs(washed_slot.y - baked_slot.y) < 0.01f);
		CHECK(std::fabs(washed_slot.z - baked_slot.z) < 0.01f);
		// SOURCE: notes R15-EN-surfaces checker C1: 52 of MP_007's 643 shaders bind the light-map textures, and every
		// drawn material of a light-mapped instance on MP_007 has one of those shaders.
		std::unique_ptr<LookResolver> resolver = LookResolver::open((*level)->mount());
		REQUIRE(resolver != nullptr);
		const std::span<const SurfaceShader> all_shaders = resolver->shaders().all();
		const size_t light_map_shaders = size_t(std::count_if(all_shaders.begin(), all_shaders.end(),
				[](const SurfaceShader &p_s) { return has_light_map_variant(p_s); }));
		size_t mapped_draws = 0, unmapped_draws = 0, forward_mapped = 0, forward_probe = 0;
		for (const SceneInstancePlan &inst : plan->instances) {
			if (!inst.light_map) {
				continue;
			}
			const bool composite = plan->meshes[inst.mesh].composite;
			for (uint32_t m : plan->meshes[inst.mesh].surface_materials) {
				if (m >= plan->materials.size() || plan->materials[m].program < 0) {
					continue;
				}
				const SceneMaterialPlan &mat = plan->materials[m];
				const std::string &code = plan->programs[size_t(mat.program)]->translated.code;
				// SOURCE: notes R21-EN-forward32 A3, A8 and checker 4, 7: a composite plain draw sets only the probe
				// slot even with a light-map entry; a rigid or skinned Static draw with an entry takes LightMap.
				if (mat.look && mat.look->shader_transparent && !mat.look->shader_decal) {
					const SurfaceShader *shader =
							resolver->shaders().by_name(bf3::core::to_lower_ascii(mat.slot.shader));
					const bool variant = !composite && shader != nullptr && has_light_map_variant(*shader);
					const bool mapped = code.find("global uniform sampler2D " + std::string(kLightMapLumaGlobal)) !=
							std::string::npos;
					CHECK_MESSAGE(mapped == variant, mat.slot.shader);
					++(mapped ? forward_mapped : forward_probe);
					continue;
				}
				const bool mapped = code.find(surface_light_map_branch()) != std::string::npos;
				++(mapped ? mapped_draws : unmapped_draws);
			}
		}
		std::printf("render.programs MP_007 light-map shaders: %zu of %zu; light-mapped instances' draws: %zu with the "
					"light map, %zu without; blended: %zu through their LightMap variant, %zu through their "
					"LightProbe one\n",
				light_map_shaders, all_shaders.size(), mapped_draws, unmapped_draws, forward_mapped, forward_probe);
		CHECK(light_map_shaders == 52);
		CHECK(mapped_draws > 0);
		CHECK(unmapped_draws == 0);
		CHECK(forward_mapped == 0);
		CHECK(forward_probe > 0);
		// SOURCE: notes R15-EN-surfaces S1: an entry matches only a placement with the same 1 cm / 0.01 key.
		// INFERRED: BF3 misses MP_007's 8 entries no placement matches too. Settle: BF3's composed placements compared.
		std::vector<size_t> entry_uses(maps.instances.size(), 0);
		for (const SceneInstancePlan &inst : plan->instances) {
			if (inst.light_map) {
				++entry_uses[inst.light_map->entry];
			}
		}
		size_t unmatched_entries = 0;
		float nearest_unmatched = 1e9f;
		for (size_t e = 0; e < maps.instances.size(); ++e) {
			if (entry_uses[e] != 0) {
				continue;
			}
			++unmatched_entries;
			const bf3::core::Vec3 &at = maps.instances[e].rows[3];
			float nearest = 1e9f;
			for (const SceneInstancePlan &inst : plan->instances) {
				if (plan->meshes[inst.mesh].asset == maps.instances[e].mesh) {
					const bf3::core::Vec3 &t = inst.transform.trans;
					nearest = std::min(nearest,
							std::sqrt((t.x - at.x) * (t.x - at.x) + (t.y - at.y) * (t.y - at.y) +
									(t.z - at.z) * (t.z - at.z)));
				}
			}
			nearest_unmatched = std::min(nearest_unmatched, nearest);
			std::printf(
					"render.programs MP_007 light-map entry %zu at (%.3f, %.3f, %.3f) unmatched: nearest placement of "
					"its mesh %.3f m away\n",
					e, double(at.x), double(at.y), double(at.z), double(nearest));
		}
		CHECK(unmatched_entries == 8);
		CHECK(nearest_unmatched >= 0.005f);
		// WHY: a light-mapped instance draws whichever LOD its distance picks (notes R17-VG-lod L4), and a surface
		// whose program reads the light map reads it through that LOD's RadiosityTexCoord.
		const std::string light_map_branch = surface_light_map_branch();
		std::set<uint32_t> mapped_meshes;
		for (const SceneInstancePlan &inst : plan->instances) {
			if (inst.light_map.has_value() && inst.mesh < plan->meshes.size()) {
				mapped_meshes.insert(inst.mesh);
			}
		}
		size_t lower_lods = 0, lower_reads = 0, lower_without = 0, first_reads = 0, first_without = 0;
		for (const uint32_t m : mapped_meshes) {
			bf3::core::Result<CachedMesh> cached =
					load_scene_request(nullptr, (*level)->mount(), *plan, plan->meshes[m].request);
			REQUIRE_MESSAGE(cached.ok(), (cached.ok() ? std::string() : cached.error().message));
			bf3::core::Result<PreparedSceneMesh> prepared =
					prepare_scene_mesh(nullptr, (*level)->mount(), *plan, m, cached->mesh);
			REQUIRE_MESSAGE(prepared.ok(), (prepared.ok() ? std::string() : prepared.error().message));
			const std::vector<uint32_t> &slots = plan->meshes[m].surface_materials;
			const auto reads_map = [&](const PreparedSurface &p_s) {
				const uint32_t mat = p_s.material_index < slots.size() ? slots[p_s.material_index] : UINT32_MAX;
				return mat < plan->materials.size() && plan->materials[mat].program >= 0 &&
						plan->programs[size_t(plan->materials[mat].program)]->translated.code.find(light_map_branch) !=
						std::string::npos;
			};
			const auto carries_uv = [](const PreparedSurface &p_s) {
				return p_s.vertex_count() > 0 && p_s.uv_radiosity.size() == p_s.vertex_count() * 2;
			};
			for (const PreparedSurface &s : prepared->lod0.surfaces) {
				first_reads += reads_map(s) ? 1 : 0;
				first_without += reads_map(s) && !carries_uv(s) ? 1 : 0;
			}
			for (const auto &[index, lod] : prepared->lods) {
				++lower_lods;
				for (const PreparedSurface &s : lod.surfaces) {
					lower_reads += reads_map(s) ? 1 : 0;
					lower_without += reads_map(s) && !carries_uv(s) ? 1 : 0;
				}
			}
		}
		std::printf(
				"render.programs MP_007 light-mapped meshes: %zu; first drawn LODs: %zu surfaces read the light map, "
				"%zu of them without RadiosityTexCoord; %zu lower LODs: %zu surfaces read it, %zu without\n",
				mapped_meshes.size(), first_reads, first_without, lower_lods, lower_reads, lower_without);
		CHECK(lower_lods > 0);
		CHECK(lower_reads > 0);
		CHECK(first_without == 0);
		CHECK(lower_without == 0);
		// SOURCE: notes R15-EN-surfaces S2: the light maps' own gates (Enable, mode, LightMapsEnable, the textures)
		// decide a light-mapped draw, not LightProbeEnable.
		const std::string map_branch = surface_light_map_branch();
		CHECK(map_branch.find(std::string(kLightMapGlobal) + " > 0.5") != std::string::npos);
		CHECK(map_branch.find("bf3_sl_w = 1.0;") != std::string::npos);
		CHECK(surface_light_fragment(kSurfaceLightNormal, true).find("bf3_target3(bf3_sl_e), bf3_sl_w);") !=
				std::string::npos);
		// SOURCE: notes R5-VG1 4 test vectors: MP_007's hemisphere direction H = (0.421, 0.778, -0.421), unnormalised.
		for (size_t c = 0; c < 3; ++c) {
			CHECK_MESSAGE(std::fabs(frame.hemisphere_direction[c] - note_h[c]) <= 6e-4f, "H lane ", c);
			CHECK(frame.hemisphere_top[c] == env->base.outdoor_sky[c]);
			CHECK(frame.hemisphere_bottom[c] == env->base.outdoor_ground[c]);
		}
		CHECK(leaf_program.code.find(light_pass_hemisphere()) != std::string::npos);
		CHECK(leaf_program.code.find("vec3(0.0))), 1.0);") != std::string::npos);
		// SOURCE: notes R15-EN-surfaces S10 and its checker C10: MP_007 has Enlighten on in mode 1, so its light pass
		// is the skyVis variant, which takes no hemisphere.
		CHECK(probe.sky_visibility_pass);
		const LightPassHemisphere applied = light_pass_hemisphere_of(frame, probe.sky_visibility_pass);
		for (size_t c = 0; c < 3; ++c) {
			CHECK(applied.top[c] == 0.0f);
			CHECK(applied.bottom[c] == 0.0f);
		}
		// WHY: a pixel's ambient is what its program writes: target 3 at its weight, Godot's sky ambient at one minus
		// the IRRADIANCE weight (all of it with no IRRADIANCE write), and the hemisphere where the code adds it.
		struct ProgramAmbient {
			float target3 = 0.0f;
			float sky = 1.0f;
			bool hemisphere = false;
		};
		const auto weight_of = [&](const std::string &p_token) {
			if (p_token == "1.0") {
				return 1.0f;
			}
			if (p_token == "bf3_sl_w") {
				return field.on ? 1.0f : 0.0f;
			}
			if (p_token == "bf3_tl_on") {
				return light_maps.on ? 1.0f : 0.0f;
			}
			if (p_token == "max(bf3_tl_on, " + std::string(kSkyVisibilityPassGlobal) + ")") {
				return light_maps.on || plan->probe.sky_visibility_pass ? 1.0f : 0.0f;
			}
			FAIL_CHECK("unknown ambient weight ", p_token);
			return 0.0f;
		};
		const auto ambient_of = [&](const std::string &p_code) {
			ProgramAmbient a;
			// WHY: Godot mixes its sky ambient toward IRRADIANCE.rgb by IRRADIANCE.a, so the target 3 weight is the rgb
			// factor times a and the sky keeps 1 - a.
			const std::string term = "IRRADIANCE = vec4(bf3_target3(";
			const size_t at = p_code.find(term);
			if (at != std::string::npos) {
				const std::string line = p_code.substr(at, p_code.find('\n', at) - at);
				size_t close = term.size();
				for (int depth = 1; close < line.size() && depth > 0; ++close) {
					depth += line[close] == '(' ? 1 : line[close] == ')' ? -1 : 0;
				}
				const size_t comma = line.find(", ", close);
				const size_t end = line.rfind(");");
				REQUIRE(comma != std::string::npos);
				REQUIRE(end != std::string::npos);
				const std::string factor = line.substr(close, comma - close);
				const float alpha = weight_of(line.substr(comma + 2, end - comma - 2));
				a.target3 = (factor.empty() ? 1.0f : weight_of(factor.substr(factor.find(" * ") + 3))) * alpha;
				a.sky = 1.0f - alpha;
			}
			a.hemisphere = p_code.find(light_pass_hemisphere()) != std::string::npos;
			return a;
		};
		LookVec3 sky_low{};
		for (size_t c = 0; c < 3; ++c) {
			sky_low[c] = std::min({ frame.ambient_up[c], frame.ambient_horizon[c], frame.ambient_down[c] });
		}
		const auto rock_program = std::find_if(rock_mesh->surface_materials.begin(), rock_mesh->surface_materials.end(),
				[&](uint32_t p_m) { return plan->materials[p_m].program >= 0; });
		REQUIRE(rock_program != rock_mesh->surface_materials.end());
		const std::string &rock_code = plan->programs[size_t(plan->materials[*rock_program].program)]->translated.code;
		const std::string rock_generic = look_generic_code(look_generic_index(plan->materials[*rock_program], false));
		CHECK(rock_generic.find(surface_light_map_branch()) != std::string::npos);
		CHECK(rock_code.find(surface_light_map_branch()) != std::string::npos);
		// WHY: render.terrain checks that every MP_007 terrain material carries this target 3 term and the hemisphere.
		const std::string terrain_code =
				terrain_light_fragment("(MODEL_MATRIX * vec4(terrain_normal, 0.0)).xyz") + light_pass_hemisphere();
		const auto terrain_e = [&](float p_n_y) {
			return terrain_light_map_irradiance(
						   light_maps, *all_images, terrain_tile_at(light_maps, 89.3f, 413.5f), 89.3f, 413.5f, p_n_y)
					.value_or(std::array<float, 3>{});
		};
		const std::array<float, 3> grey{ 0.2f, 0.2f, 0.2f };
		const LookVec3 rock_n{ 0.7532f, -0.4466f, -0.4829f }, slope{ 0.70710678f, 0.70710678f, 0.0f };
		// SOURCE: notes R15-EN-vectors V1 to V3 (a 0.2, shadow 1) and V5 (the leaf's a, T 1), their checker C1 to C4,
		// and R14-EN-probe-vectors PV3 and PV4: the skyVis and hemisphere columns of each pixel's lit total.
		struct LitVector {
			const char *name;
			const std::string *code;
			LookVec3 n;
			std::array<float, 3> a, e;
			std::array<float, 3> sky_visibility, hemisphere;
		};
		const LitVector lit_vectors[] = {
			{ "V1 terrain up", &terrain_code, { 0.0f, 1.0f, 0.0f }, grey, terrain_e(1.0f),
					{ 0.3730f, 0.3661f, 0.3508f }, { 0.4191f, 0.4347f, 0.4420f } },
			{ "V1 terrain slope", &terrain_code, slope, grey, terrain_e(slope.y), { 0.6440f, 0.6299f, 0.6004f },
					{ 0.6919f, 0.7011f, 0.6950f } },
			{ "V2 rock wall", &rock_code, rock_n, grey, rock, { 0.5301f, 0.5142f, 0.4806f },
					{ 0.5614f, 0.5604f, 0.5416f } },
			{ "V2 rock wall through the L1 look", &rock_generic, rock_n, grey, rock, { 0.5301f, 0.5142f, 0.4806f },
					{ 0.5614f, 0.5604f, 0.5416f } },
			{ "V3 bark toward the sun", &bark_code, bark[0].first, grey, probe_irradiance(tree.rows, bark[0].first),
					{ 0.7864f, 0.7647f, 0.7144f }, { 0.8281f, 0.8265f, 0.7965f } },
			{ "V3 bark away", &bark_code, bark[1].first, grey, probe_irradiance(tree.rows, bark[1].first),
					{ 0.0280f, 0.0362f, 0.0337f }, { 0.0405f, 0.0539f, 0.0564f } },
			{ "V3 bark up", &bark_code, bark[2].first, grey, probe_irradiance(tree.rows, bark[2].first),
					{ 0.3766f, 0.3700f, 0.3529f }, { 0.4228f, 0.4386f, 0.4440f } },
			{ "V5 leaf toward the sun", &leaf_program.code, vectors[4].n, albedo, probe_irradiance(probe, vectors[4].n),
					{ 0.6683f, 0.6241f, 0.2601f }, { 0.7010f, 0.6704f, 0.2875f } },
			{ "V5 leaf away", &leaf_program.code, vectors[5].n, albedo, probe_irradiance(probe, vectors[5].n),
					{ 0.0714f, 0.0776f, 0.0335f }, { 0.0813f, 0.0908f, 0.0410f } },
		};
		for (const LitVector &lv : lit_vectors) {
			const ProgramAmbient drawn = ambient_of(*lv.code);
			CHECK_MESSAGE(drawn.target3 == 1.0f, lv.name);
			const std::array<float, 3> e = target3_round_trip(lv.e);
			const bool translucent = lv.code->find(light_pass_translucency("o0.w")) != std::string::npos;
			const float n_dot_l = std::max(0.0f, vec::dot(lv.n, to_sun));
			for (const bool sky_visibility : { probe.sky_visibility_pass, false }) {
				const LightPassHemisphere hemi = light_pass_hemisphere_of(frame, sky_visibility);
				const float n_dot_h = vec::dot(lv.n, hemi.direction);
				const std::array<float, 3> &want = sky_visibility ? lv.sky_visibility : lv.hemisphere;
				std::array<float, 3> lit{};
				for (size_t c = 0; c < 3; ++c) {
					const float hemisphere = drawn.hemisphere
							? hemi.bottom[c] + (hemi.top[c] - hemi.bottom[c]) * (0.5f + 0.5f * n_dot_h)
							: 0.0f;
					const float sun = frame.sun_color[c] * frame.sun_energy * n_dot_l;
					lit[c] = lv.a[c] * (sun + drawn.target3 * e[c] + drawn.sky * sky_low[c] + hemisphere) +
							(translucent ? lv.a[c] * frame.translucency[c] : 0.0f);
				}
				std::printf("render.programs MP_007 %s lit, %s light pass, as drawn (target 3 x %.0f, sky ambient x "
							"%.0f, hemisphere %s): (%.4f, %.4f, %.4f), note (%.4f, %.4f, %.4f)\n",
						lv.name, sky_visibility ? "skyVis" : "hemisphere", double(drawn.target3), double(drawn.sky),
						drawn.hemisphere ? "yes" : "no", double(lit[0]), double(lit[1]), double(lit[2]),
						double(want[0]), double(want[1]), double(want[2]));
				for (size_t c = 0; c < 3; ++c) {
					CHECK_MESSAGE(std::fabs(lit[c] - want[c]) <= 1e-3f, lv.name,
							sky_visibility ? " skyVis" : " hemisphere", " lit channel ", c);
				}
			}
		}

		size_t lit_programs = 0, target3_programs = 0, decal_programs = 0;
		for (size_t i = 0; i < plan->programs.size(); ++i) {
			const std::string &code = plan->programs[i]->translated.code;
			if (!uses_light_pass(code)) {
				continue;
			}
			++lit_programs;
			const ProgramAmbient drawn = ambient_of(code);
			if (drawn.target3 == 1.0f && drawn.sky == 0.0f) {
				++target3_programs;
			} else if (code.find("decal_cover") != std::string::npos) {
				++decal_programs;
			} else {
				std::printf("render.programs MP_007 lit program %zu: target 3 x %.0f, sky ambient x %.0f\n", i,
						double(drawn.target3), double(drawn.sky));
			}
		}
		std::printf("render.programs MP_007 lit programs: %zu, %zu take target 3 in place of Godot's sky ambient, %zu "
					"deferred decals keep it\n",
				lit_programs, target3_programs, decal_programs);
		CHECK(lit_programs > 0);
		CHECK(target3_programs + decal_programs == lit_programs);

		// WHY: a level material without a program draws with the L1 look's generic code, so the census reads that code.
		std::vector<bool> drawn(plan->materials.size(), false);
		for (const SceneMeshPlan &m : plan->meshes) {
			for (uint32_t s : m.surface_materials) {
				if (s < drawn.size()) {
					drawn[s] = true;
				}
			}
		}
		size_t lit_materials = 0, target3_materials = 0, blended_materials = 0, generic_materials = 0;
		size_t generic_light_map = 0;
		for (size_t i = 0; i < plan->materials.size(); ++i) {
			const SceneMaterialPlan &mat = plan->materials[i];
			const std::string code = mat.program >= 0 ? plan->programs[size_t(mat.program)]->translated.code
													  : look_generic_code(look_generic_index(mat, false));
			if (!drawn[i] || !uses_light_pass(code)) {
				continue;
			}
			++lit_materials;
			generic_materials += mat.program < 0 ? 1 : 0;
			generic_light_map += mat.program < 0 && mat.look && mat.look->light_map_variant ? 1 : 0;
			const ProgramAmbient drawn_ambient = ambient_of(code);
			if (drawn_ambient.target3 == 1.0f && drawn_ambient.sky == 0.0f) {
				++target3_materials;
				CHECK(replaces_sky_ambient(code));
			} else if (mat.blend && mat.look && mat.look->shader_transparent) {
				++blended_materials;
			} else {
				FAIL_CHECK("MP_007 lit material ", i, " (", mat.slot.shader, ") keeps Godot's sky ambient");
			}
		}
		std::printf(
				"render.programs MP_007 lit level materials: %zu (%zu through the L1 look, %zu of them with a "
				"LightMap variant), %zu take target 3 in place of Godot's sky ambient, %zu blended with a transparent "
				"shader keep it\n",
				lit_materials, generic_materials, generic_light_map, target3_materials, blended_materials);
		CHECK(generic_materials > 0);
		CHECK(target3_materials + blended_materials == lit_materials);

		// SOURCE: notes R13-VG-nodes B2 and R13-VG-leaf-srgb S4: MP_007's billboard tree samples its texture raw,
		// cuts alpha at 0.6, writes T 0 and takes its normal from the terrain atlas at the instance.
		const auto billboard =
				std::find_if(plan->materials.begin(), plan->materials.end(), [](const SceneMaterialPlan &p_m) {
					return bf3::core::to_lower_ascii(p_m.slot.shader).ends_with(kBillboardTree);
				});
		REQUIRE(billboard != plan->materials.end());
		REQUIRE(billboard->program >= 0);
		const std::string &board = plan->programs[size_t(billboard->program)]->translated.code;
		std::printf("render.programs MP_007 billboard tree: program %d, %s colour decode, alpha cut 0.6 %s, T 0 %s, "
					"terrain-atlas normal %s\n",
				billboard->program, board.find("source_color") == std::string::npos ? "no" : "an sRGB",
				board.find("(-0.6)") != std::string::npos ? "yes" : "no",
				board.find("o0.w = ((vec4(0.0") != std::string::npos ? "yes" : "no",
				board.find("terrain_atlas1(") != std::string::npos ? "yes" : "no");
		CHECK(board.find("source_color") == std::string::npos);
		CHECK(board.find("(-0.6)") != std::string::npos);
		CHECK(board.find("discard;") != std::string::npos);
		CHECK(board.find("o0.w = ((vec4(0.0") != std::string::npos);
		CHECK(board.find("terrain_atlas1(") != std::string::npos);
		CHECK(board.find("cull_disabled") != std::string::npos);
	}

	TEST_CASE("render.programs: R21-EN-forward32 C3 and C15: forward variants follow the slot a draw sets, and the "
			  "pass-5 additive glow family's solution records and programs") {
		bf3::core::InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		bf3::core::Result<std::shared_ptr<bf3::core::Install>> install = bf3::core::Install::open(reader);
		REQUIRE(install.ok());
		const auto leaf = [](std::string_view p_name) {
			const size_t at = p_name.rfind('/');
			return bf3::core::to_lower_ascii(at == std::string_view::npos ? p_name : p_name.substr(at + 1));
		};
		// SOURCE: notes R21-EN-forward32 B5 and checker 22: a scan of all weapon mesh partitions of @all-mp finds
		// aimingdots on 82 slots of 41 1p/3p pairs, solid_glass on 6 slots and laserbeam on 2; m145 uses no aimingdots.
		std::string aiming_shader, solid_shader, laser_shader;
		size_t weapon_meshes = 0, aiming_slots = 0, solid_slots = 0, laser_slots = 0;
		std::set<std::string> aiming_pairs;
		std::set<std::string> m145_shaders;
		std::map<std::string, std::pair<int, size_t>> solid_sites;
		size_t solid_light_probe = 0, solid_dynamic = 0;
		std::array<float, 4> a91_tape{}, m416_tape{};
		size_t tape_slots = 0, tape_with_default = 0;
		bool a91_tape_ok = false, m416_tape_ok = false;
		{
			bf3::core::Result<std::unique_ptr<bf3::core::EbxLibrary>> lib =
					bf3::core::EbxLibrary::open(*install, bf3::core::expand_superbundles(**install, "@all-mp"));
			REQUIRE_MESSAGE(lib.ok(), (lib.ok() ? std::string() : lib.error().message));
			for (size_t i = 0; i < (*lib)->partition_count(); ++i) {
				const std::string raw((*lib)->partition_name_at_index(i));
				const std::string name = bf3::core::to_lower_ascii(raw);
				if (!name.starts_with("weapons/") || !name.ends_with("_mesh")) {
					continue;
				}
				const bf3::core::EbxPartition *partition = (*lib)->partition_by_name(raw);
				if (partition == nullptr || !partition->primary().is_a("MeshAsset")) {
					continue;
				}
				++weapon_meshes;
				bf3::core::Result<MeshMaterials> mats = mesh_materials(**lib, raw, 0, {});
				if (!mats) {
					continue;
				}
				const bf3::core::EbxInstance asset = partition->primary();
				const uint32_t enlighten = asset.get("EnlightenType") && asset.get("EnlightenType")->as_u32()
						? *asset.get("EnlightenType")->as_u32()
						: 0u;
				bool m145 = name.find("m145") != std::string::npos;
				for (size_t s = 0; s < mats->slots.size(); ++s) {
					const MaterialSlot &slot = mats->slots[s];
					const std::string sh = leaf(slot.shader);
					if (m145) {
						m145_shaders.insert(sh);
					}
					if (sh == "aimingdots") {
						if (aiming_shader.empty()) {
							aiming_shader = bf3::core::to_lower_ascii(slot.shader);
						}
						++aiming_slots;
						std::string stem = name;
						for (const char *side : { "_1p_mesh", "_3p_mesh" }) {
							if (stem.ends_with(side)) {
								stem.resize(stem.size() - std::string_view(side).size());
							}
						}
						aiming_pairs.insert(stem);
						if (const std::array<float, 4> *tape = slot.vector("TapeColor")) {
							++tape_slots;
							if (name.find("a91_1p_mesh") != std::string::npos && s == 2) {
								a91_tape = *tape;
								a91_tape_ok = true;
							}
							if (name.find("m416_sight") != std::string::npos) {
								m416_tape = *tape;
								m416_tape_ok = true;
							}
						} else {
							++tape_with_default;
						}
					} else if (sh == "solid_glass") {
						if (solid_shader.empty()) {
							solid_shader = bf3::core::to_lower_ascii(slot.shader);
						}
						++solid_slots;
						++(enlighten == 1 ? solid_light_probe : solid_dynamic);
						solid_sites[name.substr(name.rfind('/') + 1)] = { int(enlighten), s };
					} else if (sh == "laserbeam") {
						if (laser_shader.empty()) {
							laser_shader = bf3::core::to_lower_ascii(slot.shader);
						}
						++laser_slots;
					}
				}
			}
		}
		std::printf("render.programs R21 C15 weapon scan: %zu mesh partitions, aimingdots %zu slots on %zu 1p/3p pairs "
					"(%zu slots with TapeColor, %zu default), solid_glass %zu (%zu LightProbe, %zu Dynamic), laserbeam "
					"%zu; m145 shaders %zu\n",
				weapon_meshes, aiming_slots, aiming_pairs.size(), tape_slots, tape_with_default, solid_slots,
				solid_light_probe, solid_dynamic, laser_slots, m145_shaders.size());
		CHECK(weapon_meshes == 413);
		CHECK(aiming_slots == 82);
		CHECK(aiming_pairs.size() == 41);
		CHECK(tape_slots == 60);
		CHECK(tape_with_default == 22);
		CHECK(solid_slots == 6);
		CHECK(solid_light_probe == 2);
		CHECK(solid_dynamic == 4);
		CHECK(laser_slots == 2);
		CHECK(m145_shaders.size() == 5);
		REQUIRE(a91_tape_ok);
		REQUIRE(m416_tape_ok);
		CHECK(a91_tape[0] == doctest::Approx(0.999f));
		CHECK(a91_tape[1] == doctest::Approx(0.0f));
		CHECK(a91_tape[2] == doctest::Approx(0.0f));
		CHECK(m416_tape[0] == doctest::Approx(0.922f));
		CHECK(m416_tape[1] == doctest::Approx(2.0f));
		CHECK(m416_tape[2] == doctest::Approx(0.202f));
		CHECK(m145_shaders.count("aimingdots") == 0);
		CHECK(m145_shaders.count("glass_base") == 1);
		const auto check_site = [&](const char *p_mesh, int p_type, size_t p_slot) {
			const auto found = solid_sites.find(p_mesh);
			REQUIRE_MESSAGE(found != solid_sites.end(), p_mesh);
			CHECK(found->second.first == p_type);
			CHECK(found->second.second == p_slot);
		};
		check_site("acog_scope_1p_mesh", 1, 4);
		check_site("acog_scope_3p_mesh", 1, 4);
		check_site("pso-1_1p_mesh", 0, 1);
		check_site("pso-1_3p_mesh", 0, 1);
		check_site("fgm148_1p_mesh", 0, 0);
		check_site("fgm148_3p_mesh", 0, 0);

		bf3::core::Result<std::unique_ptr<bf3::core::level::LoadedLevel>> level =
				bf3::core::level::load_level(*install, "MP_007", "ConquestLarge0");
		REQUIRE_MESSAGE(level.ok(), (level.ok() ? std::string() : level.error().message));
		bf3::core::Result<std::unique_ptr<bf3::core::level::World>> world = bf3::core::level::World::traverse(**level);
		REQUIRE(world.ok());
		bf3::core::Result<bf3::core::level::MeshCensus> census = bf3::core::level::mesh_census(**level, **world);
		REQUIRE(census.ok());
		bf3::core::Result<LevelScenePlan> plan = plan_level_scene(**level, **world, *census);
		REQUIRE_MESSAGE(plan.ok(), (plan.ok() ? std::string() : plan.error().message));
		std::unique_ptr<LookResolver> resolver = LookResolver::open((*level)->mount());
		REQUIRE(resolver != nullptr);
		std::string glasspreset, old_glass, prop_glass, vehicle_glass, lightpost_shader;
		for (const SceneMaterialPlan &m : plan->materials) {
			const std::string sh = bf3::core::to_lower_ascii(m.slot.shader);
			if (sh.ends_with("/glasspreset")) {
				glasspreset = sh;
			} else if (sh.ends_with("/old_proppreset_glass")) {
				old_glass = sh;
			} else if (sh.ends_with("/proppreset_glass")) {
				prop_glass = sh;
			} else if (sh.ends_with("/vehiclepreset_glass")) {
				vehicle_glass = sh;
			} else if (leaf(sh) == "lightpost_light") {
				lightpost_shader = sh;
			}
		}
		REQUIRE(!glasspreset.empty());
		REQUIRE(!old_glass.empty());
		REQUIRE(!prop_glass.empty());
		REQUIRE(!vehicle_glass.empty());
		REQUIRE(!lightpost_shader.empty());
		REQUIRE(!aiming_shader.empty());
		REQUIRE(!solid_shader.empty());
		REQUIRE(!laser_shader.empty());
		const auto pass_count = [](const SurfaceShader &p_shader, uint8_t p_pass, int p_lighting) {
			return size_t(std::count_if(p_shader.solutions.begin(), p_shader.solutions.end(),
					[&](const ShaderSolution &p_s) {
						return p_s.pass == p_pass && (p_lighting < 0 || p_s.object_lighting == p_lighting);
					}));
		};
		struct Expected {
			const char *name;
			const std::string *path;
			uint8_t type;
			uint8_t flags;
			size_t total, pass3_lm, pass3_probe, pass3_none, pass2, pass5;
		};
		const Expected families[] = {
			{ "glasspreset", &glasspreset, 0, 0, 16, 0, 0, 0, 0, 0 },
			{ "old_proppreset_glass", &old_glass, 0, 0, 12, 0, 0, 0, 0, 0 },
			{ "proppreset_glass", &prop_glass, 0, 0, 4, 0, 0, 0, 0, 0 },
			{ "vehiclepreset_glass", &vehicle_glass, 0, 0, 44, 0, 0, 0, 0, 0 },
			{ "aimingdots", &aiming_shader, 0, 6, 28, 0, 6, 6, 10, 6 },
			{ "solid_glass", &solid_shader, 0, 6, 30, 0, 6, 6, 12, 6 },
			{ "laserbeam", &laser_shader, 0, 22, 10, 0, 2, 2, 4, 2 },
			{ "lightpost_light", &lightpost_shader, 0, 6, 8, 0, 2, 2, 2, 2 },
		};
		for (const Expected &e : families) {
			const SurfaceShader *shader = resolver->shaders().by_name(*e.path);
			REQUIRE_MESSAGE(shader != nullptr, e.name, " ", *e.path);
			CHECK_MESSAGE(size_t(shader->solutions.size()) == e.total, e.name);
			if (e.type != 0 || e.flags != 0) {
				CHECK_MESSAGE(uint8_t(shader->surface_type) == e.type, e.name);
				CHECK_MESSAGE(shader->flags == e.flags, e.name);
			}
			if (e.pass5 > 0) {
				CHECK_MESSAGE(pass_count(*shader, 3, 2) == e.pass3_lm, e.name, " pass 3 LM");
				CHECK_MESSAGE(pass_count(*shader, 3, 1) == e.pass3_probe, e.name, " pass 3 probe");
				CHECK_MESSAGE(pass_count(*shader, 3, 0) == e.pass3_none, e.name, " pass 3 none");
				CHECK_MESSAGE(pass_count(*shader, 2, -1) == e.pass2, e.name, " pass 2");
				CHECK_MESSAGE(pass_count(*shader, 5, -1) == e.pass5, e.name, " pass 5");
				for (const ShaderSolution &s : shader->solutions) {
					if (s.pass == 5) {
						CHECK_MESSAGE(s.surface_type == SurfaceShaderType::TransparentDecal, e.name);
						CHECK_MESSAGE(s.blend_mode == 1, e.name);
						CHECK_MESSAGE(s.object_lighting == 0, e.name);
						CHECK_MESSAGE((s.flags & 1) == (std::string_view(e.name) == "laserbeam" ? 1 : 0), e.name);
					}
				}
			} else if (std::string_view(e.name) == "glasspreset") {
				CHECK(pass_count(*shader, 0, 2) == 4);
				CHECK(pass_count(*shader, 0, 1) == 6);
				CHECK(pass_count(*shader, 0, 0) == 6);
			} else if (std::string_view(e.name) == "old_proppreset_glass") {
				CHECK(pass_count(*shader, 0, 2) == 4);
				CHECK(pass_count(*shader, 0, 1) == 4);
				CHECK(pass_count(*shader, 0, 0) == 4);
			} else if (std::string_view(e.name) == "proppreset_glass") {
				CHECK(pass_count(*shader, 0, 2) == 0);
				CHECK(pass_count(*shader, 0, 1) == 2);
				CHECK(pass_count(*shader, 0, 0) == 2);
			} else {
				CHECK(pass_count(*shader, 0, 2) == 0);
				CHECK(pass_count(*shader, 0, 1) == 22);
				CHECK(pass_count(*shader, 0, 0) == 22);
			}
		}
		size_t pass5_shaders = 0, pass5_type0 = 0, pass5_type1 = 0, pass5_type4 = 0, pass5_additive = 0;
		for (const SurfaceShader &s : resolver->shaders().all()) {
			const bool has5 = std::any_of(s.solutions.begin(), s.solutions.end(),
					[](const ShaderSolution &p_s) { return p_s.pass == 5; });
			if (!has5) {
				continue;
			}
			++pass5_shaders;
			++(s.surface_type == SurfaceShaderType::Opaque ? pass5_type0
					: s.surface_type == SurfaceShaderType::OpaqueAlphaTest ? pass5_type1
																			: pass5_type4);
			const bool additive = std::any_of(s.solutions.begin(), s.solutions.end(), [](const ShaderSolution &p_s) {
				return p_s.pass == 5 && p_s.surface_type == SurfaceShaderType::TransparentDecal && p_s.blend_mode == 1;
			});
			pass5_additive += additive ? 1 : 0;
		}
		std::printf("render.programs R21 C15 pass-5 family: %zu shaders (%zu type 0, %zu type 1, %zu type 4), %zu "
					"additive\n",
				pass5_shaders, pass5_type0, pass5_type1, pass5_type4, pass5_additive);
		CHECK(pass5_shaders == 22);
		CHECK(pass5_type0 == 18);
		CHECK(pass5_type1 == 1);
		CHECK(pass5_type4 == 3);
		CHECK(pass5_additive == 19);

		// SOURCE: notes R21-EN-forward32 A3, A6, A8 and checker 4, 5, 7: a rigid or skinned Static draw with a
		// light-map slot takes LightMap, a composite plain draw LightProbe, and a draw with neither slot None.
		MaterialSlot glass_slot;
		glass_slot.shader = glasspreset;
		const LookMaterial lm = resolver->resolve(glass_slot, "", LookPrograms::Deferred, LookLighting::LightMap);
		const LookMaterial probe = resolver->resolve(glass_slot, "", LookPrograms::Deferred, LookLighting::LightProbe);
		const LookMaterial none = resolver->resolve(glass_slot, "", LookPrograms::Deferred, LookLighting::None);
		REQUIRE(lm.graph != nullptr);
		REQUIRE(probe.graph != nullptr);
		REQUIRE(none.graph != nullptr);
		CHECK(lm.lighting == LookLighting::LightMap);
		CHECK(probe.lighting == LookLighting::LightProbe);
		CHECK(none.lighting == LookLighting::None);
		const std::string &lm_code = lm.graph->translated.code;
		const std::string &probe_code = probe.graph->translated.code;
		const std::string &none_code = none.graph->translated.code;
		CHECK(lm_code.find("global uniform sampler2D " + std::string(kLightMapLumaGlobal)) != std::string::npos);
		CHECK(lm_code.find("bf3_object_probe_r.") == std::string::npos);
		CHECK(probe_code.find("bf3_object_probe_r.") != std::string::npos);
		CHECK(probe_code.find("global uniform sampler2D " + std::string(kLightMapLumaGlobal)) == std::string::npos);
		CHECK(none_code.find("bf3_object_probe_r.") == std::string::npos);
		CHECK(none_code.find("global uniform sampler2D " + std::string(kLightMapLumaGlobal)) == std::string::npos);

		const auto mesh_by_name = [&](std::string_view p_part) -> uint32_t {
			for (uint32_t m = 0; m < plan->meshes.size(); ++m) {
				if (plan->requests[plan->meshes[m].request].res.find(p_part) != std::string::npos) {
					return m;
				}
			}
			return UINT32_MAX;
		};
		const auto check_composite_glass = [&](const char *p_part, const char *p_glass, size_t p_places) {
			const uint32_t mi = mesh_by_name(p_part);
			REQUIRE_MESSAGE(mi != UINT32_MAX, p_part);
			const SceneMeshPlan &mesh = plan->meshes[mi];
			CHECK_MESSAGE(mesh.composite, p_part);
			CHECK_MESSAGE(mesh.enlighten_type == EnlightenType::Static, p_part);
			CHECK_MESSAGE(mesh.fallback_materials.empty(), p_part);
			size_t placed = 0;
			bool saw_slot = false;
			for (const SceneInstancePlan &inst : plan->instances) {
				if (inst.mesh != mi) {
					continue;
				}
				++placed;
				CHECK(inst.light_map.has_value());
				const ObjectSurfaceLight light = instance_surface_light(*plan, inst);
				CHECK_FALSE(light.light_map);
				CHECK(light.probe);
			}
			CHECK_MESSAGE(placed == p_places, p_part);
			for (uint32_t m : mesh.surface_materials) {
				const SceneMaterialPlan &mat = plan->materials[m];
				if (!mat.look || !mat.look->shader_transparent || !mat.slot.shader.ends_with(p_glass)) {
					continue;
				}
				saw_slot = true;
				CHECK_MESSAGE(mat.look->lighting == LookLighting::LightProbe, p_part);
				CHECK(mat.program >= 0);
				const std::string &code = plan->programs[size_t(mat.program)]->translated.code;
				CHECK(code.find("bf3_object_probe_r.") != std::string::npos);
				CHECK(code.find("global uniform sampler2D " + std::string(kLightMapLumaGlobal)) == std::string::npos);
			}
			CHECK_MESSAGE(saw_slot, p_part);
		};
		check_composite_glass("officebuilding_02_destruction", glasspreset.c_str(), 3);
		check_composite_glass("warehouse_02_destruction", glasspreset.c_str(), 3);
		check_composite_glass("barrack_02_mesh", old_glass.c_str(), 8);
		check_composite_glass("barracktop_02", old_glass.c_str(), 1);
		for (const char *dyn : { "securitybooth_01", "deliverytruck" }) {
			const uint32_t mi = mesh_by_name(dyn);
			REQUIRE_MESSAGE(mi != UINT32_MAX, dyn);
			CHECK(plan->meshes[mi].composite);
			for (uint32_t m : plan->meshes[mi].surface_materials) {
				const SceneMaterialPlan &mat = plan->materials[m];
				if (mat.look && mat.look->shader_transparent) {
					CHECK_MESSAGE(mat.look->lighting == LookLighting::LightProbe, dyn);
				}
			}
			for (const SceneInstancePlan &inst : plan->instances) {
				if (inst.mesh == mi) {
					const ObjectSurfaceLight light = instance_surface_light(*plan, inst);
					CHECK(light.probe);
					CHECK_FALSE(light.light_map);
				}
			}
		}
		const uint32_t wire = mesh_by_name("electricwire_03");
		REQUIRE(wire != UINT32_MAX);
		CHECK(plan->meshes[wire].enlighten_type == EnlightenType::LightProbe);
		for (const SceneInstancePlan &inst : plan->instances) {
			if (inst.mesh == wire) {
				const ObjectSurfaceLight light = instance_surface_light(*plan, inst);
				CHECK(light.probe);
				CHECK_FALSE(light.light_map);
			}
		}

		// SOURCE: notes R21-EN-forward32 B3 and checker 18 to 21: the four named glow programs and their outputs.
		const auto glow_of = [&](const std::string &p_shader, const char *p_texture_name = "") {
			MaterialSlot slot;
			slot.shader = p_shader;
			if (std::string_view(p_texture_name).size() > 0) {
				slot.textures.emplace_back("Diffuse", p_texture_name);
			}
			return resolver->resolve(slot, "", LookPrograms::Deferred);
		};
		const LookMaterial aiming = glow_of(aiming_shader);
		REQUIRE_MESSAGE(aiming.glow != nullptr, aiming_shader, ": ", aiming.glow_refusal);
		const std::string &aiming_code = aiming.glow->translated.code;
		for (const char *needle : { "blend_add", "depth_draw_never", "unshaded", "fog_disabled", "cull_back",
					 "ALBEDO = o0.rgb", "ALPHA = 1.0" }) {
			CHECK_MESSAGE(aiming_code.find(needle) != std::string::npos, "aimingdots lacks ", needle);
		}
		CHECK(aiming_code.find("texture(") == std::string::npos);
		REQUIRE(!aiming.glow_constants.empty());
		CHECK(aiming.glow_constants[0][0] == doctest::Approx(1.337f));
		CHECK(aiming.glow_constants[0][1] == doctest::Approx(2.0f));
		CHECK(aiming.glow_constants[0][2] == doctest::Approx(0.737f));
		{
			MaterialSlot slot;
			slot.shader = aiming_shader;
			slot.vectors.emplace_back("TapeColor", std::array<float, 4>{ 0.999f, 0.0f, 0.0f, 0.0f });
			const LookMaterial red = resolver->resolve(slot, "", LookPrograms::Deferred);
			REQUIRE(red.glow != nullptr);
			REQUIRE(!red.glow_constants.empty());
			CHECK(red.glow_constants[0][0] == doctest::Approx(0.999f));
			CHECK(red.glow_constants[0][1] == doctest::Approx(0.0f));
			CHECK(red.glow_constants[0][2] == doctest::Approx(0.0f));
		}
		const LookMaterial solid = glow_of(solid_shader);
		REQUIRE_MESSAGE(solid.glow != nullptr, solid_shader, ": ", solid.glow_refusal);
		const std::string &solid_code = solid.glow->translated.code;
		for (const char *needle : { "blend_add", "depth_draw_never", "unshaded", "fog_disabled", "cull_back",
					 "samplerCube", "0.126", "0.169", "0.198", "0.87758255", "0.47942555", "ALPHA = 1.0" }) {
			CHECK_MESSAGE(solid_code.find(needle) != std::string::npos, "solid_glass lacks ", needle);
		}
		CHECK(solid.glow->translated.cubes == std::vector<uint32_t>{ 2 });
		CHECK(solid_code.find("uniform samplerCube t2 : source_color, filter_linear_mipmap;") != std::string::npos);
		CHECK(solid_code.find("r0.xyz = (texture(t2, (r0.xyzx).xyz).xyzw).xyz;") != std::string::npos);
		const SurfaceShader *solid_record = resolver->shaders().by_name(solid_shader);
		REQUIRE(solid_record != nullptr);
		bool slot_258 = false;
		for (const ShaderSolution &s : solid_record->solutions) {
			if (s.pass != 5 || !s.pixel_constants) {
				continue;
			}
			for (const auto &[slot, name] : s.pixel_constants->textures) {
				slot_258 = slot_258 ||
						(slot == 258 && bf3::core::to_lower_ascii(name).find("glass_cube") != std::string::npos);
			}
		}
		CHECK(slot_258);
		bool solid_cube = false;
		for (const std::string &t : solid.glow_textures) {
			solid_cube = solid_cube || t.find("glass_cube") != std::string::npos;
		}
		CHECK(solid_cube);
		CHECK(solid.glow->translated.cubes.size() == 1);
		CHECK(solid.glow_constants.empty());
		const LookMaterial laser = glow_of(laser_shader);
		REQUIRE_MESSAGE(laser.glow != nullptr, laser_shader, ": ", laser.glow_refusal);
		const std::string &laser_code = laser.glow->translated.code;
		for (const char *needle : { "blend_add", "depth_draw_never", "unshaded", "fog_disabled", "cull_disabled",
					 "ALPHA = 1.0", "vec4(60.0, 60.0, 60.0, 60.0) * cb2_0.xxxx", "sin(r0.xxxx)",
					 "vec4(20.0, 20.0, 20.0, 20.0)", "abs(r0.xxxx) * cb1_0.xyzx" }) {
			CHECK_MESSAGE(laser_code.find(needle) != std::string::npos, "laserbeam lacks ", needle);
		}
		// SOURCE: notes R22-EN-fxmesh F3 and checker 19: out.rgb = 20 |sin(60 t)| Color Color2, alpha 0, with t the view
		// time at view constants offset 0 and the two external constant colours.
		for (const char *needle : { "vec4 cb2_0 = vec4(TIME, 0.0, 0.0, 0.0);",
					 "r0.x = ((vec4(60.0, 60.0, 60.0, 60.0) * cb2_0.xxxx)).x;", "r0.x = (sin(r0.xxxx)).x;",
					 "r0.x = ((r0.xxxx * vec4(20.0, 20.0, 20.0, 20.0))).x;",
					 "r0.xyz = ((abs(r0.xxxx) * cb1_0.xyzx)).xyz;", "o0.xyz = ((r0.xyzx * cb1_1.xyzx)).xyz;",
					 "o0.w = ((vec4(0.0, 0.0, 0.0, 0.0))).w;" }) {
			CHECK_MESSAGE(laser_code.find(needle) != std::string::npos, "laserbeam formula lacks ", needle);
		}
		CHECK(laser_code.find("cos(") == std::string::npos);
		REQUIRE(laser.glow_constants.size() >= 2);
		CHECK(laser.glow_constants[0][0] == doctest::Approx(1.0f));
		CHECK(laser.glow_constants[0][1] == doctest::Approx(0.0f));
		CHECK(laser.glow_constants[1][0] == doctest::Approx(0.148f));
		CHECK(laser.glow_constants[1][1] == doctest::Approx(0.148f));
		CHECK(laser.glow_constants[1][2] == doctest::Approx(0.148f));
		const uint32_t post_mesh = mesh_by_name("lightpost_01_destruction");
		REQUIRE(post_mesh != UINT32_MAX);
		const SceneMeshPlan &post = plan->meshes[post_mesh];
		CHECK(post.enlighten_type == EnlightenType::Dynamic);
		size_t post_places = 0;
		for (const SceneInstancePlan &inst : plan->instances) {
			post_places += inst.mesh == post_mesh ? 1 : 0;
		}
		CHECK(post_places == 13);
		REQUIRE(post.surface_materials.size() > 1);
		const SceneMaterialPlan &post_mat = plan->materials[post.surface_materials[1]];
		CHECK(leaf(post_mat.slot.shader) == "lightpost_light");
		REQUIRE(post_mat.look.has_value());
		REQUIRE(post_mat.look->glow != nullptr);
		REQUIRE(!post_mat.look->glow_constants.empty());
		CHECK(post_mat.look->glow_constants[0][0] == 0.0f);
		CHECK(post_mat.look->glow_constants[0][1] == 0.0f);
		CHECK(post_mat.look->glow_constants[0][2] == 0.0f);
		CHECK(post_mat.glow_program >= 0);
		const std::string &post_code = plan->programs[size_t(post_mat.glow_program)]->translated.code;
		for (const char *needle : { "blend_add", "depth_draw_never", "unshaded", "fog_disabled", "cull_back",
					 "texture(" }) {
			CHECK_MESSAGE(post_code.find(needle) != std::string::npos, "lightpost_light lacks ", needle);
		}
		const LookMaterial post_default = glow_of(lightpost_shader);
		REQUIRE_MESSAGE(post_default.glow != nullptr, lightpost_shader, ": ", post_default.glow_refusal);
		REQUIRE(!post_default.glow_constants.empty());
		CHECK(post_default.glow_constants[0][0] == doctest::Approx(100.0f));
		CHECK(post_default.glow_constants[0][1] == doctest::Approx(92.3f));
		CHECK(post_default.glow_constants[0][2] == doctest::Approx(83.6f));
		// SOURCE: notes R22-EN-fxmesh F1, F2, F10 and checker 9, 11, 16-17: MP_007's blended environment constants.
		const LookEnvState &ve = plan->look_environment.base;
		CHECK(ve.sun_color.x == doctest::Approx(4.1f));
		CHECK(ve.sun_color.y == doctest::Approx(3.996f));
		CHECK(ve.sun_color.z == doctest::Approx(3.788f));
		CHECK(ve.outdoor_sky.x == doctest::Approx(0.258f));
		CHECK(ve.outdoor_sky.y == doctest::Approx(0.384f));
		CHECK(ve.outdoor_sky.z == doctest::Approx(0.511f));
		CHECK(ve.outdoor_ground.x == doctest::Approx(0.013f));
		CHECK(ve.sun_rotation_x == doctest::Approx(135.0f));
		CHECK(ve.sun_rotation_y == doctest::Approx(24.0f));
		CHECK(ve.sky_light_angle_factor == doctest::Approx(0.452f));
		CHECK(ve.fog_enable);
		CHECK(ve.transparency_fade[0] == doctest::Approx(100.0f));
		CHECK(ve.transparency_fade[1] == doctest::Approx(5000.0f));
		CHECK(ve.transparency_fade[2] == doctest::Approx(1.0f));
		const EmitterLightConstants ec = emitter_light_constants(ve);
		CHECK(ec.key_color.x == doctest::Approx(4.1f));
		CHECK(ec.key_color.y == doctest::Approx(3.996f));
		CHECK(ec.key_color.z == doctest::Approx(3.788f));
		CHECK(ec.key_direction.x == doctest::Approx(-0.64597f).epsilon(1e-4));
		CHECK(ec.key_direction.y == doctest::Approx(-0.40674f).epsilon(1e-4));
		CHECK(ec.key_direction.z == doctest::Approx(0.64597f).epsilon(1e-4));
		CHECK(ec.ambient_key_light.x == doctest::Approx(1.64f));
		CHECK(ec.ambient_key_light.y == doctest::Approx(1.5984f));
		CHECK(ec.ambient_key_light.z == doctest::Approx(1.5152f));
		CHECK(ec.ambient_light.x == doctest::Approx(0.1084f).epsilon(1e-5));
		CHECK(ec.fade[0] == doctest::Approx(100.0f));
		CHECK(ec.fade[1] == doctest::Approx(5000.0f));
		CHECK(ec.fade[2] == doctest::Approx(1.0f));
		const ProbeRows er = emitter_hemisphere_rows(ec.top_color, ec.bottom_color, ec.hemisphere_direction);
		CHECK(er[0][0] == doctest::Approx(0.0590f).epsilon(2e-3));
		CHECK(er[0][1] == doctest::Approx(0.1090f).epsilon(2e-3));
		CHECK(er[0][2] == doctest::Approx(-0.0590f).epsilon(2e-3));
		CHECK(er[0][3] == doctest::Approx(0.1201f).epsilon(2e-3));
		CHECK(er[1][0] == doctest::Approx(0.0894f).epsilon(2e-3));
		CHECK(er[1][1] == doctest::Approx(0.1651f).epsilon(2e-3));
		CHECK(er[1][2] == doctest::Approx(-0.0894f).epsilon(2e-3));
		CHECK(er[1][3] == doctest::Approx(0.1759f).epsilon(2e-3));
		CHECK(er[2][0] == doctest::Approx(0.1199f).epsilon(2e-3));
		CHECK(er[2][1] == doctest::Approx(0.2216f).epsilon(2e-3));
		CHECK(er[2][2] == doctest::Approx(-0.1199f).epsilon(2e-3));
		CHECK(er[2][3] == doctest::Approx(0.2322f).epsilon(2e-3));
		CHECK(emitter_fade_smoothstep(2550.0f, ec.fade[0], ec.fade[1], ec.fade[2]) == doctest::Approx(0.5f));
		const LookVec3 perpendicular{ 0.70710678f, 0.0f, 0.70710678f };
		CHECK(emitter_key_factor(perpendicular, ec.key_direction) == doctest::Approx(0.25f));
	}
}
