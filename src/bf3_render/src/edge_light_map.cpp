#include "bf3/render/edge_light_map.h"

#include "bf3/core/res/res_types.h"

namespace bf3::render {

namespace {

// SOURCE: notes R17-EN-lm-multi M7 e, checker-confirmed in the edge LightMap solution: I = 16 luma (c.g, 1 - c.g -
// c.r, c.r) with no direction factor.
constexpr float kEdgeLumaScale = 16.0f;

}

// SOURCE: notes R17-EN-lm-multi M7 c and its checker: u = T.x a + T.y b + t.x, v = T.z a + T.w b + t.y through the
// building entry's UvTransform and UvTranslation, stored as IEEE half.
// INFERRED: LightMapUvs pairs as (x, y) and (z, w), inferred-strong in the note.
// Settle: the reader that turns EdgeModelLightMapData into per-instance records (M7 Not found).
EdgeLightMapUvs edge_light_map_uvs(const core::res::EnlightenMeshInstance &p_building, const core::res::Vec4 &p_uvs) {
	const core::res::Vec4 &t = p_building.uv_transform;
	const core::res::Vec2 &o = p_building.uv_translation;
	const auto uv = [&](float p_a, float p_b) {
		return std::array<float, 2>{ core::res::round_to_half(t[0] * p_a + t[1] * p_b + o[0]),
			core::res::round_to_half(t[2] * p_a + t[3] * p_b + o[1]) };
	};
	return { uv(p_uvs[0], p_uvs[1]), uv(p_uvs[2], p_uvs[3]) };
}

std::array<float, 3> edge_irradiance(float p_luma, const std::array<float, 4> &p_chroma) {
	const float l = kEdgeLumaScale * p_luma;
	return { l * p_chroma[1], l * (1.0f - p_chroma[1] - p_chroma[0]), l * p_chroma[0] };
}

// SOURCE: notes R17-EN-lm-multi M7 e, checker-confirmed: E = I_1 + w (I_0 - I_1).
// INFERRED: w is the decoration mesh's second vertex element's x; its meaning in data terms is not known.
// Settle: the edge meshes' vertex element named (notes R17-EN-lm-multi Not found).
std::array<float, 3> edge_blend(
		const std::array<float, 3> &p_first, const std::array<float, 3> &p_second, float p_weight) {
	return { p_second[0] + p_weight * (p_first[0] - p_second[0]), p_second[1] + p_weight * (p_first[1] - p_second[1]),
		p_second[2] + p_weight * (p_first[2] - p_second[2]) };
}

// STAND-IN: a bilinear clamp fetch for the edge solution's sampler, which notes R17-EN-lm-decals D5 links as
// anisotropic clamp only for the destruction-volume material. Settle: edgedec_shader_normal's sampler block linked.
std::array<float, 3> edge_light_map_irradiance(
		const LightMapImages &p_images, const EdgeLightMapUvs &p_uvs, float p_weight) {
	const auto at = [&](const std::array<float, 2> &p_uv) {
		return edge_irradiance(sample_light_map(p_images.luma, p_uv[0], p_uv[1])[0],
				sample_light_map(p_images.chroma, p_uv[0], p_uv[1]));
	};
	return edge_blend(at(p_uvs.first), at(p_uvs.second), p_weight);
}

}
