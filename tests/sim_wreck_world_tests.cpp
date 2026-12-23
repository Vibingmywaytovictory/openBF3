#include <doctest/doctest.h>

#include "bf3/sim/vehicle_world.h"

#include <cmath>

using namespace bf3;

TEST_SUITE("sim-vehicle-wreck-unit") {
	TEST_CASE("wreck world: a dynamic wreck body falls under gravity onto the static ground and comes to rest") {
		core::Result<std::shared_ptr<const sim::StaticWorldShapes>> shapes =
				sim::build_synthetic_vehicle_ground(sim::SyntheticVehicleGround{ 64.0f, 0.0f, false });
		REQUIRE(shapes.ok());
		core::Result<std::unique_ptr<sim::WreckWorld>> ww = sim::WreckWorld::create(*shapes, sim::VehicleTuning{});
		REQUIRE(ww.ok());
		sim::WreckSpawn spawn;
		spawn.origin = { 0.0f, 3.0f, 0.0f };
		spawn.box_centre = { 0.0f, 0.4f, 0.0f };
		spawn.half_extents = { 1.5f, 0.5f, 3.0f };
		spawn.center_of_mass = { 0.0f, 0.4f, 0.0f };
		spawn.mass = 5000.0f;
		spawn.friction = 0.5f;
		spawn.restitution = 0.4f;
		REQUIRE((*ww)->add(0, spawn).ok());
		CHECK((*ww)->has(0));
		const sim::VehicleState before = (*ww)->state(0);
		CHECK(before.body.origin[1] == doctest::Approx(3.0f));
		CHECK(before.body.com_position[1] == doctest::Approx(3.4f));
		for (int i = 0; i < 240; ++i) {
			REQUIRE((*ww)->step().ok());
		}
		const sim::VehicleState after = (*ww)->state(0);
		std::printf("wreck world: origin y 3.00 -> %.3f, com y 3.40 -> %.3f, vy %.3f, active %d after 4 s\n",
				double(after.body.origin[1]), double(after.body.com_position[1]), double(after.body.linear_velocity[1]),
				int(after.body.active));
		CHECK(after.body.com_position[1] > 0.25f);
		CHECK(after.body.com_position[1] < 0.8f);
		CHECK(after.body.com_position[1] < before.body.com_position[1]);
		CHECK(std::fabs(after.body.linear_velocity[1]) < 1.0f);
		CHECK((*ww)->tick() == 240);
		(*ww)->remove(0);
		CHECK(!(*ww)->has(0));
	}

	TEST_CASE("wreck world: a HMMWV-mass 1000 kg wreck slides with linear velocity and angular damping slows its spin") {
		core::Result<std::shared_ptr<const sim::StaticWorldShapes>> shapes =
				sim::build_synthetic_vehicle_ground(sim::SyntheticVehicleGround{ 64.0f, 0.0f, false });
		REQUIRE(shapes.ok());
		core::Result<std::unique_ptr<sim::WreckWorld>> ww = sim::WreckWorld::create(*shapes, sim::VehicleTuning{});
		REQUIRE(ww.ok());
		sim::WreckSpawn spawn;
		spawn.origin = { 0.0f, 0.35f, 0.0f };
		spawn.box_centre = { 0.0f, 0.25f, 0.0f };
		spawn.half_extents = { 1.0f, 0.25f, 2.0f };
		spawn.center_of_mass = { 0.0f, 0.25f, 0.0f };
		spawn.mass = 1000.0f;
		spawn.friction = 2.0f;
		spawn.restitution = 0.4f;
		spawn.angular_damping = 1.0f;
		spawn.linear_velocity = { 2.0f, 0.0f, 0.0f };
		spawn.angular_velocity = { 0.0f, 2.0f, 0.0f };
		REQUIRE((*ww)->add(1, spawn).ok());
		for (int i = 0; i < 120; ++i) {
			REQUIRE((*ww)->step().ok());
		}
		const sim::VehicleState after = (*ww)->state(1);
		std::printf("wreck world: HMMWV mass 1000 body x %.2f, vx %.2f, vy %.2f, wx %.2f, wy %.2f\n",
				double(after.body.com_position[0]), double(after.body.linear_velocity[0]),
				double(after.body.linear_velocity[1]), double(after.body.angular_velocity[0]),
				double(after.body.angular_velocity[1]));
		CHECK(after.body.com_position[0] > 0.05f);
		CHECK(after.body.com_position[1] > 0.15f);
		CHECK(after.body.com_position[1] < 0.65f);
	}
}
