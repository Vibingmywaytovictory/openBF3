#include "surface_light_bridge.h"

#include "godot_util.h"

#include "bf3/core/util/format.h"
#include "bf3/render/sky_visibility.h"

#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/variant/packed_byte_array.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
#include <godot_cpp/variant/vector4.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace bf3::godot_side {

using namespace godot;
namespace render = bf3::render;

namespace {

StringName global_name(std::string_view p_name) {
	return to_godot(std::string(p_name));
}

Ref<ImageTexture> texture_of(const render::LightMapImage &p_image, bool p_float) {
	const size_t n = size_t(p_image.width) * p_image.height;
	if (n == 0 || p_image.texels.size() != n) {
		return Ref<ImageTexture>();
	}
	PackedByteArray bytes;
	bytes.resize(int64_t(n * 4));
	uint8_t *w = bytes.ptrw();
	for (size_t i = 0; i < n; ++i) {
		if (p_float) {
			std::memcpy(w + i * 4, &p_image.texels[i][0], 4);
			continue;
		}
		for (size_t c = 0; c < 4; ++c) {
			w[i * 4 + c] = uint8_t(std::lround(std::clamp(p_image.texels[i][c], 0.0f, 1.0f) * 255.0f));
		}
	}
	const Ref<Image> image = Image::create_from_data(int32_t(p_image.width), int32_t(p_image.height), false,
			p_float ? Image::FORMAT_RF : Image::FORMAT_RGBA8, bytes);
	return image.is_valid() ? ImageTexture::create_from_image(image) : Ref<ImageTexture>();
}

}

void register_surface_light_globals() {
	RenderingServer *rs = RenderingServer::get_singleton();
	rs->global_shader_parameter_add(
			global_name(render::kSurfaceLightGlobal), RenderingServer::GLOBAL_VAR_TYPE_FLOAT, 0.0f);
	rs->global_shader_parameter_add(global_name(render::kLightMapGlobal), RenderingServer::GLOBAL_VAR_TYPE_FLOAT, 0.0f);
	for (std::string_view name : { render::kLightMapLumaGlobal, render::kLightMapChromaGlobal,
				 render::kLightMapDirectionGlobal, render::kLightMapSkyGlobal, render::kTerrainTilesGlobal }) {
		rs->global_shader_parameter_add(global_name(name), RenderingServer::GLOBAL_VAR_TYPE_SAMPLER2D, RID());
	}
	rs->global_shader_parameter_add(
			global_name(render::kSkyVisibilityPassGlobal), RenderingServer::GLOBAL_VAR_TYPE_FLOAT, 0.0f);
	rs->global_shader_parameter_add(
			global_name(render::kEnvmapParamsGlobal), RenderingServer::GLOBAL_VAR_TYPE_VEC4, Vector4());
	rs->global_shader_parameter_add(
			global_name(render::kShProbeSkyGlobal), RenderingServer::GLOBAL_VAR_TYPE_VEC4, Vector4());
	rs->global_shader_parameter_add(
			global_name(render::kSunPresentGlobal), RenderingServer::GLOBAL_VAR_TYPE_FLOAT, 0.0f);
	rs->global_shader_parameter_add(
			global_name(render::kCustomEnvmapGlobal), RenderingServer::GLOBAL_VAR_TYPE_SAMPLERCUBE, RID());
	rs->global_shader_parameter_add(
			global_name(render::kCustomEnvmapSrgbWeightGlobal), RenderingServer::GLOBAL_VAR_TYPE_FLOAT, 0.0f);
	rs->global_shader_parameter_add(
			global_name(render::kTerrainTileCountGlobal), RenderingServer::GLOBAL_VAR_TYPE_INT, 0);
	rs->global_shader_parameter_add(
			global_name(render::kTerrainLightClampGlobal), RenderingServer::GLOBAL_VAR_TYPE_VEC4, Vector4());
	rs->global_shader_parameter_add(
			global_name(render::kDecalSurfaceLightGlobal), RenderingServer::GLOBAL_VAR_TYPE_SAMPLER2D, RID());
}

void set_instance_surface_light(
		const RID &p_instance, const render::LevelScenePlan &p_plan, const render::SceneInstancePlan &p_entry) {
	const render::ObjectSurfaceLight light = render::instance_surface_light(p_plan, p_entry);
	RenderingServer *rs = RenderingServer::get_singleton();
	if (light.probe) {
		for (size_t c = 0; c < render::kObjectProbeInstance.size(); ++c) {
			const core::res::Vec4 &r = light.rows[c];
			rs->instance_geometry_set_shader_parameter(
					p_instance, global_name(render::kObjectProbeInstance[c]), Vector4(r[0], r[1], r[2], r[3]));
		}
		const core::res::Vec4 &o = light.rows[3];
		rs->instance_geometry_set_shader_parameter(
				p_instance, global_name(render::kObjectProbeSkyInstance), Vector4(o[0], o[1], o[2], o[3]));
	}
	if (light.light_map) {
		rs->instance_geometry_set_shader_parameter(p_instance, global_name(render::kLightMapUvInstance),
				Vector4(light.uv_transform[0], light.uv_transform[1], light.uv_transform[2], light.uv_transform[3]));
		rs->instance_geometry_set_shader_parameter(p_instance, global_name(render::kLightMapOffsetInstance),
				Vector4(light.uv_translation[0], light.uv_translation[1], 1.0f, 0.0f));
		rs->instance_geometry_set_shader_parameter(p_instance, global_name(render::kLightMapClampInstance),
				Vector4(light.uv_clamp[0], light.uv_clamp[1], light.uv_clamp[2], light.uv_clamp[3]));
	}
}

void SurfaceLightBridge::build(const render::LevelScenePlan &p_plan, const render::LightMapImages *p_images) {
	RenderingServer *rs = RenderingServer::get_singleton();
	static const std::string off = "," + user_arg_value("look-off") + ",";
	const bool probes = p_plan.probe_field.on && off.find(",surface,") == std::string::npos;
	probes_ = probes;
	const render::LightMapSet &maps = p_plan.light_maps;
	bool light_maps = p_images != nullptr && maps.on && off.find(",lightmap,") == std::string::npos;
	if (light_maps) {
		luma_ = texture_of(p_images->luma, true);
		chroma_ = texture_of(p_images->chroma, false);
		direction_ = texture_of(p_images->direction, false);
		sky_ = texture_of(p_images->sky_visibility, false);
		const std::vector<std::array<float, 4>> tiles = render::terrain_tile_texels(maps);
		PackedByteArray bytes;
		bytes.resize(int64_t(tiles.size() * 16));
		if (!tiles.empty()) {
			std::memcpy(bytes.ptrw(), tiles.data(), tiles.size() * 16);
			const Ref<Image> image = Image::create_from_data(int32_t(render::kTerrainTileTexels),
					int32_t(tiles.size() / render::kTerrainTileTexels), false, Image::FORMAT_RGBAF, bytes);
			tiles_ = image.is_valid() ? ImageTexture::create_from_image(image) : Ref<ImageTexture>();
		}
		light_maps = luma_.is_valid() && chroma_.is_valid() && direction_.is_valid() && sky_.is_valid();
	}
	rs->global_shader_parameter_set(global_name(render::kSurfaceLightGlobal), probes ? 1.0f : 0.0f);
	rs->global_shader_parameter_set(global_name(render::kLightMapGlobal), light_maps ? 1.0f : 0.0f);
	if (light_maps) {
		rs->global_shader_parameter_set(global_name(render::kLightMapLumaGlobal), luma_->get_rid());
		rs->global_shader_parameter_set(global_name(render::kLightMapChromaGlobal), chroma_->get_rid());
		rs->global_shader_parameter_set(global_name(render::kLightMapDirectionGlobal), direction_->get_rid());
		rs->global_shader_parameter_set(global_name(render::kLightMapSkyGlobal), sky_->get_rid());
	}
	rs->global_shader_parameter_set(
			global_name(render::kTerrainTilesGlobal), tiles_.is_valid() ? tiles_->get_rid() : RID());
	const size_t terrain_tiles = maps.terrain >= 0 ? maps.databases[size_t(maps.terrain)].tiles.size() : 0;
	rs->global_shader_parameter_set(
			global_name(render::kTerrainTileCountGlobal), light_maps && tiles_.is_valid() ? int32_t(terrain_tiles) : 0);
	const std::array<float, 4> clamp = render::terrain_light_clamp(maps);
	rs->global_shader_parameter_set(
			global_name(render::kTerrainLightClampGlobal), Vector4(clamp[0], clamp[1], clamp[2], clamp[3]));
	std::string from;
	size_t entries = 0;
	for (const render::LightMapDatabase &d : maps.databases) {
		if (d.textured()) {
			from += (from.empty() ? "" : " + ") + d.database;
			entries += d.instances.size();
		}
	}
	line_ = core::fmt("[surface light] object probes %s over %zu probe volumes, light maps %s from %s with %zu terrain "
					  "tiles, %zu mesh entries, %u x %u",
			probes ? "on" : "off", p_plan.probe_field.volumes.size(), light_maps ? "on" : "off",
			from.empty() ? "-" : from.c_str(), terrain_tiles, entries, p_images != nullptr ? p_images->luma.width : 0u,
			p_images != nullptr ? p_images->luma.height : 0u);
	for (const std::string &note : maps.notes) {
		line_ += " | " + note;
	}
	UtilityFunctions::print(to_godot(line_));
}

SurfaceLightBridge::~SurfaceLightBridge() {
	clear();
}

void SurfaceLightBridge::clear() {
	RenderingServer *rs = RenderingServer::get_singleton();
	if (rs != nullptr && (luma_.is_valid() || tiles_.is_valid() || !line_.empty())) {
		rs->global_shader_parameter_set(global_name(render::kSurfaceLightGlobal), 0.0f);
		rs->global_shader_parameter_set(global_name(render::kLightMapGlobal), 0.0f);
		rs->global_shader_parameter_set(global_name(render::kTerrainTileCountGlobal), 0);
		for (std::string_view name : { render::kLightMapLumaGlobal, render::kLightMapChromaGlobal,
					 render::kLightMapDirectionGlobal, render::kLightMapSkyGlobal, render::kTerrainTilesGlobal }) {
			rs->global_shader_parameter_set(global_name(name), RID());
		}
	}
	line_.clear();
	probes_ = false;
	luma_.unref();
	chroma_.unref();
	direction_.unref();
	sky_.unref();
	tiles_.unref();
}

}
