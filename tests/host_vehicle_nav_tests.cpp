#include <doctest/doctest.h>

#include "bf3/ai/main/ai_random.h"
#include "bf3/ai/strategic/strategic_object.h"
#include "bf3/host/ai_level_config.h"
#include "bf3/host/ai_world.h"
#include "bf3/host/bot_fill.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/sim/logic/conquest_rules.h"
#include "bf3/sim/nav_query.h"

#include "tdm_fixture.h"
#include "vehicles/bot_crew.h"
#include "vehicles/vehicle_nav.h"

#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <string>

using namespace bf3;
namespace tt = bf3::test::tdm;

namespace {

constexpr float kFlagProbeMetres = 2.0f;

int island_at(sim::NavQuery &r_query, const host::BotLevel &p_level, size_t p_class, const sim::Vec3 &p_at,
		float p_reach, float &r_gap) {
	sim::NavPolyRef ref = 0;
	sim::Vec3 on{};
	r_gap = -1.0f;
	if (!r_query.nearest(p_at, { p_reach, host::kNavProbeHeight, p_reach }, &ref, &on) || ref == 0) {
		return -1;
	}
	r_gap = std::hypot(on[0] - p_at[0], on[2] - p_at[2]);
	return int(sim::nav_poly_component(*p_level.vehicle_navs[p_class], p_level.vehicle_components[p_class], ref));
}

void check_vehicle_meshes(const char *p_row, tt::TdmLevel *p_level) {
	if (p_level == nullptr) {
		return;
	}
	const host::BotLevel &bots = *p_level->bots;
	const host::LevelVehicles &vehicles = *p_level->shared->vehicles;
	std::printf("%s: bake seconds: infantry %.2f (%u polys), the vehicle meshes %.2f\n", p_row, bots.seconds_nav,
			uint32_t(bots.nav->stats().polys), bots.seconds_vehicle_nav);
	for (size_t c = 0; c < host::kHullClasses; ++c) {
		REQUIRE(bots.vehicle_navs[c] != nullptr);
		const sim::NavParams &vp = bots.vehicle_navs[c]->params();
		std::printf("%s: hull class %zu mesh: %u polys, radius %.2f m, height %.2f m, climb %.2f m, cell %.2f m\n",
				p_row, c, uint32_t(bots.vehicle_navs[c]->stats().polys), double(vp.agent_radius),
				double(vp.agent_height), double(vp.agent_climb), double(vp.cell_size));
		CHECK(vp.agent_radius > bots.nav->params().agent_radius);
		CHECK(vp.agent_climb <= bots.nav->params().agent_climb);
		core::Result<std::unique_ptr<sim::NavQuery>> query = sim::NavQuery::create(bots.vehicle_navs[c]);
		REQUIRE(query);
		std::set<int> islands;
		for (const host::LevelVehicleSpawner &s : vehicles.spawners) {
			const host::LevelVehicleKind &kind = vehicles.kinds[s.kind];
			if (!host::land_vehicle_kind(kind) || size_t(host::hull_class(kind)) != c) {
				continue;
			}
			float gap = 0.0f;
			const int island =
					island_at(**query, bots, c, s.placement.position, 2.0f * host::change_vehicle_radius(kind), gap);
			std::printf("%s: class %zu: %s at (%.0f, %.0f, %.0f): island %d, %.2f m off the mesh\n", p_row, c,
					kind.blueprint.c_str(), double(s.placement.position[0]), double(s.placement.position[1]),
					double(s.placement.position[2]), island, double(gap));
			CHECK_MESSAGE(island >= 0, kind.blueprint);
			islands.insert(island);
		}
		for (const host::BotStrategicArea &a : bots.areas) {
			if (a.kind != host::BotStrategicArea::Kind::Flag) {
				continue;
			}
			float gap = 0.0f;
			const int island = island_at(**query, bots, c, a.centre, kFlagProbeMetres, gap);
			std::printf("%s: class %zu: %s: island %d, %.2f m off the mesh\n", p_row, c, a.name.c_str(), island,
					double(gap));
			CHECK_MESSAGE(island >= 0, a.name);
			islands.insert(island);
		}
		CHECK(islands.size() == 1u);
	}
	const int map = host::ai_vehicle_mesh(bots);
	REQUIRE(map >= 0);
	CHECK(bots.vehicle_navs[size_t(map)]->params().agent_radius >=
			bots.vehicle_navs[1u - size_t(map)]->params().agent_radius);
	core::Result<std::unique_ptr<sim::NavQuery>> infantry = sim::NavQuery::create(bots.nav);
	core::Result<std::unique_ptr<sim::NavQuery>> vehicle = sim::NavQuery::create(bots.vehicle_navs[size_t(map)]);
	REQUIRE(infantry);
	REQUIRE(vehicle);
	for (const host::BotStrategicArea &a : bots.areas) {
		if (a.kind != host::BotStrategicArea::Kind::Flag) {
			continue;
		}
		const sim::Vec3 probe{ kFlagProbeMetres, 4.0f, kFlagProbeMetres };
		sim::NavPolyRef on_infantry = 0, on_vehicle = 0;
		sim::Vec3 at_infantry{}, at_vehicle{};
		const bool both = (*infantry)->nearest(a.centre, probe, &on_infantry, &at_infantry) && on_infantry != 0 &&
				(*vehicle)->nearest(a.centre, probe, &on_vehicle, &at_vehicle) && on_vehicle != 0;
		std::printf("%s: %s: the two maps' points by the flag differ by %.2f m in height\n", p_row, a.name.c_str(),
				both ? double(std::fabs(at_infantry[1] - at_vehicle[1])) : -1.0);
	}
	host::AiWorldConfig config;
	config.level = p_level->bots;
	config.static_world = p_level->shared->static_world;
	config.areas = host::derive_strategic_areas(bots);
	core::Result<std::unique_ptr<host::HostAiWorld>> world = host::HostAiWorld::create(config);
	REQUIRE_MESSAGE(world.ok(), (world.ok() ? std::string() : world.error().message));
	REQUIRE((*world)->number_of_maps() == 2);
	for (size_t i = 0; i < bots.areas.size(); ++i) {
		const ai::AIStrategicArea *area = (*world)->area(i);
		REQUIRE(area != nullptr);
		ai::Vec3 centre{};
		float radius = 0.0f;
		if (bots.areas[i].kind == host::BotStrategicArea::Kind::Hq) {
			std::printf("%s: %s: radius %.2f m\n", p_row, bots.areas[i].name.c_str(), double(bots.areas[i].radius));
		}
		if (bots.areas[i].kind != host::BotStrategicArea::Kind::Flag ||
				!area->control_point_position_and_radius(centre, radius)) {
			continue;
		}
		for (int m = 0; m < 2; ++m) {
			const ai::Vec3 order = area->order_position(m);
			const float off = ai::distance(order, centre);
			std::printf("%s: %s: map %d order position %.2f m from the control point, radius %.2f m (%s)\n", p_row,
					bots.areas[i].name.c_str(), m, double(off), double(radius), off > radius ? "outside" : "inside");
		}
		const ai::Vec3 drive = area->order_position(host::kVehicleNavMap);
		std::printf("%s: %s: radius %.2f m from a %zu-point capture volume; vehicle order position %s the volume\n",
				p_row, bots.areas[i].name.c_str(), double(radius), bots.areas[i].volume.size(),
				sim::logic::polygon_contains(bots.areas[i].volume, drive.x, drive.z) ? "inside" : "outside");
		CHECK_MESSAGE(bots.areas[i].volume.size() >= 3u, bots.areas[i].name);
		CHECK_MESSAGE(radius > 10.0f, bots.areas[i].name);
		CHECK_MESSAGE(sim::logic::polygon_contains(bots.areas[i].volume, centre.x, centre.z), bots.areas[i].name);
		CHECK_MESSAGE(ai::distance(drive, centre) > radius, bots.areas[i].name);
		CHECK_MESSAGE(area->valid_order_position(host::kVehicleNavMap, drive), bots.areas[i].name);
		ai::AIRandom random(int32_t(i) + 1);
		const ai::Vec3 far{ centre.x + 500.0f, centre.y, centre.z };
		for (int draw = 0; draw < 20; ++draw) {
			ai::Vec3 spot{};
			area->control_point_pos(*area, 1, host::kInfantryNavMap, far, random, spot);
			CHECK_MESSAGE(sim::logic::polygon_contains(bots.areas[i].volume, spot.x, spot.z), bots.areas[i].name);
		}
	}
}

}

TEST_SUITE("host-tdm-vehicle-nav") {
	TEST_CASE(
			"vehicle kinds: Caspian Conquest Small's carry HudData.MinimapIcon, the tanks UIHudIcon_Tank and the jeeps "
			"UIHudIcon_Car") {
		tt::TdmLevel *level = tt::load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		REQUIRE(level->shared->vehicles != nullptr);
		std::map<std::string, std::string> icons;
		for (const host::LevelVehicleKind &kind : level->shared->vehicles->kinds) {
			icons[kind.blueprint] = kind.minimap_icon;
		}
		CHECK(icons["vehicles/m1a2/m1abrams"] == "UIHudIcon_Tank");
		CHECK(icons["vehicles/t90/t90"] == "UIHudIcon_Tank");
		CHECK(icons["vehicles/growleritv/growleritv"] == "UIHudIcon_Car");
		CHECK(icons["vehicles/vdv_buggy/vdv_buggy"] == "UIHudIcon_Car");
	}
	TEST_CASE("vehicle kinds: a tank's bot max speed is its steady speed on flat ground from notes R8-G1-topspeed") {
		tt::TdmLevel *level = tt::load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		REQUIRE(level->shared->vehicles != nullptr);
		std::map<std::string, float> speeds;
		for (const host::LevelVehicleKind &kind : level->shared->vehicles->kinds) {
			speeds[kind.blueprint] = host::change_vehicle_max_speed(*kind.model);
			std::printf("host.tdm.vehicle_nav: %s bot max speed %.3f m/s\n", kind.blueprint.c_str(),
					double(speeds[kind.blueprint]));
		}
		// SOURCE: notes R8-G1-topspeed test vectors (M1A2 11.027 m/s, T-90 10.747 m/s; drag reaction 0.057 of 69.00).
		CHECK(speeds["vehicles/m1a2/m1abrams"] == doctest::Approx(11.027f).epsilon(0.001));
		CHECK(speeds["vehicles/t90/t90"] == doctest::Approx(10.747f).epsilon(0.001));
	}
	TEST_CASE("vehicle kinds: a jeep's bot max speed is its coupled steady speed on flat ground from notes "
			  "R9-G1-wheeled") {
		tt::TdmLevel *level = tt::load_conquest_bots_level_once();
		if (level == nullptr) {
			return;
		}
		REQUIRE(level->shared->vehicles != nullptr);
		std::map<std::string, float> speeds;
		for (const host::LevelVehicleKind &kind : level->shared->vehicles->kinds) {
			speeds[kind.blueprint] = host::change_vehicle_max_speed(*kind.model);
		}
		// SOURCE: notes R9-G1-wheeled test vectors and checker (Growler 85.67 km/h, VDV buggy 98.56 km/h).
		CHECK(speeds["vehicles/growleritv/growleritv"] * 3.6f == doctest::Approx(85.67f).epsilon(0.001));
		CHECK(speeds["vehicles/vdv_buggy/vdv_buggy"] * 3.6f == doctest::Approx(98.56f).epsilon(0.001));
	}
	TEST_CASE("vehicle meshes: Caspian Conquest Small bakes one mesh per hull class that joins its spawns and flags") {
		check_vehicle_meshes("host.tdm.vehicle_nav", tt::load_conquest_bots_level_once());
	}
}
