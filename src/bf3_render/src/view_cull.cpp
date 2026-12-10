#include "bf3/render/view_cull.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string_view>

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

// SOURCE: notes R15-VG-cull R2 and K12 and notes R17-VG-casters S5: the main view and the sun cascades, with no
// spot-light shadow view while SpotLightShadowmapEnable keeps its code default.
std::vector<TreeView> cull_views(const ViewCamera &p_camera, std::span<const SunCascade> p_cascades) {
	std::vector<TreeView> views{ main_view(p_camera) };
	for (const SunCascade &c : p_cascades) {
		views.push_back(c.view);
	}
	return views;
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

// SOURCE: notes R17-VG-lod L4 and its checker: the first i below min(n, 5) with L <= Lod(i+1)Distance x
// GlobalLodScale x LodScale, else the last LOD; a single LOD is LOD 0; never below the mesh's minimum LOD.
uint32_t lod_index(const MeshLod &p_mesh, const MeshSettings &p_settings, float p_metric) {
	const uint32_t n = std::max<uint32_t>(p_mesh.lods, 1);
	uint32_t lod = n - 1;
	if (n == 1) {
		lod = 0;
	} else {
		const float f = p_settings.global_lod_scale * p_mesh.lod_scale;
		for (uint32_t i = 0; i < std::min<uint32_t>(n, 5); ++i) {
			if (p_metric <= p_mesh.distances[i] * f) {
				lod = i;
				break;
			}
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

// SOURCE: notes R17-VG-screencull Q1 and its checker: the minimum is CullScreenArea / CullScale of the mesh.
float screen_cull_minimum(const MeshLod &p_mesh) {
	return p_mesh.cull_scale > 0.0f ? p_mesh.cull_screen_area / p_mesh.cull_scale : 0.0f;
}

// SOURCE: notes R17-VG-screencull Q2 and its checker: the 8 corners of the oriented box projected with w + 1e-7 and
// no near-plane clipping, NDC clamped to [-1, 1], s = clamp(0.5 x max(width, height), 0, 1), and 1 inside the sphere.
ScreenMeasure screen_measure(const ViewCamera &p_camera, const core::level::LevelTransform &p_frame, const Vec3 &p_low,
		const Vec3 &p_high, const Vec3 &p_centre, float p_radius) {
	ScreenMeasure out;
	if (vec::length(vec::sub(p_centre, p_camera.position)) - p_radius < 0.0f) {
		out.size = 1.0f;
		return out;
	}
	const float tan_y = std::tan(0.5f * p_camera.fov_y);
	const float tan_x = tan_y * p_camera.aspect;
	float low_x = 1e30f, low_y = 1e30f, high_x = -1e30f, high_y = -1e30f;
	bool inside = true;
	for (int corner = 0; corner < 8; ++corner) {
		const Vec3 local{ (corner & 1) ? p_high.x : p_low.x, (corner & 2) ? p_high.y : p_low.y,
			(corner & 4) ? p_high.z : p_low.z };
		const Vec3 rel = vec::sub(p_frame.transform_point(local), p_camera.position);
		const float w = vec::dot(rel, p_camera.forward) + 1e-7f;
		const float nx = vec::dot(rel, p_camera.right) / (tan_x * w);
		const float ny = vec::dot(rel, p_camera.up) / (tan_y * w);
		inside = inside && nx >= -1.0f && nx <= 1.0f && ny >= -1.0f && ny <= 1.0f;
		low_x = std::min(low_x, std::clamp(nx, -1.0f, 1.0f));
		high_x = std::max(high_x, std::clamp(nx, -1.0f, 1.0f));
		low_y = std::min(low_y, std::clamp(ny, -1.0f, 1.0f));
		high_y = std::max(high_y, std::clamp(ny, -1.0f, 1.0f));
	}
	out.size = std::clamp(0.5f * std::max(high_x - low_x, high_y - low_y), 0.0f, 1.0f);
	out.inside = inside;
	return out;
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
	Vec3 low{ 1e30f, 1e30f, 1e30f }, high{ -1e30f, -1e30f, -1e30f };
	for (int corner = 0; corner < 8; ++corner) {
		const Vec3 p = p_frame.transform_point({ (corner & 1) ? p_high.x : p_low.x, (corner & 2) ? p_high.y : p_low.y,
				(corner & 4) ? p_high.z : p_low.z });
		for (size_t a = 0; a < 3; ++a) {
			low[a] = std::min(low[a], p[a]);
			high[a] = std::max(high[a], p[a]);
		}
	}
	return InstanceCull{ p_frame, p_low, p_high, vec::scale(vec::add(low, high), 0.5f),
		0.5f * vec::length(vec::sub(high, low)), p_casts, p_screen_culled };
}

// SOURCE: notes R17-VG-lod L1 to L4 and notes R17-VG-casters S3: the main camera's metric picks the LOD for every view
// and cuts the mesh from the shadow views past its ShadowDistance.
InstanceView instance_view(const ViewCamera &p_camera, float p_fov_factor, const MeshLod &p_mesh,
		const MeshSettings &p_settings, const InstanceCull &p_instance, float p_screen_scale) {
	const float metric = lod_metric(p_fov_factor, p_camera.position, p_instance.centre, p_instance.radius);
	InstanceView out;
	out.lod = lod_index(p_mesh, p_settings, metric);
	out.casts = p_instance.casts && !shadow_distance_cut(p_mesh, p_settings, metric);
	const float minimum = screen_cull_minimum(p_mesh);
	if (!p_instance.screen_culled || minimum <= 0.0f) {
		return out;
	}
	const ScreenMeasure measure = screen_measure(
			p_camera, p_instance.frame, p_instance.low, p_instance.high, p_instance.centre, p_instance.radius);
	switch (screen_cull(measure, p_screen_scale, minimum, false)) {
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
}
