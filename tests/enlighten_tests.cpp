#include "bf3/core/res/enlighten.h"
#include "bf3/core/superbundle_mount.h"
#include "bf3/core/util/text.h"
#include "test_support.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace bf3;
using namespace bf3::core;
using namespace bf3::core::res;

namespace {

struct Blob {
	std::vector<uint8_t> bytes;

	void u8(uint8_t p_v) { bytes.push_back(p_v); }
	void u32(uint32_t p_v) {
		for (int i = 0; i < 4; ++i) {
			bytes.push_back(uint8_t(p_v >> (8 * i)));
		}
	}
	void f32(float p_v) { u32(std::bit_cast<uint32_t>(p_v)); }
	void text(const char *p_text) { bytes.insert(bytes.end(), p_text, p_text + std::strlen(p_text) + 1); }
	void zeros(size_t p_n) { bytes.insert(bytes.end(), p_n, 0); }
	Bytes view() const { return Bytes(bytes.data(), bytes.size()); }
};

Blob static_database(uint32_t p_probes) {
	Blob b;
	b.u8(1);
	b.u32(1024);
	b.u32(512);
	b.u32(p_probes);
	for (uint32_t p = 0; p < p_probes; ++p) {
		for (int f = 0; f < 16; ++f) {
			b.f32(float(p) + float(f) * 0.01f);
		}
	}
	return b;
}

Blob database(uint8_t p_dynamic) {
	Blob b;
	b.u8(1);
	b.u8(p_dynamic);
	b.u32(512);
	b.u32(1024);
	b.u32(2);
	b.text("Levels/Test/Lighting/Enlightensystem0");
	b.text("Levels/Test/Lighting/Enlightensystem1");
	b.u32(1);
	b.zeros(48);
	b.u32(2);
	b.zeros(2 * 88);
	b.u32(2);
	b.text("Levels/Test/Lighting/EnlightenprobeSet0");
	b.text("Levels/Test/Lighting/EnlightenprobeSet1");
	b.u32(26);
	b.u8(0);
	return b;
}

// SOURCE: notes R14-EN-probe-vectors PV1: MP_007's global probe, mp_forest_static record 0, rows R, G, B and O.
constexpr std::array<std::array<float, 4>, 4> kPv1{ { { 0.022832016f, -0.034511145f, -0.018697711f, 0.27968410f },
		{ 0.014317766f, -0.055535208f, 0.014781088f, 0.31800905f },
		{ 0.0064185443f, -0.014978863f, 0.046775248f, 0.28460106f },
		{ -0.0000088f, -0.0000002f, -0.0002114f, 1.1547014f } } };

}

TEST_SUITE("res_enlighten_unit") {
	TEST_CASE("enlighten: a static database is its header and 64-byte probe records") {
		const Blob b = static_database(3);
		StaticEnlightenDatabase s;
		REQUIRE(StaticEnlightenDatabase::parse(b.view(), s).ok());
		CHECK(s.valid);
		CHECK(s.size_a == 1024);
		CHECK(s.size_b == 512);
		REQUIRE(s.probes.size() == 3);
		CHECK(s.probes[2][0][0] == 2.0f);
		CHECK(s.probes[2][3][3] == doctest::Approx(2.15f));
		Blob shorter = b;
		shorter.bytes.pop_back();
		CHECK_FALSE(StaticEnlightenDatabase::parse(shorter.view(), s).ok());
		Blob invalid;
		invalid.u8(0);
		REQUIRE(StaticEnlightenDatabase::parse(invalid.view(), s).ok());
		CHECK_FALSE(s.valid);
		CHECK(s.probes.empty());
	}

	TEST_CASE("enlighten: a database lists its probe sets in order and the probe count after them") {
		const Blob b = database(0);
		EnlightenDatabase d;
		REQUIRE(EnlightenDatabase::parse(b.view(), d).ok());
		CHECK(d.valid);
		CHECK_FALSE(d.dynamic);
		CHECK(d.terrain_tiles.size() == 1);
		CHECK(d.mesh_instances.size() == 2);
		REQUIRE(d.probe_sets.size() == 2);
		CHECK(d.probe_sets[0] == "Levels/Test/Lighting/EnlightenprobeSet0");
		CHECK(d.probe_count == 26);
		Blob trailing = b;
		trailing.u8(0);
		CHECK_FALSE(EnlightenDatabase::parse(trailing.view(), d).ok());
		Blob dynamic = database(1);
		dynamic.u32(7);
		REQUIRE(EnlightenDatabase::parse(dynamic.view(), d).ok());
		CHECK(d.dynamic);
		Blob cut = b;
		cut.bytes.resize(cut.bytes.size() - 8);
		CHECK_FALSE(EnlightenDatabase::parse(cut.view(), d).ok());
	}

	TEST_CASE("enlighten: a probe set's count and start sit at bytes 180 and 184") {
		Blob b;
		b.zeros(180);
		b.u32(25);
		b.u32(5);
		b.zeros(24);
		EnlightenProbeSet p;
		REQUIRE(EnlightenProbeSet::parse(b.view(), p).ok());
		CHECK(p.count == 25);
		CHECK(p.start == 5);
		CHECK(p.cells.empty());
		b.bytes.resize(186);
		CHECK_FALSE(EnlightenProbeSet::parse(b.view(), p).ok());
	}

	TEST_CASE("enlighten: a grid set's cell table and a list set's positions sit where bytes 192 and 200 point") {
		Blob grid;
		for (int m = 0; m < 2; ++m) {
			for (int f = 0; f < 16; ++f) {
				grid.f32(f % 5 == 0 ? 1.0f : 0.0f);
			}
		}
		for (float v : { -0.5f, -0.5f, -0.5f, 0.0f, 0.5f, 0.5f, 0.5f, 0.0f }) {
			grid.f32(v);
		}
		grid.f32(1.0f);
		grid.u32(2);
		grid.u32(1);
		grid.u32(1);
		grid.u32(3);
		grid.u32(2);
		grid.u32(7);
		grid.u8(0);
		grid.u8(1);
		grid.zeros(2);
		grid.u32(208);
		grid.u32(0);
		grid.zeros(8);
		grid.u32(1);
		grid.u32(0);
		EnlightenProbeSet p;
		REQUIRE(EnlightenProbeSet::parse(grid.view(), p).ok());
		CHECK(p.blend_distance == 1.0f);
		CHECK(p.grid == std::array<uint32_t, 3>{ 2, 1, 1 });
		CHECK(p.priority == 3);
		CHECK(p.always_valid);
		CHECK_FALSE(p.list);
		CHECK(p.cells == std::vector<uint32_t>{ 1, 0 });
		CHECK(p.box_max.x == 0.5f);
		CHECK(p.world_to_local[1][1] == 1.0f);
		Blob outside = grid;
		outside.bytes[208] = 2;
		CHECK_FALSE(EnlightenProbeSet::parse(outside.view(), p).ok());
		Blob list = grid;
		list.bytes[188] = 1;
		list.bytes[200] = 208;
		list.bytes.resize(236);
		CHECK_FALSE(EnlightenProbeSet::parse(list.view(), p).ok());
		list.bytes.resize(240);
		REQUIRE(EnlightenProbeSet::parse(list.view(), p).ok());
		CHECK(p.list);
		CHECK(p.positions.size() == 2);
	}
}

TEST_SUITE("res_enlighten") {
	TEST_CASE("enlighten: MP_007's static database, database and probe sets against R14-EN-probe-data and PV1") {
		test::Mounted *m = test::shared_mount_or_skip();
		if (m == nullptr) {
			return;
		}
		Result<LevelMount> mount = m->install->mount_superbundle("Win32/Levels/MP_007/MP_007");
		REQUIRE(mount.ok());
		REQUIRE(mount->load_all_bundles().ok());
		Result<StaticEnlightenDatabase> s =
				load_static_enlighten_database(*mount, "levels/mp_007/lighting/mp_forest_static");
		REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
		Result<EnlightenDatabase> d = load_enlighten_database(*mount, "levels/mp_007/lighting/enlighten");
		REQUIRE_MESSAGE(d.ok(), (d.ok() ? std::string() : d.error().message));
		std::printf("core.res.enlighten MP_007: static valid %d, %u x %u, %zu probes; database dynamic %d, %zu probe "
					"sets (first %s), %u probes\n",
				int(s->valid), s->size_a, s->size_b, s->probes.size(), int(d->dynamic), d->probe_sets.size(),
				d->probe_sets.empty() ? "-" : d->probe_sets.front().c_str(), d->probe_count);
		// SOURCE: notes R14-EN-probe-data TV1 to TV3: header 1, 1024, 512, 1952; database not dynamic with 153 probe
		// sets and 1952 probes; set 0 count 1 at 0, set 5 count 25 at 5, set 150 count 49 at 1861.
		CHECK(s->valid);
		CHECK(s->size_a == 1024);
		CHECK(s->size_b == 512);
		CHECK(s->probes.size() == 1952);
		CHECK(d->valid);
		CHECK_FALSE(d->dynamic);
		CHECK(d->probe_sets.size() == 153);
		CHECK(d->probe_count == 1952);
		REQUIRE(d->probe_sets.size() > 150);
		CHECK(d->probe_sets[0] == "Levels/MP_007/Lighting/EnlightenprobeSet0");
		const std::pair<size_t, std::pair<uint32_t, uint32_t>> sets[] = { { 0, { 1, 0 } }, { 5, { 25, 5 } },
			{ 150, { 49, 1861 } } };
		for (const auto &[index, expected] : sets) {
			Result<EnlightenProbeSet> p = load_enlighten_probe_set(*mount, to_lower_ascii(d->probe_sets[index]));
			REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
			CHECK_MESSAGE(p->count == expected.first, "set ", index);
			CHECK_MESSAGE(p->start == expected.second, "set ", index);
		}
		// SOURCE: notes R15-EN-surfaces checker C7, R15-EN-vectors V1 and V2: 28 tiles of UvTransform (0.058594, 0, 0,
		// 0.029297), tile 14 at [0, 1024]; 591 entries of 39 GUIDs, the first the rock's (V2 rows, UV transform).
		REQUIRE(d->terrain_tiles.size() == 28);
		for (const EnlightenTerrainTile &t : d->terrain_tiles) {
			CHECK(t.uv_transform[0] == doctest::Approx(0.058594f).epsilon(1e-5));
			CHECK(t.uv_transform[3] == doctest::Approx(0.029297f).epsilon(1e-5));
		}
		const EnlightenTerrainTile &tile = d->terrain_tiles[14];
		CHECK(tile.min.x == 0.0f);
		CHECK(tile.max.z == 1024.0f);
		CHECK(tile.uv_translation[0] == doctest::Approx(0.446289f).epsilon(1e-5));
		CHECK(tile.uv_translation[1] == doctest::Approx(0.582520f).epsilon(1e-5));
		REQUIRE(d->mesh_instances.size() == 591);
		std::vector<Guid> guids;
		for (const EnlightenMeshInstance &e : d->mesh_instances) {
			if (std::find(guids.begin(), guids.end(), e.mesh) == guids.end()) {
				guids.push_back(e.mesh);
			}
		}
		CHECK(guids.size() == 39);
		const EnlightenMeshInstance &rock = d->mesh_instances.front();
		CHECK(rock.rows[0].x == doctest::Approx(-0.4163f).epsilon(1e-3));
		CHECK(rock.rows[2].z == doctest::Approx(1.0793f).epsilon(1e-3));
		CHECK(rock.rows[3].x == doctest::Approx(-583.1993f).epsilon(1e-6));
		CHECK(rock.rows[3].z == doctest::Approx(-719.3616f).epsilon(1e-6));
		CHECK(rock.uv_transform[0] == doctest::Approx(0.046875f).epsilon(1e-5));
		CHECK(rock.uv_transform[3] == doctest::Approx(0.027344f).epsilon(1e-4));
		CHECK(rock.uv_translation[1] == doctest::Approx(0.683594f).epsilon(1e-5));
		// SOURCE: notes R15-EN-object-probe checker C11: set 0 a list set of the global probe, set 150 a 5 x 2 x 5 grid
		// at priority 2 and blend 1 m over the local box [-0.5, 0.5], cells 32 and 33 on record 32.
		Result<EnlightenProbeSet> global = load_enlighten_probe_set(*mount, to_lower_ascii(d->probe_sets[0]));
		REQUIRE(global.ok());
		CHECK(global->list);
		CHECK(global->positions.size() == 1);
		Result<EnlightenProbeSet> volume = load_enlighten_probe_set(*mount, to_lower_ascii(d->probe_sets[150]));
		REQUIRE(volume.ok());
		CHECK_FALSE(volume->list);
		CHECK(volume->grid == std::array<uint32_t, 3>{ 5, 2, 5 });
		CHECK(volume->priority == 2);
		CHECK(volume->blend_distance == 1.0f);
		CHECK(volume->box_min.x == -0.5f);
		CHECK(volume->box_max.z == 0.5f);
		REQUIRE(volume->cells.size() == 50);
		CHECK(volume->cells[32] == 32);
		CHECK(volume->cells[33] == 32);
		CHECK(volume->cells[49] == 48);
		REQUIRE(!s->probes.empty());
		for (size_t row = 0; row < 4; ++row) {
			for (size_t c = 0; c < 4; ++c) {
				CHECK_MESSAGE(std::fabs(s->probes[0][row][c] - kPv1[row][c]) <= 5e-7f, "PV1 row ", row, " lane ", c);
			}
		}
	}
}
