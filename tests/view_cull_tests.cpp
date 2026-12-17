#include <doctest/doctest.h>

#include "bf3/render/view_cull.h"

#include <cmath>
#include <limits>
#include <vector>

using bf3::core::Vec3;
using namespace bf3::render;

namespace {

ViewCamera camera_at(float p_fov_degrees, float p_near) {
	ViewCamera c;
	c.fov_y = p_fov_degrees * bf3::core::kDegToRadF;
	c.aspect = 16.0f / 9.0f;
	c.near_plane = p_near;
	c.far_plane = 5000.0f;
	return c;
}

bool near_value(float p_a, float p_b, float p_tolerance) {
	return std::fabs(p_a - p_b) <= p_tolerance;
}

}

TEST_SUITE("render-cull-unit") {
	// SOURCE: notes R17-VG-cascades C3, TV1, TV3, TV4, TV5 and TV8.
	TEST_CASE("render.cull.unit: the sun-shadow distance is max(environment, min(100 m, far - near)) times the "
			  "camera's scale") {
		const WorldShadowSettings s;
		CHECK(sun_shadow_distance(s, 100.0f, 0.1f, 5000.0f, 1.0f) == doctest::Approx(100.0f));
		CHECK(sun_shadow_distance(s, 100.0f, 1.0f, 5000.0f, 1.5f) == doctest::Approx(150.0f));
		CHECK(sun_shadow_distance(s, 35.0f, 0.1f, 5000.0f, 1.0f) == doctest::Approx(100.0f));
		CHECK(sun_shadow_distance(s, 400.0f, 0.1f, 5000.0f, 1.0f) == doctest::Approx(400.0f));
		CHECK(sun_shadow_distance(s, 400.0f, 0.1f, 5000.0f, 1.5f) == doctest::Approx(600.0f));
		CHECK(sun_shadow_distance(s, 0.0f, 0.1f, 5000.0f, 1.0f) == doctest::Approx(100.0f));
		CHECK(sun_shadow_distance(s, -1.0f, 0.1f, 5000.0f, 1.0f) == doctest::Approx(100.0f));
		CHECK(sun_shadow_distance(s, -1.0f, 0.1f, 60.1f, 1.0f) == doctest::Approx(60.0f));
		WorldShadowSettings forced;
		forced.view_distance = -40.0f;
		CHECK(sun_shadow_distance(forced, 400.0f, 0.1f, 5000.0f, 1.5f) == doctest::Approx(40.0f));
		WorldShadowSettings unscaled;
		unscaled.view_distance_scale_enable = false;
		CHECK(sun_shadow_distance(unscaled, 100.0f, 0.1f, 5000.0f, 1.5f) == doctest::Approx(100.0f));
	}

	// SOURCE: notes R17-VG-cascades C3 and its data fields, checker-confirmed: the active camera's
	// CameraData.ShadowViewDistanceScale is copied each frame, 1.0 without a camera.
	TEST_CASE("render.cull.unit: the active camera shadow scale comes from CameraData and is 1.0 without a camera") {
		CHECK(active_camera_shadow_scale(false, 1.5f) == doctest::Approx(1.0f));
		CHECK(active_camera_shadow_scale(true, 1.5f) == doctest::Approx(1.5f));
		CHECK(active_camera_shadow_scale(true, 1.0f) == doctest::Approx(1.0f));
		CHECK(active_camera_shadow_scale(true, std::numeric_limits<float>::quiet_NaN()) == doctest::Approx(1.0f));
		const WorldShadowSettings s;
		CHECK(sun_shadow_distance(s, 100.0f, 1.0f, 5000.0f, active_camera_shadow_scale(true, 1.5f)) ==
				doctest::Approx(150.0f));
		CHECK(sun_shadow_distance(s, 100.0f, 1.0f, 5000.0f, active_camera_shadow_scale(false, 1.5f)) ==
				doctest::Approx(100.0f));
	}

	// SOURCE: notes R17-VG-cascades C1 with its checker's correction (the sun colour, not the direction, is tested).
	TEST_CASE("render.cull.unit: sun cascades need shadow maps, the outdoor light, a sun that is not black and d over "
			  "0.2 m") {
		const WorldShadowSettings s;
		CHECK(sun_cascades_built(s, true, Vec3{ 4.1f, 4.0f, 3.8f }, 100.0f));
		CHECK_FALSE(sun_cascades_built(s, true, Vec3{ 0.0f, 0.0f, 0.0f }, 100.0f));
		CHECK_FALSE(sun_cascades_built(s, true, Vec3{ -5.0f, 0.005f, 0.005f }, 100.0f));
		CHECK(sun_cascades_built(s, true, Vec3{ -5.0f, 0.01f, 0.0f }, 100.0f));
		CHECK_FALSE(sun_cascades_built(s, false, Vec3{ 4.1f, 4.0f, 3.8f }, 100.0f));
		CHECK_FALSE(sun_cascades_built(s, true, Vec3{ 4.1f, 4.0f, 3.8f }, 0.2f));
		CHECK(sun_cascades_built(s, true, Vec3{ 4.1f, 4.0f, 3.8f }, 0.21f));
		WorldShadowSettings off;
		off.shadowmaps_enable = false;
		CHECK_FALSE(sun_cascades_built(off, true, Vec3{ 4.1f, 4.0f, 3.8f }, 100.0f));
	}

	// SOURCE: notes R17-VG-cascades C5, TV1, TV2, TV3 and TV5 and its checker.
	TEST_CASE("render.cull.unit: three cascades split the view between the near plane and d at weight 0.8") {
		const WorldShadowSettings s;
		const std::vector<float> tv1 = sun_cascade_splits(s, 0.1f, 100.0f);
		REQUIRE(tv1.size() == 4);
		CHECK(tv1[0] == doctest::Approx(0.1f));
		CHECK(near_value(tv1[1], 7.48f, 0.005f));
		CHECK(near_value(tv1[2], 21.34f, 0.005f));
		CHECK(tv1[3] == doctest::Approx(100.0f));
		const std::vector<float> tv2 = sun_cascade_splits(s, 0.05f, 100.0f);
		CHECK(near_value(tv2[1], 7.18f, 0.005f));
		CHECK(near_value(tv2[2], 19.69f, 0.005f));
		const std::vector<float> tv3 = sun_cascade_splits(s, 1.0f, 150.0f);
		CHECK(near_value(tv3[1], 14.38f, 0.01f));
		CHECK(near_value(tv3[2], 42.65f, 0.01f));
		const std::vector<float> tv5 = sun_cascade_splits(s, 0.1f, 400.0f);
		CHECK(near_value(tv5[1], 27.95f, 0.01f));
		CHECK(near_value(tv5[2], 73.50f, 0.01f));
		WorldShadowSettings scaled;
		scaled.first_slice_scale = 0.5f;
		CHECK(near_value(sun_cascade_splits(scaled, 0.1f, 100.0f)[1], 3.74f, 0.005f));
	}

	// SOURCE: notes R17-VG-cascades C2 and TV7: MP_007's 24 degree sun at SunShadowHeightScale 0.323 casts as if at
	// 54.0 degrees.
	TEST_CASE("render.cull.unit: the shadow direction steepens the sun by SunShadowHeightScale") {
		const float el = 24.0f * bf3::core::kDegToRadF;
		const Vec3 sun{ std::cos(el), -std::sin(el), 0.0f };
		const Vec3 shadow = sun_shadow_direction(sun, 0.323f);
		const float elevation = std::atan2(-shadow.y, std::hypot(shadow.x, shadow.z)) / bf3::core::kDegToRadF;
		CHECK(near_value(elevation, 54.0f, 0.05f));
		CHECK(near_value(bf3::core::vec::length(shadow), 1.0f, 1e-5f));
		const Vec3 same = sun_shadow_direction(sun, 1.0f);
		CHECK(near_value(same.y, sun.y, 1e-5f));
	}

	// SOURCE: notes R17-VG-cascades C6 and TV6 (conditional on the corner pair) and its checker.
	TEST_CASE("render.cull.unit: each cascade box covers its slice, keeps its size as the camera turns, snaps to "
			  "texels and reaches 150 m toward the sun") {
		const WorldShadowSettings s;
		ViewCamera cam = camera_at(70.0f, 0.1f);
		const Vec3 shadow = sun_shadow_direction(Vec3{ 0.6f, -0.5f, 0.2f }, 0.323f);
		const std::vector<SunCascade> cascades = sun_cascades(s, cam, 100.0f, shadow);
		REQUIRE(cascades.size() == 3);
		CHECK(cascades[0].from == doctest::Approx(0.001f));
		CHECK(near_value(cascades[0].to, 7.48f, 0.005f));
		CHECK(near_value(cascades[2].from, 21.34f, 0.005f));
		CHECK(cascades[2].to == doctest::Approx(100.0f));
		CHECK(near_value(cascades[2].width, 285.6f, 0.1f));
		CHECK(cascades[2].width == cascades[2].height);
		for (const SunCascade &c : cascades) {
			const float texel = c.width / float(s.resolution);
			CHECK(near_value(std::remainder(c.centre_x, texel), 0.0f, texel * 1e-3f));
			CHECK(near_value(std::remainder(c.centre_y, texel), 0.0f, texel * 1e-3f));
			const float half_height = std::tan(0.5f * cam.fov_y) * c.to;
			const Vec3 far_corner{ half_height * cam.aspect, half_height, c.to };
			CHECK(tree_view_sees(c.view, far_corner, texel));
			CHECK(tree_view_sees(
					c.view, bf3::core::vec::sub(far_corner, bf3::core::vec::scale(shadow, 140.0f)), texel));
		}
		const SunCascade &last = cascades[2];
		const Vec3 centre = bf3::core::vec::add(bf3::core::vec::add(bf3::core::vec::scale(last.axes[0], last.centre_x),
														bf3::core::vec::scale(last.axes[1], last.centre_y)),
				bf3::core::vec::scale(last.axes[2], last.depth_near));
		CHECK(tree_view_sees(last.view, bf3::core::vec::add(centre, bf3::core::vec::scale(shadow, 1.0f)), 0.0f));
		CHECK_FALSE(tree_view_sees(last.view, bf3::core::vec::sub(centre, bf3::core::vec::scale(shadow, 1.0f)), 0.0f));
		CHECK_FALSE(tree_view_sees(last.view, Vec3{ 0.0f, 0.0f, 600.0f }, 1.0f));
		CHECK(last.view.shadow);

		cam.forward = Vec3{ std::sin(0.7f), 0.0f, std::cos(0.7f) };
		cam.right = Vec3{ std::cos(0.7f), 0.0f, -std::sin(0.7f) };
		const std::vector<SunCascade> turned = sun_cascades(s, cam, 100.0f, shadow);
		for (size_t k = 0; k < 3; ++k) {
			CHECK(near_value(turned[k].width, cascades[k].width, 1e-3f));
		}
	}

	// SOURCE: notes R15-VG-cull R2, R3 a and K12, and notes R17-VG-casters S5: the views are the main view and the
	// three sun cascades, with no spot-light shadow view by default.
	TEST_CASE("render.cull.unit: the cull views are the main frustum and one shadow view per sun cascade") {
		const WorldShadowSettings s;
		CHECK_FALSE(s.spot_light_shadowmap_enable);
		const ViewCamera cam = camera_at(70.0f, 0.1f);
		const TreeView main = main_view(cam);
		CHECK_FALSE(main.shadow);
		CHECK(tree_view_sees(main, Vec3{ 0.0f, 0.0f, 50.0f }, 0.0f));
		CHECK_FALSE(tree_view_sees(main, Vec3{ 0.0f, 0.0f, -50.0f }, 1.0f));
		CHECK_FALSE(tree_view_sees(main, Vec3{ 0.0f, 0.0f, 5002.0f }, 1.0f));
		CHECK(tree_view_sees(main, Vec3{ 0.0f, 0.0f, 5000.5f }, 1.0f));
		const float edge = std::tan(0.5f * cam.fov_y) * cam.aspect * 50.0f;
		CHECK(tree_view_sees(main, Vec3{ edge + 0.5f, 0.0f, 50.0f }, 1.0f));
		CHECK_FALSE(tree_view_sees(main, Vec3{ edge + 2.0f, 0.0f, 50.0f }, 1.0f));
		CHECK_FALSE(tree_view_sees(main, Vec3{ 0.0f, std::tan(0.5f * cam.fov_y) * 50.0f + 2.0f, 50.0f }, 1.0f));
		const std::vector<SunCascade> cascades =
				sun_cascades(s, cam, 100.0f, sun_shadow_direction(Vec3{ 0.6f, -0.5f, 0.2f }, 0.323f));
		const std::vector<TreeView> views = cull_views(cam, cascades);
		REQUIRE(views.size() == 4);
		CHECK_FALSE(views[0].shadow);
		CHECK(views[1].shadow);
		CHECK(views[2].shadow);
		CHECK(views[3].shadow);
		CHECK(cull_views(cam, {}).size() == 1);
	}

	// SOURCE: notes R17-VG-lod L1, L4, TV1 to TV5 and its checker (beech 20/40/70/110/170, radius 12 m, 6 LODs; prop
	// in world 10/30/65/100/140, radius 1 m, 3 LODs).
	TEST_CASE("render.cull.unit: the LOD is the first MeshLodGroup distance above k x (distance - radius), else the "
			  "last") {
		CHECK(lod_fov_factor(55.0f * bf3::core::kDegToRadF) == doctest::Approx(1.0f));
		CHECK(near_value(lod_fov_factor(70.0f * bf3::core::kDegToRadF), 1.3451f, 1e-4f));
		CHECK(near_value(lod_fov_factor(90.0f * bf3::core::kDegToRadF), 1.9210f, 1e-4f));
		CHECK(near_value(lod_fov_factor(20.0f * bf3::core::kDegToRadF), 0.3387f, 1e-4f));
		MeshLod beech;
		beech.distances = { 20.0f, 40.0f, 70.0f, 110.0f, 170.0f };
		beech.lods = 6;
		const MeshSettings settings;
		const auto pick = [&](const MeshLod &p_mesh, float p_fov, float p_centre, float p_radius) {
			const float k = lod_fov_factor(p_fov * bf3::core::kDegToRadF);
			return lod_index(p_mesh, settings, lod_metric(k, Vec3{}, Vec3{ 0.0f, 0.0f, p_centre }, p_radius));
		};
		CHECK(pick(beech, 55.0f, 30.0f, 12.0f) == 0);
		CHECK(pick(beech, 55.0f, 50.0f, 12.0f) == 1);
		CHECK(pick(beech, 55.0f, 100.0f, 12.0f) == 3);
		CHECK(pick(beech, 55.0f, 200.0f, 12.0f) == 5);
		CHECK(pick(beech, 70.0f, 30.0f, 12.0f) == 1);
		CHECK(pick(beech, 70.0f, 50.0f, 12.0f) == 2);
		CHECK(pick(beech, 70.0f, 100.0f, 12.0f) == 4);
		CHECK(pick(beech, 70.0f, 140.0f, 12.0f) == 5);
		CHECK(pick(beech, 90.0f, 30.0f, 12.0f) == 1);
		CHECK(pick(beech, 20.0f, 200.0f, 12.0f) == 2);
		CHECK(pick(beech, 70.0f, 5.0f, 12.0f) == 0);
		MeshLod prop;
		prop.distances = { 10.0f, 30.0f, 65.0f, 100.0f, 140.0f };
		prop.lods = 3;
		CHECK(pick(prop, 70.0f, 9.0f, 1.0f) == 1);
		CHECK(pick(prop, 70.0f, 30.0f, 1.0f) == 2);
		CHECK(pick(prop, 70.0f, 500.0f, 1.0f) == 2);
		MeshLod single = prop;
		single.lods = 1;
		CHECK(pick(single, 70.0f, 500.0f, 1.0f) == 0);
		MeshLod floored = beech;
		floored.min_lod = 2;
		CHECK(pick(floored, 55.0f, 30.0f, 12.0f) == 2);
		MeshLod five = beech;
		five.lods = 5;
		CHECK(pick(five, 55.0f, 150.0f, 12.0f) == 4);
		CHECK(pick(five, 55.0f, 300.0f, 12.0f) == 4);
	}

	// SOURCE: notes R17-VG-casters S3 and TV1: the 80 m shadow beech at FOV 70 leaves the cascades at 100 m and casts
	// at 70 m; ShadowDistance 0 never cuts.
	TEST_CASE("render.cull.unit: a mesh leaves the shadow views past ShadowDistance x ShadowDistanceScale") {
		MeshLod beech;
		beech.shadow_distance = 80.0f;
		const MeshSettings settings;
		const float k = lod_fov_factor(70.0f * bf3::core::kDegToRadF);
		const float at100 = lod_metric(k, Vec3{}, Vec3{ 0.0f, 0.0f, 100.0f }, 12.0f);
		const float at70 = lod_metric(k, Vec3{}, Vec3{ 0.0f, 0.0f, 70.0f }, 12.0f);
		CHECK(near_value(at100, 118.4f, 0.05f));
		CHECK(near_value(at70, 78.0f, 0.05f));
		CHECK(shadow_distance_cut(beech, settings, at100));
		CHECK_FALSE(shadow_distance_cut(beech, settings, at70));
		CHECK(shadow_distance_cut(beech, settings, lod_metric(1.0f, Vec3{}, Vec3{ 0.0f, 0.0f, 100.0f }, 12.0f)));
		MeshLod world;
		CHECK_FALSE(shadow_distance_cut(world, settings, 5000.0f));
	}

	// SOURCE: notes R17-VG-screencull Q1 to Q4, TV1, TV4 and TV6 and its checker.
	TEST_CASE("render.cull.unit: a box under its CullScreenArea / CullScale on screen leaves every view, and one "
			  "crossing the edge keeps only its shadow views") {
		const ViewCamera cam = camera_at(70.0f, 0.1f);
		MeshLod crate;
		CHECK(screen_cull_minimum(crate) == doctest::Approx(0.02f));
		const Vec3 low{ -0.001f, -1.0f, -0.001f }, high{ 0.001f, 1.0f, 0.001f };
		const auto at = [&](float p_x, float p_z) {
			bf3::core::level::LevelTransform frame;
			frame.trans = Vec3{ p_x, 0.0f, p_z };
			return screen_measure(cam, frame, low, high, frame.trans, 1.0f);
		};
		const ScreenMeasure kept = at(0.0f, 71.0f);
		CHECK(kept.inside);
		CHECK(screen_cull(kept, 1.0f, screen_cull_minimum(crate), false) == ScreenCull::Keep);
		const ScreenMeasure small = at(0.0f, 72.0f);
		CHECK(small.size < 0.02f);
		CHECK(screen_cull(small, 1.0f, screen_cull_minimum(crate), false) == ScreenCull::Drop);
		CHECK(screen_cull(small, 1.0f, screen_cull_minimum(crate), true) == ScreenCull::ShadowsOnly);
		const float edge = std::tan(0.5f * cam.fov_y) * cam.aspect * 80.0f;
		const ScreenMeasure crossing = at(edge, 80.0f);
		CHECK_FALSE(crossing.inside);
		CHECK(screen_cull(crossing, 1.0f, screen_cull_minimum(crate), false) == ScreenCull::ShadowsOnly);
		const ScreenMeasure close = at(0.0f, 0.5f);
		CHECK(close.size == 1.0f);
		CHECK(screen_cull(close, 1.0f, screen_cull_minimum(crate), false) == ScreenCull::Keep);

		MeshLod hmmwv;
		hmmwv.cull_screen_area = 0.01f;
		const Vec3 side_low{ -2.5f, -0.001f, -0.001f }, side_high{ 2.5f, 0.001f, 0.001f };
		const auto side = [&](float p_z) {
			bf3::core::level::LevelTransform frame;
			frame.trans = Vec3{ 0.0f, 0.0f, p_z };
			return screen_cull(screen_measure(cam, frame, side_low, side_high, frame.trans, 2.5f), 1.0f,
					screen_cull_minimum(hmmwv), false);
		};
		CHECK(side(200.0f) == ScreenCull::Keep);
		CHECK(side(201.5f) == ScreenCull::Drop);
		MeshLod halved = crate;
		halved.cull_scale = 2.0f;
		CHECK(screen_cull_minimum(halved) == doctest::Approx(0.01f));
	}

	// SOURCE: notes R17-VG-lod TV5, notes R17-VG-screencull TV1 and its checker (group members report no mesh), and
	// notes R17-VG-casters TV1.
	TEST_CASE("render.cull.unit: an instance draws the LOD its sphere's metric picks, leaves the shadow views past its "
			  "ShadowDistance and, unless a group member, every view when small on screen") {
		const ViewCamera cam = camera_at(70.0f, 0.1f);
		const float k = lod_fov_factor(cam.fov_y);
		const MeshSettings settings;
		MeshLod prop;
		prop.distances = { 10.0f, 30.0f, 65.0f, 100.0f, 140.0f };
		prop.lods = 3;
		const Vec3 low{ -0.001f, -1.0f, -0.001f }, high{ 0.001f, 1.0f, 0.001f };
		const auto at = [&](float p_z, bool p_standalone) {
			bf3::core::level::LevelTransform frame;
			frame.trans = Vec3{ 0.0f, 0.0f, p_z };
			return instance_view(cam, k, prop, settings, instance_cull(frame, low, high, true, p_standalone), 1.0f);
		};
		const InstanceCull sphere = instance_cull(bf3::core::level::LevelTransform{}, low, high, true, true);
		CHECK(near_value(sphere.radius, 1.0f, 1e-3f));
		CHECK(at(9.0f, true).lod == 1);
		CHECK(at(30.0f, true).lod == 2);
		CHECK(at(71.0f, true).drawn);
		CHECK_FALSE(at(72.0f, true).drawn);
		CHECK(at(72.0f, false).drawn);
		CHECK(at(72.0f, false).lod == 2);
		MeshLod beech;
		beech.distances = { 20.0f, 40.0f, 70.0f, 110.0f, 170.0f };
		beech.shadow_distance = 80.0f;
		beech.cull_screen_area = 0.03f;
		beech.lods = 6;
		const float a = 12.0f / std::sqrt(3.0f);
		const auto tree = [&](float p_z) {
			bf3::core::level::LevelTransform frame;
			frame.trans = Vec3{ 0.0f, 0.0f, p_z };
			return instance_view(cam, k, beech, settings,
					instance_cull(frame, Vec3{ -a, -a, -a }, Vec3{ a, a, a }, true, true), 1.0f);
		};
		CHECK(tree(70.0f).casts);
		CHECK_FALSE(tree(100.0f).casts);
		CHECK(tree(100.0f).drawn);
		CHECK(tree(100.0f).lod == 4);
		bf3::core::level::LevelTransform shy;
		shy.trans = Vec3{ 0.0f, 0.0f, 20.0f };
		CHECK_FALSE(instance_view(
				cam, k, beech, settings, instance_cull(shy, Vec3{ -a, -a, -a }, Vec3{ a, a, a }, false, true), 1.0f)
						.casts);
		const float edge = std::tan(0.5f * cam.fov_y) * cam.aspect * 80.0f;
		bf3::core::level::LevelTransform crossing;
		crossing.trans = Vec3{ edge, 0.0f, 80.0f };
		const InstanceView only =
				instance_view(cam, k, prop, settings, instance_cull(crossing, low, high, true, true), 1.0f);
		CHECK(only.shadows_only);
		CHECK(only.drawn);
		const InstanceView none =
				instance_view(cam, k, prop, settings, instance_cull(crossing, low, high, false, true), 1.0f);
		CHECK(none.shadows_only);
		CHECK_FALSE(none.drawn);
	}

	// SOURCE: notes R17-VG-lod L1 to L4, R17-VG-casters S3 and R17-VG-screencull Q1 to Q4: the cached projection and
	// per-mesh view constants pick the same LOD, shadow cut and screen cull as the per-call reference path.
	TEST_CASE("render.cull.unit: the projected screen measure and the cached mesh view pick the reference path's "
			  "LOD, shadow cut and screen cull") {
		ViewCamera cam = camera_at(65.0f, 0.1f);
		const float yaw = 0.35f, pitch = -0.12f;
		cam.position = Vec3{ 12.0f, 4.0f, -7.0f };
		cam.forward = Vec3{ std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch) };
		cam.right = Vec3{ std::cos(yaw), 0.0f, -std::sin(yaw) };
		cam.up = bf3::core::vec::cross(cam.forward, cam.right);
		cam.aspect = 1.6f;
		const ScreenProjection projection = screen_projection(cam);
		CHECK(near_value(projection.tan_y, std::tan(0.5f * cam.fov_y), 1e-6f));
		CHECK(near_value(projection.tan_x, projection.tan_y * cam.aspect, 1e-6f));
		MeshLod prop;
		prop.distances = { 10.0f, 30.0f, 65.0f, 100.0f, 140.0f };
		prop.lods = 3;
		prop.shadow_distance = 55.0f;
		prop.lod_scale = 1.2f;
		prop.cull_scale = 1.5f;
		const MeshSettings settings;
		const MeshLodView cached = mesh_lod_view(prop, settings);
		CHECK(cached.lods == 3);
		CHECK(cached.thresholds[0] == doctest::Approx(12.0f));
		CHECK(cached.thresholds[2] == doctest::Approx(78.0f));
		CHECK(cached.shadow_cut == doctest::Approx(55.0f));
		CHECK(cached.screen_minimum == doctest::Approx(screen_cull_minimum(prop)));
		bf3::core::level::LevelTransform frame;
		const float turn = 0.4f;
		frame.right = Vec3{ std::cos(turn), 0.0f, -std::sin(turn) };
		frame.forward = Vec3{ std::sin(turn), 0.0f, std::cos(turn) };
		frame.scale = 1.0f;
		const Vec3 low{ -0.2f, -1.2f, -0.1f }, high{ 0.2f, 1.2f, 0.1f };
		const float k = lod_fov_factor(cam.fov_y);
		for (const float z : { 4.0f, 15.0f, 60.0f, 72.0f, 120.0f, 260.0f }) {
			frame.trans = Vec3{ 1.0f, 0.5f, z };
			const InstanceCull cull = instance_cull(frame, low, high, true, true);
			const ScreenMeasure direct = screen_measure(cam, frame, low, high, cull.centre, cull.radius);
			const ScreenMeasure projected = screen_measure(projection, cull.corners, cull.centre, cull.radius);
			CHECK(projected.size == direct.size);
			CHECK(projected.inside == direct.inside);
			const InstanceView ref = instance_view(cam, k, prop, settings, cull, 1.0f);
			const InstanceView fast = instance_view(projection, k, cached, cull, 1.0f);
			CHECK(fast.lod == ref.lod);
			CHECK(fast.drawn == ref.drawn);
			CHECK(fast.shadows_only == ref.shadows_only);
			CHECK(fast.casts == ref.casts);
			InstanceViewData data;
			data.corners = cull.corners;
			data.centre = cull.centre;
			data.radius = cull.radius;
			data.mesh = cached;
			data.casts = cull.casts;
			data.screen_culled = cull.screen_culled;
			const InstanceViewData inputs[1] = { data };
			InstanceView outputs[1];
			instance_views(projection, k, inputs, 1.0f, outputs);
			CHECK(outputs[0].lod == ref.lod);
			CHECK(outputs[0].drawn == ref.drawn);
			CHECK(outputs[0].shadows_only == ref.shadows_only);
			CHECK(outputs[0].casts == ref.casts);
		}
	}
}
