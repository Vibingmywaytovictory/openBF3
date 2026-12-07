#include "bf3/core/res/enlighten.h"
#include "bf3/core/superbundle_mount.h"
#include "bf3/core/util/text.h"
#include "test_support.h"

#include <doctest/doctest.h>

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
		b.zeros(8);
		EnlightenProbeSet p;
		REQUIRE(EnlightenProbeSet::parse(b.view(), p).ok());
		CHECK(p.count == 25);
		CHECK(p.start == 5);
		b.bytes.resize(186);
		CHECK_FALSE(EnlightenProbeSet::parse(b.view(), p).ok());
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
		REQUIRE(!s->probes.empty());
		for (size_t row = 0; row < 4; ++row) {
			for (size_t c = 0; c < 4; ++c) {
				CHECK_MESSAGE(std::fabs(s->probes[0][row][c] - kPv1[row][c]) <= 5e-7f, "PV1 row ", row, " lane ", c);
			}
		}
	}
}
