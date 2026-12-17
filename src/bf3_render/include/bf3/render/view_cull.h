#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/level/level_transform.h"
#include "bf3/core/math.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace bf3::render {

struct TreePlane {
	core::Vec3 normal;
	float distance = 0.0f;
};

struct TreeView {
	std::array<TreePlane, 6> planes{};
	bool shadow = false;
};

bool tree_view_sees(const TreeView &p_view, const core::Vec3 &p_centre, float p_radius);

// SOURCE: notes R17-VG-cascades data fields and its checker: WorldRenderSettings' code defaults, as no bundle holds
// an instance.
struct WorldShadowSettings {
	bool shadowmaps_enable = true;
	bool outdoor_light_enable = true;
	uint32_t slice_count = 3;
	float slice_scheme_weight = 0.8f;
	float first_slice_scale = 1.0f;
	float view_distance = 100.0f;
	bool view_distance_scale_enable = true;
	float extrusion_length = 150.0f;
	uint32_t resolution = 1024;
	bool fixed_movement = true;
	bool fixed_depth = false;
	float size_z_scale = 1.0f;
	bool sixteen_bit = true;
	// SOURCE: notes R17-VG-casters S5 and its checker: the spot-light shadow loop's gate is off by default.
	bool spot_light_shadowmap_enable = false;
	float cull_screen_area_scale = 1.0f;
};

// SOURCE: notes R17-VG-cascades C5 and C6: cascade 0 starts at 0.001 m and takes a point 0.2 m from the camera; the
// sun camera's near plane is 0.5 m and a fixed-depth box 200 m deep.
inline constexpr float kSunCascadeFirstNear = 0.001f;
inline constexpr float kSunCascadeExtraPoint = 0.2f;
inline constexpr float kSunCascadeNearPlane = 0.5f;
inline constexpr float kSunCascadeFixedDepth = 200.0f;
// SOURCE: notes R17-VG-cascades C6 d: the depth position snaps to multiples of size / 512.
inline constexpr float kSunCascadeDepthSnap = 512.0f;

struct ViewCamera {
	core::Vec3 position;
	core::Vec3 right{ 1.0f, 0.0f, 0.0f };
	core::Vec3 up{ 0.0f, 1.0f, 0.0f };
	core::Vec3 forward{ 0.0f, 0.0f, 1.0f };
	// SOURCE: notes R17-VG-lod: the render view's default vertical FOV is 70 deg.
	float fov_y = 70.0f * core::kDegToRadF;
	// STAND-IN: 16:9 until a camera sets its aspect. Settle: every caller passes its viewport's aspect.
	float aspect = 16.0f / 9.0f;
	// SOURCE: notes R17-VG-lod: GameRenderSettings.NearPlane 0.1 m and the render view's default 10000 m far plane.
	float near_plane = 0.1f;
	float far_plane = 10000.0f;
};

// SOURCE: notes R17-VG-cascades C3 and its data fields, checker-confirmed: the active camera's
// CameraData.ShadowViewDistanceScale is copied each frame, taking 1.0 without a camera.
float active_camera_shadow_scale(bool p_has_camera, float p_data_scale);
float sun_shadow_distance(const WorldShadowSettings &p_settings, float p_environment_distance, float p_near,
		float p_far, float p_camera_scale);
bool sun_cascades_built(
		const WorldShadowSettings &p_settings, bool p_outdoor_light, const core::Vec3 &p_sun_color, float p_distance);
core::Vec3 sun_shadow_direction(const core::Vec3 &p_sun_direction, float p_height_scale);
std::vector<float> sun_cascade_splits(const WorldShadowSettings &p_settings, float p_near, float p_distance);

struct SunCascade {
	float from = 0.0f;
	float to = 0.0f;
	std::array<core::Vec3, 3> axes{};
	float centre_x = 0.0f;
	float centre_y = 0.0f;
	float width = 0.0f;
	float height = 0.0f;
	float depth_near = 0.0f;
	float depth_far = 0.0f;
	TreeView view;
};

std::vector<SunCascade> sun_cascades(const WorldShadowSettings &p_settings, const ViewCamera &p_camera,
		float p_distance, const core::Vec3 &p_shadow_direction);
TreeView main_view(const ViewCamera &p_camera);
std::vector<TreeView> cull_views(const ViewCamera &p_camera, std::span<const SunCascade> p_cascades);

// SOURCE: notes R17-VG-lod and R17-VG-casters data fields and their checker: MeshLodGroup's and MeshAsset's code
// defaults, for a group or asset that omits a field.
struct MeshLod {
	std::array<float, 5> distances{ 50.0f, 100.0f, 150.0f, 200.0f, 250.0f };
	float shadow_distance = 0.0f;
	float cull_screen_area = 0.02f;
	float lod_scale = 1.0f;
	float cull_scale = 1.0f;
	uint32_t lods = 1;
	uint32_t min_lod = 0;
};

// SOURCE: notes R17-VG-lod data fields and its checker: MeshSettings' code defaults.
struct MeshSettings {
	float global_lod_scale = 1.0f;
	float shadow_distance_scale = 1.0f;
};

// SOURCE: notes R17-VG-lod L1 and its checker: the view's default reference FOV is 55 degrees.
// INFERRED: no game camera changes the reference FOV. Settle: notes R17-VG-lod Not found (other writers).
inline constexpr float kLodReferenceFov = 55.0f * core::kDegToRadF;

MeshLod read_mesh_lod(const core::EbxResolver &p_db, const core::EbxInstance &p_mesh_asset, uint32_t p_lods);
float lod_fov_factor(float p_fov_y);
float lod_metric(float p_fov_factor, const core::Vec3 &p_camera, const core::Vec3 &p_centre, float p_radius);
uint32_t lod_index(const MeshLod &p_mesh, const MeshSettings &p_settings, float p_metric);
bool shadow_distance_cut(const MeshLod &p_mesh, const MeshSettings &p_settings, float p_metric);
float screen_cull_minimum(const MeshLod &p_mesh);

struct alignas(16) ScreenCorners {
	alignas(16) float x[8]{};
	alignas(16) float y[8]{};
	alignas(16) float z[8]{};
};

struct ScreenProjection {
	core::Vec3 position;
	core::Vec3 right;
	core::Vec3 up;
	core::Vec3 forward;
	float tan_x = 0.0f;
	float tan_y = 0.0f;
};

ScreenProjection screen_projection(const ViewCamera &p_camera);

struct ScreenMeasure {
	float size = 0.0f;
	bool inside = false;
};

enum class ScreenCull : uint8_t { Keep, ShadowsOnly, Drop };

ScreenMeasure screen_measure(const ScreenProjection &p_projection, const ScreenCorners &p_corners,
		const core::Vec3 &p_centre, float p_radius);
ScreenMeasure screen_measure(const ViewCamera &p_camera, const core::level::LevelTransform &p_frame,
		const core::Vec3 &p_low, const core::Vec3 &p_high, const core::Vec3 &p_centre, float p_radius);
ScreenCull screen_cull(const ScreenMeasure &p_measure, float p_scale, float p_minimum, bool p_spot_shadow);

struct MeshLodView {
	std::array<float, 5> thresholds{};
	float shadow_cut = 0.0f;
	float screen_minimum = 0.0f;
	uint32_t lods = 1;
	uint32_t min_lod = 0;
};

MeshLodView mesh_lod_view(const MeshLod &p_mesh, const MeshSettings &p_settings);

struct InstanceView {
	uint32_t lod = 0;
	bool drawn = true;
	bool shadows_only = false;
	bool casts = true;
};

struct InstanceViewData {
	ScreenCorners corners;
	core::Vec3 centre;
	float radius = 0.0f;
	MeshLodView mesh;
	bool casts = true;
	bool screen_culled = false;
};

struct InstanceCull {
	core::level::LevelTransform frame;
	core::Vec3 low;
	core::Vec3 high;
	core::Vec3 centre;
	float radius = 0.0f;
	bool casts = true;
	bool screen_culled = false;
	ScreenCorners corners;
};

InstanceCull instance_cull(const core::level::LevelTransform &p_frame, const core::Vec3 &p_low,
		const core::Vec3 &p_high, bool p_casts, bool p_screen_culled);
void instance_views(const ScreenProjection &p_projection, float p_fov_factor, std::span<const InstanceViewData> p_instances,
		float p_screen_scale, std::span<InstanceView> r_results);
InstanceView instance_view(const ScreenProjection &p_projection, float p_fov_factor, const MeshLodView &p_mesh,
		const InstanceCull &p_instance, float p_screen_scale);
InstanceView instance_view(const ViewCamera &p_camera, float p_fov_factor, const MeshLod &p_mesh,
		const MeshSettings &p_settings, const InstanceCull &p_instance, float p_screen_scale);
}
