#include <doctest/doctest.h>

#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/tree_break.h"
#include "bf3/core/level/census.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/world.h"
#include "bf3/core/util/text.h"
#include "bf3/host/client_session.h"
#include "bf3/render/dxbc.h"
#include "bf3/render/level_scene.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/look_materials.h"
#include "bf3/render/mesh_cache.h"
#include "bf3/render/shader_database.h"
#include "bf3/render/tree_skin.h"
#include "bf3/render/tree_wind.h"
#include "bf3/render/view_cull.h"
#include "client_events.h"
#include "client_match.h"
#include "client_trees.h"
#include "server_trees.h"
#include "sim_world_support.h"
#include "test_support.h"
#include "tree_breaks.h"
#include "tree_sources.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace bf3;
using core::Vec3;
namespace vec = core::vec;
using render::TreeRig;

namespace {

std::shared_ptr<const TreeRig> chain_rig(float p_ground = 0.0f) {
	render::TreeRigData d;
	d.parents = { -1, 0, 1, 2, 2 };
	for (const Vec3 &offset :
			{ Vec3{ 0, 0, 0 }, Vec3{ 0, 1, 0 }, Vec3{ 0, 1, 0 }, Vec3{ 0, 1, 0 }, Vec3{ 1, 0.5f, 0 } }) {
		d.locals.push_back(core::Transform::from_translation(offset));
		d.translations.push_back(offset);
	}
	d.stem_bones = 3;
	d.stem_stiffness = 4.0f;
	d.stem_stiffness_spread = 0.2f;
	d.branch_stiffness = 2.0f;
	d.branch_stiffness_l2 = 2.0f;
	d.wind_stem = 3.0f;
	d.wind_branch = 8.0f;
	d.wind_branch_l2 = 8.0f;
	d.joint_threshold = 0.45f;
	d.ground = p_ground;
	core::Result<TreeRig> rig = render::build_tree_rig(d);
	REQUIRE(rig.ok());
	return std::make_shared<const TreeRig>(std::move(*rig));
}

render::TreeView view_along_x(float p_sign) {
	render::TreeView view;
	const float h = 0.70710678f;
	const Vec3 forward{ p_sign, 0.0f, 0.0f };
	const Vec3 normals[6] = { Vec3{ -p_sign, 0.0f, 0.0f }, forward, Vec3{ -h * p_sign, 0.0f, -h },
		Vec3{ -h * p_sign, h, 0.0f }, Vec3{ -h * p_sign, 0.0f, h }, Vec3{ -h * p_sign, -h, 0.0f } };
	const float distances[6] = { -0.05f, 1000.0f, 0.0f, 0.0f, 0.0f, 0.0f };
	for (size_t i = 0; i < 6; ++i) {
		view.planes[i] = render::TreePlane{ normals[i], distances[i] };
	}
	return view;
}

float motion(render::TreeSim &r_sim, const Vec3 &p_force, int p_steps) {
	std::vector<Vec3> before = r_sim.positions();
	float most = 0.0f;
	for (int s = 0; s < p_steps; ++s) {
		r_sim.step(p_force);
		for (size_t i = 0; i < before.size(); ++i) {
			most = std::fmax(most, vec::length(vec::sub(r_sim.positions()[i], before[i])));
		}
		before = r_sim.positions();
	}
	return most;
}

double turn_degrees(const core::Transform &p_t) {
	const double c = (double(p_t.right.x) + double(p_t.up.y) + double(p_t.forward.z) - 1.0) * 0.5;
	const double sx = double(p_t.up.z) - double(p_t.forward.y);
	const double sy = double(p_t.forward.x) - double(p_t.right.z);
	const double sz = double(p_t.right.y) - double(p_t.up.x);
	return std::atan2(0.5 * std::sqrt(sx * sx + sy * sy + sz * sz), c) * 180.0 / 3.14159265358979323846;
}

std::vector<double> bone_turns(const render::TreeSim &p_sim) {
	std::vector<double> out;
	for (const core::Transform &t : p_sim.bone_offsets()) {
		out.push_back(turn_degrees(t));
	}
	return out;
}

struct Sway {
	double degrees = 0.0;
	bool finite = true;
};

Sway sway(const std::shared_ptr<const TreeRig> &p_rig, const render::TreeWind &p_wind, int p_steps) {
	render::TreeSim sim(p_rig);
	Sway out;
	for (int s = 0; s < p_steps; ++s) {
		sim.step(render::tree_gust(p_wind, Vec3{}, float(s) * render::kTreeStep));
		for (const Vec3 &x : sim.positions()) {
			out.finite = out.finite && std::isfinite(x.x) && std::isfinite(x.y) && std::isfinite(x.z);
		}
		if (s >= int(render::kTreePreSimulation / render::kTreeStep)) {
			for (const double t : bone_turns(sim)) {
				out.degrees = std::max(out.degrees, t);
			}
		}
	}
	return out;
}

struct BeechLevel {
	std::unique_ptr<core::level::LoadedLevel> loaded;
	std::unique_ptr<core::level::World> world;
	render::LevelTrees trees;
	std::shared_ptr<const TreeRig> beech;
};

BeechLevel load_mp007_trees(test::Mounted &r_m) {
	BeechLevel out;
	core::Result<std::unique_ptr<core::level::LoadedLevel>> loaded =
			core::level::load_level(r_m.install, "MP_007", "ConquestLarge0");
	REQUIRE(loaded.ok());
	out.loaded = std::move(*loaded);
	core::Result<std::unique_ptr<core::level::World>> world = core::level::World::traverse(*out.loaded);
	REQUIRE(world.ok());
	out.world = std::move(*world);
	out.trees = render::level_trees(*out.world);
	core::gameplay::read_level_tree_effects(out.trees, out.loaded->db());
	for (size_t t = 0; t < out.trees.trees.size() && out.beech == nullptr; ++t) {
		const core::level::PlacedObject &o = out.world->objects[out.trees.objects[t]];
		const std::optional<std::string_view> name = out.loaded->db().name_of(o.entity.partition().guid());
		if (name && core::to_lower_ascii(*name).find("treebeech_m_02_cluster") != std::string::npos) {
			out.beech = out.trees.rigs[out.trees.trees[t].rig];
		}
	}
	return out;
}

double length_error(const render::TreeSim &p_sim) {
	const TreeRig &r = p_sim.rig();
	double most = 0.0;
	for (size_t c = 1; c < r.bones(); ++c) {
		if (r.children[c].size() == 1) {
			const double reach = vec::length(vec::sub(p_sim.positions()[r.tips[c]], p_sim.positions()[c]));
			most = std::max(most, std::fabs(reach - double(r.length[c])));
		}
	}
	return most;
}

double relative_turn(const render::TreeSim &p_sim, size_t p_bone) {
	const std::vector<core::Transform> offsets = p_sim.bone_offsets();
	const size_t parent = size_t(p_sim.rig().parents[p_bone]);
	return turn_degrees(offsets[parent].inverse().then_inner(offsets[p_bone]));
}

void check_turns(const char *p_case, const std::vector<double> &p_turns, const std::array<double, 21> &p_expected) {
	REQUIRE(p_turns.size() == p_expected.size());
	for (size_t b = 1; b < p_turns.size(); ++b) {
		CHECK_MESSAGE(std::fabs(p_turns[b] - p_expected[b]) <= 0.015,
				std::string(p_case) << " bone " << b << ": " << p_turns[b] << " degrees, R6-VG2-vectors V3 "
									<< p_expected[b]);
	}
}
}

TEST_SUITE("render-trees-unit") {
	TEST_CASE("render.trees.unit: the level wind's gust, its clamp and the wind without a visual environment") {
		const render::VegetationSystemSettings settings;
		const render::TreeWind wind = render::tree_wind(settings, render::LevelWind{ 91.485f, 2.0f });
		CHECK(wind.direction.x == doctest::Approx(-0.0259f).epsilon(0.002));
		CHECK(wind.direction.y == 0.0f);
		CHECK(wind.direction.z == doctest::Approx(0.99966f).epsilon(1e-4));
		CHECK(wind.rate == doctest::Approx(0.1f));
		CHECK(wind.variation == doctest::Approx(1.1f));
		const Vec3 f = render::tree_gust(wind, Vec3{}, 0.0f);
		CHECK(f.x == doctest::Approx(-0.00044f).epsilon(0.02));
		CHECK(f.y == 0.0f);
		CHECK(f.z == doctest::Approx(0.01679f).epsilon(0.001));
		CHECK(vec::length(f) == doctest::Approx(0.0168f).epsilon(0.001));

		render::TreeWind unit_rate = wind;
		unit_rate.rate = 1.0f;
		float least = 1.0f, most = 0.0f;
		for (int k = 0; k < 200000; ++k) {
			const float g = vec::length(render::tree_gust(unit_rate, Vec3{}, float(k) * 0.001f));
			least = std::fmin(least, g);
			most = std::fmax(most, g);
		}
		CHECK(least == doctest::Approx(0.01f * 0.004f * 2.0f).epsilon(1e-3));
		CHECK(most <= 6.5f * 0.004f * 2.0f + 1e-6f);
		CHECK(most > 0.04f);

		const render::TreeWind none = render::tree_wind(settings, std::nullopt);
		CHECK(none.direction == render::kTreeDefaultWindDirection);
		CHECK(none.strength == 2.0f);
		CHECK(none.rate == doctest::Approx(0.1f));

		core::level::LevelTransform turned;
		turned.right = { 0, 0, -0.6f };
		turned.up = { 0, 0.6f, 0 };
		turned.forward = { 0.6f, 0, 0 };
		const Vec3 local = render::tree_local_force(turned, Vec3{ 1, 0, 0 });
		CHECK(local.x == doctest::Approx(1.0f / 0.6f));
		CHECK(local.y == 0.0f);
		CHECK(local.z == 0.0f);
		const core::Transform root = render::tree_root_frame(turned);
		CHECK(root.right == turned.right);
		CHECK(root.forward == turned.forward);
		CHECK(root.trans == Vec3{});
		const core::Transform back = root.inverse().then_inner(root);
		CHECK(vec::length(vec::sub(back.right, Vec3{ 1, 0, 0 })) < 1e-6f);
		CHECK(vec::length(vec::sub(back.up, Vec3{ 0, 1, 0 })) < 1e-6f);
		CHECK(vec::length(vec::sub(back.forward, Vec3{ 0, 0, 1 })) < 1e-6f);
	}

	TEST_CASE("render.trees.unit: R12-VG-wind's blend: the default block, a wind by its weight, plain degrees") {
		render::LookEnvironment env;
		const render::LookFrame tv3 = render::look_frame(env, render::LookVec3{ 0.0f, 0.0f, 0.0f });
		CHECK(tv3.wind_direction == 0.0f);
		CHECK(tv3.wind_strength == 2.0f);
		const render::TreeWind still =
				render::tree_wind({}, render::LevelWind{ tv3.wind_direction, tv3.wind_strength });
		CHECK(still.direction.x == doctest::Approx(1.0f));
		CHECK(std::fabs(still.direction.z) < 1e-6f);
		CHECK(still.rate == doctest::Approx(0.1f));

		render::LookLogicEnvironment a;
		a.name = "a";
		a.state.wind = true;
		a.state.wind_direction = 350.0f;
		a.state.wind_strength = 4.0f;
		env.logic.push_back(a);
		const render::LookLogicWeight half[] = { { 0, 0.5f } };
		const render::LookFrame tv2 = render::look_frame(env, render::LookVec3{ 0.0f, 0.0f, 0.0f }, half);
		CHECK(tv2.wind_direction == doctest::Approx(175.0f));
		CHECK(tv2.wind_strength == doctest::Approx(3.0f));

		env.logic[0].state.wind_strength = 2.0f;
		render::LookLogicEnvironment b = env.logic[0];
		b.name = "b";
		b.state.wind_direction = 10.0f;
		env.logic.push_back(b);
		const render::LookLogicWeight both[] = { { 0, 1.0f }, { 1, 0.5f } };
		const render::LookFrame through_south = render::look_frame(env, render::LookVec3{ 0.0f, 0.0f, 0.0f }, both);
		CHECK(through_south.wind_direction == doctest::Approx(180.0f));
		CHECK(through_south.wind_strength == doctest::Approx(2.0f));
		const render::TreeWind south =
				render::tree_wind({}, render::LevelWind{ through_south.wind_direction, through_south.wind_strength });
		CHECK(south.direction.x == doctest::Approx(-1.0f));
	}

	TEST_CASE("render.trees.unit: the fixed 0.015 s step, the 0.03 s frame cap and the 2 s pre-simulation") {
		const render::TreeWind wind = render::tree_wind({}, render::LevelWind{ 91.485f, 2.0f });
		render::TreeForest forest({ chain_rig() }, { render::TreePlacement{ 0, {} } });
		forest.frame(0.1f, Vec3{}, wind);
		CHECK(forest.steps() == 135);
		CHECK(forest.clock() == doctest::Approx(0.03f));
		forest.frame(0.1f, Vec3{ 1, 0, 0 }, wind);
		CHECK(forest.steps() == 137);
		forest.frame(0.1f, Vec3{ 300, 0, 0 }, wind);
		CHECK(forest.steps() == 139);
		CHECK(forest.active() == 1);
		for (int k = 0; k < 10; ++k) {
			forest.frame(0.1f, Vec3{ 300, 0, 0 }, wind);
		}
		CHECK(forest.active() == 0);
		CHECK_FALSE(forest.stepped(0));

		CHECK(forest.posed(0));

		render::TreeForest far({ chain_rig() }, { render::TreePlacement{ 0, {} } });
		far.frame(0.1f, Vec3{ 251, 0, 0 }, wind);
		CHECK(far.sim(0) == nullptr);
		CHECK_FALSE(far.posed(0));
		far.frame(0.1f, Vec3{ 249, 0, 0 }, wind);
		REQUIRE(far.sim(0) != nullptr);
		CHECK(far.posed(0));
		CHECK(far.steps() == 135);
		far.frame(0.016f, Vec3{ 248, 0, 0 }, wind);
		CHECK(far.steps() == 136);
		far.frame(0.005f, Vec3{ 248, 0, 0 }, wind);
		CHECK(far.steps() == 136);

		render::VegetationSystemSettings many_jobs;
		many_jobs.job_count = 10;
		const std::vector<render::TreePlacement> crowd(40, render::TreePlacement{ 0, {} });
		render::TreeForest busy({ chain_rig() }, crowd, many_jobs);
		busy.frame(0.015f, Vec3{ 251, 0, 0 }, wind);
		busy.frame(0.015f, Vec3{ 249, 0, 0 }, wind);
		size_t posed = 0, active = 0;
		for (size_t t = 0; t < busy.trees(); ++t) {
			posed += busy.posed(t) ? 1 : 0;
			active += busy.sim(t) != nullptr ? 1 : 0;
		}
		CHECK(active == 40);
		CHECK(posed == 32);
		CHECK(busy.steps() == 32 * 134 + 8);
		busy.frame(0.015f, Vec3{ 249, 0, 0 }, wind);
		posed = 0;
		for (size_t t = 0; t < busy.trees(); ++t) {
			posed += busy.posed(t) ? 1 : 0;
		}
		CHECK(posed == 40);
	}

	TEST_CASE("render.trees.unit: a tree set up later steps on the same frames as the trees already stepping") {
		const render::TreeWind wind = render::tree_wind({}, render::LevelWind{ 91.485f, 2.0f });
		core::level::LevelTransform far_tree;
		far_tree.trans = Vec3{ 400.0f, 0.0f, 0.0f };
		render::TreeForest forest(
				{ chain_rig() }, { render::TreePlacement{ 0, {} }, render::TreePlacement{ 0, far_tree } });
		forest.frame(0.1f, Vec3{}, wind);
		for (int k = 0; k < 3; ++k) {
			forest.frame(0.004f, Vec3{}, wind);
		}
		REQUIRE(forest.sim(1) == nullptr);
		const Vec3 between{ 200.0f, 0.0f, 0.0f };
		forest.frame(0.004f, between, wind);
		REQUIRE(forest.sim(1) != nullptr);
		REQUIRE(forest.posed(1));
		size_t stepping = 0, together = 0;
		for (int k = 0; k < 40; ++k) {
			const std::vector<Vec3> near_before = forest.sim(0)->positions();
			const std::vector<Vec3> far_before = forest.sim(1)->positions();
			forest.frame(0.004f, between, wind);
			const bool near_stepped = forest.sim(0)->positions() != near_before;
			const bool far_stepped = forest.sim(1)->positions() != far_before;
			CHECK_MESSAGE(near_stepped == far_stepped, "frame " << k);
			together += near_stepped == far_stepped ? 1 : 0;
			stepping += near_stepped ? 1 : 0;
		}
		CHECK(together == 40);
		CHECK(stepping > 0);
		CHECK(stepping < 40);
	}

	// SOURCE: notes R15-VG-cull R5 to R7, TV3 and TV6 with its checker (K15 to K21): counts are the updates that take
	// a 0.015 s step; a tree last stamped at S steps through S + 10, keeps its pose to S + 20 and is freed after.
	TEST_CASE(
			"render.trees.unit: a tree past MaxActiveDistance steps for 10 update counts, holds its pose to 20 and is "
			"then freed, and resumes or starts again from rest as R15-VG-cull TV3 reads") {
		const render::TreeWind wind = render::tree_wind({}, render::LevelWind{ 91.485f, 2.0f });
		core::level::LevelTransform witness_at;
		witness_at.trans = Vec3{ 300.0f, 0.0f, 0.0f };
		const Vec3 near{ 200.0f, 0.0f, 0.0f }, far{ 260.0f, 0.0f, 0.0f };
		struct Run {
			int moving = 0;
			int frozen = 0;
			int released_at = -1;
			std::vector<Vec3> held;
		};
		const auto leave = [&](render::TreeForest &r_forest, int p_updates) {
			Run run;
			int updates = 0;
			for (int f = 0; f < 40 * p_updates && updates < p_updates; ++f) {
				r_forest.frame(0.004f, far, wind);
				if (!r_forest.moved(1)) {
					continue;
				}
				++updates;
				if (r_forest.sim(0) == nullptr) {
					run.released_at = run.released_at < 0 ? updates : run.released_at;
					continue;
				}
				if (r_forest.moved(0)) {
					++run.moving;
					run.held = r_forest.sim(0)->positions();
				} else {
					++run.frozen;
					CHECK_MESSAGE(r_forest.sim(0)->positions() == run.held, "update " << updates);
				}
			}
			return run;
		};
		const auto start = [&](render::TreeForest &r_forest) {
			r_forest.frame(0.1f, near, wind);
			REQUIRE(r_forest.sim(0) != nullptr);
			REQUIRE(r_forest.sim(1) != nullptr);
			r_forest.frame(render::kTreeStep, near, wind);
			REQUIRE(r_forest.moved(0));
		};

		render::TreeForest freed(
				{ chain_rig() }, { render::TreePlacement{ 0, {} }, render::TreePlacement{ 0, witness_at } });
		start(freed);
		const Run gone = leave(freed, 30);
		CHECK(gone.moving == 10);
		CHECK(gone.frozen == 10);
		CHECK(gone.released_at == 21);
		CHECK(freed.sim(0) == nullptr);
		CHECK_FALSE(freed.posed(0));
		const uint64_t before_return = freed.steps();
		freed.frame(render::kTreeStep, near, wind);
		REQUIRE(freed.sim(0) != nullptr);
		CHECK(freed.posed(0));
		CHECK(freed.steps() - before_return >= uint64_t(render::kTreePreSimulation / render::kTreeStep));
		CHECK(freed.sim(0)->positions() != gone.held);

		render::TreeForest kept(
				{ chain_rig() }, { render::TreePlacement{ 0, {} }, render::TreePlacement{ 0, witness_at } });
		start(kept);
		const Run away = leave(kept, 15);
		CHECK(away.moving == 10);
		CHECK(away.frozen == 5);
		REQUIRE(kept.sim(0) != nullptr);
		const render::TreeSim *same = kept.sim(0);
		CHECK(same->positions() == away.held);
		const uint64_t before_back = kept.steps();
		kept.frame(0.004f, near, wind);
		for (int f = 0; f < 8 && !kept.moved(1); ++f) {
			kept.frame(0.004f, near, wind);
		}
		REQUIRE(kept.moved(1));
		CHECK(kept.sim(0) == same);
		CHECK(kept.moved(0));
		CHECK(kept.steps() - before_back == 2);
		CHECK(kept.sim(0)->positions() != away.held);
	}

	// SOURCE: notes R15-VG-cull R3 a, R4, TV3 and TV4 with its checker (K2, K11, K20, K21).
	TEST_CASE("render.trees.unit: a tree no view sees is not stamped, steps 10 more counts, holds its pose and resumes "
			  "unreset when seen again, and a sun cascade keeps a caster behind the camera seen but not a non-caster") {
		render::TreeView probe;
		probe.planes.fill(render::TreePlane{ Vec3{ 0.0f, -1.0f, 0.0f }, 1000.0f });
		probe.planes[0] = render::TreePlane{ Vec3{ 1.0f, 0.0f, 0.0f }, 0.0f };
		CHECK(render::tree_view_sees(probe, Vec3{ 2.0f, 0.0f, 0.0f }, 2.0f));
		CHECK_FALSE(render::tree_view_sees(probe, Vec3{ 2.0f, 0.0f, 0.0f }, 1.9f));

		const render::TreeWind wind = render::tree_wind({}, render::LevelWind{ 91.485f, 2.0f });
		core::level::LevelTransform behind, ahead;
		behind.trans = Vec3{ -40.0f, 0.0f, 0.0f };
		ahead.trans = Vec3{ 40.0f, 0.0f, 0.0f };
		render::TreeForest forest(
				{ chain_rig() }, { render::TreePlacement{ 0, behind }, render::TreePlacement{ 0, ahead } });
		forest.set_views(std::vector<render::TreeView>{ view_along_x(-1.0f) });
		forest.frame(0.1f, Vec3{}, wind);
		REQUIRE(forest.sim(0) != nullptr);
		CHECK(forest.sim(1) == nullptr);
		forest.frame(render::kTreeStep, Vec3{}, wind);
		CHECK(forest.stamped(0));
		forest.set_views(std::vector<render::TreeView>{ view_along_x(1.0f) });
		int moving = 0, frozen = 0;
		std::vector<Vec3> held;
		for (int u = 0; u < 15; ++u) {
			forest.frame(render::kTreeStep, Vec3{}, wind);
			CHECK_FALSE(forest.stamped(0));
			REQUIRE(forest.sim(0) != nullptr);
			if (forest.moved(0)) {
				++moving;
				held = forest.sim(0)->positions();
			} else {
				++frozen;
				CHECK(forest.sim(0)->positions() == held);
			}
		}
		CHECK(moving == 10);
		CHECK(frozen == 5);
		REQUIRE(forest.sim(1) != nullptr);
		const render::TreeSim *same = forest.sim(0);
		forest.set_views(std::vector<render::TreeView>{ view_along_x(-1.0f) });
		forest.frame(render::kTreeStep, Vec3{}, wind);
		CHECK(forest.stamped(0));
		CHECK(forest.sim(0) == same);
		CHECK(forest.moved(0));
		CHECK(forest.sim(0)->positions() != held);

		render::ViewCamera camera;
		camera.forward = Vec3{ 1.0f, 0.0f, 0.0f };
		camera.right = Vec3{ 0.0f, 0.0f, -1.0f };
		const render::WorldShadowSettings shadows;
		const std::vector<render::SunCascade> toward =
				render::sun_cascades(shadows, camera, 100.0f, vec::normalize(Vec3{ 1.0f, -0.1f, 0.0f }));
		render::TreeForest lit({ chain_rig() }, { render::TreePlacement{ 0, behind } });
		lit.set_views(render::cull_views(camera, toward));
		lit.frame(0.1f, Vec3{}, wind);
		CHECK(lit.sim(0) != nullptr);
		render::TreePlacement shy{ 0, behind };
		shy.casts_sun_shadow = false;
		render::TreeForest unlit_caster({ chain_rig() }, { shy });
		unlit_caster.set_views(render::cull_views(camera, toward));
		unlit_caster.frame(0.1f, Vec3{}, wind);
		CHECK(unlit_caster.sim(0) == nullptr);
		CHECK(unlit_caster.in_range() == 1);
		const std::vector<render::SunCascade> away =
				render::sun_cascades(shadows, camera, 100.0f, vec::normalize(Vec3{ -1.0f, -0.1f, 0.0f }));
		render::TreeForest unlit({ chain_rig() }, { render::TreePlacement{ 0, behind } });
		unlit.set_views(render::cull_views(camera, away));
		unlit.frame(0.1f, Vec3{}, wind);
		CHECK(unlit.sim(0) == nullptr);
		CHECK(unlit.in_range() == 1);
	}

	// SOURCE: notes R17-VG-screencull Q2 to Q4 and notes R15-VG-cull R3 c: a small tree wholly on screen leaves every
	// view, and one crossing the screen edge keeps only its shadow views.
	TEST_CASE(
			"render.trees.unit: a tree under its screen minimum is not stamped on screen, and at the screen edge only "
			"a sun cascade holds it") {
		const render::TreeWind wind = render::tree_wind({}, render::LevelWind{ 91.485f, 2.0f });
		const render::ViewCamera camera;
		core::level::LevelTransform ahead, edge;
		ahead.trans = Vec3{ 0.0f, 0.0f, 60.0f };
		edge.trans = Vec3{ std::tan(0.5f * camera.fov_y) * camera.aspect * 60.0f, 0.0f, 60.0f };
		const std::vector<render::SunCascade> sun = render::sun_cascades(
				render::WorldShadowSettings{}, camera, 100.0f, vec::normalize(Vec3{ 0.3f, -1.0f, 0.2f }));
		const auto set_up = [&](const core::level::LevelTransform &p_at, std::vector<render::TreeView> p_views,
									float p_minimum) {
			render::TreeForest forest({ chain_rig() }, { render::TreePlacement{ 0, p_at } });
			forest.set_views(std::move(p_views));
			forest.set_screen(camera);
			forest.set_screen_box(0, Vec3{ -0.1f, -0.1f, -0.1f }, Vec3{ 0.1f, 0.1f, 0.1f }, p_minimum);
			forest.frame(0.1f, Vec3{}, wind);
			return forest.sim(0) != nullptr;
		};
		CHECK(set_up(ahead, { render::main_view(camera) }, 0.0f));
		CHECK_FALSE(set_up(ahead, { render::main_view(camera) }, 0.03f));
		CHECK_FALSE(set_up(ahead, render::cull_views(camera, sun), 0.03f));
		CHECK(set_up(edge, render::cull_views(camera, sun), 0.03f));
		CHECK_FALSE(set_up(edge, { render::main_view(camera) }, 0.03f));
		render::TreeForest cached({ chain_rig() }, { render::TreePlacement{ 0, ahead } });
		cached.set_cull_views(camera, sun);
		cached.set_screen(camera);
		cached.set_screen_box(0, Vec3{ -0.1f, -0.1f, -0.1f }, Vec3{ 0.1f, 0.1f, 0.1f }, 0.03f);
		cached.frame(0.1f, Vec3{}, wind);
		CHECK(cached.sim(0) == nullptr);
	}

	// SOURCE: notes R20-VG-trees C1, C2, checker C4 and R17-VG-screencull Q5: a tree's cull sphere and screen box
	// come from its stored main mesh bounds box, not its rest bones, and no break, uproot or restore changes it.
	TEST_CASE("render.trees.unit: a tree's cull sphere and screen box come from its stored mesh bounds box, not its "
			  "rest bones, and stay fixed through breaks and uproots") {
		const render::TreeWind wind = render::tree_wind({}, render::LevelWind{ 91.485f, 2.0f });
		CHECK(render::VegetationSystemSettings{}.shadow_mesh_enable);
		CHECK(render::VegetationSystemSettings{}.use_shadow_lod_offset);
		CHECK(render::VegetationSystemSettings{}.force_shadow_lod == -1);
		const render::ViewCamera camera;
		core::level::LevelTransform at;
		at.trans = Vec3{ 0.0f, 0.0f, 100.0f };
		const render::TreeLocalBox mesh_box =
				render::TreeLocalBox::from_bounds(Vec3{ -5.0f, -1.0f, -5.0f }, Vec3{ 5.0f, 20.0f, 5.0f });
		const std::vector<std::optional<render::TreeLocalBox>> boxes{ mesh_box };
		render::TreeForest forest({ chain_rig() }, { render::TreePlacement{ 0, at } },
				render::VegetationSystemSettings{}, boxes);
		const render::TreeSphere sphere = render::tree_cull_sphere(at, mesh_box);
		CHECK(forest.local_box(0).low() == mesh_box.low());
		CHECK(forest.local_box(0).high() == mesh_box.high());
		CHECK(forest.cull_centre(0).x == doctest::Approx(sphere.centre.x));
		CHECK(forest.cull_centre(0).y == doctest::Approx(sphere.centre.y));
		CHECK(forest.cull_centre(0).z == doctest::Approx(sphere.centre.z));
		CHECK(forest.cull_radius(0) == doctest::Approx(sphere.radius));
		render::TreeView tight;
		tight.planes.fill(render::TreePlane{ Vec3{ 0.0f, -1.0f, 0.0f }, 1000.0f });
		tight.planes[0] = render::TreePlane{ Vec3{ -1.0f, 0.0f, 0.0f }, -sphere.radius };
		CHECK(render::tree_view_sees(tight, forest.cull_centre(0), forest.cull_radius(0)));
		tight.planes[0].distance = -sphere.radius - 0.01f;
		CHECK_FALSE(render::tree_view_sees(tight, forest.cull_centre(0), forest.cull_radius(0)));
		forest.set_cull_views(camera, {});
		forest.set_screen(camera, 1.0f);
		forest.set_screen_box(0, mesh_box.low(), mesh_box.high(), 0.03f);
		forest.frame(0.1f, Vec3{}, wind);
		CHECK(forest.sim(0) != nullptr);
		const Vec3 before_centre = forest.cull_centre(0);
		const float before_radius = forest.cull_radius(0);
		forest.break_tree(0, 2);
		forest.frame(render::kTreeStep, Vec3{}, wind);
		forest.uproot_tree(0);
		forest.restore();
		CHECK(forest.cull_radius(0) == doctest::Approx(before_radius));
		CHECK(forest.cull_centre(0).x == doctest::Approx(before_centre.x));
		CHECK(forest.cull_centre(0).y == doctest::Approx(before_centre.y));
		CHECK(forest.cull_centre(0).z == doctest::Approx(before_centre.z));
		render::TreeForest fallback({ chain_rig() }, { render::TreePlacement{ 0, at } });
		CHECK(fallback.cull_radius(0) < forest.cull_radius(0));
		fallback.set_cull_views(camera, {});
		fallback.set_screen(camera, 1.0f);
		fallback.set_screen_box(0, fallback.local_box(0).low(), fallback.local_box(0).high(), 0.03f);
		fallback.frame(0.1f, Vec3{}, wind);
		CHECK(fallback.sim(0) == nullptr);
	}

	// SOURCE: notes R15-VG-cull R7 and K18: a tree out of every view past 20 counts is freed and draws unskinned, so
	// a bone slot it still holds is one a freed tree kept.
	TEST_CASE("render.trees.unit: a bone slot held by a tree whose simulation was freed is counted, and none while "
			  "every holder is posed") {
		const render::TreeWind wind = render::tree_wind({}, render::LevelWind{ 91.485f, 2.0f });
		core::level::LevelTransform behind, ahead;
		behind.trans = Vec3{ -40.0f, 0.0f, 0.0f };
		ahead.trans = Vec3{ 40.0f, 0.0f, 0.0f };
		render::TreeForest forest(
				{ chain_rig() }, { render::TreePlacement{ 0, behind }, render::TreePlacement{ 0, ahead } });
		forest.set_views(std::vector<render::TreeView>{ view_along_x(-1.0f) });
		forest.frame(0.1f, Vec3{}, wind);
		REQUIRE(forest.posed(0));
		const std::vector<int32_t> held{ 0, -1 };
		CHECK(render::tree_slots_without_pose(held, forest) == 0);
		forest.set_views(std::vector<render::TreeView>{ view_along_x(1.0f) });
		for (int u = 0; u < 40; ++u) {
			forest.frame(render::kTreeStep, Vec3{}, wind);
		}
		REQUIRE(forest.sim(0) == nullptr);
		CHECK(render::tree_slots_without_pose(held, forest) == 1);
		CHECK(render::tree_slots_without_pose(std::vector<int32_t>{ -1, -1 }, forest) == 0);
	}

	// SOURCE: notes R15-VG-cull R6 1, TV7 and its checker (K19 and the 176 + 304 x nodes bytes).
	TEST_CASE("render.trees.unit: over SimulationMemKbClient the tree with the oldest stamp is freed first, and a tree "
			  "stamped this count never is") {
		const render::TreeWind wind = render::tree_wind({}, render::LevelWind{ 91.485f, 2.0f });
		render::VegetationSystemSettings small;
		small.simulation_mem_kb_client = 4;
		std::vector<render::TreePlacement> three;
		for (const float x : { -40.0f, 30.0f, 40.0f }) {
			core::level::LevelTransform at;
			at.trans = Vec3{ x, 0.0f, 0.0f };
			three.push_back(render::TreePlacement{ 0, at });
		}
		render::TreeForest forest({ chain_rig() }, three, small);
		forest.set_views(std::nullopt);
		forest.frame(0.1f, Vec3{}, wind);
		forest.frame(render::kTreeStep, Vec3{}, wind);
		const size_t each = render::kTreeSimulationHeader + render::kTreeSimulationPerNode * 5;
		CHECK(forest.simulation_bytes() == 3 * each);
		CHECK(forest.evicted() == 0);
		forest.set_views(std::vector<render::TreeView>{ view_along_x(1.0f) });
		forest.frame(render::kTreeStep, Vec3{}, wind);
		CHECK(forest.evicted() == 1);
		CHECK(forest.sim(0) == nullptr);
		CHECK(forest.sim(1) != nullptr);
		CHECK(forest.sim(2) != nullptr);
		CHECK(forest.simulation_bytes() == 2 * each);
	}

	// SOURCE: notes R15-VG-cull R6 1, R6 3, K18 and K19: a broken client tree is neither evicted nor released.
	TEST_CASE("render.trees.unit: a broken tree out of every view is neither evicted over SimulationMemKbClient nor "
			  "released after 20 counts, and is once uprooted") {
		const render::TreeWind wind = render::tree_wind({}, render::LevelWind{ 91.485f, 2.0f });
		render::VegetationSystemSettings small;
		small.simulation_mem_kb_client = 4;
		std::vector<render::TreePlacement> three;
		for (const float x : { -40.0f, 30.0f, 40.0f }) {
			core::level::LevelTransform at;
			at.trans = Vec3{ x, 0.0f, 0.0f };
			three.push_back(render::TreePlacement{ 0, at });
		}
		render::TreeForest forest({ chain_rig() }, three, small);
		forest.set_views(std::nullopt);
		forest.frame(0.1f, Vec3{}, wind);
		forest.frame(render::kTreeStep, Vec3{}, wind);
		forest.break_tree(0, 2);
		const render::TreeSim *held = forest.sim(0);
		REQUIRE(held != nullptr);
		const size_t each = render::kTreeSimulationHeader + render::kTreeSimulationPerNode * 5;
		forest.set_views(std::vector<render::TreeView>{ view_along_x(1.0f) });
		for (int u = 0; u < 30; ++u) {
			forest.frame(render::kTreeStep, Vec3{}, wind);
			CHECK_FALSE(forest.stamped(0));
		}
		CHECK(forest.sim(0) == held);
		CHECK(forest.evicted() == 0);
		CHECK(forest.released() == 0);
		CHECK(forest.simulation_bytes() == 3 * each);
		forest.uproot_tree(0);
		forest.frame(render::kTreeStep, Vec3{}, wind);
		CHECK(forest.sim(0) == nullptr);
		CHECK(forest.evicted() == 1);
		CHECK(forest.simulation_bytes() == 2 * each);
	}

	TEST_CASE("render.trees.unit: a frame moves a tree only when it steps, and keeps the poses tree_bone_poses gives") {
		const render::TreeWind wind = render::tree_wind({}, render::LevelWind{ 91.485f, 2.0f });
		core::level::LevelTransform placed;
		placed.trans = Vec3{ 3.0f, 1.0f, -2.0f };
		placed.scale = 1.3f;
		render::TreeForest forest({ chain_rig() }, { render::TreePlacement{ 0, placed } });
		forest.keep_poses(true);
		auto same_poses = [&] { return forest.poses(0) == render::tree_bone_poses(*forest.sim(0), placed); };
		forest.frame(0.1f, Vec3{}, wind);
		REQUIRE(forest.posed(0));
		CHECK(forest.moved(0));
		CHECK(same_poses());
		const uint64_t steps = forest.steps();
		forest.frame(0.005f, Vec3{}, wind);
		CHECK_FALSE(forest.stepped(0));
		CHECK_FALSE(forest.moved(0));
		CHECK(forest.steps() == steps);
		CHECK(same_poses());
		forest.frame(0.012f, Vec3{}, wind);
		CHECK(forest.moved(0));
		CHECK(forest.steps() == steps + 1);
		CHECK(same_poses());

		render::TreeForest bare({ chain_rig() }, { render::TreePlacement{ 0, placed } });
		bare.frame(0.1f, Vec3{}, wind);
		CHECK(bare.moved(0));
		CHECK(bare.poses(0).empty());
	}

	TEST_CASE("render.trees.unit: the posed hook runs on the step lanes once per tree a step poses, with that step's "
			  "poses, and never on a frame without a step") {
		const render::TreeWind wind = render::tree_wind({}, render::LevelWind{ 91.485f, 2.0f });
		std::vector<render::TreePlacement> crowd;
		for (int k = 0; k < 24; ++k) {
			core::level::LevelTransform placed;
			placed.trans = Vec3{ float(k) * 3.0f, 0.0f, float(k % 5) };
			crowd.push_back(render::TreePlacement{ 0, placed });
		}
		render::TreeForest forest({ chain_rig() }, crowd);
		forest.keep_poses(true);
		std::vector<int> calls(crowd.size(), 0);
		std::vector<std::vector<core::Transform>> seen(crowd.size());
		const auto hook = [&](size_t p_tree) {
			++calls[p_tree];
			seen[p_tree] = forest.poses(p_tree);
		};
		size_t step_frames = 0, quiet_frames = 0;
		for (const float dt : { 0.1f, 0.005f, 0.012f, 0.004f, 0.004f, 0.02f, 0.001f }) {
			std::fill(calls.begin(), calls.end(), 0);
			forest.frame(dt, Vec3{}, wind, hook);
			size_t moved = 0;
			for (size_t t = 0; t < crowd.size(); ++t) {
				const bool posed_now = forest.moved(t) && forest.posed(t);
				CHECK_MESSAGE(calls[t] == (posed_now ? 1 : 0), "tree " << t << " dt " << dt);
				if (posed_now) {
					CHECK(seen[t] == render::tree_bone_poses(*forest.sim(t), crowd[t].transform));
					++moved;
				}
			}
			step_frames += moved > 0 ? 1 : 0;
			quiet_frames += moved == 0 ? 1 : 0;
		}
		CHECK(step_frames >= 3);
		CHECK(quiet_frames >= 2);
	}

	TEST_CASE("render.trees.unit: the tree skin opens the vertex program, declares its bone and texture once, and "
			  "refuses vertices outside model space") {
		const std::string with_vertex = "shader_type spatial;\nrender_mode blend_mix, cull_back;\nuniform float a;\n"
										"void vertex() {\n\tUV = UV;\n}\nvoid fragment() {\n\tALBEDO = vec3(a);\n}\n";
		core::Result<std::string> skinned = render::tree_skin_shader(with_vertex);
		REQUIRE(skinned.ok());
		const std::string head = "render_mode blend_mix, cull_back;\ninstance uniform int " +
				std::string(render::kTreeBoneParam) + " = -1;\nglobal uniform sampler2DArray " +
				std::string(render::kTreeBonesGlobal) + ";\nuniform float a;\n";
		CHECK(skinned->find(head) != std::string::npos);
		const size_t vertex =
				skinned->find("void vertex() {\n\tif (" + std::string(render::kTreeBoneParam) + " >= 0) {");
		CHECK(vertex != std::string::npos);
		CHECK(skinned->find("\tUV = UV;\n}\nvoid fragment()") > vertex);
		CHECK(skinned->find("BONE_INDICES") != std::string::npos);
		CHECK(skinned->find("texelFetch(" + std::string(render::kTreeBonesGlobal) + ", bf3_at, 0)") !=
				std::string::npos);
		CHECK(skinned->find("ivec3((bf3_b % 512) * 3, 0, bf3_b / 512)") != std::string::npos);
		CHECK(!render::tree_skin_shader(*skinned).ok());

		core::Result<std::string> added =
				render::tree_skin_shader("shader_type spatial;\nvoid fragment() {\n\tALBEDO = vec3(1.0);\n}\n");
		REQUIRE(added.ok());
		CHECK(added->find("\t}\n}\nvoid fragment()") != std::string::npos);
		CHECK(added->find("shader_type spatial;\ninstance uniform int ") == 0);
		CHECK(!render::tree_skin_shader("shader_type spatial;\nrender_mode world_vertex_coords;\nvoid fragment() {}\n")
						.ok());
		CHECK(!render::tree_skin_shader("shader_type canvas_item;\nvoid fragment() {}\n").ok());
	}

	TEST_CASE("render.trees.unit: a tree's bone texels move a vertex as its poses do, and the posed bone boxes hold "
			  "every skinned vertex") {
		render::TreeSim sim(chain_rig());
		for (int i = 0; i < 200; ++i) {
			sim.step(Vec3{ 0.4f, 0.0f, 0.2f });
		}
		const std::vector<core::Transform> poses = sim.bone_offsets();
		std::vector<float> texels(poses.size() * render::kTreeBoneFloats);
		render::tree_bone_texels(poses, texels.data());
		render::PreparedSurface surface;
		uint32_t seed = 12345u;
		auto next = [&seed] {
			seed = seed * 1664525u + 1013904223u;
			return float(seed >> 8) / float(1u << 24);
		};
		for (int v = 0; v < 64; ++v) {
			surface.positions.insert(surface.positions.end(), { next() * 2.0f - 1.0f, next() * 4.0f, next() - 0.5f });
			const float w[4] = { next(), next(), next(), 0.0f };
			const float sum = w[0] + w[1] + w[2];
			for (int l = 0; l < 4; ++l) {
				surface.bones.push_back(int32_t(next() * float(poses.size())) % int32_t(poses.size()));
				surface.weights.push_back(w[l] / sum);
			}
		}
		std::vector<render::TreeBoneBox> boxes;
		render::add_tree_bone_boxes(surface, boxes);
		const std::optional<std::pair<Vec3, Vec3>> bounds = render::tree_posed_bounds(boxes, poses);
		REQUIRE(bounds.has_value());
		size_t outside = 0;
		for (size_t v = 0; v < surface.vertex_count(); ++v) {
			const Vec3 p{ surface.positions[v * 3], surface.positions[v * 3 + 1], surface.positions[v * 3 + 2] };
			Vec3 by_pose{}, by_texel{};
			for (size_t l = 0; l < 4; ++l) {
				const size_t b = size_t(surface.bones[v * 4 + l]);
				const float w = surface.weights[v * 4 + l];
				by_pose = vec::add(by_pose, vec::scale(poses[b].transform_point(p), w));
				for (size_t i = 0; i < 3; ++i) {
					const float *row = &texels[b * render::kTreeBoneFloats + i * 4];
					by_texel[i] += w * (row[0] * p.x + row[1] * p.y + row[2] * p.z + row[3]);
				}
			}
			CHECK(vec::length(vec::sub(by_pose, by_texel)) <= 1e-4f);
			for (size_t i = 0; i < 3; ++i) {
				outside += by_pose[i] < bounds->first[i] - 1e-4f || by_pose[i] > bounds->second[i] + 1e-4f ? 1 : 0;
			}
		}
		CHECK(outside == 0);
		CHECK(vec::length(vec::sub(poses[3].trans, Vec3{})) > 0.0f);
	}

	TEST_CASE(
			"render.trees.unit: the bone texture's slots hold whole trees in one-row layers sized once for every tree, "
			"and the lowest freed slot is taken next") {
		render::TreeBoneSlots slots(100, 34);
		CHECK(slots.layers() == 7);
		std::set<uint32_t> firsts;
		std::vector<uint32_t> order;
		for (int k = 0; k < 100; ++k) {
			const std::optional<uint32_t> first = slots.take();
			REQUIRE(first.has_value());
			CHECK(*first % render::kTreeBonesPerRow + 34 <= render::kTreeBonesPerRow);
			CHECK(render::TreeBoneSlots::layer_of(*first) < slots.layers());
			firsts.insert(*first);
			order.push_back(*first);
		}
		CHECK(firsts.size() == 100);
		CHECK_FALSE(slots.take().has_value());
		CHECK(order[1] == 34);
		CHECK(order[15] == render::kTreeBonesPerRow);
		slots.give_back(order[40]);
		slots.give_back(order[3]);
		CHECK(slots.taken() == 98);
		CHECK(slots.take() == order[3]);
		CHECK(slots.take() == order[40]);
		CHECK(render::TreeBoneSlots::layer_of(order[40]) == 2);
		CHECK(render::kTreeBoneLayerBytes == size_t(render::kTreeBoneTextureWidth) * 16);
	}

	TEST_CASE("render.trees.unit: a tree settles still without wind and keeps moving downwind with it") {
		render::TreeSim calm(chain_rig());
		const TreeRig &chain = calm.rig();
		CHECK(chain.rigid == std::vector<uint8_t>{ 0, 0, 0, 1, 1 });
		CHECK(chain.tips == std::vector<uint32_t>{ 0, 2, 2, 3, 4 });
		CHECK(chain.driven == std::vector<uint32_t>{ 2, 3, 4 });
		motion(calm, Vec3{}, 4000);
		CHECK(motion(calm, Vec3{}, 200) < 1e-5f);
		for (size_t c = 1; c < calm.positions().size(); ++c) {
			if (chain.children[c].size() == 1) {
				const Vec3 bone = vec::sub(calm.positions()[chain.tips[c]], calm.positions()[c]);
				CHECK(vec::length(bone) == doctest::Approx(chain.length[c]).epsilon(1e-4));
			}
		}

		const render::TreeWind wind = render::tree_wind({}, render::LevelWind{ 0.0f, 2.0f });
		render::TreeSim windy(chain_rig());
		float most = 0.0f, downwind = 0.0f;
		for (int s = 0; s < 4000; ++s) {
			const Vec3 f = render::tree_gust(wind, Vec3{}, float(s) * render::kTreeStep);
			most = std::fmax(most, motion(windy, f, 1));
			downwind += vec::sub(windy.positions()[2], calm.positions()[2]).x;
		}
		CHECK(most > 1e-4f);
		CHECK(downwind > 0.0f);

		const std::vector<core::Transform> offsets = windy.bone_offsets();
		REQUIRE(offsets.size() == windy.positions().size());
		for (size_t i = 0; i < offsets.size(); ++i) {
			const Vec3 at = offsets[i].transform_point(windy.rig().rest[i].trans);
			CHECK(vec::length(vec::sub(at, windy.positions()[i])) < 1e-4f);
			CHECK(offsets[i].determinant() == doctest::Approx(1.0f).epsilon(1e-4));
		}
	}

	TEST_CASE("render.trees.unit: R13-VG-nodes' local-influence gust, sources and splash choice") {
		// SOURCE: notes R13-VG-nodes TV1: g(0.015 s) = 1.12629, g(0.5 s) = 0.05862, g(1.0 s) = 0.46529.
		CHECK(render::tree_influence_gust(0.015f) == doctest::Approx(1.12629f).epsilon(2e-5));
		CHECK(render::tree_influence_gust(0.5f) == doctest::Approx(0.05862f).epsilon(5e-4));
		CHECK(render::tree_influence_gust(1.0f) == doctest::Approx(0.46529f).epsilon(5e-5));
		float lowest = 1.0f;
		for (int k = 0; k < 4000; ++k) {
			lowest = std::min(lowest, render::tree_influence_gust(float(k) * 0.01f));
		}
		CHECK(lowest == 0.0f);

		const render::TreeInfluence soldier = render::soldier_influence(Vec3{ 1.0f, 0.0f, 0.0f });
		CHECK(soldier.kind == render::TreeInfluenceKind::Soldier);
		CHECK(soldier.radius == 3.0f);
		CHECK(soldier.strength == 1.0f);
		CHECK(vec::length(vec::sub(soldier.centre, Vec3{ 1.0f, 1.0f, 0.0f })) == 0.0f);
		const render::TreeInfluence rotor = render::rotor_influence(Vec3{ 6.0f, 12.0f, 0.0f }, 0.5f);
		CHECK(rotor.kind == render::TreeInfluenceKind::Rotor);
		CHECK(rotor.strength == doctest::Approx(0.25f));
		CHECK(rotor.radius == doctest::Approx(11.25f));
		// SOURCE: notes R13-VG-nodes TV4: ShockwaveRadius 5 m and ShockwaveImpulse 200 give radius 20 m and strength
		// 5.3; the splash for a tree at (500, 30, -200) 5 m from the explosion is the distant one, q = 26.7.
		const Vec3 tree{ 500.0f, 30.0f, -200.0f };
		render::TreeInfluence blast = render::explosion_influence(Vec3{ 505.0f, 30.0f, -200.0f }, 5.0f, 200.0f);
		CHECK(blast.kind == render::TreeInfluenceKind::Explosion);
		CHECK(blast.radius == doctest::Approx(20.0f));
		CHECK(blast.strength == doctest::Approx(5.3f));
		blast.centre = vec::sub(blast.centre, tree);
		CHECK(render::tree_influence_event(blast, tree) == render::TreeInfluenceEvent::SplashDistant);
		CHECK(std::fabs(vec::length(vec::sub(blast.centre, tree)) / blast.radius - 26.7f) <= 0.05f);
		CHECK(render::tree_influence_event(blast, Vec3{}) == render::TreeInfluenceEvent::SplashNear);
		CHECK(render::tree_influence_event(rotor, tree) == render::TreeInfluenceEvent::LocalWind);
		CHECK(render::tree_influence_event(soldier, tree) == render::TreeInfluenceEvent::None);
	}

	TEST_CASE(
			"render.trees.unit: a tree takes up to two influence records a frame from the spheres that reach its box, "
			"and steps with them when stale") {
		const std::shared_ptr<const TreeRig> rig = chain_rig();
		core::level::LevelTransform near_tree, far_tree;
		near_tree.trans = Vec3{ 0.0f, 0.0f, 0.0f };
		far_tree.trans = Vec3{ 40.0f, 0.0f, 0.0f };
		render::TreeForest forest(
				{ rig }, { render::TreePlacement{ 0, near_tree }, render::TreePlacement{ 0, far_tree } });
		const render::TreeWind calm{};
		forest.frame(render::kTreeStep, Vec3{}, calm);
		REQUIRE(forest.sim(0) != nullptr);
		REQUIRE(forest.sim(1) != nullptr);
		const std::vector<render::TreeInfluence> sources = { render::soldier_influence(Vec3{ 1.0f, 0.0f, 0.0f }),
			render::rotor_influence(Vec3{ 42.0f, 2.0f, 0.0f }, 0.5f),
			render::soldier_influence(Vec3{ -1.0f, 0.0f, 0.0f }),
			render::explosion_influence(Vec3{ 30.0f, 0.0f, 0.0f }, 5.0f, 200.0f),
			render::soldier_influence(Vec3{ 44.5f, 0.0f, 0.0f }) };
		forest.frame(render::kTreeStep, Vec3{}, calm, {}, sources);
		REQUIRE(forest.influences(0).size() == 2);
		CHECK(vec::length(vec::sub(forest.influences(0)[0].centre, Vec3{ 1.0f, 1.0f, 0.0f })) < 1e-6f);
		CHECK(vec::length(vec::sub(forest.influences(0)[1].centre, Vec3{ -1.0f, 1.0f, 0.0f })) < 1e-6f);
		REQUIRE(forest.influences(1).size() == 2);
		CHECK(forest.influences(1)[0].kind == render::TreeInfluenceKind::Rotor);
		CHECK(vec::length(vec::sub(forest.influences(1)[0].centre, Vec3{ 2.0f, 2.0f, 0.0f })) < 1e-5f);
		CHECK(forest.influences(1)[1].kind == render::TreeInfluenceKind::Explosion);
		CHECK(vec::length(vec::sub(forest.influences(1)[1].centre, Vec3{ -10.0f, 0.0f, 0.0f })) < 1e-5f);
		using Event = std::pair<size_t, render::TreeInfluenceEvent>;
		CHECK(forest.events() ==
				std::vector<Event>{ { 1, render::TreeInfluenceEvent::LocalWind },
						{ 1, render::TreeInfluenceEvent::SplashDistant } });

		const Vec3 away{ 1000.0f, 0.0f, 0.0f };
		for (int k = 0; k <= int(render::kTreeIdleCounts); ++k) {
			forest.frame(render::kTreeStep, away, calm);
		}
		const uint64_t before = forest.steps();
		forest.frame(render::kTreeStep, away, calm);
		CHECK(forest.steps() == before);
		forest.frame(render::kTreeStep, away, calm, {}, std::span(sources.data(), 1));
		CHECK(forest.moved(0));
		CHECK(!forest.moved(1));
		CHECK(forest.influenced_steps() > 0);
		forest.frame(render::kTreeStep, away, calm);
		CHECK(!forest.moved(0));
		CHECK(forest.influences(0).empty());
	}

	// SOURCE: notes R17-VG-effects E3, E4 and E9 with its checker: influence events only on a tree with no live parts,
	// and a broken tree's GroundImpactEffect once after more than 6 ground clamps, at most 2 counted a step.
	TEST_CASE("render.trees.unit: R17-VG-effects' forest triggers: a broken tree takes influences but spawns no wind "
			  "or splash effect, and spawns its ground impact once when its branches meet the ground") {
		const std::shared_ptr<const TreeRig> rig = chain_rig();
		render::LevelTrees trees;
		trees.rigs = { rig };
		core::level::LevelTransform whole_at, broken_at;
		broken_at.trans = Vec3{ 40.0f, 0.0f, 0.0f };
		trees.trees = { render::TreePlacement{ 0, whole_at }, render::TreePlacement{ 0, broken_at } };
		trees.objects = { 10, 11 };
		trees.breaks = { std::nullopt };
		core::gameplay::TreeEffects names;
		names.local_wind = "wind";
		names.ground_impact = "ground";
		trees.effects = { names };
		render::TreeForest forest(trees.rigs, trees.trees);
		godot_side::TreeBreaks breaks;
		breaks.reset(&trees);
		const render::TreeWind calm{};
		forest.frame(render::kTreeStep, Vec3{ 20.0f, 0.0f, 0.0f }, calm);
		REQUIRE(forest.sim(1) != nullptr);
		forest.break_tree(1, 2);
		const core::Transform lying{ Vec3{ 0.0f, -1.0f, 0.0f }, Vec3{ 1.0f, 0.0f, 0.0f }, Vec3{ 0.0f, 0.0f, 1.0f },
			Vec3{ 0.0f, -2.0f, 0.0f } };
		forest.drive_tree(1, 2, lying);
		const std::vector<render::TreeInfluence> rotors = { render::rotor_influence(Vec3{ 0.0f, 2.0f, 0.0f }, 0.5f),
			render::rotor_influence(Vec3{ 42.0f, 2.0f, 0.0f }, 0.5f) };
		size_t ground_frame = 0, grounds = 0;
		for (size_t k = 1; k <= 20; ++k) {
			forest.frame(render::kTreeStep, Vec3{ 20.0f, 0.0f, 0.0f }, calm, {},
					k == 1 ? std::span<const render::TreeInfluence>(rotors) : std::span<const render::TreeInfluence>());
			if (k == 1) {
				CHECK(forest.influences(1).size() == 1);
				using Event = std::pair<size_t, render::TreeInfluenceEvent>;
				CHECK(forest.events() == std::vector<Event>{ { 0, render::TreeInfluenceEvent::LocalWind } });
			}
			breaks.forest_effects(forest);
			if (!forest.ground_impacts().empty()) {
				ground_frame = ground_frame == 0 ? k : ground_frame;
				grounds += forest.ground_impacts().size();
			}
		}
		std::printf("render.trees.unit: the broken tree counted %u ground clamps, its ground impact in frame %zu\n",
				unsigned(forest.sim(1)->ground_clamps()), ground_frame);
		CHECK(grounds == 1);
		CHECK(ground_frame >= 4);
		REQUIRE(breaks.effects().size() == 2);
		CHECK(breaks.effects()[0].blueprint == "wind");
		CHECK(breaks.effects()[0].tree == 0);
		CHECK(vec::length(breaks.effects()[0].transform.trans) < 1e-6f);
		CHECK(breaks.effects()[1].blueprint == "ground");
		CHECK(breaks.effects()[1].tree == 1);
		const Vec3 last = forest.sim(1)->positions()[rig->stem_bones - 1];
		CHECK(breaks.effects()[1].transform.trans.y < 0.0f);
		CHECK(vec::length(vec::sub(breaks.effects()[1].transform.trans, vec::add(broken_at.trans, last))) < 0.5f);
	}

	// SOURCE: notes R15-VG-split S5 and its checker: the rebuild's ground clamps count at most 2 a step from the
	// start, and only the GroundImpactEffect needs a tree with parts.
	TEST_CASE("render.trees.unit: ground clamps count on an unbroken tree too, at most 2 a step") {
		const std::shared_ptr<const TreeRig> grounded = chain_rig(10.0f);
		render::TreeSim sim(grounded);
		for (int k = 1; k <= 8; ++k) {
			sim.step(Vec3{});
			CHECK(sim.ground_clamps() == uint32_t(k));
		}
	}

	// SOURCE: notes R13-VG-nodes N2 and N3, R17-VG-impact I1 and R17-VG-effects E1 with their checkers: a client
	// tree's physics contact above 0.1 m/s bends its non-stem subtree and spawns CollisionEffect when intact.
	TEST_CASE("render.trees.unit: a client tree takes a presented physics contact as a bend with a body and one "
			  "collision splash") {
		const std::shared_ptr<const TreeRig> rig = chain_rig();
		render::LevelTrees trees;
		trees.rigs = { rig };
		core::level::LevelTransform at;
		trees.trees = { render::TreePlacement{ 0, at } };
		trees.objects = { 10 };
		trees.breaks = { std::nullopt };
		core::gameplay::TreeEffects names;
		names.collision = "cs";
		trees.effects = { names };
		render::TreeForest forest(trees.rigs, trees.trees);
		const render::TreeWind calm{};
		forest.frame(render::kTreeStep, Vec3{}, calm);
		REQUIRE(forest.sim(0) != nullptr);
		godot_side::TreeBreaks breaks;
		breaks.reset(&trees);
		const std::vector<Vec3> before = forest.sim(0)->velocities();
		host::PresentationFrame frame;
		frame.valid = true;
		frame.tree_contacts[0] = host::PresentedTreeContact{ 10, Vec3{ 0.0f, 1.0f, 0.0f }, Vec3{ 8.0f, 0.0f, 0.0f },
			2000.0f };
		frame.tree_contact_total = 1;
		breaks.take(frame, forest);
		const float share = render::kTreeBendShare * (rig->height[4] - rig->height[1] + 1.0f) /
				forest.sim(0)->stiffness()[4];
		const Vec3 want = vec::scale(Vec3{ 1.0f, 0.0f, 0.0f }, 4.0f * share);
		REQUIRE(forest.sim(0)->velocities().size() == before.size());
		for (size_t n = 1; n <= 3; ++n) {
			CHECK(vec::length(vec::sub(forest.sim(0)->velocities()[n], before[n])) == 0.0f);
		}
		CHECK(vec::length(vec::sub(vec::sub(forest.sim(0)->velocities()[4], before[4]), want)) < 1e-4f);
		CHECK(breaks.stats().collisions == 1);
		CHECK(breaks.stats().bends == 1);
		REQUIRE(breaks.effects().size() == 1);
		CHECK(breaks.effects()[0].blueprint == "cs");
	}

	TEST_CASE("render.trees.unit: R13-VG-nodes' node states: a ripped piece hides and stops, an uprooted node 1 hides "
			  "alone, a broken stem scales its W and K and follows its part") {
		const render::TreeWind wind = render::tree_wind({}, render::LevelWind{ 0.0f, 2.0f });
		render::TreeSim ripped(chain_rig());
		for (int k = 0; k < 200; ++k) {
			ripped.step(render::tree_gust(wind, Vec3{}, float(k) * render::kTreeStep));
		}
		ripped.rip(4);
		CHECK(ripped.states()[4] == (render::kTreeNodeDetached | render::kTreeNodeHidden));
		CHECK(ripped.states()[3] == 0);
		const Vec3 moving = ripped.positions()[3];
		float moved = 0.0f;
		for (int k = 200; k < 600; ++k) {
			ripped.step(render::tree_gust(wind, Vec3{}, float(k) * render::kTreeStep));
			moved = std::max(moved, vec::length(vec::sub(ripped.positions()[3], moving)));
		}
		CHECK(moved > 1e-4f);
		const std::vector<core::Transform> ripped_skins = ripped.bone_offsets();
		CHECK(ripped_skins[4].determinant() == 0.0f);
		CHECK(vec::length(ripped_skins[4].trans) == 0.0f);
		CHECK(ripped_skins[3].determinant() == doctest::Approx(1.0f).epsilon(1e-4));

		render::TreeSim uprooted(chain_rig());
		uprooted.uproot();
		CHECK(uprooted.states()[1] == (render::kTreeNodeFrozen | render::kTreeNodeDetached | render::kTreeNodeHidden));
		const std::vector<core::Transform> uprooted_skins = uprooted.bone_offsets();
		CHECK(uprooted_skins[1].determinant() == 0.0f);
		for (size_t i = 2; i < uprooted_skins.size(); ++i) {
			CHECK(uprooted.states()[i] == 0);
			CHECK(uprooted_skins[i].determinant() == doctest::Approx(1.0f).epsilon(1e-4));
		}

		render::TreeSim broken(chain_rig());
		const TreeRig &rig = broken.rig();
		broken.break_stem(2);
		CHECK(broken.states()[2] == (render::kTreeNodePhysics | render::kTreeNodeFrozen));
		// SOURCE: notes R13-VG-nodes N4 checker: the broken node's K ends at 1 x 0.85 and its W, a stem node's, at 0,
		// while its childless children keep theirs.
		CHECK(broken.stiffness()[2] == doctest::Approx(0.85f));
		CHECK(broken.wind()[2] == 0.0f);
		for (const size_t i : { size_t(1), size_t(3), size_t(4) }) {
			CHECK(broken.stiffness()[i] == rig.stiffness[i]);
			CHECK(broken.wind()[i] == rig.wind[i]);
		}
		const core::Transform fallen{ Vec3{ 1, 0, 0 }, Vec3{ 0, 0, 1 }, Vec3{ 0, -1, 0 }, Vec3{ 2.0f, 0.5f, 0.0f } };
		for (int k = 0; k < 50; ++k) {
			broken.drive(2, fallen);
			broken.step(render::tree_gust(wind, Vec3{}, float(k) * render::kTreeStep));
		}
		CHECK(vec::length(vec::sub(broken.frames()[2].trans, fallen.trans)) == 0.0f);
		CHECK(vec::length(vec::sub(broken.frames()[2].up, fallen.up)) == 0.0f);
		CHECK(vec::length(vec::sub(
					  broken.positions()[3], vec::add(fallen.trans, vec::scale(fallen.up, rig.length[2])))) < 1e-5f);
	}

	TEST_CASE("render.trees.unit: the own soldier feeds the trees a soldier sphere on foot and none when seated") {
		const std::unique_ptr<host::PresentationFrame> frame = std::make_unique<host::PresentationFrame>();
		frame->valid = true;
		frame->stats.spawned = true;
		frame->stats.slot = 3;
		frame->own_curr.mode = sim::MoveMode::OnGround;
		frame->own_curr.flags = sim::soldier_flags::kAlive;
		frame->own_curr.life = 100;
		frame->own_curr.position = { 4.0f, 2.0f, -6.0f };
		REQUIRE(host::present_own_alive(*frame));
		const std::vector<render::TreeInfluence> on_foot = godot_side::tree_soldier_sources(frame.get(), 0);
		REQUIRE(on_foot.size() == 1);
		CHECK(on_foot[0].kind == render::TreeInfluenceKind::Soldier);
		CHECK(vec::length(vec::sub(on_foot[0].centre, Vec3{ 4.0f, 3.0f, -6.0f })) < 1e-6f);

		frame->vehicle_count = 1;
		frame->vehicles[0].seat_count = 2;
		frame->vehicles[0].occupants.fill(uint8_t(net::kNoVehicleOccupant));
		frame->vehicles[0].occupants[1] = 3;
		CHECK(godot_side::tree_soldier_sources(frame.get(), 0).empty());
	}

	TEST_CASE(
			"render.trees.unit: R13-VG-nodes V1's blend order puts OverrideVisibility first, then ascending Priority") {
		CHECK(render::blends_before(true, 5000, false, 1));
		CHECK(!render::blends_before(false, 1, true, 5000));
		CHECK(render::blends_before(true, 1, true, 2));
		CHECK(!render::blends_before(true, 2, true, 1));
		CHECK(render::blends_before(false, 1, false, 1001));
		CHECK(!render::blends_before(false, 1001, false, 1001));
		std::vector<render::LookEnvironmentKey> keys = { { "late", 1001, false }, { "override_late", 20, true },
			{ "early", 6, false }, { "override_early", 3, true } };
		std::stable_sort(
				keys.begin(), keys.end(), [](const render::LookEnvironmentKey &a, const render::LookEnvironmentKey &b) {
					return render::blends_before(a.override_visibility, a.priority, b.override_visibility, b.priority);
				});
		std::vector<std::string> order;
		for (const render::LookEnvironmentKey &k : keys) {
			order.push_back(k.name);
		}
		CHECK(order == std::vector<std::string>{ "override_early", "override_late", "early", "late" });
	}

	TEST_CASE("render.trees.unit: a presented detonation feeds the trees its explosion's one-frame sphere, TV4's") {
		std::vector<core::gameplay::WeaponDef> defs(2);
		defs[1].projectile.explosion = core::gameplay::Explosion{ .present = true };
		defs[1].projectile.explosion.shockwave_radius = 5.0f;
		defs[1].projectile.explosion.shockwave_impulse = 200.0f;
		defs[1].projectile.dud_explosion = core::gameplay::Explosion{ .present = true };
		defs[1].projectile.dud_explosion.shockwave_radius = 1.0f;
		std::vector<core::gameplay::WeaponDef> vehicle_defs(1);
		vehicle_defs[0].projectile.explosion = defs[1].projectile.explosion;
		const auto detonation = [](uint16_t p_def, uint8_t p_flags, const Vec3 &p_at) {
			present::PresentEvent e;
			e.kind = present::PresentKind::Detonation;
			e.def = p_def;
			e.flags = p_flags;
			e.pos[0] = p_at.x;
			e.pos[1] = p_at.y;
			e.pos[2] = p_at.z;
			return e;
		};
		const std::vector<present::PresentEvent> events = { detonation(1, 0, Vec3{ 30.0f, 0.0f, 0.0f }),
			detonation(0, 0, Vec3{}), detonation(1, present::flags::kDud, Vec3{ 1.0f, 0.0f, 0.0f }),
			detonation(2, 0, Vec3{ 2.0f, 0.0f, 0.0f }), detonation(3, 0, Vec3{}) };
		std::vector<render::TreeInfluence> sources;
		godot_side::tree_detonation_sources(events, defs, vehicle_defs, sources);
		REQUIRE(sources.size() == 3);
		// SOURCE: notes R13-VG-nodes TV4: ShockwaveRadius 5 and ShockwaveImpulse 200 give a kind 4 record of radius
		// 20 m and strength 5.3.
		CHECK(sources[0].kind == render::TreeInfluenceKind::Explosion);
		CHECK(sources[0].radius == doctest::Approx(20.0f));
		CHECK(sources[0].strength == doctest::Approx(5.3f));
		CHECK(vec::length(vec::sub(sources[0].centre, Vec3{ 30.0f, 0.0f, 0.0f })) == 0.0f);
		CHECK(sources[1].radius == doctest::Approx(12.0f));
		CHECK(sources[1].strength == doctest::Approx(0.3f));
		CHECK(sources[2].radius == doctest::Approx(20.0f));
		CHECK(vec::length(vec::sub(sources[2].centre, Vec3{ 2.0f, 0.0f, 0.0f })) == 0.0f);

		core::level::LevelTransform far_tree;
		far_tree.trans = Vec3{ 40.0f, 0.0f, 0.0f };
		render::TreeForest forest({ chain_rig() }, { render::TreePlacement{ 0, far_tree } });
		const render::TreeWind calm{};
		const Vec3 away{ 1000.0f, 0.0f, 0.0f };
		forest.frame(render::kTreeStep, Vec3{ 40.0f, 0.0f, 0.0f }, calm);
		REQUIRE(forest.sim(0) != nullptr);
		const uint64_t pushed = forest.influenced_steps();
		forest.frame(render::kTreeStep, away, calm, {}, std::span(sources.data(), 1));
		REQUIRE(forest.influences(0).size() == 1);
		CHECK(forest.influences(0)[0].kind == render::TreeInfluenceKind::Explosion);
		CHECK(forest.influenced_steps() > pushed);
		forest.frame(render::kTreeStep, away, calm);
		CHECK(forest.influences(0).empty());

		// INFERRED: a frame too short for a 0.015 s step takes the one-frame record and pushes nothing with it.
		// Settle: whether R13-VG-nodes L2's clear after a frame's steps also runs on a frame with none.
		render::TreeForest short_frames({ chain_rig() }, { render::TreePlacement{ 0, far_tree } });
		short_frames.frame(render::kTreeStep, Vec3{ 40.0f, 0.0f, 0.0f }, calm);
		REQUIRE(short_frames.sim(0) != nullptr);
		const uint64_t before = short_frames.influenced_steps();
		short_frames.frame(0.25f * render::kTreeStep, away, calm, {}, std::span(sources.data(), 1));
		CHECK(short_frames.influences(0).size() == 1);
		CHECK(short_frames.influenced_steps() == before);
		short_frames.frame(render::kTreeStep, away, calm);
		CHECK(short_frames.influences(0).empty());
		CHECK(short_frames.influenced_steps() == before);
	}
	TEST_CASE("render.trees.unit: R13-VG-nodes' impact magnitudes, the explosion's hit and the 16-bit hit points") {
		namespace gp = core::gameplay;
		CHECK(gp::tree_bullet_magnitude(25.0f) == doctest::Approx(0.25f));
		CHECK(gp::tree_bullet_magnitude(100.0f) == doctest::Approx(1.0f));
		CHECK(gp::tree_bullet_magnitude(5000.0f) == 8.0f);
		CHECK(gp::tree_damaging_bullet_magnitude(25.0f) == doctest::Approx(0.375f));
		CHECK(gp::tree_damaging_bullet_magnitude(5000.0f) == doctest::Approx(75.0f));
		CHECK(!gp::tree_missile_magnitude(50.0f));
		CHECK(*gp::tree_missile_magnitude(5000.0f) == doctest::Approx(25.0f));
		CHECK(!gp::tree_explosion_magnitude(50.0f));
		CHECK(*gp::tree_explosion_magnitude(2500.0f) == doctest::Approx(375.0f));
		CHECK(!gp::tree_collision_magnitude(1.0f, 1000.0f, 0.1f, false));
		CHECK(*gp::tree_collision_magnitude(1.0f, 0.05f, 2.0f, false) == doctest::Approx(0.6f));
		CHECK(*gp::tree_collision_magnitude(2.0f, 20000.0f, 10.0f, false) == doctest::Approx(200.0f));
		CHECK(*gp::tree_collision_magnitude(2.0f, 20000.0f, 10.0f, true) == doctest::Approx(8.0f));

		const Vec3 tree{ 500.0f, 30.0f, -200.0f };
		const std::optional<gp::TreeImpact> shell =
				gp::tree_explosion_impact(Vec3{ 505.0f, 30.0f, -200.0f }, tree, 2500.0f);
		REQUIRE(shell);
		CHECK(shell->collision);
		CHECK(!shell->damage);
		CHECK(shell->magnitude == doctest::Approx(375.0f));
		CHECK(vec::length(vec::sub(shell->direction, Vec3{ -1.0f, 0.0f, 0.0f })) < 1e-6f);
		CHECK(vec::length(vec::sub(shell->point, tree)) < 1e-4f);
		CHECK(!gp::tree_explosion_impact(Vec3{ 505.0f, 30.0f, -200.0f }, tree, 40.0f));

		const std::shared_ptr<const TreeRig> rig = chain_rig();
		gp::TreeBreakData data;
		data.stem_hitpoints = 100.0f;
		data.branch_hitpoints = 50.9f;
		data.branch_l2_hitpoints = 20.0f;
		const std::vector<int16_t> points = gp::tree_hit_points(*rig, data);
		CHECK(points == std::vector<int16_t>{ 1, 100, 100, 100, 50 });
		REQUIRE(gp::tree_breakable_nodes(*rig).empty());
	}

	// SOURCE: notes R17-VG-impact IV1 to IV3 and its checker: a 2000 kg body at 8 m/s on a stump whose origin lies at
	// Y - 0.1495; a flagged body's hit point drops 1 m and its M0 is quartered when the contact lies 0.1 m below that.
	TEST_CASE("render.trees.unit: R17-VG-impact's collision rule: the speed gate, the flagged body's 1 m drop and "
			  "quarter against the hit body's origin, the client cap after the quarter") {
		namespace gp = core::gameplay;
		const float y = 20.0f;
		gp::TreeContact c;
		c.point = Vec3{ 3.0f, y - 0.40f, 4.0f };
		c.velocity = Vec3{ 8.0f, 0.0f, 0.0f };
		c.relative_speed = 8.0f;
		c.mass = 2000.0f;
		c.reference_y = y - 0.1495f;
		const std::optional<gp::TreeImpact> server = gp::tree_collision_impact(c, 1.0f, false);
		const std::optional<gp::TreeImpact> client = gp::tree_collision_impact(c, 1.0f, true);
		REQUIRE(server);
		REQUIRE(client);
		CHECK(server->magnitude == doctest::Approx(8.0f));
		CHECK(client->magnitude == doctest::Approx(4.0f));
		CHECK(server->point.y == doctest::Approx(y - 0.40f));
		CHECK(server->collision);
		CHECK(vec::length(vec::sub(server->direction, Vec3{ 1.0f, 0.0f, 0.0f })) < 1e-6f);
		c.flagged = true;
		const std::optional<gp::TreeImpact> low = gp::tree_collision_impact(c, 1.0f, false);
		REQUIRE(low);
		CHECK(low->magnitude == doctest::Approx(2.0f));
		CHECK(gp::tree_collision_impact(c, 1.0f, true)->magnitude == doctest::Approx(2.0f));
		CHECK(low->point.y == doctest::Approx(y - 1.40f));
		c.point.y = y - 0.20f;
		const std::optional<gp::TreeImpact> high = gp::tree_collision_impact(c, 1.0f, false);
		REQUIRE(high);
		CHECK(high->magnitude == doctest::Approx(8.0f));
		CHECK(gp::tree_collision_impact(c, 1.0f, true)->magnitude == doctest::Approx(4.0f));
		CHECK(high->point.y == doctest::Approx(y - 1.20f));
		CHECK(gp::tree_collision_impact(c, 0.4f, false)->magnitude == doctest::Approx(3.2f));
		c.relative_speed = 0.1f;
		CHECK(!gp::tree_collision_impact(c, 1.0f, false));
		c.relative_speed = 5.0f;
		c.mass = 0.05f;
		c.velocity = Vec3{ 0.0005f, 0.0f, 0.0f };
		const std::optional<gp::TreeImpact> light = gp::tree_collision_impact(c, 1.0f, false);
		REQUIRE(light);
		CHECK(light->magnitude == doctest::Approx(1.5f));
		CHECK(vec::length(light->direction) == 0.0f);
	}

	// SOURCE: notes R18-VG-treerem H4 and its checker: the missile's kind-2 record is made once at the origin with
	// strength 1, radius 0 and never updated; client trees bend from bullets and the kind-4 record, not impacts.
	TEST_CASE("render.trees.unit: R18-VG-treerem H4's inert missile record and client bending from bullets only") {
		const render::TreeInfluence missile = render::missile_influence();
		CHECK(missile.kind == render::TreeInfluenceKind::Missile);
		CHECK(uint8_t(missile.kind) == 2);
		CHECK(missile.strength == 1.0f);
		CHECK(missile.radius == 0.0f);
		CHECK(vec::length(missile.centre) == 0.0f);
		CHECK(render::tree_influence_event(missile, Vec3{}) == render::TreeInfluenceEvent::LocalWind);
		render::TreeSim inert_sim(chain_rig());
		const render::TreeInfluence inert_record = missile;
		inert_sim.push_influences(std::span<const render::TreeInfluence>(&inert_record, 1), 0.015f);
		for (const Vec3 &v : inert_sim.velocities()) {
			CHECK(vec::length(v) == 0.0f);
		}
		core::level::LevelTransform far_tree;
		far_tree.trans = Vec3{ 40.0f, 0.0f, 0.0f };
		render::TreeForest far_forest({ chain_rig() }, { render::TreePlacement{ 0, far_tree } });
		const render::TreeWind calm{};
		far_forest.frame(render::kTreeStep, Vec3{ 40.0f, 0.0f, 0.0f }, calm);
		REQUIRE(far_forest.sim(0) != nullptr);
		far_forest.frame(render::kTreeStep, Vec3{ 40.0f, 0.0f, 0.0f }, calm, {},
				std::span<const render::TreeInfluence>(&inert_record, 1));
		CHECK(far_forest.influences(0).empty());
		CHECK(far_forest.events().empty());

		render::LevelTrees trees;
		trees.rigs = { chain_rig() };
		core::level::LevelTransform at;
		trees.trees = { render::TreePlacement{ 0, at } };
		trees.objects = { 10 };
		trees.breaks = { std::nullopt };
		trees.effects = { core::gameplay::TreeEffects{} };
		render::TreeForest forest(trees.rigs, trees.trees);
		forest.frame(render::kTreeStep, Vec3{}, calm);
		REQUIRE(forest.sim(0) != nullptr);
		godot_side::TreeBreaks breaks;
		breaks.reset(&trees);
		std::vector<core::gameplay::WeaponDef> defs(2);
		defs[0].projectile.kind = core::gameplay::ProjectileKind::Missile;
		defs[0].projectile.impact_impulse = 5000.0f;
		defs[1].projectile.kind = core::gameplay::ProjectileKind::Bullet;
		defs[1].projectile.impact_impulse = 100.0f;
		defs[1].projectile.explosion = core::gameplay::Explosion{ .present = true };
		defs[1].projectile.explosion.shockwave_radius = 5.0f;
		defs[1].projectile.explosion.shockwave_impulse = 200.0f;
		const auto impact = [](uint16_t p_def) {
			present::PresentEvent e;
			e.kind = present::PresentKind::Impact;
			e.def = p_def;
			e.pos[0] = 0.0f;
			e.pos[1] = 1.0f;
			e.pos[2] = 0.0f;
			e.dir[0] = 1.0f;
			return e;
		};
		present::PresentEvent blast;
		blast.kind = present::PresentKind::Detonation;
		blast.def = 1;
		blast.pos[0] = 2.0f;
		const std::vector<Vec3> before = forest.sim(0)->velocities();
		const std::vector<present::PresentEvent> missile_events = { impact(0) };
		breaks.bend(missile_events, defs, {}, forest);
		CHECK(breaks.stats().bends == 0);
		for (size_t i = 0; i < before.size(); ++i) {
			CHECK(vec::length(vec::sub(forest.sim(0)->velocities()[i], before[i])) == 0.0f);
		}
		const std::vector<present::PresentEvent> blast_events = { blast };
		breaks.bend(blast_events, defs, {}, forest);
		CHECK(breaks.stats().bends == 0);
		for (size_t i = 0; i < before.size(); ++i) {
			CHECK(vec::length(vec::sub(forest.sim(0)->velocities()[i], before[i])) == 0.0f);
		}
		const std::vector<present::PresentEvent> bullet_events = { impact(1) };
		breaks.bend(bullet_events, defs, {}, forest);
		CHECK(breaks.stats().bends == 1);
		const TreeRig &rig = *trees.rigs[0];
		const float share =
				render::kTreeBendShare * (rig.height[4] - rig.height[1] + 1.0f) / forest.sim(0)->stiffness()[4];
		const Vec3 want = vec::scale(Vec3{ -1.0f, 0.0f, 0.0f }, 1.0f * share);
		CHECK(vec::length(vec::sub(vec::sub(forest.sim(0)->velocities()[4], before[4]), want)) < 1e-4f);
	}

	TEST_CASE(
			"render.trees.unit: R15-VG-split S1c: a broken stem keeps its own matrix, and it, its parent and the stem "
			"positions above it turn rigid") {
		render::TreeSim broken(chain_rig());
		const TreeRig &rig = broken.rig();
		broken.break_stem(2);
		CHECK(broken.states()[2] == (render::kTreeNodePhysics | render::kTreeNodeFrozen));
		CHECK(broken.rigid()[1] == 1);
		CHECK(broken.rigid()[2] == 1);
		CHECK(broken.rigid()[3] == rig.rigid[3]);
		CHECK(broken.rigid()[4] == rig.rigid[4]);
		CHECK(rig.rigid[1] == 0);
	}

	// SOURCE: notes R18-VG-treerem H1 and HV1/HV2 with its checker: planes phi = asin(a . X) in [-pi/2, pi/2] with
	// the +X side allowed for the MP [0, 2 pi] limits; cone theta = atan2(|a x b|, a . b); anti-parallel is a skip.
	TEST_CASE("render.trees.unit: R18-VG-treerem H1's hinge angle: HV1's planes side, HV2's cone and the anti-parallel "
			  "skip with the near-antiparallel band") {
		namespace gp = core::gameplay;
		const Vec3 x{ 1.0f, 0.0f, 0.0f };
		const Vec3 up{ 0.0f, 1.0f, 0.0f };
		struct Case {
			Vec3 a;
			float phi;
			bool skipped;
		};
		const Case cases[] = {
			{ Vec3{ 0.5f, 0.8660254f, 0.0f }, 0.5235988f, false },
			{ Vec3{ -0.5f, 0.8660254f, 0.0f }, -0.5235988f, false },
			{ Vec3{ 0.0f, 0.8660254f, 0.5f }, 0.0f, false },
			{ Vec3{ 1.0f, 0.0f, 0.0f }, 0.0f, true },
			{ Vec3{ 0.70710678f, 0.0f, -0.70710678f }, 0.7853982f, false },
			{ Vec3{ -1.0f, 0.0f, 0.0f }, 0.0f, true },
			{ Vec3{ 0.98480775f, -0.17364818f, 0.0f }, 1.3962634f, false },
		};
		for (const Case &c : cases) {
			const gp::TreeHingeAngle r = gp::tree_hinge_angle(c.a, x, true);
			CHECK(r.skipped == c.skipped);
			if (!c.skipped) {
				CHECK(r.phi == doctest::Approx(c.phi).epsilon(1e-4));
				CHECK((r.phi >= 0.0f) == (c.phi >= 0.0f));
				CHECK(vec::length(r.axis) == doctest::Approx(1.0f));
			}
		}
		const gp::TreeHingeAngle positive = gp::tree_hinge_angle(Vec3{ 0.5f, 0.8660254f, 0.0f }, x, true);
		CHECK(vec::length(vec::sub(positive.axis, Vec3{ 0.0f, 0.0f, -1.0f })) < 1e-4f);
		const gp::TreeHingeAngle negative = gp::tree_hinge_angle(Vec3{ -0.5f, 0.8660254f, 0.0f }, x, true);
		CHECK(vec::length(vec::sub(negative.axis, Vec3{ 0.0f, 0.0f, -1.0f })) < 1e-4f);
		CHECK(gp::tree_hinge_angle(Vec3{ 0.5f, 0.8660254f, 0.0f }, up, false).phi ==
				doctest::Approx(0.5235988f).epsilon(1e-4));
		CHECK(gp::tree_hinge_angle(Vec3{ -0.5f, 0.8660254f, 0.0f }, up, false).phi ==
				doctest::Approx(0.5235988f).epsilon(1e-4));
		CHECK(gp::tree_hinge_angle(Vec3{ -0.8660254f, -0.5f, 0.0f }, up, false).phi ==
				doctest::Approx(2.0943951f).epsilon(1e-4));
		// SOURCE: notes R18-VG-treerem checker: exact anti-parallel is the parallel skip, not a pi cone violation.
		CHECK(gp::tree_hinge_angle(Vec3{ 0.0f, -1.0f, 0.0f }, up, false).skipped);
		const gp::TreeHingeAngle band = gp::tree_hinge_angle(Vec3{ 0.0f, -0.9999995f, 0.001f }, up, false);
		REQUIRE(!band.skipped);
		CHECK(band.phi == doctest::Approx(3.1405927f).epsilon(1e-4));
		CHECK(band.phi > gp::kTreeHingeConeMax);
		CHECK(gp::tree_hinge_angle(Vec3{ 0.0f, -1.0f, 0.0001f }, up, false).skipped);
	}

	// SOURCE: notes R18-VG-treerem H2 and its checker with corrected HV3/HV4: x = 0.9 max(I) |pivot - com| of the
	// same body, f = 1 if x <= 1.19e-7 else min(1, invMass / x); each diagonal clamps never rising, floor 1.19e-7.
	TEST_CASE("render.trees.unit: R18-VG-treerem H2's 0.9 inertia stabilisation: HV3 aspen, HV4, the floor and no raise") {
		namespace gp = core::gameplay;
		CHECK(0.9f * 206.85f * 0.8876f == doctest::Approx(165.24f).epsilon(1e-3));
		const float aspen_factor = gp::tree_stabilise_factor(206.85f, 0.0025f, 0.8876f);
		CHECK(aspen_factor == doctest::Approx(0.0025f / 165.24f).epsilon(1e-3));
		const Vec3 aspen = gp::tree_stabilise_inertia(Vec3{ 206.85f, 10.67f, 206.85f }, aspen_factor);
		CHECK(aspen.x == doctest::Approx(0.00313f).epsilon(2e-3));
		CHECK(aspen.y == doctest::Approx(0.00313f).epsilon(2e-3));
		CHECK(aspen.z == doctest::Approx(0.00313f).epsilon(2e-3));
		CHECK(aspen.x == doctest::Approx(aspen.y));
		CHECK(aspen.y == doctest::Approx(aspen.z));
		const Vec3 hv4 = gp::tree_stabilise_inertia(Vec3{ 0.2f, 2.0f, 2.0f }, 0.1f / 0.9f);
		CHECK(hv4.x == 0.2f);
		CHECK(hv4.y == doctest::Approx(0.2222222f).epsilon(1e-4));
		CHECK(hv4.z == doctest::Approx(0.2222222f).epsilon(1e-4));
		CHECK(gp::tree_stabilise_factor(2.0f, 0.9f, 0.5f) == 1.0f);
		CHECK(gp::tree_stabilise_factor(0.0f, 0.0025f, 1.0f) == 1.0f);
		const Vec3 untouched = gp::tree_stabilise_inertia(Vec3{ 0.2f, 2.0f, 2.0f }, 1.0f);
		CHECK(untouched.x == 0.2f);
		CHECK(untouched.y == 2.0f);
		CHECK(untouched.z == 2.0f);
		const Vec3 floor_case = gp::tree_stabilise_inertia(Vec3{ 1e-8f, 2e-8f, 5e-8f }, 0.1f);
		CHECK(floor_case.x == 1e-8f);
		CHECK(floor_case.y == 2e-8f);
		CHECK(floor_case.z == 5e-8f);
		const float a_factor = gp::tree_stabilise_factor(2.0f, 0.1f, 0.5f);
		const float b_factor = gp::tree_stabilise_factor(4.0f, 0.05f, 1.0f);
		CHECK(a_factor == doctest::Approx(0.1f / 0.9f));
		CHECK(b_factor == doctest::Approx(0.05f / 3.6f));
	}

	// SOURCE: notes R18-VG-treerem H3/HV5 and its checker: record byte-0 bit0/bit1/bit3/bit4/bit5 flush to section
	// marks 1/4/8/0x10/2 on every connection's 5-bit dirty slice and clear the record bits.
	TEST_CASE("render.trees.unit: R18-VG-treerem HV5's dirty-bit flush marks every connection's slice and clears") {
		namespace gp = core::gameplay;
		CHECK(gp::kTreeDirtyBreak == 0x01u);
		CHECK(gp::kTreeDirtyPose == 0x02u);
		CHECK(gp::kTreeDirtyRip == 0x08u);
		CHECK(gp::kTreeDirtyUproot == 0x10u);
		CHECK(gp::kTreeDirtySplit == 0x20u);
		CHECK(gp::tree_dirty_sections(gp::kTreeDirtyBreak) == 1u);
		CHECK(gp::tree_dirty_sections(gp::kTreeDirtyPose) == 4u);
		CHECK(gp::tree_dirty_sections(gp::kTreeDirtyRip) == 8u);
		CHECK(gp::tree_dirty_sections(gp::kTreeDirtyUproot) == 0x10u);
		CHECK(gp::tree_dirty_sections(gp::kTreeDirtySplit) == 2u);
		uint8_t record = gp::kTreeDirtyBreak;
		uint32_t words[3] = { 0x3u, 0x0u, 0xA5A5A500u };
		CHECK(gp::tree_dirty_flush(record, words, 7) == 1u);
		CHECK(record == 0u);
		CHECK(words[0] == (0x3u | (1u << 7)));
		CHECK(words[1] == (1u << 7));
		CHECK(words[2] == (0xA5A5A500u | (1u << 7)));
		CHECK(gp::tree_dirty_flush(record, words, 7) == 0u);
		CHECK(words[0] == (0x3u | (1u << 7)));
		for (const std::pair<uint8_t, uint8_t> &c : { std::pair<uint8_t, uint8_t>{ gp::kTreeDirtyUproot, 0x10u },
					 std::pair<uint8_t, uint8_t>{ gp::kTreeDirtySplit, 2u },
					 std::pair<uint8_t, uint8_t>{ gp::kTreeDirtyRip, 8u },
					 std::pair<uint8_t, uint8_t>{ gp::kTreeDirtyPose, 4u } }) {
			uint8_t bits = c.first;
			uint32_t one[2] = { 0u, 0u };
			CHECK(gp::tree_dirty_flush(bits, one, 11) == c.second);
			CHECK(bits == 0u);
			CHECK(one[0] == (uint32_t(c.second) << 11));
			CHECK(one[1] == (uint32_t(c.second) << 11));
		}
		uint8_t both = gp::kTreeDirtyBreak | gp::kTreeDirtySplit | gp::kTreeDirtyUproot;
		uint32_t slice[1] = { 0u };
		CHECK(gp::tree_dirty_flush(both, slice, 0) == (1u | 2u | 0x10u));
		CHECK(both == 0u);
		CHECK(slice[0] == (1u | 2u | 0x10u));
		uint8_t unknown = 0x44u;
		uint32_t zero[1] = { 0u };
		CHECK(gp::tree_dirty_flush(unknown, zero, 3) == 0u);
		CHECK(unknown == 0u);
		CHECK(zero[0] == 0u);
	}

	// SOURCE: notes R18-VG-treerem checker (effect matrix): the placement matrix reaches the effect spawn queue
	// verbatim with its rows carrying the instance scale, never decomposed or normalised.
	TEST_CASE("render.trees.unit: a tree effect carries the scaled placement rows verbatim") {
		const std::shared_ptr<const TreeRig> rig = chain_rig();
		render::LevelTrees trees;
		trees.rigs = { rig };
		core::level::LevelTransform placed;
		placed.right = Vec3{ 0.0f, 0.0f, -1.0f };
		placed.up = Vec3{ 0.0f, 1.0f, 0.0f };
		placed.forward = Vec3{ 1.0f, 0.0f, 0.0f };
		placed.trans = Vec3{ 100.0f, 20.0f, -50.0f };
		placed.scale = 1.5f;
		trees.trees = { render::TreePlacement{ 0, placed } };
		trees.objects = { 10 };
		trees.breaks = { std::nullopt };
		core::gameplay::TreeEffects names;
		names.collision = "cs";
		trees.effects = { names };
		render::TreeForest forest(trees.rigs, trees.trees);
		const render::TreeWind calm{};
		forest.frame(render::kTreeStep, Vec3{}, calm);
		REQUIRE(forest.sim(0) != nullptr);
		godot_side::TreeBreaks breaks;
		breaks.reset(&trees);
		host::PresentationFrame frame;
		frame.valid = true;
		frame.tree_contacts[0] =
				host::PresentedTreeContact{ 10, Vec3{ 100.0f, 21.0f, -50.0f }, Vec3{ 8.0f, 0.0f, 0.0f }, 2000.0f };
		frame.tree_contact_total = 1;
		breaks.take(frame, forest);
		REQUIRE(breaks.effects().size() == 1);
		const core::Transform &t = breaks.effects()[0].transform;
		CHECK(vec::length(vec::sub(t.right, Vec3{ 0.0f, 0.0f, -1.5f })) < 1e-5f);
		CHECK(vec::length(vec::sub(t.up, Vec3{ 0.0f, 1.5f, 0.0f })) < 1e-5f);
		CHECK(vec::length(vec::sub(t.forward, Vec3{ 1.5f, 0.0f, 0.0f })) < 1e-5f);
		CHECK(vec::length(vec::sub(t.trans, Vec3{ 100.0f, 20.0f, -50.0f })) < 1e-5f);
		CHECK(t.determinant() == doctest::Approx(1.5f * 1.5f * 1.5f));
	}

	// SOURCE: notes R17-VG-effects E10 and its checker: an out-of-range tree effect stays queued and an epoch's
	// restore drops the queue, so no stale deferred effect spawns after a round restart.
	TEST_CASE("render.trees.unit: a deferred tree effect waits for its viewer and an epoch restore drops it") {
		const std::shared_ptr<const TreeRig> rig = chain_rig();
		render::LevelTrees trees;
		trees.rigs = { rig };
		core::level::LevelTransform at;
		trees.trees = { render::TreePlacement{ 0, at } };
		trees.objects = { 10 };
		trees.breaks = { std::nullopt };
		core::gameplay::TreeEffects names;
		names.collision = "cs";
		trees.effects = { names };
		render::TreeForest forest(trees.rigs, trees.trees);
		const render::TreeWind calm{};
		forest.frame(render::kTreeStep, Vec3{}, calm);
		REQUIRE(forest.sim(0) != nullptr);
		godot_side::TreeBreaks breaks;
		breaks.reset(&trees);
		host::PresentationFrame frame;
		frame.valid = true;
		frame.tree_contacts[0] = host::PresentedTreeContact{ 10, Vec3{ 0.0f, 1.0f, 0.0f }, Vec3{ 8.0f, 0.0f, 0.0f }, 2000.0f };
		frame.tree_contact_total = 1;
		CHECK_FALSE(breaks.take(frame, forest));
		REQUIRE(breaks.effects().size() == 1);
		std::vector<std::string> spawned;
		const auto drain = [&](const Vec3 &p_viewer, float p_radius) {
			breaks.drain_effects(
					[&](const godot_side::TreeEffect &e) {
						return vec::length(vec::sub(e.transform.trans, p_viewer)) <= p_radius;
					},
					[&](const godot_side::TreeEffect &e) { spawned.push_back(std::string(e.blueprint)); });
			breaks.clear_effects();
		};
		const Vec3 far{ 1000.0f, 0.0f, 0.0f };
		drain(far, 1.0f);
		CHECK(spawned.empty());
		CHECK(breaks.pending_effects() == 1);
		drain(Vec3{}, 1.0f);
		REQUIRE(spawned.size() == 1);
		CHECK(spawned[0] == "cs");
		CHECK(breaks.pending_effects() == 0);
		spawned.clear();
		frame.tree_contacts[1] = host::PresentedTreeContact{ 10, Vec3{ 0.0f, 1.0f, 0.0f }, Vec3{ 8.0f, 0.0f, 0.0f }, 2000.0f };
		frame.tree_contact_total = 2;
		CHECK_FALSE(breaks.take(frame, forest));
		REQUIRE(breaks.effects().size() == 1);
		drain(far, 1.0f);
		CHECK(breaks.pending_effects() == 1);
		frame.tree_epoch = 1;
		frame.tree_contact_total = 0;
		CHECK(breaks.take(frame, forest));
		CHECK(breaks.pending_effects() == 0);
		CHECK(breaks.effects().empty());
		drain(Vec3{}, 1000.0f);
		CHECK(spawned.empty());
		frame.tree_epoch = 2;
		frame.tree_contact_total = 1;
		CHECK(breaks.take(frame, forest));
		REQUIRE(breaks.effects().size() == 1);
		drain(far, 1.0f);
		CHECK(breaks.pending_effects() == 1);
		breaks.reset(&trees);
		CHECK(breaks.pending_effects() == 0);
		drain(Vec3{}, 1000.0f);
		CHECK(spawned.empty());
	}
}

TEST_SUITE("render-trees") {
	TEST_CASE("render.trees: MP_007's, MP_Subway's and MP_001's VegetationTree bones move with their level's wind and "
			  "stay finite over three minutes") {
		test::Mounted m;
		if (!test::open_or_skip(m)) {
			return;
		}
		struct Case {
			const char *level;
			float direction;
			float strength;
			bool branches_below_stem_top;
		};
		for (const Case &c : { Case{ "MP_007", 91.485f, 2.0f, true }, Case{ "MP_Subway", 113.548f, 2.0f, true },
					 Case{ "MP_001", 37.593f, 10.0f, false } }) {
			core::Result<std::unique_ptr<core::level::LoadedLevel>> loaded =
					core::level::load_level(m.install, c.level, "TeamDeathMatchC0");
			REQUIRE(loaded.ok());
			core::Result<std::unique_ptr<core::level::World>> world = core::level::World::traverse(**loaded);
			REQUIRE(world.ok());
			core::Result<render::LookEnvironment> look = render::read_look_environment((*loaded)->db(), **world);
			REQUIRE(look.ok());
			REQUIRE(look->base.wind);
			size_t overriding = 0;
			size_t excluding = 0;
			for (const render::LookEnvironmentKey &k : look->keys) {
				std::printf(
						"render.trees %s visual environment %s: sort key %lld, OverrideVisibility %d, %u events in, "
						"Disable %u, Enable %u\n",
						c.level, k.name.c_str(), (long long)k.priority, int(k.override_visibility), k.events,
						k.disable_events, k.enable_events);
				overriding += k.override_visibility ? 1 : 0;
				excluding += k.disable_events + k.enable_events;
			}
			CHECK(overriding == 0);
			CHECK(excluding == 0);
			if (std::string_view(c.level) == "MP_007") {
				// SOURCE: notes R13-VG-nodes TV6: MP_007's one environment has sort key 1001 and OverrideVisibility
				// false.
				REQUIRE(look->keys.size() == 1);
				CHECK(look->keys[0].priority == 1001);
			}
			CHECK(look->base.wind_direction == doctest::Approx(c.direction));
			CHECK(look->base.wind_strength == doctest::Approx(c.strength));

			const render::LevelTrees trees = render::level_trees(**world);
			for (const std::string &f : trees.failures) {
				std::printf("render.trees %s rig failure: %s\n", c.level, f.c_str());
			}
			CHECK(trees.failures.empty());
			REQUIRE(!trees.trees.empty());
			// SOURCE: notes R13-VG-nodes: LocalWindEffect is null on every MP tree type, so a rotor's record spawns
			// nothing and only its push bends the tree.
			size_t local_wind_effects = 0, splashes_near = 0, splashes_distant = 0;
			for (const core::EbxInstance &entity : trees.entities) {
				const auto set = [&](std::string_view p_field) {
					const std::optional<core::EbxValue> v = entity.get(p_field);
					return v && !v->is_null();
				};
				local_wind_effects += set("LocalWindEffect") ? 1 : 0;
				splashes_near += set("SplashNearEffect") ? 1 : 0;
				splashes_distant += set("SplashDistantEffect") ? 1 : 0;
			}
			std::printf("render.trees %s: %zu tree types; LocalWindEffect set on %zu, SplashNearEffect on %zu, "
						"SplashDistantEffect on %zu\n",
					c.level, trees.entities.size(), local_wind_effects, splashes_near, splashes_distant);
			CHECK(local_wind_effects == 0);
			size_t chained = 0, decisive = 0;
			for (const std::shared_ptr<const TreeRig> &rig : trees.rigs) {
				REQUIRE(rig != nullptr);
				REQUIRE(rig->stem_bones <= rig->bones());
				if (rig->stem_bones == rig->bones()) {
					continue;
				}
				bool chain = true;
				for (size_t i = 1; i < rig->stem_bones; ++i) {
					chain = chain && rig->parents[i] == int32_t(i) - 1;
				}
				CHECK_MESSAGE(chain, "EBX bones 0..StemBoneCount-1 are not one chain");
				chained += chain ? 1 : 0;
				decisive += rig->parents[rig->stem_bones] != int32_t(rig->stem_bones) - 1 ? 1 : 0;
			}
			const render::TreeWind wind =
					render::tree_wind({}, render::LevelWind{ look->base.wind_direction, look->base.wind_strength });
			const render::TreeWind calm_wind =
					render::tree_wind({}, render::LevelWind{ look->base.wind_direction, 0.0f });
			const Vec3 camera = trees.trees.front().transform.trans;
			render::TreeForest forest(trees.rigs, trees.trees);
			render::TreeForest calm(trees.rigs, trees.trees);
			double downwind = 0.0, most = 0.0;
			size_t measured = 0;
			for (int frame = 0; frame < 600; ++frame) {
				forest.frame(1.0f / 60.0f, camera, wind);
				calm.frame(1.0f / 60.0f, camera, calm_wind);
				if (frame < 300) {
					continue;
				}
				for (size_t t = 0; t < forest.trees(); ++t) {
					const render::TreeSim *s = forest.sim(t);
					const render::TreeSim *q = calm.sim(t);
					if (s == nullptr || q == nullptr) {
						continue;
					}
					const float scale = forest.placement(t).transform.axis_scales().x;
					for (size_t i = 1; i < s->positions().size(); ++i) {
						const Vec3 d = vec::sub(s->positions()[i], q->positions()[i]);
						const Vec3 world_d = vec::scale(d, scale);
						downwind += vec::dot(world_d, wind.direction);
						most = std::fmax(most, double(vec::length(d)));
						++measured;
					}
				}
			}
			const double mean = measured > 0 ? downwind / double(measured) : 0.0;
			std::printf("render.trees %s: %zu trees of %zu rigs (%zu with a stem chain EBX 0..StemBoneCount-1, %zu "
						"whose next bone "
						"branches lower), %zu "
						"active at %.1f %.1f %.1f, %llu steps; wind %.3f deg at %.2f; mean downwind bone offset "
						"%.4f m against the calm run, largest %.4f m\n",
					c.level, trees.trees.size(), trees.rigs.size(), chained, decisive, forest.active(), camera.x,
					camera.y, camera.z, (unsigned long long)forest.steps(), double(look->base.wind_direction),
					double(look->base.wind_strength), mean, most);
			CHECK((decisive > 0 || !c.branches_below_stem_top));
			for (const std::shared_ptr<const TreeRig> &rig : trees.rigs) {
				const Sway s = sway(rig, wind, 12000);
				const Sway still = sway(rig, calm_wind, 12000);
				std::printf("render.trees %s rig of %zu bones: largest bone turn from its base pose after its 2 s "
							"pre-simulation, over 180 s, %.1f "
							"degrees, %.1f without wind\n",
						c.level, rig->bones(), double(s.degrees), double(still.degrees));
				CHECK(s.finite);
				CHECK(s.degrees > 0.0f);
			}
			CHECK(forest.active() > 0);
			CHECK(forest.steps() > 0);
			CHECK(measured > 0);
			CHECK(mean > 1e-3);
			CHECK(most > 1e-2);
		}
		const core::SnapshotDiff diff = core::diff_snapshots(m.before, m.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("render.trees: treelinden_l_01's stiffness and wind weights per bone follow the stem taper and the "
			  "branch levels") {
		test::Mounted m;
		if (!test::open_or_skip(m)) {
			return;
		}
		core::Result<std::unique_ptr<core::level::LoadedLevel>> loaded =
				core::level::load_level(m.install, "MP_007", "TeamDeathMatchC0");
		REQUIRE(loaded.ok());
		core::Result<std::unique_ptr<core::level::World>> world = core::level::World::traverse(**loaded);
		REQUIRE(world.ok());
		const render::LevelTrees trees = render::level_trees(**world);
		std::shared_ptr<const TreeRig> linden;
		for (size_t t = 0; t < trees.trees.size() && linden == nullptr; ++t) {
			const core::level::PlacedObject &o = (*world)->objects[trees.objects[t]];
			const std::optional<std::string_view> name = (*loaded)->db().name_of(o.entity.partition().guid());
			if (name && core::to_lower_ascii(*name) == "objects/vegetation/treelinden_l_01/treelinden_l_01") {
				linden = trees.rigs[trees.trees[t].rig];
			}
		}
		REQUIRE(linden != nullptr);
		REQUIRE(linden->bones() == 34);
		CHECK(linden->stem_bones == 18);
		CHECK(linden->stiffness[8] == doctest::Approx(2.578f).epsilon(1e-3));
		CHECK(linden->stiffness[17] == doctest::Approx(0.978f).epsilon(1e-3));
		CHECK(linden->wind[17] == 3.0f);
		CHECK(linden->parents[18] == 13);
		CHECK(linden->stem[18] == 1);
		CHECK(linden->stiffness[18] == doctest::Approx(0.8f));
		CHECK(linden->wind[18] == 3.0f);
		CHECK(linden->parents[19] == 18);
		CHECK(linden->stem[19] == 0);
		CHECK(linden->stiffness[19] == 2.0f);
		CHECK(linden->wind[19] == 8.0f);
		CHECK(linden->rest[1].trans.y == doctest::Approx(-0.38586882f));
		const core::SnapshotDiff diff = core::diff_snapshots(m.before, m.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("render.trees: treebeech_m_02_cluster's bones follow R6-VG2-vectors with and without MP_007's wind") {
		test::Mounted m;
		if (!test::open_or_skip(m)) {
			return;
		}
		const BeechLevel level = load_mp007_trees(m);
		REQUIRE(level.beech != nullptr);
		const std::shared_ptr<const TreeRig> &beech = level.beech;
		REQUIRE(beech->bones() == 21);
		const std::array<int32_t, 21> parents = { -1, 0, 1, 2, 3, 4, 5, 6, 7, 5, 9, 5, 11, 1, 13, 14, 15, 16, 17, 16,
			19 };
		const std::array<float, 21> stiffness = { 2.0f, 1.825f, 1.65f, 1.475f, 1.3f, 1.125f, 0.95f, 0.775f, 0.6f, 1, 1,
			1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
		const std::array<float, 21> wind = { 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 4, 3, 4, 3, 4, 4, 4, 4, 4, 4, 4 };
		for (size_t i = 0; i < 21; ++i) {
			CHECK(beech->parents[i] == parents[i]);
			if (i > 0) {
				CHECK_MESSAGE(beech->stiffness[i] == doctest::Approx(stiffness[i]).epsilon(1e-4), "node " << i);
				CHECK_MESSAGE(beech->wind[i] == wind[i], "node " << i);
			}
		}

		const std::array<Vec3, 21> rest = { Vec3{ 0, 0, 0 }, { 0.0109f, -0.6484f, -0.0012f },
			{ -0.1021f, 0.1768f, -0.3658f }, { -0.1021f, 0.3495f, -0.3786f }, { -0.1021f, 0.5287f, -0.3658f },
			{ -0.2234f, 1.6226f, -0.5129f }, { -0.4504f, 2.6657f, -0.7321f }, { -0.6937f, 3.7790f, -0.9404f },
			{ -1.2448f, 5.0685f, -1.2447f }, { -1.3975f, 3.0302f, -0.0270f }, { -2.4305f, 3.7898f, 0.5714f },
			{ 0.6594f, 2.9075f, -1.5185f }, { 1.2765f, 4.0879f, -2.1517f }, { 0.0413f, 0.2066f, 0.3712f },
			{ 0.0413f, 0.3751f, 0.3712f }, { 0.0413f, 0.5760f, 0.3777f }, { 0.0046f, 2.1906f, 0.5008f },
			{ -0.0716f, 3.6362f, 1.1510f }, { -0.1374f, 4.7225f, 1.9960f }, { 0.9370f, 3.4600f, 0.9166f },
			{ 1.8316f, 4.2641f, 1.4568f } };
		const std::array<float, 21> length = { 0, 0.6485f, 0.1732f, 0.1796f, 1.1104f, 1.1104f, 1.1584f, 1.4350f,
			1.4350f, 1.4151f, 1.4151f, 1.4748f, 1.4748f, 0.1685f, 0.2010f, 1.6197f, 1.6197f, 1.3779f, 1.3779f, 1.3186f,
			1.3186f };
		const std::array<float, 21> height = { 0, 0, 0, 0, 0.1777f, 1.2584f, 1.2584f, 0, 1.4097f, 0, 0, 0, 0, 0, 0,
			0.2009f, 1.8186f, 1.8186f, 2.9672f, 2.9672f, 2.6410f };
		const std::array<uint8_t, 21> free = { 0, 0, 0, 0, 0, 1, 0, 1, 1, 0, 1, 0, 1, 0, 0, 0, 1, 0, 1, 0, 1 };
		CHECK(beech->stem_bones == 8);
		CHECK(beech->ground == 0.0f);
		for (size_t i = 1; i < 21; ++i) {
			CHECK_MESSAGE(vec::length(vec::sub(beech->rest[i].trans, rest[i])) < 1e-4f, "V1 rest x node " << i);
			CHECK_MESSAGE(beech->length[i] == doctest::Approx(length[i]).epsilon(1e-3), "V1 m node " << i);
			CHECK_MESSAGE(std::fabs(beech->height[i] - height[i]) < 1e-4f, "V1 h node " << i);
			CHECK_MESSAGE(beech->stem[i] == (i <= 8 ? 1 : 0), "V1 stem node " << i);
			if (i >= 2) {
				CHECK_MESSAGE(beech->rigid[i] == 1 - free[i], "V1 free node " << i);
			}
		}
		CHECK(beech->rigid[1] == 0);
		CHECK(beech->driven.size() == 19);
		const core::Transform &bone4 = beech->rest_frames[4];
		CHECK(vec::length(vec::sub(bone4.right, Vec3{ 0.99377f, 0.11119f, 0.00794f })) < 1e-4f);
		CHECK(vec::length(vec::sub(bone4.up, Vec3{ -0.10917f, 0.98515f, -0.13251f })) < 1e-4f);
		CHECK(vec::length(vec::sub(bone4.forward, Vec3{ -0.02256f, 0.13081f, 0.99115f })) < 1e-4f);
		CHECK(vec::length(vec::sub(beech->offsets[5], Vec3{ 0, 1.11042f, 0 })) < 1e-4f);
		CHECK(vec::length(vec::sub(beech->rest_directions[5], Vec3{ 0, 1, 0 })) < 1e-5f);
		CHECK(vec::length(vec::sub(beech->sides[5], Vec3{ 0, 0, 1 })) < 1e-5f);

		const auto v3 = [](const std::array<double, 15> &p_free) {
			std::array<double, 21> out{};
			const size_t bones[15] = { 4, 5, 6, 7, 8, 9, 10, 11, 12, 15, 16, 17, 18, 19, 20 };
			for (size_t k = 0; k < 15; ++k) {
				out[bones[k]] = p_free[k];
			}
			return out;
		};
		const render::TreeWind mp007 = render::tree_wind({}, render::LevelWind{ 91.485f, 2.0f });

		render::TreeSim calm(beech);
		calm.step(Vec3{});
		struct NodeAt {
			size_t node;
			Vec3 x;
		};
		for (const NodeAt &e :
				{ NodeAt{ 5, { -0.22368f, 1.62251f, -0.51334f } }, NodeAt{ 7, { -0.69425f, 3.77879f, -0.94088f } },
						NodeAt{ 8, { -1.24592f, 5.06806f, -1.24532f } } }) {
			CHECK_MESSAGE(vec::length(vec::sub(calm.positions()[e.node], e.x)) < 2e-5f, "V2 no wind node " << e.node);
			CHECK_MESSAGE(calm.velocities()[e.node].y == doctest::Approx(-0.18605f).epsilon(1e-4),
					"V2 no wind node " << e.node);
		}

		render::TreeSim windy(beech);
		const Vec3 gust = render::tree_gust(mp007, Vec3{}, render::kTreeStep);
		CHECK(vec::length(gust) == doctest::Approx(0.017424f).epsilon(1e-4));
		windy.step(gust);
		struct NodeState {
			size_t node;
			Vec3 v, x;
		};
		for (const NodeState &e :
				{ NodeState{ 5, { -0.00084f, -0.18605f, 0.03253f }, { -0.22370f, 1.62257f, -0.51282f } },
						NodeState{ 8, { -0.00169f, -0.18605f, 0.06507f }, { -1.24602f, 5.06824f, -1.24431f } },
						NodeState{ 16, { -0.00237f, -0.18605f, 0.09133f }, { 0.00451f, 2.19045f, 0.50247f } },
						NodeState{ 18, { -0.00333f, -0.18604f, 0.12853f }, { -0.13749f, 4.72040f, 1.99876f } } }) {
			CHECK_MESSAGE(vec::length(vec::sub(windy.velocities()[e.node], e.v)) < 2e-5f, "V2 wind v node " << e.node);
			CHECK_MESSAGE(vec::length(vec::sub(windy.positions()[e.node], e.x)) < 2e-5f, "V2 wind x node " << e.node);
		}

		render::TreeSim still(beech);
		int steps = 0;
		const auto run_calm = [&](int p_until) {
			for (; steps < p_until; ++steps) {
				still.step(Vec3{});
			}
		};
		run_calm(67);
		check_turns("no wind 1 s", bone_turns(still),
				v3({ 4.64, 4.64, 2.45, 7.97, 7.97, 11.10, 11.10, 8.29, 8.29, 3.50, 3.50, 10.63, 10.63, 11.38, 11.38 }));
		run_calm(133);
		check_turns("no wind 2 s pre-simulation", bone_turns(still),
				v3({ 5.44, 5.44, 2.34, 7.73, 7.73, 10.63, 10.63, 7.83, 7.83, 3.34, 3.34, 10.67, 10.67, 10.83, 10.83 }));
		run_calm(333);
		check_turns("no wind 5 s", bone_turns(still),
				v3({ 5.50, 5.50, 3.26, 8.34, 8.34, 10.55, 10.55, 7.63, 7.63, 3.26, 3.26, 10.44, 10.44, 10.87, 10.87 }));
		run_calm(2000);
		check_turns("no wind 30 s", bone_turns(still),
				v3({ 5.50, 5.50, 3.26, 8.32, 8.32, 10.55, 10.55, 7.63, 7.63, 3.26, 3.26, 10.44, 10.44, 10.87, 10.87 }));

		render::TreeSim gusty(beech);
		steps = 0;
		const auto run_wind = [&](int p_until) {
			for (; steps < p_until; ++steps) {
				gusty.step(render::tree_gust(mp007, Vec3{}, float(steps + 1) * render::kTreeStep));
			}
		};
		run_wind(67);
		check_turns("MP_007 wind 1 s", bone_turns(gusty),
				v3({ 5.26, 5.26, 6.86, 10.38, 10.38, 12.15, 12.15, 6.38, 6.38, 9.57, 9.57, 3.49, 3.49, 12.83, 12.83 }));
		run_wind(333);
		check_turns("MP_007 wind 5 s", bone_turns(gusty),
				v3({ 5.01, 5.01, 4.95, 9.87, 9.87, 13.55, 13.55, 5.45, 5.45, 7.94, 7.94, 0.52, 0.52, 11.62, 11.62 }));
		run_wind(2000);
		check_turns("MP_007 wind 30 s", bone_turns(gusty),
				v3({ 4.07, 4.07, 2.47, 7.32, 7.32, 9.88, 9.88, 8.82, 8.82, 6.83, 6.83, 8.04, 8.04, 11.85, 11.85 }));

		const double calm_length_error = length_error(still), windy_length_error = length_error(gusty);
		std::printf("render.trees beech bone length error at 30 s: %.3e without wind, %.3e with MP_007's\n",
				calm_length_error, windy_length_error);
		CHECK(std::fabs(calm_length_error - 4.6e-4) <= 0.05e-4);
		CHECK(std::fabs(windy_length_error - 4.4e-3) <= 0.05e-3);

		render::TreeSim sway(beech);
		for (int k = 0; k < 133; ++k) {
			sway.step(render::tree_gust(mp007, Vec3{}, render::kTreeStep));
		}
		constexpr int kSwaySteps = 8000;
		std::vector<double> top_z;
		double least = 1e9, most = -1e9, sum = 0.0;
		for (int k = 1; k <= kSwaySteps; ++k) {
			sway.step(render::tree_gust(mp007, Vec3{}, float(k) * render::kTreeStep));
			const double turn = bone_turns(sway)[7];
			least = std::min(least, turn);
			most = std::max(most, turn);
			sum += turn;
			top_z.push_back(double(sway.positions()[8].z));
		}
		double mean_z = 0.0;
		for (const double z : top_z) {
			mean_z += z / double(top_z.size());
		}
		const auto [low_z, high_z] = std::minmax_element(top_z.begin(), top_z.end());
		size_t crossings = 0;
		for (size_t k = 1; k < top_z.size(); ++k) {
			crossings += ((top_z[k - 1] - mean_z) < 0.0) != ((top_z[k] - mean_z) < 0.0) ? 1 : 0;
		}
		const double seconds = double(kSwaySteps) * double(render::kTreeStep);
		double peak_hz = 0.0, peak_power = 0.0;
		for (int bin = 1; bin <= 240; ++bin) {
			const double hz = double(bin) / seconds;
			double re = 0.0, im = 0.0;
			for (size_t k = 0; k < top_z.size(); ++k) {
				const double a = 2.0 * 3.14159265358979323846 * hz * double(k) * double(render::kTreeStep);
				re += (top_z[k] - mean_z) * std::cos(a);
				im += (top_z[k] - mean_z) * std::sin(a);
			}
			if (hz > 0.2 && re * re + im * im > peak_power) {
				peak_power = re * re + im * im;
				peak_hz = hz;
			}
		}
		std::printf("render.trees beech sway over %.0f s of MP_007 wind after its pre-simulation: bone 7 %.2f to %.2f "
					"degrees, mean %.3f; top z range %.3f; %.3f mean crossings a second; strongest above 0.2 Hz at "
					"%.3f Hz\n",
				seconds, least, most, sum / double(kSwaySteps), *high_z - *low_z, double(crossings) / seconds, peak_hz);
		CHECK(std::fabs(least - 3.8) <= 0.05);
		CHECK(std::fabs(most - 13.3) <= 0.05);
		CHECK(std::fabs(sum / double(kSwaySteps) - 8.75) <= 0.005);
		CHECK(std::fabs((*high_z - *low_z) - 0.71) <= 0.005);
		CHECK(std::fabs(double(crossings) / seconds - 0.67) <= 0.005);
		CHECK(std::fabs(peak_hz - 0.50) <= 1.0 / seconds);
		CHECK(peak_hz < 1.0);

		struct Turned {
			float yaw;
			float scale;
		};
		render::TreeSim upright(beech);
		for (int k = 0; k < 800; ++k) {
			upright.step(Vec3{});
		}
		for (const Turned &turned : { Turned{ 90.0f, 1.0f }, Turned{ 180.0f, 1.0f }, Turned{ 0.0f, 0.6f } }) {
			const float a = turned.yaw * core::kDegToRadF;
			core::level::LevelTransform placed;
			placed.right = vec::scale(Vec3{ std::cos(a), 0.0f, -std::sin(a) }, turned.scale);
			placed.up = Vec3{ 0.0f, turned.scale, 0.0f };
			placed.forward = vec::scale(Vec3{ std::sin(a), 0.0f, std::cos(a) }, turned.scale);
			placed.trans = Vec3{ 100.0f, 20.0f, -50.0f };
			render::TreeSim sim(beech, render::tree_root_frame(placed));
			for (int k = 0; k < 800; ++k) {
				sim.step(Vec3{});
			}
			const std::vector<core::Transform> poses = render::tree_bone_poses(sim, placed);
			const std::vector<core::Transform> calm_offsets = upright.bone_offsets();
			REQUIRE(poses.size() == 21);
			if (turned.scale == 1.0f) {
				double worst = 0.0;
				for (size_t b = 1; b < 21; ++b) {
					worst = std::max(worst, turn_degrees(calm_offsets[b].inverse().then_inner(poses[b])));
				}
				const core::Transform root_pose =
						core::Transform{ placed.right, placed.up, placed.forward, placed.trans }.inverse().then_inner(
								core::Transform{ Vec3{ 1, 0, 0 }, Vec3{ 0, 1, 0 }, Vec3{ 0, 0, 1 }, placed.trans });
				CHECK(vec::length(vec::sub(poses[0].right, root_pose.right)) < 1e-5f);
				CHECK(vec::length(vec::sub(poses[0].forward, root_pose.forward)) < 1e-5f);
				CHECK(vec::length(vec::sub(poses[0].trans, root_pose.trans)) < 1e-4f);
				std::printf("render.trees beech at yaw %.0f: largest bone pose difference from the upright tree's "
							"after 12 s %.4f degrees\n",
						double(turned.yaw), worst);
				CHECK(worst <= 0.01);
			} else {
				const std::vector<core::Transform> offsets = sim.bone_offsets();
				std::printf("render.trees beech at scale 0.6: bone 1, 2, 3 and 13 skin determinants %.3f %.3f %.3f "
							"%.3f\n",
						double(offsets[1].determinant()), double(offsets[2].determinant()),
						double(offsets[3].determinant()), double(offsets[13].determinant()));
				CHECK(offsets[1].determinant() == doctest::Approx(0.600f).epsilon(1e-3));
				CHECK(offsets[2].determinant() == doctest::Approx(0.603f).epsilon(1e-3));
				CHECK(offsets[13].determinant() == doctest::Approx(0.600f).epsilon(1e-3));
				CHECK(offsets[3].determinant() == doctest::Approx(0.614f).epsilon(2e-3));
			}
		}

		// SOURCE: notes R13-VG-nodes TV2 and R13-VG-vectors NV1: a full-speed rotor (strength 1, radius 45 m) at (6,
		// 12, 0) m, no level wind: first-step pushes of nodes 8, 16 and 18, and node 8's velocity after the step.
		const std::vector<render::TreeInfluence> rotor = { render::rotor_influence(Vec3{ 6.0f, 12.0f, 0.0f }, 1.0f) };
		render::TreeSim pushed(beech);
		pushed.push_influences(rotor, render::kTreeStep);
		for (const NodeAt &e :
				{ NodeAt{ 8, { -0.08372f, -0.08010f, -0.01438f } }, NodeAt{ 16, { -0.15245f, -0.24943f, 0.01273f } },
						NodeAt{ 18, { -0.21389f, -0.25362f, 0.06956f } } }) {
			const Vec3 dv = pushed.velocities()[e.node];
			CHECK_MESSAGE(vec::length(vec::sub(dv, e.x)) < 3e-5f,
					"NV1 dv node " << e.node << ": " << dv.x << " " << dv.y << " " << dv.z);
		}
		render::TreeSim stepped(beech);
		stepped.step(Vec3{}, rotor, render::kTreeStep);
		CHECK(vec::length(vec::sub(stepped.velocities()[8], Vec3{ -0.07786f, -0.26055f, -0.01337f })) < 3e-5f);

		// SOURCE: notes R13-VG-vectors NV2: bone 7, 16 and 18 angles (degrees) and node 8's position under the rotor,
		// with the no-influence angles of R6-VG2-vectors V3.
		// INFERRED: the note's 0.5 s row is after 34 steps and its other rows after t / 0.015 rounded. Settle: the step
		// counts the vectors' simulation ran.
		struct Nv2 {
			int steps;
			std::array<double, 3> pushed, calm;
			Vec3 top;
		};
		render::TreeSim rotor_sim(beech), calm_sim(beech);
		int nv2_steps = 0;
		for (const Nv2 &e : { Nv2{ 34, { 10.36, 7.71, 12.18 }, { 8.78, 2.96, 11.66 }, { -1.5953f, 4.8719f, -1.4268f } },
					 Nv2{ 67, { 10.19, 5.15, 11.77 }, { 7.97, 3.50, 10.63 }, { -1.6043f, 4.8859f, -1.4144f } },
					 Nv2{ 133, { 10.30, 5.58, 10.86 }, { 7.73, 3.34, 10.67 }, { -1.5617f, 4.8926f, -1.4030f } },
					 Nv2{ 333, { 8.81, 5.77, 10.72 }, { 8.34, 3.26, 10.44 }, { -1.5499f, 4.9093f, -1.4049f } },
					 Nv2{ 667, { 8.79, 5.71, 10.65 }, { 8.32, 3.26, 10.44 }, { -1.5487f, 4.9101f, -1.4042f } } }) {
			for (; nv2_steps < e.steps; ++nv2_steps) {
				rotor_sim.step(Vec3{}, rotor, float(nv2_steps + 1) * render::kTreeStep);
				calm_sim.step(Vec3{});
			}
			const std::vector<double> turned = bone_turns(rotor_sim), still_turns = bone_turns(calm_sim);
			const size_t bones[3] = { 7, 16, 18 };
			for (size_t b = 0; b < 3; ++b) {
				CHECK_MESSAGE(std::fabs(turned[bones[b]] - e.pushed[b]) <= 0.015,
						"NV2 " << e.steps << " steps bone " << bones[b] << ": " << turned[bones[b]] << ", note "
							   << e.pushed[b]);
				CHECK_MESSAGE(std::fabs(still_turns[bones[b]] - e.calm[b]) <= 0.015,
						"NV2 " << e.steps << " steps calm bone " << bones[b] << ": " << still_turns[bones[b]]);
			}
			CHECK_MESSAGE(vec::length(vec::sub(rotor_sim.positions()[8], e.top)) < 2e-4f,
					"NV2 " << e.steps << " steps node 8: " << rotor_sim.positions()[8].x << " "
						   << rotor_sim.positions()[8].y << " " << rotor_sim.positions()[8].z);
		}

		// SOURCE: notes R13-VG-nodes TV3 and R13-VG-vectors NV3: a soldier standing at (1, 0, 0) m; first-step dv of
		// nodes 5 and 16, none on node 8, and bone 16 settled at 4.53 degrees.
		const std::vector<render::TreeInfluence> soldier = { render::soldier_influence(Vec3{ 1.0f, 0.0f, 0.0f }) };
		render::TreeSim first_push(beech), stood(beech);
		first_push.push_influences(soldier, render::kTreeStep);
		stood.step(Vec3{}, soldier, render::kTreeStep);
		for (const NodeAt &e : { NodeAt{ 5, { -0.01271f, 0.00647f, -0.00533f } },
					 NodeAt{ 16, { -0.02495f, 0.02984f, 0.01255f } }, NodeAt{ 8, {} } }) {
			const Vec3 dv = first_push.velocities()[e.node];
			CHECK_MESSAGE(vec::length(vec::sub(dv, e.x)) < 3e-5f,
					"NV3 dv node " << e.node << ": " << dv.x << " " << dv.y << " " << dv.z);
		}
		for (int k = 1; k < 2000; ++k) {
			stood.step(Vec3{}, soldier, float(k + 1) * render::kTreeStep);
		}
		std::printf("render.trees beech under R13-VG-vectors' rotor: bones 7, 16, 18 at %d steps %.2f %.2f %.2f; "
					"soldier-held bone 16 after 30 s %.2f degrees\n",
				nv2_steps, bone_turns(rotor_sim)[7], bone_turns(rotor_sim)[16], bone_turns(rotor_sim)[18],
				bone_turns(stood)[16]);
		CHECK(std::fabs(bone_turns(stood)[16] - 4.53) <= 0.015);

		// SOURCE: notes R13-VG-nodes TV5: a bullet of M 1 on node 1 pushes node 8 by 2.0081 D and node 18 by 1.9836 D,
		// and with a physics body the stem nodes take nothing.
		const Vec3 shot = vec::normalize(Vec3{ 1.0f, 0.0f, 1.0f });
		render::TreeSim hit(beech), hit_body(beech);
		hit.bend(1, 1.0f, shot, false);
		hit_body.bend(1, 1.0f, shot, true);
		CHECK(vec::length(vec::sub(hit.velocities()[8], vec::scale(shot, 2.0081f))) < 1e-4f);
		CHECK(vec::length(vec::sub(hit.velocities()[18], vec::scale(shot, 1.9836f))) < 1e-4f);
		CHECK(vec::length(hit_body.velocities()[8]) == 0.0f);
		CHECK(vec::length(vec::sub(hit_body.velocities()[18], vec::scale(shot, 1.9836f))) < 1e-4f);
		CHECK(vec::length(hit.velocities()[1]) == 0.0f);
		const core::SnapshotDiff diff = core::diff_snapshots(m.before, m.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("render.trees: every MP_007 tree rig settles without wind") {
		test::Mounted m;
		if (!test::open_or_skip(m)) {
			return;
		}
		const BeechLevel level = load_mp007_trees(m);
		REQUIRE(!level.trees.rigs.empty());
		for (size_t r = 0; r < level.trees.rigs.size(); ++r) {
			REQUIRE(level.trees.rigs[r] != nullptr);
			const TreeRig &rig = *level.trees.rigs[r];
			render::TreeSim sim(level.trees.rigs[r]);
			for (int k = 0; k < 2132; ++k) {
				sim.step(Vec3{});
			}
			const std::vector<Vec3> before = sim.positions();
			sim.step(Vec3{});
			double moved = 0.0, held = 0.0;
			for (size_t i = 0; i < before.size(); ++i) {
				moved = std::max(moved, double(vec::length(vec::sub(sim.positions()[i], before[i]))));
			}
			size_t rigid_bones = 0;
			for (size_t c = 1; c < rig.bones(); ++c) {
				if (rig.rigid[rig.tips[c]] != 0 && rig.tips[c] != c) {
					held = std::max(held, relative_turn(sim, c));
					++rigid_bones;
				}
			}
			const std::vector<double> turns = bone_turns(sim);
			const auto worst = std::max_element(turns.begin(), turns.end());
			std::printf("render.trees MP_007 rig %zu of %zu bones settled without wind: largest bone turn %.2f "
						"degrees (bone %zu), %zu short bones held to %.4f degrees in their parent's frame, last step "
						"moved %.2e, bone length error %.2e\n",
					r, rig.bones(), *worst, size_t(worst - turns.begin()), rigid_bones, held, moved, length_error(sim));
			CHECK(held <= 0.01);
			CHECK(moved < 1e-5);
			for (const double t : turns) {
				CHECK(std::isfinite(t));
			}
		}
		const core::SnapshotDiff diff = core::diff_snapshots(m.before, m.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("render.trees: a VegetationTree mesh's skin keeps every weighted lane of its vertices") {
		test::Mounted m;
		if (!test::open_or_skip(m)) {
			return;
		}
		const BeechLevel level = load_mp007_trees(m);
		REQUIRE(level.beech != nullptr);
		const std::string name = "objects/vegetation/treebeech_m_02_cluster/treebeech_m_02_cluster_mesh";
		core::Result<render::MeshHead> head = render::read_mesh_head(level.loaded->mount(), name);
		REQUIRE(head.ok());
		core::Result<core::res::LoadedMeshSet> raw = render::load_mesh_lods(level.loaded->mount(), *head, { 0 });
		REQUIRE(raw.ok());
		const core::res::MeshLod &lod = raw->mesh.lods[0];
		std::vector<std::vector<int32_t>> palettes;
		for (const core::res::MeshSubset &subset : lod.subsets) {
			palettes.emplace_back(subset.bone_slots.begin(), subset.bone_slots.end());
		}
		std::vector<core::res::DecodedSubset> decoded;
		REQUIRE(raw->decode(0, core::res::SubsetFilter::Drawn, decoded).ok());
		render::MeshRequest request;
		request.lane_binds = &palettes;
		core::Result<render::PreparedMeshSet> prepared = render::prepare_mesh_set(*raw, request);
		REQUIRE(prepared.ok());
		REQUIRE(prepared->meshes.size() == 1);
		const render::PreparedMesh &mesh = prepared->meshes.front();
		REQUIRE(mesh.surfaces.size() == decoded.size());
		const TreeRig &rig = *level.beech;
		size_t vertices = 0, two_bones = 0, past_bones_per_vertex = 0, near_heaviest = 0, bark = 0;
		for (size_t k = 0; k < decoded.size(); ++k) {
			const core::res::DecodedSubset &d = decoded[k];
			const render::PreparedSurface &s = mesh.surfaces[k];
			REQUIRE(d.bone_indices);
			REQUIRE(d.bone_weights);
			REQUIRE(s.bones.size() == s.vertex_count() * 4);
			const size_t per_vertex = lod.subsets[d.subset].bones_per_vertex;
			for (size_t v = 0; v < s.vertex_count(); ++v) {
				float raw_sum = 0.0f;
				size_t raw_lanes = 0;
				for (size_t l = 0; l < 4; ++l) {
					const float w = (*d.bone_weights)[v][l];
					raw_sum += w;
					raw_lanes += w > 0.0f ? 1 : 0;
					past_bones_per_vertex += w > 0.0f && l >= per_vertex ? 1 : 0;
				}
				REQUIRE(raw_sum > 0.0f);
				size_t kept = 0, heaviest = 0;
				for (size_t l = 0; l < 4; ++l) {
					const float w = (*d.bone_weights)[v][l];
					if (!(w > 0.0f)) {
						continue;
					}
					const int32_t bone = palettes[d.subset][(*d.bone_indices)[v][l]];
					bool found = false;
					for (size_t q = 0; q < 4; ++q) {
						found = found ||
								(s.bones[v * 4 + q] == bone && std::fabs(s.weights[v * 4 + q] - w / raw_sum) < 1e-5f);
					}
					CHECK_MESSAGE(found, "subset " << d.subset << " vertex " << v << " lane " << l);
					kept += found ? 1 : 0;
					heaviest = w > (*d.bone_weights)[v][heaviest] ? l : heaviest;
				}
				two_bones += raw_lanes > 1 ? 1 : 0;
				++vertices;
				if (s.material_name == "Bark") {
					const size_t b = size_t(palettes[d.subset][(*d.bone_indices)[v][heaviest]]);
					REQUIRE(b < rig.bones());
					const Vec3 x{ s.positions[v * 3], s.positions[v * 3 + 1], s.positions[v * 3 + 2] };
					double best = 1e9;
					size_t nearest = 0;
					for (size_t c = 1; c < rig.bones(); ++c) {
						const Vec3 a0 = rig.rest[c].trans, ab = vec::sub(rig.rest[rig.tips[c]].trans, a0);
						const float len2 = vec::dot(ab, ab);
						const float u =
								len2 > 0.0f ? std::clamp(vec::dot(vec::sub(x, a0), ab) / len2, 0.0f, 1.0f) : 0.0f;
						const double dist = vec::length(vec::sub(x, vec::add(a0, vec::scale(ab, u))));
						if (dist < best) {
							best = dist;
							nearest = c;
						}
					}
					near_heaviest += nearest == b ? 1 : 0;
					++bark;
				}
			}
		}
		std::printf(
				"render.trees treebeech_m_02_cluster lod 0: %zu vertices, %zu with two weighted lanes, %zu weighted "
				"lanes past bones_per_vertex; %zu of %zu bark vertices' heaviest bone is the bone segment nearest "
				"them\n",
				vertices, two_bones, past_bones_per_vertex, near_heaviest, bark);
		CHECK(two_bones > 0);
		CHECK(past_bones_per_vertex > 0);
		const core::SnapshotDiff diff = core::diff_snapshots(m.before, m.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("render.trees: MP_007's scene plan skins every VegetationTree instance's mesh to its own tree bones, and "
			  "no tree vertex program moves its vertices by vegetationWiggle or the time") {
		test::Mounted m;
		if (!test::open_or_skip(m)) {
			return;
		}
		core::Result<std::unique_ptr<core::level::LoadedLevel>> loaded =
				core::level::load_level(m.install, "MP_007", "TeamDeathMatchC0");
		REQUIRE(loaded.ok());
		core::Result<std::unique_ptr<core::level::World>> world = core::level::World::traverse(**loaded);
		REQUIRE(world.ok());
		core::Result<core::level::MeshCensus> census = core::level::mesh_census(**loaded, **world);
		REQUIRE(census.ok());
		core::Result<render::LevelScenePlan> plan = render::plan_level_scene(**loaded, **world, *census);
		REQUIRE(plan.ok());
		REQUIRE(!plan->trees.trees.empty());
		std::vector<uint32_t> requests;
		std::vector<uint32_t> rig_of_request;
		size_t tree_instances = 0;
		for (const render::SceneInstancePlan &inst : plan->instances) {
			if (inst.tree == render::kNoSceneTree) {
				continue;
			}
			++tree_instances;
			REQUIRE(inst.tree < plan->trees.trees.size());
			REQUIRE(inst.mesh < plan->meshes.size());
			const uint32_t r = plan->meshes[inst.mesh].request;
			CHECK(plan->requests[r].request.own_skeleton);
			if (std::find(requests.begin(), requests.end(), r) == requests.end()) {
				requests.push_back(r);
				rig_of_request.push_back(plan->trees.trees[inst.tree].rig);
			}
		}
		CHECK(tree_instances == plan->trees.trees.size());
		const size_t shy_trees = size_t(std::count_if(plan->trees.trees.begin(), plan->trees.trees.end(),
				[](const render::TreePlacement &p_t) { return !p_t.casts_sun_shadow; }));
		const size_t shy_instances = size_t(std::count_if(plan->instances.begin(), plan->instances.end(),
				[](const render::SceneInstancePlan &p_i) { return !p_i.casts_sun_shadow; }));
		std::printf("render.trees MP_007 casters: %zu of %zu trees and %zu of %zu instances cast no sun shadow\n",
				shy_trees, plan->trees.trees.size(), shy_instances, plan->instances.size());
		// SOURCE: notes R17-VG-lod and R17-VG-casters checkers (bf3dump): lodgroups/vegetation_large_80mshadow is
		// 20/40/70/110/170 m, ShadowDistance 80 m and CullScreenArea 0.03.
		size_t beeches = 0;
		for (const render::SceneMeshPlan &mesh : plan->meshes) {
			if (mesh.census_mesh >= census->meshes.size() ||
					census->meshes[mesh.census_mesh].name.find("treebeech_m_02_cluster") == std::string::npos) {
				continue;
			}
			++beeches;
			CHECK(mesh.lod.distances == std::array<float, 5>{ 20.0f, 40.0f, 70.0f, 110.0f, 170.0f });
			CHECK(mesh.lod.shadow_distance == 80.0f);
			CHECK(mesh.lod.cull_screen_area == doctest::Approx(0.03f));
			CHECK(mesh.lod.cull_scale == 1.0f);
			CHECK(mesh.lod.lods > 1);
		}
		CHECK(beeches > 0);
		// SOURCE: notes R20-VG-trees C1 and checker C1: every tree copies its main mesh runtime bounds block.
		size_t tree_boxes = 0, boxes_differ = 0, tree_lods = 0;
		for (const render::SceneInstancePlan &inst : plan->instances) {
			if (inst.tree == render::kNoSceneTree) {
				continue;
			}
			REQUIRE(inst.mesh < plan->meshes.size());
			const render::SceneMeshPlan &mesh = plan->meshes[inst.mesh];
			REQUIRE(mesh.local_box.has_value());
			++tree_boxes;
			tree_lods = std::max(tree_lods, size_t(mesh.lod.lods));
			const render::TreeLocalBox box =
					render::TreeLocalBox::from_bounds((*mesh.local_box)[0], (*mesh.local_box)[1]);
			const render::TreePlacement &placed = plan->trees.trees[inst.tree];
			const TreeRig &rig = *plan->trees.rigs[placed.rig];
			Vec3 rest_low{ 1e30f, 1e30f, 1e30f }, rest_high{ -1e30f, -1e30f, -1e30f };
			for (const core::Transform &rest : rig.rest) {
				rest_low = { std::min(rest_low.x, rest.trans.x), std::min(rest_low.y, rest.trans.y),
					std::min(rest_low.z, rest.trans.z) };
				rest_high = { std::max(rest_high.x, rest.trans.x), std::max(rest_high.y, rest.trans.y),
					std::max(rest_high.z, rest.trans.z) };
			}
			const bool differs = box.low().x != rest_low.x || box.low().y != rest_low.y || box.low().z != rest_low.z ||
					box.high().x != rest_high.x || box.high().y != rest_high.y || box.high().z != rest_high.z;
			boxes_differ += differs ? 1 : 0;
			const render::TreeSphere cull = render::tree_cull_sphere(placed.transform, box);
			const render::TreeSphere draw = render::tree_draw_sphere(placed.transform, box);
			CHECK(cull.radius > 0.0f);
			CHECK(draw.radius > 0.0f);
		}
		CHECK(tree_boxes == tree_instances);
		CHECK(boxes_differ > 0);
		std::printf("render.trees MP_007 tree boxes: %zu tree instances with mesh bounds boxes, %zu differing from their "
					"rest bone box, up to %zu mesh LODs\n",
				tree_boxes, boxes_differ, tree_lods);
		// SOURCE: notes R15-VG-cull checker: a beech of 21 nodes takes 176 + 304 x 21 = 6560 bytes, so 159 fit in
		// SimulationMemKbClient's 1024 KB and the 160th starts the eviction.
		size_t beech_trees = 0;
		for (const render::SceneInstancePlan &inst : plan->instances) {
			if (inst.tree == render::kNoSceneTree ||
					census->meshes[plan->meshes[inst.mesh].census_mesh].name.find("treebeech_m_02_cluster") ==
							std::string::npos) {
				continue;
			}
			++beech_trees;
			const size_t nodes = plan->trees.rigs[plan->trees.trees[inst.tree].rig]->bones();
			const size_t bytes = render::kTreeSimulationHeader + render::kTreeSimulationPerNode * nodes;
			CHECK(nodes == 21);
			CHECK(bytes == 6560);
			CHECK(size_t(render::VegetationSystemSettings{}.simulation_mem_kb_client) * 1024 / bytes == 159);
		}
		CHECK(beech_trees > 0);
		for (const render::SceneInstancePlan &inst : plan->instances) {
			if (inst.tree != render::kNoSceneTree) {
				CHECK(inst.screen_culled);
			}
		}
		// SOURCE: notes R17-VG-casters data: 3 of MP_007's 716 bushes and 4 of its 977 trees have CastSunShadowEnable
		// false.
		CHECK(shy_trees == 7);
		size_t skinned_vertices = 0, posed_outside = 0, lower_lods = 0, lower_vertices = 0, boneless = 0;
		size_t outside_lod0_boxes = 0;
		for (size_t k = 0; k < requests.size(); ++k) {
			core::Result<render::CachedMesh> mesh =
					render::load_scene_request(nullptr, (*loaded)->mount(), *plan, requests[k]);
			REQUIRE_MESSAGE(mesh.ok(), (mesh.ok() ? std::string() : mesh.error().message));
			REQUIRE(!mesh->mesh.meshes.empty());
			const size_t bones = plan->trees.rigs[rig_of_request[k]]->bones();
			// SOURCE: notes R15-VG-cull R8 and R17-VG-lod L6: every LOD of a tree draws its sections through their bone
			// index lists into the tree's one skin array, so every LOD's bones are the tree's nodes.
			std::vector<render::TreeBoneBox> boxes, lod0_boxes;
			for (size_t l = 0; l < mesh->mesh.meshes.size(); ++l) {
				for (const render::PreparedSurface &s : mesh->mesh.meshes[l].surfaces) {
					render::add_tree_bone_boxes(s, boxes);
					if (l == 0) {
						render::add_tree_bone_boxes(s, lod0_boxes);
					}
				}
			}
			CHECK(boxes.size() <= bones);
			render::TreeSim sim(plan->trees.rigs[rig_of_request[k]]);
			for (int i = 0; i < 133; ++i) {
				sim.step(Vec3{ 0.05f, 0.0f, 0.02f });
			}
			const std::vector<core::Transform> poses = sim.bone_offsets();
			const std::optional<std::pair<Vec3, Vec3>> posed = render::tree_posed_bounds(boxes, poses);
			const std::optional<std::pair<Vec3, Vec3>> posed_lod0 = render::tree_posed_bounds(lod0_boxes, poses);
			REQUIRE(posed.has_value());
			REQUIRE(posed_lod0.has_value());
			for (size_t l = 0; l < mesh->mesh.meshes.size(); ++l) {
				const render::PreparedMesh &lod = mesh->mesh.meshes[l];
				CHECK(lod.skinned);
				lower_lods += l > 0 ? 1 : 0;
				for (const render::PreparedSurface &s : lod.surfaces) {
					if (s.bones.size() != s.vertex_count() * 4) {
						++boneless;
						continue;
					}
					for (size_t v = 0; v < s.vertex_count(); ++v) {
						const Vec3 p{ s.positions[v * 3], s.positions[v * 3 + 1], s.positions[v * 3 + 2] };
						Vec3 skinned{};
						float sum = 0.0f;
						for (size_t q = 0; q < 4; ++q) {
							const size_t b = size_t(s.bones[v * 4 + q]);
							CHECK(b < bones);
							sum += s.weights[v * 4 + q];
							skinned = vec::add(skinned,
									vec::scale(
											b < poses.size() ? poses[b].transform_point(p) : p, s.weights[v * 4 + q]));
						}
						CHECK(sum == doctest::Approx(1.0f).epsilon(1e-4));
						for (size_t i = 0; i < 3; ++i) {
							const float slack = 1e-3f * std::max(1.0f, std::fabs(skinned[i]));
							posed_outside +=
									skinned[i] < posed->first[i] - slack || skinned[i] > posed->second[i] + slack ? 1
																												  : 0;
							outside_lod0_boxes += skinned[i] < posed_lod0->first[i] - slack ||
											skinned[i] > posed_lod0->second[i] + slack
									? 1
									: 0;
						}
					}
					skinned_vertices += l == 0 ? s.vertex_count() : 0;
					lower_vertices += l > 0 ? s.vertex_count() : 0;
				}
			}
		}
		std::printf("render.trees MP_007 plan: %zu tree instances of %zu rigs through %zu meshes, %zu skinned lod 0 "
					"vertices, %zu lower LODs of %zu skinned vertices, %zu surfaces without bones; %zu skinned vertex "
					"coordinates outside their posed bone boxes over every LOD, %zu outside LOD 0's alone\n",
				tree_instances, plan->trees.rigs.size(), requests.size(), skinned_vertices, lower_lods, lower_vertices,
				boneless, posed_outside, outside_lod0_boxes);
		CHECK(skinned_vertices > 0);
		CHECK(lower_lods > 0);
		CHECK(lower_vertices > 0);
		CHECK(boneless == 0);
		CHECK(posed_outside == 0);
		size_t tree_programs = 0, skin_refused = 0;
		std::set<int32_t> seen_programs;
		for (const render::SceneInstancePlan &inst : plan->instances) {
			if (inst.tree == render::kNoSceneTree || inst.mesh >= plan->meshes.size()) {
				continue;
			}
			for (const uint32_t mat : plan->meshes[inst.mesh].surface_materials) {
				const int32_t program = mat < plan->materials.size() ? plan->materials[mat].program : -1;
				if (program < 0 || !seen_programs.insert(program).second) {
					continue;
				}
				++tree_programs;
				const core::Result<std::string> skin =
						render::tree_skin_shader(plan->programs[size_t(program)]->translated.code);
				skin_refused += skin.ok() ? 0 : 1;
				CHECK_MESSAGE(skin.ok(), (skin.ok() ? std::string() : skin.error().message));
			}
		}
		std::printf("render.trees MP_007 plan: %zu programs draw tree meshes, %zu refuse the tree skin\n",
				tree_programs, skin_refused);
		CHECK(tree_programs > 0);

		std::set<std::string> shaders;
		for (const render::SceneInstancePlan &inst : plan->instances) {
			if (inst.tree == render::kNoSceneTree || inst.mesh >= plan->meshes.size()) {
				continue;
			}
			for (const uint32_t mat : plan->meshes[inst.mesh].surface_materials) {
				if (mat < plan->materials.size() && !plan->materials[mat].slot.shader.empty()) {
					shaders.insert(core::to_lower_ascii(plan->materials[mat].slot.shader));
				}
			}
		}
		size_t still_instances = 0;
		std::set<std::string> still_meshes;
		for (const render::SceneInstancePlan &inst : plan->instances) {
			if (inst.tree != render::kNoSceneTree || inst.mesh >= plan->meshes.size()) {
				continue;
			}
			bool tree_shader = false;
			for (const uint32_t mat : plan->meshes[inst.mesh].surface_materials) {
				tree_shader = tree_shader ||
						(mat < plan->materials.size() &&
								shaders.count(core::to_lower_ascii(plan->materials[mat].slot.shader)) != 0);
			}
			if (tree_shader) {
				++still_instances;
				still_meshes.insert(census->meshes[plan->meshes[inst.mesh].census_mesh].name);
			}
		}
		std::printf("render.trees MP_007 plan: %zu instances outside the tree simulation draw a VegetationTree shader, "
					"through %zu meshes:",
				still_instances, still_meshes.size());
		for (const std::string &name : still_meshes) {
			std::printf(" %s", name.c_str());
		}
		std::printf("\n");
		CHECK(still_instances == 0);
		const std::unique_ptr<render::LookResolver> resolver = render::LookResolver::open((*loaded)->mount());
		REQUIRE(resolver != nullptr);
		size_t programs = 0, time_programs = 0;
		for (const std::string &name : shaders) {
			const render::SurfaceShader *shader = resolver->shaders().by_name(name);
			REQUIRE_MESSAGE(shader != nullptr, name);
			for (const render::ShaderSolution &solution : shader->solutions) {
				if (!solution.vertex_program) {
					continue;
				}
				core::Result<render::dxbc::Program> vs = render::dxbc::parse(solution.vertex_program->bytes);
				REQUIRE_MESSAGE(vs.ok(), name);
				++programs;
				for (const render::dxbc::ConstantBuffer &cb : vs->constant_buffers) {
					for (const render::dxbc::Variable &v : cb.variables) {
						CHECK_MESSAGE(v.name != "vegetationWiggle", name);
					}
				}
				const render::dxbc::Variable *time = vs->variable("viewConstants", "time");
				const render::dxbc::Binding *view =
						vs->binding(render::dxbc::BindingType::ConstantBuffer, std::string_view("viewConstants"));
				if (time == nullptr || view == nullptr) {
					continue;
				}
				++time_programs;
				const uint32_t reg = time->offset / 16;
				for (const render::dxbc::Instruction &ins : vs->code) {
					for (const render::dxbc::Operand &op : ins.operands) {
						const bool reads = op.is(render::dxbc::OperandType::ConstantBuffer) &&
								op.index[0] == view->bind_point && (op.index[1] == reg || op.relative);
						CHECK_MESSAGE(!reads, name << ": " << render::dxbc::format_instruction(ins));
					}
				}
			}
		}
		std::printf(
				"render.trees MP_007: %zu VegetationTree mesh shaders, %zu vertex programs, %zu of them declare the "
				"view time; none reads vegetationWiggle or the time\n",
				shaders.size(), programs, time_programs);
		CHECK(!shaders.empty());
		CHECK(programs > 0);
		const core::SnapshotDiff diff = core::diff_snapshots(m.before, m.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("render.trees: every MP_007 tree placement settles without wind as its upright rig turned into place") {
		test::Mounted m;
		if (!test::open_or_skip(m)) {
			return;
		}
		const BeechLevel level = load_mp007_trees(m);
		const render::LevelTrees &trees = level.trees;
		REQUIRE(!trees.trees.empty());
		std::vector<std::vector<core::Transform>> upright;
		for (const std::shared_ptr<const TreeRig> &rig : trees.rigs) {
			render::TreeSim sim(rig);
			for (int k = 0; k < 800; ++k) {
				sim.step(Vec3{});
			}
			upright.push_back(sim.bone_offsets());
		}
		std::vector<double> worst(trees.rigs.size(), 0.0), worst_tilt(trees.rigs.size(), 0.0),
				worst_scale(trees.rigs.size(), 0.0);
		double held = 0.0;
		std::vector<double> bent(trees.rigs.size(), 0.0);
		for (const render::TreePlacement &tree : trees.trees) {
			const TreeRig &rig = *trees.rigs[tree.rig];
			render::TreeSim sim(trees.rigs[tree.rig], render::tree_root_frame(tree.transform));
			for (int k = 0; k < 800; ++k) {
				sim.step(Vec3{});
			}
			const std::vector<core::Transform> poses = render::tree_bone_poses(sim, tree.transform);
			for (size_t b = 1; b < rig.bones(); ++b) {
				const double d = turn_degrees(upright[tree.rig][b].inverse().then_inner(poses[b]));
				CHECK(std::isfinite(d));
				if (d > worst[tree.rig]) {
					worst[tree.rig] = d;
					const Vec3 up = vec::normalize(tree.transform.up);
					worst_tilt[tree.rig] =
							std::acos(std::clamp(double(up.y), -1.0, 1.0)) * 180.0 / 3.14159265358979323846;
					worst_scale[tree.rig] = tree.transform.axis_scales().x;
				}
				const core::Transform &parent = sim.frames()[size_t(rig.parents[b])];
				const Vec3 rest = vec::normalize(parent.transform_vector(rig.rest_directions[b]));
				const Vec3 now = vec::normalize(sim.frames()[b].up);
				const double off = std::atan2(double(vec::length(vec::cross(now, rest))), double(vec::dot(now, rest))) *
						180.0 / 3.14159265358979323846;
				if (rig.rigid[rig.tips[b]] != 0 && rig.tips[b] != b) {
					held = std::max(held, off);
				} else {
					bent[tree.rig] = std::max(bent[tree.rig], off);
				}
			}
		}
		for (size_t r = 0; r < trees.rigs.size(); ++r) {
			std::printf(
					"render.trees MP_007 rig %zu placements settled 12 s without wind: largest bone pose difference "
					"from the upright rig %.2f degrees (that tree tilted %.1f degrees, scale %.2f), largest bone "
					"turn from its rest direction in its parent's frame %.2f degrees\n",
					r, worst[r], worst_tilt[r], worst_scale[r], bent[r]);
		}
		std::printf("render.trees MP_007 %zu placements: short bones held to %.4f degrees on their rest direction in "
					"their parent's "
					"frame\n",
				trees.trees.size(), held);
		CHECK(held <= 0.01);
		const core::SnapshotDiff diff = core::diff_snapshots(m.before, m.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE(
			"render.trees: MP_007's breakable stem nodes, R15-VG-break-vectors' bullet burst and tank shell on "
			"treebeech_m_02_cluster with its parts, treebeech_l_01's split at its joint, the rip rule and the uproot") {
		namespace gp = core::gameplay;
		test::Mounted m;
		if (!test::open_or_skip(m)) {
			return;
		}
		const BeechLevel level = load_mp007_trees(m);
		REQUIRE(level.beech != nullptr);
		// SOURCE: notes R15-VG-split data fields (breakable stem nodes per type, computed there with the R6 set-up).
		const std::vector<std::pair<std::string, std::vector<uint32_t>>> expected = {
			{ "treebeech_m_02_cluster", { 3 } }, { "treebeech_l_01", { 3, 7 } }, { "treeaspen_l_01", { 3, 7, 12, 18 } },
			{ "treelinden_l_01", { 3, 6, 8, 12 } }, { "treeparkchestnut_m_01", { 3, 8, 24 } },
			{ "bushazalea_m_01", { 2 } }, { "bushazalea_m_01_cluster", { 3 } }
		};
		std::set<std::string> seen;
		std::optional<gp::TreeBreakData> beech_data, linden_data, large_data;
		std::shared_ptr<const TreeRig> linden, large;
		for (size_t r = 0; r < level.trees.rigs.size(); ++r) {
			const std::string name = core::to_lower_ascii(
					level.loaded->db().name_of(level.trees.entities[r].partition().guid()).value_or(""));
			const std::string type = name.substr(name.rfind('/') + 1);
			const std::vector<uint32_t> nodes = gp::tree_breakable_nodes(*level.trees.rigs[r]);
			std::string listed;
			for (const uint32_t n : nodes) {
				listed += " " + std::to_string(n);
			}
			std::printf("render.trees MP_007 %s: breakable stem nodes%s\n", type.c_str(), listed.c_str());
			for (const auto &[want, want_nodes] : expected) {
				if (type == want) {
					CHECK_MESSAGE(nodes == want_nodes, type);
					seen.insert(want);
				}
			}
			const std::optional<gp::TreeBreakData> &data = level.trees.breaks[r];
			REQUIRE_MESSAGE(data, type);
			CHECK(!data->use_physics_shapes);
			if (type == "treebeech_m_02_cluster") {
				beech_data = *data;
			} else if (type == "treelinden_l_01") {
				linden_data = *data;
				linden = level.trees.rigs[r];
			} else if (type == "treebeech_l_01") {
				large_data = *data;
				large = level.trees.rigs[r];
			}
		}
		CHECK(seen.size() == expected.size());
		REQUIRE(beech_data);
		CHECK(beech_data->stem_hitpoints == 100.0f);
		CHECK(beech_data->stem_physics_width == doctest::Approx(0.1f));
		CHECK(beech_data->parts_time_to_live == 10000.0f);
		CHECK(!beech_data->constraint_stem_b1);
		const TreeRig &beech = *level.beech;
		// SOURCE: notes R15-VG-billboard BV2: the beech's hit points by role.
		const std::vector<int16_t> points = gp::tree_hit_points(beech, *beech_data);
		const std::array<int16_t, 21> by_role = { 1, 100, 100, 100, 100, 100, 100, 100, 100, 50, 20, 50, 20, 50, 20, 20,
			20, 20, 20, 20, 20 };
		CHECK(points == std::vector<int16_t>(by_role.begin(), by_role.end()));

		// SOURCE: notes R15-VG-break-vectors BV1: an M416 round does 25 up to 8 m and 18.4 at 50 m; with the material
		// multiplier m, the 4th hit at 8 m, the 6th at 50 m and with m 0.5 the 9th break node 3; below 1 nothing does.
		const Vec3 up{ 0.0f, 1.0f, 0.0f };
		const Vec3 east{ 1.0f, 0.0f, 0.0f };
		const auto burst = [&](float p_damage) {
			gp::TreeDamage tree(level.beech, *beech_data, core::level::LevelTransform{});
			for (int hit = 1; hit <= 40; ++hit) {
				const Vec3 at = vec::scale(up, 0.4f * float(hit % 10));
				if (std::optional<gp::TreeBreak> b = tree.impact(
							gp::TreeImpact{ at, east, gp::tree_damaging_bullet_magnitude(25.0f), p_damage, true })) {
					CHECK(b->node == 3);
					CHECK(vec::length(vec::sub(b->impulse, vec::scale(east, 150.0f))) < 1e-3f);
					return hit;
				}
			}
			return 0;
		};
		CHECK(burst(25.0f) == 4);
		CHECK(burst(18.4f) == 6);
		CHECK(burst(12.5f) == 9);
		CHECK(burst(0.99f) == 0);
		gp::TreeDamage bent(level.beech, *beech_data, core::level::LevelTransform{});
		for (int hit = 0; hit < 40; ++hit) {
			CHECK(!bent.impact(gp::TreeImpact{ up, east, gp::tree_bullet_magnitude(25.0f), std::nullopt, false }));
		}
		CHECK(bent.hit_points()[3] == 100);

		// SOURCE: notes R15-VG-break-vectors BV2 and BV3: an MBT shell (ShockwaveImpulse 2500) 5 m away breaks node 3
		// at once with 4000 along the centre-to-tree direction; later shells break nothing.
		gp::TreeDamage shelled(level.beech, *beech_data, core::level::LevelTransform{});
		const std::optional<gp::TreeImpact> shell =
				gp::tree_explosion_impact(Vec3{ -5.0f, 0.0f, 0.0f }, Vec3{}, 2500.0f);
		REQUIRE(shell);
		const std::optional<gp::TreeBreak> fell = shelled.impact(*shell);
		REQUIRE(fell);
		CHECK(fell->node == 3);
		CHECK(vec::length(vec::sub(fell->impulse, vec::scale(east, 4000.0f))) < 1e-2f);
		CHECK((shelled.nodes()[3] & gp::tree_node::kShortBase) == 0);
		CHECK((shelled.nodes()[3] & gp::tree_node::kKeepOwnMatrix) != 0);
		CHECK(!shelled.impact(*shell));
		CHECK(!shelled.impact(gp::TreeImpact{ up, east, 75.0f, 300.0f, true }));

		// SOURCE: notes R15-VG-break-vectors BV3: nodes 2..7 rigid, 3 kept and driven with K 0.85, W 0 on the stem from
		// 3 up and W, K x 0.85 on 3's descendants with children; 4..12 fall with 3, 13..20 stay on the stump.
		render::TreeSim sim(level.beech);
		sim.break_stem(3);
		for (uint32_t i = 2; i <= 7; ++i) {
			CHECK_MESSAGE(sim.rigid()[i] == 1, "node " << i);
		}
		CHECK(sim.stiffness()[3] == doctest::Approx(0.85f));
		for (const uint32_t i : { 4u, 5u, 6u, 7u }) {
			CHECK_MESSAGE(sim.wind()[i] == 0.0f, "node " << i);
			CHECK_MESSAGE(sim.stiffness()[i] == doctest::Approx(beech.stiffness[i] * 0.85f), "node " << i);
		}
		for (const uint32_t i : { 9u, 11u }) {
			CHECK_MESSAGE(sim.wind()[i] == doctest::Approx(beech.wind[i] * 0.85f), "node " << i);
		}
		CHECK(sim.wind()[8] == beech.wind[8]);
		const std::vector<uint32_t> &falling = beech.descendants[3];
		CHECK(std::set<uint32_t>(falling.begin(), falling.end()) == std::set<uint32_t>{ 4, 5, 6, 7, 8, 9, 10, 11, 12 });

		// SOURCE: notes R15-VG-split SV1 and SV2 (true rest positions for h, which the note allows).
		for (const float scale : { 1.0f, 0.6f }) {
			core::level::LevelTransform placed;
			placed.trans = Vec3{ 100.0f, 20.0f, -40.0f };
			placed.scale = scale;
			std::vector<uint8_t> nodes(beech.bones(), 0);
			nodes[3] = gp::tree_node::kKeepOwnMatrix | gp::tree_node::kPhysicsDriven;
			const gp::TreeBreakParts parts = gp::tree_break_parts(beech, *beech_data, placed, 3, nodes);
			CHECK(!parts.hinge);
			CHECK(parts.stump.half_extents.x == doctest::Approx(0.1f * scale));
			CHECK(parts.stump.half_extents.y == doctest::Approx(0.4990f * scale).epsilon(1e-3));
			CHECK(parts.stump.frame.trans.y == doctest::Approx(20.0f + scale * (-0.6484f + 0.4990f)).epsilon(1e-4));
			CHECK(!parts.stump.simulated);
			CHECK(parts.falling.half_extents.y == doctest::Approx(2.3725f * scale).epsilon(1e-3));
			CHECK(parts.falling.max_angular_velocity == doctest::Approx(4.0f / (2.3725f * scale)).epsilon(1e-3));
			CHECK(parts.falling.centre_of_mass.y == doctest::Approx(-0.4f * 2.3725f * scale).epsilon(1e-3));
			CHECK(parts.falling.mass == 400.0f);
			CHECK(parts.falling.linear_damping == doctest::Approx(0.05f));
			CHECK(parts.falling.angular_damping == doctest::Approx(0.65f));
			REQUIRE(parts.falling.spin);
			CHECK(vec::length(vec::sub(parts.falling.frame.up, Vec3{ 0.0f, 0.9975f, 0.0712f })) < 1e-3f);
			const core::Transform node = gp::tree_node_frame(parts, parts.falling.frame, placed);
			CHECK(vec::length(vec::sub(node.trans, beech.rest[3].trans)) < 1e-4f);
			CHECK(vec::length(vec::sub(node.up, beech.rest_frames[3].up)) < 1e-5f);
		}

		// SOURCE: notes R15-VG-split S1a and S1f: treelinden_l_01 (ConstraintStemB1) broken at node 3 hangs on a hinge:
		// no spin, angular damping 0.85, the centre of mass 0.7 h down, and no second break while it holds.
		REQUIRE(linden_data);
		REQUIRE(linden != nullptr);
		CHECK(linden_data->constraint_stem_b1);
		const gp::TreeBreakParts hinged = gp::tree_break_parts(
				*linden, *linden_data, core::level::LevelTransform{}, 3, std::vector<uint8_t>(linden->bones(), 0));
		CHECK(hinged.hinge);
		CHECK(!hinged.falling.spin);
		CHECK(hinged.falling.angular_damping == doctest::Approx(0.85f));
		CHECK(hinged.falling.centre_of_mass.y == doctest::Approx(-0.7f * hinged.falling.half_extents.y));
		gp::TreeDamage hanging(linden, *linden_data, core::level::LevelTransform{});
		CHECK(hanging.impact(*shell));
		CHECK(hanging.hinged());
		CHECK(!hanging.impact(*shell));

		// SOURCE: notes R15-VG-split S4 and SV4: treebeech_l_01 broken at 3 splits at its joint 7 into 3 to the tip of
		// bone 7 and 7 to the top, 200 each with spin and no centre-of-mass shift; the beech has no joint to split.
		REQUIRE(large_data);
		REQUIRE(large != nullptr);
		gp::TreeDamage big(large, *large_data, core::level::LevelTransform{});
		const std::optional<gp::TreeBreak> big_fell = big.impact(*shell);
		REQUIRE(big_fell);
		REQUIRE(big_fell->node == 3);
		CHECK(!big.hinged());
		const std::optional<uint32_t> joint = big.split_joint(3, large->rest[7].trans);
		REQUIRE(joint);
		CHECK(*joint == 7);
		CHECK(big.split_joint(3, large->rest[4].trans) == joint);
		CHECK(!big.split_joint(1, large->rest[7].trans));
		const gp::TreeSplitParts pieces =
				gp::tree_split_parts(*large, *large_data, core::level::LevelTransform{}, 3, 7, big.nodes());
		big.apply_split(3, 7);
		CHECK((big.nodes()[7] & gp::tree_node::kKeepOwnMatrix) != 0);
		CHECK(!big.split_joint(3, large->rest[7].trans));
		for (const gp::TreeBreakParts *piece : { &pieces.lower, &pieces.upper }) {
			CHECK(piece->falling.mass == 200.0f);
			CHECK(piece->falling.centre_of_mass == Vec3{});
			CHECK(piece->falling.spin);
			CHECK(piece->falling.angular_damping == doctest::Approx(0.65f));
			CHECK(piece->falling.simulated);
		}
		const auto top_of = [](const gp::TreePartBox &p_box) {
			return vec::add(p_box.frame.trans, vec::scale(p_box.frame.up, p_box.half_extents.y));
		};
		const float base_up = gp::kTreePartBase;
		const Vec3 &lower_up = large->rest_frames[3].up;
		CHECK(vec::dot(vec::sub(top_of(pieces.lower.falling), large->rest[large->tips[7]].trans), lower_up) ==
				doctest::Approx(2.0f * base_up * lower_up.y).epsilon(1e-3));
		const core::Transform joint_frame =
				gp::tree_node_frame(pieces.upper, pieces.upper.falling.frame, core::level::LevelTransform{});
		CHECK(vec::length(vec::sub(joint_frame.trans, large->rest[7].trans)) < 1e-4f);
		gp::TreeDamage beech_split(level.beech, *beech_data, core::level::LevelTransform{});
		REQUIRE(beech_split.impact(*shell));
		CHECK(!beech_split.split_joint(3, beech.rest[5].trans));
		std::printf("render.trees treebeech_l_01: split at joint %u; lower half length %.4f, upper %.4f; rip %s on the "
					"beech, %s on treebeech_l_01\n",
				*joint, double(pieces.lower.falling.half_extents.y), double(pieces.upper.falling.half_extents.y),
				beech_split.rip_allowed(3) ? "allowed" : "refused", big.rip_allowed(3) ? "allowed" : "refused");
		// SOURCE: notes R13-VG-nodes N6 checker: the beech's piece from 3 has 4 stem positions above it (4..7),
		// under 5.
		CHECK(beech_split.rip_allowed(3));

		// SOURCE: notes R13-VG-nodes N5 and R15-VG-split S6: only a tree with break parts uproots, once.
		gp::TreeDamage rooted(level.beech, *beech_data, core::level::LevelTransform{});
		CHECK(!rooted.uproot());
		REQUIRE(rooted.impact(*shell));
		CHECK(rooted.uproot());
		CHECK(rooted.uprooted());
		CHECK((rooted.nodes()[1] & gp::tree_node::kKeepOwnMatrix) != 0);
		CHECK(!rooted.uproot());
		render::TreeSim torn(level.beech);
		torn.break_stem(3);
		torn.uproot();
		CHECK((torn.states()[1] & render::kTreeNodeDetached) != 0);
		render::TreeSim split_sim(large);
		split_sim.break_stem(3);
		split_sim.split(3, 7);
		CHECK((split_sim.states()[7] & render::kTreeNodePhysics) != 0);
		CHECK(split_sim.rigid()[size_t(large->parents[7])] == 1);
		const core::SnapshotDiff diff = core::diff_snapshots(m.before, m.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	// SOURCE: notes R20-VG-trees S7, TV1 and TV2 and its checker: all 25 MP VegetationTreeEntityData partitions have
	// ShadowLODOffset 4 and no ShadowMesh; the beech LOD group is 20/40/70/110/170 m with ShadowDistance 80 m.
	TEST_CASE("render.trees: the 25 MP tree entities carry ShadowLODOffset 4 and no ShadowMesh, and beech shadow LODs "
			  "follow TV1 and TV2") {
		test::Mounted m;
		if (!test::open_or_skip(m)) {
			return;
		}
		core::Result<std::unique_ptr<core::EbxLibrary>> library =
				core::EbxLibrary::open(m.install, core::expand_superbundles(*m.install, "@all-mp"));
		REQUIRE(library.ok());
		const core::EbxLibrary::LoadReport load = (*library)->load_all();
		CHECK(load.failed == 0);
		size_t tree_types = 0, tree_entities = 0;
		for (const core::EbxLibrary::Entry &entry : (*library)->entries()) {
			if (entry.partition == nullptr) {
				continue;
			}
			const std::vector<core::EbxInstance> entities = entry.partition->instances_of("VegetationTreeEntityData");
			if (entities.empty()) {
				continue;
			}
			++tree_types;
			for (const core::EbxInstance &entity : entities) {
				++tree_entities;
				const std::optional<core::EbxValue> offset = entity.get("ShadowLODOffset");
				REQUIRE(offset.has_value());
				const std::optional<int32_t> value = offset->as_i32();
				REQUIRE(value.has_value());
				CHECK(*value == 4);
				const std::optional<core::EbxValue> shadow = entity.get("ShadowMesh");
				if (shadow) {
					const std::optional<core::EbxRef> ref = shadow->as_ref();
					CHECK((!ref || ref->is_null()));
				}
			}
		}
		CHECK(tree_types == 25);
		CHECK(tree_entities >= 25);
		const render::VegetationSystemSettings defaults;
		CHECK(defaults.shadow_mesh_enable);
		CHECK(defaults.use_shadow_lod_offset);
		CHECK(defaults.force_shadow_lod == -1);
		render::MeshLod beech;
		beech.distances = { 20.0f, 40.0f, 70.0f, 110.0f, 170.0f };
		beech.shadow_distance = 80.0f;
		beech.lods = 6;
		const render::MeshSettings mesh_settings;
		render::TreeShadowLodSettings tree;
		tree.shadow_lod_offset = 4;
		const float k70 = render::lod_fov_factor(70.0f * core::kDegToRadF);
		const float k55 = render::lod_fov_factor(55.0f * core::kDegToRadF);
		const auto pick = [&](float p_k, float p_centre, render::TreeLodViewKind p_view) {
			return render::tree_lod_pick(beech, nullptr, mesh_settings, tree, p_view,
					render::lod_metric(p_k, Vec3{}, Vec3{ 0.0f, 0.0f, p_centre }, 12.0f));
		};
		const render::TreeLodPick near_tree = pick(k70, 10.0f, render::TreeLodViewKind::Shadow);
		const render::TreeLodPick mid_tree = pick(k70, 50.0f, render::TreeLodViewKind::Shadow);
		const render::TreeLodPick far70 = pick(k70, 70.0f, render::TreeLodViewKind::Shadow);
		const render::TreeLodPick out70 = pick(k70, 100.0f, render::TreeLodViewKind::Shadow);
		const render::TreeLodPick out55 = pick(k55, 100.0f, render::TreeLodViewKind::Shadow);
		CHECK(near_tree.lod == 4);
		CHECK(mid_tree.lod == 5);
		CHECK(far70.lod == 5);
		CHECK(far70.drawn);
		CHECK_FALSE(out70.drawn);
		CHECK_FALSE(out55.drawn);
		CHECK(pick(k70, 100.0f, render::TreeLodViewKind::Main).lod == 4);
		CHECK(pick(k55, 100.0f, render::TreeLodViewKind::Main).lod == 3);
		CHECK(pick(k55, 70.0f, render::TreeLodViewKind::Main).lod == 2);
		render::TreeShadowLodSettings off = tree;
		off.use_shadow_lod_offset = false;
		CHECK(render::tree_lod_pick(beech, nullptr, mesh_settings, off, render::TreeLodViewKind::Shadow,
						  render::lod_metric(k70, Vec3{}, Vec3{ 0.0f, 0.0f, 10.0f }, 12.0f))
						.lod == 0);
		render::TreeShadowLodSettings force;
		force.force_shadow_lod = 1;
		CHECK(render::tree_lod_pick(beech, nullptr, mesh_settings, force, render::TreeLodViewKind::Shadow, 0.0f).lod == 1);
		force.force_shadow_lod = 9;
		CHECK(render::tree_lod_pick(beech, nullptr, mesh_settings, force, render::TreeLodViewKind::Shadow, 0.0f).lod == 5);
		std::printf("render.trees MP tree shadow LOD: %zu tree types, %zu entities with ShadowLODOffset 4 and no "
					"ShadowMesh; beech shadow LODs 4/5/5, main 4, cut at 100 m\n",
				tree_types, tree_entities);
		const core::SnapshotDiff diff = core::diff_snapshots(m.before, m.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}
}

TEST_SUITE("host-trees") {
	TEST_CASE("host.trees.replicate: a server's M416 burst and tank shell break MP_007 beeches as R15-VG-break-vectors "
			  "reads, the breaks and part poses reach a client, which tears the trunk on node 3 and follows the part") {
		namespace gp = core::gameplay;
		namespace sw = sim::weapons;
		test::Mounted m;
		if (!test::open_or_skip(m)) {
			return;
		}
		const BeechLevel level = load_mp007_trees(m);
		REQUIRE(level.beech != nullptr);
		auto trees = std::make_shared<const render::LevelTrees>(level.trees);
		std::vector<size_t> beeches;
		for (size_t t = 0; t < trees->trees.size() && beeches.size() < 2; ++t) {
			if (trees->rigs[trees->trees[t].rig] == level.beech) {
				beeches.push_back(t);
			}
		}
		REQUIRE(beeches.size() == 2);
		for (const size_t t : beeches) {
			const Vec3 &at = trees->trees[t].transform.trans;
			std::printf("host.trees.replicate: beech %zu (object %zu) at (%.2f %.2f %.2f) scale %.2f\n", t,
					trees->objects[t], double(at.x), double(at.y), double(at.z),
					double(trees->trees[t].transform.axis_scales().x));
		}
		std::vector<sim::StaticTriangle> floor;
		for (const size_t t : beeches) {
			const Vec3 &at = trees->trees[t].transform.trans;
			sim_world_test::add_floor(floor, at.x - 30.0f, at.z - 30.0f, at.x + 30.0f, at.z + 30.0f, at.y - 0.6f);
		}
		core::Result<std::shared_ptr<const sim::StaticWorldShapes>> shapes = sim::build_static_world(floor);
		REQUIRE(shapes.ok());
		host::ServerTrees server;
		REQUIRE(server.configure(trees, *shapes, 2).ok());
		REQUIRE(server.on());

		// SOURCE: notes R15-VG-break-vectors: the M416's 5.56 mm round (ImpactImpulse 25, 25 damage up to 8 m) and the
		// MBT shell's explosion (ShockwaveImpulse 2500, ShockwaveRadius 15 m).
		sw::WeaponTable table;
		table.defs.resize(2);
		sw::ProjectileSimDef &round = table.defs[0].projectile;
		round.kind = gp::ProjectileKind::Bullet;
		round.impact_impulse = 25.0f;
		round.start_damage = 25.0f;
		round.end_damage = 18.4f;
		round.falloff_start = 8.0f;
		round.falloff_end = 50.0f;
		sw::ProjectileSimDef &shell = table.defs[1].projectile;
		shell.kind = gp::ProjectileKind::Bullet;
		shell.impact_impulse = 5000.0f;
		shell.explosion.present = true;
		shell.explosion.shockwave_impulse = 2500.0f;
		shell.explosion.shockwave_radius = 15.0f;

		const size_t shot = beeches[0];
		const Vec3 trunk = vec::add(trees->trees[shot].transform.trans, Vec3{ 0.0f, 1.0f, 0.0f });
		sw::ProjectileStepOutput out;
		const sim::SurfaceTag terrain = sim::static_terrain_tag();
		for (int hit = 0; hit < 20; ++hit) {
			out.clear();
			sw::ImpactEvent ground;
			ground.kind = sw::ImpactKind::Static;
			ground.def = 0;
			ground.position = trees->trees[shot].transform.trans;
			ground.velocity = Vec3{ 0.0f, -900.0f, 0.0f };
			ground.material_value = terrain.material;
			ground.surface = terrain.surface;
			out.impacts.push_back(ground);
			server.take(out, table);
		}
		CHECK(server.breaks().empty());
		int broke_on = 0;
		for (int hit = 1; hit <= 6 && broke_on == 0; ++hit) {
			out.clear();
			sw::ImpactEvent i;
			i.kind = sw::ImpactKind::Static;
			i.def = 0;
			i.position = trunk;
			i.velocity = Vec3{ 900.0f, 0.0f, 0.0f };
			i.distance = 8.0f;
			i.material_value = 1;
			i.object = uint32_t(trees->objects[shot]);
			i.shot_index = uint32_t(hit);
			out.impacts.push_back(i);
			server.take(out, table);
			if (!server.breaks().empty()) {
				broke_on = hit;
			}
		}
		CHECK(broke_on == 4);
		REQUIRE(server.breaks().size() == 1);
		CHECK(server.breaks()[0].node == 3);
		CHECK(server.breaks()[0].object == trees->objects[shot]);
		CHECK(vec::length(vec::sub(server.breaks()[0].impulse, Vec3{ 150.0f, 0.0f, 0.0f })) < 1e-3f);

		const size_t shelled = beeches[1];
		out.clear();
		sw::DetonationEvent blast;
		blast.def = 1;
		blast.position = vec::add(trees->trees[shelled].transform.trans, Vec3{ -5.0f, 0.0f, 0.0f });
		out.detonations.push_back(blast);
		server.take(out, table);
		const bool both = server.breaks().size() == 2 ||
				(server.breaks().size() >= 2 && server.breaks()[1].object == trees->objects[shelled]);
		CHECK(both);
		REQUIRE(server.breaks().size() >= 2);
		const net::TreeBreakWire &fell = server.breaks()[1];
		CHECK(fell.node == 3);
		CHECK(vec::length(fell.impulse) == doctest::Approx(4000.0f).epsilon(1e-4));

		uint8_t own = 0;
		host::ClientEvents events(own);
		host::ClientMatch client(events, own);
		render::TreeForest forest(trees->rigs, trees->trees);
		godot_side::TreeBreaks breaks;
		breaks.reset(trees.get());
		const std::unique_ptr<host::PresentationFrame> frame = std::make_unique<host::PresentationFrame>();
		frame->valid = true;
		size_t reliable = 0;
		Vec3 stump_up{};
		const Vec3 camera = trees->trees[shot].transform.trans;
		for (sim::Tick tick = 1; tick <= 600; ++tick) {
			server.step(tick);
			for (host::TreeMessage &msg : server.messages(1, tick)) {
				reliable += msg.reliable ? 1 : 0;
				const std::optional<net::MessageType> type = net::peek_type(msg.bytes);
				REQUIRE(type == net::MessageType::TreeStates);
				net::NetSim::Datagram d;
				d.bytes = std::move(msg.bytes);
				CHECK(client.datagram(*type, d));
			}
			client.publish(*frame, false, 0);
			breaks.take(*frame, forest);
			breaks.blend(1.0f / 60.0f, forest);
			forest.frame(1.0f / 60.0f, camera, render::tree_wind({}, std::nullopt));
			if (tick == 500 && forest.sim(shot) != nullptr) {
				stump_up = forest.sim(shot)->frames()[2].up;
			}
		}
		CHECK(reliable >= 1);
		CHECK(breaks.stats().breaks == server.breaks().size());
		CHECK(breaks.stats().poses > 0);
		CHECK(breaks.stats().unknown == 0);
		const std::optional<sim::TreePartPose> settled = server.part_pose(0);
		REQUIRE(settled);
		const core::Transform server_pose =
				core::Transform::from_rotation_translation(settled->rotation, settled->position);
		const std::optional<core::Transform> client_pose = breaks.pose(uint32_t(trees->objects[shot]), 3);
		REQUIRE(client_pose);
		std::printf(
				"host.trees.replicate: broke on hit %d; part settled %d at (%.2f %.2f %.2f), up y %.3f; client part "
				"at (%.2f %.2f %.2f); %zu reliable messages, %llu poses taken\n",
				broke_on, int(settled->settled), double(settled->position.x), double(settled->position.y),
				double(settled->position.z), double(server_pose.up.y), double(client_pose->trans.x),
				double(client_pose->trans.y), double(client_pose->trans.z), reliable,
				(unsigned long long)breaks.stats().poses);
		CHECK(settled->settled);
		CHECK(server_pose.up.y < 0.5f);
		CHECK(vec::length(vec::sub(client_pose->trans, server_pose.trans)) < 1e-3f);
		const render::TreeSim *sim = forest.sim(shot);
		REQUIRE(sim != nullptr);
		CHECK((sim->states()[3] & render::kTreeNodePhysics) != 0);
		CHECK((sim->states()[3] & render::kTreeNodeFrozen) != 0);
		CHECK(sim->frames()[3].up.y < 0.5f);
		// SOURCE: notes R15-VG-split S7: the stump below the break is rigid and no longer sways in the wind.
		CHECK(vec::length(vec::sub(sim->frames()[2].up, stump_up)) < 1e-5f);
		const core::SnapshotDiff diff = core::diff_snapshots(m.before, m.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}
	TEST_CASE("host.trees.replicate: a vehicle pushed into treebeech_l_01's fallen piece splits it at node 7 into two "
			  "pieces, a hit on its stump uproots it, and a client takes the split and the uproot") {
		namespace gp = core::gameplay;
		namespace sw = sim::weapons;
		test::Mounted m;
		if (!test::open_or_skip(m)) {
			return;
		}
		const BeechLevel level = load_mp007_trees(m);
		auto trees = std::make_shared<const render::LevelTrees>(level.trees);
		std::optional<size_t> large;
		for (size_t t = 0; t < trees->trees.size() && !large; ++t) {
			const core::level::PlacedObject &o = level.world->objects[trees->objects[t]];
			const std::string name =
					core::to_lower_ascii(level.loaded->db().name_of(o.entity.partition().guid()).value_or(""));
			if (name.substr(name.rfind('/') + 1) == "treebeech_l_01") {
				large = t;
			}
		}
		REQUIRE(large);
		const Vec3 at = trees->trees[*large].transform.trans;
		std::vector<sim::StaticTriangle> floor;
		sim_world_test::add_floor(floor, at.x - 60.0f, at.z - 60.0f, at.x + 60.0f, at.z + 60.0f, at.y - 0.6f);
		core::Result<std::shared_ptr<const sim::StaticWorldShapes>> shapes = sim::build_static_world(floor);
		REQUIRE(shapes.ok());
		host::ServerTrees server;
		REQUIRE(server.configure(trees, *shapes, 2).ok());

		// SOURCE: notes R15-VG-break-vectors BV2: the MBT shell's explosion (ShockwaveImpulse 2500) breaks node 3.
		sw::WeaponTable table;
		table.defs.resize(1);
		sw::ProjectileSimDef &shell = table.defs[0].projectile;
		shell.kind = gp::ProjectileKind::Bullet;
		shell.explosion.present = true;
		shell.explosion.shockwave_impulse = 2500.0f;
		shell.explosion.shockwave_radius = 15.0f;
		sw::ProjectileStepOutput out;
		sw::DetonationEvent blast;
		blast.def = 0;
		blast.position = vec::add(at, Vec3{ -5.0f, 0.0f, 0.0f });
		out.detonations.push_back(blast);
		server.take(out, table);
		const uint32_t object = uint32_t(trees->objects[*large]);
		const auto of_large = [&] {
			std::vector<net::TreeBreakWire> mine;
			for (const net::TreeBreakWire &w : server.breaks()) {
				if (w.object == object) {
					mine.push_back(w);
				}
			}
			return mine;
		};
		REQUIRE(of_large().size() == 1);
		REQUIRE(of_large()[0].node == 3);
		sim::Tick tick = 0;
		while (tick < 600) {
			server.step(++tick);
		}
		const std::optional<sim::TreePartPose> lying = server.node_pose(*large, 3);
		REQUIRE(lying);
		const core::Transform piece = core::Transform::from_rotation_translation(lying->rotation, lying->position);
		const TreeRig &rig = *trees->rigs[trees->trees[*large].rig];
		// WHY: the vehicle is aimed at the piece where joint 7 lies, carried from its rest place by the piece's pose.
		const gp::TreeBreakParts shape = gp::tree_break_parts(rig, *trees->breaks[trees->trees[*large].rig],
				trees->trees[*large].transform, 3, server.damage(*large)->nodes());
		const core::Transform moved = piece.then_inner(shape.falling.frame.inverse());
		const Vec3 joint = moved.transform_point(trees->trees[*large].transform.transform_point(rig.rest[7].trans));
		const std::shared_ptr<const sim::VehicleModel> jeep = sim_world_test::box_model(1.0f, 1.5f, 2.5f);
		host::TreeMover mover{ 0, jeep, {} };
		mover.pose.origin = Vec3{ joint.x, at.y - 0.55f, joint.z - 8.0f };
		mover.pose.linear_velocity = Vec3{ 0.0f, 0.0f, 6.0f };
		// WHY: a heavy mover, so the hit passes M 3 whatever the type's CollisionImpactMultiplier.
		mover.pose.mass = 60000.0f;
		for (int k = 0; k < 180 && of_large().size() == 1; ++k) {
			server.move(std::span<const host::TreeMover>(&mover, 1));
			server.step(++tick);
			mover.pose.origin.z += 6.0f / 60.0f;
		}
		std::printf(
				"host.trees.replicate: treebeech_l_01 %zu: piece at (%.2f %.2f %.2f), joint 7 at (%.2f %.2f %.2f); %zu "
				"breaks, %llu part contacts, %llu splits\n",
				*large, double(lying->position.x), double(lying->position.y), double(lying->position.z),
				double(joint.x), double(joint.y), double(joint.z), of_large().size(),
				(unsigned long long)server.stats().part_collisions, (unsigned long long)server.stats().splits);
		server.move({});
		REQUIRE(of_large().size() == 2);
		const net::TreeBreakWire split = of_large()[1];
		CHECK(split.kind == net::TreeBreakKind::Split);
		CHECK(split.node == 3);
		CHECK(split.joint == 7);
		CHECK(server.node_pose(*large, 3));
		CHECK(server.node_pose(*large, 7));
		// SOURCE: notes R13-VG-nodes N5 and R15-VG-split S6: a body meeting the stump, the root part, uproots the tree.
		sim::VehicleObjectContact root;
		root.box = uint32_t(*large);
		root.point = vec::add(at, Vec3{ 0.0f, 0.3f, 0.0f });
		root.velocity = Vec3{ 0.0f, 0.0f, 3.0f };
		root.mass = 60000.0f;
		REQUIRE(server.stump(*large));
		CHECK(server.passes(root));
		server.collide(std::span<const sim::VehicleObjectContact>(&root, 1));
		CHECK(!server.stump(*large));
		REQUIRE(of_large().size() == 3);
		CHECK(of_large()[2].kind == net::TreeBreakKind::Uproot);

		uint8_t own = 0;
		host::ClientEvents events(own);
		host::ClientMatch client(events, own);
		render::TreeForest forest(trees->rigs, trees->trees);
		godot_side::TreeBreaks breaks;
		breaks.reset(trees.get());
		const std::unique_ptr<host::PresentationFrame> frame = std::make_unique<host::PresentationFrame>();
		frame->valid = true;
		for (int k = 0; k < 120; ++k) {
			server.step(++tick);
			for (host::TreeMessage &msg : server.messages(1, tick)) {
				net::NetSim::Datagram d;
				d.bytes = std::move(msg.bytes);
				CHECK(client.datagram(net::MessageType::TreeStates, d));
			}
			client.publish(*frame, false, 0);
			breaks.take(*frame, forest);
			breaks.blend(1.0f / 60.0f, forest);
			forest.frame(1.0f / 60.0f, at, render::tree_wind({}, std::nullopt));
		}
		CHECK(breaks.stats().splits == 1);
		CHECK(breaks.stats().uproots == 1);
		CHECK(breaks.stats().unknown == 0);
		std::printf(
				"host.trees.replicate: the client took %llu breaks, %llu splits, %llu rips, %llu poses, %llu unknown\n",
				(unsigned long long)breaks.stats().breaks, (unsigned long long)breaks.stats().splits,
				(unsigned long long)breaks.stats().rips, (unsigned long long)breaks.stats().poses,
				(unsigned long long)breaks.stats().unknown);
		CHECK(breaks.pose(uint32_t(trees->objects[*large]), 3));
		CHECK(breaks.pose(uint32_t(trees->objects[*large]), 7));
		const render::TreeSim *sim = forest.sim(*large);
		REQUIRE(sim != nullptr);
		CHECK((sim->states()[7] & render::kTreeNodePhysics) != 0);
		CHECK((sim->states()[1] & render::kTreeNodeDetached) != 0);
		const core::SnapshotDiff diff = core::diff_snapshots(m.before, m.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	// SOURCE: notes R17-VG-hinge H1 to H3 and R18-VG-treerem H1/H2 with their checkers: a treelinden_l_01 broken at
	// node 3 (ConstraintStemB1, below node 4) holds its falling box on a ball socket at (0, -h - 0.15 s, 0).
	TEST_CASE("host.trees.replicate: a treelinden_l_01 broken at node 3 swings about R17-VG-hinge's ball socket, its "
			  "twist held to 0.1 rad, takes no second stem break and lets go when uprooted") {
		namespace gp = core::gameplay;
		test::Mounted m;
		if (!test::open_or_skip(m)) {
			return;
		}
		const BeechLevel level = load_mp007_trees(m);
		auto trees = std::make_shared<const render::LevelTrees>(level.trees);
		std::optional<size_t> linden;
		for (size_t t = 0; t < trees->trees.size() && !linden; ++t) {
			const core::level::PlacedObject &o = level.world->objects[trees->objects[t]];
			const std::string name =
					core::to_lower_ascii(level.loaded->db().name_of(o.entity.partition().guid()).value_or(""));
			if (name.substr(name.rfind('/') + 1) == "treelinden_l_01") {
				linden = t;
			}
		}
		REQUIRE(linden);
		const gp::TreePlacement &placed = trees->trees[*linden];
		const TreeRig &rig = *trees->rigs[placed.rig];
		const gp::TreeBreakData &data = *trees->breaks[placed.rig];
		REQUIRE(data.constraint_stem_b1);
		const Vec3 at = placed.transform.trans;
		std::vector<sim::StaticTriangle> floor;
		sim_world_test::add_floor(floor, at.x - 60.0f, at.z - 60.0f, at.x + 60.0f, at.z + 60.0f, at.y - 0.6f);
		core::Result<std::shared_ptr<const sim::StaticWorldShapes>> shapes = sim::build_static_world(floor);
		REQUIRE(shapes.ok());
		host::ServerTrees server;
		REQUIRE(server.configure(trees, *shapes, 1).ok());
		// WHY: the hit lies 0.4 of the way from node 3 to node 6, nearer node 3, the short-base node it breaks.
		const Vec3 high = placed.transform.transform_point(
				vec::add(rig.rest[3].trans, vec::scale(vec::sub(rig.rest[6].trans, rig.rest[3].trans), 0.4f)));
		const std::optional<gp::TreeBreak> broke =
				server.hit(*linden, gp::TreeImpact{ high, Vec3{ 1.0f, 0.0f, 0.0f }, 10.0f, 10000.0f, true });
		REQUIRE(broke);
		REQUIRE(broke->node == 3);
		const gp::TreeBreakParts parts =
				gp::tree_break_parts(rig, data, placed.transform, 3, server.damage(*linden)->nodes());
		REQUIRE(parts.hinge);
		const float s = placed.transform.axis_scales().x;
		const Vec3 local{ 0.0f, -parts.falling.half_extents.y - gp::kTreeHingePartBase * s, 0.0f };
		const Vec3 pivot = parts.falling.frame.transform_point(local);
		const std::optional<sim::TreePartPose> first = server.node_pose(*linden, 3);
		REQUIRE(first);
		const std::array<float, 4> q0 = first->rotation;
		host::ClientEvents events(0);
		host::ClientMatch match(events, 0);
		render::TreeForest client_forest(trees->rigs, trees->trees);
		godot_side::TreeBreaks client_breaks;
		client_breaks.reset(trees.get());
		const std::unique_ptr<host::PresentationFrame> frame = std::make_unique<host::PresentationFrame>();
		frame->valid = true;
		float peak = 0.0f, drift = 0.0f, twist = 0.0f, tilt = 0.0f, snap_error = -1.0f;
		int settled_at = -1;
		for (sim::Tick tick = 1; tick <= 600; ++tick) {
			server.step(tick);
			for (host::TreeMessage &msg : server.messages(0, tick)) {
				net::NetSim::Datagram d;
				d.bytes = std::move(msg.bytes);
				CHECK(match.datagram(net::MessageType::TreeStates, d));
			}
			match.publish(*frame, false, 0);
			client_breaks.take(*frame, client_forest);
			client_breaks.blend(1.0f / 60.0f, client_forest);
			client_forest.frame(1.0f / 60.0f, at, render::tree_wind({}, std::nullopt));
			const std::optional<sim::TreePartPose> p = server.node_pose(*linden, 3);
			REQUIRE(p);
			const core::Transform pose = core::Transform::from_rotation_translation(p->rotation, p->position);
			const float off = vec::length(vec::sub(pose.transform_point(local), pivot));
			peak = std::max(peak, off);
			drift = tick > 540 ? std::max(drift, off) : drift;
			const std::array<float, 4> &q = p->rotation;
			const float ry = q[3] * -q0[1] + q[1] * q0[3] + q[2] * -q0[0] - q[0] * -q0[2];
			const float rw = q[3] * q0[3] + q[0] * q0[0] + q[1] * q0[1] + q[2] * q0[2];
			float angle = 2.0f * std::atan2(ry, rw);
			angle = angle > 3.14159265f ? angle - 6.2831853f : angle < -3.14159265f ? angle + 6.2831853f : angle;
			twist = std::max(twist, std::fabs(angle));
			tilt = std::acos(std::clamp(vec::normalize(pose.up).y, -1.0f, 1.0f)) / core::kDegToRadF;
			if (p->settled && settled_at < 0) {
				settled_at = int(tick);
				const std::optional<core::Transform> client_pose =
						client_breaks.pose(uint32_t(trees->objects[*linden]), 3);
				REQUIRE(client_pose);
				snap_error = vec::length(vec::sub(client_pose->trans, pose.trans));
			}
		}
		const std::optional<sim::TreePartPose> rest = server.node_pose(*linden, 3);
		REQUIRE(rest);
		const std::optional<core::Transform> client_rest = client_breaks.pose(uint32_t(trees->objects[*linden]), 3);
		REQUIRE(client_rest);
		std::printf("host.trees.replicate: treelinden_l_01 %zu (scale %.2f) broken at node 3, box half length %.2f: "
					"the pivot moved at most %.3f m, %.4f m in the last 2 s, the twist reached %.3f rad, the piece "
					"tilts %.0f degrees, settled at tick %d, the client snapped %.4f m from it in %llu poses\n",
				*linden, double(s), double(parts.falling.half_extents.y), double(peak), double(drift), double(twist),
				double(tilt), settled_at, double(snap_error), (unsigned long long)client_breaks.stats().poses);
		CHECK(peak < 0.1f);
		CHECK(drift < 0.01f);
		CHECK(twist <= 0.11f);
		CHECK(tilt > 30.0f);
		CHECK(settled_at > 0);
		CHECK(rest->settled);
		CHECK(snap_error >= 0.0f);
		CHECK(snap_error < 1e-4f);
		CHECK(client_breaks.stats().poses <= uint64_t(settled_at + 2));
		CHECK(vec::length(vec::sub(client_rest->trans, core::Transform::from_rotation_translation(rest->rotation,
				rest->position).trans)) < 1e-4f);
		CHECK_FALSE(server.hit(*linden, gp::TreeImpact{ high, Vec3{ 1.0f, 0.0f, 0.0f }, 10.0f, 10000.0f, true }));
		// SOURCE: notes R17-VG-hinge H6 and its checker: uprooting releases the hinge.
		CHECK(server.hinged(*linden));
		sim::VehicleObjectContact root;
		root.box = uint32_t(*linden);
		root.point = vec::add(at, Vec3{ 0.0f, 0.3f, 0.0f });
		root.velocity = Vec3{ 0.0f, 0.0f, 3.0f };
		root.mass = 60000.0f;
		REQUIRE(server.stump(*linden));
		server.collide(std::span<const sim::VehicleObjectContact>(&root, 1));
		CHECK(!server.stump(*linden));
		CHECK(!server.hinged(*linden));
		const core::SnapshotDiff diff = core::diff_snapshots(m.before, m.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	// SOURCE: notes R17-VG-effects data table and E5 to E8, R17-VG-reset R3 and R4, all checker-confirmed.
	TEST_CASE(
			"host.trees.replicate: R17-VG-effects on a client: a live linden break spawns TreeFallEffect at node 3, a "
			"joiner's replay of it none; treebeech_l_01's split, collision rip and uproot spawn StemRipEffect, its "
			"lifetime rip none, a replayed split its StemRipEffect; a later tree epoch stands the trees whole") {
		namespace gp = core::gameplay;
		test::Mounted m;
		if (!test::open_or_skip(m)) {
			return;
		}
		const BeechLevel level = load_mp007_trees(m);
		auto trees = std::make_shared<const render::LevelTrees>(level.trees);
		REQUIRE(trees->effects.size() == trees->rigs.size());
		const auto type_of = [&](size_t p_tree) {
			const core::level::PlacedObject &o = level.world->objects[trees->objects[p_tree]];
			const std::string name =
					core::to_lower_ascii(level.loaded->db().name_of(o.entity.partition().guid()).value_or(""));
			return name.substr(name.rfind('/') + 1);
		};
		std::optional<size_t> linden, large, small;
		for (size_t t = 0; t < trees->trees.size(); ++t) {
			const std::string type = type_of(t);
			linden = !linden && type == "treelinden_l_01" ? std::optional<size_t>(t) : linden;
			large = !large && type == "treebeech_l_01" ? std::optional<size_t>(t) : large;
			small = !small && type == "treebeech_m_02_cluster" ? std::optional<size_t>(t) : small;
		}
		REQUIRE(linden);
		REQUIRE(large);
		REQUIRE(small);
		for (const size_t t : { *linden, *large, *small }) {
			const Vec3 &p = trees->trees[t].transform.trans;
			std::printf("host.trees.replicate: %s %zu at (%.2f %.2f %.2f)\n", type_of(t).c_str(), t, double(p.x),
					double(p.y), double(p.z));
		}
		const auto ends = [](const std::string &p_name, std::string_view p_tail) {
			const std::string lower = core::to_lower_ascii(p_name);
			return lower.size() >= p_tail.size() &&
					lower.compare(lower.size() - p_tail.size(), p_tail.size(), p_tail) == 0;
		};
		const gp::TreeEffects &linden_fx = trees->effects[trees->trees[*linden].rig];
		const gp::TreeEffects &large_fx = trees->effects[trees->trees[*large].rig];
		const gp::TreeEffects &small_fx = trees->effects[trees->trees[*small].rig];
		CHECK(ends(linden_fx.tree_fall, "fx_tree_generic_treefall_m"));
		CHECK(ends(linden_fx.stem_rip, "fx_tree_generic_trunkdestruction"));
		CHECK(ends(linden_fx.ground_impact, "fx_tree_generic_groundimpact_l"));
		CHECK(ends(linden_fx.collision, "fx_tree_collisionsplash_treeaspen_l_01"));
		CHECK(linden_fx.collision == linden_fx.splash_near);
		CHECK(linden_fx.bullet_impact.empty());
		CHECK(linden_fx.local_wind.empty());
		CHECK(linden_fx.splash_distant.empty());
		CHECK(ends(large_fx.stem_rip, "fx_tree_generic_trunkdestruction_l"));
		CHECK(ends(large_fx.tree_fall, "fx_tree_generic_treefall_l"));
		CHECK(small_fx.stem_rip.empty());
		CHECK(small_fx.tree_fall.empty());
		CHECK(ends(small_fx.collision, "fx_tree_collisionsplash_treebeech_m_02_cluster"));

		const Vec3 at = trees->trees[*linden].transform.trans;
		std::vector<sim::StaticTriangle> floor;
		sim_world_test::add_floor(floor, at.x - 60.0f, at.z - 60.0f, at.x + 60.0f, at.z + 60.0f, at.y - 0.6f);
		core::Result<std::shared_ptr<const sim::StaticWorldShapes>> shapes = sim::build_static_world(floor);
		REQUIRE(shapes.ok());
		host::ServerTrees server;
		REQUIRE(server.configure(trees, *shapes, 2).ok());
		struct Client {
			host::ClientEvents events{ 0 };
			host::ClientMatch match{ events, 0 };
			std::unique_ptr<render::TreeForest> forest;
			godot_side::TreeBreaks breaks;
			std::unique_ptr<host::PresentationFrame> frame = std::make_unique<host::PresentationFrame>();
		};
		const auto client = [&] {
			auto c = std::make_unique<Client>();
			c->forest = std::make_unique<render::TreeForest>(trees->rigs, trees->trees);
			c->breaks.reset(trees.get());
			c->frame->valid = true;
			return c;
		};
		const auto take = [&](Client &r_c, std::vector<uint8_t> p_bytes) {
			net::NetSim::Datagram d;
			d.bytes = std::move(p_bytes);
			CHECK(r_c.match.datagram(net::MessageType::TreeStates, d));
			r_c.match.publish(*r_c.frame, false, 0);
			r_c.breaks.take(*r_c.frame, *r_c.forest);
		};
		const std::unique_ptr<Client> early = client();
		const std::unique_ptr<Client> joiner = client();
		sim::Tick tick = 0;
		const auto serve = [&](Client &r_c, size_t p_slot) {
			for (host::TreeMessage &msg : server.messages(p_slot, tick)) {
				take(r_c, std::move(msg.bytes));
			}
		};
		server.step(++tick);
		serve(*early, 0);
		// WHY: the early client's linden is set up and stepping, so its effect frame comes from the live simulation.
		for (int k = 0; k < 10; ++k) {
			early->forest->frame(1.0f / 60.0f, at, render::tree_wind({}, std::nullopt));
		}
		REQUIRE(early->forest->sim(*linden) != nullptr);
		const TreeRig &linden_rig = *trees->rigs[trees->trees[*linden].rig];
		const Vec3 high = trees->trees[*linden].transform.transform_point(vec::add(linden_rig.rest[3].trans,
				vec::scale(vec::sub(linden_rig.rest[6].trans, linden_rig.rest[3].trans), 0.4f)));
		REQUIRE(server.hit(*linden, gp::TreeImpact{ high, Vec3{ 1.0f, 0.0f, 0.0f }, 10.0f, 10000.0f, true }));
		server.step(++tick);
		serve(*early, 0);
		serve(*joiner, 1);
		const Vec3 node3 = trees->trees[*linden].transform.transform_point(linden_rig.rest_frames[3].trans);
		REQUIRE(early->breaks.effects().size() == 1);
		CHECK(early->breaks.effects()[0].blueprint == linden_fx.tree_fall);
		CHECK(early->breaks.effects()[0].tree == *linden);
		const float off = vec::length(vec::sub(early->breaks.effects()[0].transform.trans, node3));
		std::printf("host.trees.replicate: the live linden's TreeFallEffect lies %.3f m from node 3's rest place\n",
				double(off));
		CHECK(off < 0.3f);
		CHECK(joiner->breaks.stats().breaks == 1);
		CHECK(joiner->breaks.effects().empty());

		const uint32_t large_object = uint32_t(trees->objects[*large]);
		const uint32_t small_object = uint32_t(trees->objects[*small]);
		const Vec3 zero{};
		const auto states = [&](uint32_t p_first, std::vector<net::TreeBreakWire> p_breaks, bool p_initial) {
			net::TreeStates s;
			s.server_tick = 1;
			s.first_break = p_first;
			s.initial = p_initial;
			s.breaks = std::move(p_breaks);
			return net::encode_tree_states(s);
		};
		const net::TreeBreakWire large_break{ large_object, 3, net::TreeBreakKind::Break, zero, zero };
		net::TreeBreakWire split{ large_object, 3, net::TreeBreakKind::Split, zero, zero, 7 };
		net::TreeBreakWire torn{ large_object, 7, net::TreeBreakKind::Rip, zero, zero };
		torn.collision = true;
		const net::TreeBreakWire aged{ large_object, 3, net::TreeBreakKind::Rip, zero, zero };
		const net::TreeBreakWire uproot{ large_object, 1, net::TreeBreakKind::Uproot, zero, zero };
		const net::TreeBreakWire small_break{ small_object, 3, net::TreeBreakKind::Break, zero, zero };
		const std::unique_ptr<Client> crafted = client();
		take(*crafted, states(0, { large_break, small_break }, false));
		take(*crafted, states(2, { split }, false));
		take(*crafted, states(3, { torn }, false));
		take(*crafted, states(4, { aged }, false));
		take(*crafted, states(5, { uproot }, false));
		const render::LevelTrees &l = *trees;
		const auto frame_of = [&](size_t p_tree, uint32_t p_node) {
			return l.trees[p_tree].transform.transform_point(l.rigs[l.trees[p_tree].rig]->rest_frames[p_node].trans);
		};
		const std::span<const godot_side::TreeEffect> fx = crafted->breaks.effects();
		REQUIRE(fx.size() == 4);
		CHECK(fx[0].blueprint == large_fx.tree_fall);
		CHECK(vec::length(vec::sub(fx[0].transform.trans, frame_of(*large, 3))) < 1e-3f);
		CHECK(fx[1].blueprint == large_fx.stem_rip);
		CHECK(vec::length(vec::sub(fx[1].transform.trans, frame_of(*large, 7))) < 1e-3f);
		CHECK(fx[2].blueprint == large_fx.stem_rip);
		CHECK(vec::length(vec::sub(fx[2].transform.trans, frame_of(*large, 7))) < 1e-3f);
		CHECK(fx[3].blueprint == large_fx.stem_rip);
		CHECK(vec::length(vec::sub(fx[3].transform.trans, frame_of(*large, 1))) < 1e-3f);
		CHECK(crafted->breaks.stats().breaks == 2);
		CHECK(crafted->breaks.stats().unknown == 0);

		const std::unique_ptr<Client> late = client();
		take(*late, states(0, { large_break, split, aged }, true));
		REQUIRE(late->breaks.effects().size() == 1);
		CHECK(late->breaks.effects()[0].blueprint == large_fx.stem_rip);
		CHECK(late->breaks.stats().rips == 1);

		// SOURCE: notes R17-VG-effects E1 and R17-VG-impact I1: a contact above 0.1 m/s on a tree with no live parts
		// spawns its CollisionEffect; a slower one, or one on a tree with parts, none.
		const size_t before = crafted->breaks.effects().size();
		const host::PresentedTreeContact rammed{ uint32_t(trees->objects[*linden]), at, Vec3{ 8.0f, 0.0f, 0.0f },
			2000.0f };
		host::PresentedTreeContact slow = rammed;
		slow.velocity = Vec3{ 0.05f, 0.0f, 0.0f };
		host::PresentedTreeContact broken = rammed;
		broken.object = small_object;
		crafted->frame->tree_contacts[0] = rammed;
		crafted->frame->tree_contacts[1] = slow;
		crafted->frame->tree_contacts[2] = broken;
		crafted->frame->tree_contact_total = 3;
		crafted->breaks.take(*crafted->frame, *crafted->forest);
		REQUIRE(crafted->breaks.effects().size() == before + 1);
		CHECK(crafted->breaks.effects().back().blueprint == linden_fx.collision);
		CHECK(vec::length(vec::sub(crafted->breaks.effects().back().transform.trans, at)) < 1e-4f);
		CHECK(crafted->breaks.stats().collisions == 2);

		host::ClientTreeCollision collision;
		collision.configure(trees, shapes->get());
		collision.apply(crafted->match.tree_breaks(), crafted->match.tree_epoch());
		CHECK(collision.stumps() == 1);
		net::TreeStates next;
		next.epoch = 1;
		next.initial = true;
		take(*crafted, net::encode_tree_states(next));
		CHECK(crafted->match.tree_breaks().empty());
		CHECK(crafted->breaks.stats().restores == 1);
		CHECK(crafted->breaks.parts() == 0);
		collision.apply(crafted->match.tree_breaks(), crafted->match.tree_epoch());
		CHECK(collision.stumps() == 0);
		CHECK(collision.drops()->snapshot()->empty());

		server.restart();
		CHECK(!server.stump(*linden));
		CHECK(server.breaks().empty());
		CHECK(server.drops()->snapshot()->empty());
		server.step(++tick);
		serve(*early, 0);
		CHECK(early->match.tree_epoch() == 1);
		CHECK(early->breaks.stats().restores == 1);
		CHECK(early->breaks.parts() == 0);
		REQUIRE(server.hit(*linden, gp::TreeImpact{ high, Vec3{ 1.0f, 0.0f, 0.0f }, 10.0f, 10000.0f, true }));
		CHECK(server.stump(*linden));
		const core::SnapshotDiff diff = core::diff_snapshots(m.before, m.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}
}
