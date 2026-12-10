#include <doctest/doctest.h>

#include "bf3/core/level/census.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/world.h"
#include "bf3/render/level_scene.h"
#include "bf3/render/look_environment.h"
#include "bf3/render/view_cull.h"
#include "test_support.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>

using namespace bf3::core;
using namespace bf3::render;

namespace {

constexpr std::string_view kShadowMesh = "levels/mp_subway/objects/subway/tunnel/shadowmesh_mesh";
constexpr std::string_view kPixelOccluder = "objects/pixeloccluder_01/pixeloccluder_01_mesh";
constexpr std::string_view kBazaarOccluderWall = "levels/mp_001/props/mp001_occluderwall/mp001_occluderwall_01_mesh";
constexpr std::string_view kQuakeOccluderWall = "levels/xp4_earthquake/objects/occluderwall_01_mesh";

struct LevelCase {
	std::unique_ptr<level::LoadedLevel> level;
	std::unique_ptr<level::World> world;
	level::MeshCensus census;
};

void load_case(bf3::test::Mounted &r_m, const char *p_level, const char *p_mode, LevelCase &r_out) {
	Result<std::unique_ptr<level::LoadedLevel>> loaded = level::load_level(r_m.install, p_level, p_mode);
	REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
	r_out.level = std::move(*loaded);
	Result<std::unique_ptr<level::World>> world = level::World::traverse(*r_out.level);
	REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error().message));
	r_out.world = std::move(*world);
	Result<level::MeshCensus> census = level::mesh_census(*r_out.level, *r_out.world);
	REQUIRE_MESSAGE(census.ok(), (census.ok() ? std::string() : census.error().message));
	r_out.census = std::move(*census);
}

LevelScenePlan plan_case(const LevelCase &p_case, SceneLook p_look) {
	ScenePlanOptions options;
	options.look = p_look;
	Result<LevelScenePlan> plan = plan_level_scene(*p_case.level, *p_case.world, p_case.census, options);
	REQUIRE_MESSAGE(plan.ok(), (plan.ok() ? std::string() : plan.error().message));
	return std::move(*plan);
}

size_t placed(const level::MeshCensus &p_census, std::string_view p_name) {
	size_t n = 0;
	for (const level::SceneMesh &m : p_census.meshes) {
		n += m.name == p_name ? m.placements : 0;
	}
	return n;
}

size_t kept(const level::MeshCensus &p_census, std::string_view p_name) {
	size_t n = 0;
	for (const level::SceneMesh &m : p_census.meshes) {
		n += m.name == p_name && m.kept ? m.placements : 0;
	}
	return n;
}

size_t drawn_instances(const LevelScenePlan &p_plan, const level::MeshCensus &p_census, std::string_view p_name) {
	size_t n = 0;
	for (const SceneInstancePlan &inst : p_plan.instances) {
		if (inst.mesh >= p_plan.meshes.size()) {
			continue;
		}
		const SceneMeshPlan &mesh = p_plan.meshes[inst.mesh];
		bool drawn = false;
		for (const uint32_t material : mesh.surface_materials) {
			drawn = drawn || material != kSceneUndrawnMaterial;
		}
		n += drawn && p_census.meshes[mesh.census_mesh].name == p_name ? 1 : 0;
	}
	return n;
}

const LookMaterial *first_look(
		const LevelScenePlan &p_plan, const level::MeshCensus &p_census, std::string_view p_name) {
	for (const SceneMeshPlan &mesh : p_plan.meshes) {
		if (p_census.meshes[mesh.census_mesh].name != p_name) {
			continue;
		}
		for (const uint32_t material : mesh.surface_materials) {
			if (material != kSceneUndrawnMaterial && p_plan.materials[material].look) {
				return &*p_plan.materials[material].look;
			}
		}
	}
	return nullptr;
}

void check_install_unchanged(const bf3::test::Mounted &p_m) {
	const SnapshotDiff diff = diff_snapshots(p_m.before, p_m.reader.snapshot());
	std::printf("install.unchanged %s\n", diff.clean() ? "PASS" : diff.summary().c_str());
	CHECK_MESSAGE(diff.clean(), diff.summary());
}

}

TEST_SUITE("render-metro-light") {
	TEST_CASE("render.metro_light: Metro keeps and draws its tunnel shadow mesh and its 56 pixel occluders") {
		bf3::test::Mounted *m = bf3::test::shared_mount_or_skip();
		if (m == nullptr) {
			return;
		}
		LevelCase metro;
		load_case(*m, "MP_Subway", "ConquestLarge0", metro);
		const LevelScenePlan plan = plan_case(metro, SceneLook::L1);
		const LevelScenePlan plain = plan_case(metro, SceneLook::M1);
		std::printf("render.metro_light blockers: shadow mesh placed %zu kept %zu drawn %zu (plain look %zu); pixel "
					"occluders "
					"placed %zu kept %zu drawn %zu (plain look %zu)\n",
				placed(metro.census, kShadowMesh), kept(metro.census, kShadowMesh),
				drawn_instances(plan, metro.census, kShadowMesh), drawn_instances(plain, metro.census, kShadowMesh),
				placed(metro.census, kPixelOccluder), kept(metro.census, kPixelOccluder),
				drawn_instances(plan, metro.census, kPixelOccluder),
				drawn_instances(plain, metro.census, kPixelOccluder));
		CHECK(placed(metro.census, kShadowMesh) == 1);
		CHECK(kept(metro.census, kShadowMesh) == 1);
		CHECK(drawn_instances(plan, metro.census, kShadowMesh) == 1);
		CHECK(drawn_instances(plain, metro.census, kShadowMesh) == 1);
		CHECK(placed(metro.census, kPixelOccluder) == 56);
		CHECK(kept(metro.census, kPixelOccluder) == 56);
		CHECK(drawn_instances(plan, metro.census, kPixelOccluder) == 56);
		CHECK(drawn_instances(plain, metro.census, kPixelOccluder) == 56);
		CHECK(metro.census.failures.empty());
		const LookMaterial *shadow = first_look(plan, metro.census, kShadowMesh);
		const LookMaterial *occluder = first_look(plan, metro.census, kPixelOccluder);
		REQUIRE(shadow != nullptr);
		REQUIRE(occluder != nullptr);
		REQUIRE(shadow->flat_colour.has_value());
		REQUIRE(occluder->flat_colour.has_value());
		std::printf(
				"render.metro_light blocker looks: shadow mesh flat (%.3f %.3f %.3f) unlit %d double-sided %d; pixel "
				"occluder flat (%.3f %.3f %.3f) unlit %d double-sided %d\n",
				double((*shadow->flat_colour)[0]), double((*shadow->flat_colour)[1]), double((*shadow->flat_colour)[2]),
				int(shadow->flat_unlit), int(shadow->double_sided), double((*occluder->flat_colour)[0]),
				double((*occluder->flat_colour)[1]), double((*occluder->flat_colour)[2]), int(occluder->flat_unlit),
				int(occluder->double_sided));
		CHECK(*shadow->flat_colour == std::array<float, 3>{ 0.0f, 0.0f, 0.0f });
		CHECK(!shadow->flat_unlit);
		CHECK(shadow->double_sided);
		CHECK(!shadow->color);
		CHECK(*occluder->flat_colour == std::array<float, 3>{ 0.014f, 0.007f, 0.003f });
		CHECK(occluder->flat_unlit);
		CHECK(!occluder->color);
		size_t flat_lit = 0, flat_unlit = 0;
		for (const SceneMaterialPlan &material : plan.materials) {
			if (material.look && material.look->flat_colour) {
				++(material.look->flat_unlit ? flat_unlit : flat_lit);
				std::printf("render.metro_light flat material %s: (%.3f %.3f %.3f) %s\n", material.slot.shader.c_str(),
						double((*material.look->flat_colour)[0]), double((*material.look->flat_colour)[1]),
						double((*material.look->flat_colour)[2]), material.look->flat_unlit ? "unlit" : "lit");
			}
		}
		std::printf("render.metro_light flat materials: %zu lit, %zu unlit of %zu\n", flat_lit, flat_unlit,
				plan.materials.size());
		CHECK(flat_lit == 2);
		CHECK(flat_unlit == 1);
		check_install_unchanged(*m);
	}

	TEST_CASE("render.metro_light: the occluder walls of Grand Bazaar and Epicenter are drawn") {
		bf3::test::Mounted *m = bf3::test::shared_mount_or_skip();
		if (m == nullptr) {
			return;
		}
		LevelCase bazaar, quake;
		load_case(*m, "MP_001", "ConquestLarge0", bazaar);
		load_case(*m, "XP4_Quake", "ConquestLarge0", quake);
		const LevelScenePlan bazaar_plan = plan_case(bazaar, SceneLook::L1);
		const LevelScenePlan quake_plan = plan_case(quake, SceneLook::L1);
		std::printf("render.metro_light occluder walls: MP_001 placed %zu kept %zu drawn %zu; XP4_Quake placed %zu "
					"kept %zu "
					"drawn %zu\n",
				placed(bazaar.census, kBazaarOccluderWall), kept(bazaar.census, kBazaarOccluderWall),
				drawn_instances(bazaar_plan, bazaar.census, kBazaarOccluderWall),
				placed(quake.census, kQuakeOccluderWall), kept(quake.census, kQuakeOccluderWall),
				drawn_instances(quake_plan, quake.census, kQuakeOccluderWall));
		CHECK(placed(bazaar.census, kBazaarOccluderWall) == 7);
		CHECK(kept(bazaar.census, kBazaarOccluderWall) == 7);
		CHECK(drawn_instances(bazaar_plan, bazaar.census, kBazaarOccluderWall) == 7);
		CHECK(placed(quake.census, kQuakeOccluderWall) == 12);
		CHECK(kept(quake.census, kQuakeOccluderWall) == 12);
		CHECK(drawn_instances(quake_plan, quake.census, kQuakeOccluderWall) == 12);
		const LookMaterial *bazaar_wall = first_look(bazaar_plan, bazaar.census, kBazaarOccluderWall);
		const LookMaterial *quake_wall = first_look(quake_plan, quake.census, kQuakeOccluderWall);
		REQUIRE(bazaar_wall != nullptr);
		REQUIRE(quake_wall != nullptr);
		CHECK(bazaar_wall->color.has_value());
		CHECK(!bazaar_wall->flat_colour);
		CHECK(quake_wall->color.has_value());
		CHECK(!quake_wall->flat_colour);
		check_install_unchanged(*m);
	}

	TEST_CASE(
			"render.metro_light: a visual environment whose data says Enabled false is still the level's environment") {
		bf3::test::Mounted *m = bf3::test::shared_mount_or_skip();
		if (m == nullptr) {
			return;
		}
		struct Tally {
			size_t environments = 0, disabled = 0, switches = 0;
		};
		const auto tally = [](const level::World &p_world) {
			Tally out;
			const int32_t enabled_field = level::field_id("Enabled");
			for (const level::PlacedObject &object : p_world.objects) {
				if (object.kind != level::ObjectKind::VisualEnvironment ||
						!object.entity.is_a("VisualEnvironmentEntityData")) {
					continue;
				}
				++out.environments;
				const std::optional<EbxValue> enabled = object.entity.get("Enabled");
				if (!enabled || enabled->as_bool() != false) {
					continue;
				}
				++out.disabled;
				const level::Connections &connections = p_world.scopes.connections(object.scope);
				const auto targets = [&](const level::Connection &p_c) {
					return p_c.target == object.entity || (object.reference && p_c.target == *object.reference);
				};
				for (const level::Connection &c : connections.property) {
					out.switches += targets(c) && c.target_field == enabled_field ? 1 : 0;
				}
				for (const level::Connection &c : connections.event) {
					out.switches += targets(c) ? 1 : 0;
				}
			}
			return out;
		};
		LevelCase canals, metro;
		load_case(*m, "MP_017", "ConquestLarge0", canals);
		load_case(*m, "MP_Subway", "ConquestLarge0", metro);
		const Tally canals_tally = tally(*canals.world), metro_tally = tally(*metro.world);
		const LevelScenePlan plan = plan_case(canals, SceneLook::L1);
		const LevelScenePlan metro_plan = plan_case(metro, SceneLook::L1);
		size_t city_areas = 0;
		for (const LookArea &area : metro_plan.look_environment.areas) {
			city_areas += area.name == "levels/mp_subway/lighting/ve_mp_subway_city_01" ? 1 : 0;
		}
		std::printf("render.metro_light Enabled false: MP_017 %zu of %zu visual environments, %zu Enabled or event "
					"connections "
					"into them, look base %s, plain environment from data %d; MP_Subway %zu of %zu, %zu connections, "
					"city_01 an "
					"area %zu\n",
				canals_tally.disabled, canals_tally.environments, canals_tally.switches,
				plan.look_environment.base.source.substr(0, 64).c_str(), int(plan.environment.from_data),
				metro_tally.disabled, metro_tally.environments, metro_tally.switches, city_areas);
		CHECK(canals_tally.environments == 2);
		CHECK(canals_tally.disabled == 1);
		CHECK(canals_tally.switches == 0);
		CHECK(plan.look_environment.from_data);
		CHECK(plan.look_environment.base.source.find("OutdoorLightComponentData<levels/mp_017/lighting/ve_mp_017_02") !=
				std::string::npos);
		CHECK(plan.environment.from_data);
		CHECK(metro_tally.environments == 5);
		CHECK(metro_tally.disabled == 1);
		CHECK(metro_tally.switches == 0);
		CHECK(city_areas == 1);
		check_install_unchanged(*m);
	}

	TEST_CASE("render.metro_light: the ambient at Metro's cameras is the area's sky box colours, with no sun bounce") {
		bf3::test::Mounted *m = bf3::test::shared_mount_or_skip();
		if (m == nullptr) {
			return;
		}
		LevelCase metro;
		load_case(*m, "MP_Subway", "ConquestLarge0", metro);
		const LevelScenePlan plan = plan_case(metro, SceneLook::L1);
		REQUIRE(plan.look_environment.from_data);
		struct Camera {
			const char *name;
			LookVec3 at, sky, ground;
		};
		const LookVec3 station_sky{ 0.048f, 0.09f, 0.17f }, station_ground{ 0.036f, 0.036f, 0.036f };
		const Camera cameras[] = {
			{ "hall strip", { -167.76f, 66.2f, -475.19f }, station_sky, station_ground },
			{ "deep tunnel", { -190.0f, 61.0f, -356.3f }, station_sky, station_ground },
			{ "street", { -154.3f, 66.1f, -493.9f }, station_sky, station_ground },
			{ "park", { -40.0f, 110.0f, -230.0f }, { 0.06f, 0.116f, 0.157f }, { 0.167f, 0.135f, 0.059f } },
		};
		const auto near3 = [](const LookVec3 &p_a, const LookVec3 &p_b) {
			return std::fabs(p_a[0] - p_b[0]) < 1e-3f && std::fabs(p_a[1] - p_b[1]) < 1e-3f &&
					std::fabs(p_a[2] - p_b[2]) < 1e-3f;
		};
		for (const Camera &c : cameras) {
			const LookFrame f = look_frame(plan.look_environment, c.at);
			std::printf("render.metro_light ambient %s: sun x %.2f, up (%.3f %.3f %.3f) down (%.3f %.3f %.3f)\n",
					c.name, f.sun_energy, f.ambient_up[0], f.ambient_up[1], f.ambient_up[2], f.ambient_down[0],
					f.ambient_down[1], f.ambient_down[2]);
			CHECK_MESSAGE(near3(f.ambient_up, c.sky), c.name);
			CHECK_MESSAGE(near3(f.ambient_down, c.ground), c.name);
		}
		check_install_unchanged(*m);
	}

	// SOURCE: notes R17-VG-cascades C3 and TV4: an environment's SunShadowmapViewDistance only raises the 100 m
	// ShadowmapViewDistance.
	TEST_CASE("render.metro_light: the sun's shadows reach max(the area's SunShadowmapViewDistance, 100 m)") {
		bf3::test::Mounted *m = bf3::test::shared_mount_or_skip();
		if (m == nullptr) {
			return;
		}
		LevelCase metro, canals;
		load_case(*m, "MP_Subway", "ConquestLarge0", metro);
		load_case(*m, "MP_017", "ConquestLarge0", canals);
		const LevelScenePlan plan = plan_case(metro, SceneLook::L1);
		const LevelScenePlan canals_plan = plan_case(canals, SceneLook::L1);
		struct Camera {
			const char *name;
			LookVec3 at;
			float distance;
		};
		const Camera cameras[] = {
			{ "hall strip", { -167.76f, 66.2f, -475.19f }, 100.0f },
			{ "deep tunnel", { -190.0f, 61.0f, -356.3f }, 100.0f },
			{ "street", { -154.3f, 66.1f, -493.9f }, 100.0f },
			{ "park", { -40.0f, 110.0f, -230.0f }, 65.0f },
		};
		for (const Camera &c : cameras) {
			const LookFrame f = look_frame(plan.look_environment, c.at);
			const float drawn = sun_shadow_distance(WorldShadowSettings{}, f.sun_shadow_distance, 0.05f, 5000.0f, 1.0f);
			std::printf("render.metro_light sun shadows %s: the area's %.1f m, drawn to %.1f m\n", c.name,
					f.sun_shadow_distance, drawn);
			CHECK_MESSAGE(std::fabs(f.sun_shadow_distance - c.distance) < 1e-3f, c.name);
			CHECK_MESSAGE(drawn == 100.0f, c.name);
		}
		const LookFrame canals_frame = look_frame(canals_plan.look_environment, { 0.0f, 0.0f, 0.0f });
		std::printf("render.metro_light sun shadows MP_017: %.1f m (its SunShadowmapViewDistance is -1)\n",
				canals_frame.sun_shadow_distance);
		CHECK(canals_frame.sun_shadow_distance == 0.0f);
		CHECK(sun_shadow_distance(WorldShadowSettings{}, canals_frame.sun_shadow_distance, 0.05f, 5000.0f, 1.0f) ==
				100.0f);
		CHECK(canals_frame.outdoor_light);
		const size_t shy = size_t(std::count_if(plan.instances.begin(), plan.instances.end(),
				[](const SceneInstancePlan &p_i) { return !p_i.casts_sun_shadow; }));
		std::printf("render.metro_light casters MP_Subway: %zu of %zu instances cast no sun shadow\n", shy,
				plan.instances.size());
		CHECK(shy == 1762);
		check_install_unchanged(*m);
	}

	TEST_CASE("render.metro_light: the scene's lights are the lights the data places and enables") {
		bf3::test::Mounted *m = bf3::test::shared_mount_or_skip();
		if (m == nullptr) {
			return;
		}
		LevelCase metro, caspian;
		load_case(*m, "MP_Subway", "ConquestLarge0", metro);
		load_case(*m, "MP_007", "ConquestLarge0", caspian);
		const LevelScenePlan plan = plan_case(metro, SceneLook::L1);
		const LevelScenePlan caspian_plan = plan_case(caspian, SceneLook::L1);
		const auto report = [](const char *p_level, const SceneLightPlan &p_lights) {
			const SceneLightStats &s = p_lights.stats;
			std::printf("render.metro_light lights %s: created %zu (%zu point, %zu spot) of %zu: placed %zu point %zu "
						"spot, "
						"in intact health states %zu point %zu spot; %zu start invisible, %zu switched off, %zu "
						"health-state "
						"lights left out, %zu unlit, %zu end of round, %zu unusable\n",
					p_level, p_lights.lights.size(), p_lights.points(), p_lights.spots(), s.found(), s.placed_point,
					s.placed_spot, s.health_state_point, s.health_state_spot, s.invisible, s.switched_off,
					s.health_state_off, s.unlit, s.end_of_round, s.unusable);
			for (const std::string &note : p_lights.notes) {
				std::printf("render.metro_light lights %s note: %s\n", p_level, note.c_str());
			}
		};
		report("MP_Subway", plan.lights);
		report("MP_007", caspian_plan.lights);
		const SceneLightStats &s = plan.lights.stats;
		CHECK(s.placed_point == 296);
		CHECK(s.placed_spot == 27);
		CHECK(s.health_state_point == 318);
		CHECK(s.health_state_spot == 71);
		CHECK(s.invisible == 28 + 71);
		CHECK(s.end_of_round == 1);
		CHECK(s.switched_off == 0);
		CHECK(s.health_state_off == 71);
		CHECK(s.unlit == 0);
		CHECK(s.unusable == 0);
		CHECK(plan.lights.lights.size() == s.found() - s.excluded());
		// SOURCE: notes R17-FX-lights L1 and TV4 and its checker: the 28 placed Visible-false lights are created, off.
		CHECK(plan.lights.points() == 296 + 318);
		CHECK(plan.lights.spots() == 27);
		CHECK(std::count_if(plan.lights.lights.begin(), plan.lights.lights.end(),
					  [](const SceneLight &p_l) { return !p_l.visible; }) == 28);
		const SceneLightStats &c = caspian_plan.lights.stats;
		CHECK(c.placed_point == 61);
		CHECK(c.placed_spot == 1);
		CHECK(c.health_state_point + c.health_state_spot == 0);
		CHECK(c.end_of_round == 1);
		// SOURCE: notes R17-FX-lights L1, L4 and TV1 and its checker: all 62 placed lights exist from the start,
		// the showroom spot among them, visible until its logic disables it.
		CHECK(caspian_plan.lights.lights.size() == 62);
		const auto showroom = std::find_if(caspian_plan.lights.lights.begin(), caspian_plan.lights.lights.end(),
				[](const SceneLight &p_l) { return p_l.showroom; });
		REQUIRE(showroom != caspian_plan.lights.lights.end());
		CHECK(showroom->spot.has_value());
		CHECK(showroom->visible);
		CHECK(showroom->radius == 20.0f);
		CHECK(showroom->intensity == 100.0f);

		const LookArea *deep = nullptr;
		for (const LookArea &area : plan.look_environment.areas) {
			deep = area.name == "levels/mp_subway/lighting/ve_mp_subway_subway_02" ? &area : deep;
		}
		REQUIRE(deep != nullptr);
		size_t placed_inside = 0;
		for (uint32_t at = 0; at < metro.world->objects.size(); ++at) {
			const level::PlacedObject &object = metro.world->objects[at];
			if (object.kind == level::ObjectKind::Light && deep->volume.distance(object.transform.trans) <= 0.0f) {
				++placed_inside;
			}
		}
		std::printf("render.metro_light lights MP_Subway: %zu of the placed lights inside subway_02\n", placed_inside);
		CHECK(placed_inside == 221);
		check_install_unchanged(*m);
	}
}
