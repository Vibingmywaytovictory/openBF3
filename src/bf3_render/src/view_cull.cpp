#include "bf3/render/view_cull.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string_view>
#if defined(_M_X64) || defined(_M_IX86)
#include <xmmintrin.h>
#endif

namespace bf3::render {

namespace {

using core::Vec3;
namespace vec = core::vec;

Vec3 slice_corner(const ViewCamera &p_camera, float p_depth, float p_x, float p_y) {
	const float half_height = std::tan(0.5f * p_camera.fov_y) * p_depth;
	const float half_width = half_height * p_camera.aspect;
	return vec::add(vec::add(vec::add(p_camera.position, vec::scale(p_camera.forward, p_depth)),
							vec::scale(p_camera.right, p_x * half_width)),
			vec::scale(p_camera.up, p_y * half_height));
}

TreePlane outward(const Vec3 &p_normal, float p_distance) {
	return TreePlane{ p_normal, p_distance };
}

float field_f32(const core::EbxInstance &p_instance, std::string_view p_field, float p_default) {
	const std::optional<core::EbxValue> v = p_instance.get(p_field);
	return (v ? v->as_f32() : std::nullopt).value_or(p_default);
}

}

float active_camera_shadow_scale(bool p_has_camera, float p_data_scale) {
	return p_has_camera && std::isfinite(p_data_scale) ? p_data_scale : 1.0f;
}

// SOURCE: notes R17-VG-cascades C3 and its checker: d = max(A, min(ShadowmapViewDistance, far - near)) with A < 0
// counted as 0, times the camera's ShadowViewDistanceScale; a negative ShadowmapViewDistance forces its size.
float sun_shadow_distance(const WorldShadowSettings &p_settings, float p_environment_distance, float p_near,
		float p_far, float p_camera_scale) {
	if (p_settings.view_distance < 0.0f) {
		return -p_settings.view_distance;
	}
	const float a = std::max(p_environment_distance, 0.0f);
	float d = std::max(a, std::min(p_settings.view_distance, p_far - p_near));
	if (p_settings.view_distance_scale_enable) {
		d *= p_camera_scale;
	}
	return d;
}

// SOURCE: notes R17-VG-cascades C1 with its checker's correction: ShadowmapsEnable, OutdoorLightEnable, the
// environment's outdoor light, a sun colour clamped at 0 of squared length at least 1e-4, and d over 0.2 m.
bool sun_cascades_built(
		const WorldShadowSettings &p_settings, bool p_outdoor_light, const Vec3 &p_sun_color, float p_distance) {
	const Vec3 lit{ std::max(p_sun_color.x, 0.0f), std::max(p_sun_color.y, 0.0f), std::max(p_sun_color.z, 0.0f) };
	return p_settings.shadowmaps_enable && p_settings.outdoor_light_enable && p_outdoor_light &&
			vec::dot(lit, lit) >= 1e-4f && p_distance > 0.2f;
}

// SOURCE: notes R17-VG-cascades C2 and its checker: the vertical component over max(SunShadowHeightScale, 1e-4),
// renormalised.
Vec3 sun_shadow_direction(const Vec3 &p_sun_direction, float p_height_scale) {
	const Vec3 scaled{ p_sun_direction.x, p_sun_direction.y / std::max(p_height_scale, 1e-4f), p_sun_direction.z };
	return vec::normalize_or(scaled, Vec3{ 0.0f, -1.0f, 0.0f });
}

// SOURCE: notes R17-VG-cascades C5 and its checker: C(i) = (1 - w)(n + (i / N)(d - n)) + w n (d / n)^(i / N), then
// C(0) = n, C(1) x ShadowmapFirstSliceScale when N > 1, and C(N) = d.
std::vector<float> sun_cascade_splits(const WorldShadowSettings &p_settings, float p_near, float p_distance) {
	const uint32_t n = std::max<uint32_t>(p_settings.slice_count, 1);
	const float w = p_settings.slice_scheme_weight;
	std::vector<float> c(n + 1);
	for (uint32_t i = 0; i <= n; ++i) {
		const float f = float(i) / float(n);
		c[i] = (1.0f - w) * (p_near + f * (p_distance - p_near)) + w * p_near * std::pow(p_distance / p_near, f);
	}
	c[0] = p_near;
	if (n > 1) {
		c[1] *= p_settings.first_slice_scale;
	}
	c[n] = p_distance;
	return c;
}

// SOURCE: notes R17-VG-cascades C6 and its checker: each box is fitted to its slice of the camera frustum in sun
// space, widened to the fixed size, snapped to texels and extruded ShadowmapExtrusionLength toward the sun.
// INFERRED: the sun-space x axis is horizontal (up x direction). Settle: the fitter's basis (notes R17-VG-cascades).
std::vector<SunCascade> sun_cascades(const WorldShadowSettings &p_settings, const ViewCamera &p_camera,
		float p_distance, const Vec3 &p_shadow_direction) {
	const std::vector<float> splits = sun_cascade_splits(p_settings, p_camera.near_plane, p_distance);
	const Vec3 z = vec::normalize_or(p_shadow_direction, Vec3{ 0.0f, -1.0f, 0.0f });
	const Vec3 reference = std::fabs(z.y) > 0.999f ? Vec3{ 0.0f, 0.0f, 1.0f } : Vec3{ 0.0f, 1.0f, 0.0f };
	const Vec3 x = vec::normalize(vec::cross(reference, z));
	const Vec3 y = vec::cross(z, x);
	const float res = float(std::max<uint32_t>(p_settings.resolution, 1));
	std::vector<SunCascade> out;
	for (size_t k = 0; k + 1 < splits.size(); ++k) {
		SunCascade c;
		c.from = k == 0 ? kSunCascadeFirstNear : splits[k];
		c.to = splits[k + 1];
		c.axes = { x, y, z };
		std::array<Vec3, 9> points{};
		size_t count = 0;
		for (const float depth : { c.from, c.to }) {
			for (const float sx : { -1.0f, 1.0f }) {
				for (const float sy : { -1.0f, 1.0f }) {
					points[count++] = slice_corner(p_camera, depth, sx, sy);
				}
			}
		}
		// INFERRED: cascade 0's extra point lies along the camera's forward axis. Settle: notes R17-VG-cascades C6 b.
		if (k == 0) {
			points[count++] = vec::add(p_camera.position, vec::scale(p_camera.forward, kSunCascadeExtraPoint));
		}
		Vec3 low{ 1e30f, 1e30f, 1e30f }, high{ -1e30f, -1e30f, -1e30f };
		for (size_t i = 0; i < count; ++i) {
			const Vec3 s{ vec::dot(points[i], x), vec::dot(points[i], y), vec::dot(points[i], z) };
			for (size_t a = 0; a < 3; ++a) {
				low[a] = std::min(low[a], s[a]);
				high[a] = std::max(high[a], s[a]);
			}
		}
		// INFERRED: the two corner distances behind the fixed size are the far-plane diagonal and the near-to-far
		// diagonal. Settle: the corner pair (notes R17-VG-cascades checker, C6 c unconfirmed).
		const float far_diagonal = vec::length(vec::sub(points[7], points[4]));
		const float through = vec::length(vec::sub(points[7], points[0]));
		const float size = std::floor(res * std::max(far_diagonal, through) + 0.5f) / res;
		float depth_low = low.z;
		if (p_settings.fixed_movement) {
			const Vec3 look = vec::normalize_or(
					Vec3{ vec::dot(p_camera.forward, x), vec::dot(p_camera.forward, y), vec::dot(p_camera.forward, z) },
					Vec3{});
			for (size_t a = 0; a < 2; ++a) {
				const float extra = size - (high[a] - low[a]);
				const float t = 0.5f * look[a] + 0.5f;
				low[a] -= (1.0f - t) * extra;
				high[a] += t * extra;
			}
			// INFERRED: the snaps round down to the texel and depth steps. Settle: the snap's rounding (notes
			// R17-VG-cascades C6 d).
			const float texel = size / res;
			c.centre_x = std::floor(0.5f * (low.x + high.x) / texel) * texel;
			c.centre_y = std::floor(0.5f * (low.y + high.y) / texel) * texel;
			const float step = size / kSunCascadeDepthSnap;
			depth_low = std::floor(low.z / step) * step;
			c.width = size;
			c.height = size;
		} else {
			c.centre_x = 0.5f * (low.x + high.x);
			c.centre_y = 0.5f * (low.y + high.y);
			c.width = high.x - low.x;
			c.height = high.y - low.y;
		}
		const float depth = p_settings.fixed_depth ? kSunCascadeFixedDepth : (high.z - low.z) * p_settings.size_z_scale;
		const float eye = depth_low - p_settings.extrusion_length;
		c.depth_near = eye + kSunCascadeNearPlane;
		c.depth_far = eye + depth + p_settings.extrusion_length;
		c.view.planes = { outward(x, c.centre_x + 0.5f * c.width),
			outward(vec::scale(x, -1.0f), -(c.centre_x - 0.5f * c.width)), outward(y, c.centre_y + 0.5f * c.height),
			outward(vec::scale(y, -1.0f), -(c.centre_y - 0.5f * c.height)), outward(z, c.depth_far),
			outward(vec::scale(z, -1.0f), -c.depth_near) };
		c.view.shadow = true;
		out.push_back(c);
	}
	return out;
}

TreeView main_view(const ViewCamera &p_camera) {
	const float tan_y = std::tan(0.5f * p_camera.fov_y);
	const float tan_x = tan_y * p_camera.aspect;
	const float depth = vec::dot(p_camera.forward, p_camera.position);
	const auto side = [&](const Vec3 &p_axis, float p_tan) {
		const Vec3 n = vec::normalize(vec::sub(p_axis, vec::scale(p_camera.forward, p_tan)));
		return outward(n, vec::dot(n, p_camera.position));
	};
	TreeView view;
	view.planes = { outward(vec::scale(p_camera.forward, -1.0f), -(depth + p_camera.near_plane)),
		outward(p_camera.forward, depth + p_camera.far_plane), side(p_camera.right, tan_x),
		side(vec::scale(p_camera.right, -1.0f), tan_x), side(p_camera.up, tan_y),
		side(vec::scale(p_camera.up, -1.0f), tan_y) };
	return view;
}

// SOURCE: notes R15-VG-cull R2, K12 and R18-VG-spotshadows S1: the main view and the sun cascades; no spot view is
// added while SpotLightShadowmapEnable keeps its code default of off.
std::vector<TreeView> cull_views(const ViewCamera &p_camera, std::span<const SunCascade> p_cascades) {
	std::vector<TreeView> views{ main_view(p_camera) };
	for (const SunCascade &c : p_cascades) {
		views.push_back(c.view);
	}
	return views;
}

// SOURCE: notes R18-VG-shadbias B1 and its checker: the two 10-entry depth-bias tables and DepthBiasClamp 0.
DepthBiasState depth_bias_group(ShaderDepthBiasGroup p_group) {
	static constexpr std::array<int32_t, 10> kDepthBias{ 0, -2500, 0, 150, -100, -200, 4, 1000, 1000, -1 };
	static constexpr std::array<float, 10> kSlopeScaled{ 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 2.4f, 2.4f, 1.0f, 0.0f };
	const size_t index = size_t(p_group);
	if (index >= kDepthBias.size()) {
		return DepthBiasState{};
	}
	return DepthBiasState{ kDepthBias[index], kSlopeScaled[index], 0.0f };
}

ShaderDepthBiasGroup shadow_bias_group(const WorldShadowSettings &p_settings, ShadowPass p_pass) {
	switch (p_pass) {
	case ShadowPass::SunCascade:
		return p_settings.sixteen_bit ? ShaderDepthBiasGroup::Shadow16Bit : ShaderDepthBiasGroup::Shadow24Bit;
	case ShadowPass::Spot:
		return p_settings.dx_spot_light_shadowmap_16bit_enable ? ShaderDepthBiasGroup::Shadow16Bit
																: ShaderDepthBiasGroup::Shadow24Bit;
	case ShadowPass::TransparentSun:
		return ShaderDepthBiasGroup::Default;
	}
	return ShaderDepthBiasGroup::Default;
}

DepthBiasState shadow_depth_bias(const WorldShadowSettings &p_settings, ShadowPass p_pass) {
	return depth_bias_group(shadow_bias_group(p_settings, p_pass));
}

float rasterizer_depth_offset(const DepthBiasState &p_bias, float p_depth_increment, float p_max_depth_slope) {
	return float(p_bias.depth_bias) * p_depth_increment + p_bias.slope_scaled * p_max_depth_slope;
}

ShadowFilter sun_shadow_filter(const WorldShadowSettings &p_settings) {
	return ShadowFilter{ p_settings.shadowmap_quality, p_settings.shadowmap_poisson_filter_scale };
}

ShadowFilter spot_shadow_filter(const WorldShadowSettings &p_settings) {
	return ShadowFilter{ p_settings.spot_light_shadowmap_quality, p_settings.spot_light_shadowmap_poisson_filter_scale };
}

int godot_soft_shadow_filter_quality(ShaderShadowmapQuality p_quality) {
	switch (p_quality) {
	case ShaderShadowmapQuality::Pcf2x2:
		return 2;
	case ShaderShadowmapQuality::Pcf4x4:
		return 3;
	case ShaderShadowmapQuality::Gaussian:
		return 5;
	}
	return 2;
}

bool spot_light_cast_cut(core::level::SpotLightShape p_shape, float p_cone_outer_deg, float p_frustum_fov_deg) {
	if (p_shape == core::level::SpotLightShape::Cone) {
		return p_cone_outer_deg > kSpotShadowCastAngleCutDeg;
	}
	if (p_shape == core::level::SpotLightShape::Frustum) {
		return p_frustum_fov_deg > kSpotShadowCastAngleCutDeg;
	}
	return false;
}

float spot_light_screen_metric(float p_radius, float p_distance, float p_lod_radius_factor, float p_vertical_fov_rad) {
	const float half_tan = std::tan(0.5f * p_vertical_fov_rad);
	if (!(half_tan > 0.0f)) {
		return 0.0f;
	}
	const float projection_scale = 1.0f / (2.0f * half_tan);
	return ((p_radius * p_lod_radius_factor + (1.0f - p_lod_radius_factor)) * projection_scale) / (p_distance + 0.001f);
}

uint32_t spot_light_flag_byte(const WorldShadowSettings &p_settings, const SpotShadowLight &p_light, bool p_casts) {
	uint32_t flags = p_light.shape == core::level::SpotLightShape::Cone ? 0u : 0x10u;
	if (p_casts && p_light.cast_shadows_min_level <= p_settings.spot_light_shadomap_level) {
		flags |= 8u;
	}
	if (p_light.near_volume) {
		flags |= 4u;
	}
	if (p_light.specular) {
		flags |= 1u;
	}
	return flags;
}

SpotShadowProjection spot_shadow_projection(core::level::SpotLightShape p_shape, bool p_cast_flag,
		float p_cone_outer_deg, float p_frustum_fov_deg, float p_frustum_aspect, float p_ortho_width, float p_ortho_height,
		float p_radius) {
	SpotShadowProjection out;
	const float radius = std::max(p_radius, 0.0f);
	if (p_cast_flag) {
		out.near_plane = kSpotShadowCastNear;
		out.far_plane = std::max(radius, kSpotShadowCastFarFloor);
	} else {
		out.near_plane = std::min(0.001f * radius, 0.1f);
		out.far_plane = radius;
	}
	if (p_shape == core::level::SpotLightShape::Cone) {
		if (p_cone_outer_deg >= kSpotShadowConeOrthoMinDeg && !p_cast_flag) {
			out.orthographic = true;
			out.width = 2.0f * radius * std::sin(0.5f * p_cone_outer_deg * core::kDegToRadF);
			out.height = out.width;
		} else {
			out.fov_y_rad = std::clamp(p_cone_outer_deg * core::kDegToRadF, kSpotShadowFovMin, kSpotShadowFovMax);
			out.aspect = 1.0f;
		}
	} else if (p_shape == core::level::SpotLightShape::Frustum) {
		out.fov_y_rad = std::clamp(p_frustum_fov_deg * core::kDegToRadF, kSpotShadowFovMin, kSpotShadowFovMax);
		out.aspect = p_frustum_aspect;
	} else {
		out.orthographic = true;
		out.width = p_ortho_width;
		out.height = p_ortho_height;
	}
	return out;
}

uint32_t spot_shadow_slot_count(const WorldShadowSettings &p_settings) {
	if (!p_settings.spot_light_shadowmap_enable) {
		return 0;
	}
	return std::min<uint32_t>(p_settings.max_spot_light_shadow_count, kMaxSpotLightShadowSlots);
}

uint8_t spot_shadow_depth_format(const WorldShadowSettings &p_settings) {
	return p_settings.dx_spot_light_shadowmap_16bit_enable ? 0x18u : 0x19u;
}

std::vector<SpotShadowView> select_spot_shadows(const WorldShadowSettings &p_settings, const ViewCamera &p_camera,
		std::span<const SpotShadowLight> p_lights) {
	std::vector<SpotShadowView> out;
	const uint32_t cap = spot_shadow_slot_count(p_settings);
	if (cap == 0) {
		return out;
	}
	struct Candidate {
		uint32_t index = 0;
		uint32_t flags = 0;
		float metric = 0.0f;
		SpotShadowProjection projection;
	};
	const TreeView main = main_view(p_camera);
	std::vector<Candidate> ranked;
	const size_t count = std::min<size_t>(p_lights.size(), kMaxSpotLightCullRecords);
	ranked.reserve(count);
	for (size_t i = 0; i < count; ++i) {
		const SpotShadowLight &light = p_lights[i];
		if (!light.visible || !tree_view_sees(main, light.position, light.radius)) {
			continue;
		}
		const float distance = vec::length(vec::sub(light.position, p_camera.position));
		const float metric = spot_light_screen_metric(
				light.radius, distance, p_settings.light_lod_radius_factor, p_camera.fov_y);
		if (!(metric >= p_settings.light_lod_fade_area)) {
			continue;
		}
		const bool casts = light.cast_shadows &&
				!spot_light_cast_cut(light.shape, light.cone_outer_deg, light.frustum_fov_deg);
		Candidate c;
		c.index = uint32_t(i);
		c.flags = spot_light_flag_byte(p_settings, light, casts);
		c.metric = metric;
		c.projection = spot_shadow_projection(light.shape, casts, light.cone_outer_deg, light.frustum_fov_deg,
				light.frustum_aspect, light.ortho_width, light.ortho_height, light.radius);
		ranked.push_back(c);
	}
	std::stable_sort(ranked.begin(), ranked.end(), [](const Candidate &p_a, const Candidate &p_b) {
		if (p_a.flags != p_b.flags) {
			return p_a.flags > p_b.flags;
		}
		return p_a.metric > p_b.metric;
	});
	uint32_t used = 0;
	for (const Candidate &c : ranked) {
		if ((c.flags & 8u) == 0u) {
			continue;
		}
		if (used >= cap) {
			break;
		}
		SpotShadowView view;
		view.light = c.index;
		view.slot = used;
		view.flag_byte = c.flags;
		view.metric = c.metric;
		view.projection = c.projection;
		out.push_back(view);
		++used;
	}
	return out;
}

bool spot_light_shadow_eligible(const WorldShadowSettings &p_settings, const core::level::SpotLight &p_light) {
	if (!p_settings.spot_light_shadowmap_enable || !p_light.cast_shadows) {
		return false;
	}
	if (spot_light_cast_cut(p_light.shape, p_light.cone_outer_deg, p_light.frustum_fov_deg)) {
		return false;
	}
	return p_light.cast_shadows_min_level <= p_settings.spot_light_shadomap_level;
}

ShadowViewport shadow_viewport(uint32_t p_width, uint32_t p_height, float p_scale, bool p_scissor) {
	const double width = double(p_width);
	const double height = double(p_height);
	const double scale = double(p_scale);
	const long half_x = std::lround(0.5 * width);
	const long half_y = std::lround(0.5 * height);
	ShadowViewport out;
	out.x = int32_t(half_x - std::lround(0.5 * width * scale)) + (p_scissor ? 1 : 0);
	out.y = int32_t(half_y - std::lround(0.5 * height * scale)) + (p_scissor ? 1 : 0);
	out.width = int32_t(std::lround(width * scale)) - (p_scissor ? 2 : 0);
	out.height = int32_t(std::lround(height * scale)) - (p_scissor ? 2 : 0);
	return out;
}

RasterizerCullMode rasterizer_cull_mode(bool p_solution_two_sided, uint32_t p_state_word) {
	if (p_solution_two_sided) {
		return RasterizerCullMode::None;
	}
	const bool back = ((p_state_word & 1u) != 0u) != ((p_state_word & 4u) != 0u);
	return back ? RasterizerCullMode::Back : RasterizerCullMode::Front;
}

bool rasterizer_wireframe(uint32_t p_state_word) {
	return (p_state_word & 2u) != 0u;
}

// SOURCE: notes R17-VG-lod data fields: MeshAsset.LodGroup's Lod1Distance to Lod5Distance, ShadowDistance and
// CullScreenArea, and the asset's LodScale and CullScale.
// INFERRED: no mesh carries a minimum LOD above 0. Settle: the minimum-LOD byte's writer (notes R17-VG-lod Not found).
MeshLod read_mesh_lod(const core::EbxResolver &p_db, const core::EbxInstance &p_mesh_asset, uint32_t p_lods) {
	static constexpr std::string_view kDistances[5] = { "Lod1Distance", "Lod2Distance", "Lod3Distance", "Lod4Distance",
		"Lod5Distance" };
	MeshLod out;
	out.lods = std::max<uint32_t>(p_lods, 1);
	out.lod_scale = field_f32(p_mesh_asset, "LodScale", out.lod_scale);
	out.cull_scale = field_f32(p_mesh_asset, "CullScale", out.cull_scale);
	if (const std::optional<core::EbxInstance> group = p_db.follow(p_mesh_asset.data(), "LodGroup")) {
		for (size_t i = 0; i < 5; ++i) {
			out.distances[i] = field_f32(*group, kDistances[i], out.distances[i]);
		}
		out.shadow_distance = field_f32(*group, "ShadowDistance", out.shadow_distance);
		out.cull_screen_area = field_f32(*group, "CullScreenArea", out.cull_screen_area);
	}
	return out;
}

// SOURCE: notes R17-VG-lod L1 and its checker: k = tan(FOV_v / 2) / tan(FOV_ref / 2).
float lod_fov_factor(float p_fov_y) {
	return std::tan(0.5f * p_fov_y) / std::tan(0.5f * kLodReferenceFov);
}

// SOURCE: notes R17-VG-lod L1: L = k x max(0, |sphere centre - camera| - sphere radius).
float lod_metric(float p_fov_factor, const Vec3 &p_camera, const Vec3 &p_centre, float p_radius) {
	return p_fov_factor * std::max(0.0f, vec::length(vec::sub(p_centre, p_camera)) - p_radius);
}

// SOURCE: notes R17-VG-lod L4 and notes R20-VG-trees checker S4: first i below min(n, 5) with L <= threshold x f,
// else n-1; n = 1 is 0 without the min-LOD floor, n > 1 is floored at the mesh's minimum LOD.
uint32_t lod_index(const MeshLod &p_mesh, const MeshSettings &p_settings, float p_metric) {
	const uint32_t n = std::max<uint32_t>(p_mesh.lods, 1);
	if (n == 1) {
		return 0;
	}
	uint32_t lod = n - 1;
	const float f = p_settings.global_lod_scale * p_mesh.lod_scale;
	for (uint32_t i = 0; i < std::min<uint32_t>(n, 5); ++i) {
		if (p_metric <= p_mesh.distances[i] * f) {
			lod = i;
			break;
		}
	}
	return std::min(std::max(lod, p_mesh.min_lod), n - 1);
}

uint32_t lod_index(const MeshLodView &p_mesh, float p_metric) {
	const uint32_t n = std::max<uint32_t>(p_mesh.lods, 1);
	if (n == 1) {
		return 0;
	}
	uint32_t lod = n - 1;
	for (uint32_t i = 0; i < std::min<uint32_t>(n, 5); ++i) {
		if (p_metric <= p_mesh.thresholds[i]) {
			lod = i;
			break;
		}
	}
	return std::min(std::max(lod, p_mesh.min_lod), n - 1);
}

// SOURCE: notes R17-VG-casters S3 and its checker: a shadow view skips the mesh when 0 < ShadowDistance x
// ShadowDistanceScale < L.
bool shadow_distance_cut(const MeshLod &p_mesh, const MeshSettings &p_settings, float p_metric) {
	const float cut = p_mesh.shadow_distance * p_settings.shadow_distance_scale;
	return cut > 0.0f && cut < p_metric;
}

TreeLocalBox TreeLocalBox::from_bounds(const Vec3 &p_low, const Vec3 &p_high) {
	TreeLocalBox out;
	out.lanes = { p_low.x, p_low.y, p_low.z, 0.0f, p_high.x, p_high.y, p_high.z, 0.0f };
	return out;
}

Vec3 TreeLocalBox::low() const {
	return { lanes[0], lanes[1], lanes[2] };
}

Vec3 TreeLocalBox::high() const {
	return { lanes[4], lanes[5], lanes[6] };
}

TreeSphere tree_cull_sphere(const core::level::LevelTransform &p_frame, const TreeLocalBox &p_box) {
	const Vec3 low = p_box.low(), high = p_box.high();
	Vec3 world_low{ 1e30f, 1e30f, 1e30f }, world_high{ -1e30f, -1e30f, -1e30f };
	for (int corner = 0; corner < 8; ++corner) {
		const Vec3 p = p_frame.transform_point(
				{ (corner & 1) ? high.x : low.x, (corner & 2) ? high.y : low.y, (corner & 4) ? high.z : low.z });
		for (size_t a = 0; a < 3; ++a) {
			world_low[a] = std::min(world_low[a], p[a]);
			world_high[a] = std::max(world_high[a], p[a]);
		}
	}
	return TreeSphere{ vec::scale(vec::add(world_low, world_high), 0.5f),
		0.5f * vec::length(vec::sub(world_high, world_low)) };
}

TreeSphere tree_draw_sphere(const core::level::LevelTransform &p_frame, const TreeLocalBox &p_box) {
	const Vec3 low = p_box.low(), high = p_box.high();
	const Vec3 mid = vec::scale(vec::add(low, high), 0.5f);
	const float half_diagonal = 0.5f * vec::length(vec::sub(high, low));
	const Vec3 rows = p_frame.axis_scales();
	const float longest = std::max(rows.x, std::max(rows.y, rows.z));
	return TreeSphere{ p_frame.transform_point(mid), half_diagonal * longest };
}

// SOURCE: notes R20-VG-trees S1 to S6 and checker: base LOD from the main mesh, shadow branch in the traced order,
// reflection/envmap views taking the last LOD. The offset adds as an 8-bit wrap before the unsigned clamp.
TreeLodPick tree_lod_pick(const MeshLod &p_main, const MeshLod *p_shadow_mesh, const MeshSettings &p_settings,
		const TreeShadowLodSettings &p_tree, TreeLodViewKind p_view, float p_metric) {
	TreeLodPick out;
	out.base = lod_index(p_main, p_settings, p_metric);
	if (p_view == TreeLodViewKind::Main) {
		out.lod = out.base;
		return out;
	}
	if (p_view == TreeLodViewKind::Reflection) {
		out.lod = std::max<uint32_t>(p_main.lods, 1) - 1;
		return out;
	}
	if (shadow_distance_cut(p_main, p_settings, p_metric)) {
		out.drawn = false;
		out.lod = out.base;
		return out;
	}
	const MeshLod &mesh = p_shadow_mesh != nullptr && p_tree.shadow_mesh_enable ? *p_shadow_mesh : p_main;
	const uint32_t max_lod = std::max<uint32_t>(mesh.lods, 1) - 1;
	uint32_t lod = out.base;
	if (p_tree.use_shadow_lod_offset) {
		lod = (lod + (uint32_t(p_tree.shadow_lod_offset) & 0xFFu)) & 0xFFu;
	}
	if (lod > max_lod) {
		lod = max_lod;
	}
	if (p_tree.force_shadow_lod != -1) {
		lod = std::min(uint32_t(p_tree.force_shadow_lod) & 0xFFu, max_lod);
	}
	if (lod < mesh.min_lod) {
		lod = mesh.min_lod;
	}
	out.lod = lod;
	return out;
}

// SOURCE: notes R17-VG-screencull Q1 and its checker: the minimum is CullScreenArea / CullScale of the mesh.
float screen_cull_minimum(const MeshLod &p_mesh) {
	return p_mesh.cull_scale > 0.0f ? p_mesh.cull_screen_area / p_mesh.cull_scale : 0.0f;
}

ScreenProjection screen_projection(const ViewCamera &p_camera) {
	ScreenProjection out;
	out.position = p_camera.position;
	out.right = p_camera.right;
	out.up = p_camera.up;
	out.forward = p_camera.forward;
	out.tan_y = std::tan(0.5f * p_camera.fov_y);
	out.tan_x = out.tan_y * p_camera.aspect;
	return out;
}

// SOURCE: notes R17-VG-screencull Q2 and its checker: the 8 corners of the oriented box projected with w + 1e-7 and
// no near-plane clipping, NDC clamped to [-1, 1], s = clamp(0.5 x max(width, height), 0, 1), and 1 inside the sphere.
ScreenMeasure screen_measure(const ScreenProjection &p_projection, const ScreenCorners &p_corners,
		const Vec3 &p_centre, float p_radius) {
	ScreenMeasure out;
	const float centre_dx = p_centre.x - p_projection.position.x;
	const float centre_dy = p_centre.y - p_projection.position.y;
	const float centre_dz = p_centre.z - p_projection.position.z;
	if (centre_dx * centre_dx + centre_dy * centre_dy + centre_dz * centre_dz < p_radius * p_radius) {
		out.size = 1.0f;
		return out;
	}
	float low_x = 1e30f, low_y = 1e30f, high_x = -1e30f, high_y = -1e30f;
	bool inside = true;
#if defined(_M_X64) || defined(_M_IX86)
	const __m128 pos_x = _mm_set1_ps(p_projection.position.x), pos_y = _mm_set1_ps(p_projection.position.y),
				 pos_z = _mm_set1_ps(p_projection.position.z);
	const __m128 right_x = _mm_set1_ps(p_projection.right.x), right_y = _mm_set1_ps(p_projection.right.y),
				 right_z = _mm_set1_ps(p_projection.right.z);
	const __m128 up_x = _mm_set1_ps(p_projection.up.x), up_y = _mm_set1_ps(p_projection.up.y),
				 up_z = _mm_set1_ps(p_projection.up.z);
	const __m128 fwd_x = _mm_set1_ps(p_projection.forward.x), fwd_y = _mm_set1_ps(p_projection.forward.y),
				 fwd_z = _mm_set1_ps(p_projection.forward.z);
	const __m128 tan_x = _mm_set1_ps(p_projection.tan_x), tan_y = _mm_set1_ps(p_projection.tan_y);
	const __m128 eps = _mm_set1_ps(1e-7f), one = _mm_set1_ps(1.0f), neg_one = _mm_set1_ps(-1.0f);
	const __m128 far = _mm_set1_ps(1e30f), neg_far = _mm_set1_ps(-1e30f);
	__m128 lowx = far, lowy = far, highx = neg_far, highy = neg_far;
	int inside_mask = 0xF;
	for (int half = 0; half < 2; ++half) {
		const __m128 x = _mm_loadu_ps(p_corners.x + half * 4);
		const __m128 y = _mm_loadu_ps(p_corners.y + half * 4);
		const __m128 z = _mm_loadu_ps(p_corners.z + half * 4);
		const __m128 rel_x = _mm_sub_ps(x, pos_x), rel_y = _mm_sub_ps(y, pos_y), rel_z = _mm_sub_ps(z, pos_z);
		const __m128 w = _mm_add_ps(
				_mm_add_ps(_mm_add_ps(_mm_mul_ps(rel_x, fwd_x), _mm_mul_ps(rel_y, fwd_y)), _mm_mul_ps(rel_z, fwd_z)),
				eps);
		const __m128 dot_right = _mm_add_ps(
				_mm_add_ps(_mm_mul_ps(rel_x, right_x), _mm_mul_ps(rel_y, right_y)), _mm_mul_ps(rel_z, right_z));
		const __m128 dot_up =
				_mm_add_ps(_mm_add_ps(_mm_mul_ps(rel_x, up_x), _mm_mul_ps(rel_y, up_y)), _mm_mul_ps(rel_z, up_z));
		const __m128 nx = _mm_div_ps(dot_right, _mm_mul_ps(tan_x, w));
		const __m128 ny = _mm_div_ps(dot_up, _mm_mul_ps(tan_y, w));
		const __m128 lane_inside = _mm_and_ps(_mm_and_ps(_mm_cmpge_ps(nx, neg_one), _mm_cmple_ps(nx, one)),
				_mm_and_ps(_mm_cmpge_ps(ny, neg_one), _mm_cmple_ps(ny, one)));
		inside_mask &= _mm_movemask_ps(lane_inside);
		const __m128 cx = _mm_max_ps(_mm_min_ps(nx, one), neg_one);
		const __m128 cy = _mm_max_ps(_mm_min_ps(ny, one), neg_one);
		lowx = _mm_min_ps(lowx, cx);
		highx = _mm_max_ps(highx, cx);
		lowy = _mm_min_ps(lowy, cy);
		highy = _mm_max_ps(highy, cy);
	}
	const auto hmin = [](__m128 p_v) {
		p_v = _mm_min_ps(p_v, _mm_shuffle_ps(p_v, p_v, _MM_SHUFFLE(1, 0, 3, 2)));
		p_v = _mm_min_ps(p_v, _mm_shuffle_ps(p_v, p_v, _MM_SHUFFLE(2, 3, 0, 1)));
		return _mm_cvtss_f32(p_v);
	};
	const auto hmax = [](__m128 p_v) {
		p_v = _mm_max_ps(p_v, _mm_shuffle_ps(p_v, p_v, _MM_SHUFFLE(1, 0, 3, 2)));
		p_v = _mm_max_ps(p_v, _mm_shuffle_ps(p_v, p_v, _MM_SHUFFLE(2, 3, 0, 1)));
		return _mm_cvtss_f32(p_v);
	};
	low_x = hmin(lowx);
	high_x = hmax(highx);
	low_y = hmin(lowy);
	high_y = hmax(highy);
	inside = inside_mask == 0xF;
#else
	for (int corner = 0; corner < 8; ++corner) {
		const Vec3 rel = vec::sub(Vec3{ p_corners.x[corner], p_corners.y[corner], p_corners.z[corner] },
				p_projection.position);
		const float w = vec::dot(rel, p_projection.forward) + 1e-7f;
		const float nx = vec::dot(rel, p_projection.right) / (p_projection.tan_x * w);
		const float ny = vec::dot(rel, p_projection.up) / (p_projection.tan_y * w);
		inside = inside && nx >= -1.0f && nx <= 1.0f && ny >= -1.0f && ny <= 1.0f;
		low_x = std::min(low_x, std::clamp(nx, -1.0f, 1.0f));
		high_x = std::max(high_x, std::clamp(nx, -1.0f, 1.0f));
		low_y = std::min(low_y, std::clamp(ny, -1.0f, 1.0f));
		high_y = std::max(high_y, std::clamp(ny, -1.0f, 1.0f));
	}
#endif
	out.size = std::clamp(0.5f * std::max(high_x - low_x, high_y - low_y), 0.0f, 1.0f);
	out.inside = inside;
	return out;
}

ScreenMeasure screen_measure(const ViewCamera &p_camera, const core::level::LevelTransform &p_frame, const Vec3 &p_low,
		const Vec3 &p_high, const Vec3 &p_centre, float p_radius) {
	ScreenCorners corners;
	for (int corner = 0; corner < 8; ++corner) {
		const Vec3 local{ (corner & 1) ? p_high.x : p_low.x, (corner & 2) ? p_high.y : p_low.y,
			(corner & 4) ? p_high.z : p_low.z };
		const Vec3 p = p_frame.transform_point(local);
		corners.x[corner] = p.x;
		corners.y[corner] = p.y;
		corners.z[corner] = p.z;
	}
	return screen_measure(screen_projection(p_camera), corners, p_centre, p_radius);
}

// SOURCE: notes R17-VG-screencull Q3, Q4 and its checker: small is s x CullScreenAreaScale under the minimum; small
// and wholly on screen leaves every view but a spot-light shadow view's, else keeps only its shadow views.
ScreenCull screen_cull(const ScreenMeasure &p_measure, float p_scale, float p_minimum, bool p_spot_shadow) {
	if (!(p_measure.size * p_scale < p_minimum)) {
		return ScreenCull::Keep;
	}
	return p_measure.inside && !p_spot_shadow ? ScreenCull::Drop : ScreenCull::ShadowsOnly;
}

// SOURCE: notes R15-VG-cull R1: the sphere's centre is the world box's centre and its radius half its diagonal.
InstanceCull instance_cull(const core::level::LevelTransform &p_frame, const Vec3 &p_low, const Vec3 &p_high,
		bool p_casts, bool p_screen_culled) {
	InstanceCull out;
	out.frame = p_frame;
	out.low = p_low;
	out.high = p_high;
	out.casts = p_casts;
	out.screen_culled = p_screen_culled;
	Vec3 low{ 1e30f, 1e30f, 1e30f }, high{ -1e30f, -1e30f, -1e30f };
	for (int corner = 0; corner < 8; ++corner) {
		const Vec3 p = p_frame.transform_point({ (corner & 1) ? p_high.x : p_low.x, (corner & 2) ? p_high.y : p_low.y,
				(corner & 4) ? p_high.z : p_low.z });
		out.corners.x[corner] = p.x;
		out.corners.y[corner] = p.y;
		out.corners.z[corner] = p.z;
		for (size_t a = 0; a < 3; ++a) {
			low[a] = std::min(low[a], p[a]);
			high[a] = std::max(high[a], p[a]);
		}
	}
	out.centre = vec::scale(vec::add(low, high), 0.5f);
	out.radius = 0.5f * vec::length(vec::sub(high, low));
	return out;
}

MeshLodView mesh_lod_view(const MeshLod &p_mesh, const MeshSettings &p_settings) {
	MeshLodView out;
	out.lods = std::max<uint32_t>(p_mesh.lods, 1);
	out.min_lod = p_mesh.min_lod;
	const float f = p_settings.global_lod_scale * p_mesh.lod_scale;
	for (size_t i = 0; i < out.thresholds.size(); ++i) {
		out.thresholds[i] = p_mesh.distances[i] * f;
	}
	out.shadow_cut = p_mesh.shadow_distance * p_settings.shadow_distance_scale;
	out.screen_minimum = screen_cull_minimum(p_mesh);
	return out;
}

// SOURCE: notes R17-VG-lod L1 to L4 and notes R17-VG-casters S3: the main camera's metric picks the LOD for every view
// and cuts the mesh from the shadow views past its ShadowDistance.
InstanceView instance_view(const ScreenProjection &p_projection, float p_fov_factor, const MeshLodView &p_mesh,
		const InstanceCull &p_instance, float p_screen_scale) {
	const Vec3 &metric_centre = p_instance.has_draw_sphere ? p_instance.draw_centre : p_instance.centre;
	const float metric_radius = p_instance.has_draw_sphere ? p_instance.draw_radius : p_instance.radius;
	const float metric = lod_metric(p_fov_factor, p_projection.position, metric_centre, metric_radius);
	InstanceView out;
	out.lod = lod_index(p_mesh, metric);
	out.casts = p_instance.casts && !(p_mesh.shadow_cut > 0.0f && p_mesh.shadow_cut < metric);
	if (!p_instance.screen_culled || p_mesh.screen_minimum <= 0.0f) {
		return out;
	}
	const ScreenMeasure measure = screen_measure(p_projection, p_instance.corners, p_instance.centre, p_instance.radius);
	switch (screen_cull(measure, p_screen_scale, p_mesh.screen_minimum, false)) {
		case ScreenCull::Drop:
			out.drawn = false;
			break;
		case ScreenCull::ShadowsOnly:
			out.shadows_only = true;
			out.drawn = out.casts;
			break;
		case ScreenCull::Keep:
			break;
	}
	return out;
}

void instance_views(const ScreenProjection &p_projection, float p_fov_factor, std::span<const InstanceViewData> p_instances,
		float p_screen_scale, std::span<InstanceView> r_results) {
	const size_t count = std::min(p_instances.size(), r_results.size());
#if defined(_M_X64) || defined(_M_IX86)
	const __m128 pos_x = _mm_set1_ps(p_projection.position.x), pos_y = _mm_set1_ps(p_projection.position.y),
				 pos_z = _mm_set1_ps(p_projection.position.z);
	const __m128 fwd_x = _mm_set1_ps(p_projection.forward.x), fwd_y = _mm_set1_ps(p_projection.forward.y),
				 fwd_z = _mm_set1_ps(p_projection.forward.z);
	const __m128 right_tx = _mm_set1_ps(p_projection.right.x / p_projection.tan_x);
	const __m128 right_ty = _mm_set1_ps(p_projection.right.y / p_projection.tan_x);
	const __m128 right_tz = _mm_set1_ps(p_projection.right.z / p_projection.tan_x);
	const __m128 up_tx = _mm_set1_ps(p_projection.up.x / p_projection.tan_y);
	const __m128 up_ty = _mm_set1_ps(p_projection.up.y / p_projection.tan_y);
	const __m128 up_tz = _mm_set1_ps(p_projection.up.z / p_projection.tan_y);
	const __m128 eps = _mm_set1_ps(1e-7f), one = _mm_set1_ps(1.0f), neg_one = _mm_set1_ps(-1.0f);
	const __m128 far = _mm_set1_ps(1e30f), neg_far = _mm_set1_ps(-1e30f);
	for (size_t idx = 0; idx < count; ++idx) {
		const InstanceViewData &in = p_instances[idx];
		InstanceView &out = r_results[idx];
		const float dx = in.centre.x - p_projection.position.x;
		const float dy = in.centre.y - p_projection.position.y;
		const float dz = in.centre.z - p_projection.position.z;
		const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
		const float ldx = (in.has_draw_sphere ? in.draw_centre.x : in.centre.x) - p_projection.position.x;
		const float ldy = (in.has_draw_sphere ? in.draw_centre.y : in.centre.y) - p_projection.position.y;
		const float ldz = (in.has_draw_sphere ? in.draw_centre.z : in.centre.z) - p_projection.position.z;
		const float ldist = std::sqrt(ldx * ldx + ldy * ldy + ldz * ldz);
		const float lradius = in.has_draw_sphere ? in.draw_radius : in.radius;
		const float metric = p_fov_factor * (ldist > lradius ? ldist - lradius : 0.0f);
		out.lod = lod_index(in.mesh, metric);
		out.casts = in.casts && !(in.mesh.shadow_cut > 0.0f && in.mesh.shadow_cut < metric);
		out.drawn = true;
		out.shadows_only = false;
		if (!in.screen_culled || in.mesh.screen_minimum <= 0.0f) {
			continue;
		}
		ScreenMeasure measure;
		if (dist - in.radius < 0.0f) {
			measure.size = 1.0f;
		} else {
			__m128 lowx = far, lowy = far, highx = neg_far, highy = neg_far;
			int inside_mask = 0xF;
			for (int half = 0; half < 2; ++half) {
				const __m128 x = _mm_loadu_ps(in.corners.x + half * 4);
				const __m128 y = _mm_loadu_ps(in.corners.y + half * 4);
				const __m128 z = _mm_loadu_ps(in.corners.z + half * 4);
				const __m128 rel_x = _mm_sub_ps(x, pos_x), rel_y = _mm_sub_ps(y, pos_y), rel_z = _mm_sub_ps(z, pos_z);
				const __m128 w = _mm_add_ps(_mm_add_ps(_mm_add_ps(_mm_mul_ps(rel_x, fwd_x), _mm_mul_ps(rel_y, fwd_y)),
													 _mm_mul_ps(rel_z, fwd_z)),
						eps);
				const __m128 dot_right = _mm_add_ps(
						_mm_add_ps(_mm_mul_ps(rel_x, right_tx), _mm_mul_ps(rel_y, right_ty)), _mm_mul_ps(rel_z, right_tz));
				const __m128 dot_up = _mm_add_ps(
						_mm_add_ps(_mm_mul_ps(rel_x, up_tx), _mm_mul_ps(rel_y, up_ty)), _mm_mul_ps(rel_z, up_tz));
				const __m128 inv_w = _mm_div_ps(one, w);
				const __m128 nx = _mm_mul_ps(dot_right, inv_w);
				const __m128 ny = _mm_mul_ps(dot_up, inv_w);
				const __m128 lane_inside = _mm_and_ps(_mm_and_ps(_mm_cmpge_ps(nx, neg_one), _mm_cmple_ps(nx, one)),
						_mm_and_ps(_mm_cmpge_ps(ny, neg_one), _mm_cmple_ps(ny, one)));
				inside_mask &= _mm_movemask_ps(lane_inside);
				const __m128 cx = _mm_max_ps(_mm_min_ps(nx, one), neg_one);
				const __m128 cy = _mm_max_ps(_mm_min_ps(ny, one), neg_one);
				lowx = _mm_min_ps(lowx, cx);
				highx = _mm_max_ps(highx, cx);
				lowy = _mm_min_ps(lowy, cy);
				highy = _mm_max_ps(highy, cy);
			}
			const auto hmin = [](__m128 p_v) {
				p_v = _mm_min_ps(p_v, _mm_shuffle_ps(p_v, p_v, _MM_SHUFFLE(1, 0, 3, 2)));
				p_v = _mm_min_ps(p_v, _mm_shuffle_ps(p_v, p_v, _MM_SHUFFLE(2, 3, 0, 1)));
				return _mm_cvtss_f32(p_v);
			};
			const auto hmax = [](__m128 p_v) {
				p_v = _mm_max_ps(p_v, _mm_shuffle_ps(p_v, p_v, _MM_SHUFFLE(1, 0, 3, 2)));
				p_v = _mm_max_ps(p_v, _mm_shuffle_ps(p_v, p_v, _MM_SHUFFLE(2, 3, 0, 1)));
				return _mm_cvtss_f32(p_v);
			};
			const float width = hmax(highx) - hmin(lowx);
			const float height = hmax(highy) - hmin(lowy);
			measure.size = std::clamp(0.5f * std::max(width, height), 0.0f, 1.0f);
			measure.inside = inside_mask == 0xF;
		}
		switch (screen_cull(measure, p_screen_scale, in.mesh.screen_minimum, false)) {
			case ScreenCull::Drop:
				out.drawn = false;
				break;
			case ScreenCull::ShadowsOnly:
				out.shadows_only = true;
				out.drawn = out.casts;
				break;
			case ScreenCull::Keep:
				break;
		}
	}
#else
	for (size_t idx = 0; idx < count; ++idx) {
		const InstanceViewData &in = p_instances[idx];
		const InstanceCull cull = [&] {
			InstanceCull c;
			c.corners = in.corners;
			c.centre = in.centre;
			c.radius = in.radius;
			c.casts = in.casts;
			c.screen_culled = in.screen_culled;
			c.has_draw_sphere = in.has_draw_sphere;
			c.draw_centre = in.draw_centre;
			c.draw_radius = in.draw_radius;
			return c;
		}();
		r_results[idx] = instance_view(p_projection, p_fov_factor, in.mesh, cull, p_screen_scale);
	}
#endif
}

InstanceView instance_view(const ViewCamera &p_camera, float p_fov_factor, const MeshLod &p_mesh,
		const MeshSettings &p_settings, const InstanceCull &p_instance, float p_screen_scale) {
	return instance_view(screen_projection(p_camera), p_fov_factor, mesh_lod_view(p_mesh, p_settings), p_instance,
			p_screen_scale);
}
}
