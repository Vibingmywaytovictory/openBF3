#include <doctest/doctest.h>

#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/install_snapshot.h"
#include "bf3/render/viewmodel_set.h"
#include "bf3/render/weapon_detail.h"
#include "test_support.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

using namespace bf3;

namespace {

constexpr const char *kDetailLevel = "Win32/Levels/MP_Subway/MP_Subway";
constexpr float kDetailReach = 0.004f;

std::array<double, 3> at(const std::vector<float> &p_values, int32_t p_vertex) {
	const size_t i = size_t(p_vertex) * 3;
	return { p_values[i], p_values[i + 1], p_values[i + 2] };
}

void check_detail(const render::PreparedMesh &p_plain, const render::PreparedMesh &p_detailed) {
	CAPTURE(p_plain.name);
	REQUIRE(p_plain.surfaces.size() == p_detailed.surfaces.size());
	CHECK(p_detailed.triangles > p_plain.triangles * 3);
	size_t vertices = 0, triangles = 0, changed = 0;
	for (size_t s = 0; s < p_plain.surfaces.size(); ++s) {
		const render::PreparedSurface &a = p_plain.surfaces[s], &b = p_detailed.surfaces[s];
		CHECK(a.material_name == b.material_name);
		CHECK(a.material_index == b.material_index);
		vertices += b.vertex_count();
		triangles += b.indices.size() / 3;
		if (a.indices.size() == b.indices.size()) {
			CHECK(a.positions == b.positions);
			continue;
		}
		++changed;
		const size_t n = b.vertex_count();
		REQUIRE(b.normals.size() == n * 3);
		REQUIRE(b.uv0.size() == n * 2);
		CHECK(b.tangents.size() == (a.tangents.empty() ? 0 : n * 4));
		REQUIRE(b.bones.size() == (a.bones.empty() ? 0 : n * 4));
		REQUIRE(b.weights.size() == b.bones.size());
		CHECK(std::ranges::all_of(b.positions, [](float p_v) { return std::isfinite(p_v); }));
		const auto [uv_low, uv_high] = std::ranges::minmax(a.uv0);
		CHECK(std::ranges::all_of(b.uv0, [&](float p_v) { return p_v >= uv_low - 0.01f && p_v <= uv_high + 0.01f; }));
		for (size_t k = 0; k < 3; ++k) {
			CHECK(b.aabb_min[k] == doctest::Approx(a.aabb_min[k]).epsilon(kDetailReach).scale(1));
			CHECK(b.aabb_max[k] == doctest::Approx(a.aabb_max[k]).epsilon(kDetailReach).scale(1));
		}
		size_t wrong_bone = 0, bad_index = 0, inside_out = 0;
		for (size_t v = 0; v < b.bones.size(); v += 4) {
			wrong_bone += std::ranges::find(a.bones, b.bones[v]) == a.bones.end() || b.weights[v] != 1.0f ? 1 : 0;
		}
		for (size_t t = 0; t + 2 < b.indices.size(); t += 3) {
			const int32_t *i = &b.indices[t];
			if (std::min({ i[0], i[1], i[2] }) < 0 || size_t(std::max({ i[0], i[1], i[2] })) >= n) {
				++bad_index;
				continue;
			}
			const auto p = at(b.positions, i[0]), q = at(b.positions, i[1]), r = at(b.positions, i[2]);
			const std::array<double, 3> e{ r[0] - p[0], r[1] - p[1], r[2] - p[2] }, f{ q[0] - p[0], q[1] - p[1], q[2] - p[2] };
			const std::array<double, 3> face{ e[1] * f[2] - e[2] * f[1], e[2] * f[0] - e[0] * f[2], e[0] * f[1] - e[1] * f[0] };
			double facing = 0;
			for (size_t k = 0; k < 3; ++k) {
				const auto normal = at(b.normals, i[k]);
				facing += face[0] * normal[0] + face[1] * normal[1] + face[2] * normal[2];
			}
			inside_out += facing < 0 ? 1 : 0;
		}
		CHECK(wrong_bone == 0);
		CHECK(bad_index == 0);
		CHECK(inside_out == 0);
	}
	CHECK(changed == 1);
	CHECK(vertices == p_detailed.vertices);
	CHECK(triangles == p_detailed.triangles);
}

}

TEST_SUITE("render-weapon-detail") {
	TEST_CASE("the M416's body and iron sights gain geometry on their own bones, texels and outline, and turning the "
			  "detail off gives the retail mesh") {
		core::InstallReader reader;
		if (!reader.locate({})) {
			test::skip_install_case(reader.describe().c_str());
			return;
		}
		const core::InstallSnapshot before = reader.snapshot();
		core::Result<std::unique_ptr<render::ViewmodelSources>> sources =
				render::open_viewmodel_sources(reader, kDetailLevel, nullptr);
		REQUIRE_MESSAGE(sources.ok(), (sources.ok() ? "" : sources.error().message));
		const std::string unlock = "weapons/m416/u_m416";
		render::ViewmodelSetSpec spec = render::team_viewmodel_items(1, std::span<const std::string>(&unlock, 1));
		spec.superbundle = kDetailLevel;
		spec.vault = false;
		core::Result<std::unique_ptr<render::ViewmodelSet>> detailed = render::load_viewmodel_set(**sources, spec, nullptr);
		REQUIRE_MESSAGE(detailed.ok(), (detailed.ok() ? "" : detailed.error().message));
		(*sources)->weapon_detail = false;
		core::Result<std::unique_ptr<render::ViewmodelSet>> plain = render::load_viewmodel_set(**sources, spec, nullptr);
		REQUIRE_MESSAGE(plain.ok(), (plain.ok() ? "" : plain.error().message));
		CHECK(std::ranges::none_of((*plain)->notes, [](const std::string &p_n) { return p_n.starts_with("detail "); }));
		const render::ViewmodelItem &a = (*plain)->items[0], &b = (*detailed)->items[0];
		check_detail(a.weapon.prepared, b.weapon.prepared);
		REQUIRE(a.attachments.size() == b.attachments.size());
		size_t sights = 0;
		for (size_t i = 0; i < a.attachments.size(); ++i) {
			if (render::has_weapon_detail(a.attachments[i].part.mesh)) {
				check_detail(a.attachments[i].part.prepared, b.attachments[i].part.prepared);
				++sights;
			}
		}
		CHECK(sights == 1);

		render::PreparedMesh other = a.weapon.prepared;
		for (render::PreparedSurface &s : other.surfaces) {
			s.indices.resize(s.indices.size() - 3);
		}
		const std::vector<int32_t> indices = other.surfaces[0].indices;
		const render::WeaponDetailResult refused = render::apply_weapon_detail(other, a.binds.binds());
		CHECK_FALSE(refused.applied);
		CHECK_FALSE(refused.error.empty());
		CHECK(other.surfaces[0].indices == indices);
		CHECK(core::diff_snapshots(before, reader.snapshot()).clean());
	}
}
