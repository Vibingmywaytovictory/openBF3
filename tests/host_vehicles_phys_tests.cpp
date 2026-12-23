#include <doctest/doctest.h>

#include "gunplay_fixture.h"
#include "server_ghosts.h"
#include "sim_world_support.h"
#include "tdm_fixture.h"
#include "vehicles/server_vehicles.h"

#include "bf3/host/gunplay.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/soldier_motor.h"
#include "bf3/sim/vehicle_model.h"
#include "bf3/sim/vehicle_types.h"
#include "bf3/sim/vehicle_world.h"
#include "bf3/sim/vehicles/run_over_rules.h"
#include "bf3/sim/vehicles/vehicle_armament.h"
#include "bf3/sim/vehicles/vehicle_obstacles.h"
#include "bf3/sim/water.h"
#include "bf3/sim/weapons/sim_time.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <set>
#include <string>

using namespace bf3;
namespace tdm = bf3::test::tdm;

namespace {

sim::VehicleBodyState body_at(const sim::Vec3 &p_com) {
	sim::VehicleBodyState b;
	b.com_position = p_com;
	return b;
}

struct Walker {
	std::unique_ptr<sim::CollisionWorld> world;
	sim::SoldierMotor motor;
	sim::VehicleObstacles obstacles;
};

std::unique_ptr<Walker> walker_on_floor() {
	const std::shared_ptr<const host::SharedLevel> level = test::gunplay::synthetic_floor();
	REQUIRE(level != nullptr);
	core::Result<std::unique_ptr<sim::CollisionWorld>> world = sim::CollisionWorld::create(level->static_world);
	REQUIRE(world.ok());
	auto w = std::make_unique<Walker>();
	w->world = std::move(*world);
	REQUIRE(w->motor.init(*w->world, level->motor).ok());
	w->motor.set_obstacles(&w->obstacles);
	return w;
}

sim::SoldierState standing(const sim::SoldierMotor &p_motor, float p_x, float p_z, sim::Pose p_pose) {
	sim::SoldierState s =
			p_motor.spawn_state({ p_x, p_motor.params().tuning.character_padding, p_z }, 0, 1, 1000, false);
	for (int i = 0; i < 90; ++i) {
		p_motor.step(s, sim::idle_command(s.tick + 1, 0, 0, p_pose));
	}
	return s;
}

sim::Command toward(sim::Tick p_tick, uint16_t p_yaw, int8_t p_forward, uint32_t p_buttons, sim::Pose p_pose) {
	sim::Command c = sim::idle_command(p_tick, p_yaw, 0, p_pose);
	c.move_forward = p_forward;
	c.buttons = p_buttons;
	return c;
}

}

TEST_SUITE("host-vehicles-phys-unit") {
	TEST_CASE("trees: a soldier walled in by an object's triangles stays inside, and walks out once the object is "
			  "dropped") {
		const std::shared_ptr<const host::SharedLevel> level = test::gunplay::synthetic_floor();
		REQUIRE(level != nullptr);
		std::vector<sim::StaticTriangle> tris;
		sim_world_test::add_floor(tris, -20.0f, -20.0f, 20.0f, 20.0f, 0.0f);
		const size_t walls = tris.size();
		sim_world_test::add_wall_x(tris, -2.0f, -2.0f, 2.0f, 0.0f, 3.0f);
		sim_world_test::add_wall_x(tris, 2.0f, -2.0f, 2.0f, 0.0f, 3.0f);
		for (const float z : { -2.0f, 2.0f }) {
			sim::StaticTriangle a;
			a.v = { sim::Vec3{ -2.0f, 0.0f, z }, sim::Vec3{ -2.0f, 3.0f, z }, sim::Vec3{ 2.0f, 0.0f, z } };
			sim::StaticTriangle b;
			b.v = { sim::Vec3{ 2.0f, 0.0f, z }, sim::Vec3{ -2.0f, 3.0f, z }, sim::Vec3{ 2.0f, 3.0f, z } };
			tris.push_back(a);
			tris.push_back(b);
		}
		for (size_t i = walls; i < tris.size(); ++i) {
			tris[i].object = 9;
		}
		core::Result<std::shared_ptr<const sim::StaticWorldShapes>> shapes = sim::build_static_world(tris);
		REQUIRE(shapes.ok());
		core::Result<std::unique_ptr<sim::CollisionWorld>> world = sim::CollisionWorld::create(*shapes);
		REQUIRE(world.ok());
		auto drops = std::make_shared<sim::StaticDrops>();
		(*world)->set_drops(drops);
		sim::SoldierMotor motor;
		REQUIRE(motor.init(**world, level->motor).ok());
		const auto walk = [&] {
			sim::SoldierState s = standing(motor, 0.0f, 0.0f, sim::Pose::Stand);
			for (int i = 0; i < 180; ++i) {
				motor.step(s, toward(s.tick + 1, 0, 127, 0, sim::Pose::Stand));
			}
			return std::hypot(s.position[0], s.position[2]);
		};
		const float held = walk();
		drops->drop(9);
		const float free = walk();
		std::printf("trees: a soldier walking for 3 s ends %.2f m out while walled in and %.2f m out once dropped\n",
				double(held), double(free));
		CHECK(held < 2.0f);
		CHECK(free > 3.0f);
	}

	TEST_CASE("vehicles: notes R16-RQ-roadkill's run-over: the soldier contact curves on the contact velocity, +1000 "
			  "when the hull's approach speed and the horizontal contact speed both pass "
			  "KillSoldierCollisionSpeedThreshold, none in the exit grace, then the material relation") {
		sim::Curve mp;
		mp.points[0] = { 0.0f, 0.0f };
		mp.points[1] = { 13.9f, 0.0f };
		mp.points[2] = { 14.0f, 20.0f };
		mp.points[3] = { 22.0f, 40.0f };
		mp.points[4] = { 30.0f, 100.0f };
		mp.count = 5;
		const sim::vehicles::SoldierCollisionCurves curves{ &mp, &mp };
		const sim::vehicles::RunOverRule tank{ 5.0f, false };
		const auto head_on = [](float p_speed, float p_contact_speed) {
			sim::ObstacleContact c;
			c.position = { 0.0f, 1.0f, 0.0f };
			c.normal = { 1.0f, 0.0f, 0.0f };
			c.velocity = { p_contact_speed, 0.0f, 0.0f };
			c.hull_velocity = { p_speed, 0.0f, 0.0f };
			c.soldier_centre = { 0.3f, 0.9f, 0.0f };
			return c;
		};
		const auto damage = [&](const sim::vehicles::RunOverRule &p_rule, const sim::ObstacleContact &p_c,
									bool p_grace) {
			return sim::vehicles::run_over_contact_damage(p_rule, p_c, curves, p_grace);
		};
		CHECK(damage(tank, head_on(10.0f, 10.0f), false) == doctest::Approx(1000.0f));
		CHECK(damage(tank, head_on(4.0f, 4.0f), false) == 0.0f);
		sim::ObstacleContact brush = head_on(12.0f, 12.0f);
		const float off = 70.0f * core::kDegToRadF;
		brush.hull_velocity = { 12.0f * std::cos(off), 0.0f, 12.0f * std::sin(off) };
		CHECK(damage(tank, brush, false) == 0.0f);
		CHECK(damage(tank, head_on(15.0f, 15.0f), false) == doctest::Approx(1022.5f));
		CHECK(damage(tank, head_on(8.0f, 8.0f), true) == 0.0f);
		sim::ObstacleContact glancing = head_on(6.0f, 1.0f);
		CHECK(damage({ 5.0f, true }, glancing, false) == 0.0f);
		const sim::ObstacleContact fast_glance = head_on(20.0f, 1.0f);
		CHECK(damage({ 5.0f, true }, fast_glance, false) == doctest::Approx(35.0f));
		CHECK(damage({ 5.0f, false }, fast_glance, false) == 0.0f);
		CHECK(damage({ 10.0f, false }, head_on(8.0f, 8.0f), false) == 0.0f);
		CHECK(damage({ 0.0f, false }, head_on(30.0f, 8.0f), false) == 0.0f);
		CHECK(damage(tank, head_on(0.0f, 16.0f), false) == doctest::Approx(25.0f));
		CHECK(sim::vehicles::run_over_damage(1000.0f, 0.5f, 0.0f) == doctest::Approx(500.0f));
		CHECK(sim::vehicles::run_over_damage(1000.0f, 0.5f, 500.0f) == 0.0f);
		CHECK(sim::vehicles::run_over_damage(1000.0f, 0.0f, 0.0f) == 0.0f);
	}

	TEST_CASE(
			"vehicles: notes R16-RQ-wreck's credit: the killer unless he is missing or the driver, then the disabler, "
			"else the driver's own kill with his passengers dying with no killer") {
		using host::VehicleCredit;
		const uint8_t driver = 3, a = 7, b = 9, passenger = 4;
		const VehicleCredit none;
		const VehicleCredit by_a{ a, 11 }, by_b{ b, 12 }, by_driver{ driver, 13 }, by_passenger{ passenger, 14 };
		const auto check = [](const host::WreckCredit &p_got, const VehicleCredit &p_credit, bool p_self) {
			CHECK(p_got.credit == p_credit);
			CHECK(p_got.driver_self_kill == p_self);
		};
		check(host::wreck_credit(by_b, by_a, driver), by_b, false);
		check(host::wreck_credit(none, by_a, driver), by_a, false);
		check(host::wreck_credit(none, none, net::kNoVehicleOccupant), none, false);
		check(host::wreck_credit(by_driver, none, driver), by_driver, true);
		check(host::wreck_credit(by_driver, by_a, driver), by_a, false);
		check(host::wreck_credit(by_passenger, none, driver), by_passenger, false);
	}

	TEST_CASE(
			"vehicles: notes R16-RQ-wreck's disabler: written by the healthy-to-disabled hit only, emptied on a return "
			"to healthy; a tick's upside-down hit is the driver's, its water and decay hits are no player's") {
		using host::VehicleCredit;
		namespace ev = sim::vehicles::vehicle_events;
		const uint8_t driver = 3, a = 7, b = 9;
		const VehicleCredit none;
		const VehicleCredit by_a{ a, 11 }, by_b{ b, 12 };
		VehicleCredit disabler, destroyed_by;
		const auto note = [&](uint8_t p_events, const VehicleCredit &p_hit) {
			return host::note_wreck_events(disabler, destroyed_by, p_events, p_hit, driver);
		};
		CHECK_FALSE(note(ev::kDisabled, by_a).has_value());
		CHECK(disabler == by_a);
		CHECK_FALSE(note(0, by_b).has_value());
		CHECK(disabler == by_a);
		std::optional<host::WreckCredit> wrecked = note(ev::kDestroyed, host::health_tick_hit(0, 0.0f, driver));
		REQUIRE(wrecked.has_value());
		CHECK(wrecked->credit == by_a);
		CHECK(destroyed_by == by_a);

		disabler = destroyed_by = none;
		CHECK_FALSE(note(ev::kDisabled, by_a).has_value());
		CHECK_FALSE(note(ev::kHealthy | ev::kFullHealth, VehicleCredit{ driver, 13 }).has_value());
		CHECK(disabler == none);
		wrecked = note(ev::kDestroyed, host::health_tick_hit(ev::kUpsideDownHit, 0.0f, net::kNoVehicleOccupant));
		REQUIRE(wrecked.has_value());
		CHECK(wrecked->credit == none);
		CHECK(destroyed_by == none);

		disabler = destroyed_by = none;
		wrecked = note(ev::kDestroyed, host::health_tick_hit(ev::kUpsideDownHit, 0.0f, driver));
		REQUIRE(wrecked.has_value());
		CHECK(wrecked->credit == VehicleCredit{ driver, sim::weapons::kNoWeapon });
		CHECK(wrecked->driver_self_kill);
		CHECK(host::health_tick_hit(ev::kUpsideDownHit, 2.0f, driver) == none);
		CHECK(host::health_tick_hit(ev::kDisabled, 0.0f, driver) == none);
	}

	TEST_CASE("vehicles: a step's run-over adds the hulls' damages, each hull once at its strongest contact and each "
			  "gated by its own threshold, credited to the hull that does the most") {
		const auto contact = [](uint32_t p_slot, float p_speed) {
			sim::ObstacleContact c;
			c.slot = p_slot;
			c.normal = { 1.0f, 0.0f, 0.0f };
			c.velocity = { p_speed, 0.0f, 0.0f };
			c.hull_velocity = { p_speed, 0.0f, 0.0f };
			c.soldier_centre = { 0.3f, 0.9f, 0.0f };
			return c;
		};
		const auto hulls = [](uint32_t p_slot) -> std::optional<sim::vehicles::RunOverHull> {
			if (p_slot == 1) {
				return sim::vehicles::RunOverHull{ { 5.0f, false }, 0.04f, 0.0f };
			}
			if (p_slot == 2) {
				return sim::vehicles::RunOverHull{ { 3.0f, false }, 0.06f, 0.0f };
			}
			if (p_slot == 3) {
				return sim::vehicles::RunOverHull{ { 5.0f, false }, 0.5f, 600.0f };
			}
			return std::nullopt;
		};
		const sim::ObstacleContact one_hull[] = { contact(1, 6.0f), contact(1, 8.0f), contact(1, 6.0f) };
		const sim::vehicles::RunOverTotal once = sim::vehicles::run_over_total(one_hull, {}, false, hulls);
		CHECK(once.damage == doctest::Approx(40.0f));
		REQUIRE(once.heaviest.has_value());
		CHECK(*once.heaviest == 1u);

		const sim::ObstacleContact two_hulls[] = { contact(1, 6.0f), contact(2, 4.0f), contact(1, 1.0f),
			contact(3, 9.0f), contact(4, 30.0f) };
		const sim::vehicles::RunOverTotal both = sim::vehicles::run_over_total(two_hulls, {}, false, hulls);
		CHECK(both.damage == doctest::Approx(100.0f));
		REQUIRE(both.heaviest.has_value());
		CHECK(*both.heaviest == 2u);

		const sim::ObstacleContact slow[] = { contact(1, 4.0f), contact(2, -9.0f), contact(4, 30.0f) };
		const sim::vehicles::RunOverTotal none = sim::vehicles::run_over_total(slow, {}, false, hulls);
		CHECK(none.damage == 0.0f);
		CHECK_FALSE(none.heaviest.has_value());
	}

	TEST_CASE("vehicles: VehicleObstacles places a chassis at its body state; a soldier's motor step into it reports "
			  "the hull's slot, the normal out of the hull and the hull's velocity at the contact") {
		sim::VehicleObstacles o;
		CHECK(o.count() == 0u);
		CHECK_FALSE(o.place(0, nullptr, body_at({})).ok());
		CHECK_FALSE(o.place(sim::kMaxVehicleSlots, sim_world_test::box_model(1.0f, 1.5f, 2.5f), body_at({})).ok());
		sim::VehicleBodyState nan = body_at({});
		nan.linear_velocity[1] = NAN;
		CHECK_FALSE(o.place(0, sim_world_test::box_model(1.0f, 1.5f, 2.5f), nan).ok());

		std::unique_ptr<Walker> w = walker_on_floor();
		const float radius = w->motor.params().radius;
		const sim::SoldierState far = standing(w->motor, 13.5f, 20.0f, sim::Pose::Stand);
		const sim::SoldierState near = standing(w->motor, 11.0f + radius + 0.05f, 20.0f, sim::Pose::Stand);
		const sim::SoldierState beyond = standing(w->motor, 12.5f + radius + 0.15f, 20.0f, sim::Pose::Stand);
		const std::shared_ptr<const sim::VehicleModel> box = sim_world_test::box_model(1.0f, 1.5f, 2.5f);
		sim::VehicleBodyState b = body_at({ 10.0f, 0.85f, 20.0f });
		b.linear_velocity = { 3.0f, 0.0f, 0.0f };
		b.angular_velocity = { 0.0f, 1.0f, 0.0f };
		REQUIRE(w->obstacles.place(4, box, b).ok());
		CHECK(w->obstacles.count() == 1u);
		CHECK(w->obstacles.holds(4));
		CHECK_FALSE(w->obstacles.holds(3));

		const uint16_t west = 0xC000;
		const auto step_west = [&](sim::SoldierState p_s) {
			w->motor.step(p_s, toward(p_s.tick + 1, west, 127, 0, sim::Pose::Stand));
			return p_s;
		};
		const auto walk_west = [&](sim::SoldierState p_s) {
			for (int i = 0; i < 20; ++i) {
				w->motor.step(p_s, toward(p_s.tick + 1, west, 127, 0, sim::Pose::Stand));
				if (!w->motor.obstacle_contacts().empty()) {
					break;
				}
			}
			return p_s;
		};
		step_west(far);
		CHECK(w->motor.obstacle_contacts().empty());
		const sim::SoldierState pushed = step_west(near);
		REQUIRE(w->motor.obstacle_contacts().size() >= 1u);
		const sim::ObstacleContact side = w->motor.obstacle_contacts()[0];
		CHECK(side.slot == 4u);
		CHECK(side.normal[0] == doctest::Approx(1.0f).epsilon(0.01));
		CHECK(std::fabs(side.normal[1]) < 0.01f);
		CHECK(side.position[0] == doctest::Approx(11.0f).epsilon(0.01));
		const float arm_x = side.position[0] - 10.0f, arm_z = side.position[2] - 20.0f;
		CHECK(side.velocity[0] == doctest::Approx(3.0f + arm_z).epsilon(0.01));
		CHECK(side.velocity[2] == doctest::Approx(-arm_x).epsilon(0.01));
		CHECK(pushed.position[0] > near.position[0]);

		const float s = std::sqrt(0.5f);
		b.rotation = { 0.0f, s, 0.0f, s };
		b.linear_velocity = {};
		b.angular_velocity = {};
		walk_west(beyond);
		CHECK(w->motor.obstacle_contacts().empty());
		REQUIRE(w->obstacles.place(4, box, b).ok());
		walk_west(beyond);
		REQUIRE(w->motor.obstacle_contacts().size() >= 1u);
		CHECK(w->motor.obstacle_contacts()[0].normal[0] == doctest::Approx(1.0f).epsilon(0.01));

		w->obstacles.remove(4);
		CHECK(w->obstacles.count() == 0u);
		walk_west(beyond);
		CHECK(w->motor.obstacle_contacts().empty());
		REQUIRE(w->obstacles.place(4, box, b).ok());
		CHECK(w->obstacles.count() == 1u);
		w->obstacles.clear();
		CHECK(w->obstacles.count() == 0u);
		w->motor.set_obstacles(nullptr);
		REQUIRE(w->obstacles.place(4, box, b).ok());
		walk_west(beyond);
		CHECK(w->motor.obstacle_contacts().empty());
	}

	TEST_CASE("vehicles: a soldier left inside a parked hull comes out at its nearest face and is not launched") {
		std::unique_ptr<Walker> w = walker_on_floor();
		const float radius = w->motor.params().radius;
		const std::shared_ptr<const sim::VehicleModel> box = sim_world_test::box_model(1.0f, 1.5f, 2.5f);
		for (const bool airborne : { false, true }) {
			for (const float inside : { 0.1f, 0.5f, 0.9f, 1.3f }) {
				w->obstacles.clear();
				sim::SoldierState s = airborne
						? w->motor.spawn_state({ 11.0f + radius - inside, 0.02f, 20.0f }, 0, 1, 1000, false)
						: standing(w->motor, 11.0f + radius - inside, 20.0f, sim::Pose::Stand);
				REQUIRE(w->obstacles.place(0, box, body_at({ 10.0f, 0.85f, 20.0f })).ok());
				float fastest = 0.0f, highest = s.position[1];
				for (int t = 0; t < 90; ++t) {
					w->motor.step(s, sim::idle_command(s.tick + 1, 0, 0, sim::Pose::Stand));
					const sim::Vec3 &v = s.velocity;
					fastest = std::max(fastest, std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]));
					highest = std::max(highest, s.position[1]);
				}
				std::printf(
						"inside hull: %s, %.1f m in, after 90 ticks at (%.2f, %.2f, %.2f), fastest %.2f m/s, highest "
						"%.2f m, alive %d\n",
						airborne ? "spawned" : "standing", double(inside), double(s.position[0]), double(s.position[1]),
						double(s.position[2]), double(fastest), double(highest),
						int((s.flags & sim::soldier_flags::kAlive) != 0));
				CHECK(s.position[0] >= 11.0f + radius - 0.05f);
				CHECK(s.position[0] <= 11.0f + radius + 0.3f);
				CHECK(std::fabs(s.position[2] - 20.0f) < 0.05f);
				CHECK(highest < 0.3f);
				CHECK(fastest < 1.0f);
			}
		}
	}

	TEST_CASE("vehicles: a soldier spawned in the corner of two chassis pieces whose faces meet square comes out "
			  "without being launched") {
		std::unique_ptr<Walker> w = walker_on_floor();
		const float radius = w->motor.params().radius;
		auto model = std::make_shared<sim::VehicleModel>();
		for (const std::array<float, 4> &b :
				{ std::array<float, 4>{ -1.0f, 1.0f, -2.5f, 2.5f }, std::array<float, 4>{ 1.0f, 3.0f, 2.5f, 7.5f } }) {
			sim::ChassisPiece piece;
			for (const float x : { b[0], b[1] }) {
				for (const float y : { 0.0f, 1.5f }) {
					for (const float z : { b[2], b[3] }) {
						piece.points.push_back({ x, y, z });
					}
				}
			}
			piece.convex_radius = 0.05f;
			model->chassis.push_back(piece);
		}
		model->center_of_mass = { 0.0f, 0.75f, 0.0f };
		model->mass = 2000.0f;
		for (const float inside : { 0.1f, 0.2f, 0.3f }) {
			w->obstacles.clear();
			sim::SoldierState s = w->motor.spawn_state(
					{ 11.0f + radius - inside, 0.02f, 22.5f - radius + inside }, 0, 1, 1000, false);
			REQUIRE(w->obstacles.place(0, model, body_at({ 10.0f, 0.85f, 20.0f })).ok());
			float fastest = 0.0f;
			for (int t = 0; t < 90; ++t) {
				w->motor.step(s, sim::idle_command(s.tick + 1, 0, 0, sim::Pose::Stand));
				fastest = std::max(fastest, std::hypot(s.velocity[0], s.velocity[2]));
			}
			std::printf("corner of two pieces: %.1f m into each, after 90 ticks at (%.2f, %.2f, %.2f), fastest %.2f "
						"m/s across\n",
					double(inside), double(s.position[0]), double(s.position[1]), double(s.position[2]),
					double(fastest));
			CHECK(fastest < 1.0f);
			CHECK(std::hypot(s.position[0] - 11.0f, s.position[2] - 22.5f) < 2.0f);
		}
	}

	TEST_CASE("vehicles: a hull pushing a soldier below its kill speed for 2 s carries him ahead of its face at its "
			  "own speed") {
		std::unique_ptr<Walker> w = walker_on_floor();
		const float radius = w->motor.params().radius;
		const std::shared_ptr<const sim::VehicleModel> box = sim_world_test::box_model(1.0f, 1.5f, 2.5f);
		const float speed = 4.5f;
		sim::SoldierState s = standing(w->motor, 0.0f, 0.0f, sim::Pose::Stand);
		sim::VehicleBodyState b = body_at({ -(1.0f + radius + 0.5f), 0.85f, 0.0f });
		b.linear_velocity = { speed, 0.0f, 0.0f };
		float fastest = 0.0f;
		for (int t = 0; t < 60; ++t) {
			REQUIRE(w->obstacles.place(0, box, b).ok());
			w->motor.step(s, sim::idle_command(s.tick + 1, 0, 0, sim::Pose::Stand));
			fastest = std::max(fastest, std::hypot(s.velocity[0], s.velocity[2]));
			b.com_position[0] += speed * sim::kTickSeconds;
		}
		const float face = b.com_position[0] - speed * sim::kTickSeconds + 1.0f;
		std::printf("hull push: a %.1f m/s hull pushed the soldier to %.2f m, %.2f m ahead of its face, fastest "
					"%.2f m/s\n",
				double(speed), double(s.position[0]), double(s.position[0] - face), double(fastest));
		CHECK(s.position[0] > face + radius - 0.1f);
		CHECK(s.position[0] < face + radius + 0.5f);
		CHECK(std::fabs(s.position[2]) < 0.05f);
		CHECK(fastest < speed + 0.5f);
	}

	TEST_CASE("vehicles: a hull driven at a soldier at a constant speed runs him over at every start gap within one "
			  "tick's travel above KillSoldierCollisionSpeedThreshold and never below it, standing, crouched, "
			  "walking or sprinting into it") {
		std::unique_ptr<Walker> w = walker_on_floor();
		const std::shared_ptr<const sim::VehicleModel> box = sim_world_test::box_model(1.0f, 1.5f, 2.5f);
		const sim::vehicles::RunOverRule rule{ 5.0f, false };
		const float radius = w->motor.params().radius;
		const uint16_t west = 0xC000;
		struct Victim {
			const char *name;
			sim::Pose pose;
			int8_t forward;
			uint32_t buttons;
		};
		constexpr int kOffsets = 8;
		for (const Victim v : { Victim{ "standing", sim::Pose::Stand, 0, 0 },
					 Victim{ "crouched", sim::Pose::Crouch, 0, 0 }, Victim{ "walking", sim::Pose::Stand, 127, 0 },
					 Victim{ "sprinting", sim::Pose::Stand, 127, sim::buttons::kSprint } }) {
			for (const float speed : { 4.5f, 5.5f, 8.0f, 15.0f }) {
				int kills = 0, touched = 0;
				for (int k = 0; k < kOffsets; ++k) {
					w->obstacles.clear();
					sim::SoldierState s = standing(w->motor, 0.0f, 0.0f, v.pose);
					const float travel = speed * sim::kTickSeconds;
					sim::VehicleBodyState b =
							body_at({ -(1.0f + radius + 0.3f + travel * float(k) / float(kOffsets)), 0.85f, 0.0f });
					b.linear_velocity = { speed, 0.0f, 0.0f };
					REQUIRE(w->obstacles.place(0, box, b).ok());
					bool killed = false, touch = false;
					for (int t = 0; t < 40 && !killed; ++t) {
						w->motor.step(s, toward(s.tick + 1, west, v.forward, v.buttons, v.pose));
						for (const sim::ObstacleContact &c : w->motor.obstacle_contacts()) {
							touch = true;
							killed = killed ||
									sim::vehicles::run_over_contact_damage(rule, c, {}, false) >=
											sim::vehicles::kRunOverKillDamage;
						}
						b.com_position[0] += travel;
						REQUIRE(w->obstacles.place(0, box, b).ok());
					}
					kills += killed ? 1 : 0;
					touched += touch ? 1 : 0;
				}
				std::printf("run-over sweep: %s, %.1f m/s: %d of %d start gaps touched, %d killed\n", v.name,
						double(speed), touched, kOffsets, kills);
				CHECK(touched == kOffsets);
				CHECK(kills == (speed > rule.kill_speed ? kOffsets : 0));
			}
		}
	}
}

TEST_SUITE("host-vehicles-wreck-scope") {
	TEST_CASE("vehicles: MP_007 ConquestSmall0 with ghost scoping on: a wreck's exploded mark reaches a viewer who "
			  "holds the vehicle out of scope, every snapshot of the banger lifetime after its explosion and no "
			  "other") {
		tdm::TdmLevel *level = tdm::load_conquest_level_once();
		if (level == nullptr) {
			return;
		}
		const host::LevelVehicles &lv = *level->shared->vehicles;
		std::optional<size_t> target;
		for (size_t i = 0; i < lv.spawners.size() && !target; ++i) {
			const host::LevelVehicleKind &k = lv.kinds[lv.spawners[i].kind];
			if (k.blueprint == "vehicles/growleritv/growleritv" && k.damage.upside_down_damage > 0.0f) {
				target = i;
			}
		}
		REQUIRE(target.has_value());
		const host::LevelVehicleKind &kind = lv.kinds[lv.spawners[*target].kind];
		REQUIRE(kind.damage_visuals.wreck.has_value());
		const sim::Tick lifetime_ticks = sim::seconds_to_ticks(core::gameplay::effective_wreck_lifetime(
				*kind.damage_visuals.wreck, lv.spawners[*target].wreck_duration));
		REQUIRE(lifetime_ticks > host::kWreckWireTicks);
		auto vehicles = std::make_shared<host::LevelVehicles>(lv);
		host::LevelVehicleSpawner &rolled = vehicles->spawners[*target];
		rolled.placement.position[1] += 2.0f;
		rolled.placement.rotation = { 0.0f, 0.0f, 1.0f, 0.0f };
		rolled.initial_spawn_delay = 0.0f;
		host::ServerVehicles sv;
		REQUIRE(sv.configure(vehicles, level->shared->static_world, 1.0f).ok());
		sv.configure_scope(1, true);
		host::GhostViewer far;
		far.spawned = true;
		far.position = { rolled.placement.position[0] + 5000.0f, rolled.placement.position[1],
			rolled.placement.position[2] };
		far.eye = far.position;
		uint32_t before = 0, marked = 0, after = 0;
		std::optional<sim::Tick> exploded;
		std::optional<sim::Tick> respawned;
		uint8_t wreck_generation = 0;
		std::optional<sim::Vec3> first_wreck_position, last_wreck_position;
		for (sim::Tick t = 1; t < 9000 && (!exploded || !respawned || t < std::min(*exploded + lifetime_ticks, *respawned) + 8u); ++t) {
			const uint8_t generation_before = sv.vehicles()[*target].generation;
			REQUIRE(sv.step(t, 0, [](uint8_t) { return true; }).ok());
			sv.step_health(t, {});
			if (!exploded && sv.stats().exploded > 0) {
				exploded = t;
				wreck_generation = generation_before;
			}
			sv.spawn_due(t, nullptr);
			if (exploded && !respawned && sv.vehicles()[*target].generation != wreck_generation) {
				respawned = t;
			}
			for (const net::VehicleStates &m : sv.wire_for(0, far, t)) {
				for (const net::VehicleWire &w : m.vehicles) {
					if (w.spawner != *target) {
						continue;
					}
					if (!exploded) {
						++before;
					} else if (w.generation != wreck_generation) {
						continue;
					} else if (w.exploded && t < *exploded + lifetime_ticks) {
						++marked;
						first_wreck_position = first_wreck_position ? first_wreck_position : std::optional<sim::Vec3>(w.state.body.com_position);
						last_wreck_position = w.state.body.com_position;
					} else if (w.exploded) {
						++after;
					}
				}
			}
		}
		REQUIRE(exploded.has_value());
		const sim::Tick expected_end = respawned ? std::min(*exploded + lifetime_ticks, *respawned) : *exploded + lifetime_ticks;
		const uint32_t expected_marked = uint32_t(expected_end - *exploded);
		std::printf(
				"wreck scope: the rolled Growler of spawner %zu exploded at tick %u, respawned at %s; the out-of-scope "
				"viewer got it %u times before, %u times with the exploded mark (lifetime %u ticks, expected %u), %u "
				"times after; scope held %llu, out of scope %llu\n",
				*target, unsigned(*exploded), respawned ? std::to_string(unsigned(*respawned)).c_str() : "none", before,
				marked, unsigned(lifetime_ticks), expected_marked, after, (unsigned long long)sv.scope_stats().held,
				(unsigned long long)sv.scope_stats().out_of_scope);
		CHECK(before == 0u);
		CHECK(marked == expected_marked);
		CHECK(marked >= 2u);
		CHECK(after == 0u);
		CHECK(first_wreck_position.has_value());
		REQUIRE(last_wreck_position.has_value());
		if (first_wreck_position.has_value()) {
			const sim::Vec3 delta = { last_wreck_position->x - first_wreck_position->x,
				last_wreck_position->y - first_wreck_position->y,
				last_wreck_position->z - first_wreck_position->z };
			CHECK((delta.x * delta.x + delta.y * delta.y + delta.z * delta.z) > 0.0f);
		}
		CHECK(sv.scope_stats().out_of_scope > 0u);
	}

	TEST_CASE("vehicles: MP_007 ConquestSmall0 with only one rolled Growler: after it explodes the server steps its "
			  "wreck body every tick with no live vehicles, moves it, and removes it at its wreck lifetime") {
		tdm::TdmLevel *level = tdm::load_conquest_level_once();
		if (level == nullptr) {
			return;
		}
		const host::LevelVehicles &lv = *level->shared->vehicles;
		std::optional<size_t> target;
		for (size_t i = 0; i < lv.spawners.size() && !target; ++i) {
			const host::LevelVehicleKind &k = lv.kinds[lv.spawners[i].kind];
			if (k.blueprint == "vehicles/growleritv/growleritv" && k.damage.upside_down_damage > 0.0f &&
					k.damage_visuals.wreck.has_value()) {
				target = i;
			}
		}
		REQUIRE(target.has_value());
		if (!target) {
			return;
		}
		auto vehicles = std::make_shared<host::LevelVehicles>(lv);
		host::LevelVehicleSpawner rolled = lv.spawners[*target];
		rolled.initial_spawn_delay = 0.0f;
		rolled.spawn_delay = 3600.0f;
		rolled.wreck_duration = 5.0f;
		rolled.placement.position[1] += 2.0f;
		rolled.placement.rotation = { 0.0f, 0.0f, 1.0f, 0.0f };
		vehicles->spawners = { rolled };
		host::ServerVehicles sv;
		REQUIRE(sv.configure(vehicles, level->shared->static_world, 1.0f).ok());
		REQUIRE(sv.wreck_world() != nullptr);
		sim::Tick t = 1;
		std::optional<sim::Tick> exploded;
		bool launched = false;
		for (; t < 3000 && !exploded; ++t) {
			sv.spawn_due(t, nullptr);
			REQUIRE(sv.step(t, 0, [](uint8_t) { return true; }).ok());
			if (sv.vehicles()[0].live &&
					sv.vehicles()[0].health.condition == sim::vehicles::VehicleCondition::Destroyed && !launched) {
				REQUIRE(sv.world()
								->add_impulse(sim::VehicleSlot(0),
										sim::Vec3{ 0.0f, 6.0f * sv.world()->mass(sim::VehicleSlot(0)), 0.0f })
								.ok());
				launched = true;
			}
			const uint64_t exploded_before = sv.stats().exploded;
			sv.step_health(t, {});
			if (sv.stats().exploded != exploded_before) {
				exploded = t;
			}
		}
		REQUIRE(exploded.has_value());
		if (!exploded) {
			return;
		}
		REQUIRE(launched);
		REQUIRE(sv.stats().live == 0u);
		REQUIRE(!sv.vehicles()[0].live);
		REQUIRE(sv.vehicles()[0].wreck_on_wire);
		REQUIRE(sv.vehicles()[0].wreck_body);
		REQUIRE(sv.wreck_world()->has(0));
		const sim::Tick wreck_until = sv.vehicles()[0].wreck_until;
		const sim::Tick start_tick = sv.wreck_world()->tick();
		const sim::Vec3 start_com = sv.wreck_world()->state(0).body.com_position;
		float farthest = 0.0f;
		for (int i = 0; i < 120; ++i, ++t) {
			REQUIRE(sv.step(t, 0, [](uint8_t) { return true; }).ok());
			sv.step_health(t, {});
			const sim::Vec3 at = sv.wreck_world()->state(0).body.com_position;
			farthest = std::max(farthest, std::hypot(at[0] - start_com[0], at[1] - start_com[1], at[2] - start_com[2]));
		}
		const sim::VehicleState moved = sv.wreck_world()->state(0);
		std::printf("wreck zero-live: the rolled Growler of spawner %zu exploded at tick %u, the wreck body's world "
					"tick %u -> %u, its centre of mass (%.2f %.2f %.2f) -> (%.2f %.2f %.2f), %.2f m farthest, alive to "
					"tick %u\n",
				*target, unsigned(*exploded), unsigned(start_tick), unsigned(sv.wreck_world()->tick()),
				double(start_com[0]), double(start_com[1]), double(start_com[2]), double(moved.body.com_position[0]),
				double(moved.body.com_position[1]), double(moved.body.com_position[2]), double(farthest),
				unsigned(wreck_until));
		CHECK(sv.stats().live == 0u);
		CHECK(sv.wreck_world()->tick() == start_tick + 120u);
		CHECK(farthest > 0.25f);
		CHECK(sv.wreck_world()->has(0));
		CHECK(sv.vehicles()[0].wreck_on_wire);
		for (; t <= wreck_until + 2u; ++t) {
			REQUIRE(sv.step(t, 0, [](uint8_t) { return true; }).ok());
			sv.step_health(t, {});
		}
		CHECK(sv.stats().live == 0u);
		CHECK(!sv.vehicles()[0].wreck_on_wire);
		CHECK(!sv.vehicles()[0].wreck_body);
		CHECK(!sv.wreck_world()->has(0));
		CHECK(sv.wreck_world()->tick() > start_tick + 120u);
	}
}

namespace {

struct WreckBench {
	std::shared_ptr<host::LevelVehicles> vehicles;
	host::ServerVehicles sv;
	std::unique_ptr<host::Gunplay> gunplay;
	size_t target = 0;
	const host::LevelVehicleKind *kind = nullptr;

	std::unique_ptr<sim::CollisionWorld> world;
	sim::SoldierMotor motor;
	std::vector<sim::SoldierState> states = std::vector<sim::SoldierState>(net::kMaxSlots);

	explicit WreckBench(const tdm::TdmLevel &p_level, bool p_friendly_fire = false) {
		const host::LevelVehicles &lv = *p_level.shared->vehicles;
		std::optional<size_t> found;
		for (size_t i = 0; i < lv.spawners.size() && !found; ++i) {
			const sim::vehicles::VehicleDamageRule &d = lv.kinds[lv.spawners[i].kind].damage;
			if (d.disabled_threshold > 0.0f && d.decay_rate > 0.0f && d.armor_multiplier > 0.0f &&
					lv.kinds[lv.spawners[i].kind].seats >= 2) {
				found = i;
			}
		}
		REQUIRE(found.has_value());
		target = *found;
		kind = &lv.kinds[lv.spawners[target].kind];
		vehicles = std::make_shared<host::LevelVehicles>(lv);
		vehicles->spawners[target].initial_spawn_delay = 0.0f;
		REQUIRE(sv.configure(vehicles, p_level.shared->static_world, 1.0f).ok());
		host::GunplayConfig config;
		config.mechanics_cfg = OPENBF3_MECHANICS_CFG;
		config.friendly_fire = p_friendly_fire;
		core::Result<std::unique_ptr<host::Gunplay>> made = host::Gunplay::create(*p_level.shared, config);
		REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
		gunplay = std::move(*made);
		core::Result<std::unique_ptr<sim::CollisionWorld>> made_world =
				sim::CollisionWorld::create(p_level.shared->static_world);
		REQUIRE(made_world.ok());
		world = std::move(*made_world);
		REQUIRE(motor.init(*world, p_level.shared->motor).ok());
	}
	sim::Tick seat_crew(std::span<const uint8_t> p_crew) {
		sim::Tick t = 1;
		for (; t <= 120; ++t) {
			sv.spawn_due(t, nullptr);
			REQUIRE(sv.step(t, 0, [](uint8_t) { return true; }).ok());
		}
		REQUIRE(sv.vehicles()[target].live);
		const sim::Vec3 centre = sv.world()->state(sim::VehicleSlot(target)).body.com_position;
		for (const uint8_t slot : p_crew) {
			states[slot] = motor.spawn_state(centre, 0, 1, 1000, false);
			sim::Command c = sim::idle_command(t, 0, 0, sim::Pose::Stand);
			c.buttons = sim::buttons::kUse;
			CHECK_FALSE(sv.use(slot, c, states[slot], motor, host::VehicleRider{ 1, false }).has_value());
			REQUIRE(sv.seated(slot));
			gunplay->on_spawn(slot, 0, 1, t);
		}
		return t;
	}
	std::vector<net::DeathEvent> deaths(sim::Tick p_tick, std::span<const sim::weapons::DamageEvent> p_damage) {
		gunplay->step_projectiles(p_tick, states);
		gunplay->add_damage(p_damage);
		struct Sink final : host::CombatEventSink {
			std::vector<net::DeathEvent> deaths;
			void hit(const net::HitEvent &) override {}
			void death(const net::DeathEvent &p_event) override { deaths.push_back(p_event); }
			void detonation(const net::DetonationWire &) override {}
		} sink;
		gunplay->apply_rules(p_tick, states, sink);
		return sink.deaths;
	}
	std::vector<sim::weapons::DamageEvent> strike(sim::Tick p_tick, uint8_t p_attacker, float p_amount) {
		std::vector<sim::weapons::DamageEvent> damage;
		if (p_amount > 0.0f) {
			sim::weapons::DamageEvent e;
			e.time = sim::weapons::tick_start(p_tick);
			e.attacker_slot = p_attacker;
			e.target = uint32_t(sim::vehicles::kVehicleTargetIdBase + target);
			e.kind = sim::weapons::DamageKind::Direct;
			e.base = p_amount;
			e.amount = p_amount;
			gunplay->add_damage(std::span<const sim::weapons::DamageEvent>(&e, 1));
		}
		sv.take_hits(*gunplay, damage);
		return damage;
	}
	float disabling_step() const { return 0.5f * kind->damage.disabled_threshold * kind->damage.armor_multiplier; }
	sim::vehicles::VehicleCondition condition() const { return sv.vehicles()[target].health.condition; }
};

}

TEST_SUITE("host-vehicles-wreck-credit") {
	TEST_CASE("vehicles: MP_007 ConquestSmall0: a vehicle disabled by one player, then hit by another and burnt out by "
			  "its decay, is credited to the one who disabled it, not the last to hit it (notes R16-RQ-wreck 1, 3)") {
		tdm::TdmLevel *level = tdm::load_conquest_level_once();
		if (level == nullptr) {
			return;
		}
		WreckBench w(*level);
		host::ServerVehicles &sv = w.sv;
		const uint8_t a = 7, b = 9;
		std::optional<sim::Tick> disabled, hit_after, destroyed;
		host::VehicleCredit disabler_at_death, destroyed_by;
		for (sim::Tick t = 1; t < 30000 && !destroyed; ++t) {
			REQUIRE(sv.step(t, 0, [](uint8_t) { return true; }).ok());
			const uint64_t destroyed_before = sv.stats().destroyed;
			if (sv.vehicles()[w.target].live && !disabled) {
				w.strike(t, a, w.disabling_step());
				disabled = w.condition() == sim::vehicles::VehicleCondition::Disabled ? std::optional<sim::Tick>(t)
																					  : std::nullopt;
			} else if (disabled && !hit_after && t >= *disabled + 30u) {
				w.strike(t, b, 0.1f * w.disabling_step());
				hit_after = t;
			}
			sv.step_health(t, {});
			if (sv.stats().destroyed != destroyed_before) {
				destroyed = t;
				disabler_at_death = sv.vehicles()[w.target].disabler;
				destroyed_by = sv.vehicles()[w.target].destroyed_by;
			}
			sv.spawn_due(t, nullptr);
		}
		REQUIRE(disabled.has_value());
		REQUIRE(hit_after.has_value());
		REQUIRE(destroyed.has_value());
		if (!disabled || !hit_after || !destroyed) {
			return;
		}
		std::printf("wreck credit: the %s of spawner %zu (DisabledDamageThreshold %.0f, DecayDelay %.1f s, DecayRate "
					"%.1f) disabled by slot %u at tick %u, hit by slot %u at tick %u, burnt out at tick %u; disabler "
					"slot %u, credited slot %u\n",
				w.kind->blueprint.c_str(), w.target, double(w.kind->damage.disabled_threshold),
				double(w.kind->damage.decay_delay), double(w.kind->damage.decay_rate), unsigned(a), unsigned(*disabled),
				unsigned(b), unsigned(*hit_after), unsigned(*destroyed), unsigned(disabler_at_death.player),
				unsigned(destroyed_by.player));
		CHECK(sv.stats().hits >= 2u);
		CHECK(disabler_at_death == host::VehicleCredit{ a, sim::weapons::kNoWeapon });
		CHECK(destroyed_by == host::VehicleCredit{ a, sim::weapons::kNoWeapon });
	}

	TEST_CASE("vehicles: MP_007 ConquestSmall0: a crewed vehicle disabled by a hit with no player burns out; each "
			  "occupant dies with no killer, and so does his death on the wire (notes R16-RQ-wreck 3, 4, TV3)") {
		tdm::TdmLevel *level = tdm::load_conquest_level_once();
		if (level == nullptr) {
			return;
		}
		WreckBench w(*level);
		host::ServerVehicles &sv = w.sv;
		const std::array<uint8_t, 2> crew{ 1, 2 };
		sim::Tick t = w.seat_crew(crew);
		std::vector<sim::weapons::DamageEvent> crew_deaths;
		std::optional<sim::Tick> destroyed;
		for (; t < 30000 && !destroyed; ++t) {
			REQUIRE(sv.step(t, 0, [](uint8_t) { return true; }).ok());
			const uint64_t destroyed_before = sv.stats().destroyed;
			const bool disabled = w.condition() == sim::vehicles::VehicleCondition::Disabled;
			std::vector<sim::weapons::DamageEvent> damage =
					w.strike(t, net::kNoKiller, disabled ? 0.0f : w.disabling_step());
			sv.step_health(t, {});
			if (sv.stats().destroyed != destroyed_before) {
				destroyed = t;
				const std::vector<sim::weapons::DamageEvent> flushed = w.strike(t, net::kNoKiller, 0.0f);
				damage.insert(damage.end(), flushed.begin(), flushed.end());
			}
			for (const sim::weapons::DamageEvent &e : damage) {
				if (e.target == crew[0] || e.target == crew[1]) {
					crew_deaths.push_back(e);
				}
			}
		}
		REQUIRE(destroyed.has_value());
		REQUIRE(crew_deaths.size() == crew.size());
		if (!destroyed || crew_deaths.size() != crew.size()) {
			return;
		}
		const std::vector<net::DeathEvent> deaths = w.deaths(t, crew_deaths);
		REQUIRE(deaths.size() == crew.size());
		if (deaths.size() != crew.size()) {
			return;
		}
		net::CombatEvents events;
		events.server_tick = t;
		events.deaths = deaths;
		size_t clamped = 99;
		const net::ShotQuantization frame;
		core::Result<net::CombatEvents> wire =
				net::decode_combat_events(net::encode_combat_events(events, frame, &clamped), frame);
		REQUIRE(wire.ok());
		if (!wire.ok()) {
			return;
		}
		std::printf("wreck credit: the crewed %s, disabled by no player, burnt out at tick %u: crew damage attackers "
					"%u, %u; deaths' killers %u, %u; on the wire %zu deaths, %zu clamped\n",
				w.kind->blueprint.c_str(), unsigned(*destroyed), unsigned(crew_deaths[0].attacker_slot),
				unsigned(crew_deaths[1].attacker_slot), unsigned(deaths[0].killer), unsigned(deaths[1].killer),
				wire->deaths.size(), clamped);
		CHECK(sv.vehicles()[w.target].destroyed_by == host::VehicleCredit());
		for (const sim::weapons::DamageEvent &e : crew_deaths) {
			CHECK(e.attacker_slot == net::kNoKiller);
			CHECK(e.def == sim::weapons::kNoWeapon);
		}
		for (const net::DeathEvent &d : deaths) {
			CHECK(d.killer == net::kNoKiller);
		}
		CHECK(clamped == 0u);
		REQUIRE(wire->deaths.size() == crew.size());
		for (const net::DeathEvent &d : wire->deaths) {
			CHECK(d.killer == net::kNoKiller);
		}
	}

	TEST_CASE(
			"vehicles: MP_007 ConquestSmall0, friendly fire on: a driver who destroys his own vehicle with no "
			"disabler recorded dies as his own kill and his passenger with no killer (notes R16-RQ-wreck 3, 4, TV4)") {
		tdm::TdmLevel *level = tdm::load_conquest_level_once();
		if (level == nullptr) {
			return;
		}
		WreckBench w(*level, true);
		host::ServerVehicles &sv = w.sv;
		const uint8_t driver = 1, passenger = 2;
		const std::array<uint8_t, 2> crew{ driver, passenger };
		sim::Tick t = w.seat_crew(crew);
		REQUIRE(sv.vehicles()[w.target].occupants[0] == driver);
		std::vector<sim::weapons::DamageEvent> crew_deaths;
		for (; t < 600 && w.condition() != sim::vehicles::VehicleCondition::Disabled; ++t) {
			REQUIRE(sv.step(t, 0, [](uint8_t) { return true; }).ok());
			w.strike(t, net::kNoKiller, w.disabling_step());
		}
		REQUIRE(w.condition() == sim::vehicles::VehicleCondition::Disabled);
		const host::VehicleCredit disabler = sv.vehicles()[w.target].disabler;
		REQUIRE(sv.step(t, 0, [](uint8_t) { return true; }).ok());
		const float kill = 10.0f * sim::vehicles::full_vehicle_health(w.kind->damage) * w.kind->damage.armor_multiplier;
		for (const sim::weapons::DamageEvent &e : w.strike(t, driver, kill)) {
			if (e.target == driver || e.target == passenger) {
				crew_deaths.push_back(e);
			}
		}
		REQUIRE(crew_deaths.size() == crew.size());
		if (crew_deaths.size() != crew.size()) {
			return;
		}
		const std::vector<net::DeathEvent> deaths = w.deaths(t, crew_deaths);
		REQUIRE(deaths.size() == crew.size());
		if (deaths.size() != crew.size()) {
			return;
		}
		const auto killer_of = [&](uint8_t p_victim) {
			for (const net::DeathEvent &d : deaths) {
				if (d.victim == p_victim) {
					return d.killer;
				}
			}
			return uint8_t(0);
		};
		std::printf("wreck credit: the %s disabled by no player (disabler slot %u), then destroyed by its driver: "
					"credited slot %u; the driver's killer %u, the passenger's %u\n",
				w.kind->blueprint.c_str(), unsigned(disabler.player),
				unsigned(sv.vehicles()[w.target].destroyed_by.player), unsigned(killer_of(driver)),
				unsigned(killer_of(passenger)));
		CHECK(disabler == host::VehicleCredit());
		CHECK(sv.vehicles()[w.target].destroyed_by == host::VehicleCredit{ driver, sim::weapons::kNoWeapon });
		CHECK(killer_of(driver) == driver);
		CHECK(killer_of(passenger) == net::kNoKiller);
	}
}

namespace {

struct ChassisSpawn {
	bool inside = false;
	float farthest = 0.0f;
	float fastest = 0.0f;
	float walk = 0.0f;
	float half = 0.0f;
};

ChassisSpawn spawned_at_centre_of_mass(tdm::TdmLevel &p_level, const char *p_blueprint) {
	const host::LevelVehicles &lv = *p_level.shared->vehicles;
	std::optional<size_t> found;
	for (size_t i = 0; i < lv.spawners.size() && !found; ++i) {
		found = lv.kinds[lv.spawners[i].kind].blueprint == p_blueprint ? std::optional<size_t>(i) : std::nullopt;
	}
	REQUIRE(found.has_value());
	auto vehicles = std::make_shared<host::LevelVehicles>(lv);
	host::LevelVehicleSpawner parked = lv.spawners[*found];
	parked.initial_spawn_delay = 0.0f;
	vehicles->spawners = { parked };
	host::ServerVehicles sv;
	REQUIRE(sv.configure(vehicles, p_level.shared->static_world, 1.0f).ok());
	for (sim::Tick t = 1; t <= 120; ++t) {
		sv.spawn_due(t, nullptr);
		REQUIRE(sv.step(t, 0, [](uint8_t) { return true; }).ok());
	}
	REQUIRE(sv.vehicles()[0].live);
	core::Result<std::unique_ptr<sim::CollisionWorld>> world =
			sim::CollisionWorld::create(p_level.shared->static_world);
	REQUIRE(world.ok());
	sim::SoldierMotor motor;
	REQUIRE(motor.init(**world, p_level.shared->motor).ok());
	motor.set_obstacles(&sv.obstacles());
	const sim::VehicleBodyState body = sv.world()->state(sim::VehicleSlot(0)).body;
	const sim::Vec3 &c = body.com_position;
	sim::SoldierState s = motor.spawn_state({ c[0], body.origin[1], c[2] }, 0, 1, 1000, false);
	const float walk = sim::walk_speed(motor.params(), s);
	float fastest = 0.0f, farthest = 0.0f;
	for (int t = 0; t < 90; ++t) {
		motor.step(s, sim::idle_command(s.tick + 1, 0, 0, sim::Pose::Stand));
		fastest = std::max(fastest, std::hypot(s.velocity[0], s.velocity[2]));
		farthest = std::max(farthest, std::hypot(s.position[0] - c[0], s.position[2] - c[2]));
	}
	const float half = std::hypot(lv.kinds[parked.kind].box.half[0], lv.kinds[parked.kind].box.half[2]);
	const sim::MotorParams &p = motor.params();
	const bool inside = sv.obstacles().overlaps_capsule(s.position, p.radius, p.poses[size_t(sim::Pose::Stand)].height);
	std::printf("inside chassis: %s, spawned at its centre of mass: after 90 ticks %.2f m from it (%.2f m up), "
				"inside a hull %d, at most %.2f m from it and %.2f m/s across (walking %.2f m/s); half diagonal "
				"%.2f m\n",
			p_blueprint, double(std::hypot(s.position[0] - c[0], s.position[2] - c[2])),
			double(s.position[1] - body.origin[1]), int(inside), double(farthest), double(fastest), double(walk),
			double(half));
	return { inside, farthest, fastest, walk, half };
}

}

TEST_SUITE("host-vehicles-exit") {
	TEST_CASE("vehicles: MP_007 ConquestSmall0: a Growler driver whose nearest exit point lies inside a parked "
			  "Growler gets out at the next exit point where he stands clear of every hull and the level") {
		tdm::TdmLevel *level = tdm::load_conquest_level_once();
		if (level == nullptr) {
			return;
		}
		const host::LevelVehicles &lv = *level->shared->vehicles;
		std::optional<size_t> jeep;
		for (size_t i = 0; i < lv.spawners.size() && !jeep; ++i) {
			const host::LevelVehicleKind &k = lv.kinds[lv.spawners[i].kind];
			if (k.blueprint == "vehicles/growleritv/growleritv" && k.exit_points.size() >= 2 && k.seats >= 1) {
				jeep = i;
			}
		}
		REQUIRE(jeep.has_value());
		const host::LevelVehicleKind &kind = lv.kinds[lv.spawners[*jeep].kind];
		auto vehicles = std::make_shared<host::LevelVehicles>(lv);
		host::LevelVehicleSpawner parked = lv.spawners[*jeep];
		parked.initial_spawn_delay = 0.0f;
		const core::Vec3 nearest = *host::vehicle_exit_point(kind, 0);
		const float lateral = std::sqrt(nearest[0] * nearest[0] + nearest[2] * nearest[2]);
		REQUIRE(lateral > 0.5f);
		const float reach = lateral + kind.box.half[0] - 0.1f;
		const sim::Vec3 out =
				sim::vehicles::hull_transform(parked.placement.rotation, {})
						.transform_point({ nearest[0] / lateral * reach, 0.0f, nearest[2] / lateral * reach });
		host::LevelVehicleSpawner blocker = parked;
		blocker.placement.position = { parked.placement.position[0] + out[0], parked.placement.position[1] + 0.3f,
			parked.placement.position[2] + out[2] };
		vehicles->spawners = { parked, blocker };
		host::ServerVehicles sv;
		REQUIRE(sv.configure(vehicles, level->shared->static_world, 1.0f).ok());
		for (sim::Tick t = 1; t <= 120; ++t) {
			sv.spawn_due(t, nullptr);
			REQUIRE(sv.step(t, 0, [](uint8_t) { return true; }).ok());
		}
		REQUIRE(sv.vehicles()[0].live);
		REQUIRE(sv.vehicles()[1].live);

		core::Result<std::unique_ptr<sim::CollisionWorld>> world =
				sim::CollisionWorld::create(level->shared->static_world);
		REQUIRE(world.ok());
		sim::SoldierMotor motor;
		REQUIRE(motor.init(**world, level->shared->motor).ok());
		const sim::Vec3 centre = sv.world()->state(sim::VehicleSlot(0)).body.com_position;
		sim::SoldierState s = motor.spawn_state(centre, 0, 1, 1000, false);
		const auto press = [&](sim::Tick p_tick, bool p_use) {
			sim::Command c = sim::idle_command(p_tick, 0, 0, sim::Pose::Stand);
			c.buttons = p_use ? sim::buttons::kUse : 0u;
			return sv.use(0, c, s, motor, host::VehicleRider{ 1, false });
		};
		CHECK_FALSE(press(121, true).has_value());
		REQUIRE(sv.seated(0));
		CHECK_FALSE(press(122, false).has_value());
		const sim::VehicleBodyState body = sv.world()->state(sim::VehicleSlot(0)).body;
		const std::optional<sim::Vec3> exited = press(121 + host::kUseCooldownTicks, true);
		REQUIRE(exited.has_value());
		CHECK_FALSE(sv.seated(0));
		const sim::MotorParams &p = motor.params();
		const float pad = p.tuning.character_padding;
		const float height = p.poses[size_t(sim::Pose::Stand)].height;
		const sim::Vec3 first = sim::vehicles::hull_transform(body.rotation, body.origin).transform_point(nearest);
		const bool first_blocked = sv.obstacles().overlaps_capsule(first, p.radius + pad, height + 2.0f * pad);
		const bool clear = !sv.obstacles().overlaps_capsule(*exited, p.radius + pad, height + 2.0f * pad);
		std::printf("exit: Growler of spawner %zu, %zu exit points, the nearest at (%.2f %.2f %.2f) is %s; the driver "
					"got out at (%.2f %.2f %.2f), %.2f m from it, clear of the hulls %d, fits the level %d\n",
				*jeep, kind.exit_points.size(), double(nearest[0]), double(nearest[1]), double(nearest[2]),
				first_blocked ? "inside the parked Growler" : "clear", double((*exited)[0]), double((*exited)[1]),
				double((*exited)[2]), double(std::hypot((*exited)[0] - first[0], (*exited)[2] - first[2])), int(clear),
				int(motor.fits_standing(*exited)));
		REQUIRE(first_blocked);
		CHECK(clear);
		CHECK(motor.fits_standing(*exited));
	}

	TEST_CASE("vehicles: MP_007 ConquestSmall0: a soldier spawned at a parked Growler's centre of mass comes out of "
			  "its chassis without being launched") {
		tdm::TdmLevel *level = tdm::load_conquest_level_once();
		if (level == nullptr) {
			return;
		}
		const ChassisSpawn r = spawned_at_centre_of_mass(*level, "vehicles/growleritv/growleritv");
		CHECK_FALSE(r.inside);
		CHECK(r.farthest < r.half + 1.0f);
		CHECK(r.fastest < r.walk);
	}

	TEST_CASE("vehicles: MP_007 ConquestSmall0: a soldier spawned at a parked M1A2's centre of mass is not launched "
			  "out of its chassis") {
		tdm::TdmLevel *level = tdm::load_conquest_level_once();
		if (level == nullptr) {
			return;
		}
		const ChassisSpawn r = spawned_at_centre_of_mass(*level, "vehicles/m1a2/m1abrams");
		CHECK(r.farthest < r.half + 1.0f);
		CHECK(r.fastest < r.walk);
	}

	TEST_CASE("vehicles: MP_007 ConquestSmall0: every seat of every parked land vehicle has an exit point where a "
			  "soldier stands clear of the level and every hull") {
		tdm::TdmLevel *level = tdm::load_conquest_level_once();
		if (level == nullptr) {
			return;
		}
		auto vehicles = std::make_shared<host::LevelVehicles>(*level->shared->vehicles);
		for (host::LevelVehicleSpawner &sp : vehicles->spawners) {
			sp.initial_spawn_delay = 0.0f;
		}
		host::ServerVehicles sv;
		REQUIRE(sv.configure(vehicles, level->shared->static_world, 1.0f).ok());
		for (sim::Tick t = 1; t <= 150; ++t) {
			sv.spawn_due(t, nullptr);
			REQUIRE(sv.step(t, 0, [](uint8_t) { return true; }).ok());
		}
		core::Result<std::unique_ptr<sim::CollisionWorld>> world =
				sim::CollisionWorld::create(level->shared->static_world);
		REQUIRE(world.ok());
		sim::SoldierMotor motor;
		REQUIRE(motor.init(**world, level->shared->motor).ok());
		const sim::MotorParams &p = motor.params();
		const float pad = p.tuning.character_padding;
		const float height = p.poses[size_t(sim::Pose::Stand)].height;
		size_t seats = 0, nearest = 0;
		for (size_t i = 0; i < sv.vehicles().size(); ++i) {
			if (!sv.vehicles()[i].live) {
				continue;
			}
			const host::LevelVehicleKind &kind = vehicles->kinds[vehicles->spawners[i].kind];
			if (kind.model == nullptr || !(host::land_tracked(*kind.model) || host::land_jeep(*kind.model))) {
				continue;
			}
			const sim::VehicleBodyState body = sv.world()->state(sim::VehicleSlot(i)).body;
			const core::Transform hull = sim::vehicles::hull_transform(body.rotation, body.origin);
			for (uint8_t seat = 0; seat < kind.seats; ++seat) {
				const std::vector<core::Vec3> order = host::vehicle_exit_order(kind, seat);
				std::optional<size_t> taken;
				size_t clear = 0;
				for (size_t k = 0; k < order.size(); ++k) {
					const sim::Vec3 point = hull.transform_point(order[k]);
					if (motor.fits_standing(point) &&
							!sv.obstacles().overlaps_capsule(point, p.radius + pad, height + 2.0f * pad)) {
						++clear;
						taken = taken ? taken : std::optional<size_t>(k);
					}
				}
				std::printf("exit points: spawner %zu %s seat %u: %zu points, %zu clear, the soldier takes %s\n", i,
						kind.blueprint.c_str(), unsigned(seat), order.size(), clear,
						taken ? (*taken == 0 ? "the nearest" : ("number " + std::to_string(*taken + 1)).c_str())
							  : "none (the nearest)");
				CHECK_MESSAGE(taken.has_value(), kind.blueprint << " seat " << int(seat));
				++seats;
				nearest += taken && *taken == 0 ? 1u : 0u;
			}
		}
		std::printf("exit points: %zu of %zu seats get out at their nearest point\n", nearest, seats);
		CHECK(seats > 0u);
	}
}

TEST_SUITE("host-vehicles-water") {
	TEST_CASE("vehicles: MP_007 ConquestSmall0: a vehicle sunk in the river takes WaterDamage x t after "
			  "BelowWaterDamageDelay and throws its crew out once: the T-90, M1A2, Growler and VDV buggy") {
		tdm::TdmLevel *level = tdm::load_conquest_level_once();
		if (level == nullptr) {
			return;
		}
		REQUIRE(level->shared->water != nullptr);
		const sim::WaterSurface &water = *level->shared->water;
		core::Result<std::unique_ptr<sim::CollisionWorld>> world =
				sim::CollisionWorld::create(level->shared->static_world);
		REQUIRE(world.ok());
		sim::Vec3 deepest{};
		float surface = 0.0f, depth = 0.0f;
		for (size_t b = 0; b < water.body_count(); ++b) {
			const sim::Vec3 lo = water.body_min(b), hi = water.body_max(b);
			for (float z = lo[2] + 2.0f; z <= hi[2]; z += 4.0f) {
				for (float x = lo[0] + 2.0f; x <= hi[0]; x += 4.0f) {
					const std::optional<float> h = water.height(x, z);
					bool around = true;
					for (const float dx : { -8.0f, 0.0f, 8.0f }) {
						for (const float dz : { -8.0f, 0.0f, 8.0f }) {
							around = around && water.height(x + dx, z + dz).has_value();
						}
					}
					sim::StaticHit hit;
					if (!h || !around ||
							!(*world)->ground_below({ x, *h + 100.0f, z }, 400.0f, sim::query_mask::kMovement, &hit)) {
						continue;
					}
					if (*h - hit.position[1] > depth) {
						depth = *h - hit.position[1];
						surface = *h;
						deepest = hit.position;
					}
				}
			}
		}
		std::printf("MP_007 river: deepest with water 8 m around at (%.1f, %.1f), the bed %.2f m under the surface at "
					"%.2f\n",
				double(deepest[0]), double(deepest[2]), double(depth), double(surface));
		const host::LevelVehicles &lv = *level->shared->vehicles;
		size_t damaged = 0, dry = 0;
		std::set<std::string> sunk_and_damaged;
		for (size_t k = 0; k < lv.kinds.size(); ++k) {
			std::optional<size_t> target;
			for (size_t i = 0; i < lv.spawners.size() && !target; ++i) {
				if (lv.spawners[i].kind == k) {
					target = i;
				}
			}
			if (!target) {
				continue;
			}
			const host::LevelVehicleKind &kind = lv.kinds[k];
			const char *blueprint = kind.blueprint.c_str();
			CAPTURE(kind.blueprint);
			auto vehicles = std::make_shared<host::LevelVehicles>(lv);
			host::LevelVehicleSpawner &sunk = vehicles->spawners[*target];
			sunk.placement.position = { deepest[0], deepest[1] + 0.5f, deepest[2] };
			sunk.initial_spawn_delay = 0.0f;
			host::ServerVehicles sv;
			REQUIRE(sv.configure(vehicles, level->shared->static_world, 1.0f).ok());
			sv.set_water(&water);
			std::optional<float> first_lump;
			float health_before = 0.0f;
			std::optional<sim::Tick> live;
			for (sim::Tick t = 1; t < 6000 && (!live || t < *live + 60 * 12); ++t) {
				REQUIRE(sv.step(t, 0, [](uint8_t) { return true; }).ok());
				const std::optional<float> before = sv.health(*target);
				live = !live && before ? std::optional<sim::Tick>(t) : live;
				sv.step_health(t, {});
				sv.spawn_due(t, nullptr);
				const std::optional<float> after = sv.health(*target);
				if (!first_lump && before && after && *after < *before) {
					first_lump = *before - *after;
					health_before = *before;
				}
			}
			if (!sv.health(*target)) {
				std::printf("%s: not live in the vehicle world\n", blueprint);
				continue;
			}
			const sim::Vec3 centre = sv.hull(*target).transform_point(kind.box.centre);
			std::printf(
					"%s: WaterDamage %.0f, delay %.1f s, offset %.2f; hull centre %.2f m under the surface; %llu water "
					"hits, %llu throw-outs, first lump %.2f from %.1f\n",
					blueprint, double(kind.damage.water_damage), double(kind.damage.below_water_delay),
					double(kind.damage.water_damage_offset), double(surface - centre[1]),
					(unsigned long long)sv.stats().water_hits, (unsigned long long)sv.stats().water_throw_outs,
					double(first_lump.value_or(0.0f)), double(health_before));
			if (kind.damage.water_damage > 0.0f) {
				++damaged;
				sunk_and_damaged.insert(kind.blueprint);
				CHECK(surface - centre[1] > kind.damage.water_damage_offset);
				CHECK(sv.stats().water_throw_outs == 1);
				CHECK(sv.stats().water_hits >= 4);
				REQUIRE(first_lump.has_value());
				const float lump = kind.damage.water_damage * kind.damage.below_water_delay;
				CHECK(*first_lump >= lump);
				CHECK(*first_lump <= lump + kind.damage.water_damage * 2.0f * sim::kTickSeconds);
			} else {
				++dry;
				CHECK(sv.stats().water_hits == 0);
				CHECK(sv.stats().water_throw_outs == 0);
				CHECK_FALSE(first_lump.has_value());
			}
		}
		std::printf(
				"MP_007 ConquestSmall0: %zu vehicles with WaterDamage took it, %zu without took none\n", damaged, dry);
		CHECK(sunk_and_damaged ==
				std::set<std::string>{ "vehicles/growleritv/growleritv", "vehicles/m1a2/m1abrams", "vehicles/t90/t90",
						"vehicles/vdv_buggy/vdv_buggy" });
		CHECK(damaged == sunk_and_damaged.size());
	}
}
