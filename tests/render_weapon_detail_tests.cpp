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
#include <span>
#include <string>
#include <string_view>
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
		const bool rigid = [&] {
			for (size_t v = 0; v < a.weights.size(); v += 4) {
				if (std::max({ a.weights[v], a.weights[v + 1], a.weights[v + 2], a.weights[v + 3] }) < 0.99f) {
					return false;
				}
			}
			return true;
		}();
		size_t wrong_bone = 0, bad_index = 0, collapsed = 0, long_normal = 0;
		for (size_t v = 0; v < b.bones.size(); v += 4) {
			const auto known = [&](size_t p_l) { return b.weights[v + p_l] == 0 || std::ranges::find(a.bones, b.bones[v + p_l]) != a.bones.end(); };
			const float whole = b.weights[v] + b.weights[v + 1] + b.weights[v + 2] + b.weights[v + 3];
			const bool fits = known(0) && known(1) && known(2) && known(3) && std::abs(whole - 1.0f) < 1e-5f;
			wrong_bone += !fits || (rigid && b.weights[v] != 1.0f) ? 1 : 0;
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

struct DetailSet {
	std::vector<std::string> items;
	std::vector<std::string> fitted;
};

// WHY: every gun with a row in the rail or hole table, since a row that misses its gun fails the whole gun; the first
// item of each set carries the attachments, the three bipods that bend among them.
const std::vector<DetailSet> kDetailedGuns{
	{ { "weapons/m416/u_m416", "weapons/m4a1/u_m4a1", "weapons/m16a4/u_m16a4", "weapons/dao-12/u_dao-12", "weapons/f2000/u_f2000",
			  "weapons/g36c/u_g36c", "weapons/m240/u_m240", "weapons/m249/u_m249", "weapons/m27iar/u_m27iar", "weapons/m60/u_m60",
			  "weapons/model98b/u_m98b", "weapons/mk11/u_mk11", "weapons/mp7/u_mp7", "weapons/p90/u_p90" },
			{ "weapons/m416/u_m416_acog", "weapons/m416/u_m416_foregrip", "weapons/m416/u_m416_silencer" } },
	{ { "weapons/scar-h/u_scar-h", "weapons/pp2000/u_pp2000", "weapons/sg553lb/u_sg553lb", "weapons/ump45/u_ump45", "weapons/xp1_mg36/u_mg36",
			  "weapons/xp2_acr/u_acr", "weapons/xp2_hk417/u_hk417", "weapons/xp2_jng90/u_jng90", "weapons/xp2_lsat/u_lsat",
			  "weapons/xp2_mtar/u_mtar", "weapons/xp2_scar-l/u_scar-l", "weapons/ak74m/u_ak74m", "weapons/xp2_steyraug/u_steyraug",
			  "weapons/glock18/u_glock18", "weapons/m93r/u_m93r", "weapons/sv98/u_sv98" },
			{ "weapons/scar-h/u_scar-h_riflescope" } },
};

const std::vector<DetailSet> kDetailedRest{
	{ { "weapons/type88/u_type88", "weapons/m1911/u_m1911", "weapons/m9/u_m9", "weapons/mp443/u_mp443", "weapons/m39ebr/u_m39ebr",
			  "weapons/xp1_l96/u_l96", "weapons/m40a5/u_m40a5", "weapons/m1014/u_m1014", "weapons/g3a3/u_g3a3", "weapons/a91/u_a91",
			  "weapons/aek971/u_aek971", "weapons/aks74u/u_aks74u", "weapons/an94/u_an94", "weapons/asval/u_asval",
			  "weapons/pecheneg/u_pecheneg" },
			{ "weapons/type88/u_type88_bipod" } },
	{ { "weapons/xp1_qbb-95/u_qbb-95", "weapons/saiga20k/u_saiga_20k", "weapons/svd/u_svd", "weapons/xp1_l85a2/u_l85a2",
			  "weapons/xp1_pp-19/u_pp-19", "weapons/xp1_qbu-88/u_qbu-88_sniper", "weapons/xp2_l86/u_l86", "weapons/xp2_mp5k/u_mp5k",
			  "weapons/xp2_spas12/u_spas12" },
			{ "weapons/xp1_qbb-95/u_qbb-95_bipod" } },
};

const std::vector<DetailSet> kDetailedGear{
	{ { "weapons/scar-h/u_scar-h", "weapons/fgm148/u_fgm148", "weapons/fim92a/u_fim92", "weapons/sa18igla/u_sa18igla",
			  "weapons/rpg7/u_rpg7", "weapons/smaw/u_smaw", "weapons/gadgets/m26mass/u_m26mass", "weapons/gadgets/m320/u_m320_he",
			  "weapons/xp4_crossbow_prototype/u_crossbow_scoped_cobra", "weapons/knife/u_knife", "weapons/xp2_knife_razorblade/u_knife_razor",
			  "weapons/m67/u_m67" },
			{ "weapons/scar-h/u_scar-h_bipod" } },
	{ { "weapons/gadgets/radiobeacon/u_radiobeacon", "weapons/gadgets/ammobag/u_ammobag", "weapons/gadgets/c4/u_c4",
			  "weapons/gadgets/claymore/u_claymore", "weapons/gadgets/defibrillator/u_defib", "weapons/gadgets/eodbot/u_eodbot",
			  "weapons/gadgets/m15/u_m15", "weapons/gadgets/m224/u_m224", "weapons/gadgets/mav/u_mav", "weapons/gadgets/medicbag/u_medkit",
			  "weapons/gadgets/repairtool/u_repairtool", "weapons/gadgets/soflam/u_soflam", "weapons/gadgets/t-ugs/u_ugs" },
			{} },
};

using Loaded = std::unique_ptr<render::ViewmodelSet>;

struct Pair {
	Loaded plain, detailed;
};

Pair check_set(render::ViewmodelSources &p_sources, const DetailSet &p_set) {
	p_sources.weapon_detail = true;
	core::Result<Loaded> detailed = load_guns(p_sources, p_set.items, p_set.fitted);
	REQUIRE_MESSAGE(detailed.ok(), (detailed.ok() ? "" : detailed.error().message));
	p_sources.weapon_detail = false;
	core::Result<Loaded> plain = load_guns(p_sources, p_set.items, p_set.fitted);
	REQUIRE_MESSAGE(plain.ok(), (plain.ok() ? "" : plain.error().message));
	CHECK(std::ranges::none_of((*plain)->notes, [](const std::string &p_n) { return p_n.starts_with("detail "); }));
	for (const std::string &note : (*detailed)->notes) {
		CAPTURE(note);
		CHECK((!note.starts_with("detail ") || note.find("skipped") == std::string::npos || note.ends_with("no solid surface")));
	}
	REQUIRE((*plain)->items.size() == p_set.items.size());
	for (size_t g = 0; g < p_set.items.size(); ++g) {
		CAPTURE(p_set.items[g]);
		const render::ViewmodelItem &a = (*plain)->items[g], &b = (*detailed)->items[g];
		CHECK(check_detail(a.weapon.prepared, b.weapon.prepared) > 0);
		REQUIRE(a.attachments.size() == b.attachments.size());
		size_t shaped = 0;
		for (size_t i = 0; i < a.attachments.size(); ++i) {
			shaped += check_detail(a.attachments[i].part.prepared, b.attachments[i].part.prepared) > 0 ? 1 : 0;
		}
		CHECK(shaped >= (g == 0 ? p_set.fitted.size() : 0));
	}
	return { std::move(*plain), std::move(*detailed) };
}

void check_sets(std::span<const DetailSet> p_sets) {
	core::InstallReader reader;
	if (!reader.locate({})) {
		test::skip_install_case(reader.describe().c_str());
		return;
	}
	core::Result<std::unique_ptr<render::ViewmodelSources>> sources = render::open_viewmodel_sources(reader, kDetailLevel, nullptr);
	REQUIRE_MESSAGE(sources.ok(), (sources.ok() ? "" : sources.error().message));
	for (const DetailSet &set : p_sets) {
		check_set(**sources, set);
	}
}

const render::PreparedMesh &weapon_of(const render::ViewmodelSet &p_set, std::string_view p_mesh) {
	const auto it = std::ranges::find_if(p_set.items, [&](const render::ViewmodelItem &p_i) { return p_i.weapon.mesh == p_mesh; });
	REQUIRE(it != p_set.items.end());
	return it->weapon.prepared;
}

// WHY: tape is wound over the gun; a smoothed gun that rises through it shows as dark patches on the tape.
double buried_share(const render::PreparedMesh &p_mesh, std::string_view p_wrap) {
	constexpr double kOver = 0.0015;
	const auto wrap = std::ranges::find_if(p_mesh.surfaces, [&](const render::PreparedSurface &p_s) { return p_s.material_name == p_wrap; });
	REQUIRE(wrap != p_mesh.surfaces.end());
	using V = std::array<double, 3>;
	const auto minus = [](const V &p_a, const V &p_b) { return V{ p_a[0] - p_b[0], p_a[1] - p_b[1], p_a[2] - p_b[2] }; };
	const auto dot = [](const V &p_a, const V &p_b) { return p_a[0] * p_b[0] + p_a[1] * p_b[1] + p_a[2] * p_b[2]; };
	const auto cross = [](const V &p_a, const V &p_b) {
		return V{ p_a[1] * p_b[2] - p_a[2] * p_b[1], p_a[2] * p_b[0] - p_a[0] * p_b[2], p_a[0] * p_b[1] - p_a[1] * p_b[0] };
	};
	std::vector<std::array<V, 3>> near;
	for (const render::PreparedSurface &s : p_mesh.surfaces) {
		for (size_t t = 0; &s != &*wrap && t + 2 < s.indices.size(); t += 3) {
			const std::array<V, 3> f{ at(s.positions, s.indices[t]), at(s.positions, s.indices[t + 1]), at(s.positions, s.indices[t + 2]) };
			bool close = true;
			for (size_t k = 0; k < 3; ++k) {
				close = close && std::max({ f[0][k], f[1][k], f[2][k] }) > wrap->aabb_min[k] - kOver &&
						std::min({ f[0][k], f[1][k], f[2][k] }) < wrap->aabb_max[k] + kOver;
			}
			if (close) {
				near.push_back(f);
			}
		}
	}
	double all = 0, buried = 0;
	for (size_t t = 0; t + 2 < wrap->indices.size(); t += 3) {
		const V a = at(wrap->positions, wrap->indices[t]), b = at(wrap->positions, wrap->indices[t + 1]), c = at(wrap->positions, wrap->indices[t + 2]);
		V n = cross(minus(c, a), minus(b, a));
		const double area = std::sqrt(dot(n, n));
		if (area < 1e-12) {
			continue;
		}
		n = { n[0] / area, n[1] / area, n[2] / area };
		const V from{ (a[0] + b[0] + c[0]) / 3, (a[1] + b[1] + c[1]) / 3, (a[2] + b[2] + c[2]) / 3 };
		all += area;
		buried += std::ranges::any_of(near, [&](const std::array<V, 3> &p_f) {
			const V e = minus(p_f[1], p_f[0]), f = minus(p_f[2], p_f[0]), q = cross(n, f);
			const double turn = dot(e, q);
			if (std::abs(turn) < 1e-15) {
				return false;
			}
			const V s = minus(from, p_f[0]), r = cross(s, e);
			const double u = dot(s, q) / turn, v = dot(n, r) / turn, away = dot(f, r) / turn;
			return u >= 0 && v >= 0 && u + v <= 1 && away >= 0 && away <= kOver;
		})
				? area
				: 0;
	}
	return buried / all;
}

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
		const std::array<Pair, 2> loaded{ check_set(**sources, kDetailedGuns[0]), check_set(**sources, kDetailedGuns[1]) };
		size_t masks = 0;
		for (size_t i = 0; i < loaded[1].plain->items[0].attachments.size(); ++i) {
			const render::ViewmodelPart &a = loaded[1].plain->items[0].attachments[i].part;
			if (a.mesh.ends_with("rifle_scope_zoom_1p_mesh")) {
				++masks;
				CHECK(check_detail(a.prepared, loaded[1].detailed->items[0].attachments[i].part.prepared) == 0);
			}
		}
		CHECK(masks == 1);
		const render::PreparedMesh &taped = weapon_of(*loaded[0].plain, "weapons/mk11/mk11_1p_mesh");
		const render::PreparedMesh &wound = weapon_of(*loaded[0].detailed, "weapons/mk11/mk11_1p_mesh");
		CHECK(buried_share(wound, "Blacktape_Base") <= buried_share(taped, "Blacktape_Base") + 0.0005);
		const render::ViewmodelItem &m416 = loaded[0].plain->items[0];
		render::PreparedMesh other = m416.weapon.prepared;
		for (render::PreparedSurface &s : other.surfaces) {
			s.indices.resize(s.indices.size() - 3);
		}
		const std::vector<int32_t> indices = other.surfaces[0].indices;
		const std::vector<render::DetailSurface> solid(other.surfaces.size(), render::DetailSurface::Solid);
		const render::WeaponDetailResult refused = render::apply_weapon_detail(other, m416.binds.binds(), solid);
		CHECK_FALSE(refused.applied);
		CHECK_FALSE(refused.error.empty());
		CHECK(other.surfaces[0].indices == indices);
		CHECK(core::diff_snapshots(before, reader.snapshot()).clean());
	}
}

TEST_SUITE("render-weapon-detail-rest") {
	TEST_CASE("the other guns with table rows, their bent bipods among them, gain geometry the same way") {
		check_sets(kDetailedRest);
	}
}

TEST_SUITE("render-weapon-detail-gear") {
	TEST_CASE("the launchers, gadgets, knives and grenades and the shared bipod gain geometry the same way") {
		check_sets(kDetailedGear);
	}
}
