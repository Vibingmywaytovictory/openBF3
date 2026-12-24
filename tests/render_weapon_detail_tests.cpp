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

double inside_out_area(const render::PreparedSurface &p_s) {
	double wrong = 0;
	for (size_t t = 0; t + 2 < p_s.indices.size(); t += 3) {
		const int32_t *i = &p_s.indices[t];
		const auto p = at(p_s.positions, i[0]), q = at(p_s.positions, i[1]), r = at(p_s.positions, i[2]);
		const std::array<double, 3> e{ r[0] - p[0], r[1] - p[1], r[2] - p[2] }, f{ q[0] - p[0], q[1] - p[1], q[2] - p[2] };
		const std::array<double, 3> face{ e[1] * f[2] - e[2] * f[1], e[2] * f[0] - e[0] * f[2], e[0] * f[1] - e[1] * f[0] };
		double facing = 0;
		for (size_t k = 0; k < 3; ++k) {
			const auto normal = at(p_s.normals, i[k]);
			facing += face[0] * normal[0] + face[1] * normal[1] + face[2] * normal[2];
		}
		wrong += facing < 0 ? std::hypot(face[0], face[1], face[2]) * 0.5 : 0;
	}
	return wrong;
}

void check_channel(const std::vector<float> &p_plain, const std::vector<float> &p_detailed, size_t p_count) {
	REQUIRE(p_detailed.size() == (p_plain.empty() ? 0 : p_count));
	if (p_plain.empty()) {
		return;
	}
	const auto [low, high] = std::ranges::minmax(p_plain);
	CHECK(std::ranges::all_of(p_detailed, [&](float p_v) { return p_v >= low - 0.01f && p_v <= high + 0.01f; }));
}

size_t check_detail(const render::PreparedMesh &p_plain, const render::PreparedMesh &p_detailed) {
	CAPTURE(p_plain.name);
	REQUIRE(p_plain.surfaces.size() == p_detailed.surfaces.size());
	size_t vertices = 0, triangles = 0, changed = 0;
	for (size_t s = 0; s < p_plain.surfaces.size(); ++s) {
		const render::PreparedSurface &a = p_plain.surfaces[s], &b = p_detailed.surfaces[s];
		CAPTURE(a.material_name);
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
		check_channel(a.uv0, b.uv0, n * 2);
		check_channel(a.uv1, b.uv1, n * 2);
		check_channel(a.uv2, b.uv2, n * 2);
		CHECK(b.colors.size() == (a.colors.empty() ? 0 : n * 4));
		CHECK(b.tangents.size() == (a.tangents.empty() ? 0 : n * 4));
		CHECK(std::ranges::all_of(b.tangents, [](float p_v) { return std::isfinite(p_v); }));
		REQUIRE(b.bones.size() == (a.bones.empty() ? 0 : n * 4));
		REQUIRE(b.weights.size() == b.bones.size());
		CHECK(std::ranges::all_of(b.positions, [](float p_v) { return std::isfinite(p_v); }));
		for (size_t k = 0; k < 3; ++k) {
			CHECK(b.aabb_min[k] == doctest::Approx(a.aabb_min[k]).epsilon(kDetailReach).scale(1));
			CHECK(b.aabb_max[k] == doctest::Approx(a.aabb_max[k]).epsilon(kDetailReach).scale(1));
		}
		size_t wrong_bone = 0, bad_index = 0, collapsed = 0, long_normal = 0;
		for (size_t v = 0; v < b.bones.size(); v += 4) {
			wrong_bone += std::ranges::find(a.bones, b.bones[v]) == a.bones.end() || b.weights[v] != 1.0f ? 1 : 0;
		}
		for (size_t v = 0; v < n; ++v) {
			const auto normal = at(b.normals, int32_t(v));
			long_normal += std::abs(std::hypot(normal[0], normal[1], normal[2]) - 1) > 0.001 ? 1 : 0;
		}
		for (size_t t = 0; t + 2 < b.indices.size(); t += 3) {
			const int32_t *i = &b.indices[t];
			bad_index += std::min({ i[0], i[1], i[2] }) < 0 || size_t(std::max({ i[0], i[1], i[2] })) >= n ? 1 : 0;
			collapsed += i[0] == i[1] || i[1] == i[2] || i[0] == i[2] ? 1 : 0;
		}
		CHECK(wrong_bone == 0);
		CHECK(long_normal == 0);
		CHECK(collapsed == 0);
		REQUIRE(bad_index == 0);
		CHECK(inside_out_area(b) <= inside_out_area(a));
	}
	CHECK(vertices == p_detailed.vertices);
	CHECK(triangles == p_detailed.triangles);
	CHECK((changed == 0 || p_detailed.triangles > p_plain.triangles * 2));
	return changed;
}

core::Result<std::unique_ptr<render::ViewmodelSet>> load_guns(
		render::ViewmodelSources &p_sources, std::span<const std::string> p_unlocks, std::vector<std::string> p_accessories) {
	render::ViewmodelSetSpec spec = render::team_viewmodel_items(1, p_unlocks);
	spec.superbundle = kDetailLevel;
	spec.vault = false;
	spec.items[0].accessories.active = std::move(p_accessories);
	return render::load_viewmodel_set(p_sources, spec, nullptr);
}

// WHY: every gun with a rail in the table, then the ones with a second or third UV set, a drum, a belt or a pistol slide.
const std::vector<std::vector<std::string>> kDetailedGuns{
	{ "weapons/m416/u_m416", "weapons/m4a1/u_m4a1", "weapons/m16a4/u_m16a4", "weapons/dao-12/u_dao-12", "weapons/f2000/u_f2000",
			"weapons/g36c/u_g36c", "weapons/m240/u_m240", "weapons/m249/u_m249", "weapons/m27iar/u_m27iar", "weapons/m60/u_m60",
			"weapons/model98b/u_m98b", "weapons/mk11/u_mk11", "weapons/mp7/u_mp7", "weapons/p90/u_p90" },
	{ "weapons/scar-h/u_scar-h", "weapons/pp2000/u_pp2000", "weapons/sg553lb/u_sg553lb", "weapons/ump45/u_ump45", "weapons/xp1_mg36/u_mg36",
			"weapons/xp2_acr/u_acr", "weapons/xp2_hk417/u_hk417", "weapons/xp2_jng90/u_jng90", "weapons/xp2_lsat/u_lsat",
			"weapons/xp2_mtar/u_mtar", "weapons/xp2_scar-l/u_scar-l", "weapons/ak74m/u_ak74m", "weapons/xp2_steyraug/u_steyraug",
			"weapons/glock18/u_glock18", "weapons/m93r/u_m93r", "weapons/sv98/u_sv98" },
};

}

TEST_SUITE("render-weapon-detail") {
	TEST_CASE("the guns, their sights and attachments gain geometry on their own bones, texels and outline, every rail in "
			  "the table is where it was measured, and turning the detail off gives the retail mesh") {
		core::InstallReader reader;
		if (!reader.locate({})) {
			test::skip_install_case(reader.describe().c_str());
			return;
		}
		const core::InstallSnapshot before = reader.snapshot();
		core::Result<std::unique_ptr<render::ViewmodelSources>> sources =
				render::open_viewmodel_sources(reader, kDetailLevel, nullptr);
		REQUIRE_MESSAGE(sources.ok(), (sources.ok() ? "" : sources.error().message));
		size_t masks = 0;
		for (const std::vector<std::string> &guns : kDetailedGuns) {
			const bool first = guns == kDetailedGuns.front();
			const std::vector<std::string> fitted = first
					? std::vector<std::string>{ "weapons/m416/u_m416_acog", "weapons/m416/u_m416_foregrip", "weapons/m416/u_m416_silencer" }
					: std::vector<std::string>{ "weapons/scar-h/u_scar-h_riflescope" };
			(*sources)->weapon_detail = true;
			const auto detailed = load_guns(**sources, guns, fitted);
			REQUIRE_MESSAGE(detailed.ok(), (detailed.ok() ? "" : detailed.error().message));
			(*sources)->weapon_detail = false;
			const auto plain = load_guns(**sources, guns, fitted);
			REQUIRE_MESSAGE(plain.ok(), (plain.ok() ? "" : plain.error().message));
			CHECK(std::ranges::none_of((*plain)->notes, [](const std::string &p_n) { return p_n.starts_with("detail "); }));
			for (const std::string &note : (*detailed)->notes) {
				CAPTURE(note);
				CHECK((!note.starts_with("detail ") || note.find("skipped") == std::string::npos || note.ends_with("no solid surface")));
			}
			REQUIRE((*plain)->items.size() == guns.size());
			for (size_t g = 0; g < guns.size(); ++g) {
				const render::ViewmodelItem &a = (*plain)->items[g], &b = (*detailed)->items[g];
				CHECK(check_detail(a.weapon.prepared, b.weapon.prepared) > 0);
				REQUIRE(a.attachments.size() == b.attachments.size());
				size_t shaped = 0;
				for (size_t i = 0; i < a.attachments.size(); ++i) {
					shaped += check_detail(a.attachments[i].part.prepared, b.attachments[i].part.prepared) > 0 ? 1 : 0;
				}
				CHECK(shaped >= (g == 0 ? fitted.size() : 0));
				for (size_t i = 0; i < a.attachments.size(); ++i) {
					if (a.attachments[i].part.mesh.ends_with("rifle_scope_zoom_1p_mesh")) {
						++masks;
						CHECK(check_detail(a.attachments[i].part.prepared, b.attachments[i].part.prepared) == 0);
					}
				}
			}
			if (!first) {
				continue;
			}
			render::PreparedMesh other = (*plain)->items[0].weapon.prepared;
			for (render::PreparedSurface &s : other.surfaces) {
				s.indices.resize(s.indices.size() - 3);
			}
			const std::vector<int32_t> indices = other.surfaces[0].indices;
			const std::vector<bool> solid(other.surfaces.size(), true);
			const render::WeaponDetailResult refused =
					render::apply_weapon_detail(other, (*plain)->items[0].binds.binds(), solid);
			CHECK_FALSE(refused.applied);
			CHECK_FALSE(refused.error.empty());
			CHECK(other.surfaces[0].indices == indices);
		}
		CHECK(masks == 1);
		CHECK(core::diff_snapshots(before, reader.snapshot()).clean());
	}
}
