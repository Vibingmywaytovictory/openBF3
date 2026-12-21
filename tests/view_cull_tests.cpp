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

SpotShadowLight spot_at(const Vec3 &p_position, float p_radius) {
	SpotShadowLight l;
	l.position = p_position;
	l.radius = p_radius;
	return l;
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

	// SOURCE: notes R15-VG-cull R2, R3 a and K12, and notes R18-VG-spotshadows S1: the views are the main view and the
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

	// SOURCE: notes R18-VG-spotshadows S1, TV1 and data fields: spot shadows default off, no view and no map slots.
	TEST_CASE("render.cull.unit: spot-light shadow views are off by code default: no view and zero map slots") {
		const WorldShadowSettings s;
		CHECK_FALSE(s.spot_light_shadowmap_enable);
		CHECK(s.spot_light_shadowmap_resolution == 512);
		CHECK(s.max_spot_light_shadow_count == 4);
		CHECK(s.spot_light_shadomap_level == 2);
		CHECK(s.dx_spot_light_shadowmap_16bit_enable);
		CHECK(s.shadow_viewport_scale == doctest::Approx(1.0f));
		CHECK(s.spot_light_near_plane == doctest::Approx(0.1f));
		CHECK(s.shadow_min_screen_area == doctest::Approx(0.0f));
		CHECK(s.shadowmap_min_screen_area == doctest::Approx(0.025f));
		CHECK(s.light_lod_fade_area == doctest::Approx(0.01f));
		CHECK(s.light_lod_radius_factor == doctest::Approx(1.0f));
		bf3::core::level::SpotLight light;
		light.shape = bf3::core::level::SpotLightShape::Cone;
		light.cone_outer_deg = 30.0f;
		light.radius = 20.0f;
		light.cast_shadows = true;
		light.cast_shadows_min_level = 0;
		CHECK(bf3::core::level::spot_light_shadows(light, 2));
		CHECK_FALSE(spot_light_shadow_eligible(s, light));
		const ViewCamera cam = camera_at(90.0f, 0.1f);
		SpotShadowLight sl = spot_at(Vec3{ 0.0f, 0.0f, 60.0f }, 5.0f);
		sl.cone_outer_deg = 30.0f;
		sl.cast_shadows = true;
		const SpotShadowLight lights[1] = { sl };
		CHECK(select_spot_shadows(s, cam, lights).empty());
		CHECK(spot_shadow_slot_count(s) == 0);
		CHECK(spot_shadow_depth_format(s) == 0x18);
	}

	// SOURCE: notes R18-VG-spotshadows S3, TV2 and its checker: flag byte ranks Frustum above Cone, then screen metric,
	// and four of five eligible lights keep the shadow bit.
	TEST_CASE("render.cull.unit: the spot shadow budget keeps four of five eligible lights in flag-byte then metric order") {
		WorldShadowSettings s;
		s.spot_light_shadowmap_enable = true;
		const ViewCamera cam = camera_at(90.0f, 0.1f);
		const auto radius_for = [](float p_metric) { return p_metric * 2.0f * 100.001f; };
		const auto make = [&](bf3::core::level::SpotLightShape p_shape, float p_metric, float p_outer) {
			SpotShadowLight l;
			l.position = Vec3{ 0.0f, 0.0f, 100.0f };
			l.radius = radius_for(p_metric);
			l.shape = p_shape;
			l.cone_outer_deg = p_outer;
			l.frustum_fov_deg = 60.0f;
			l.frustum_aspect = 1.5f;
			l.cast_shadows = true;
			l.cast_shadows_min_level = 0;
			l.specular = true;
			return l;
		};
		const SpotShadowLight lights[5] = {
			make(bf3::core::level::SpotLightShape::Frustum, 0.05f, 40.0f),
			make(bf3::core::level::SpotLightShape::Frustum, 0.02f, 40.0f),
			make(bf3::core::level::SpotLightShape::Cone, 0.5f, 30.0f),
			make(bf3::core::level::SpotLightShape::Cone, 0.4f, 30.0f),
			make(bf3::core::level::SpotLightShape::Cone, 0.3f, 30.0f),
		};
		const std::vector<SpotShadowView> views = select_spot_shadows(s, cam, lights);
		REQUIRE(views.size() == 4);
		CHECK(views[0].light == 0);
		CHECK(views[1].light == 1);
		CHECK(views[2].light == 2);
		CHECK(views[3].light == 3);
		for (size_t k = 0; k < views.size(); ++k) {
			CHECK(views[k].slot == k);
			CHECK((views[k].flag_byte & 8u) != 0u);
			const float want = spot_light_screen_metric(lights[views[k].light].radius, 100.0f, s.light_lod_radius_factor, cam.fov_y);
			CHECK(views[k].metric == doctest::Approx(want).epsilon(1e-4));
		}
		CHECK(views[0].flag_byte == (0x10u | 8u | 1u));
		CHECK(views[2].flag_byte == (8u | 1u));
		CHECK(views[0].projection.aspect == doctest::Approx(1.5f));
		CHECK(views[2].projection.aspect == doctest::Approx(1.0f));
		CHECK(views[2].projection.orthographic == false);
		WorldShadowSettings no_switch = s;
		no_switch.spot_light_shadowmap_enable = false;
		CHECK(select_spot_shadows(no_switch, cam, lights).empty());
	}

	// SOURCE: notes R18-VG-spotshadows S3 and its checker: visible, in the main frustum, metric over LightLodFadeArea.
	TEST_CASE("render.cull.unit: spot shadow candidates need visibility, the main frustum and the light LOD metric") {
		WorldShadowSettings s;
		s.spot_light_shadowmap_enable = true;
		const ViewCamera cam = camera_at(90.0f, 0.1f);
		const float quarter_pi = 0.25f * 3.14159265358979323846f;
		const float fov90 = 2.0f * quarter_pi;
		CHECK(spot_light_screen_metric(10.0f, 100.0f, 1.0f, fov90) == doctest::Approx(10.0f * 0.5f / 100.001f));
		CHECK(spot_light_screen_metric(10.0f, 100.0f, 0.5f, fov90) == doctest::Approx(5.5f * 0.5f / 100.001f));
		SpotShadowLight l = spot_at(Vec3{ 0.0f, 0.0f, 100.0f }, 10.0f);
		l.cone_outer_deg = 30.0f;
		l.cast_shadows = true;
		SpotShadowLight hidden = l;
		hidden.visible = false;
		CHECK(select_spot_shadows(s, cam, std::span<const SpotShadowLight>(&hidden, 1)).empty());
		SpotShadowLight behind = l;
		behind.position = Vec3{ 0.0f, 0.0f, -100.0f };
		CHECK(select_spot_shadows(s, cam, std::span<const SpotShadowLight>(&behind, 1)).empty());
		SpotShadowLight tiny = l;
		tiny.radius = 0.001f;
		CHECK(spot_light_screen_metric(0.001f, 100.0f, 1.0f, fov90) < s.light_lod_fade_area);
		CHECK(select_spot_shadows(s, cam, std::span<const SpotShadowLight>(&tiny, 1)).empty());
		SpotShadowLight cone_hi = l;
		cone_hi.radius = 30.0f;
		SpotShadowLight cone_nv = l;
		cone_nv.radius = 5.0f;
		cone_nv.near_volume = true;
		SpotShadowLight cone_spec = l;
		cone_spec.radius = 20.0f;
		cone_spec.specular = true;
		const SpotShadowLight arr[3] = { cone_hi, cone_nv, cone_spec };
		const std::vector<SpotShadowView> ranked = select_spot_shadows(s, cam, arr);
		REQUIRE(ranked.size() == 3);
		CHECK(ranked[0].light == 1);
		CHECK(ranked[1].light == 2);
		CHECK(ranked[2].light == 0);
		CHECK(ranked[0].flag_byte == (8u | 4u));
		CHECK(ranked[1].flag_byte == (8u | 1u));
		CHECK(spot_light_screen_metric(30.0f, 100.0f, 1.0f, fov90) == doctest::Approx(30.0f * 0.5f / 100.001f));
		WorldShadowSettings high_lod = s;
		high_lod.light_lod_fade_area = 0.2f;
		CHECK(select_spot_shadows(high_lod, cam, arr).empty());
	}

	// SOURCE: notes R18-VG-spotshadows S2, S4, TV3 to TV7 and its checker.
	TEST_CASE("render.cull.unit: the light level, 150 degree cut and shape set spot shadow eligibility and projection") {
		WorldShadowSettings s;
		s.spot_light_shadowmap_enable = true;
		const ViewCamera cam = camera_at(90.0f, 0.1f);
		const auto base = [](float p_radius) {
			SpotShadowLight l;
			l.position = Vec3{ 0.0f, 0.0f, 20.0f };
			l.radius = p_radius;
			l.cast_shadows = true;
			l.cast_shadows_min_level = 0;
			return l;
		};
		CHECK_FALSE(spot_light_cast_cut(bf3::core::level::SpotLightShape::Cone, 150.0f, 0.0f));
		CHECK(spot_light_cast_cut(bf3::core::level::SpotLightShape::Cone, 150.01f, 0.0f));
		CHECK_FALSE(spot_light_cast_cut(bf3::core::level::SpotLightShape::Frustum, 0.0f, 150.0f));
		CHECK(spot_light_cast_cut(bf3::core::level::SpotLightShape::Frustum, 0.0f, 150.01f));
		CHECK_FALSE(spot_light_cast_cut(bf3::core::level::SpotLightShape::Ortho, 170.0f, 170.0f));

		SpotShadowLight ultra = base(5.0f);
		ultra.shape = bf3::core::level::SpotLightShape::Frustum;
		ultra.cone_outer_deg = 40.0f;
		ultra.frustum_fov_deg = 60.0f;
		ultra.cast_shadows_min_level = 3;
		CHECK(spot_light_flag_byte(s, ultra, true) == 0x10u);
		const SpotShadowLight cones[3] = { base(5.0f), base(5.0f), base(5.0f) };
		const SpotShadowLight four[4] = { ultra, cones[0], cones[1], cones[2] };
		const std::vector<SpotShadowView> views = select_spot_shadows(s, cam, four);
		REQUIRE(views.size() == 3);
		for (const SpotShadowView &v : views) {
			CHECK(v.light != 0);
			CHECK(v.flag_byte == 8u);
		}

		SpotShadowLight wide = base(10.0f);
		wide.cone_outer_deg = 160.0f;
		CHECK(select_spot_shadows(s, cam, std::span<const SpotShadowLight>(&wide, 1)).empty());
		SpotShadowProjection p = spot_shadow_projection(bf3::core::level::SpotLightShape::Cone, false, 160.0f, 0.0f,
				1.0f, 0.0f, 0.0f, 10.0f);
		CHECK(p.orthographic);
		CHECK(p.width == doctest::Approx(20.0f * std::sin(80.0f * bf3::core::kDegToRadF)));

		p = spot_shadow_projection(bf3::core::level::SpotLightShape::Cone, true, 30.0f, 0.0f, 1.0f, 0.0f, 0.0f, 20.0f);
		CHECK_FALSE(p.orthographic);
		CHECK(p.fov_y_rad == doctest::Approx(30.0f * bf3::core::kDegToRadF));
		CHECK(p.aspect == doctest::Approx(1.0f));
		CHECK(p.near_plane == doctest::Approx(0.2f));
		CHECK(p.far_plane == doctest::Approx(20.0f));
		p = spot_shadow_projection(bf3::core::level::SpotLightShape::Cone, true, 30.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.1f);
		CHECK(p.far_plane == doctest::Approx(0.21f));

		p = spot_shadow_projection(bf3::core::level::SpotLightShape::Cone, false, 120.0f, 0.0f, 1.0f, 0.0f, 0.0f, 10.0f);
		CHECK(p.orthographic);
		CHECK(p.width == doctest::Approx(2.0f * 10.0f * std::sin(60.0f * bf3::core::kDegToRadF)));
		CHECK(p.height == doctest::Approx(p.width));
		CHECK(p.near_plane == doctest::Approx(0.01f));
		CHECK(p.far_plane == doctest::Approx(10.0f));

		p = spot_shadow_projection(bf3::core::level::SpotLightShape::Frustum, true, 0.0f, 90.0f, 1.5f, 0.0f, 0.0f, 30.0f);
		CHECK_FALSE(p.orthographic);
		CHECK(p.fov_y_rad == doctest::Approx(90.0f * bf3::core::kDegToRadF));
		CHECK(p.aspect == doctest::Approx(1.5f));
		CHECK(p.near_plane == doctest::Approx(0.2f));
		CHECK(p.far_plane == doctest::Approx(30.0f));
		p = spot_shadow_projection(bf3::core::level::SpotLightShape::Frustum, false, 0.0f, 90.0f, 1.5f, 0.0f, 0.0f, 30.0f);
		CHECK(p.near_plane == doctest::Approx(0.03f));
		CHECK(p.far_plane == doctest::Approx(30.0f));

		p = spot_shadow_projection(bf3::core::level::SpotLightShape::Ortho, true, 0.0f, 0.0f, 1.0f, 5.0f, 3.0f, 2.0f);
		CHECK(p.orthographic);
		CHECK(p.width == doctest::Approx(5.0f));
		CHECK(p.height == doctest::Approx(3.0f));
		CHECK(p.near_plane == doctest::Approx(0.2f));
		CHECK(p.far_plane == doctest::Approx(2.0f));
		p = spot_shadow_projection(bf3::core::level::SpotLightShape::Ortho, true, 0.0f, 0.0f, 1.0f, 5.0f, 3.0f, 0.1f);
		CHECK(p.far_plane == doctest::Approx(0.21f));

		p = spot_shadow_projection(bf3::core::level::SpotLightShape::Cone, true, 0.001f, 0.0f, 1.0f, 0.0f, 0.0f, 5.0f);
		CHECK(p.fov_y_rad == doctest::Approx(kSpotShadowFovMin));
		p = spot_shadow_projection(bf3::core::level::SpotLightShape::Frustum, true, 0.0f, 179.999f, 1.0f, 0.0f, 0.0f, 5.0f);
		CHECK(p.fov_y_rad == doctest::Approx(kSpotShadowFovMax));

		SpotShadowLight edge = base(5.0f);
		edge.cone_outer_deg = 150.0f;
		CHECK((spot_light_flag_byte(s, edge, !spot_light_cast_cut(edge.shape, edge.cone_outer_deg, 0.0f)) & 8u) != 0u);
		edge.cone_outer_deg = 150.01f;
		CHECK((spot_light_flag_byte(s, edge, !spot_light_cast_cut(edge.shape, edge.cone_outer_deg, 0.0f)) & 8u) == 0u);
		SpotShadowLight frustum_edge = base(5.0f);
		frustum_edge.shape = bf3::core::level::SpotLightShape::Frustum;
		frustum_edge.frustum_fov_deg = 150.0f;
		CHECK((spot_light_flag_byte(s, frustum_edge, !spot_light_cast_cut(frustum_edge.shape, 0.0f, 150.0f)) & 8u) != 0u);
		frustum_edge.frustum_fov_deg = 150.01f;
		CHECK((spot_light_flag_byte(s, frustum_edge, !spot_light_cast_cut(frustum_edge.shape, 0.0f, 150.01f)) & 8u) == 0u);
	}

	// SOURCE: notes R18-VG-spotshadows S5, TV8 and its checker.
	TEST_CASE("render.cull.unit: spot shadow targets are per-slot 512 maps, clamped to 16, with scaled viewport and scissor") {
		WorldShadowSettings s;
		CHECK(spot_shadow_slot_count(s) == 0);
		s.spot_light_shadowmap_enable = true;
		CHECK(spot_shadow_slot_count(s) == 4);
		CHECK(s.spot_light_shadowmap_resolution == 512);
		s.max_spot_light_shadow_count = 100;
		CHECK(spot_shadow_slot_count(s) == 16);
		s.max_spot_light_shadow_count = 0;
		CHECK(spot_shadow_slot_count(s) == 0);
		s.max_spot_light_shadow_count = 4;
		s.dx_spot_light_shadowmap_16bit_enable = false;
		CHECK(spot_shadow_depth_format(s) == 0x19);
		s.dx_spot_light_shadowmap_16bit_enable = true;
		CHECK(spot_shadow_depth_format(s) == 0x18);
		ShadowViewport v = shadow_viewport(512, 512, 1.0f, false);
		CHECK((v.x == 0 && v.y == 0 && v.width == 512 && v.height == 512));
		v = shadow_viewport(512, 512, 1.0f, true);
		CHECK((v.x == 1 && v.y == 1 && v.width == 510 && v.height == 510));
		v = shadow_viewport(512, 512, 0.5f, false);
		CHECK((v.x == 128 && v.y == 128 && v.width == 256 && v.height == 256));
		v = shadow_viewport(512, 512, 0.5f, true);
		CHECK((v.x == 129 && v.y == 129 && v.width == 254 && v.height == 254));
		v = shadow_viewport(1024, 1024, 1.0f, false);
		CHECK((v.x == 0 && v.y == 0 && v.width == 1024 && v.height == 1024));
		v = shadow_viewport(1024, 1024, 0.5f, true);
		CHECK((v.x == 257 && v.y == 257 && v.width == 510 && v.height == 510));
	}

	// SOURCE: notes R18-VG-shadbias B1, B2, B3, TV1 to TV5 and its checker.
	TEST_CASE("render.cull.unit: shadow depth-bias groups, slope bias, clamp and the lookup-filter defaults") {
		const WorldShadowSettings s;
		const DepthBiasState zero = depth_bias_group(ShaderDepthBiasGroup::Default);
		CHECK(zero.depth_bias == 0);
		CHECK(zero.slope_scaled == 0.0f);
		CHECK(zero.clamp == 0.0f);
		CHECK(depth_bias_group(ShaderDepthBiasGroup::Decal).depth_bias == -2500);
		CHECK(depth_bias_group(ShaderDepthBiasGroup::Decal).slope_scaled == doctest::Approx(1.0f));
		CHECK(depth_bias_group(ShaderDepthBiasGroup::EmitterOcclusion).depth_bias == 0);
		CHECK(depth_bias_group(ShaderDepthBiasGroup::EdgeModel).depth_bias == 150);
		CHECK(depth_bias_group(ShaderDepthBiasGroup::TerrainDecal).depth_bias == -100);
		CHECK(depth_bias_group(ShaderDepthBiasGroup::TerrainDecalZPass).depth_bias == -200);
		const DepthBiasState g16 = depth_bias_group(ShaderDepthBiasGroup::Shadow16Bit);
		CHECK(g16.depth_bias == 4);
		CHECK(g16.slope_scaled == doctest::Approx(2.4f));
		CHECK(g16.clamp == 0.0f);
		const DepthBiasState g24 = depth_bias_group(ShaderDepthBiasGroup::Shadow24Bit);
		CHECK(g24.depth_bias == 1000);
		CHECK(g24.slope_scaled == doctest::Approx(2.4f));
		CHECK(g24.clamp == 0.0f);
		CHECK(depth_bias_group(ShaderDepthBiasGroup::ZPass).depth_bias == 1000);
		CHECK(depth_bias_group(ShaderDepthBiasGroup::ZPass).slope_scaled == doctest::Approx(1.0f));
		CHECK(depth_bias_group(ShaderDepthBiasGroup::Emissive).depth_bias == -1);
		CHECK(depth_bias_group(ShaderDepthBiasGroup::Count).depth_bias == 0);
		CHECK(shadow_bias_group(s, ShadowPass::SunCascade) == ShaderDepthBiasGroup::Shadow16Bit);
		CHECK(shadow_bias_group(s, ShadowPass::Spot) == ShaderDepthBiasGroup::Shadow16Bit);
		CHECK(shadow_bias_group(s, ShadowPass::TransparentSun) == ShaderDepthBiasGroup::Default);
		CHECK(shadow_depth_bias(s, ShadowPass::SunCascade).depth_bias == 4);
		CHECK(shadow_depth_bias(s, ShadowPass::SunCascade).slope_scaled == doctest::Approx(2.4f));
		CHECK(shadow_depth_bias(s, ShadowPass::TransparentSun).depth_bias == 0);
		CHECK(shadow_depth_bias(s, ShadowPass::TransparentSun).slope_scaled == 0.0f);
		WorldShadowSettings sun24;
		sun24.sixteen_bit = false;
		CHECK(shadow_bias_group(sun24, ShadowPass::SunCascade) == ShaderDepthBiasGroup::Shadow24Bit);
		CHECK(shadow_depth_bias(sun24, ShadowPass::SunCascade).depth_bias == 1000);
		CHECK(shadow_bias_group(sun24, ShadowPass::Spot) == ShaderDepthBiasGroup::Shadow16Bit);
		WorldShadowSettings both24;
		both24.sixteen_bit = false;
		both24.dx_spot_light_shadowmap_16bit_enable = false;
		CHECK(shadow_bias_group(both24, ShadowPass::Spot) == ShaderDepthBiasGroup::Shadow24Bit);
		CHECK(shadow_depth_bias(both24, ShadowPass::Spot).depth_bias == 1000);
		const float r24 = 1.0f / 16777216.0f;
		CHECK(rasterizer_depth_offset(g24, r24, 0.0f) == doctest::Approx(1000.0f * r24));
		CHECK(rasterizer_depth_offset(g16, r24, 0.0f) == doctest::Approx(4.0f * r24));
		CHECK(rasterizer_depth_offset(g24, r24, 0.5f) == doctest::Approx(1000.0f * r24 + 1.2f));
		CHECK(rasterizer_depth_offset(g16, r24, 0.5f) == doctest::Approx(4.0f * r24 + 1.2f));

		CHECK(s.shadowmap_quality == ShaderShadowmapQuality::Pcf2x2);
		CHECK(s.spot_light_shadowmap_quality == ShaderShadowmapQuality::Pcf4x4);
		CHECK(static_cast<int>(ShaderShadowmapQuality::Pcf2x2) == 0);
		CHECK(static_cast<int>(ShaderShadowmapQuality::Pcf4x4) == 1);
		CHECK(static_cast<int>(ShaderShadowmapQuality::Gaussian) == 2);
		const ShadowFilter sun = sun_shadow_filter(s);
		CHECK(sun.quality == ShaderShadowmapQuality::Pcf2x2);
		CHECK(sun.poisson_filter_scale == doctest::Approx(3.0f));
		const ShadowFilter spot = spot_shadow_filter(s);
		CHECK(spot.quality == ShaderShadowmapQuality::Pcf4x4);
		CHECK(spot.poisson_filter_scale == doctest::Approx(3.0f));
		WorldShadowSettings changed;
		changed.shadowmap_quality = ShaderShadowmapQuality::Gaussian;
		changed.shadowmap_poisson_filter_scale = 2.0f;
		changed.spot_light_shadowmap_quality = ShaderShadowmapQuality::Pcf2x2;
		changed.spot_light_shadowmap_poisson_filter_scale = 4.0f;
		CHECK(sun_shadow_filter(changed).quality == ShaderShadowmapQuality::Gaussian);
		CHECK(sun_shadow_filter(changed).poisson_filter_scale == doctest::Approx(2.0f));
		CHECK(spot_shadow_filter(changed).quality == ShaderShadowmapQuality::Pcf2x2);
		CHECK(spot_shadow_filter(changed).poisson_filter_scale == doctest::Approx(4.0f));
		CHECK(godot_soft_shadow_filter_quality(ShaderShadowmapQuality::Pcf2x2) == 2);
		CHECK(godot_soft_shadow_filter_quality(ShaderShadowmapQuality::Pcf4x4) == 3);
		CHECK(godot_soft_shadow_filter_quality(ShaderShadowmapQuality::Gaussian) == 5);
	}

	// SOURCE: notes R18-VG-shadcull R1, R2 and its checker: the read generic cull rule; shadow casters stay
	// double-sided in Godot because the shadow-draw state word and solution identity are untraced.
	TEST_CASE("render.cull.unit: the generic rasterizer cull rule reads solution two-sidedness then the state word") {
		CHECK(rasterizer_cull_mode(true, 1u) == RasterizerCullMode::None);
		CHECK(rasterizer_cull_mode(true, 0u) == RasterizerCullMode::None);
		CHECK(rasterizer_cull_mode(true, 4u) == RasterizerCullMode::None);
		CHECK(rasterizer_cull_mode(false, 1u) == RasterizerCullMode::Back);
		CHECK(rasterizer_cull_mode(false, 1u | 4u) == RasterizerCullMode::Front);
		CHECK(rasterizer_cull_mode(false, 4u) == RasterizerCullMode::Back);
		CHECK(rasterizer_cull_mode(false, 0u) == RasterizerCullMode::Front);
		CHECK(rasterizer_cull_mode(false, 1u | 8u) == RasterizerCullMode::Back);
		CHECK_FALSE(rasterizer_wireframe(0u));
		CHECK(rasterizer_wireframe(2u));
		CHECK(rasterizer_wireframe(1u | 2u | 4u));
		CHECK_FALSE(rasterizer_wireframe(1u | 4u));
	}

	// SOURCE: notes R20-VG-trees C1, C3, checker C4 and TV3.
	TEST_CASE("render.cull.unit: the tree cull sphere is the transformed box's world AABB and the draw sphere uses the "
			  "longest placement row") {
		const TreeLocalBox box = TreeLocalBox::from_bounds(Vec3{ -1.0f, 0.0f, -1.0f }, Vec3{ 1.0f, 5.0f, 1.0f });
		CHECK(box.low() == Vec3{ -1.0f, 0.0f, -1.0f });
		CHECK(box.high() == Vec3{ 1.0f, 5.0f, 1.0f });
		bf3::core::level::LevelTransform scaled;
		scaled.trans = Vec3{ 10.0f, 20.0f, 30.0f };
		scaled.scale = 2.0f;
		const TreeSphere cull_scaled = tree_cull_sphere(scaled, box);
		const TreeSphere draw_scaled = tree_draw_sphere(scaled, box);
		CHECK(cull_scaled.centre.x == doctest::Approx(10.0f));
		CHECK(cull_scaled.centre.y == doctest::Approx(25.0f));
		CHECK(cull_scaled.centre.z == doctest::Approx(30.0f));
		CHECK(cull_scaled.radius == doctest::Approx(5.744563f));
		CHECK(draw_scaled.centre.x == doctest::Approx(10.0f));
		CHECK(draw_scaled.centre.y == doctest::Approx(25.0f));
		CHECK(draw_scaled.centre.z == doctest::Approx(30.0f));
		CHECK(draw_scaled.radius == doctest::Approx(5.744563f));

		TreeLocalBox lanes;
		lanes.lanes = { -1.0f, 0.0f, -1.0f, 99.0f, 1.0f, 5.0f, 1.0f, -42.0f };
		CHECK(lanes.low() == box.low());
		CHECK(lanes.high() == box.high());
		CHECK(tree_cull_sphere(scaled, lanes).radius == doctest::Approx(cull_scaled.radius));
		CHECK(tree_draw_sphere(scaled, lanes).radius == doctest::Approx(draw_scaled.radius));

		const float c = std::sqrt(0.5f);
		bf3::core::level::LevelTransform yawed;
		yawed.right = Vec3{ c, 0.0f, -c };
		yawed.up = Vec3{ 0.0f, 1.0f, 0.0f };
		yawed.forward = Vec3{ c, 0.0f, c };
		yawed.trans = Vec3{ 5.0f, 6.0f, 7.0f };
		yawed.scale = 1.5f;
		const TreeLocalBox rotated_box =
				TreeLocalBox::from_bounds(Vec3{ -2.0f, 0.0f, -0.5f }, Vec3{ 2.0f, 6.0f, 0.5f });
		const TreeSphere cull_rotated = tree_cull_sphere(yawed, rotated_box);
		const TreeSphere draw_rotated = tree_draw_sphere(yawed, rotated_box);
		CHECK(cull_rotated.radius == doctest::Approx(1.5f * std::sqrt(2.0f * (2.5f * c) * (2.5f * c) + 9.0f)));
		CHECK(draw_rotated.radius == doctest::Approx(1.5f * 0.5f * std::sqrt(53.0f)));
		CHECK(cull_rotated.radius > draw_rotated.radius);
		CHECK(cull_rotated.centre.x == doctest::Approx(5.0f));
		CHECK(cull_rotated.centre.y == doctest::Approx(6.0f + 3.0f * 1.5f));
		CHECK(cull_rotated.centre.z == doctest::Approx(7.0f));
		CHECK(draw_rotated.centre.x == doctest::Approx(5.0f));
		CHECK(draw_rotated.centre.y == doctest::Approx(6.0f + 3.0f * 1.5f));
		CHECK(draw_rotated.centre.z == doctest::Approx(7.0f));

		const bf3::core::level::LevelTransform rows = bf3::core::level::LevelTransform::from_rows(
				{ Vec3{ 2.0f, 0.0f, 0.0f }, Vec3{ 0.0f, 1.0f, 0.0f }, Vec3{ 0.0f, 0.0f, 0.5f }, Vec3{} });
		const TreeLocalBox row_box =
				TreeLocalBox::from_bounds(Vec3{ -1.0f, -1.0f, -1.0f }, Vec3{ 1.0f, 1.0f, 1.0f });
		CHECK(tree_draw_sphere(rows, row_box).radius == doctest::Approx(std::sqrt(3.0f) * 2.0f));
		CHECK(tree_cull_sphere(rows, row_box).radius == doctest::Approx(std::sqrt(4.0f + 1.0f + 0.25f)));
	}

	// SOURCE: notes R20-VG-trees checker S4: the LOD routine returns 0 at once for one LOD without reading minLod.
	TEST_CASE("render.cull.unit: a single-LOD mesh returns LOD 0 without the min-LOD floor, while a multi-LOD mesh "
			  "floors at minLod") {
		MeshLod single;
		single.lods = 1;
		single.min_lod = 2;
		const MeshSettings settings;
		CHECK(lod_index(single, settings, 500.0f) == 0);
		CHECK(lod_index(mesh_lod_view(single, settings), 500.0f) == 0);
		MeshLod two;
		two.lods = 2;
		two.min_lod = 1;
		CHECK(lod_index(two, settings, 0.0f) == 1);
		CHECK(lod_index(mesh_lod_view(two, settings), 0.0f) == 1);
	}

	// SOURCE: notes R20-VG-trees S1 to S7, checker S2 to S6, S9 and TV1 and TV2.
	TEST_CASE("render.cull.unit: tree shadow-view LOD follows the shadow branch order, byte wrap, force low byte and "
			  "min-LOD floor") {
		MeshLod beech;
		beech.distances = { 20.0f, 40.0f, 70.0f, 110.0f, 170.0f };
		beech.shadow_distance = 80.0f;
		beech.lods = 6;
		const MeshSettings settings;
		const float k70 = lod_fov_factor(70.0f * bf3::core::kDegToRadF);
		const float k55 = lod_fov_factor(55.0f * bf3::core::kDegToRadF);
		CHECK(k55 == doctest::Approx(1.0f));
		TreeShadowLodSettings mp;
		mp.shadow_lod_offset = 4;
		const auto metric = [&](float p_k, float p_centre) {
			return lod_metric(p_k, Vec3{}, Vec3{ 0.0f, 0.0f, p_centre }, 12.0f);
		};
		const auto pick = [&](const MeshLod &p_main, const MeshLod *p_shadow, const TreeShadowLodSettings &p_s,
								  TreeLodViewKind p_view, float p_metric) {
			return tree_lod_pick(p_main, p_shadow, settings, p_s, p_view, p_metric);
		};
		CHECK(metric(k70, 50.0f) == doctest::Approx(51.1f).epsilon(0.002f));
		CHECK(metric(k70, 100.0f) == doctest::Approx(118.4f).epsilon(0.002f));
		CHECK(metric(k55, 70.0f) == doctest::Approx(58.0f).epsilon(1e-4f));
		const TreeLodPick at10 = pick(beech, nullptr, mp, TreeLodViewKind::Shadow, metric(k70, 10.0f));
		CHECK(at10.base == 0);
		CHECK(at10.lod == 4);
		CHECK(at10.drawn);
		CHECK(pick(beech, nullptr, mp, TreeLodViewKind::Main, metric(k70, 10.0f)).lod == 0);
		const TreeLodPick at50 = pick(beech, nullptr, mp, TreeLodViewKind::Shadow, metric(k70, 50.0f));
		CHECK(at50.base == 2);
		CHECK(at50.lod == 5);
		CHECK(pick(beech, nullptr, mp, TreeLodViewKind::Main, metric(k70, 50.0f)).lod == 2);
		const TreeLodPick at70 = pick(beech, nullptr, mp, TreeLodViewKind::Shadow, metric(k55, 70.0f));
		CHECK(at70.base == 2);
		CHECK(at70.lod == 5);
		CHECK(at70.drawn);
		const TreeLodPick at100 = pick(beech, nullptr, mp, TreeLodViewKind::Shadow, metric(k70, 100.0f));
		CHECK(at100.base == 4);
		CHECK_FALSE(at100.drawn);
		CHECK(pick(beech, nullptr, mp, TreeLodViewKind::Main, metric(k70, 100.0f)).lod == 4);
		CHECK(pick(beech, nullptr, mp, TreeLodViewKind::Main, metric(k55, 100.0f)).lod == 3);
		CHECK_FALSE(pick(beech, nullptr, mp, TreeLodViewKind::Shadow, metric(k55, 100.0f)).drawn);
		CHECK(pick(beech, nullptr, mp, TreeLodViewKind::Shadow, 80.0f).drawn);
		CHECK_FALSE(pick(beech, nullptr, mp, TreeLodViewKind::Shadow, 80.0001f).drawn);
		MeshSettings half_cut = settings;
		half_cut.shadow_distance_scale = 0.5f;
		CHECK(tree_lod_pick(beech, nullptr, half_cut, mp, TreeLodViewKind::Shadow, 40.0f).drawn);
		CHECK_FALSE(tree_lod_pick(beech, nullptr, half_cut, mp, TreeLodViewKind::Shadow, 40.0001f).drawn);
		MeshLod no_cut = beech;
		no_cut.shadow_distance = 0.0f;
		CHECK(pick(no_cut, nullptr, mp, TreeLodViewKind::Shadow, 5000.0f).drawn);

		TreeShadowLodSettings zero;
		CHECK(pick(beech, nullptr, zero, TreeLodViewKind::Shadow, 0.0f).lod == 0);
		TreeShadowLodSettings off = mp;
		off.use_shadow_lod_offset = false;
		CHECK(pick(beech, nullptr, off, TreeLodViewKind::Shadow, 0.0f).lod == 0);
		TreeShadowLodSettings forced = mp;
		forced.force_shadow_lod = 1;
		CHECK(pick(beech, nullptr, forced, TreeLodViewKind::Shadow, metric(k70, 50.0f)).lod == 1);
		forced.force_shadow_lod = 9;
		CHECK(pick(beech, nullptr, forced, TreeLodViewKind::Shadow, 0.0f).lod == 5);
		forced.force_shadow_lod = -1;
		CHECK(pick(beech, nullptr, forced, TreeLodViewKind::Shadow, 0.0f).lod == 4);
		TreeShadowLodSettings floored;
		MeshLod floor2 = beech;
		floor2.min_lod = 2;
		floored.shadow_lod_offset = 0;
		CHECK(pick(floor2, nullptr, floored, TreeLodViewKind::Shadow, 0.0f).lod == 2);
		MeshLod floor3 = beech;
		floor3.min_lod = 3;
		forced.force_shadow_lod = 1;
		CHECK(pick(floor3, nullptr, forced, TreeLodViewKind::Shadow, 0.0f).lod == 3);
		CHECK(pick(floor3, nullptr, forced, TreeLodViewKind::Main, 0.0f).lod == 3);
		forced.force_shadow_lod = -1;

		TreeShadowLodSettings negative = mp;
		negative.shadow_lod_offset = -1;
		CHECK(pick(beech, nullptr, negative, TreeLodViewKind::Shadow, 0.0f).lod == 5);
		negative.shadow_lod_offset = -2;
		CHECK(pick(no_cut, nullptr, negative, TreeLodViewKind::Shadow, metric(k70, 100.0f)).lod == 2);
		negative.shadow_lod_offset = -5;
		CHECK(pick(no_cut, nullptr, negative, TreeLodViewKind::Shadow, 0.0f).lod == 5);
		forced.force_shadow_lod = 256;
		CHECK(pick(beech, nullptr, forced, TreeLodViewKind::Shadow, 0.0f).lod == 0);
		forced.force_shadow_lod = -2;
		CHECK(pick(beech, nullptr, forced, TreeLodViewKind::Shadow, 0.0f).lod == 5);

		MeshLod one;
		one.lods = 1;
		one.min_lod = 2;
		CHECK(pick(one, nullptr, zero, TreeLodViewKind::Main, 0.0f).lod == 0);
		CHECK(pick(one, nullptr, zero, TreeLodViewKind::Shadow, 0.0f).lod == 2);
		CHECK(pick(one, nullptr, mp, TreeLodViewKind::Shadow, 0.0f).lod == 2);

		MeshLod shadow_mesh;
		shadow_mesh.lods = 3;
		shadow_mesh.min_lod = 1;
		shadow_mesh.shadow_distance = 1.0f;
		TreeShadowLodSettings no_offset;
		CHECK(pick(no_cut, &shadow_mesh, no_offset, TreeLodViewKind::Shadow, metric(k70, 100.0f)).lod == 2);
		TreeShadowLodSettings no_swap = no_offset;
		no_swap.shadow_mesh_enable = false;
		CHECK(pick(no_cut, &shadow_mesh, no_swap, TreeLodViewKind::Shadow, metric(k70, 100.0f)).lod == 4);
		CHECK(pick(no_cut, &shadow_mesh, no_offset, TreeLodViewKind::Shadow, 10.0f).drawn);
		CHECK(pick(beech, &shadow_mesh, no_offset, TreeLodViewKind::Shadow, metric(k70, 100.0f)).drawn == false);

		const TreeLodPick reflect = pick(beech, nullptr, mp, TreeLodViewKind::Reflection, 5000.0f);
		CHECK(reflect.lod == 5);
		CHECK(reflect.drawn);
		TreeShadowLodSettings reflect_force;
		reflect_force.force_shadow_lod = 1;
		CHECK(pick(beech, nullptr, reflect_force, TreeLodViewKind::Reflection, 0.0f).lod == 5);
		CHECK(pick(beech, nullptr, reflect_force, TreeLodViewKind::Main, 0.0f).lod == 0);
	}

	// SOURCE: notes R20-VG-trees checker C4 and S2: the tree draw sphere feeds the base LOD metric and shadow cut,
	// while the world AABB sphere feeds the camera-inside screen test.
	TEST_CASE("render.cull.unit: a tree instance picks its LOD and shadow cut from the draw sphere and tests camera "
			  "inside with the generic sphere") {
		ViewCamera cam = camera_at(55.0f, 0.1f);
		cam.position = Vec3{ 0.0f, 10.0f, 0.0f };
		cam.forward = Vec3{ 0.0f, 0.0f, 1.0f };
		cam.right = Vec3{ 1.0f, 0.0f, 0.0f };
		cam.up = Vec3{ 0.0f, 1.0f, 0.0f };
		const float k = lod_fov_factor(cam.fov_y);
		CHECK(k == doctest::Approx(1.0f));
		const float c = std::sqrt(0.5f);
		bf3::core::level::LevelTransform base;
		base.right = Vec3{ c, 0.0f, -c };
		base.up = Vec3{ 0.0f, 1.0f, 0.0f };
		base.forward = Vec3{ c, 0.0f, c };
		base.scale = 2.0f;
		const Vec3 low{ -6.0f, 0.0f, -0.5f }, high{ 6.0f, 10.0f, 0.5f };
		const TreeLocalBox box = TreeLocalBox::from_bounds(low, high);
		const TreeSphere draw = tree_draw_sphere(base, box);
		const TreeSphere generic = tree_cull_sphere(base, box);
		CHECK(draw.radius < generic.radius);
		MeshLod beech;
		beech.distances = { 20.0f, 40.0f, 70.0f, 110.0f, 170.0f };
		beech.shadow_distance = 80.0f;
		beech.lods = 6;
		const MeshSettings settings;
		const MeshLodView view = mesh_lod_view(beech, settings);
		const ScreenProjection projection = screen_projection(cam);
		const auto at = [&](float p_z) {
			bf3::core::level::LevelTransform placed = base;
			placed.trans = Vec3{ 0.0f, 0.0f, p_z };
			const TreeSphere placed_draw = tree_draw_sphere(placed, box);
			InstanceCull cull = instance_cull(placed, low, high, true, true);
			InstanceView plain = instance_view(cam, k, beech, settings, cull, 1.0f);
			cull.has_draw_sphere = true;
			cull.draw_centre = placed_draw.centre;
			cull.draw_radius = placed_draw.radius;
			InstanceView tree = instance_view(cam, k, beech, settings, cull, 1.0f);
			InstanceViewData data;
			data.corners = cull.corners;
			data.centre = cull.centre;
			data.radius = cull.radius;
			data.mesh = view;
			data.casts = cull.casts;
			data.screen_culled = cull.screen_culled;
			data.has_draw_sphere = true;
			data.draw_centre = cull.draw_centre;
			data.draw_radius = cull.draw_radius;
			const InstanceViewData inputs[1] = { data };
			InstanceView outputs[1];
			instance_views(projection, k, inputs, 1.0f, outputs);
			CHECK(outputs[0].lod == tree.lod);
			CHECK(outputs[0].casts == tree.casts);
			CHECK(outputs[0].drawn == tree.drawn);
			CHECK(outputs[0].shadows_only == tree.shadows_only);
			return std::pair<InstanceView, InstanceView>{ plain, tree };
		};
		CHECK(at(36.0f).second.lod == 1);
		CHECK(at(36.0f).first.lod == 0);
		CHECK(at(96.0f).second.casts == false);
		CHECK(at(96.0f).first.casts == true);

		InstanceCull inside;
		inside.centre = Vec3{ 0.0f, 10.0f, 16.0f };
		inside.radius = 16.4f;
		inside.has_draw_sphere = true;
		inside.draw_centre = inside.centre;
		inside.draw_radius = 15.6f;
		inside.casts = true;
		inside.screen_culled = true;
		for (int corner = 0; corner < 8; ++corner) {
			inside.corners.x[corner] = (corner & 1) ? 0.01f : -0.01f;
			inside.corners.y[corner] = 10.0f + ((corner & 2) ? 0.01f : -0.01f);
			inside.corners.z[corner] = 116.0f;
		}
		const InstanceView kept = instance_view(cam, k, beech, settings, inside, 1.0f);
		CHECK(kept.drawn);
		CHECK_FALSE(kept.shadows_only);
	}

}
