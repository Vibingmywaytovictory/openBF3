#include <doctest/doctest.h>

#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/main/ai_random.h"
#include "bf3/ai/main/ai_settings.h"
#include "bf3/ai/nav/bot_navigation.h"
#include "bf3/ai/nav/nav_clusters.h"
#include "bf3/ai/squad/squad_world.h"
#include "bf3/ai/strategic/sai.h"
#include "bf3/ai/strategic/strategic_object.h"
#include "bf3/core/cache/disk_cache.h"
#include "bf3/core/level/mode_areas.h"
#include "bf3/host/ai_level_config.h"
#include "bf3/host/ai_world.h"
#include "bf3/host/gunplay.h"
#include "bf3/host/level_load.h"
#include "bf3/host/spawn_effects.h"
#include "bf3/host/tdm_rules.h"
#include "bf3/sim/nav.h"
#include "bf3/sim/static_world.h"
#include "bf3/sim/weapons/weapon_sim.h"
#include "tdm_fixture.h"
#include "test_scratch.h"
#include "test_support.h"
#include "vehicles/server_vehicles.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <future>
#include <list>
#include <map>
#include <set>
#include <thread>
#include <vector>

using namespace bf3;

namespace {

struct SquadPlayerStub final : ai::SquadPlayer {
	int slot = 0;
	int team = 0;
	int id() const override { return slot; }
	bool is_ai() const override { return true; }
	bool is_alive() const override { return true; }
	bool is_man_down() const override { return false; }
	int side() const override { return team; }
	int spawn_group() const override { return 0; }
	int spawn_kit() const override { return 0; }
	ai::AiObject *soldier() const override { return nullptr; }
	ai::AiObject *current_vehicle() const override { return nullptr; }
};

struct Quad {
	sim::Vec3 a, b, c, d;
};

std::vector<sim::StaticTriangle> walled_floor() {
	const Quad quads[] = {
		{ { 0.0f, 0.0f, 0.0f }, { 0.0f, 0.0f, 60.0f }, { 60.0f, 0.0f, 60.0f }, { 60.0f, 0.0f, 0.0f } },
		{ { 29.0f, 3.0f, 0.0f }, { 29.0f, 3.0f, 50.0f }, { 31.0f, 3.0f, 50.0f }, { 31.0f, 3.0f, 0.0f } },
		{ { 29.0f, 0.0f, 0.0f }, { 29.0f, 3.0f, 0.0f }, { 29.0f, 3.0f, 50.0f }, { 29.0f, 0.0f, 50.0f } },
		{ { 31.0f, 0.0f, 0.0f }, { 31.0f, 0.0f, 50.0f }, { 31.0f, 3.0f, 50.0f }, { 31.0f, 3.0f, 0.0f } },
		{ { 29.0f, 0.0f, 50.0f }, { 29.0f, 3.0f, 50.0f }, { 31.0f, 3.0f, 50.0f }, { 31.0f, 0.0f, 50.0f } },
	};
	std::vector<sim::StaticTriangle> out;
	for (const Quad &q : quads) {
		sim::StaticTriangle t;
		t.v = { q.a, q.b, q.c };
		out.push_back(t);
		t.v = { q.a, q.c, q.d };
		out.push_back(t);
	}
	return out;
}

std::shared_ptr<const sim::NavWorld> walled_nav() {
	static std::shared_ptr<const sim::NavWorld> s_nav = [] {
		const std::vector<sim::StaticTriangle> tris = walled_floor();
		core::Result<std::shared_ptr<const sim::NavWorld>> nav = sim::bake_nav_world(
				std::span<const sim::StaticTriangle>(tris), std::vector<sim::NavTileKey>{ { 0, 0 } });
		REQUIRE_MESSAGE(nav.ok(), (nav.ok() ? std::string() : nav.error().message));
		return *nav;
	}();
	return s_nav;
}

class FakeTimer final : public ai::AiTimer {
public:
	sim::Tick game_tick() const override { return tick; }
	double tick_seconds() const override { return double(sim::kTickSeconds); }
	double update_time() const override { return clock += step; }
	sim::Tick tick = 0;
	double step = 0.0;
	mutable double clock = 0.0;
};

class FakeStrategicGame final : public ai::StrategicGame {
public:
	bool control_point_info(uint32_t p_id, ai::Vec3 &r_position, float &r_radius, bool &r_active) const override {
		if (p_id >= points.size()) {
			return false;
		}
		r_position = points[p_id];
		r_radius = 10.0f;
		r_active = true;
		return true;
	}
	int owner_of_control_point(uint32_t p_id) const override { return p_id < owners.size() ? owners[p_id] : 0; }
	bool control_point_takeable(uint32_t p_id) const override { return p_id < takeable.size() && takeable[p_id]; }
	float control_point_take_over_counter(uint32_t) const override { return 1.0f; }
	float terrain_altitude(float, float) const override { return 2.0f; }
	int number_of_maps() const override { return maps; }
	bool polygon(const ai::Vec3 &p_position, int p_map, uint32_t &r_polygon, uint32_t &r_island,
			ai::Vec3 &r_on) const override {
		for (const ai::Vec3 &point : points) {
			if (p_map > 0 && std::hypot(p_position.x - point.x, p_position.z - point.z) < vehicle_hole) {
				return false;
			}
		}
		r_polygon = 7;
		r_island = 3;
		r_on = { p_position.x, p_position.y + 0.5f, p_position.z };
		return true;
	}
	std::vector<ai::Vec3> points;
	std::vector<int> owners;
	std::vector<bool> takeable;
	int maps = 1;
	float vehicle_hole = 0.0f;
};

class RecordingDecisions final : public ai::SaiDecisions {
public:
	void choose_strategy(ai::Sai &) override { calls.push_back("choose_strategy"); }
	void modify_strategic_objects_temperatures(ai::Sai &) override { calls.push_back("temperatures"); }
	void update_bot_positions(ai::Sai &) override { calls.push_back("bot_positions"); }
	void update_distribution(ai::Sai &) override { calls.push_back("distribution"); }
	void distribute_resources(ai::Sai &) override { calls.push_back("resources"); }
	void distribute_defence(ai::Sai &) override { calls.push_back("defence"); }
	void distribute_attack(ai::Sai &) override { calls.push_back("attack"); }
	void distribute_with_no_areas(ai::Sai &) override { calls.push_back("no_areas"); }
	int release_squads_from_object(ai::Sai &, int, int) override {
		calls.push_back("release");
		return 0;
	}
	std::vector<std::string> calls;
};

}

TEST_SUITE("ai-world-unit") {
	TEST_CASE("nav clusters: strongly connected clusters over the Detour polygons, portals only where links are") {
		const std::shared_ptr<const sim::NavWorld> nav = walled_nav();
		const sim::NavPolyGraph graph = sim::nav_poly_graph(*nav);
		REQUIRE(graph.polys.size() == nav->poly_count());
		REQUIRE(graph.first_link.size() == graph.polys.size() + 1);
		ai::NavClusterOptions options;
		options.target_area_m2 = 150.0f;
		core::Result<ai::NavClusterMap> built = ai::build_nav_clusters(graph, options);
		REQUIRE_MESSAGE(built.ok(), (built.ok() ? std::string() : built.error().message));
		const ai::NavClusterMap &map = *built;
		CHECK(map.cluster_count() > 4);
		for (size_t p = 0; p < graph.polys.size(); ++p) {
			CHECK(map.poly_cluster[p] != ai::kNoCluster);
		}
		for (uint32_t c = 0; c < map.cluster_count(); ++c) {
			const ai::Cluster &cluster = map.graph.cluster(c);
			std::set<uint32_t> members(map.graph.cluster_polygons().begin() + cluster.first_polygon,
					map.graph.cluster_polygons().begin() + cluster.first_polygon + cluster.number_of_polygons);
			CHECK(members.size() == cluster.number_of_polygons);
			std::set<uint32_t> reached{ *members.begin() };
			std::vector<uint32_t> open{ *members.begin() };
			while (!open.empty()) {
				const uint32_t p = open.back();
				open.pop_back();
				for (uint32_t l = graph.first_link[p]; l < graph.first_link[p + 1]; ++l) {
					const uint32_t q = graph.links[l].to;
					if (members.contains(q) && !reached.contains(q)) {
						reached.insert(q);
						open.push_back(q);
					}
				}
			}
			CHECK_MESSAGE(reached == members, "cluster " << c << " is not connected inside itself");
			CHECK(map.cluster_of(*nav, map.centre_polys[c]) == c);
			for (uint32_t i = 0; i < cluster.number_of_portals; ++i) {
				const ai::ClusterPortal &portal = map.graph.cluster_portal(c, i);
				bool real = false;
				for (const uint32_t p : members) {
					for (uint32_t l = graph.first_link[p]; l < graph.first_link[p + 1]; ++l) {
						real = real ||
								(graph.links[l].to < map.poly_cluster.size() &&
										map.poly_cluster[graph.links[l].to] == portal.to_cluster);
					}
				}
				CHECK(real);
				CHECK(map.graph.portal_cost(c, i) > 0.0f);
			}
		}
	}

	TEST_CASE("nav clusters: a graph with more than 65535 portals keeps every cluster's portals") {
		constexpr uint32_t kPolys = 40000;
		sim::NavPolyGraph graph;
		graph.polys.resize(kPolys);
		graph.first_link.reserve(kPolys + 1);
		for (uint32_t i = 0; i < kPolys; ++i) {
			graph.polys[i].ref = sim::NavPolyRef(i + 1);
			graph.polys[i].centre = { float(i) * 40.0f, 0.0f, 0.0f };
			graph.polys[i].area_m2 = 1600.0f;
			graph.polys[i].area = sim::kNavAreaWalk;
			graph.first_link.push_back(uint32_t(graph.links.size()));
			if (i > 0) {
				graph.links.push_back({ i - 1, { float(i) * 40.0f - 20.0f, 0.0f, 0.0f } });
			}
			if (i + 1 < kPolys) {
				graph.links.push_back({ i + 1, { float(i) * 40.0f + 20.0f, 0.0f, 0.0f } });
			}
		}
		graph.first_link.push_back(uint32_t(graph.links.size()));
		core::Result<ai::NavClusterMap> built = ai::build_nav_clusters(graph, ai::NavClusterOptions{});
		REQUIRE_MESSAGE(built.ok(), (built.ok() ? std::string() : built.error().message));
		REQUIRE(built->cluster_count() == kPolys);
		CHECK(built->graph.number_of_portals() == 2 * (kPolys - 1));
		for (const uint32_t c : { 0u, kPolys / 2, kPolys - 1 }) {
			const ai::Cluster &cluster = built->graph.cluster(c);
			CHECK(cluster.number_of_portals == (c == 0 || c == kPolys - 1 ? 1u : 2u));
			for (uint32_t i = 0; i < cluster.number_of_portals; ++i) {
				const uint32_t to = built->graph.cluster_portal(c, i).to_cluster;
				CHECK((to + 1 == c || to == c + 1));
			}
		}
	}

	TEST_CASE("nav clusters: the cluster path around the wall goes through the gap") {
		const std::shared_ptr<const sim::NavWorld> nav = walled_nav();
		core::Result<ai::NavClusterMap> built = ai::build_nav_clusters(sim::nav_poly_graph(*nav));
		REQUIRE(built.ok());
		core::Result<std::unique_ptr<sim::NavQuery>> query = sim::NavQuery::create(nav);
		REQUIRE(query.ok());
		sim::NavPolyRef from = 0, to = 0;
		sim::Vec3 at{};
		REQUIRE((*query)->nearest({ 10.0f, 0.0f, 10.0f }, { 2.0f, 2.0f, 2.0f }, &from, &at));
		REQUIRE((*query)->nearest({ 50.0f, 0.0f, 10.0f }, { 2.0f, 2.0f, 2.0f }, &to, &at));
		const ai::MaterialManager materials;
		ai::ClusterNodeManager nodes;
		std::vector<uint32_t> path;
		const float cost = built->graph.shortest_path(
				built->cluster_of(*nav, from), built->cluster_of(*nav, to), materials, nodes, path);
		REQUIRE(cost > 0.0f);
		CHECK(cost > 2.0f * 40.0f);
		bool gap = false;
		for (size_t i = 0; i + 1 < path.size(); ++i) {
			for (uint32_t p = 0; p < built->graph.cluster(path[i]).number_of_portals; ++p) {
				const ai::ClusterPortal &portal = built->graph.cluster_portal(path[i], p);
				gap = gap || (portal.to_cluster == path[i + 1] && portal.position.z > 48.0f);
			}
		}
		CHECK(gap);
		CHECK(ai::nav_area_material(sim::kNavAreaWalk) == ai::kMaterialGround);
		CHECK(ai::nav_area_material(0) == ai::kMaterialInvalid);
		ai::NavClusterOptions bad;
		bad.target_area_m2 = 0.0f;
		CHECK_FALSE(ai::build_nav_clusters(sim::nav_poly_graph(*nav), bad).ok());
	}

	TEST_CASE("bot navigation: cluster search, time-sliced polygon searches and corners walk a bot round the wall") {
		const std::shared_ptr<const sim::NavWorld> nav = walled_nav();
		core::Result<ai::NavClusterMap> built = ai::build_nav_clusters(sim::nav_poly_graph(*nav));
		REQUIRE(built.ok());
		core::Result<std::unique_ptr<sim::NavQuery>> query = sim::NavQuery::create(nav);
		REQUIRE(query.ok());
		sim::bots::PathService::Options po;
		po.iterations_per_tick = 64;
		sim::bots::PathService paths(**query, po);
		const ai::MaterialManager materials;
		const ai::BotNavigationWorld world{ nav.get(), &*built, &materials, query->get(), &paths };
		ai::BotNavigationParams params;
		params.clusters_ahead = 2;
		ai::BotNavigation navigation(3, params);
		sim::Vec3 position{ 10.0f, 0.0f, 10.0f };
		REQUIRE(navigation.init_pathfinding(world, position, { 50.0f, 0.0f, 10.0f }, 0));
		CHECK(navigation.is_path_search_pending());
		CHECK(navigation.cluster_path().size() > 2);
		bool crossed_wall = false;
		sim::Tick tick = 0;
		for (; tick < 3000 && navigation.state() != ai::BotNavigationState::Arrived; ++tick) {
			paths.run();
			navigation.update(world, position, tick);
			REQUIRE(navigation.state() != ai::BotNavigationState::Failed);
			if (navigation.state() == ai::BotNavigationState::Following) {
				const sim::Vec3 steer = navigation.steer_point();
				const float dx = steer.x - position.x, dz = steer.z - position.z;
				const float d = std::sqrt(dx * dx + dz * dz);
				if (d > 1e-3f) {
					const float step = std::min(d, 0.1f);
					position = { position.x + dx / d * step, steer.y, position.z + dz / d * step };
				}
			}
			crossed_wall = crossed_wall || (position.x > 29.0f && position.x < 31.0f && position.z < 50.0f);
		}
		CHECK(navigation.state() == ai::BotNavigationState::Arrived);
		CHECK_FALSE(crossed_wall);
		CHECK(navigation.searches() > 1);
		CHECK(navigation.cluster_cursor() > 0);
		std::printf("bot navigation: arrived after %u ticks, %u polygon searches over %zu clusters\n", tick,
				navigation.searches(), navigation.cluster_path().size());

		ai::BotNavigation stuck(4, params);
		REQUIRE(stuck.init_pathfinding(world, { 10.0f, 0.0f, 10.0f }, { 50.0f, 0.0f, 10.0f }, 0));
		for (sim::Tick t = 0; t <= params.progress_ticks + 1; ++t) {
			paths.run();
			stuck.update(world, { 10.0f, 0.0f, 10.0f }, t);
		}
		CHECK(stuck.is_stuck());
		CHECK_FALSE(ai::BotNavigation(5).init_pathfinding(world, { 500.0f, 0.0f, 500.0f }, { 50.0f, 0.0f, 10.0f }, 0));
	}

	TEST_CASE("strategic objects: control-point areas take their owner, extents, gravity and neighbours") {
		FakeStrategicGame game;
		game.points = { { 100.0f, 5.0f, 40.0f }, { -60.0f, 1.0f, 0.0f } };
		game.owners = { 1, 0 };
		game.takeable = { false, true };
		ai::StrategicServices services;
		services.game = &game;
		ai::AIStrategicObjectManager manager(services);
		REQUIRE(manager.create_from_control_point("hq", 0, 10.0f, ""));
		REQUIRE(manager.create_from_control_point("flag", 1, 12.0f, ""));
		CHECK_FALSE(manager.create_from_control_point("flag", 1, 12.0f, ""));
		REQUIRE(manager.create("free", { 0.0f, 0.0f }, { 20.0f, 20.0f }, 3.0f, 20.0f, ""));
		REQUIRE(manager.add_two_way_neighbour("hq", "flag"));
		manager.add_way_point({ 1.0f, 2.0f, 3.0f }, 0, "hq", "flag");
		manager.post_load_init_areas();
		REQUIRE(manager.number_of_strategic_objects() == 3);
		ai::AIStrategicArea *hq = manager.strategic_area("hq");
		ai::AIStrategicArea *flag = manager.strategic_area("flag");
		ai::AIStrategicArea *free = manager.strategic_area("free");
		CHECK(hq->index() == 0);
		CHECK(hq->position(1).x == doctest::Approx(100.0f));
		CHECK(hq->position(2).y == doctest::Approx(40.0f));
		CHECK(hq->x_extent(1) == doctest::Approx(20.0f));
		CHECK(hq->height() == doctest::Approx(5.0f));
		const ai::Vec3 order = hq->order_position(0);
		CHECK(order.x == doctest::Approx(100.0f));
		CHECK(order.y == doctest::Approx(5.5f));
		CHECK(hq->map_data()[0].island == 3u);
		CHECK(free->height() == doctest::Approx(3.0f));
		CHECK(free->order_position(-1).x == doctest::Approx(20.0f));
		CHECK_FALSE(hq->is_area_takeable());
		CHECK(flag->is_area_takeable());
		CHECK_FALSE(free->is_area_takeable());
		const std::vector<std::unique_ptr<ai::SAWayPoint>> *points = manager.way_points(1, 0);
		REQUIRE(points != nullptr);
		REQUIRE(points->size() == 1);
		CHECK((*points)[0]->polygon() == 7u);
		CHECK(hq->gravity(ai::Vec3{ 100.0f, 0.0f, 40.0f }, 1) == doctest::Approx(hq->gravity(0.5f, 1)));
		CHECK(hq->gravity(ai::Vec3{ 110.0f, 0.0f, 40.0f }, 1) == doctest::Approx(hq->gravity(0.5f, 1) / 100.0f));
		CHECK(manager.closest_object({ 99.0f, 0.0f, 40.0f }, 1) == hq);

		FakeTimer timer;
		ai::AiSettings settings;
		ai::SaiServices sai_services;
		sai_services.timer = &timer;
		sai_services.settings = &settings;
		sai_services.objects = &manager;
		for (int side = 1; side <= 2; ++side) {
			ai::Sai sai(side, sai_services);
			for (ai::AIStrategicObject *object : manager.strategic_objects()) {
				bool changed = false;
				object->update(side, sai, changed);
			}
			CHECK(hq->status(side) == (side == 1 ? ai::StrategicStatus::Owned : ai::StrategicStatus::Hostile));
			CHECK(flag->status(side) == ai::StrategicStatus::Neutral);
			CHECK(flag->has_neighbour_with_status(
					side == 1 ? ai::StrategicStatus::Owned : ai::StrategicStatus::Hostile, side));
			CHECK(sai.have_any_owned_control_points(side) == (side == 1));
			CHECK_FALSE(sai.have_any_owned_and_takeable_control_points(side));
			CHECK_FALSE(sai.own_all_takeable_control_points(side));
		}
		game.owners[1] = 2;
		ai::Sai sai2(2, sai_services);
		bool changed = false;
		flag->update(2, sai2, changed);
		CHECK(changed);
		CHECK(flag->status(2) == ai::StrategicStatus::Owned);
		CHECK(sai2.own_all_takeable_control_points(2));
	}

	TEST_CASE("strategic objects: a control point's vehicle order position is the nearest vehicle-map point outside "
			  "its radius, its soldier order position the point itself") {
		FakeStrategicGame game;
		game.points = { { 0.0f, 0.0f, 0.0f } };
		game.owners = { 0 };
		game.takeable = { true };
		game.maps = 2;
		game.vehicle_hole = 12.0f;
		ai::StrategicServices services;
		services.game = &game;
		ai::AIStrategicObjectManager manager(services);
		REQUIRE(manager.create_from_control_point("a", 0, 10.0f, ""));
		manager.post_load_init_areas();
		const ai::AIStrategicArea &a = *manager.strategic_area("a");
		const ai::Vec3 foot = a.order_position(0);
		const ai::Vec3 drive = a.order_position(1);
		CHECK(std::hypot(foot.x, foot.z) < 0.01f);
		CHECK(std::hypot(drive.x, drive.z) == doctest::Approx(12.0f).epsilon(0.001));
		CHECK(a.valid_order_position(1, drive));
		CHECK_FALSE(a.valid_order_position(1, foot));
		ai::AIRandom random(ai::AIRandom::seed_for(3, 1));
		random.init();
		ai::OrderGoals goals;
		a.order_normal_goals(1, {}, { 3.0f, 0.0f, 1.0f }, 1, 0.8f, random, goals);
		REQUIRE(goals.size() == 1);
		CHECK(a.valid_order_position(1, goals.front().first));
	}

	TEST_CASE("strategic objects: orderNormalBot's arms give a WPMoveTo goal list: a control point near the bot or "
			  "drawn around it, an owned area's own spot, one goal per area on a route") {
		FakeStrategicGame game;
		game.points = { { 0.0f, 0.0f, 0.0f }, { 100.0f, 0.0f, 0.0f }, { 200.0f, 0.0f, 0.0f } };
		game.owners = { 0, 1, 1 };
		game.takeable = { true, true, true };
		game.maps = 2;
		game.vehicle_hole = 12.0f;
		ai::StrategicServices services;
		services.game = &game;
		ai::AIStrategicObjectManager manager(services);
		REQUIRE(manager.create_from_control_point("a", 0, 10.0f, ""));
		REQUIRE(manager.create_from_control_point("b", 1, 10.0f, ""));
		REQUIRE(manager.create_from_control_point("c", 2, 10.0f, ""));
		REQUIRE(manager.add_two_way_neighbour("a", "b"));
		REQUIRE(manager.add_two_way_neighbour("b", "c"));
		manager.post_load_init_areas();
		ai::AIStrategicArea &a = *manager.strategic_area("a");
		ai::AIStrategicArea &b = *manager.strategic_area("b");
		ai::AIStrategicArea &c = *manager.strategic_area("c");
		a.set_status(1, ai::StrategicStatus::Neutral);
		b.set_status(1, ai::StrategicStatus::Owned);
		c.set_status(1, ai::StrategicStatus::Owned);

		ai::AIRandom random(ai::AIRandom::seed_for(3, 1));
		random.init();
		CHECK(a.is_orderable_control_point(1));
		CHECK_FALSE(b.is_orderable_control_point(1));
		ai::OrderGoals goals;
		CHECK(a.order_normal_goals(1, {}, { 300.0f, 0.0f, 0.0f }, 0, 0.8f, random, goals) == 0.0f);
		REQUIRE(goals.size() == 1);
		CHECK(goals.front().second == a.index());
		const float drawn = std::hypot(goals.front().first.x, goals.front().first.z);
		CHECK(drawn <= 8.0f);
		CHECK(drawn >= 0.4f);
		goals.clear();
		a.order_normal_goals(1, {}, { 3.0f, 0.0f, 1.0f }, 0, 0.8f, random, goals);
		REQUIRE(goals.size() == 1);
		CHECK(goals.front().first.x == 3.0f);
		CHECK(goals.front().first.z == 1.0f);

		goals.clear();
		const float size = b.size(1);
		CHECK(b.order_normal_goals(1, {}, { 102.0f, 0.0f, 3.0f }, 0, 0.8f, random, goals) ==
				doctest::Approx(size * 0.25f + 0.8f));
		REQUIRE(goals.size() == 1);
		CHECK(goals.front().first.x == 102.0f);

		goals.clear();
		const ai::AIStrategicObject *route[] = { &b, &a };
		CHECK(a.order_normal_goals(1, route, { 200.0f, 0.0f, 0.0f }, 0, 0.8f, random, goals) == 0.0f);
		REQUIRE(goals.size() == 2);
		CHECK(goals.front().second == b.index());
		CHECK(b.is_inside(goals.front().first));
		CHECK(goals.back().second == a.index());
		CHECK(std::hypot(goals.back().first.x, goals.back().first.z) <= 8.0f);

		a.validate_distances(1);
		const std::list<const ai::AIStrategicObject *> *from_c = a.route_from(1, c.index());
		REQUIRE(from_c != nullptr);
		CHECK(std::vector<const ai::AIStrategicObject *>(from_c->begin(), from_c->end()) ==
				std::vector<const ai::AIStrategicObject *>{ &c, &b, &a });
	}

	TEST_CASE("sai: the staged update runs its stages in order within the budget and routes to the no-area stage") {
		FakeStrategicGame game;
		game.points = { { 0.0f, 0.0f, 0.0f } };
		game.owners = { 2 };
		ai::StrategicServices services;
		services.game = &game;
		ai::AIStrategicObjectManager manager(services);
		REQUIRE(manager.create_from_control_point("a", 0, 10.0f, ""));
		REQUIRE(manager.create("b", { 0.0f, 0.0f }, { 50.0f, 0.0f }, 0.0f, 10.0f, ""));
		manager.post_load_init_areas();
		FakeTimer timer;
		timer.tick = 60 * 60;
		ai::AiSettings settings;
		RecordingDecisions decisions;
		ai::SaiServices sai_services;
		sai_services.timer = &timer;
		sai_services.settings = &settings;
		sai_services.objects = &manager;
		sai_services.decisions = &decisions;
		ai::Sai sai(1, sai_services);
		CHECK(sai.is_friend(1));
		CHECK(sai.is_enemy(2));
		CHECK_FALSE(sai.is_enemy(1));
		sai.update(1.0);
		CHECK(sai.stage() == ai::SaiStage::StrategicObjects);
		CHECK(sai.own_state()[20] == doctest::Approx(2.0f));
		sai.update(1.0);
		CHECK(sai.stage() == ai::SaiStage::NoAreas);
		CHECK(sai.completed_updates() == 0);
		sai.update(1.0);
		CHECK(sai.stage() == ai::SaiStage::Done);
		CHECK(sai.completed_updates() == 1);
		const std::vector<std::string> expected{ "choose_strategy", "temperatures", "bot_positions", "distribution",
			"resources", "no_areas" };
		CHECK(decisions.calls == expected);
		sai.update(1.0);
		CHECK(sai.stage() == ai::SaiStage::StrategicObjects);
		CHECK(sai.completed_updates() == 1);
		CHECK(sai.own_state()[15] == doctest::Approx(60.0f));
		CHECK(sai.own_state()[21] == doctest::Approx(1.0f));
		CHECK(sai.own_state()[20] == doctest::Approx(1.0f));
		CHECK(sai.enemy_state()[19] == doctest::Approx(1.0f));
		CHECK(sai.own_state()[ai::kSaiStateCount - 1] == doctest::Approx(1.0f));

		decisions.calls.clear();
		game.owners = { 1 };
		timer.step = 1.0;
		ai::Sai sliced(1, sai_services);
		uint32_t calls = 0;
		while (sliced.completed_updates() == 0 && calls < 64) {
			sliced.update(0.5);
			++calls;
		}
		CHECK(sliced.completed_updates() == 1);
		CHECK(calls > 10);
		const std::vector<std::string> owned{ "release", "release", "choose_strategy", "temperatures", "bot_positions",
			"distribution", "resources", "defence", "attack" };
		CHECK(decisions.calls == owned);

		ai::EnemyStatistics statistics(2, 1.0f);
		const float strength[2] = { 4.0f, 2.0f };
		const int count[2] = { 2, 0 };
		statistics.sample(strength, count);
		const float half[2] = { 0.0f, 4.0f };
		const int none[2] = { 0, 2 };
		statistics.sample(half, none);
		CHECK(statistics.strength(0) == doctest::Approx(2.0f));
		CHECK(statistics.strength(1) == doctest::Approx(3.0f));
		CHECK(statistics.count(1) == doctest::Approx(1.0f));
		CHECK(statistics.samples() == 2);
	}

	TEST_CASE("area heat: an area takes the heat of the cells whose centres lie within its radius") {
		std::vector<float> heat(8 * 8, 0.0f);
		heat[size_t(2 * 8 + 3)] = 2.0f;
		heat[size_t(2 * 8 + 4)] = 1.0f;
		heat[size_t(7 * 8 + 7)] = 5.0f;
		const sim::Vec3 origin{ 0.0f, 0.0f, 0.0f };
		CHECK(host::area_heat(heat, 8, origin, 16.0f, { 56.0f, 0.0f, 40.0f }, 1.0f) == doctest::Approx(2.0f));
		CHECK(host::area_heat(heat, 8, origin, 16.0f, { 64.0f, 0.0f, 40.0f }, 8.0f) == doctest::Approx(3.0f));
		CHECK(host::area_heat(heat, 8, origin, 16.0f, { 64.0f, 0.0f, 40.0f }, 200.0f) == doctest::Approx(8.0f));
		CHECK(host::area_heat(heat, 8, origin, 0.0f, { 64.0f, 0.0f, 40.0f }, 8.0f) == 0.0f);
	}
}

namespace {

struct ModeLevel {
	std::shared_ptr<const host::SharedLevel> shared;
	std::shared_ptr<const host::BotLevel> bots;
	std::vector<core::level::ModeObjectiveDef> objectives;
	double seconds = 0.0;
	std::string error;
};

ModeLevel load_mode_level(
		std::shared_ptr<core::Install> p_install, const core::InstallReader &p_reader, const std::string &p_mode) {
	ModeLevel out;
	const auto start = std::chrono::steady_clock::now();
	const std::filesystem::path root = bf3::test::process_scratch("ai-world-" + p_mode);
	core::Cache cache;
	core::CacheOptions co;
	co.root = root;
	co.guard = p_reader.write_guard();
	std::string detail;
	if (cache.open(std::move(co), &detail) != core::CacheStatus::Ok) {
		out.error = detail;
		return out;
	}
	core::Result<host::LevelDatabase> db = host::open_level_database(p_install, "MP_Subway", p_mode, 0, nullptr);
	if (!db) {
		out.error = db.error().message;
		return out;
	}
	host::SharedLoadOptions so;
	so.cache = &cache;
	so.tuning = bf3::test::gunplay::shipped_motor_tuning();
	core::Result<std::shared_ptr<const host::SharedLevel>> shared = host::load_shared_level(*db, so, nullptr);
	if (!shared) {
		out.error = shared.error().message;
		return out;
	}
	out.shared = *shared;
	host::BotLoadOptions bo;
	bo.cache = &cache;
	bo.threads = std::max(1u, std::thread::hardware_concurrency() / 4u);
	core::Result<std::shared_ptr<const host::BotLevel>> bots = host::load_bot_level(*db, *out.shared, bo, nullptr);
	if (!bots) {
		out.error = bots.error().message;
		return out;
	}
	out.bots = *bots;
	core::Result<core::level::ModeAreas> areas = core::level::read_mode_areas(*db->world);
	if (areas) {
		out.objectives = areas->objectives;
	}
	cache.close();
	std::error_code ec;
	std::filesystem::remove_all(root, ec);
	out.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
	return out;
}

void check_pathable(const host::BotLevel &p_level) {
	const ai::MaterialManager materials;
	ai::ClusterNodeManager nodes;
	std::vector<uint32_t> path;
	size_t pairs = 0;
	for (size_t i = 0; i < p_level.areas.size(); ++i) {
		const host::BotStrategicArea &a = p_level.areas[i];
		REQUIRE(a.cluster != ai::kNoCluster);
		CHECK_MESSAGE(sim::nav_poly_component(*p_level.nav, p_level.components, a.poly) == p_level.main_component,
				a.name << " is off the main component");
		for (size_t j = i + 1; j < p_level.areas.size(); ++j) {
			const float cost =
					p_level.clusters->graph.shortest_path(a.cluster, p_level.areas[j].cluster, materials, nodes, path);
			CHECK_MESSAGE(cost >= 0.0f, a.name << " to " << p_level.areas[j].name << " has no cluster path");
			const float back =
					p_level.clusters->graph.shortest_path(p_level.areas[j].cluster, a.cluster, materials, nodes, path);
			CHECK_MESSAGE(back >= 0.0f, p_level.areas[j].name << " to " << a.name << " has no cluster path");
			++pairs;
		}
	}
	std::printf("ai world: %s %s: %zu areas, %zu pairs pathable over %u clusters (%u portals, %zu polygons)\n",
			p_level.level.c_str(), p_level.mode.c_str(), p_level.areas.size(), pairs, p_level.clusters->cluster_count(),
			p_level.clusters->graph.number_of_portals(), p_level.clusters->poly_cluster.size());
}

}

TEST_SUITE("ai-world-install") {
	TEST_CASE("ai world: Metro TDM areas, Metro CQL control points and the perception courier for 32 bots; the two "
			  "levels' derived StrategicAreas.ai differ and round-trip through the cache") {
		test::tdm::TdmLevel *level = test::tdm::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		std::future<ModeLevel> cql = std::async(
				std::launch::async, [&] { return load_mode_level(level->install, *level->reader, "ConquestLarge0"); });

		const host::BotLevel &tdm = *level->bots;
		REQUIRE(tdm.clusters != nullptr);
		std::set<uint32_t> covered;
		size_t spawn_rows = 0;
		for (const host::BotPointRow &row : tdm.points) {
			spawn_rows += row.kind == host::BotPointRow::Kind::Spawn ? 1 : 0;
		}
		for (const host::BotStrategicArea &area : tdm.areas) {
			CHECK(area.kind == host::BotStrategicArea::Kind::TdmCluster);
			CHECK_FALSE(area.takeable);
			CHECK(area.team == 0);
			for (const uint32_t s : area.spawns) {
				CHECK_MESSAGE(covered.insert(s).second, "spawn " << s << " is in two areas");
			}
		}
		CHECK(spawn_rows == 102);
		CHECK(covered.size() == spawn_rows);
		CHECK(tdm.areas.size() >= 4);
		CHECK(tdm.areas.size() <= 12);
		check_pathable(tdm);
		std::printf("ai world: Metro TDM strategic map built in %.3f s\n", tdm.seconds_strategic);

		host::AiWorldConfig config;
		config.level = level->bots;
		config.static_world = level->shared->static_world;
		config.seed = 7;
		config.squad_size = level->shared->squad_size;
		config.areas = host::derive_strategic_areas(tdm);
		std::unique_ptr<host::HostAiWorld> world;
		size_t player_mismatches = 0, players_seen = 0, downed_seen = 0;
		size_t health_mismatches = 0, healths_seen = 0, full_mismatches = 0, fulls_seen = 0;
		size_t reloads_seen = 0, tactical_seen = 0, falls_seen = 0, ballistic_off = 0;
		std::array<uint32_t, 64> cursor{};
		std::array<sim::Tick, 64> fired{};
		std::vector<sim::bots::HeardShot> heard;
		size_t compared = 0, detections = 0, partial = 0, live_facings = 0;
		bool mismatch = false;
		test::tdm::TdmRunConfig run;
		run.peer = false;
		run.bots = 32;
		run.max_ticks = 60 * 40;
		run.hashes = false;
		run.on_tick = [&](sim::Tick p_tick, host::GameServer &r_server, test::tdm::ScriptedPeer *) {
			const host::ServerView &view = r_server.view();
			if (world == nullptr) {
				if (const host::Gunplay *gunplay = r_server.gunplay()) {
					config.full_rounds = [gunplay](
												 uint8_t p_slot, uint8_t p_weapon, uint16_t p_def, uint8_t p_variant) {
						return host::full_rounds(
								gunplay->table().def(p_def, p_variant), p_weapon, gunplay->effects(p_slot));
					};
					config.max_health = gunplay->level().max_health;
					config.weapon_def = [gunplay](uint16_t p_def, uint8_t p_variant) {
						return &gunplay->table().def(p_def, p_variant);
					};
				}
				core::Result<std::unique_ptr<host::HostAiWorld>> made = host::HostAiWorld::create(config);
				REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
				world = std::move(*made);
				for (uint8_t s = 0; s < 32; ++s) {
					world->add_bot(s);
				}
				REQUIRE(world->strategic().number_of_strategic_objects() == int(tdm.areas.size()));
			}
			if (r_server.gunplay() != nullptr) {
				for (const sim::weapons::ShotEvent &shot : r_server.gunplay()->interval_shots()) {
					if (shot.player_slot < 64 && shot.shot_index >= cursor[shot.player_slot]) {
						cursor[shot.player_slot] = shot.shot_index + 1;
						fired[shot.player_slot] = p_tick;
						heard.push_back({ uint8_t(shot.player_slot), shot.origin, p_tick });
					}
				}
			}
			heard.erase(std::remove_if(heard.begin(), heard.end(),
								[&](const sim::bots::HeardShot &p_s) { return p_s.tick + 30 < p_tick; }),
					heard.end());
			std::array<uint8_t, 64> firing{};
			for (size_t s = 0; s < 64; ++s) {
				firing[s] = fired[s] != 0 && p_tick - fired[s] <= 30 ? 1 : 0;
			}
			world->step(view, heard, firing, p_tick);
			if (p_tick % 6 != 0) {
				return;
			}
			const size_t slots = std::min<size_t>(view.states().size(), 64);
			const ai::SquadWorld &squad_world = *world->world().squads;
			size_t teamed = 0;
			for (size_t s = 0; s < slots; ++s) {
				const uint8_t slot = uint8_t(s);
				const ai::SquadPlayer *p = squad_world.player(int(s));
				const bool down = std::any_of(view.downed().begin(), view.downed().end(),
						[&](const host::DownedSoldier &p_d) { return p_d.slot == slot; });
				if (view.team(slot) == 0) {
					player_mismatches += p != nullptr ? 1 : 0;
					continue;
				}
				++teamed;
				if (p == nullptr || p->id() != int(s) || p->side() != int(view.team(slot)) ||
						p->is_alive() != view.alive(slot) || p->is_man_down() != down || p->is_ai() != (s < 32) ||
						p->spawn_kit() != host::bf2_kit_bin(view.kit(slot)) ||
						(p->current_vehicle() != p->soldier()) !=
								(view.server_vehicles() != nullptr && view.server_vehicles()->seated(slot)) ||
						(p->soldier() == nullptr) == view.alive(slot) ||
						(p->soldier() != nullptr && p->soldier()->position() != view.states()[s].position)) {
					++player_mismatches;
				}
				++players_seen;
				downed_seen += down ? 1 : 0;
				const ai::AiObject *const soldier = p != nullptr ? p->soldier() : nullptr;
				if (soldier != nullptr && soldier->physical() != nullptr && r_server.gunplay() != nullptr) {
					const float share = view.states()[s].health / r_server.gunplay()->level().max_health;
					health_mismatches +=
							std::fabs(soldier->physical()->health() - std::clamp(share, 0.0f, 1.0f)) > 1e-6f ? 1 : 0;
					healths_seen += share < 1.0f ? 1 : 0;
					const sim::weapons::WeaponSlotState &primary = view.weapons(slot).slots[0];
					const ai::AiObjectArmament *const arms = soldier->armament();
					if (arms != nullptr && arms->weapons().size() > 2 && primary.def != sim::weapons::kNoWeapon) {
						const int32_t full =
								host::full_rounds(r_server.gunplay()->table().def(primary.def, primary.variant), 0,
										r_server.gunplay()->effects(slot));
						full_mismatches += arms->weapons()[2]->max_ammo() != std::max(full, 0) ? 1 : 0;
						++fulls_seen;
					}
					const sim::weapons::SoldierWeaponsState &ws = view.weapons(slot);
					const sim::weapons::WeaponSlotState &held = ws.slots[ws.active];
					const auto at =
							std::find(host::kBf2ArmamentSlots.begin(), host::kBf2ArmamentSlots.end(), ws.active);
					if (arms != nullptr && held.def != sim::weapons::kNoWeapon && at != host::kBf2ArmamentSlots.end()) {
						const sim::weapons::WeaponSimDef &d = r_server.gunplay()->table().def(held.def, held.variant);
						const ai::AiWeapon &w = *arms->weapons()[size_t(at - host::kBf2ArmamentSlots.begin())];
						const sim::weapons::SimTime reload =
								d.reload_delay + (held.magazine > 0 ? d.reload_tactical : d.reload_empty);
						const float fall =
								sim::weapons::fires_round(d.projectile) ? -d.projectile.gravity / config.gravity : 1.0f;
						reloads_seen += w.reload_time() > 0.0f ? 1 : 0;
						tactical_seen += held.magazine > 0 && d.reload_tactical != d.reload_empty ? 1 : 0;
						falls_seen += w.gravity_modifier() != 1.0f ? 1 : 0;
						ballistic_off += w.reload_time() != float(sim::weapons::units_to_seconds(reload)) ||
										w.gravity_modifier() != fall
								? 1
								: 0;
					}
				}
			}
			player_mismatches += squad_world.all_players().size() != teamed ? 1 : 0;
			for (int side = 1; side <= 2; ++side) {
				std::map<uint8_t, const sim::bots::PerceivedEnemy *> detected;
				size_t enemies_alive = 0;
				for (size_t s = 0; s < slots; ++s) {
					enemies_alive +=
							view.alive(uint8_t(s)) && view.team(uint8_t(s)) != side && view.team(uint8_t(s)) != 0 ? 1
																												  : 0;
				}
				for (const uint8_t bot : world->bots()) {
					if (bot >= slots || view.team(bot) != side) {
						continue;
					}
					for (const sim::bots::PerceivedEnemy &e : world->perception(bot)->enemies()) {
						if (e.detected && (detected[e.slot] == nullptr || e.last_seen > detected[e.slot]->last_seen)) {
							detected[e.slot] = &e;
						}
					}
				}
				size_t known_enemies = 0;
				for (size_t s = 0; s < slots; ++s) {
					const uint32_t handle = world->information_of(side, uint8_t(s));
					const bool enemy = view.team(uint8_t(s)) != side;
					if (!enemy) {
						const bool own = view.alive(uint8_t(s)) && view.team(uint8_t(s)) == side;
						if (own != (handle != ai::kNoHandle)) {
							mismatch = true;
						}
						continue;
					}
					const auto found = detected.find(uint8_t(s));
					if ((found != detected.end()) != (handle != ai::kNoHandle)) {
						mismatch = true;
						continue;
					}
					if (handle == ai::kNoHandle) {
						continue;
					}
					++known_enemies;
					const ai::Information *information = world->information().information(handle);
					REQUIRE(information != nullptr);
					const sim::Vec3 at = information->position();
					const sim::Vec3 want = found->second->last_position;
					if (at.x != want.x || at.y != want.y || at.z != want.z ||
							information->side() != int(view.team(uint8_t(s)))) {
						mismatch = true;
					}
					const ai::Vec3 facing = information->facing();
					if (facing.x != 0.0f || facing.y != 0.0f || facing.z != 1.0f) {
						++live_facings;
					}
				}
				std::vector<uint32_t> in_grid;
				world->grid(side).all_information(in_grid, nullptr);
				size_t own_alive = 0;
				for (size_t s = 0; s < slots; ++s) {
					own_alive += view.alive(uint8_t(s)) && view.team(uint8_t(s)) == side ? 1 : 0;
				}
				CHECK(in_grid.size() == own_alive + known_enemies);
				detections += known_enemies;
				partial += known_enemies < enemies_alive ? 1 : 0;
				++compared;
			}
		};
		core::Result<test::tdm::TdmRunResult> result = test::tdm::run_tdm(*level, run);
		REQUIRE_MESSAGE(result.ok(), (result.ok() ? std::string() : result.error().message));
		CHECK_FALSE(mismatch);
		CHECK(live_facings == 0);
		CHECK(compared > 600);
		CHECK(detections > 0);
		CHECK(partial > 0);
		CHECK(world->perception_ticks() > 0);
		std::printf("ai world: courier compared %zu side ticks, %zu perceived enemy records, %zu partial views, %u "
					"perception updates\n",
				compared, detections, partial, world->perception_ticks());
		CHECK(player_mismatches == 0);
		CHECK(players_seen > 0);
		CHECK(downed_seen > 0);
		CHECK(health_mismatches == 0);
		CHECK(healths_seen > 0);
		CHECK(full_mismatches == 0);
		CHECK(fulls_seen > 0);
		std::printf("ai world: %zu held weapons with a reload time (%zu tactical), %zu with a fall off the world's "
					"gravity, %zu off the weapon data\n",
				reloads_seen, tactical_seen, falls_seen, ballistic_off);
		CHECK(reloads_seen > 0);
		CHECK(tactical_seen > 0);
		CHECK(falls_seen > 0);
		CHECK(ballistic_off == 0);
		std::printf("ai world: %zu soldier samples below full health, %zu primary maxima from the spawn fill\n",
				healths_seen, fulls_seen);
		CHECK(world->max_number_of_squads() == 33);
		CHECK(world->max_number_of_squad_members() == 4);
		CHECK(world->bot_from_player_id(0) == nullptr);
		std::printf("ai world: squad world matched %zu player samples, %zu of them down\n", players_seen, downed_seen);

		ModeLevel conquest = cql.get();
		REQUIRE_MESSAGE(conquest.error.empty(), conquest.error);
		const host::BotLevel &cq = *conquest.bots;
		size_t flags = 0, hqs = 0;
		for (const core::level::ModeObjectiveDef &o : conquest.objectives) {
			flags += o.kind == core::level::ModeObjectiveDef::Kind::Flag ? 1 : 0;
			hqs += o.kind == core::level::ModeObjectiveDef::Kind::Hq ? 1 : 0;
		}
		CHECK(flags > 0);
		CHECK(hqs == 2);
		size_t area_flags = 0, area_hqs = 0;
		std::set<int> hq_teams;
		for (const host::BotStrategicArea &area : cq.areas) {
			REQUIRE(area.objective < conquest.objectives.size());
			CHECK(area.team == conquest.objectives[area.objective].team);
			if (area.kind == host::BotStrategicArea::Kind::Flag) {
				++area_flags;
				CHECK(area.takeable);
			} else if (area.kind == host::BotStrategicArea::Kind::Hq) {
				++area_hqs;
				CHECK_FALSE(area.takeable);
				hq_teams.insert(area.team);
			}
		}
		CHECK(area_flags == flags);
		CHECK(area_hqs == hqs);
		CHECK(hq_teams == std::set<int>{ 1, 2 });
		check_pathable(cq);
		host::AiWorldConfig cq_config;
		cq_config.level = conquest.bots;
		cq_config.static_world = conquest.shared->static_world;
		CHECK_FALSE(host::HostAiWorld::create(cq_config).ok());
		cq_config.areas = host::derive_strategic_areas(cq);
		core::Result<std::unique_ptr<host::HostAiWorld>> cq_world = host::HostAiWorld::create(cq_config);
		REQUIRE_MESSAGE(cq_world.ok(), (cq_world.ok() ? std::string() : cq_world.error().message));
		ai::AiSettings settings;
		for (int side = 1; side <= 2; ++side) {
			ai::SaiServices services;
			services.objects = &(*cq_world)->strategic();
			services.settings = &settings;
			ai::Sai sai(side, services);
			for (size_t i = 0; i < cq.areas.size(); ++i) {
				ai::AIStrategicArea *area = (*cq_world)->area(i);
				REQUIRE(area != nullptr);
				bool changed = false;
				area->update(side, sai, changed);
				const int team = cq.areas[i].team;
				const ai::StrategicStatus want = team == 0 ? ai::StrategicStatus::Neutral
						: team == side					   ? ai::StrategicStatus::Owned
														   : ai::StrategicStatus::Hostile;
				CHECK_MESSAGE(area->status(side) == want, cq.areas[i].name);
				CHECK(area->is_area_takeable() == cq.areas[i].takeable);
				CHECK(area->order_positions_initialised());
				const ai::Vec3 order = area->order_position(0);
				CHECK(std::fabs(order.x - cq.areas[i].centre.x) < 2.5f);
				CHECK(std::fabs(order.z - cq.areas[i].centre.z) < 2.5f);
			}
		}
		std::printf("ai world: Metro CQL %zu flags and %zu HQs (loaded in %.1f s), TDM fixture %.1f s\n", area_flags,
				area_hqs, conquest.seconds, level->seconds_load);

		const std::vector<ai::StrategicAreaDef> tdm_defs = host::derive_strategic_areas(tdm);
		const std::vector<ai::StrategicAreaDef> cq_defs = host::derive_strategic_areas(cq);
		CHECK(tdm.ai_areas == ai::format_strategic_areas(tdm_defs));
		CHECK(cq.ai_areas == ai::format_strategic_areas(cq_defs));
		CHECK(tdm.ai_areas != cq.ai_areas);
		REQUIRE(tdm_defs.size() == tdm.areas.size());
		REQUIRE(cq_defs.size() == cq.areas.size());
		REQUIRE(world != nullptr);
		const auto index_of = [](const std::vector<ai::StrategicAreaDef> &p_defs, const std::string &p_name) {
			return size_t(std::find_if(p_defs.begin(), p_defs.end(), [&](const ai::StrategicAreaDef &p_d) {
				return p_d.name == p_name;
			}) - p_defs.begin());
		};
		const auto lists = [](const std::vector<ai::StrategicAreaDef> &p_defs, const std::string &p_name,
								   const std::string &p_other) {
			const auto found = std::find_if(
					p_defs.begin(), p_defs.end(), [&](const ai::StrategicAreaDef &p_d) { return p_d.name == p_name; });
			return found != p_defs.end() &&
					std::find(found->neighbours.begin(), found->neighbours.end(), p_other) != found->neighbours.end();
		};
		for (size_t i = 0; i < tdm_defs.size(); ++i) {
			CHECK_FALSE(tdm_defs[i].from_control_point);
			CHECK(tdm_defs[i].centre[0] == tdm.areas[i].centre.x);
			std::vector<std::pair<float, size_t>> near;
			for (size_t j = 0; j < tdm_defs.size(); ++j) {
				if (j != i) {
					near.push_back({ ai::distance_sq(tdm.areas[i].centre, tdm.areas[j].centre), j });
				}
			}
			std::sort(near.begin(), near.end());
			for (size_t k = 0; k < std::min<size_t>(2, near.size()); ++k) {
				CHECK(lists(tdm_defs, tdm_defs[i].name, tdm_defs[near[k].second].name));
			}
			for (const std::string &n : tdm_defs[i].neighbours) {
				CHECK(lists(tdm_defs, n, tdm_defs[i].name));
			}
			const ai::AIStrategicArea *area = world->area(i);
			REQUIRE(area != nullptr);
			CHECK(area->index() == int(i));
			REQUIRE(area->neighbours().size() == tdm_defs[i].neighbours.size());
			for (size_t k = 0; k < area->neighbours().size(); ++k) {
				CHECK(static_cast<const ai::AIStrategicArea *>(area->neighbours()[k])->name() ==
						tdm_defs[i].neighbours[k]);
			}
		}
		for (size_t i = 0; i < cq_defs.size(); ++i) {
			CHECK(cq_defs[i].from_control_point);
			CHECK(cq_defs[i].control_point == i);
			CHECK(cq_defs[i].side == cq.areas[i].team);
			CHECK(cq_defs[i].takeable == std::array<bool, 2>{ true, true });
			CHECK((*cq_world)->area(i)->side() == cq.areas[i].team);
			CHECK((*cq_world)->area(i)->is_takeable(1));
			CHECK((*cq_world)->area(i)->is_takeable(2));
			CHECK((*cq_world)->control_point_takeable(uint32_t(i)) == cq.areas[i].takeable);
		}
		CHECK(cq.ai_areas.find("setTakeable") == std::string::npos);
		CHECK(tdm.ai_areas.find("setTakeable") == std::string::npos);
		CHECK(cq.ai_areas.find("aiStrategicArea.layer -1\n") != std::string::npos);
		ai::AiConfig read;
		REQUIRE(ai::run_ai_script(cq.ai_areas, "cq.ai", read).ok());
		CHECK(read.strategic_areas == ai::strategic_areas_by_name(cq_defs));
		CHECK(cq.ai_areas.starts_with("rem *** Create strategic areas ***\n"));
		host::AiWorldConfig renamed_config = cq_config;
		renamed_config.areas[0].name = "Nowhere";
		CHECK_FALSE(host::HostAiWorld::create(renamed_config).ok());

		host::AiWorldConfig own_config = cq_config;
		ai::StrategicAreaDef &own_area = own_config.areas[0];
		REQUIRE_FALSE(own_area.neighbours.empty());
		const std::string dropped = own_area.neighbours.front();
		own_area.neighbours.erase(own_area.neighbours.begin());
		own_area.side = cq.areas[0].team == 1 ? 2 : 1;
		own_area.takeable = { false, true };
		const int own_side = own_area.side;
		own_config.areas = ai::strategic_areas_by_name(own_config.areas);
		REQUIRE(own_config.areas != cq_config.areas);
		core::Result<std::unique_ptr<host::HostAiWorld>> own_world = host::HostAiWorld::create(own_config);
		REQUIRE_MESSAGE(own_world.ok(), (own_world.ok() ? std::string() : own_world.error().message));
		const size_t far = index_of(cq_defs, dropped);
		REQUIRE(far < cq_defs.size());
		CHECK((*own_world)->area(0)->side() == own_side);
		CHECK((*own_world)->area(0)->side() != (*cq_world)->area(0)->side());
		CHECK((*own_world)->area(0)->is_takeable(1));
		CHECK((*own_world)->area(0)->is_takeable(2));
		CHECK((*own_world)->owner_of_control_point(0) == cq.areas[0].team);
		CHECK((*own_world)->owner_of_control_point(0) == (*cq_world)->owner_of_control_point(0));
		CHECK((*own_world)->control_point_takeable(0) == cq.areas[0].takeable);
		CHECK((*own_world)->control_point_takeable(0) == (*cq_world)->control_point_takeable(0));
		CHECK_FALSE((*own_world)->area(0)->is_neighbour((*own_world)->area(far)));
		CHECK((*own_world)->area(far)->is_neighbour((*own_world)->area(0)));
		CHECK((*cq_world)->area(0)->is_neighbour((*cq_world)->area(far)));
		for (size_t i = 0; i < cq.areas.size(); ++i) {
			CHECK((*own_world)->area(i)->index() == int(i));
			CHECK((*own_world)->area(i)->name() == cq.areas[i].name);
		}
		host::AiWorldConfig tdm_own = config;
		tdm_own.areas[0].side = 2;
		tdm_own.areas[0].takeable = { false, true };
		core::Result<std::unique_ptr<host::HostAiWorld>> tdm_world = host::HostAiWorld::create(tdm_own);
		REQUIRE_MESSAGE(tdm_world.ok(), (tdm_world.ok() ? std::string() : tdm_world.error().message));
		CHECK((*tdm_world)->area(0)->side() == 2);
		CHECK((*tdm_world)->area(0)->status(1) == ai::StrategicStatus::Hostile);
		CHECK((*tdm_world)->area(0)->status(2) == ai::StrategicStatus::Owned);
		CHECK_FALSE((*tdm_world)->area(0)->is_takeable(1));
		CHECK((*tdm_world)->area(0)->is_takeable(2));
		CHECK((*tdm_world)->area(1)->side() == 0);
		CHECK((*tdm_world)->area(1)->is_takeable(1));
		CHECK((*tdm_world)->owner_of_control_point(0) == 0);

		const bf3::test::ScratchDir scratch("ai-areas");
		const std::filesystem::path root = scratch.path();
		{
			core::Cache cache;
			core::CacheOptions co;
			co.root = root;
			co.guard = level->reader->write_guard();
			std::string detail;
			REQUIRE_MESSAGE(cache.open(std::move(co), &detail) == core::CacheStatus::Ok, detail);
			core::Sha256Digest install{};
			install.bytes[0] = 1;
			core::Sha256Digest other = install;
			other.bytes[0] = 2;
			const auto cached = [&](const core::Sha256Digest &p_install, const host::BotLevel &p_bots) {
				core::Result<host::CachedAiAreas> got =
						host::cached_strategic_areas(&cache, p_install, "MP_Subway", p_bots);
				REQUIRE_MESSAGE(got.ok(), (got.ok() ? std::string() : got.error().message));
				return *got;
			};
			const host::CachedAiAreas first = cached(install, cq);
			const host::CachedAiAreas again = cached(install, cq);
			host::BotLevel moved = cq;
			moved.areas[0].radius += 1.0f;
			const host::CachedAiAreas stale = cached(install, moved);
			const host::CachedAiAreas elsewhere = cached(other, cq);
			const host::CachedAiAreas tdm_cached = cached(install, tdm);
			CHECK(first.outcome == core::CacheOutcome::Converted);
			CHECK(first.text == cq.ai_areas);
			CHECK(again.outcome == core::CacheOutcome::Hit);
			CHECK(again.text == cq.ai_areas);
			CHECK(stale.outcome == core::CacheOutcome::Converted);
			CHECK(stale.text == ai::format_strategic_areas(host::derive_strategic_areas(moved)));
			CHECK(elsewhere.outcome == core::CacheOutcome::Converted);
			CHECK(tdm_cached.outcome == core::CacheOutcome::Converted);
			CHECK(tdm_cached.text == tdm.ai_areas);
			std::printf(
					"ai areas: Metro TDM %zu areas (%zu bytes), Metro CQL %zu (%zu bytes); cache %s, %s, stale %s\n",
					tdm_defs.size(), tdm.ai_areas.size(), cq_defs.size(), cq.ai_areas.size(),
					core::cache_outcome_name(first.outcome), core::cache_outcome_name(again.outcome),
					core::cache_outcome_name(stale.outcome));
		}
		std::error_code ec;
		std::filesystem::remove_all(root, ec);
		test::tdm::check_install_unchanged(*level);
	}

	TEST_CASE("ai world: the squad service joins, leaves and leads through the server's SquadTable") {
		test::tdm::TdmLevel *level = test::tdm::load_tdm_level_once();
		if (level == nullptr) {
			return;
		}
		host::MatchRulesConfig config;
		config.mode = host::MatchRulesConfig::Mode::Tdm;
		config.preround_override_s = 0.0f;
		core::Result<std::unique_ptr<host::TdmRules>> created =
				host::TdmRules::create(*level->shared, level->bots, config, 3, 64);
		REQUIRE_MESSAGE(created.ok(), (created.ok() ? std::string() : created.error().message));
		host::TdmRules &rules = **created;
		for (uint8_t s = 0; s < 32; ++s) {
			REQUIRE(rules.on_connect(s, true, "") != 0);
		}
		const host::SquadTable &table = rules.squads();
		host::RulesSquadService service(rules);
		std::array<SquadPlayerStub, 32> players;
		size_t leaders = 0;
		for (uint8_t s = 0; s < 32; ++s) {
			players[s].slot = s;
			players[s].team = rules.team_of(s);
			REQUIRE(table.squad_of(s) != 0);
			CHECK(service.is_squad_leader(table.squad_of(s), players[s]) == table.leader(s));
			CHECK_FALSE(service.is_squad_leader(table.squad_of(s) % 32 + 1, players[s]));
			leaders += table.leader(s) ? 1 : 0;
			SquadPlayerStub other_side = players[s];
			other_side.team = 3 - other_side.team;
			CHECK_FALSE(service.is_squad_leader(table.squad_of(s), other_side));
			CHECK_FALSE(service.join_squad(table.squad_of(s), other_side));
		}
		CHECK(leaders == 8);

		const uint8_t team = rules.team_of(0);
		const uint8_t home = table.squad_of(0);
		const std::vector<uint8_t> before(table.members(team, home).begin(), table.members(team, home).end());
		REQUIRE(before.size() == 4);
		const uint8_t lead = before.front();
		const uint8_t heir = before[1];
		CHECK(service.join_squad(home, players[lead]));
		CHECK(table.squad_of(lead) == home);
		CHECK(service.exit_squad(home, players[lead]));
		CHECK(table.squad_of(lead) == 0);
		CHECK_FALSE(service.exit_squad(home, players[lead]));
		CHECK(service.is_squad_leader(home, players[heir]));
		CHECK_FALSE(service.is_squad_leader(home, players[lead]));

		uint8_t full = 0;
		for (uint8_t q = 1; q <= 32 && full == 0; ++q) {
			full = q != home && table.members(team, q).size() == table.squad_size() ? q : 0;
		}
		REQUIRE(full != 0);
		CHECK_FALSE(service.join_squad(full, players[lead]));
		CHECK(table.squad_of(lead) == 0);

		uint8_t empty = 0;
		for (uint8_t q = 1; q <= 32 && empty == 0; ++q) {
			empty = table.members(team, q).empty() ? q : 0;
		}
		REQUIRE(empty != 0);
		REQUIRE(empty < 32);
		const uint64_t revision = table.revision();
		CHECK_FALSE(service.join_squad(empty + 1, players[lead]));
		CHECK(table.revision() == revision);
		CHECK(service.join_squad(empty, players[lead]));
		CHECK(table.squad_of(lead) == empty);
		CHECK(service.is_squad_leader(empty, players[lead]));

		CHECK(service.exit_squad(empty, players[lead]));
		CHECK(service.join_squad(home, players[lead]));
		CHECK(table.squad_of(lead) == home);
		CHECK_FALSE(service.is_squad_leader(home, players[lead]));
		CHECK(table.members(team, home).size() == 4);
		std::printf("ai world: squad service over %zu leaders, %" PRIu64 " squad requests, %" PRIu64 " refused\n",
				leaders, rules.stats().squad_requests, rules.stats().squad_refused);
	}
}
