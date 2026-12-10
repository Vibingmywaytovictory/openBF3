#pragma once

#include "bf3/core/res/enlighten.h"
#include "bf3/render/surface_light.h"

#include <array>

namespace bf3::render {

struct EdgeLightMapUvs {
	std::array<float, 2> first{};
	std::array<float, 2> second{};
};

EdgeLightMapUvs edge_light_map_uvs(const core::res::EnlightenMeshInstance &p_building, const core::res::Vec4 &p_uvs);

std::array<float, 3> edge_irradiance(float p_luma, const std::array<float, 4> &p_chroma);

std::array<float, 3> edge_blend(
		const std::array<float, 3> &p_first, const std::array<float, 3> &p_second, float p_weight);

std::array<float, 3> edge_light_map_irradiance(
		const LightMapImages &p_images, const EdgeLightMapUvs &p_uvs, float p_weight);

}
