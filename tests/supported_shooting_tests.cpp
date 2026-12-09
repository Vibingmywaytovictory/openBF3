#include "sim_world_support.h"
#include "weapons_support.h"

#include "bf3/sim/soldier_motor.h"
#include "bf3/sim/weapons/supported_shooting.h"

#include <doctest/doctest.h>

#include <cmath>
#include <vector>

namespace {

using namespace bf3::test::weapons;
using bf3::sim::Command;
using bf3::sim::Pose;
using bf3::sim::Vec3;
using sw::SupportInput;
using sw::SupportProbe;
using sw::SupportState;

SupportInput still_input(bool p_down) {
	SupportInput in;
	in.allowed = true;
	in.deploy_down = p_down;
	in.delay_stand = 0.3f;
	in.delay_prone = 0.3f;
	in.dt = 1.0f / 30.0f;
	in.probe.found = true;
	in.probe.distance = 0.6f;
	in.probe.yaw_left_deg = -45.0f;
	in.probe.yaw_right_deg = 45.0f;
	return in;
}

sw::SupportedShootingParams retail_params() {
	sw::SupportedShootingParams p;
	p.present = true;
	p.stand = { 0.55f, 1.0f, -0.2f, 1.0f };
	p.crouch = { 0.6f, 1.0f, -0.2f, 1.0f };
	p.max_yaw_deg = 45.0f;
	return p;
}

void add_box(std::vector<bf3::sim::StaticTriangle> &r_out, float p_z0, float p_z1, float p_top) {
	sim_world_test::add_floor(r_out, -2.0f, p_z0, 2.0f, p_z1, p_top);
	for (const bool flip : { false, true }) {
		bf3::sim::StaticTriangle a;
		bf3::sim::StaticTriangle b;
		const Vec3 p0{ -2.0f, 0.0f, p_z0 }, p1{ 2.0f, 0.0f, p_z0 }, p2{ 2.0f, p_top, p_z0 }, p3{ -2.0f, p_top, p_z0 };
		a.v = flip ? std::array<Vec3, 3>{ p0, p2, p1 } : std::array<Vec3, 3>{ p0, p1, p2 };
		b.v = flip ? std::array<Vec3, 3>{ p0, p3, p2 } : std::array<Vec3, 3>{ p0, p2, p3 };
		r_out.push_back(a);
		r_out.push_back(b);
	}
}

std::unique_ptr<bf3::sim::CollisionWorld> ground_and_box(float p_box_top, bool p_box) {
	std::vector<bf3::sim::StaticTriangle> tris;
	sim_world_test::add_floor(tris, -10.0f, -10.0f, 10.0f, 10.0f, 0.0f);
	if (p_box) {
		add_box(tris, 0.6f, 1.0f, p_box_top);
	}
	return sim_world_test::world_of(sim_world_test::build(tris));
}

}

TEST_SUITE("weapons-unit") {
	TEST_CASE("supported shooting: TV1 deploy and undeploy take SupportDelayStand at dt 1/30") {
		SupportState st;
		st.flags = 0;
		const std::vector<float> expect{ 0.111f, 0.222f, 0.333f, 0.444f, 0.556f, 0.667f, 0.778f, 0.889f, 1.0f };
		for (size_t u = 0; u < expect.size(); ++u) {
			sw::step_supported_shooting(st, still_input(true));
			CAPTURE(u + 1);
			CHECK(st.progress == doctest::Approx(expect[u]).epsilon(0.005));
			CHECK(st.wanted());
			CHECK(st.supported() == (u + 1 == expect.size()));
		}
		SupportInput move = still_input(true);
		move.moving = true;
		sw::step_supported_shooting(st, move);
		CHECK_FALSE(st.wanted());
		CHECK(st.supported());
		CHECK(st.progress == doctest::Approx(0.889f).epsilon(0.005));
		for (int u = 2; u <= 8; ++u) {
			sw::step_supported_shooting(st, still_input(true));
			CHECK(st.supported());
		}
		sw::step_supported_shooting(st, still_input(true));
		sw::step_supported_shooting(st, still_input(true));
		CHECK_FALSE(st.supported());
		CHECK(st.progress == 0.0f);
	}

	TEST_CASE("supported shooting: only a fresh press with a found support deploys, and the exit list ends it") {
		SupportState st;
		SupportInput held = still_input(true);
		held.probe.found = false;
		sw::step_supported_shooting(st, held);
		CHECK_FALSE(st.wanted());
		sw::step_supported_shooting(st, still_input(true));
		CHECK_FALSE(st.wanted());
		sw::step_supported_shooting(st, still_input(false));
		SupportInput refused = still_input(true);
		refused.allowed = false;
		sw::step_supported_shooting(st, refused);
		CHECK_FALSE(st.wanted());
		sw::step_supported_shooting(st, still_input(false));
		sw::step_supported_shooting(st, still_input(true));
		CHECK(st.wanted());
		CHECK(st.distance == 0.6f);

		const auto deployed = [&]() {
			SupportState s;
			sw::step_supported_shooting(s, still_input(true));
			for (int i = 0; i < 10; ++i) {
				sw::step_supported_shooting(s, still_input(false));
			}
			REQUIRE(s.supported());
			return s;
		};
		const auto ends = [&](SupportInput p_in) {
			SupportState s = deployed();
			sw::step_supported_shooting(s, p_in);
			return !s.wanted();
		};
		SupportInput in = still_input(false);
		in.jump_pressed = true;
		CHECK(ends(in));
		in = still_input(false);
		in.pose = Pose::Crouch;
		CHECK(ends(in));
		in = still_input(false);
		in.allowed = false;
		CHECK(ends(in));
		in = still_input(false);
		in.weapon_changed = true;
		CHECK(ends(in));
		CHECK_FALSE(ends(still_input(false)));
		CHECK_FALSE(ends(still_input(true)));
	}

	TEST_CASE("supported shooting: the swing test casts 1.5 x the step either side and needs two different limits") {
		CHECK(sw::support_swing_steps(45.0f) == 3);
		CHECK(sw::support_swing_steps(180.0f) == 12);
		CHECK(sw::support_swing_steps(1.0f) == 1);
		const Vec3 support{ 0.0f, 0.2f, 0.6f };
		const Vec3 soldier{ 0.0f, 0.2f, 0.0f };
		std::vector<float> angles;
		const sw::SupportSwing clear =
				sw::support_swing(support, soldier, 45.0f, [&](const Vec3 &p_from, const Vec3 &p_to) {
					const Vec3 d{ p_to.x - p_from.x, 0.0f, p_to.z - p_from.z };
					CHECK(std::hypot(d.x, d.z) == doctest::Approx(0.9f));
					angles.push_back(std::atan2(d.x, -d.z) * 57.29578f);
					return false;
				});
		CHECK(clear.accepted);
		CHECK(clear.left_deg == doctest::Approx(-45.0f));
		CHECK(clear.right_deg == doctest::Approx(45.0f));
		REQUIRE(angles.size() == 6);
		for (size_t i = 0; i < 3; ++i) {
			CHECK(std::fabs(angles[i]) == doctest::Approx(22.5f * float(i + 1)));
			CHECK(std::fabs(angles[i + 3]) == doctest::Approx(22.5f * float(i + 1)));
			CHECK(angles[i] * angles[i + 3] < 0.0f);
		}
		int calls = 0;
		const sw::SupportSwing one_side =
				sw::support_swing(support, soldier, 45.0f, [&](const Vec3 &, const Vec3 &) { return ++calls == 1; });
		CHECK(one_side.accepted);
		CHECK(one_side.right_deg == 0.0f);
		CHECK(one_side.left_deg == doctest::Approx(-45.0f));
		const sw::SupportSwing blocked =
				sw::support_swing(support, soldier, 45.0f, [](const Vec3 &, const Vec3 &) { return true; });
		CHECK_FALSE(blocked.accepted);
	}

	TEST_CASE("supported shooting: TV2 the stand probe takes an edge below the gun with nothing above it") {
		const float reference = 1.4f;
		sw::SupportFrame frame;
		frame.reference_height = reference;
		const auto probe = [&](float p_top, bool p_box) {
			const std::unique_ptr<bf3::sim::CollisionWorld> world = ground_and_box(p_top, p_box);
			return sw::probe_support(*world, bf3::sim::query_mask::kAll, retail_params(), frame);
		};
		const SupportProbe low = probe(reference + 0.3f, true);
		REQUIRE(low.found);
		CHECK(low.point.y == doctest::Approx(reference + 0.3f).epsilon(0.001));
		CHECK(low.point.z == doctest::Approx(0.71f).epsilon(0.001));
		CHECK(low.distance == doctest::Approx(0.71f).epsilon(0.001));
		CHECK_FALSE(probe(reference + 0.7f, true).found);
		CHECK_FALSE(probe(reference + 0.3f, false).found);
		frame.pose = Pose::Crouch;
		CHECK(probe(reference + 0.3f, true).found);
	}

	TEST_CASE("supported shooting: R16-WH-bipod B2 the vertical ray finds the top of the object the face ray hit, "
			  "not a thin plate of another object lying on it") {
		const float reference = 1.4f;
		const float top = reference + 0.3f;
		std::vector<bf3::sim::StaticTriangle> tris;
		sim_world_test::add_floor(tris, -10.0f, -10.0f, 10.0f, 10.0f, 0.0f);
		add_box(tris, 0.6f, 1.0f, top);
		for (size_t i = 2; i < tris.size(); ++i) {
			tris[i].object = 1;
		}
		const size_t plate = tris.size();
		sim_world_test::add_floor(tris, -2.0f, 0.6f, 2.0f, 1.0f, top + 0.02f);
		for (size_t i = plate; i < tris.size(); ++i) {
			tris[i].object = 2;
		}
		const std::unique_ptr<bf3::sim::CollisionWorld> world = sim_world_test::world_of(sim_world_test::build(tris));
		sw::SupportFrame frame;
		frame.reference_height = reference;
		const SupportProbe p = sw::probe_support(*world, bf3::sim::query_mask::kAll, retail_params(), frame);
		REQUIRE(p.found);
		CHECK(p.point.y == doctest::Approx(top).epsilon(0.001));
	}

	TEST_CASE("supported shooting: TV3 prone on flat ground supports 0.6 m ahead with the full swing") {
		const std::unique_ptr<bf3::sim::CollisionWorld> flat = ground_and_box(0.0f, false);
		sw::SupportFrame frame;
		frame.pose = Pose::Prone;
		frame.reference_height = 0.3f;
		const SupportProbe p = sw::probe_support(*flat, bf3::sim::query_mask::kAll, retail_params(), frame);
		REQUIRE(p.found);
		CHECK(p.point.z == doctest::Approx(0.6f));
		CHECK(p.distance == 0.6f);
		CHECK(p.yaw_left_deg == doctest::Approx(-45.0f));
		CHECK(p.yaw_right_deg == doctest::Approx(45.0f));
		const std::unique_ptr<bf3::sim::CollisionWorld> wall = ground_and_box(2.0f, true);
		CHECK_FALSE(sw::probe_support(*wall, bf3::sim::query_mask::kAll, retail_params(), frame).found);
	}

	TEST_CASE("supported shooting: TV5 a deployed bipod applies its OnlyInSupportedShooting modifier in the weapon "
			  "step") {
		Synthetic s;
		s.def = weapon("synthetic_bipod", gp::FireLogic::Automatic, 600.0f);
		s.def.can_be_in_supported_shooting = true;
		s.def.support_delay_stand = 0.3f;
		s.def.support_delay_prone = 0.3f;
		gp::SwayGatedModifier bipod;
		bipod.unlock = "u_synthetic_bipod";
		bipod.only_in_supported_shooting = true;
		for (auto &stance : bipod.mod) {
			for (gp::SwayModifier &m : stance) {
				m.min_angle = 0.25f;
				m.recoil_magnitude = 0.25f;
			}
		}
		s.def.sway.conditional.push_back(bipod);
		auto materials = std::make_shared<const sw::SurfaceMaterialTable>();
		auto table = std::make_shared<sw::WeaponTable>();
		table->defs.push_back(sim_def(s, *materials));
		table->materials = materials;
		table->supported_shooting = retail_params();
		const std::vector<uint16_t> loadout{ 0 };
		sw::SoldierWeaponsState st;
		REQUIRE(sw::spawn_soldier_weapons(st, *table, loadout, 0, 0).ok());
		sw::WeaponContext ctx;
		ctx.sway.zoom = sw::Zoom::Zoom;
		sw::WeaponTickOutput out;
		const auto step = [&](bool p_down, bool p_found) {
			Command c;
			c.tick = st.tick + 1;
			c.buttons = sw::with_weapon_input(0, sw::WeaponInput{ .zoom = true, .supported_shooting = p_down });
			ctx.support_probe = SupportProbe{};
			ctx.support_probe.found = p_found && sw::support_probe_needed(*table, st, c);
			ctx.support_probe.yaw_left_deg = -45.0f;
			ctx.support_probe.yaw_right_deg = 45.0f;
			sw::step_soldier_weapons(*table, st, c, ctx, 7, out);
		};
		for (int i = 0; i < 120; ++i) {
			step(true, false);
		}
		CHECK_FALSE(st.support.wanted());
		const float unsupported = st.current().sway.dispersion;
		CHECK(unsupported == doctest::Approx(0.2f));
		step(false, true);
		int ticks = 0;
		while (!st.support.supported() && ticks < 60) {
			step(true, true);
			CHECK(st.support.wanted());
			++ticks;
		}
		CHECK(ticks >= 18);
		CHECK(ticks <= 19);
		for (int i = 0; i < 120; ++i) {
			step(true, true);
		}
		CHECK(st.current().sway.dispersion == doctest::Approx(0.05f));
	}
	TEST_CASE("supported shooting: R4-A3 B2 3 DisableFiringWhileDeployingBipod blocks fire while the bipod deploys, "
			  "and only when set") {
		Synthetic s;
		s.def = weapon("synthetic_bipod", gp::FireLogic::Automatic, 600.0f);
		s.def.can_be_in_supported_shooting = true;
		s.def.support_delay_stand = 0.3f;
		s.def.support_delay_prone = 0.3f;
		auto materials = std::make_shared<const sw::SurfaceMaterialTable>();
		for (const bool disable : { false, true }) {
			CAPTURE(disable);
			auto table = std::make_shared<sw::WeaponTable>();
			table->defs.push_back(sim_def(s, *materials));
			table->materials = materials;
			table->supported_shooting = retail_params();
			table->supported_shooting.disable_firing_while_deploying = disable;
			const std::vector<uint16_t> loadout{ 0 };
			sw::SoldierWeaponsState st;
			REQUIRE(sw::spawn_soldier_weapons(st, *table, loadout, 0, 0).ok());
			sw::WeaponContext ctx;
			sw::WeaponTickOutput out;
			const auto step = [&](bool p_down, bool p_fire) {
				Command c;
				c.tick = st.tick + 1;
				c.buttons = sw::with_weapon_input(
						0, sw::WeaponInput{ .fire = p_fire, .zoom = true, .supported_shooting = p_down });
				ctx.support_probe = SupportProbe{};
				ctx.support_probe.found = sw::support_probe_needed(*table, st, c);
				ctx.support_probe.yaw_left_deg = -45.0f;
				ctx.support_probe.yaw_right_deg = 45.0f;
				sw::step_soldier_weapons(*table, st, c, ctx, 7, out);
				return uint32_t(out.shot_count);
			};
			for (int i = 0; i < 120; ++i) {
				step(false, false);
			}
			uint32_t deploying_shots = 0;
			uint32_t supported_shots = 0;
			int ticks = 0;
			while (!st.support.supported() && ticks < 60) {
				const uint32_t shots = step(true, true);
				(st.support.supported() ? supported_shots : deploying_shots) += shots;
				++ticks;
			}
			REQUIRE(st.support.supported());
			for (int i = 0; i < 30; ++i) {
				supported_shots += step(true, true);
			}
			CHECK(supported_shots > 0u);
			if (disable) {
				CHECK(deploying_shots == 0u);
			} else {
				CHECK(deploying_shots > 0u);
			}
		}
	}

	TEST_CASE("supported shooting: R16-WH-bipod A3 and its checker a soldier off the ground (ladder, slide, parachute, "
			  "air, vault) cannot deploy, and a deployed bipod ends at once when he leaves the ground") {
		Synthetic s;
		s.def = weapon("synthetic_bipod", gp::FireLogic::Automatic, 600.0f);
		s.def.can_be_in_supported_shooting = true;
		s.def.support_delay_stand = 0.3f;
		s.def.support_delay_prone = 0.3f;
		auto materials = std::make_shared<const sw::SurfaceMaterialTable>();
		auto table = std::make_shared<sw::WeaponTable>();
		table->defs.push_back(sim_def(s, *materials));
		table->materials = materials;
		table->supported_shooting = retail_params();
		const bf3::sim::MotorParams motor;
		const std::vector<uint16_t> loadout{ 0 };
		for (const bf3::sim::MoveMode mode :
				{ bf3::sim::MoveMode::Climbing, bf3::sim::MoveMode::Sliding, bf3::sim::MoveMode::Parachute,
						bf3::sim::MoveMode::InAir, bf3::sim::MoveMode::AnimationControlled }) {
			CAPTURE(int(mode));
			sw::SoldierWeaponsState st;
			REQUIRE(sw::spawn_soldier_weapons(st, *table, loadout, 0, 0).ok());
			bf3::sim::SoldierState soldier;
			soldier.flags = bf3::sim::soldier_flags::kAlive | bf3::sim::soldier_flags::kGrounded;
			sw::WeaponTickOutput out;
			const auto step = [&](bool p_down) {
				Command c;
				c.tick = st.tick + 1;
				c.buttons = sw::with_weapon_input(0, sw::WeaponInput{ .zoom = true, .supported_shooting = p_down });
				sw::WeaponContext ctx = sw::make_weapon_context(motor, soldier, soldier, c, 0.0f);
				ctx.support_probe.found = sw::support_probe_needed(*table, st, c);
				ctx.support_probe.yaw_left_deg = -45.0f;
				ctx.support_probe.yaw_right_deg = 45.0f;
				sw::step_soldier_weapons(*table, st, c, ctx, 7, out);
			};
			soldier.mode = mode;
			step(false);
			step(true);
			CHECK_FALSE(st.support.wanted());
			for (int i = 0; i < 30; ++i) {
				step(true);
			}
			CHECK_FALSE(st.support.supported());

			soldier.mode = bf3::sim::MoveMode::OnGround;
			step(false);
			int ticks = 0;
			while (!st.support.supported() && ticks < 60) {
				step(true);
				++ticks;
			}
			REQUIRE(st.support.supported());
			soldier.mode = mode;
			step(true);
			CHECK_FALSE(st.support.wanted());
			CHECK_FALSE(st.support.supported());
			CHECK(st.support.progress == 0.0f);
		}
	}
}
