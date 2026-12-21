#pragma once

#include "bf3/core/ebx_db.h"
#include "bf3/core/level/level_transform.h"
#include "bf3/core/level/spot_light.h"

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

// SOURCE: notes R18-VG-shadbias data fields and its checker: ShaderShadowmapQuality Pcf2x2 0, Pcf4x4 1, Gaussian 2.
enum class ShaderShadowmapQuality : uint8_t { Pcf2x2 = 0, Pcf4x4 = 1, Gaussian = 2 };

// SOURCE: notes R18-VG-shadbias B1 and its checker: the ShaderDepthBiasGroup enum, 10 groups.
enum class ShaderDepthBiasGroup : uint8_t {
	Default = 0,
	Decal = 1,
	EmitterOcclusion = 2,
	EdgeModel = 3,
	TerrainDecal = 4,
	TerrainDecalZPass = 5,
	Shadow16Bit = 6,
	Shadow24Bit = 7,
	ZPass = 8,
	Emissive = 9,
	Count = 10,
};

enum class ShadowPass : uint8_t { SunCascade, Spot, TransparentSun };

struct DepthBiasState {
	int32_t depth_bias = 0;
	float slope_scaled = 0.0f;
	float clamp = 0.0f;
};

struct ShadowFilter {
	ShaderShadowmapQuality quality = ShaderShadowmapQuality::Pcf2x2;
	float poisson_filter_scale = 0.0f;
};

// SOURCE: notes R17-VG-cascades data fields and notes R18-VG-spotshadows and R18-VG-shadbias data fields and checkers:
// WorldRenderSettings' code defaults, as no bundle holds an instance.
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
	// SOURCE: notes R18-VG-spotshadows S1 and its checker: the spot-light shadow gate is off by default.
	bool spot_light_shadowmap_enable = false;
	uint32_t spot_light_shadowmap_resolution = 512;
	uint32_t max_spot_light_shadow_count = 4;
	uint8_t spot_light_shadomap_level = 2;
	// SOURCE: notes R18-VG-spotshadows data fields: ShadowViewportScale 1.0; SpotLightNearPlane 0.1,
	// ShadowMinScreenArea 0 and ShadowmapMinScreenArea 0.025 had no reader found.
	float spot_light_near_plane = 0.1f;
	float shadow_min_screen_area = 0.0f;
	float shadowmap_min_screen_area = 0.025f;
	float shadow_viewport_scale = 1.0f;
	// SOURCE: notes R18-VG-shadbias data fields: lookup qualities, Poisson scales 3.0, spot 16-bit switch on.
	ShaderShadowmapQuality shadowmap_quality = ShaderShadowmapQuality::Pcf2x2;
	ShaderShadowmapQuality spot_light_shadowmap_quality = ShaderShadowmapQuality::Pcf4x4;
	float shadowmap_poisson_filter_scale = 3.0f;
	float spot_light_shadowmap_poisson_filter_scale = 3.0f;
	bool dx_spot_light_shadowmap_16bit_enable = true;
	// SOURCE: notes R18-VG-spotshadows S3 and its checker: LightLodFadeArea 0.01, LightLodRadiusFactor 1.0.
	float light_lod_fade_area = 0.01f;
	float light_lod_radius_factor = 1.0f;
	float cull_screen_area_scale = 1.0f;
};

// SOURCE: notes R18-VG-shadbias B1 and its checker: DepthBias (int) and SlopeScaledDepthBias (float) tables, clamp 0.
DepthBiasState depth_bias_group(ShaderDepthBiasGroup p_group);
// SOURCE: notes R18-VG-shadbias B2 and its checker: sun uses group 6 with DxShadowmap16BitEnable on else 7, spot
// uses 6 with DxSpotLightShadowmap16BitEnable on else 7, and the transparent shadow pass uses group 0.
ShaderDepthBiasGroup shadow_bias_group(const WorldShadowSettings &p_settings, ShadowPass p_pass);
DepthBiasState shadow_depth_bias(const WorldShadowSettings &p_settings, ShadowPass p_pass);
// INFERRED: standard D3D11 rasterizer bias DepthBias x r + SlopeScaled x max depth slope, no clamp; r is the
// bound depth format's smallest increment. Settle: the exact DXGI depth formats (notes R18-VG-shadbias Not found).
float rasterizer_depth_offset(const DepthBiasState &p_bias, float p_depth_increment, float p_max_depth_slope);
// SOURCE: notes R18-VG-shadbias B4 and data fields: defaults sun Pcf2x2, spot Pcf4x4, both Poisson scales 3.0.
ShadowFilter sun_shadow_filter(const WorldShadowSettings &p_settings);
ShadowFilter spot_shadow_filter(const WorldShadowSettings &p_settings);
// INFERRED: Godot soft shadow levels 2 SOFT_LOW, 3 SOFT_MEDIUM and 5 SOFT_ULTRA proxy Pcf2x2, Pcf4x4, Gaussian.
// Settle: Godot's tap counts per level and the read lookup taps (notes R18-VG-shadbias Not found).
int godot_soft_shadow_filter_quality(ShaderShadowmapQuality p_quality);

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

// SOURCE: notes R18-VG-spotshadows S2 to S4 and its checker: one spotLightShadow view per selected light; the cast
// flag is copied from the entity property and cut for a Cone or Frustum above 150 deg.
struct SpotShadowLight {
	core::Vec3 position;
	float radius = 0.0f;
	core::level::SpotLightShape shape = core::level::SpotLightShape::Cone;
	float cone_outer_deg = 0.0f;
	float frustum_fov_deg = 0.0f;
	float frustum_aspect = 1.0f;
	float ortho_width = 0.0f;
	float ortho_height = 0.0f;
	bool cast_shadows = false;
	uint8_t cast_shadows_min_level = 0;
	bool specular = false;
	bool visible = true;
	// STAND-IN: the near-volume flag bit's test is not in the note, so callers leave it false. Settle: notes S3.
	bool near_volume = false;
};

struct SpotShadowProjection {
	bool orthographic = false;
	float fov_y_rad = 0.0f;
	float aspect = 1.0f;
	float width = 0.0f;
	float height = 0.0f;
	float near_plane = 0.0f;
	float far_plane = 0.0f;
};

struct SpotShadowView {
	uint32_t light = 0;
	uint32_t slot = 0;
	uint32_t flag_byte = 0;
	float metric = 0.0f;
	SpotShadowProjection projection;
};

// SOURCE: notes R18-VG-spotshadows S4 and its checker: casting near 0.2 m, far max(Radius, 0.21 m); FOV clamp
// [0.0002, 3.1414928] rad.
inline constexpr float kSpotShadowCastNear = 0.2f;
inline constexpr float kSpotShadowCastFarFloor = 0.21f;
inline constexpr float kSpotShadowFovMin = 0.0002f;
inline constexpr float kSpotShadowFovMax = 3.1414928f;
// SOURCE: notes R18-VG-spotshadows S2, S4 and its checker: the 150 deg cast cut and the 120 deg cone fallback.
inline constexpr float kSpotShadowCastAngleCutDeg = 150.0f;
inline constexpr float kSpotShadowConeOrthoMinDeg = 120.0f;
// SOURCE: notes R18-VG-spotshadows S3 and S5 and its checker: 1024 light records, at most 16 map slots.
inline constexpr uint32_t kMaxSpotLightCullRecords = 1024;
inline constexpr uint32_t kMaxSpotLightShadowSlots = 16;

// SOURCE: notes R18-VG-spotshadows S2 and its checker: strict > 150 deg clears the cast flag for Cone and Frustum.
bool spot_light_cast_cut(core::level::SpotLightShape p_shape, float p_cone_outer_deg, float p_frustum_fov_deg);
// SOURCE: notes R18-VG-spotshadows S3 and its checker: flag byte bit 4 non-cone, bit 3 shadow, bit 2 near volume,
// bit 0 specular.
uint32_t spot_light_flag_byte(const WorldShadowSettings &p_settings, const SpotShadowLight &p_light, bool p_casts);
// SOURCE: notes R18-VG-spotshadows S3 and its checker: ((Radius x LightLodRadiusFactor + (1 - LightLodRadiusFactor))
// x 1 / (2 tan(FOV / 2))) / (distance + 0.001).

// INFERRED: distance is the camera-to-light-centre distance. Settle: the light-cull job's distance operand (S3).
float spot_light_screen_metric(float p_radius, float p_distance, float p_lod_radius_factor, float p_vertical_fov_rad);
// SOURCE: notes R18-VG-spotshadows S4 and its checker: Cone perspective ConeOuterAngle aspect 1, an orthographic
// square 2 x Radius x sin(angle / 2) at 120 deg or more when the cast flag is clear, Frustum Fov/aspect, extents.
SpotShadowProjection spot_shadow_projection(core::level::SpotLightShape p_shape, bool p_cast_flag, float p_cone_outer_deg,
		float p_frustum_fov_deg, float p_frustum_aspect, float p_ortho_width, float p_ortho_height, float p_radius);
// SOURCE: notes R18-VG-spotshadows S1 and S5 and its checker: zero slots while the switch is off, else the count
// clamped to 16; depth format code 0x18 with the 16-bit switch on else 0x19 (DXGI identity not read).
uint32_t spot_shadow_slot_count(const WorldShadowSettings &p_settings);
uint8_t spot_shadow_depth_format(const WorldShadowSettings &p_settings);
// SOURCE: notes R18-VG-spotshadows S1, S3 and S4: visible in-frustum spots over LightLodFadeArea are sorted by flag
// byte then metric, and the shadow bit of at most the slot count keep one view per light.

// INFERRED: the map slot is the light's order among the kept spot views. Settle: notes R18-VG-spotshadows S4/S5.
std::vector<SpotShadowView> select_spot_shadows(const WorldShadowSettings &p_settings, const ViewCamera &p_camera,
		std::span<const SpotShadowLight> p_lights);
// SOURCE: notes R18-VG-spotshadows S1 to S3: a light casts only with the switch on, its cast flag set and uncut,
// and CastShadowsMinLevel at or below SpotLightShadomapLevel.
bool spot_light_shadow_eligible(const WorldShadowSettings &p_settings, const core::level::SpotLight &p_light);

struct ShadowViewport {
	int32_t x = 0;
	int32_t y = 0;
	int32_t width = 0;
	int32_t height = 0;
};

// SOURCE: notes R18-VG-spotshadows S5 and its checker: centred rounded viewport; scissor shifted +1 and shrunk 2 px.
ShadowViewport shadow_viewport(uint32_t p_width, uint32_t p_height, float p_scale, bool p_scissor);

// SOURCE: notes R18-VG-shadcull R1, R2 and its checker: a two-sided solution culls none; else back when state bit 0
// flipped by the mirror bit of value 4 is set, front when clear; state bit 1 selects wireframe.
enum class RasterizerCullMode : uint8_t { None, Front, Back };
RasterizerCullMode rasterizer_cull_mode(bool p_solution_two_sided, uint32_t p_state_word);
bool rasterizer_wireframe(uint32_t p_state_word);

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

// SOURCE: notes R20-VG-trees C1 and its checker: a client tree copies its main mesh's runtime bounds block as two
// vec4s (min xyz, max xyz; lane 3 ignored) once at construction; breaks, poses, LOD and the shadow mesh keep it.
struct TreeLocalBox {
	std::array<float, 8> lanes{};
	static TreeLocalBox from_bounds(const core::Vec3 &p_low, const core::Vec3 &p_high);
	core::Vec3 low() const;
	core::Vec3 high() const;
};

struct TreeSphere {
	core::Vec3 centre;
	float radius = 0.0f;
};

// SOURCE: notes R20-VG-trees checker C4: the generic frustum and camera-inside sphere is the world AABB of the
// transformed local box: centre half the world min plus max, radius half its diagonal.
TreeSphere tree_cull_sphere(const core::level::LevelTransform &p_frame, const TreeLocalBox &p_box);
// SOURCE: notes R20-VG-trees C3 and its checker: the draw-record LOD and shadow sphere is placement x local box
// midpoint with radius half the local diagonal times the longest placement row length.
TreeSphere tree_draw_sphere(const core::level::LevelTransform &p_frame, const TreeLocalBox &p_box);

// SOURCE: notes R20-VG-trees S7 and its checker: VegetationSystemSettings code defaults (ShadowMeshEnable and
// UseShadowLodOffset on, ForceShadowLod -1) and per-tree VegetationTreeEntityData.ShadowLODOffset.
struct TreeShadowLodSettings {
	int32_t shadow_lod_offset = 0;
	bool shadow_mesh_enable = true;
	bool use_shadow_lod_offset = true;
	int32_t force_shadow_lod = -1;
};

enum class TreeLodViewKind : uint8_t { Main, Shadow, Reflection };

struct TreeLodPick {
	uint32_t base = 0;
	uint32_t lod = 0;
	bool drawn = true;
};

// SOURCE: notes R20-VG-trees S1 to S6 and checker: main keeps the base LOD; shadow views cut, swap mesh, wrap-add
// the offset mod 256, clamp, force the low byte and floor at minLod; reflection views pick the last main LOD.
TreeLodPick tree_lod_pick(const MeshLod &p_main, const MeshLod *p_shadow_mesh, const MeshSettings &p_settings,
		const TreeShadowLodSettings &p_tree, TreeLodViewKind p_view, float p_metric);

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
uint32_t lod_index(const MeshLodView &p_mesh, float p_metric);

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
	// SOURCE: notes R20-VG-trees checker C4: optional tree draw sphere for the LOD metric and shadow cut.
	bool has_draw_sphere = false;
	core::Vec3 draw_centre;
	float draw_radius = 0.0f;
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
	// SOURCE: notes R20-VG-trees checker C4: optional tree draw sphere for the LOD metric and shadow cut.
	bool has_draw_sphere = false;
	core::Vec3 draw_centre;
	float draw_radius = 0.0f;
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
