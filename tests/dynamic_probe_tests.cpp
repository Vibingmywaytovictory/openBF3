#include <doctest/doctest.h>

#include "bf3/anim/pose.h"
#include "bf3/anim/skeleton.h"
#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/spawn_points.h"
#include "bf3/core/level/world.h"
#include "bf3/render/character_light.h"
#include "bf3/render/light_pass.h"
#include "bf3/render/light_probe.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/look_shader.h"
#include "bf3/render/object_probe.h"
#include "bf3/render/probe_slots.h"
#include "bf3/render/surface_light.h"
#include "test_support.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <string>
#include <vector>

using namespace bf3::render;
using bf3::core::Vec3;
namespace anim = bf3::anim;

namespace {

using Rows = std::array<std::array<float, 4>, 4>;

ProbeRows uniform_rows(float p_v) {
	ProbeRows out{};
	for (auto &row : out) {
		row = { 0.0f, 0.0f, 0.0f, p_v };
	}
	return out;
}

void check_rows(const ProbeRows &p_got, const Rows &p_want, float p_tolerance, const char *p_name) {
	for (size_t r = 0; r < 4; ++r) {
		for (size_t c = 0; c < 4; ++c) {
			CHECK_MESSAGE(std::fabs(p_got[r][c] - p_want[r][c]) <= p_tolerance, p_name, " row ", r, " lane ", c, ": ",
					p_got[r][c], " against ", p_want[r][c]);
		}
	}
}

void check3(
		const std::array<float, 3> &p_got, const std::array<float, 3> &p_want, float p_tolerance, const char *p_name) {
	for (size_t c = 0; c < 3; ++c) {
		CHECK_MESSAGE(std::fabs(p_got[c] - p_want[c]) <= p_tolerance, p_name, " channel ", c, ": ", p_got[c],
				" against ", p_want[c]);
	}
}

std::array<float, 3> raw_irradiance(const ProbeRows &p_rows, const Vec3 &p_normal) {
	std::array<float, 3> e{};
	for (size_t c = 0; c < 3; ++c) {
		e[c] = p_rows[c][0] * p_normal.x + p_rows[c][1] * p_normal.y + p_rows[c][2] * p_normal.z + p_rows[c][3];
	}
	return e;
}

CharacterLighting mp007_character_light() {
	CharacterLighting l;
	l.character_light_enable = true;
	l.first_person_enable = false;
	l.mode = CharacterLightingMode::Add;
	l.blend_factor = 1.0f;
	l.top_light = { 0.0f, 0.0f, 0.0f };
	l.bottom_light = { 0.272f, 0.555f, 0.586f };
	l.lock_to_camera_direction = true;
	l.camera_up_rotation = 20.0f;
	l.top_light_dir_x = 122.945f;
	l.top_light_dir_y = 0.0f;
	return l;
}

ProbeField global_01_grid_02_06_list_09() {
	ProbeField f;
	f.on = true;
	f.global = uniform_rows(0.1f);
	f.records = { uniform_rows(0.2f), uniform_rows(0.6f), uniform_rows(0.9f) };
	ProbeVolume grid;
	grid.name = "grid";
	for (size_t r = 0; r < 4; ++r) {
		grid.set.local_to_world[r][r] = 1.0f;
		grid.set.world_to_local[r][r] = 1.0f;
	}
	grid.set.box_min = { 0.0f, -10.0f, -10.0f };
	grid.set.box_max = { 10.0f, 10.0f, 10.0f };
	grid.set.grid = { 2, 1, 1 };
	grid.set.cells = { 0, 1 };
	grid.set.count = 2;
	ProbeVolume list;
	list.name = "list";
	list.set.list = true;
	list.set.positions = { { 0.0f, 0.0f, 0.0f } };
	list.set.count = 1;
	list.records = 2;
	f.volumes = { grid, list };
	return f;
}

constexpr std::array<ProbeCullPlane, 1> kRightOfX20{ { { { -1.0f, 0.0f, 0.0f }, -20.0f } } };

}

TEST_SUITE("render-dynprobe-unit") {
	TEST_CASE("render.dynprobe.unit: a slot is zero until its first visible frame, is re-sampled when its position "
			  "moves, skips an unchanged dirty position and keeps its value while culled") {
		const ProbeField field = global_01_grid_02_06_list_09();
		ProbeSlots slots(&field, ProbeSlotSettings{});
		const ProbeSlotHandle a =
				slots.allocate({ 2.5f, 0.0f, 0.0f }, kDynamicProbeRadius, ProbeSlotKind::Interpolated);
		CHECK(slots.rows(a) == ProbeRows{});
		CHECK(slots.dirty(a));
		ProbeSlotFrame f = slots.update(kRightOfX20);
		CHECK(f.culled_dirty == 1);
		CHECK(slots.dirty(a));
		CHECK(slots.rows(a) == ProbeRows{});
		f = slots.update({});
		CHECK(f.sampled == 1);
		CHECK_FALSE(slots.dirty(a));
		CHECK(slots.rows(a)[0][3] == doctest::Approx(0.2f));
		const uint64_t sampled = slots.revision(a);

		f = slots.update({});
		CHECK(f.sampled == 0);
		CHECK(slots.revision(a) == sampled);

		slots.set_position(a, { 2.5f, 0.0f, 0.0f });
		CHECK(slots.dirty(a));
		f = slots.update({});
		CHECK(f.sampled == 0);
		CHECK(f.unchanged == 1);
		CHECK_FALSE(slots.dirty(a));
		CHECK(slots.revision(a) == sampled);
		CHECK(slots.rows(a)[0][3] == doctest::Approx(0.2f));

		slots.set_position(a, { 7.5f, 0.0f, 0.0f });
		f = slots.update(kRightOfX20);
		CHECK(f.culled_dirty == 1);
		CHECK(slots.rows(a)[0][3] == doctest::Approx(0.2f));
		slots.set_position(a, { 30.0f, 0.0f, 0.0f });
		CHECK(slots.position(a).x == 30.0f);
		f = slots.update(kRightOfX20);
		CHECK(f.sampled == 1);
		CHECK(slots.rows(a)[0][3] == doctest::Approx(0.1f));
		slots.set_position(a, { 7.5f, 0.0f, 0.0f });
		f = slots.update({});
		CHECK(slots.rows(a)[0][3] == doctest::Approx(0.6f));
		CHECK(slots.revision(a) == sampled + 2);
		slots.set_position(a, { 7.5f, 0.0f, 0.0f });
		f = slots.update(kRightOfX20);
		CHECK(f.sampled == 0);
		CHECK(f.unchanged == 1);
		CHECK(f.culled_dirty == 0);
		CHECK(slots.rows(a)[0][3] == doctest::Approx(0.6f));
	}

	TEST_CASE("render.dynprobe.unit: an unmoved re-dirtied slot skips sampling with the same rows unless forced") {
		const ProbeField field = global_01_grid_02_06_list_09();
		ProbeSlots slots(&field, ProbeSlotSettings{});
		const ProbeSlotHandle h = slots.allocate({ 2.5f, 0.0f, 0.0f }, kDynamicProbeRadius, ProbeSlotKind::Interpolated);
		CHECK(slots.update({}).sampled == 1);
		const ProbeRows first = slots.rows(h);
		const uint64_t rev = slots.revision(h);
		slots.set_position(h, { 2.5f, 0.0f, 0.0f });
		ProbeSlotFrame f = slots.update({});
		CHECK(f.sampled == 0);
		CHECK(f.unchanged == 1);
		CHECK(slots.rows(h) == first);
		CHECK(slots.revision(h) == rev);
		slots.set_position(h, { 30.0f, 0.0f, 0.0f });
		f = slots.update({});
		CHECK(f.sampled == 1);
		CHECK(slots.rows(h)[0][3] == doctest::Approx(0.1f));
		CHECK(slots.revision(h) == rev + 1);
		ProbeSlots forced(&field, ProbeSlotSettings{ true, true });
		const ProbeSlotHandle g = forced.allocate({ 2.5f, 0.0f, 0.0f }, kDynamicProbeRadius, ProbeSlotKind::Interpolated);
		forced.update({});
		forced.set_position(g, { 2.5f, 0.0f, 0.0f });
		f = forced.update({});
		CHECK(f.sampled == 1);
		CHECK(f.unchanged == 0);
	}

	TEST_CASE("render.dynprobe.unit: a slot's sphere passes the frustum while within its radius of a plane") {
		const ProbeField field = global_01_grid_02_06_list_09();
		ProbeSlots slots(&field, ProbeSlotSettings{});
		const ProbeSlotHandle touching =
				slots.allocate({ 15.5f, 0.0f, 0.0f }, kDynamicProbeRadius, ProbeSlotKind::Interpolated);
		const ProbeSlotHandle outside =
				slots.allocate({ 14.5f, 0.0f, 0.0f }, kDynamicProbeRadius, ProbeSlotKind::Interpolated);
		const ProbeSlotFrame f = slots.update(kRightOfX20);
		CHECK(f.sampled == 1);
		CHECK(f.culled_dirty == 1);
		CHECK_FALSE(slots.dirty(touching));
		CHECK(slots.dirty(outside));
	}

	TEST_CASE("render.dynprobe.unit: the nearest kind keeps its first choice when it moves") {
		const ProbeField field = global_01_grid_02_06_list_09();
		ProbeSlots slots(&field, ProbeSlotSettings{});
		const ProbeSlotHandle bag = slots.allocate({ 1.0f, 1.0f, 1.0f }, 1.0f, ProbeSlotKind::Nearest);
		ProbeSlotFrame f = slots.update({});
		CHECK(f.copied == 1);
		CHECK(slots.rows(bag)[0][3] == doctest::Approx(0.9f));
		slots.set_position(bag, { 30.0f, 0.0f, 0.0f });
		f = slots.update({});
		CHECK(f.copied == 1);
		CHECK(slots.rows(bag)[0][3] == doctest::Approx(0.9f));
		const ProbeSlotHandle far = slots.allocate({ 30.0f, 0.0f, 0.0f }, 1.0f, ProbeSlotKind::Nearest);
		slots.update({});
		CHECK(slots.rows(far)[0][3] == doctest::Approx(0.1f));
	}

	TEST_CASE("render.dynprobe.unit: without jobs 128 interpolated slots a frame, the walk resuming where it stopped; "
			  "forced slots re-sample unmoved") {
		const ProbeField field = global_01_grid_02_06_list_09();
		ProbeSlots slots(&field, ProbeSlotSettings{ false, false });
		std::vector<ProbeSlotHandle> h;
		for (uint32_t i = 0; i < 130; ++i) {
			h.push_back(slots.allocate({ 2.5f, 0.0f, 0.0f }, kDynamicProbeRadius, ProbeSlotKind::Interpolated));
		}
		ProbeSlotFrame f = slots.update({});
		CHECK(f.sampled == kProbeSlotsPerFrameWithoutJobs);
		CHECK(f.deferred == 2);
		CHECK(slots.dirty(h[128]));
		CHECK(slots.dirty(h[129]));
		f = slots.update({});
		CHECK(f.sampled == 2);
		CHECK_FALSE(slots.dirty(h[129]));

		ProbeSlots forced(&field, ProbeSlotSettings{ true, true });
		forced.allocate({ 2.5f, 0.0f, 0.0f }, kDynamicProbeRadius, ProbeSlotKind::Interpolated);
		forced.update({});
		CHECK(forced.update({}).sampled == 1);
	}

	TEST_CASE(
			"render.dynprobe.unit: R17-EN-dynprobe-update TV6: a projectile-family slot keeps the zero record through "
			"its first drawn frame, with jobs or without, forced or not, and is sampled in the next") {
		const ProbeField field = global_01_grid_02_06_list_09();
		for (const ProbeSlotSettings settings :
				{ ProbeSlotSettings{}, ProbeSlotSettings{ false, false }, ProbeSlotSettings{ true, true } }) {
			ProbeSlots slots(&field, settings);
			const ProbeSlotHandle c4 = slots.allocate(
					{ 7.5f, 0.0f, 0.0f }, kDynamicProbeRadius, ProbeSlotKind::Interpolated, ProbeSlotBirth::FirstDraw);
			ProbeSlotFrame f = slots.update(kRightOfX20);
			CHECK(f.first_drawn == 0);
			CHECK(f.culled_dirty == 0);
			CHECK(slots.undrawn(c4));
			f = slots.update({});
			CHECK(f.first_drawn == 1);
			CHECK(f.sampled == 0);
			CHECK_FALSE(slots.undrawn(c4));
			CHECK(slots.dirty(c4));
			CHECK(slots.rows(c4) == ProbeRows{});
			CHECK(slots.revision(c4) == 0);
			f = slots.update({});
			CHECK(f.first_drawn == 0);
			CHECK(f.sampled == 1);
			CHECK(slots.rows(c4)[0][3] == doctest::Approx(0.6f));
		}

		ProbeSlots slots(&field, ProbeSlotSettings{ false, false });
		std::vector<ProbeSlotHandle> soldiers;
		for (uint32_t i = 0; i < kProbeSlotsPerFrameWithoutJobs; ++i) {
			soldiers.push_back(slots.allocate({ 2.5f, 0.0f, 0.0f }, kDynamicProbeRadius, ProbeSlotKind::Interpolated));
		}
		const ProbeSlotHandle grenade = slots.allocate(
				{ 2.5f, 0.0f, 0.0f }, kDynamicProbeRadius, ProbeSlotKind::Interpolated, ProbeSlotBirth::FirstDraw);
		const ProbeSlotFrame f = slots.update({});
		CHECK(f.sampled == kProbeSlotsPerFrameWithoutJobs);
		CHECK(f.deferred == 0);
		CHECK(f.first_drawn == 1);
		CHECK(slots.rows(grenade) == ProbeRows{});
	}

	TEST_CASE("render.dynprobe.unit: a released slot is reused zeroed") {
		const ProbeField field = global_01_grid_02_06_list_09();
		ProbeSlots slots(&field, ProbeSlotSettings{});
		const ProbeSlotHandle a =
				slots.allocate({ 2.5f, 0.0f, 0.0f }, kDynamicProbeRadius, ProbeSlotKind::Interpolated);
		slots.update({});
		slots.release(a);
		CHECK_FALSE(slots.valid(a));
		CHECK(slots.live() == 0);
		const ProbeSlotHandle b =
				slots.allocate({ 7.5f, 0.0f, 0.0f }, kDynamicProbeRadius, ProbeSlotKind::Interpolated);
		CHECK(b == a);
		CHECK(slots.rows(b) == ProbeRows{});
	}

	TEST_CASE("render.dynprobe.unit: R17-EN-dynprobe-shading's character light: projection, closed form, lock-off "
			  "direction and the Add and Blend combine") {
		CharacterLighting l;
		l.character_light_enable = true;
		l.bottom_light = { 0.272f, 0.555f, 0.586f };
		l.camera_up_rotation = 20.0f;
		l.lock_to_camera_direction = true;
		const Vec3 d = character_light_camera_direction(l, { 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f });
		CHECK(d.x == doctest::Approx(0.0f));
		CHECK(d.y == doctest::Approx(-0.34202f).epsilon(1e-5));
		CHECK(d.z == doctest::Approx(0.93969f).epsilon(1e-5));
		const ProbeRows rows = character_light_rows(l, d);
		const Rows case_a{ { { 0.0f, 0.053218f, -0.146216f, 0.120527f }, { 0.0f, 0.108588f, -0.298344f, 0.245928f },
				{ 0.0f, 0.114654f, -0.315009f, 0.259665f }, { 1.0f, 1.0f, 1.0f, 1.0f } } };
		check_rows(rows, case_a, 2e-6f, "V3 case A rows");
		const ProbeRows rows_b = character_light_rows(l, { -d.x, -d.y, -d.z });
		const Rows case_b{ { { 0.0f, -0.053218f, 0.146216f, 0.120527f }, { 0.0f, -0.108588f, 0.298344f, 0.245928f },
				{ 0.0f, -0.114654f, 0.315009f, 0.259665f }, { 1.0f, 1.0f, 1.0f, 1.0f } } };
		check_rows(rows_b, case_b, 2e-6f, "V3 case B rows");

		check3(probe_irradiance(rows, { -d.x, -d.y, -d.z }), { 0.27613f, 0.56342f, 0.59489f }, 2e-5f, "TV1 facing -d");
		check3(probe_irradiance(rows, { 1.0f, 0.0f, 0.0f }), { 0.12053f, 0.24593f, 0.25967f }, 2e-5f,
				"TV1 perpendicular");
		check3(probe_irradiance(rows, d), { 0.0f, 0.0f, 0.0f }, 0.0f, "TV1 facing +d clamps");

		CharacterLighting uniform = l;
		uniform.top_light = uniform.bottom_light = { 0.5f, 0.25f, 1.0f };
		const ProbeRows u = character_light_rows(uniform, d);
		for (const Vec3 &n : { Vec3{ 0.0f, 1.0f, 0.0f }, Vec3{ 0.6f, 0.0f, 0.8f }, Vec3{ 0.0f, -1.0f, 0.0f } }) {
			check3(probe_irradiance(u, n), { 0.886228f * 0.5f, 0.886228f * 0.25f, 0.886228f }, 2e-6f, "TV2 uniform");
		}

		CharacterLighting off = l;
		off.top_light_dir_x = 90.0f;
		off.top_light_dir_y = 30.0f;
		const Vec3 lock_off = character_light_direction(off);
		CHECK(lock_off.x == doctest::Approx(0.866025f));
		CHECK(lock_off.y == doctest::Approx(0.5f));
		CHECK(lock_off.z == doctest::Approx(0.0f).epsilon(1e-6));

		const ProbeRows probe = uniform_rows(0.3f);
		const ProbeRows added = combine_character_light(probe, rows, l, true, false);
		CHECK(added[0][1] == doctest::Approx(0.053218f));
		CHECK(added[0][3] == doctest::Approx(0.3f + 0.120527f));
		CHECK(added[3] == probe[3]);
		CHECK(combine_character_light(probe, rows, l, true, true) == probe);
		CHECK(combine_character_light(probe, rows, l, false, false) == probe);
		CharacterLighting first_person = l;
		first_person.first_person_enable = true;
		CHECK(combine_character_light(probe, rows, first_person, true, true) == added);
		CharacterLighting blend = l;
		blend.mode = CharacterLightingMode::Blend;
		blend.blend_factor = 0.25f;
		const ProbeRows blended = combine_character_light(probe, rows, blend, true, false);
		CHECK(blended[2][2] == doctest::Approx(0.25f * -0.315009f));
		CHECK(blended[1][3] == doctest::Approx(0.75f * 0.3f + 0.25f * 0.245928f));
		CHECK(blended[3][3] == doctest::Approx(0.75f * 0.3f));
	}

	TEST_CASE("render.dynprobe.unit: R21-EN-charaxes T1-T5 camera-locked direction (case A), rows, character term "
			  "signs and the closed form") {
		const CharacterLighting l = mp007_character_light();
		const Vec3 row0{ 1.0f, 0.0f, 0.0f }, row1{ 0.0f, 1.0f, 0.0f }, row2{ 0.0f, 0.0f, 1.0f };
		const Vec3 d = character_light_view_direction(l, row0, row2);
		check3(bf3::core::to_array(d), { 0.0f, -0.34202f, 0.93969f }, 2e-5f, "T1 identity view d = case A");
		const ProbeRows rows = character_light_frame_rows(l, row0, row2);
		const Rows case_a{ { { 0.0f, 0.053218f, -0.146216f, 0.120527f },
				{ 0.0f, 0.108588f, -0.298344f, 0.245928f }, { 0.0f, 0.114654f, -0.315009f, 0.259665f },
				{ 1.0f, 1.0f, 1.0f, 1.0f } } };
		check_rows(rows, case_a, 2e-6f, "T1 / V3 case A rows");
		// SOURCE: notes R21-EN-charaxes T4 and its checker: d . row2 = cos a, d . row1 = -sin a, d . row0 = 0.
		CHECK(bf3::core::vec::dot(d, row2) == doctest::Approx(0.9396926f).epsilon(1e-5));
		CHECK(bf3::core::vec::dot(d, row1) == doctest::Approx(-0.3420201f).epsilon(1e-5));
		CHECK(std::fabs(bf3::core::vec::dot(d, row0)) < 1e-6f);
		// SOURCE: notes R21-EN-charaxes T2: a camera looking along +X with up +Y, rows row0 (0,0,1), row2 (-1,0,0).
		const Vec3 d2 = character_light_view_direction(l, { 0.0f, 0.0f, 1.0f }, { -1.0f, 0.0f, 0.0f });
		check3(bf3::core::to_array(d2), { -0.93969f, -0.34202f, 0.0f }, 2e-5f, "T2 yaw-90 d");
		const Rows t2_rows{ { { 0.146216f, 0.053218f, 0.0f, 0.120527f }, { 0.298344f, 0.108588f, 0.0f, 0.245928f },
				{ 0.315009f, 0.114654f, 0.0f, 0.259665f }, { 1.0f, 1.0f, 1.0f, 1.0f } } };
		check_rows(character_light_frame_rows(l, { 0.0f, 0.0f, 1.0f }, { -1.0f, 0.0f, 0.0f }), t2_rows, 2e-6f,
				"T2 rows");
		// SOURCE: notes R21-EN-charaxes T3: a camera pitched up 30 degrees, rows row0 (1,0,0), row2 (0,-0.5,0.866025).
		const Vec3 d3 = character_light_view_direction(l, { 1.0f, 0.0f, 0.0f }, { 0.0f, -0.5f, 0.866025f });
		check3(bf3::core::to_array(d3), { 0.0f, -0.76604f, 0.64279f }, 2e-5f, "T3 pitch-up 30 d");
		// SOURCE: notes R21-EN-charaxes T5: lock off uses TopLightDirX 122.945 / TopLightDirY 0, d = (0.839, 0, -0.544).
		CharacterLighting unlocked = l;
		unlocked.lock_to_camera_direction = false;
		check3(bf3::core::to_array(character_light_view_direction(unlocked, row0, row2)), { 0.839f, 0.0f, -0.544f }, 2e-3f,
				"T5 unlocked d");
		CHECK(character_light_view_direction(unlocked, { 9.0f, 0.0f, 0.0f }, { 0.0f, 5.0f, 0.0f }) ==
				character_light_view_direction(unlocked, row0, row2));
		// SOURCE: notes R21-EN-charaxes C7 and its checker: character term alone, +row2 is the dark side.
		check3(raw_irradiance(rows, row2), { -0.02569f, -0.05242f, -0.05534f }, 2e-5f, "C7 +row2 dark side");
		check3(raw_irradiance(rows, { -row2.x, -row2.y, -row2.z }), { 0.26674f, 0.54427f, 0.57467f }, 2e-5f,
				"C7 -row2 bright side");
		check3(raw_irradiance(rows, row1), { 0.17375f, 0.35452f, 0.37432f }, 2e-5f, "C7 up");
		check3(raw_irradiance(rows, { 0.0f, -1.0f, 0.0f }), { 0.06731f, 0.13734f, 0.14501f }, 2e-5f, "C7 down");
		check3(raw_irradiance(rows, row0), { 0.12053f, 0.24593f, 0.25966f }, 2e-5f, "C7 perpendicular");
		// SOURCE: notes R17-EN-dynprobe-shading S1 / R21-EN-charaxes C7: closed form 0.572057 (Top - Bottom) (d . n) +
		// 0.443114 (Top + Bottom).
		const float c_top = 0.572057f, c_sum = 0.443114f;
		for (const Vec3 &n : { Vec3{ 0.0f, 1.0f, 0.0f }, Vec3{ 0.0f, -1.0f, 0.0f }, Vec3{ 0.0f, 0.0f, 1.0f },
					 Vec3{ 0.6f, 0.0f, 0.8f }, d, Vec3{ -d.x, -d.y, -d.z } }) {
			std::array<float, 3> closed{};
			const float dn = bf3::core::vec::dot(d, n);
			for (size_t c = 0; c < 3; ++c) {
				closed[c] = c_top * (l.top_light[c] - l.bottom_light[c]) * dn + c_sum * (l.top_light[c] + l.bottom_light[c]);
			}
			check3(raw_irradiance(rows, n), closed, 2e-5f, "closed form");
		}
	}

	TEST_CASE("render.dynprobe.unit: R21-EN-charaxes TV3 and R17 S3: 3p soldiers add the character rows to the probe, "
			  "1p on MP_007 stays bare, and the Add/Blend gates") {
		const CharacterLighting l = mp007_character_light();
		const ProbeRows rows = character_light_frame_rows(l, { 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f });
		// SOURCE: notes R17-EN-dynprobe-vectors V1: probe rows at MP_007 spawn point 6.
		const ProbeRows spot6{ { { 0.006648f, 0.044727f, -0.019326f, 0.159612f },
				{ -0.000598f, 0.039183f, 0.010220f, 0.174387f }, { -0.005575f, 0.077902f, 0.038144f, 0.134562f },
				{ -0.042379f, 0.424497f, -0.009180f, 0.519031f } } };
		const ProbeRows applied = combine_character_light(spot6, rows, l, true, false);
		CHECK_FALSE(applied == spot6);
		CHECK(applied[3] == spot6[3]);
		for (size_t c = 0; c < 3; ++c) {
			for (size_t k = 0; k < 4; ++k) {
				CHECK(applied[c][k] == doctest::Approx(spot6[c][k] + rows[c][k]));
			}
		}
		check3(probe_irradiance(applied, { 0.0f, 1.0f, 0.0f }), { 0.37808f, 0.56809f, 0.58678f }, 2e-5f,
				"V3 case A spot 6 up");
		// SOURCE: notes R17-EN-dynprobe-shading TV3 and R21-EN-charaxes T8: local 1p on MP_007 (FirstPersonEnable
		// false) keeps the bare probe; the same 3p soldier takes the character light.
		CHECK(combine_character_light(spot6, rows, l, true, true) == spot6);
		CHECK(combine_character_light(spot6, rows, l, false, false) == spot6);
		CharacterLighting first_person = l;
		first_person.first_person_enable = true;
		CHECK(combine_character_light(spot6, rows, first_person, true, true) == applied);
		CharacterLighting off = l;
		off.character_light_enable = false;
		CHECK(combine_character_light(spot6, rows, off, true, false) == spot6);
		CharacterLighting blend = l;
		blend.mode = CharacterLightingMode::Blend;
		blend.blend_factor = 0.25f;
		const ProbeRows blended = combine_character_light(spot6, rows, blend, true, false);
		CHECK(blended[3][3] == doctest::Approx(0.75f * spot6[3][3]));
		for (size_t c = 0; c < 3; ++c) {
			for (size_t k = 0; k < 4; ++k) {
				CHECK(blended[c][k] == doctest::Approx(0.75f * spot6[c][k] + 0.25f * rows[c][k]));
			}
		}
		blend.blend_factor = -1.0f;
		CHECK(combine_character_light(spot6, rows, blend, true, false) == spot6);
		blend.blend_factor = 2.0f;
		const ProbeRows full = combine_character_light(spot6, rows, blend, true, false);
		for (size_t c = 0; c < 3; ++c) {
			for (size_t k = 0; k < 4; ++k) {
				CHECK(full[c][k] == doctest::Approx(rows[c][k]));
			}
		}
		CHECK(full[3] == ProbeRows{}.at(3));
	}

	TEST_CASE("render.dynprobe.unit: R21-EN-charaxes TV7: a soldier's slot position follows the posed skeleton's key-1 "
			  "bone, else the soldier origin") {
		std::vector<anim::Bone> bones(3);
		bones[0].name = "Reference";
		bones[1].name = "Hips";
		bones[1].parent = 0;
		bones[1].rest = anim::Xform{ anim::Quat{}, anim::Vec3{ 0.0f, 1.0f, 0.0f } };
		bones[2].name = "Spine";
		bones[2].parent = 1;
		bones[2].rest = anim::Xform{ anim::Quat{}, anim::Vec3{ 0.0f, 0.2f, 0.0f } };
		anim::Skeleton rig = *anim::Skeleton::make(bones);
		const int32_t hips_joint = rig.find("Hips");
		REQUIRE(hips_joint == 1);
		const anim::Xform root{ anim::quat_axis_angle(anim::Vec3{ 0.0f, 1.0f, 0.0f }, 1.5707963f),
			anim::Vec3{ 10.0f, 20.0f, 30.0f } };
		const anim::Vec3 origin = root.t;
		std::vector<anim::Xform> model;
		anim::model_pose(rig, anim::rest_pose(rig), model);
		anim::Vec3 at{};
		REQUIRE(anim::bone_world_position(root, model, hips_joint, at));
		const anim::Vec3 standing = anim::xform_mul(root, model[size_t(hips_joint)]).t;
		CHECK(anim::vec_dist(at, standing) < 1e-5);
		CHECK(at.y == doctest::Approx(21.0f).epsilon(1e-5));
		anim::LocalPose crouch = anim::rest_pose(rig);
		crouch.joints[size_t(hips_joint)].t = anim::Vec3{ 0.1f, 0.55f, -0.2f };
		anim::model_pose(rig, crouch, model);
		REQUIRE(anim::bone_world_position(root, model, hips_joint, at));
		const anim::Vec3 crouched = anim::xform_mul(root, model[size_t(hips_joint)]).t;
		CHECK(anim::vec_dist(at, crouched) < 1e-5);
		CHECK(anim::vec_dist(at, standing) > 0.3);
		anim::LocalPose prone = anim::rest_pose(rig);
		prone.joints[size_t(hips_joint)].t = anim::Vec3{ 0.3f, 0.25f, 0.5f };
		anim::model_pose(rig, prone, model);
		const anim::Vec3 old = at;
		REQUIRE(anim::bone_world_position(root, model, hips_joint, at));
		CHECK(anim::vec_dist(at, old) > 0.3);
		const anim::Vec3 fallback = origin;
		at = fallback;
		CHECK_FALSE(anim::bone_world_position(root, model, rig.find("NoSuchBone"), at));
		CHECK_FALSE(anim::bone_world_position(root, {}, hips_joint, at));
		CHECK(anim::vec_dist(at, fallback) < 1e-6);
	}

	TEST_CASE("render.dynprobe.unit: every lit dynamic look variant takes its object's probe through target 3 in "
			  "place of Godot's sky ambient") {
		size_t lit = 0, kept = 0, flagged = 0;
		for (int alpha = 0; alpha < 3; ++alpha) {
			for (const bool double_sided : { false, true }) {
				for (const bool viewmodel : { false, true }) {
					const std::string code = object_probe_look_code(alpha, double_sided, viewmodel);
					CHECK(uses_light_pass(code));
					CHECK(code.find(light_pass_hemisphere()) != std::string::npos);
					CHECK(code.find(kLookLightMapVariant) == std::string::npos);
					if (alpha == 2) {
						CHECK_FALSE(replaces_sky_ambient(code));
						continue;
					}
					++lit;
					const bool target3 = replaces_sky_ambient(code);
					kept += target3 ? 0 : 1;
					for (const std::string_view row : kObjectProbeInstance) {
						CHECK_MESSAGE(code.find("instance uniform vec4 " + std::string(row)) != std::string::npos,
								"variant ", alpha, double_sided, viewmodel, " reads ", row);
					}
					const bool flag = code.find("bf3_sl_own = " + std::string(kLightMapOffsetInstance) +
											  ".w > 0.5 || ") != std::string::npos;
					flagged += flag ? 1 : 0;
					CHECK_MESSAGE(
							flag, "variant ", alpha, double_sided, viewmodel, " draws a flagged zero record as zero");
				}
			}
		}
		std::printf("render.dynprobe.unit: %zu lit dynamic look variants, %zu keep Godot's sky ambient, %zu draw a "
					"flagged zero record as zero\n",
				lit, kept, flagged);
		CHECK(lit == 8);
		CHECK(kept == 0);
		CHECK(flagged == 8);
		CHECK(surface_light_fragment(kSurfaceLightNormal, true, kLookLightMapVariant).find(".w > 0.5 || ") ==
				std::string::npos);
		// SOURCE: notes R17-EN-dynprobe-update U7 and its checker K5: translated programs take the record flag so an
		// unsampled owner's all-zero rows draw zero rather than the global probe.
		const std::string flagged_fragment = surface_light_fragment(kSurfaceLightNormal, false, {}, true);
		CHECK(flagged_fragment.find("bf3_sl_own = " + std::string(kLightMapOffsetInstance) + ".w > 0.5 || ") !=
				std::string::npos);
	}
}

TEST_SUITE("render-dynprobe") {
	TEST_CASE("render.dynprobe: R17-EN-dynprobe-vectors: a soldier's slot at MP_007 ConquestLarge0 spawn points 6 and "
			  "8 and the ambient it gives, with the level's character light") {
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
		bf3::core::Result<GlobalProbe> global = read_global_probe((*level)->db(), **world, (*level)->mount());
		REQUIRE(global.ok());
		CHECK(global->probe_jobs);
		CHECK_FALSE(global->probe_force_update);
		bf3::core::Result<ProbeField> field = read_probe_field(*global, (*level)->mount());
		REQUIRE(field.ok());
		REQUIRE(field->on);
		bf3::core::Result<bf3::core::level::LevelSpawns> spawns = bf3::core::level::read_level_spawns(**world);
		REQUIRE(spawns.ok());
		REQUIRE(spawns->points.size() > 8);

		// SOURCE: notes R17-EN-dynprobe-vectors V1, V2 and checker K1, K3: the spawn points, the slot rows and the
		// probe-only E at up, down and sun-facing normals, and O . (n, 1).
		struct Spot {
			const char *name;
			size_t point;
			Vec3 at;
			int team;
			Rows rows;
			std::array<std::array<float, 3>, 3> e;
			std::array<float, 3> sky;
		};
		const Spot spots[] = {
			{ "V1 spawn point 6", 6, { 6.127f, 141.002f, 762.140f }, 1,
					{ { { 0.006648f, 0.044727f, -0.019326f, 0.159612f },
							{ -0.000598f, 0.039183f, 0.010220f, 0.174387f },
							{ -0.005575f, 0.077902f, 0.038144f, 0.134562f },
							{ -0.042379f, 0.424497f, -0.009180f, 0.519031f } } },
					{ { { 0.20434f, 0.21357f, 0.21246f }, { 0.11489f, 0.13520f, 0.05666f },
							{ 0.19459f, 0.18334f, 0.13802f } } },
					{ 0.94353f, 0.09453f, 0.67033f } },
			{ "V2 spawn point 8", 8, { 190.674f, 174.003f, -331.974f }, 2,
					{ { { 0.001216f, 0.015304f, -0.015489f, 0.203626f },
							{ -0.003510f, 0.014072f, 0.013307f, 0.214755f },
							{ -0.007750f, 0.040151f, 0.042555f, 0.189982f },
							{ 0.011830f, 0.423646f, 0.008220f, 0.537578f } } },
					{ { { 0.21893f, 0.22883f, 0.23013f }, { 0.18832f, 0.20068f, 0.14983f },
							{ 0.22064f, 0.20962f, 0.17383f } } },
					{ 0.96122f, 0.11393f, 0.71231f } },
		};
		const Vec3 normals[3] = { { 0.0f, 1.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, { 0.64591f, 0.40694f, -0.64591f } };
		ProbeSlots slots(&*field, ProbeSlotSettings{ global->probe_jobs, global->probe_force_update });
		std::vector<ProbeSlotHandle> handles;
		for (const Spot &s : spots) {
			const bf3::core::level::SpawnPointDef &p = spawns->points[s.point];
			const Vec3 at{ p.transform.trans[0], p.transform.trans[1], p.transform.trans[2] };
			CHECK(p.team == s.team);
			CHECK(std::fabs(at.x - s.at.x) < 1e-3f);
			CHECK(std::fabs(at.y - s.at.y) < 1e-3f);
			CHECK(std::fabs(at.z - s.at.z) < 1e-3f);
			handles.push_back(slots.allocate(at, kDynamicProbeRadius, ProbeSlotKind::Interpolated));
		}
		const ProbeSlotFrame frame = slots.update({});
		CHECK(frame.sampled == 2);
		ProbeRows spot6{};
		for (size_t i = 0; i < std::size(spots); ++i) {
			const Spot &s = spots[i];
			const ProbeRows &rows = slots.rows(handles[i]);
			check_rows(rows, s.rows, 2e-6f, s.name);
			for (size_t n = 0; n < 3; ++n) {
				const std::array<float, 3> e = probe_irradiance(rows, normals[n]);
				const std::array<float, 3> stored = target3_round_trip(e);
				check3(e, s.e[n], 1e-5f, s.name);
				const float o =
						rows[3][0] * normals[n].x + rows[3][1] * normals[n].y + rows[3][2] * normals[n].z + rows[3][3];
				CHECK_MESSAGE(std::fabs(o - s.sky[n]) <= 1e-5f, s.name, " O . (n, 1) at normal ", n);
				std::printf("render.dynprobe %s normal %zu: E (%.5f, %.5f, %.5f), through target 3 (%.5f, %.5f, %.5f), "
							"O . (n, 1) %.5f\n",
						s.name, n, double(e[0]), double(e[1]), double(e[2]), double(stored[0]), double(stored[1]),
						double(stored[2]), double(o));
			}
			if (i == 0) {
				spot6 = rows;
			}
		}

		bf3::core::Result<LookEnvironment> env = read_look_environment((*level)->db(), **world);
		REQUIRE(env.ok());
		// SOURCE: notes R17-EN-dynprobe-shading Data fields and R17-EN-dynprobe-vectors checker K2: MP_007's
		// CharacterLighting.
		const CharacterLighting &l = env->base.character_lighting;
		CHECK(env->base.character);
		CHECK(l.character_light_enable);
		CHECK_FALSE(l.first_person_enable);
		CHECK(l.mode == CharacterLightingMode::Add);
		CHECK(l.blend_factor == doctest::Approx(1.0f));
		check3(bf3::core::to_array(l.top_light), { 0.0f, 0.0f, 0.0f }, 0.0f, "TopLight");
		check3(bf3::core::to_array(l.bottom_light), { 0.272f, 0.555f, 0.586f }, 1e-6f, "BottomLight");
		CHECK(l.lock_to_camera_direction);
		CHECK(l.camera_up_rotation == doctest::Approx(20.0f));
		CHECK(l.top_light_dir_x == doctest::Approx(122.945f));
		CHECK(l.top_light_dir_y == doctest::Approx(0.0f));

		// SOURCE: notes R21-EN-charaxes C4, T1 and its checker: case A (identity view rows row0 (1,0,0), row2 (0,0,1))
		// is retail; case B is the opposite direction, not a camera basis.
		const Vec3 d = character_light_view_direction(l, { 1.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 1.0f });
		check3(bf3::core::to_array(d), { 0.0f, -0.34202f, 0.93969f }, 2e-5f, "V3 case A d");
		const ProbeRows case_a = combine_character_light(spot6, character_light_rows(l, d), l, true, false);
		const ProbeRows case_b =
				combine_character_light(spot6, character_light_rows(l, { -d.x, -d.y, -d.z }), l, true, false);
		check3(probe_irradiance(case_a, normals[0]), { 0.37808f, 0.56809f, 0.58678f }, 2e-5f, "V3 case A spot 6 up");
		check3(probe_irradiance(case_a, normals[1]), { 0.18219f, 0.27254f, 0.20167f }, 2e-5f, "V3 case A spot 6 down");
		check3(probe_irradiance(case_a, normals[2]), { 0.43122f, 0.66617f, 0.64781f }, 2e-5f, "V3 case A spot 6 sun");
		check3(probe_irradiance(case_a, { 0.0f, 0.0f, 1.0f }), { 0.11460f, 0.13219f, 0.11736f }, 2e-5f,
				"V3 case A spot 6 +z");
		check3(probe_irradiance(case_a, { 0.0f, 0.0f, -1.0f }), { 0.44568f, 0.70844f, 0.67109f }, 2e-5f,
				"V3 case A spot 6 -z");
		check3(probe_irradiance(case_b, normals[0]), { 0.27165f, 0.35091f, 0.35748f }, 2e-5f, "opposite d spot 6 up");
		check3(probe_irradiance(case_b, { 0.0f, 0.0f, -1.0f }), { 0.15325f, 0.11175f, 0.04107f }, 2e-5f,
				"opposite d spot 6 -z");
		const ProbeRows spot8 = slots.rows(handles[1]);
		const ProbeRows case_a8 = combine_character_light(spot8, character_light_rows(l, d), l, true, false);
		check3(probe_irradiance(case_a8, normals[0]), { 0.39267f, 0.58334f, 0.60445f }, 2e-5f, "V3 case A spot 8 up");
		check3(probe_irradiance(case_a8, normals[1]), { 0.25563f, 0.33802f, 0.29484f }, 2e-5f,
				"V3 case A spot 8 down");
		check3(probe_irradiance(case_a8, normals[2]), { 0.45727f, 0.69244f, 0.68362f }, 2e-5f, "V3 case A spot 8 sun");
		check3(probe_irradiance(case_a8, { 0.0f, 0.0f, 1.0f }), { 0.16245f, 0.17565f, 0.17719f }, 2e-5f,
				"V3 case A spot 8 +z");
		check3(probe_irradiance(case_a8, { 0.0f, 0.0f, -1.0f }), { 0.48586f, 0.74572f, 0.72210f }, 2e-5f,
				"V3 case A spot 8 -z");
		CHECK(combine_character_light(spot6, character_light_rows(l, d), l, true, true) == spot6);
	}
}
