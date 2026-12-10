#include <doctest/doctest.h>

#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/spawn_points.h"
#include "bf3/core/level/world.h"
#include "bf3/render/light_probe.h"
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
	TEST_CASE("render.dynprobe.unit: a slot is zero until its first visible frame, is re-sampled on every position "
			  "update and keeps its value while culled") {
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
		CHECK(f.sampled == 1);
		CHECK(slots.revision(a) == sampled);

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
}

TEST_SUITE("render-dynprobe") {
	TEST_CASE("render.dynprobe: R17-EN-dynprobe-vectors: a soldier's slot at MP_007 ConquestLarge0 spawn points 6 and "
			  "8 and the ambient it gives") {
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
		}
	}
}
