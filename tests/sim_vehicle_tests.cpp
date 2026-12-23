#include <doctest/doctest.h>

#include "bf3/core/ebx.h"
#include "bf3/core/gameplay/vehicle_drive.h"
#include "bf3/core/gameplay/work_budget.h"
#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/install_snapshot.h"
#include "bf3/core/level/collision_soup.h"
#include "bf3/core/level/level.h"
#include "bf3/core/level/vehicle_spawns.h"
#include "bf3/core/thread_pool.h"
#include "bf3/core/util/elapsed.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/static_world.h"
#include "bf3/sim/vehicle_ghost.h"
#include "bf3/sim/vehicle_model.h"
#include "bf3/sim/vehicle_types.h"
#include "bf3/sim/vehicle_world.h"
#include "bf3/sim/vehicles/chassis_rules.h"
#include "bf3/sim/vehicles/land_wheel.h"
#include "bf3/sim/vehicles/tracked_rules.h"
#include "bf3/sim/vehicles/tyre_rules.h"
#include "bf3/sim_harness/vehicle_course.h"
#include "bf3/sim_harness/vehicle_replay.h"
#include "collision_world_internal.h"
#include "test_support.h"
#include "vehicle_world_internal.h"

#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace bf3;
using namespace bf3::sim;
namespace gp = bf3::core::gameplay;

namespace {

using bf3::core::seconds_since;

std::string read_text(const char *p_path) {
	std::ifstream in(p_path, std::ios::binary);
	std::ostringstream s;
	s << in.rdbuf();
	return s.str();
}

#ifdef OPENBF3_S2_ASAN
constexpr bool kAsan = true;
#else
constexpr bool kAsan = false;
#endif

gp::VehicleDriveDef humvee_def() {
	gp::VehicleDriveDef d;
	d.blueprint = "fixture/humveearmored";
	gp::ChassisConfigDef &c = d.chassis;
	c.body_mass = 1500.0f;
	c.gravity_modifier = 1.85f;
	c.center_of_mass = { 0.0f, 0.6f, 0.2f };
	c.inertia_modifier = { 1.49f, 1.51f, 1.5f };
	c.air_density = 1.225f;
	c.air_drag_area = 9.0f;
	c.coefficient_of_air_friction = 0.5f;
	c.anti_roll_front = 1.2f;
	c.anti_roll_rear = 0.5f;
	c.yaw = { 0.0f, 0.23f, 0.85f, 0.1f };
	c.throttle = { 0.0f, 0.0f, 0.0f, 0.2f };
	c.brake = { 0.0f, 0.0f, 0.0f, 0.2f };
	c.use_gearbox = true;
	c.use_stand_still_brake = true;
	c.use_stand_still_sleep = true;
	c.stand_still_low_speed_time_limit = 2.0f;
	c.allow_negative_throttle = true;
	gp::GearboxDef &g = d.gearbox;
	g.present = true;
	g.forward_ratios = { 3.0f, 1.8f, 1.7f, 1.65f, 1.4f };
	g.forward_speeds = { 250.0f, 350.0f, 600.0f, 700.0f, 900.0f };
	g.reverse_ratios = { -3.0f, -1.2f };
	g.reverse_speeds = { 100.0f, 150.0f };
	g.clutch_speed_factor = 10.0f;
	g.transmission_efficiency = 1.0f;
	g.gearbox_type = 1;
	g.gear_down_speed_factor = 0.85f;
	g.opposite_dir_gear_change_max_speed = 10.0f;
	g.opposite_dir_gear_change_time = 0.1f;
	g.use_neutral_gear = true;
	for (int axle = 0; axle < 2; ++axle) {
		gp::WheelConfigDef w;
		w.radius = 0.46f;
		w.width = 0.3f;
		w.mass = axle == 0 ? 12.0f : 15.0f;
		w.inertia = { 2.5f, 2.5f, 2.5f };
		w.spring_length = 0.4f;
		w.spring_stiffness = 0.5f;
		w.spring_damping = 0.06f;
		w.brake_force = 4000.0f;
		w.brake_factor = axle == 0 ? 0.0f : 50.0f;
		w.diff_gear_ratio = 3.8f;
		w.driving_type = 1;
		w.steering_type = axle == 0 ? 1 : 0;
		w.fx_torque_radius_multiplier = axle == 0 ? 1.0f : 1.85f;
		w.longitudinal_friction_force_max_factor = axle == 0 ? 3.5f : 5.0f;
		w.lateral_friction_force_max_factor = axle == 0 ? 8.0f : 7.0f;
		w.angular_velocity_min_slip_condition = 5700.0f;
		w.side_slip_angle_max_slip_condition = 5700.0f;
		w.wheel_velocity_x_min_slip_condition = 360.0f;
		w.wheel_slip_ratio_max_slip_condition = 100.0f;
		w.lateral_pos_k = 5.002381f;
		w.lateral_neg_k = 0.053606f;
		w.longitudinal_pos_k = 5.39649f;
		w.longitudinal_neg_k = 0.176533f;
		w.slope_grip_min_angle = 40.0f;
		w.slope_grip_max_angle = 90.0f;
		if (axle == 0) {
			w.steering_sensitivity = { { 0, 0.25f }, { 15, 0.22f }, { 25, 0.18f }, { 30, 0.15f }, { 66, 0.12f }, { 150, 0.12f } };
		}
		d.wheel_configs.push_back(w);
	}
	const float xs[2] = { 0.98269f, -0.98207f };
	const float zs[2] = { 1.94698f, -1.75039f };
	for (int axle = 0; axle < 2; ++axle) {
		for (int side = 0; side < 2; ++side) {
			gp::VehicleWheelDef w;
			w.physics_type = "wptNormal";
			w.transform.trans = { xs[side], 0.48876f, zs[axle] };
			w.config = uint32_t(axle);
			d.wheels.push_back(w);
		}
	}
	gp::EngineDef e;
	e.config_type = "CombustionEngineConfigData";
	e.rpm_points = { 500, 1000, 2000, 2800, 3500, 4000, 4500 };
	e.torque_points = { 250, 450, 400, 285, 185, 85, 30 };
	e.rpm_min = 500;
	e.rpm_max = 5000;
	e.internal_acceleration = 8;
	e.internal_deceleration = 5;
	d.engines.push_back(e);
	gp::DriveRigidBodyDef body;
	body.body_type = "RBTypeCollision";
	body.mass = 1500.0f;
	body.friction = 0.5f;
	body.restitution = 0.4f;
	d.rigid_bodies.push_back(body);
	d.physics_asset = "fixture";
	return d;
}

std::vector<std::vector<Vec3>> humvee_pieces() {
	std::vector<std::vector<Vec3>> out;
	const std::array<std::array<Vec3, 2>, 4> boxes{ { { Vec3{ -1.211f, 0.811f, -2.778f }, Vec3{ 1.210f, 1.222f, 2.635f } },
			{ Vec3{ -1.216f, 0.417f, -1.036f }, Vec3{ 1.216f, 1.881f, 0.958f } }, { Vec3{ -1.214f, 0.735f, -2.750f }, Vec3{ 1.202f, 1.830f, -0.917f } },
			{ Vec3{ -0.801f, 0.461f, -1.948f }, Vec3{ 0.788f, 0.924f, 2.342f } } } };
	for (const auto &b : boxes) {
		std::vector<Vec3> p;
		for (int i = 0; i < 8; ++i) {
			p.push_back({ (i & 1) ? b[1][0] : b[0][0], (i & 2) ? b[1][1] : b[0][1], (i & 4) ? b[1][2] : b[0][2] });
		}
		out.push_back(p);
	}

	std::vector<Vec3> ring;
	const float cx = -0.021f, cz = 0.7025f, r = 0.46f;
	for (int k = 0; k < 12; ++k) {
		const float a = float(k) * 6.2831853f / 12.0f;
		for (const float y : { 1.945f, 2.530f }) {
			ring.push_back({ cx + r * std::cos(a), y, cz + r * std::sin(a) });
		}
	}
	out.push_back(ring);
	return out;
}

std::shared_ptr<const VehicleModel> fixture_model(const VehicleTuning &p_tuning = {}) {
	static const std::vector<std::vector<Vec3>> pieces = humvee_pieces();
	std::vector<ChassisPieceSource> sources;
	for (size_t i = 0; i < pieces.size(); ++i) {
		sources.push_back({ std::span<const Vec3>(pieces[i]), i < 4 ? 0.03f : 0.015f });
	}
	core::Result<std::shared_ptr<const VehicleModel>> m = build_vehicle_model(humvee_def(), sources, p_tuning);
	REQUIRE_MESSAGE(m.ok(), (m.ok() ? std::string() : m.error().message));
	return *m;
}

std::shared_ptr<const VehicleModel> shifting_jeep_model(float p_rear_brake_factor) {
	static const std::vector<std::vector<Vec3>> pieces = humvee_pieces();
	std::vector<ChassisPieceSource> sources;
	for (size_t i = 0; i < pieces.size(); ++i) {
		sources.push_back({ std::span<const Vec3>(pieces[i]), i < 4 ? 0.03f : 0.015f });
	}
	gp::VehicleDriveDef d = humvee_def();
	d.gearbox.forward_speeds = { 25.0f, 35.0f, 60.0f, 70.0f, 90.0f };
	d.gearbox.reverse_speeds = { 20.0f, 30.0f };
	d.wheel_configs[1].brake_factor = p_rear_brake_factor;
	core::Result<std::shared_ptr<const VehicleModel>> m = build_vehicle_model(d, sources, VehicleTuning{});
	REQUIRE_MESSAGE(m.ok(), (m.ok() ? std::string() : m.error().message));
	return *m;
}

std::shared_ptr<const StaticWorldShapes> ground_shapes(bool p_features = true) {
	static std::shared_ptr<const StaticWorldShapes> with, without;
	std::shared_ptr<const StaticWorldShapes> &slot = p_features ? with : without;
	if (slot == nullptr) {
		SyntheticVehicleGround g;
		g.features = p_features;
		core::Result<std::shared_ptr<const StaticWorldShapes>> s = build_synthetic_vehicle_ground(g);
		REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
		slot = *s;
	}
	return slot;
}

std::unique_ptr<VehicleWorld> world_with(std::shared_ptr<const StaticWorldShapes> p_shapes, std::shared_ptr<const VehicleModel> p_model,
		std::span<const VehiclePlacement> p_at) {
	VehicleWorldOptions o;
	o.max_vehicles = uint32_t(std::max<size_t>(p_at.size(), 1));
	o.tuning = p_model->tuning;
	core::Result<std::unique_ptr<VehicleWorld>> w = VehicleWorld::create(std::move(p_shapes), o);
	REQUIRE_MESSAGE(w.ok(), (w.ok() ? std::string() : w.error().message));
	for (size_t i = 0; i < p_at.size(); ++i) {
		const core::Status s = (*w)->add_vehicle(VehicleSlot(i), p_model, p_at[i]);
		REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
	}
	return std::move(*w);
}

std::unique_ptr<VehicleWorld> world_at(std::shared_ptr<const StaticWorldShapes> p_shapes, std::shared_ptr<const VehicleModel> p_model,
		const VehiclePlacement &p_at) {
	return world_with(std::move(p_shapes), std::move(p_model), std::span<const VehiclePlacement>(&p_at, 1));
}

void step1(VehicleWorld &r_world, const VehicleCommand &p_command) {
	const VehicleSlot slot = 0;
	const core::Status s = r_world.step(std::span<const VehicleSlot>(&slot, 1), std::span<const VehicleCommand>(&p_command, 1));
	REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
}

void settle(VehicleWorld &r_world) {
	for (uint32_t t = 0; t < kSettleTicks; ++t) {
		step1(r_world, kSettleCommand);
	}
}

VehicleCommand command(int p_throttle, int p_brake, int p_steer, uint8_t p_buttons = 0) {
	VehicleCommand c;
	c.throttle = int8_t(p_throttle);
	c.brake = uint8_t(p_brake);
	c.steer = int8_t(p_steer);
	c.buttons = p_buttons;
	return c;
}

VehiclePlacement placed(float p_x, float p_y, float p_z) {
	VehiclePlacement p;
	p.position = { p_x, p_y + 0.05f, p_z };
	return p;
}

std::vector<uint8_t> body_bytes(const VehicleWorld &p_world, VehicleSlot p_slot) {
	std::vector<uint8_t> b;
	p_world.impl().save_body_stream(p_slot, b);
	return b;
}

std::vector<uint8_t> constraint_bytes(const VehicleWorld &p_world, VehicleSlot p_slot) {
	std::vector<uint8_t> b;
	p_world.impl().save_constraint_stream(p_slot, b);
	return b;
}

void print_handling(const char *p_what, const VehicleHandling &p_h) {
	std::printf("H %s (unverified placeholders for S5 Session 2): 0-60 km/h %.2f s, speed at 6 s %.1f km/h (IW4L target 68), braking from 60 km/h "
				"%.2f m at %.2f m/s^2 (IW4L ~10), turning circle %.2f m kerb to kerb (%.2f m CoM), top speed %.1f km/h\n",
			p_what, double(p_h.time_0_60_kmh), double(p_h.speed_at_6s_kmh), double(p_h.brake_distance_60_m), double(p_h.brake_deceleration),
			double(p_h.turning_circle_m), double(p_h.turning_circle_com_m), double(p_h.top_speed_kmh));
}

constexpr unsigned kCourseLanes = 4;

void check_pod_bases(const VehicleCourseReport &p_report) {
	for (const VehicleCorrectionReport &x : p_report.corrections) {
		if (x.mode == VehicleRestoreMode::ExactPod || x.mode == VehicleRestoreMode::PodOwnLambdas) {
			CHECK_MESSAGE(x.diverged_bases > 0, vehicle_course_name(p_report.course.kind) << " " << vehicle_restore_mode_name(x.mode) << " R=" << x.replay_ticks);
		} else if (x.mode == VehicleRestoreMode::Full) {
			CHECK(x.diverged_bases == 0);
		}
	}
}

}

TEST_SUITE("sim-vehicle-unit") {
	TEST_CASE("sim.vehicle: the shipped vehicle_tuning.cfg parses to the defaults; format / parse round trip; hostile text fails with the line") {
#ifdef OPENBF3_VEHICLE_TUNING_CFG
		const std::string text = read_text(OPENBF3_VEHICLE_TUNING_CFG);
		REQUIRE(!text.empty());
		core::Result<VehicleTuning> shipped = parse_vehicle_tuning(text);
		REQUIRE_MESSAGE(shipped.ok(), (shipped.ok() ? std::string() : shipped.error().message));
		CHECK(*shipped == VehicleTuning{});
#endif
		VehicleTuning t;
		t.gravity = 9.80665f;
		t.tester = WheelCollisionTester::Ray;
		t.lateral_grip = 0.75f;
		t.velocity_steps = 17;
		core::Result<VehicleTuning> back = parse_vehicle_tuning(format_vehicle_tuning(t));
		REQUIRE(back.ok());
		CHECK(*back == t);
		CHECK(vehicle_tuning_hash(t) != vehicle_tuning_hash(VehicleTuning{}));
		const char *bad[] = { "nonsense = 1", "gravity = 1\ngravity = 2", "gravity 9.81", "gravity = nan",
			"gravity = 1e40", "gravity = -1", "tester = laser", "steer_model = auto", "wheel_drive_share = 10",
			"collision_steps = 0", "collision_steps = 1.5", "velocity_steps = 99999999999" };
		for (const char *b : bad) {
			const core::Result<VehicleTuning> r = parse_vehicle_tuning(b);
			CHECK_MESSAGE(!r.ok(), b);
			if (!r.ok()) {
				CHECK(r.error().message.find("line") != std::string::npos);
			}
		}
		CHECK(!parse_vehicle_tuning(std::string(300, 'x')).ok());
		std::string many;
		for (int i = 0; i < 600; ++i) {
			many += "# comment\n";
		}
		CHECK(!parse_vehicle_tuning(many).ok());
		CHECK(parse_vehicle_tuning("# only a comment\n\n").ok());
	}

	TEST_CASE("sim.vehicle: ghost codec: 482 bits for the Humvee, round trip within half a step, hostile codes refused "
			  "with the state untouched") {
		CHECK(vehicle_ghost_bits(kDefaultVehicleGhost, 4) == 482);
		VehicleGhostQuantisation no_suspension = kDefaultVehicleGhost;
		no_suspension.send_suspension = false;
		CHECK(vehicle_ghost_bits(no_suspension, 4) == 418);
		const std::shared_ptr<const VehicleModel> model = fixture_model();
		const VehicleGhostScale scale = vehicle_ghost_scale(*model);
		CHECK(scale.wheel_count == 4);
		CHECK(scale.min_gear == -2);
		CHECK(scale.max_gear == 5);
		std::mt19937 rng(7);
		std::uniform_real_distribution<float> u(-1.0f, 1.0f);
		for (int i = 0; i < 500; ++i) {
			VehicleState s;
			s.wheel_count = 4;
			s.body.com_position = { 765.0f * u(rng), 140.0f + 50.0f * u(rng), 765.0f * u(rng) };
			std::array<float, 4> q{ u(rng), u(rng), u(rng), u(rng) };
			const float n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
			for (float &c : q) {
				c /= n;
			}
			s.body.rotation = q;
			s.body.linear_velocity = { 40.0f * u(rng), 10.0f * u(rng), 40.0f * u(rng) };
			s.body.angular_velocity = { 3.0f * u(rng), 3.0f * u(rng), 3.0f * u(rng) };
			for (size_t w = 0; w < 4; ++w) {
				s.wheels[w].suspension_length = 0.2f + 0.19f * u(rng);
				s.wheels[w].angular_velocity = 90.0f * u(rng);
				s.wheels[w].angle = 3.14f + 3.0f * u(rng);
			}
			s.controller.engine_rpm = 2500.0f + 2000.0f * u(rng);
			s.controller.gear = int32_t(std::lround(2.0f + 3.0f * u(rng)));
			s.controller.clutch = 0.5f + 0.5f * u(rng);
			s.driver.steer_filter = u(rng);
			s.driver.throttle_filter = u(rng);
			s.driver.brake_filter = 0.5f + 0.5f * u(rng);
			s.driver.stand_still_ticks = uint16_t(i % 121);
			s.driver.engine_rpm = 2500.0f + 2000.0f * u(rng);
			s.driver.gearbox.gear = int32_t(std::lround(1.5f + 3.5f * u(rng)));
			s.driver.gearbox.phase = vehicles::GearPhase(i % 4);
			s.driver.gearbox.pending = int8_t(i % 3 - 1);
			s.driver.gearbox.reverse_direction = uint8_t(i % 2);
			s.driver.gearbox.clutch = 0.5f + 0.5f * u(rng);
			s.driver.gearbox.timer = 0.9f + 0.9f * u(rng);
			VehicleState back;
			back.wheel_count = 4;
			const VehicleGhostCodes codes = encode_vehicle_ghost(s, kDefaultVehicleGhost, scale);
			const core::Status ok = decode_vehicle_ghost(codes, kDefaultVehicleGhost, scale, back);
			REQUIRE_MESSAGE(ok.ok(), (ok.ok() ? std::string() : ok.error().message));
			for (size_t a = 0; a < 3; ++a) {
				CHECK(std::fabs(back.body.com_position[a] - s.body.com_position[a]) <= (a == 1 ? 1.0f / 256.0f : 1.0f / 512.0f) + 1e-4f);
				CHECK(std::fabs(back.body.linear_velocity[a] - s.body.linear_velocity[a]) <= 1.0f / 128.0f + 1e-5f);
				CHECK(std::fabs(back.body.angular_velocity[a] - s.body.angular_velocity[a]) <= 1.0f / 512.0f + 1e-5f);
			}
			const float d = std::fabs(q[0] * back.body.rotation[0] + q[1] * back.body.rotation[1] + q[2] * back.body.rotation[2] + q[3] * back.body.rotation[3]);
			CHECK(d > 0.99999f);
			CHECK(back.controller.gear == s.controller.gear);
			CHECK(back.driver.stand_still_ticks == s.driver.stand_still_ticks);
			CHECK(back.driver.gearbox.gear == s.driver.gearbox.gear);
			CHECK(back.driver.gearbox.phase == s.driver.gearbox.phase);
			CHECK(back.driver.gearbox.pending == s.driver.gearbox.pending);
			CHECK(back.driver.gearbox.reverse_direction == s.driver.gearbox.reverse_direction);
			CHECK(std::fabs(back.driver.engine_rpm - s.driver.engine_rpm) <= 0.125f + 1e-3f);
			CHECK(std::fabs(back.driver.gearbox.clutch - s.driver.gearbox.clutch) <= 0.5f / 255.0f + 1e-5f);
			CHECK(std::fabs(back.driver.gearbox.timer - s.driver.gearbox.timer) <= 0.5f / 256.0f + 1e-5f);
			CHECK(std::fabs(back.wheels[2].suspension_length - s.wheels[2].suspension_length) <= 0.4f / 65535.0f);
		}

		VehicleState good;
		good.wheel_count = 4;
		good.controller.gear = 1;
		const VehicleGhostCodes base = encode_vehicle_ghost(good, kDefaultVehicleGhost, scale);
		std::vector<std::pair<const char *, VehicleGhostCodes>> hostile;
		VehicleGhostCodes h = base;
		h.position[0] = 1u << 21;
		hostile.push_back({ "position width", h });
		h = base;
		h.orientation_largest = 4;
		hostile.push_back({ "largest index", h });
		h = base;
		h.orientation_largest = 3;
		h.orientation[0] = h.orientation[1] = h.orientation[2] = 2047;
		hostile.push_back({ "smallest-three radicand", h });
		h = base;
		h.active = 2;
		hostile.push_back({ "active = 2", h });
		h = base;
		h.reversing = 2;
		hostile.push_back({ "reversing = 2", h });
		h = base;
		h.wheel_count = 3;
		hostile.push_back({ "wheel count", h });
		h = base;
		h.wheel_count = 9;
		hostile.push_back({ "wheel count above 8", h });
		h = base;
		h.gear = 8 + 6;
		hostile.push_back({ "gear above the model's", h });
		h = base;
		h.gear = 8 - 3;
		hostile.push_back({ "gear below the model's", h });
		h = base;
		h.wheel_spin[1] = 1u << 15;
		hostile.push_back({ "wheel spin width", h });
		h = base;
		h.stand_still = 1u << 10;
		hostile.push_back({ "stand-still width", h });
		h = base;
		h.land_phase = 4;
		hostile.push_back({ "land gearbox phase 4", h });
		h = base;
		h.land_pending = 3;
		hostile.push_back({ "land pending 3", h });
		h = base;
		h.land_direction = 2;
		hostile.push_back({ "land direction 2", h });
		h = base;
		h.land_gear = 8 + 6;
		hostile.push_back({ "land gear above the model's", h });
		for (const auto &[what, codes] : hostile) {
			VehicleState target;
			target.wheel_count = 4;
			target.body.com_position = { 1.0f, 2.0f, 3.0f };
			const VehicleState before = target;
			const core::Status s = decode_vehicle_ghost(codes, kDefaultVehicleGhost, scale, target);
			CHECK_MESSAGE(!s.ok(), what);
			CHECK_MESSAGE(target == before, what);
		}
	}

	TEST_CASE("sim.vehicle: smallest-three: round trip, renormalised, a radicand below -1e-3 refused") {
		std::mt19937 rng(3);
		std::normal_distribution<float> n(0.0f, 1.0f);
		for (int i = 0; i < 2000; ++i) {
			std::array<float, 4> q{ n(rng), n(rng), n(rng), n(rng) };
			const float l = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
			for (float &c : q) {
				c /= l;
			}
			uint8_t largest = 0;
			uint16_t codes[3];
			encode_quat_smallest_three(q, 11, largest, codes);
			core::Result<std::array<float, 4>> back = decode_quat_smallest_three(largest, codes, 11);
			REQUIRE(back.ok());
			const std::array<float, 4> &b = *back;
			CHECK(std::fabs(b[0] * b[0] + b[1] * b[1] + b[2] * b[2] + b[3] * b[3] - 1.0f) < 1e-5f);
			CHECK(std::fabs(q[0] * b[0] + q[1] * b[1] + q[2] * b[2] + q[3] * b[3]) > 0.999998f);
		}
		const uint16_t big[3] = { 2047, 2047, 0 };
		CHECK(!decode_quat_smallest_three(0, big, 11).ok());
		const uint16_t over[3] = { 4096, 0, 0 };
		CHECK(!decode_quat_smallest_three(0, over, 11).ok());
		const uint16_t mid[3] = { 1024, 1024, 1024 };
		CHECK(!decode_quat_smallest_three(5, mid, 11).ok());
		CHECK(!decode_quat_smallest_three(0, mid, 17).ok());
	}

	TEST_CASE("sim.vehicle: vehicle_state_hash covers the restorable fields only; first difference names the field") {
		VehicleState a;
		a.wheel_count = 4;
		a.wheels[1].lambda_lateral = 2.0f;
		const uint64_t h = vehicle_state_hash(a);
		VehicleState b = a;
		b.body.origin = { 9.0f, 9.0f, 9.0f };
		b.wheels[0].steer_angle = 0.3f;
		b.wheels[0].in_contact = 1;
		b.tick = 77;
		b.wheels[5].angle = 1.0f;
		CHECK(vehicle_state_hash(b) == h);
		CHECK(vehicle_state_first_difference(a, b).empty());
		b = a;
		b.wheels[2].lambda_lateral = -0.0f;
		CHECK(vehicle_state_hash(b) != h);
		CHECK(vehicle_state_first_difference(a, b) == "wheels[2].lambda_lateral");
		b = a;
		b.body.sleep_test_timer = 0.25f;
		CHECK(vehicle_state_first_difference(a, b) == "body.sleep_test_timer");
		b = a;
		b.controller.gear = 2;
		CHECK(vehicle_state_first_difference(a, b) == "controller.gear");
		b = a;
		b.driver.reversing = 1;
		CHECK(vehicle_state_first_difference(a, b) == "driver.reversing");
		b = a;
		b.current_step = 5;
		CHECK(vehicle_state_first_difference(a, b) == "current_step");
		b = a;
		b.wheel_count = 3;
		CHECK(vehicle_state_first_difference(a, b) == "wheel_count");
	}

	TEST_CASE("sim.vehicle: command log round trip; hostile logs refused with the line") {
		VehicleCommandLog log;
		for (Tick t = 1; t <= 300; ++t) {
			VehicleCommand c = command(int(t % 255) - 127, int(t % 256), 127 - int(t % 255), uint8_t(t % 8));
			c.tick = t;
			log.commands.push_back(c);
		}
		core::Result<VehicleCommandLog> back = parse_vehicle_command_log(format_vehicle_command_log(log));
		REQUIRE(back.ok());
		REQUIRE(back->commands.size() == log.commands.size());
		CHECK(back->commands == log.commands);
		const char *bad[] = { "", "OBF3VLOG 2\n1 0 0 0 0\n", "OBF3VLOG 1\n1 128 0 0 0\n", "OBF3VLOG 1\n1 0 256 0 0\n", "OBF3VLOG 1\n1 0 0 -128 0\n",
			"OBF3VLOG 1\n1 0 0 0 16\n", "OBF3VLOG 1\n1 0 0 0 0\n3 0 0 0 0\n", "OBF3VLOG 1\n1 0 0 0\n", "OBF3VLOG 1\n1 0 0 0 0 0\n", "OBF3VLOG 1\nx 0 0 0 0\n" };
		for (const char *b : bad) {
			CHECK_MESSAGE(!parse_vehicle_command_log(b).ok(), b);
		}
		CHECK(!parse_vehicle_command_log("OBF3VLOG 1\n" + std::string(200, '1') + "\n").ok());
		CHECK(!parse_vehicle_command_log(format_vehicle_command_log(log), 10).ok());
		CHECK(parse_vehicle_command_log("OBF3VLOG 1\n# a comment\n5 1 2 3 1\n").ok());
	}

	TEST_CASE("sim.vehicle: build_vehicle_model on the Humvee fixture gives the s2.md 5.2 / 5.3 numbers; out-of-bounds input fails") {
		const std::shared_ptr<const VehicleModel> m = fixture_model();
		CHECK(m->mass == 1500.0f);
		CHECK(m->gravity_factor == 1.85f);
		CHECK(m->wheel_count == 4);
		CHECK(m->chassis.size() == 5);
		const VehicleWheelModel &fl = m->wheels[0];
		CHECK(fl.attachment[1] == doctest::Approx(0.48876f + 0.4f - 0.211213f).epsilon(1e-5));
		CHECK(fl.rest_compression == doctest::Approx(0.211213f).epsilon(1e-5));
		CHECK(fl.suspension_max == 0.4f);
		CHECK(fl.suspension_min == doctest::Approx(0.04f));
		CHECK(fl.spring_constant == doctest::Approx(18412.5f).epsilon(1e-5));
		CHECK(fl.spring_damping == doctest::Approx(0.06f));
		CHECK(fl.steers == 1);
		CHECK(m->wheels[2].steers == 0);
		CHECK(fl.mass == 12.0f);
		CHECK(m->wheels[2].mass == 15.0f);
		CHECK(fl.side == 0);
		CHECK(m->wheels[1].side == 1);
		CHECK(fl.axle == 0);
		CHECK(m->wheels[3].axle == 1);
		CHECK(m->wheels[0].driven == 1);
		CHECK(m->wheels[3].driven == 1);
		CHECK(m->wheels[0].diff_gear_ratio == doctest::Approx(3.8f));
		CHECK(m->land.curve_points == 7);
		CHECK(m->land.torque_points[1] == 450.0f);
		CHECK(m->land.rpm_points[6] == 4500.0f);
		CHECK(m->land.engine.rpm_max == 5000.0f);
		CHECK(m->land.forward_gears == 5);
		CHECK(m->land.reverse_gears == 2);
		CHECK(m->land.forward_speed_count == 5);
		CHECK(m->land.forward_speeds[0] == 250.0f);
		CHECK(m->land.clutch_speed_factor == 10.0f);
		CHECK(m->land.yaw.inertia_in == 0.23f);
		CHECK(m->land.yaw.inertia_min_ratio == 0.1f);
		CHECK(land_gear_ratio(m->land, -1) == -3.0f);
		CHECK(land_gear_ratio(m->land, 0) == 0.0f);
		CHECK(!m->wind_resistance);
		CHECK(m->wind.air_drag_area == 9.0f);
		CHECK(vehicle_steer_sensitivity(*m, 0.0f) == doctest::Approx(-0.25f));
		CHECK(vehicle_steer_sensitivity(*m, 40.0f / 3.6f) == doctest::Approx(-0.141667f).epsilon(1e-4));

		CHECK(fixture_model()->model_digest == m->model_digest);
		VehicleTuning t;
		t.lateral_grip = 1.1f;
		CHECK(fixture_model(t)->model_digest != m->model_digest);

		const std::vector<std::vector<Vec3>> pieces = humvee_pieces();
		std::vector<ChassisPieceSource> sources;
		for (const auto &p : pieces) {
			sources.push_back({ std::span<const Vec3>(p), 0.03f });
		}
		{
			gp::VehicleDriveDef d = humvee_def();
			d.wheels.clear();
			CHECK(!build_vehicle_model(d, sources, {}).ok());
		}
		{
			gp::VehicleDriveDef d = humvee_def();
			while (d.wheels.size() < 9) {
				d.wheels.push_back(d.wheels[0]);
			}
			CHECK(!build_vehicle_model(d, sources, {}).ok());
		}
		{
			gp::VehicleDriveDef d = humvee_def();
			d.chassis.body_mass = std::nanf("");
			d.rigid_bodies.clear();
			CHECK(!build_vehicle_model(d, sources, {}).ok());
		}
		{
			gp::VehicleDriveDef d = humvee_def();
			d.wheel_configs[0].radius = 0.0f;
			CHECK(!build_vehicle_model(d, sources, {}).ok());
		}
		{
			gp::VehicleDriveDef d = humvee_def();
			d.engines.clear();
			CHECK(!build_vehicle_model(d, sources, {}).ok());
		}
		{
			std::vector<ChassisPieceSource> many(kMaxChassisPieces + 1, sources[0]);
			CHECK(!build_vehicle_model(humvee_def(), many, {}).ok());
			std::vector<Vec3> bad = pieces[0];
			bad[3][1] = std::nanf("");
			std::vector<ChassisPieceSource> nan_piece{ { std::span<const Vec3>(bad), 0.03f } };
			CHECK(!build_vehicle_model(humvee_def(), nan_piece, {}).ok());
			CHECK(!build_vehicle_model(humvee_def(), {}, {}).ok());
		}
	}

	TEST_CASE("sim.vehicle: static BodyIDs equal CollisionWorld's and between worlds; the Jolt streams are the s2.md 6.4 sizes") {
		const std::shared_ptr<const StaticWorldShapes> shapes = ground_shapes();
		core::Result<std::unique_ptr<CollisionWorld>> cw = CollisionWorld::create(shapes);
		REQUIRE(cw.ok());
		const std::shared_ptr<const VehicleModel> m = fixture_model();
		const VehiclePlacement at[2] = { placed(0, 0, 0), placed(10, 0, 0) };
		std::unique_ptr<VehicleWorld> a = world_with(shapes, m, at);
		std::unique_ptr<VehicleWorld> b = world_with(shapes, m, at);
		const std::vector<JPH::BodyID> &reference = (*cw)->impl().bodies;
		REQUIRE(a->static_body_count() == reference.size());
		REQUIRE(b->static_body_count() == reference.size());
		size_t differ = 0;
		for (size_t i = 0; i < reference.size(); ++i) {
			differ += a->static_body_id(i) == reference[i].GetIndexAndSequenceNumber() && b->static_body_id(i) == reference[i].GetIndexAndSequenceNumber() ? 0 : 1;
		}
		CHECK(differ == 0);
		CHECK(a->vehicle_body_id(1) == uint32_t(reference.size() + 1));
		CHECK(a->state_hash() == b->state_hash());
		CHECK(body_bytes(*a, 0).size() == kJoltBodyStreamBytes);
		CHECK(constraint_bytes(*a, 0).size() == jolt_vehicle_constraint_stream_bytes(4));
		std::printf("static bodies %zu (= CollisionWorld's), vehicle bodies %u and %u, body stream %zu B, constraint stream %zu B\n", reference.size(),
				a->vehicle_body_id(0), a->vehicle_body_id(1), body_bytes(*a, 0).size(), constraint_bytes(*a, 0).size());
	}

	TEST_CASE("sim.vehicle: restore_vehicle_state of a world's own state (kAll, kGhost) is a bit-exact no-op: awake, mid-air and asleep") {
		const std::shared_ptr<const StaticWorldShapes> shapes = ground_shapes();
		const std::shared_ptr<const VehicleModel> m = fixture_model();
		const std::array<VehicleCourse, kVehicleCourseKindCount> courses = synthetic_vehicle_courses();

		VehicleCourse bumps = courses[size_t(VehicleCourseKind::Bumps)];
		bumps.kind = VehicleCourseKind::Straight;
		std::unique_ptr<VehicleWorld> w = world_at(shapes, m, bumps.start);
		settle(*w);
		VehicleScriptMemory memory;
		std::vector<std::pair<const char *, VehicleWorldSnapshot>> cases;
		bool airborne = false;
		for (Tick t = 1; t <= 2400 && !airborne; ++t) {
			step1(*w, drive_vehicle_course(bumps, *m, w->state(0), t, memory));
			if (t == 200) {
				cases.push_back({ "awake", {} });
				w->save(cases.back().second);
			}
			if (t > 200 && w->contacts(0).wheels_in_contact == 0) {
				airborne = true;
				cases.push_back({ "mid-air", {} });
				w->save(cases.back().second);
			}
		}
		CHECK(airborne);
		{
			std::unique_ptr<VehicleWorld> s = world_at(shapes, m, courses[0].start);
			settle(*s);
			for (int i = 0; i < 60; ++i) {
				step1(*s, kSettleCommand);
			}
			s->impl().system->GetBodyInterface().DeactivateBody(s->impl().vehicles[0].body);
			CHECK(s->state(0).body.active == 0);
			cases.push_back({ "asleep", {} });
			s->save(cases.back().second);
		}
		for (const auto &[name, snapshot] : cases) {
			for (const uint32_t groups : { vehicle_restore::kAll, vehicle_restore::kGhost }) {
				std::unique_ptr<VehicleWorld> x = world_at(shapes, m, bumps.start);
				std::unique_ptr<VehicleWorld> twin = world_at(shapes, m, bumps.start);
				REQUIRE(x->restore(snapshot).ok());
				REQUIRE(twin->restore(snapshot).ok());
				const uint64_t before = x->state_hash();
				const core::Status s = x->restore_vehicle_state(0, x->state(0), groups, ContactCachePolicy::Keep);
				REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
				CHECK_MESSAGE(x->state_hash() == before, name);
				size_t mismatches = 0;
				VehicleScriptMemory mx;
				for (Tick t = 1; t <= 600; ++t) {
					const VehicleCommand c = std::string(name) == "asleep" ? (t < 300 ? VehicleCommand{} : command(127, 0, 0)) : drive_vehicle_course(bumps, *m, x->state(0), t, mx);
					step1(*x, c);
					step1(*twin, c);
					mismatches += x->state_hash() == twin->state_hash() ? 0 : 1;
				}
				CHECK_MESSAGE(mismatches == 0, name << " groups " << groups);
			}
		}
	}

	TEST_CASE("sim.vehicle: kAll from another world's state(slot) makes the vehicle's Jolt bytes equal (only the contact cache may differ)") {
		const std::shared_ptr<const StaticWorldShapes> shapes = ground_shapes();
		const std::shared_ptr<const VehicleModel> m = fixture_model();
		const VehicleCourse straight = synthetic_vehicle_courses()[0];
		std::unique_ptr<VehicleWorld> a = world_at(shapes, m, straight.start);
		settle(*a);
		VehicleWorldSnapshot early;
		a->save(early);
		VehicleScriptMemory memory;
		for (Tick t = 1; t <= 300; ++t) {
			step1(*a, drive_vehicle_course(straight, *m, a->state(0), t, memory));
		}
		std::unique_ptr<VehicleWorld> b = world_at(shapes, m, straight.start);
		REQUIRE(b->restore(early).ok());
		const core::Status s = b->restore_vehicle_state(0, a->state(0), vehicle_restore::kAll, ContactCachePolicy::Keep);
		REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
		CHECK(vehicle_state_hash(b->state(0)) == vehicle_state_hash(a->state(0)));
		CHECK(body_bytes(*b, 0) == body_bytes(*a, 0));
		CHECK(constraint_bytes(*b, 0) == constraint_bytes(*a, 0));
	}

	TEST_CASE("sim.vehicle: the wake rule: a sleeping vehicle wakes on any non-zero command and stays asleep under the all-zero command") {
		const std::shared_ptr<const StaticWorldShapes> shapes = ground_shapes();
		const std::shared_ptr<const VehicleModel> m = fixture_model();
		const VehicleCommand wakers[] = { command(127, 0, 0), command(0, 255, 0), command(0, 0, 60), command(0, 0, 0, vehicle_buttons::kHandbrake) };
		for (size_t i = 0; i < 4; ++i) {
			std::unique_ptr<VehicleWorld> w = world_at(shapes, m, placed(0, 0, 0));
			settle(*w);
			w->impl().system->GetBodyInterface().DeactivateBody(w->impl().vehicles[0].body);
			REQUIRE(w->state(0).body.active == 0);
			for (int t = 0; t < 30; ++t) {
				step1(*w, VehicleCommand{});
			}
			CHECK_MESSAGE(w->state(0).body.active == 0, "the all-zero command keeps it asleep");
			step1(*w, wakers[i]);
			CHECK_MESSAGE(w->state(0).body.active == 1, "waker " << i);
		}

		std::unique_ptr<VehicleWorld> w = world_at(shapes, m, placed(0, 0, 0));
		settle(*w);
		w->impl().system->GetBodyInterface().DeactivateBody(w->impl().vehicles[0].body);
		const Vec3 start = w->state(0).body.com_position;
		for (int t = 0; t < 180; ++t) {
			step1(*w, command(127, 0, 0));
		}
		const Vec3 end = w->state(0).body.com_position;
		CHECK(end[2] - start[2] > 5.0f);
	}

	TEST_CASE("sim.vehicle: a vehicle meeting an object's triangles or a box reports the contact with its mass and "
			  "speed, passes what the gate passes and what is dropped, and is stopped by the rest") {
		const auto lane = [](uint32_t p_object) {
			std::vector<StaticTriangle> tris;
			StaticTriangle a;
			a.v = { Vec3{ -400.0f, 0.0f, -400.0f }, Vec3{ -400.0f, 0.0f, 400.0f }, Vec3{ 400.0f, 0.0f, -400.0f } };
			StaticTriangle b;
			b.v = { Vec3{ 400.0f, 0.0f, -400.0f }, Vec3{ -400.0f, 0.0f, 400.0f }, Vec3{ 400.0f, 0.0f, 400.0f } };
			tris.push_back(a);
			tris.push_back(b);
			StaticTriangle c;
			c.v = { Vec3{ -3.0f, 0.0f, 20.0f }, Vec3{ -3.0f, 3.0f, 20.0f }, Vec3{ 3.0f, 0.0f, 20.0f } };
			c.object = p_object;
			StaticTriangle d;
			d.v = { Vec3{ 3.0f, 0.0f, 20.0f }, Vec3{ -3.0f, 3.0f, 20.0f }, Vec3{ 3.0f, 3.0f, 20.0f } };
			d.object = p_object;
			tris.push_back(c);
			tris.push_back(d);
			core::Result<std::shared_ptr<const StaticWorldShapes>> made = build_static_world(tris);
			REQUIRE(made.ok());
			return *made;
		};
		const std::shared_ptr<const VehicleModel> m = fixture_model();
		const std::shared_ptr<const StaticWorldShapes> shapes = lane(9);
		const auto drive = [&](VehicleWorld &r_w, std::vector<VehicleObjectContact> &r_seen,
								   StaticDrops *r_drops = nullptr) {
			settle(r_w);
			for (int t = 0; t < 900 && r_w.state(0).body.origin[2] < 26.0f; ++t) {
				step1(r_w, command(127, 0, 0));
				for (const VehicleObjectContact &c : r_w.object_contacts()) {
					r_seen.push_back(c);
					if (c.passed && r_drops != nullptr) {
						r_drops->drop(c.object);
					}
				}
			}
			return r_w.state(0).body.origin[2];
		};
		VehicleWorldOptions o;
		o.max_vehicles = 1;
		o.max_boxes = 2;
		o.tuning = m->tuning;

		core::Result<std::unique_ptr<VehicleWorld>> wall = VehicleWorld::create(shapes, o);
		REQUIRE(wall.ok());
		REQUIRE((*wall)->add_vehicle(0, m, placed(0, 0, 0)).ok());
		std::vector<VehicleObjectContact> stopped;
		CHECK(drive(**wall, stopped) < 20.0f);
		REQUIRE(!stopped.empty());
		CHECK(stopped[0].object == 9);
		CHECK(stopped[0].box == kNoVehicleBox);
		CHECK(!stopped[0].passed);
		CHECK(stopped[0].mass == doctest::Approx(m->mass).epsilon(0.01));
		CHECK(stopped[0].velocity[2] > 1.0f);
		CHECK(stopped[0].point[2] == doctest::Approx(20.0f).epsilon(0.02));

		core::Result<std::unique_ptr<VehicleWorld>> gated = VehicleWorld::create(shapes, o);
		REQUIRE(gated.ok());
		REQUIRE((*gated)->add_vehicle(0, m, placed(0, 0, 0)).ok());
		(*gated)->set_contact_gate([](const VehicleObjectContact &p_c) { return p_c.object == 9; });
		auto broken = std::make_shared<StaticDrops>();
		(*gated)->set_drops(broken);
		std::vector<VehicleObjectContact> passed;
		CHECK(drive(**gated, passed, broken.get()) > 25.0f);
		REQUIRE(!passed.empty());
		CHECK(passed[0].passed);
		CHECK(passed[0].object == 9);

		core::Result<std::unique_ptr<VehicleWorld>> dropped = VehicleWorld::create(shapes, o);
		REQUIRE(dropped.ok());
		REQUIRE((*dropped)->add_vehicle(0, m, placed(0, 0, 0)).ok());
		auto drops = std::make_shared<StaticDrops>();
		drops->drop(9);
		(*dropped)->set_drops(drops);
		std::vector<VehicleObjectContact> none;
		CHECK(drive(**dropped, none) > 25.0f);
		CHECK(none.empty());

		core::Result<std::unique_ptr<VehicleWorld>> boxed = VehicleWorld::create(lane(kNoStaticObject), o);
		REQUIRE(boxed.ok());
		REQUIRE((*boxed)->add_vehicle(0, m, placed(0, 0, 0)).ok());
		REQUIRE((*boxed)->add_box(77, core::Transform{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 }, { 0.0f, 1.0f, 12.0f } },
								Vec3{ 0.3f, 1.0f, 0.3f })
						.ok());
		CHECK(!(*boxed)->add_box(77, core::Transform{}, Vec3{ 1.0f, 1.0f, 1.0f }).ok());
		CHECK((*boxed)->has_box(77));
		std::vector<VehicleObjectContact> boxes;
		CHECK(drive(**boxed, boxes) < 12.0f);
		REQUIRE(!boxes.empty());
		CHECK(boxes[0].box == 77);
		CHECK(boxes[0].object == kNoStaticObject);
		(*boxed)->remove_box(77);
		CHECK(!(*boxed)->has_box(77));
		std::vector<VehicleObjectContact> after;
		CHECK(drive(**boxed, after) < 20.0f);
		for (const VehicleObjectContact &c : after) {
			CHECK(c.box == kNoVehicleBox);
		}
	}

	TEST_CASE("sim.vehicle: steering sign: a positive steer at speed turns the heading towards -X (negative yaw rate about +Y)") {
		const std::shared_ptr<const StaticWorldShapes> shapes = ground_shapes(false);
		const std::shared_ptr<const VehicleModel> m = fixture_model();
		std::unique_ptr<VehicleWorld> w = world_at(shapes, m, placed(0, 0, -300));
		settle(*w);
		for (int t = 0; t < 180; ++t) {
			step1(*w, command(127, 0, 0));
		}
		float yaw_rate = 0.0f;
		for (int t = 0; t < 60; ++t) {
			step1(*w, command(60, 0, 127));
			yaw_rate = w->state(0).body.angular_velocity[1];
		}
		const VehicleState s = w->state(0);
		std::printf("steering sign: steer +127 at %.1f km/h -> yaw rate %.3f rad/s, x %.2f m\n", double(std::sqrt(s.body.linear_velocity[0] * s.body.linear_velocity[0] +
				s.body.linear_velocity[2] * s.body.linear_velocity[2]) * 3.6f), double(yaw_rate), double(s.body.origin[0]));
		CHECK(yaw_rate < -0.05f);
		CHECK(s.body.origin[0] < -0.5f);
	}

	TEST_CASE(
			"sim.vehicle: the BF3 drive in the world: upshifts at ForwardGearSpeeds, the engine rpm follows the driven "
			"wheels, the back pedal brakes, turns through neutral into reverse 1 and backs up; BrakeFactor; the idle "
			"hold") {
		const std::shared_ptr<const StaticWorldShapes> shapes = ground_shapes(false);
		const std::shared_ptr<const VehicleModel> m = shifting_jeep_model(50.0f);
		const LandDriveModel &land = m->land;
		const vehicles::GearboxRule rule = land_gearbox_rule(land);
		REQUIRE(land.forward_speed_count == 5);
		std::unique_ptr<VehicleWorld> w = world_at(shapes, m, placed(0, 0, -300));
		settle(*w);
		const auto speed_of = [](const VehicleState &p_s) {
			const Vec3 &v = p_s.body.linear_velocity;
			return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
		};
		const auto forward_of = [](const VehicleState &p_s) {
			const std::array<float, 4> &q = p_s.body.rotation;
			return Vec3{ 2.0f * (q[0] * q[2] + q[3] * q[1]), 2.0f * (q[1] * q[2] - q[3] * q[0]),
				1.0f - 2.0f * (q[0] * q[0] + q[1] * q[1]) };
		};
		const auto forward_speed_of = [&](const VehicleState &p_s) {
			const Vec3 f = forward_of(p_s);
			const Vec3 &v = p_s.body.linear_velocity;
			return v[0] * f[0] + v[1] * f[1] + v[2] * f[2];
		};
		const auto expected_rpm = [&](const VehicleState &p_before, const VehicleState &p_after) {
			const VehicleDriverState &d = p_after.driver;
			const float ratio = land_gear_ratio(land, d.gearbox.gear);
			float sum = 0.0f;
			uint32_t driven = 0;
			bool grounded = false;
			for (size_t i = 0; i < m->wheel_count; ++i) {
				if (m->wheels[i].driven == 0) {
					continue;
				}
				sum += vehicles::wheel_rpm(std::span<const float>(&p_after.wheels[i].angular_velocity, 1), ratio,
						m->wheels[i].diff_gear_ratio, land.transmission_efficiency);
				grounded |= p_after.wheels[i].in_contact != 0;
				++driven;
			}
			const float wheel_rpm = driven > 0 ? sum / float(driven) : 0.0f;
			const float target = vehicles::engine_rpm_target(land.engine, d.gearbox.gear != 0,
					vehicles::gearbox_clutch_pressed(rule, d.gearbox), d.gearbox.clutch, d.throttle_filter, wheel_rpm);
			const float load = grounded ? vehicles::engine_load(wheel_rpm, p_before.driver.engine_rpm,
												  forward_of(p_after)[1], forward_speed_of(p_after))
										: 0.0f;
			return vehicles::engine_rpm_step(land.engine, p_before.driver.engine_rpm,
					vehicles::engine_rpm_desired(target, load, 0.0f), 0.0f, kTickSeconds);
		};
		VehicleCommand drive = command(127, 0, 0);
		drive.flags = vehicle_flags::kDriven;
		VehicleState before = w->state(0);
		CHECK(before.driver.gearbox.gear <= 1);
		std::vector<std::pair<int32_t, float>> shifts;
		float worst_rpm = 0.0f;
		uint32_t t = 0;
		for (; t < 600 && before.driver.gearbox.gear < 4; ++t) {
			step1(*w, drive);
			const VehicleState after = w->state(0);
			const int32_t from = before.driver.gearbox.gear, to = after.driver.gearbox.gear;
			CHECK(to >= from);
			CHECK(to <= from + 1);
			if (to > from && from >= 1) {
				const float limit = land.forward_speeds[size_t(from - 1)] / 3.6f;
				shifts.emplace_back(to, speed_of(before));
				CHECK_MESSAGE(speed_of(before) > limit, "gear " << from << " -> " << to);
			}
			if (to == from && to >= 1 && to <= land.forward_speed_count) {
				CHECK_MESSAGE(speed_of(before) <= land.forward_speeds[size_t(to - 1)] / 3.6f, "gear " << to << " held");
			}
			const float want = expected_rpm(before, after);
			worst_rpm = std::max(worst_rpm, std::fabs(after.driver.engine_rpm - want));
			CHECK(after.driver.engine_rpm == doctest::Approx(want).epsilon(1e-4));
			before = after;
		}
		for (const auto &[g, v] : shifts) {
			std::printf("drive: into gear %d at %.2f km/h\n", int(g), double(3.6f * v));
		}
		std::printf("drive: gear %d after %.2f s at %.1f km/h, rpm %.0f, worst rpm difference from the rule %.4f\n",
				int(before.driver.gearbox.gear), double(float(t) / 60.0f), double(3.6f * speed_of(before)),
				double(before.driver.engine_rpm), double(worst_rpm));
		REQUIRE(before.driver.gearbox.gear == 4);
		CHECK(shifts.size() == 3);

		VehicleCommand back = command(-127, 0, 0);
		back.flags = vehicle_flags::kDriven;
		std::vector<int32_t> gears{ before.driver.gearbox.gear };
		bool reversed = false;
		float slowest = forward_speed_of(before);
		float first_tick_gain = 0.0f;
		for (t = 0; t < 900 && forward_speed_of(before) > -2.0f; ++t) {
			step1(*w, back);
			const VehicleState after = w->state(0);
			const int32_t g = after.driver.gearbox.gear;
			if (g != gears.back()) {
				gears.push_back(g);
				CHECK(g == gears[gears.size() - 2] - 1);
			}
			if (g > 0) {
				if (t == 0) {
					first_tick_gain = forward_speed_of(after) - forward_speed_of(before);
				} else {
					CHECK(forward_speed_of(after) <= forward_speed_of(before) + 0.01f);
				}
				CHECK(after.driver.reversing == 0);
			}
			if (g == 0 && after.driver.gearbox.reverse_direction == 0) {
				CHECK(speed_of(before) < land.opposite_dir_gear_change_max_speed / 3.6f);
			}
			if (g < 0) {
				reversed = true;
				CHECK(after.driver.reversing == 1);
			}
			slowest = std::min(slowest, forward_speed_of(after));
			before = after;
		}
		std::string sequence;
		for (const int32_t g : gears) {
			sequence += std::to_string(g) + " ";
		}
		std::printf(
				"drive: the back pedal took gears %sand the jeep to %.2f m/s along its heading in %.2f s; its first "
				"tick, whose tyre forces come from the slips sampled before the brakes act, changed the speed by "
				"%+.3f m/s\n",
				sequence.c_str(), double(forward_speed_of(before)), double(float(t) / 60.0f), double(first_tick_gain));
		CHECK(reversed);
		CHECK(gears.back() == -1);
		CHECK(std::find(gears.begin(), gears.end(), 0) != gears.end());
		CHECK(forward_speed_of(before) <= -2.0f);

		const auto braked_rear_spin = [&](float p_factor) {
			std::unique_ptr<VehicleWorld> b = world_at(shapes, shifting_jeep_model(p_factor), placed(0, 40, -300));
			for (int k = 0; k < 30; ++k) {
				step1(*b, drive);
			}
			VehicleCommand brake = command(0, 8, 0);
			brake.flags = vehicle_flags::kDriven;
			step1(*b, brake);
			const VehicleState s = b->state(0);
			return std::fabs(s.wheels[2].angular_velocity) + std::fabs(s.wheels[3].angular_velocity);
		};
		const float with_factor = braked_rear_spin(50.0f), without = braked_rear_spin(0.0f);
		std::printf("drive: airborne rear wheel spin one tick after brake 8/255: %.2f rad/s with BrakeFactor 50, %.2f "
					"with 0\n",
				double(with_factor), double(without));
		CHECK(with_factor == 0.0f);
		CHECK(without > 1.0f);

		const auto coasted = [&](uint8_t p_flags) {
			std::unique_ptr<VehicleWorld> c = world_at(shapes, m, placed(0, 0, -300));
			settle(*c);
			for (int k = 0; k < 120; ++k) {
				step1(*c, drive);
			}
			const float at_release = speed_of(c->state(0));
			VehicleCommand idle = command(0, 0, 0);
			idle.flags = p_flags;
			for (int k = 0; k < 60; ++k) {
				step1(*c, idle);
			}
			return speed_of(c->state(0)) / at_release;
		};
		const float driven_kept = coasted(vehicle_flags::kDriven), empty_kept = coasted(0);
		std::printf(
				"drive: 1 s after the pedals are released a driven jeep keeps %.2f of its speed, an empty one %.2f\n",
				double(driven_kept), double(empty_kept));
		CHECK(driven_kept > 0.8f);
		CHECK(empty_kept < 0.5f);
	}

	TEST_CASE("sim.vehicle: hostile VehicleStates are refused before any write; restore() refuses a foreign or broken snapshot") {
		const std::shared_ptr<const StaticWorldShapes> shapes = ground_shapes();
		const std::shared_ptr<const VehicleModel> m = fixture_model();
		std::unique_ptr<VehicleWorld> w = world_at(shapes, m, placed(0, 0, 0));
		settle(*w);
		const uint64_t before = w->state_hash();
		const VehicleState good = w->state(0);
		std::vector<std::pair<const char *, std::pair<VehicleState, uint32_t>>> bad;
		VehicleState s = good;
		s.body.com_position[1] = std::nanf("");
		bad.push_back({ "NaN position", { s, vehicle_restore::kBody } });
		s = good;
		s.body.rotation = { 0.0f, 0.0f, 0.0f, 0.9f };
		bad.push_back({ "non-unit rotation", { s, vehicle_restore::kGhost } });
		s = good;
		s.body.linear_velocity[0] = std::numeric_limits<float>::infinity();
		bad.push_back({ "infinite velocity", { s, vehicle_restore::kAll } });
		s = good;
		s.controller.gear = 6;
		bad.push_back({ "gear 6", { s, vehicle_restore::kController } });
		s = good;
		s.wheels[1].contact_body = 123456;
		bad.push_back({ "foreign contact body", { s, vehicle_restore::kWheelContacts } });
		s = good;
		s.wheels[3].lambda_lateral = std::nanf("");
		bad.push_back({ "NaN lambda", { s, vehicle_restore::kLambdas } });
		s = good;
		s.wheel_count = 3;
		bad.push_back({ "wheel count", { s, vehicle_restore::kAll } });
		s = good;
		s.driver.steer_filter = std::nanf("");
		bad.push_back({ "NaN driver", { s, vehicle_restore::kDriver } });
		s = good;
		s.driver.gearbox.gear = 6;
		bad.push_back({ "land gear 6", { s, vehicle_restore::kDriver } });
		s = good;
		s.driver.engine_rpm = 9000.0f;
		bad.push_back({ "land rpm above RpmMax", { s, vehicle_restore::kDriver } });
		for (const auto &[what, state_groups] : bad) {
			const core::Status r = w->restore_vehicle_state(0, state_groups.first, state_groups.second, ContactCachePolicy::Keep);
			CHECK_MESSAGE(!r.ok(), what);
			CHECK_MESSAGE(w->state_hash() == before, what);
		}
		CHECK(!w->restore_vehicle_state(1, good, vehicle_restore::kAll, ContactCachePolicy::Keep).ok());

		s = good;
		s.wheels[0].lambda_lateral = std::nanf("");
		CHECK(w->restore_vehicle_state(0, s, vehicle_restore::kGhost, ContactCachePolicy::Keep).ok());
		CHECK(w->state_hash() == before);

		const VehiclePlacement two[2] = { placed(0, 0, 0), placed(10, 0, 0) };
		std::unique_ptr<VehicleWorld> other = world_with(shapes, m, two);
		VehicleWorldSnapshot foreign;
		other->save(foreign);
		CHECK(!w->restore(foreign).ok());
		CHECK(w->state_hash() == before);
		VehicleWorldSnapshot own;
		w->save(own);
		VehicleWorldSnapshot cut = own;
		cut.jolt.resize(cut.jolt.size() - 5);
		CHECK(!w->restore(cut).ok());
		CHECK(w->state_hash() == before);
		VehicleWorldSnapshot padded = own;
		padded.jolt.push_back(0);
		CHECK(!w->restore(padded).ok());
		CHECK(w->state_hash() == before);
		CHECK(w->restore(own).ok());
		CHECK(w->state_hash() == before);
	}

	TEST_CASE("sim.vehicle: D, G1, G1r and G2x on the 7 synthetic courses, G2 reported (Full mode error exactly 0; slope_idle sleep reported)") {
		const std::shared_ptr<const StaticWorldShapes> shapes = ground_shapes();
		const std::shared_ptr<const VehicleModel> m = fixture_model();
		std::vector<VehicleCourseReport> reports;
		VehicleReplayOptions o;
		o.lanes = 0;
		if (kAsan) {

			o.modes = (1u << uint32_t(VehicleRestoreMode::OwnHistory)) | (1u << uint32_t(VehicleRestoreMode::ExactPod)) |
					(1u << uint32_t(VehicleRestoreMode::Full));
		}
		const auto start = std::chrono::steady_clock::now();

		const auto synthetic = synthetic_vehicle_courses();
		for (const VehicleCourse &c : synthetic) {
			VehicleScriptMemory memory;
			std::unique_ptr<VehicleWorld> w = world_at(shapes, m, c.start);
			const VehicleCommand first = drive_vehicle_course(c, *m, w->state(0), 1, memory);
			const bool driven = (first.flags & vehicle_flags::kDriven) != 0;
			CHECK_MESSAGE(driven == (c.kind != VehicleCourseKind::SlopeIdle), vehicle_course_name(c.kind));
		}
		std::vector<core::Result<VehicleCourseReport>> runs = core::parallel_map<core::Result<VehicleCourseReport>>(
				synthetic.size(), [&](size_t i) { return run_vehicle_course(shapes, m, synthetic[i], o); });
		for (size_t i = 0; i < synthetic.size(); ++i) {
			const VehicleCourse &c = synthetic[i];
			core::Result<VehicleCourseReport> &r = runs[i];
			REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
			std::printf("%s", format_vehicle_course_report(*r).c_str());
			for (const VehicleCorrectionReport &x : r->corrections) {
				if (x.mode == VehicleRestoreMode::Full) {
					CHECK_MESSAGE(x.all.max == 0.0f, vehicle_course_name(c.kind));
				}
			}
			check_pod_bases(*r);
			if (c.kind == VehicleCourseKind::SlopeIdle) {
				std::printf("slope_idle (synthetic 12 degrees): asleep %u of %u ticks (report only)\n", r->ticks_asleep, r->ticks);
			}
			reports.push_back(std::move(*r));
		}
		std::printf("synthetic courses: %.1f s (noisy)\n", seconds_since(start));
		std::string why;
		CHECK_MESSAGE(vehicle_gate_courses(reports, &why), why);
		CHECK_MESSAGE(vehicle_gate_drove(reports, &why), why);
		CHECK_MESSAGE(vehicle_gate_g1(reports, &why), why);

		why.clear();
		const bool g2 = vehicle_gate_g2(reports, &why);
		std::printf("G2 (report only, quantised ghost): %s%s%s\n", g2 ? "pass" : "over 2 cm", why.empty() ? "" : ": ", why.c_str());
		why.clear();
		CHECK_MESSAGE(vehicle_gate_g2x(reports, &why), "G2x: " << why);
	}

	TEST_CASE("sim.vehicle: G1m: three Humvees that touch and cross tile seams, bit-identical, G1 and G1r") {
		const std::shared_ptr<const StaticWorldShapes> shapes = ground_shapes();
		const std::shared_ptr<const VehicleModel> m = fixture_model();
		const std::array<VehicleCourse, 3> group = synthetic_vehicle_group();
		VehicleReplayOptions o;
		o.lanes = 0;
		core::Result<VehicleGroupReport> r = run_vehicle_group(shapes, m, group, o);
		REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
		std::printf("G1m %s", format_vehicle_group_report(*r).c_str());
		std::string why;
		CHECK_MESSAGE(vehicle_gate_g1m(*r, &why), why);
	}

	TEST_CASE("sim.vehicle: G1t: three Humvees over a terrain HeightFieldShape, its patch and a Havok ramp tile, bit-identical, G1 and G1r") {

		const float slope = std::tan(4.0f * 3.14159265f / 180.0f);
		const auto ground_y = [&](float x, float z) { return 30.0f + slope * x + 0.15f * std::sin(x / 5.0f) * std::cos(z / 7.0f); };
		std::vector<float> heights(65 * 65);
		std::vector<uint8_t> holes(65 * 65, 0);
		for (size_t z = 0; z < 65; ++z) {
			for (size_t x = 0; x < 65; ++x) {
				heights[x + z * 65] = ground_y(-64.0f + 2.0f * float(x), -64.0f + 2.0f * float(z));
			}
		}
		holes[32 + 40 * 65] = 1;
		StaticTerrainView view;
		view.width = 65;
		view.height = 65;
		view.origin_xz = { -64.0f, -64.0f };
		view.spacing = { 2.0f, 2.0f };
		view.heights = heights;
		view.holes = holes;
		std::vector<StaticTriangle> ramp;
		const float y64 = ground_y(64.0f, 0.0f);
		for (int i = 0; i < 16; ++i) {
			const float x0 = 64.0f + 2.0f * float(i), x1 = x0 + 2.0f;
			const float y0 = y64 + slope * (x0 - 64.0f), y1 = y64 + slope * (x1 - 64.0f);
			StaticTriangle a, b;
			a.v = { Vec3{ x0, y0, -40.0f }, Vec3{ x0, y0, 40.0f }, Vec3{ x1, y1, -40.0f } };
			b.v = { Vec3{ x1, y1, -40.0f }, Vec3{ x0, y0, 40.0f }, Vec3{ x1, y1, 40.0f } };
			ramp.push_back(a);
			ramp.push_back(b);
		}
		core::Result<std::shared_ptr<const StaticWorldShapes>> shapes = build_static_world_terrain(ramp, std::span<const StaticTerrainView>(&view, 1));
		REQUIRE_MESSAGE(shapes.ok(), (shapes.ok() ? std::string() : shapes.error().message));
		REQUIRE((*shapes)->terrain_count() == 1);
		REQUIRE((*shapes)->terrain(0).patch_triangles > 0);
		REQUIRE((*shapes)->tile_count() >= 1);
		const std::shared_ptr<const VehicleModel> m = fixture_model();
		const auto at = [&](float x, float z, bool along_x) {
			VehiclePlacement p;
			p.position = { x, ground_y(x, z) + 0.6f, z };
			if (along_x) {
				p.rotation = { 0.0f, 0.70710678f, 0.0f, 0.70710678f };
			}
			return p;
		};
		const float ram_lane_x = 6.5f;
		std::array<VehicleCourse, 3> group;

		group[0].kind = VehicleCourseKind::SlopeIdle;
		group[0].found = true;
		group[0].a = { ram_lane_x, ground_y(ram_lane_x, 13.0f), 13.0f };
		group[0].b = group[0].a;
		group[0].start = at(ram_lane_x, 13.0f, true);
		group[0].slope_degrees = 4.0f;

		group[1].kind = VehicleCourseKind::Collision;
		group[1].found = true;
		group[1].a = { ram_lane_x, ground_y(ram_lane_x, -15.0f), -15.0f };
		group[1].b = { ram_lane_x, ground_y(ram_lane_x, 11.8f), 11.8f };
		group[1].start = at(ram_lane_x, -15.0f, false);
		group[1].feature = 1.5f;

		group[2].kind = VehicleCourseKind::Slalom;
		group[2].found = true;
		group[2].a = { -50.0f, ground_y(-50.0f, 17.0f), 17.0f };
		group[2].b = { 90.0f, y64 + slope * 26.0f, 17.0f };
		group[2].start = at(-50.0f, 17.0f, true);
		VehicleReplayOptions o;
		o.lanes = 0;
		core::Result<VehicleGroupReport> r = run_vehicle_group(*shapes, m, group, o);
		REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
		std::printf("G1t %s", format_vehicle_group_report(*r).c_str());
		std::string why;
		CHECK_MESSAGE(vehicle_gate_g1m(*r, &why), why);
	}

	TEST_CASE("sim.vehicle: gate D wants wheel lift on bumps only from the crest's lift speed up, and a course's top "
			  "speed only from a vehicle whose drive balances its resistance above it") {
		VehicleCourseReport r;
		r.course.kind = VehicleCourseKind::Bumps;
		r.course.found = true;
		r.distance = 400.0f;
		r.max_speed_kmh = 60.0f;
		r.course.lift_speed_kmh = 0.0f;
		std::string why;
		CHECK_FALSE(vehicle_course_drove(r, &why));
		CHECK(why.find("wheel off") != std::string::npos);
		r.ticks_any_wheel_off = 30;
		CHECK(vehicle_course_drove(r, &why));
		r.ticks_any_wheel_off = 0;
		r.course.lift_speed_kmh = 59.9f;
		CHECK_FALSE(vehicle_course_drove(r));
		r.course.lift_speed_kmh = 79.6f;
		CHECK(vehicle_course_drove(r));

		VehicleCourseReport straight;
		straight.course.kind = VehicleCourseKind::Straight;
		straight.course.found = true;
		straight.distance = 400.0f;
		straight.max_speed_kmh = 54.8f;
		CHECK_FALSE(vehicle_course_drove(straight, &why));
		CHECK(why.find("top speed") != std::string::npos);
		straight.course.balance_speed_kmh = 60.0f;
		CHECK_FALSE(vehicle_course_drove(straight));
		straight.course.balance_speed_kmh = 55.5f;
		CHECK(vehicle_course_drove(straight));
		CHECK(std::isinf(land_balance_speed_kmh(*fixture_model())) == false);
	}

	TEST_CASE("sim.vehicle: two worlds stepped on two threads at once give the single-thread hashes") {
		const std::shared_ptr<const StaticWorldShapes> shapes = ground_shapes();
		const std::shared_ptr<const VehicleModel> m = fixture_model();
		const VehicleCourse slalom = synthetic_vehicle_courses()[size_t(VehicleCourseKind::Slalom)];
		const auto run = [&](std::vector<uint64_t> &r_hashes) {
			std::unique_ptr<VehicleWorld> w = world_at(shapes, m, slalom.start);
			for (uint32_t t = 0; t < kSettleTicks; ++t) {
				const VehicleSlot slot = 0;
				(void)w->step(std::span<const VehicleSlot>(&slot, 1), std::span<const VehicleCommand>(&kSettleCommand, 1));
			}
			VehicleScriptMemory memory;
			for (Tick t = 1; t <= 1200; ++t) {
				const VehicleCommand c = drive_vehicle_course(slalom, *m, w->state(0), t, memory);
				const VehicleSlot slot = 0;
				(void)w->step(std::span<const VehicleSlot>(&slot, 1), std::span<const VehicleCommand>(&c, 1));
				r_hashes.push_back(w->state_hash());
			}
		};
		std::vector<uint64_t> single, a, b;
		run(single);
		std::thread ta([&] { run(a); });
		std::thread tb([&] { run(b); });
		ta.join();
		tb.join();
		CHECK(a == single);
		CHECK(b == single);
	}

	TEST_CASE("sim.vehicle: handling numbers of the fixture model (report H, unverified placeholders)") {
		core::Result<VehicleHandling> h = measure_vehicle_handling(fixture_model());
		REQUIRE_MESSAGE(h.ok(), (h.ok() ? std::string() : h.error().message));
		print_handling("fixture", *h);
		CHECK(h->time_0_60_kmh > 0.0f);
		CHECK(h->brake_distance_60_m > 0.0f);
		CHECK(h->turning_circle_m > 0.0f);
	}
}

namespace {

constexpr const char *kHumvee = "vehicles/humveearmored/humveearmored";

struct Caspian {
	std::unique_ptr<core::InstallReader> reader;
	std::shared_ptr<core::Install> install;
	core::InstallSnapshot before;
	core::level::LevelCollision collision;
	std::shared_ptr<const StaticWorldShapes> shapes;
	std::unique_ptr<CollisionWorld> world;
	std::vector<core::level::VehicleSpawnerDef> spawners;
	std::shared_ptr<const VehicleModel> model;
	VehicleTuning tuning;
	double seconds_soup = 0, seconds_shapes = 0;
};

VehicleTuning shipped_vehicle_tuning() {
#ifdef OPENBF3_VEHICLE_TUNING_CFG
	core::Result<VehicleTuning> t = parse_vehicle_tuning(read_text(OPENBF3_VEHICLE_TUNING_CFG));
	REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
	return *t;
#else
	return {};
#endif
}

VehiclePlacement placement_of(const core::level::LevelTransform &p_t, float p_lift) {
	VehiclePlacement p;
	p.position = { p_t.trans[0], p_t.trans[1] + p_lift, p_t.trans[2] };
	const double h = std::atan2(double(p_t.forward[0]), double(p_t.forward[2]));
	p.rotation = { 0.0f, float(std::sin(h / 2)), 0.0f, float(std::cos(h / 2)) };
	return p;
}

Caspian *caspian() {
	static std::unique_ptr<Caspian> s_caspian;
	static bool s_tried = false;
	if (s_tried) {
		if (s_caspian == nullptr) {
			bf3::test::skip_install_case("no BF3 install (see the first sim-vehicle case)");
		}
		return s_caspian.get();
	}
	s_tried = true;
	auto m = std::make_unique<Caspian>();
	m->reader = std::make_unique<core::InstallReader>();
	if (!m->reader->locate({})) {
		bf3::test::skip_install_case(m->reader->describe().c_str());
		return nullptr;
	}
	m->before = m->reader->snapshot();
	core::Result<std::shared_ptr<core::Install>> opened = core::Install::open(*m->reader);
	REQUIRE_MESSAGE(opened.ok(), (opened.ok() ? std::string() : opened.error().message));
	m->install = *opened;
	auto start = std::chrono::steady_clock::now();
	core::Result<core::level::LevelCollision> c = core::level::load_level_collision(m->install, "MP_007", "RushLarge0");
	REQUIRE_MESSAGE(c.ok(), (c.ok() ? std::string() : c.error().message));
	m->collision = std::move(*c);
	m->seconds_soup = seconds_since(start);
	start = std::chrono::steady_clock::now();
	core::Result<std::shared_ptr<const StaticWorldShapes>> shapes = build_static_world(m->collision.soup);
	REQUIRE_MESSAGE(shapes.ok(), (shapes.ok() ? std::string() : shapes.error().message));
	m->shapes = *shapes;
	m->seconds_shapes = seconds_since(start);
	core::Result<std::unique_ptr<CollisionWorld>> cw = CollisionWorld::create(m->shapes);
	REQUIRE_MESSAGE(cw.ok(), (cw.ok() ? std::string() : cw.error().message));
	m->world = std::move(*cw);
	core::Result<std::vector<core::level::VehicleSpawnerDef>> spawners = core::level::read_vehicle_spawners(*m->collision.world);
	REQUIRE_MESSAGE(spawners.ok(), (spawners.ok() ? std::string() : spawners.error().message));
	for (const core::level::VehicleSpawnerDef &s : *spawners) {
		if (s.blueprint == kHumvee) {
			m->spawners.push_back(s);
		}
	}
	m->tuning = shipped_vehicle_tuning();
	core::Result<std::shared_ptr<const VehicleModel>> model = load_vehicle_model(m->collision.level->db(), m->collision.level->mount(), kHumvee, m->tuning);
	REQUIRE_MESSAGE(model.ok(), (model.ok() ? std::string() : model.error().message));
	m->model = *model;
	const Vec3 lo = m->shapes->min(), hi = m->shapes->max();
	std::printf("MP_007 RushLarge0: soup %.2f s, shapes %.2f s (noisy), %zu tiles, bounds (%.1f, %.1f, %.1f)..(%.1f, %.1f, %.1f), %zu vehicle spawners "
				"(%zu Humvee)\n",
			m->seconds_soup, m->seconds_shapes, m->shapes->tile_count(), double(lo[0]), double(lo[1]), double(lo[2]), double(hi[0]), double(hi[1]),
			double(hi[2]), spawners->size(), m->spawners.size());
	s_caspian = std::move(m);
	return s_caspian.get();
}

class OverlayResolver final : public core::EbxResolver {
public:
	OverlayResolver(const core::EbxResolver &p_base, std::string_view p_name, const core::EbxPartition &p_partition) :
			base_(p_base), name_(p_name), partition_(p_partition) {}
	const core::EbxPartition *partition(const core::Guid &p_guid) const override {
		return p_guid == partition_.guid() ? &partition_ : base_.partition(p_guid);
	}
	const core::EbxPartition *partition_by_name(std::string_view p_name) const override {
		return p_name == name_ ? &partition_ : base_.partition_by_name(p_name);
	}
	std::optional<std::string_view> name_of(const core::Guid &p_guid) const override {
		return p_guid == partition_.guid() ? std::optional<std::string_view>(name_) : base_.name_of(p_guid);
	}

private:
	const core::EbxResolver &base_;
	std::string name_;
	const core::EbxPartition &partition_;
};

}

TEST_SUITE("sim-vehicle") {
	TEST_CASE("sim.vehicle: the Humvee drive def as s2.md 4.2 lists it; the 6 Humvee spawners of 4.3; the model's 5 chassis pieces of 4.5") {
		Caspian *m = caspian();
		if (m == nullptr) {
			return;
		}
		gp::WorkBudget budget;
		core::Result<gp::VehicleDriveDef> def = gp::read_vehicle_drive_def(m->collision.level->db(), kHumvee, &budget);
		REQUIRE_MESSAGE(def.ok(), (def.ok() ? std::string() : def.error().message));
		const gp::VehicleDriveDef &d = *def;
		std::printf("drive def: %zu components, %zu wheels, %zu wheel configs, %zu engines, %zu rigid bodies, asset %s x %.2f\n", d.components, d.wheels.size(),
				d.wheel_configs.size(), d.engines.size(), d.rigid_bodies.size(), d.physics_asset.c_str(), double(d.physics_asset_scale));
		CHECK(d.chassis.body_mass == 1500.0f);
		CHECK(d.chassis.gravity_modifier == doctest::Approx(1.85f));
		CHECK(d.chassis.center_of_mass[1] == doctest::Approx(0.6f));
		CHECK(d.chassis.center_of_mass[2] == doctest::Approx(0.2f));
		CHECK(d.chassis.inertia_modifier[0] == doctest::Approx(1.49f));
		CHECK(d.chassis.air_drag_area == doctest::Approx(9.0f));
		CHECK(d.chassis.anti_roll_front == doctest::Approx(1.2f));
		CHECK(d.chassis.anti_roll_rear == doctest::Approx(0.5f));
		CHECK(d.chassis.yaw.inertia_in == doctest::Approx(0.23f));
		CHECK(d.chassis.yaw.inertia_out == doctest::Approx(0.85f));
		CHECK(d.chassis.use_stand_still_brake);
		CHECK(d.chassis.stand_still_low_speed_time_limit == doctest::Approx(2.0f));
		CHECK(d.chassis.allow_negative_throttle);
		size_t normal = 0;
		for (const gp::VehicleWheelDef &w : d.wheels) {
			normal += w.physics_type == "wptNormal" ? 1 : 0;
		}
		CHECK(normal == 4);
		REQUIRE(d.wheel_configs.size() >= 2);
		CHECK(d.wheel_configs[0].radius == doctest::Approx(0.46f));
		CHECK(d.wheel_configs[0].spring_length == doctest::Approx(0.4f));
		CHECK(d.wheel_configs[0].brake_force == doctest::Approx(4000.0f));
		CHECK(d.wheel_configs[0].diff_gear_ratio == doctest::Approx(3.8f));
		REQUIRE(!d.engines.empty());
		CHECK(d.engines[0].rpm_points.size() == 7);
		CHECK(d.engines[0].rpm_max == doctest::Approx(5000.0f));
		CHECK(d.gearbox.present);
		CHECK(d.gearbox.forward_ratios.size() == 5);
		CHECK(d.gearbox.reverse_ratios.size() == 2);
		REQUIRE(d.rigid_bodies.size() >= 1);
		CHECK(d.rigid_bodies[0].body_type == "RBTypeCollision");
		CHECK(d.rigid_bodies[0].friction == doctest::Approx(0.5f));
		CHECK(d.physics_asset == "Vehicles/HumveeArmored/HumveeArmored_Physics_0_Win32");

		CHECK(m->spawners.size() == 6);
		const float expected[6][3] = { { 1.02f, 141.00f, 765.79f }, { -35.04f, 141.49f, 727.20f }, { 60.75f, 132.00f, 268.41f }, { 90.13f, 132.00f, 249.63f },
			{ -158.91f, 140.11f, -91.97f }, { -137.93f, 140.42f, -92.79f } };
		size_t matched = 0;
		for (const auto &e : expected) {
			for (const core::level::VehicleSpawnerDef &s : m->spawners) {
				if (std::fabs(s.transform.trans[0] - e[0]) < 0.02f && std::fabs(s.transform.trans[1] - e[1]) < 0.02f && std::fabs(s.transform.trans[2] - e[2]) < 0.02f) {
					++matched;
					break;
				}
			}
		}
		CHECK(matched == 6);
		for (const core::level::VehicleSpawnerDef &s : m->spawners) {
			std::printf("spawner (%.2f, %.2f, %.2f) team %d enabled %d auto %d delay %.1f s radius %.1f m\n", double(s.transform.trans[0]),
					double(s.transform.trans[1]), double(s.transform.trans[2]), s.team, int(s.enabled), int(s.auto_spawn), double(s.spawn_delay),
					double(s.spawn_area_radius));
		}

		const VehicleModel &v = *m->model;
		CHECK(v.chassis.size() == 5);
		CHECK(v.wheel_count == 4);
		CHECK(v.mass == 1500.0f);
		float lowest = 1e9f;
		for (const ChassisPiece &p : v.chassis) {
			for (const Vec3 &q : p.points) {
				lowest = std::min(lowest, q[1]);
			}
		}
		CHECK(lowest == doctest::Approx(0.417f).epsilon(0.01));
		std::printf("model: digest %016llx, %zu pieces, tuning hash %016llx\n", (unsigned long long)v.model_digest, v.chassis.size(),
				(unsigned long long)vehicle_tuning_hash(m->tuning));
	}

	TEST_CASE("sim.vehicle: MP_007: the vehicle world's static BodyIDs equal CollisionWorld's (report S: the spawn settle per Humvee spawner)") {
		Caspian *m = caspian();
		if (m == nullptr) {
			return;
		}
		VehicleWorldOptions o;
		o.max_vehicles = 1;
		o.tuning = m->tuning;
		core::Result<std::unique_ptr<VehicleWorld>> w = VehicleWorld::create(m->shapes, o);
		REQUIRE(w.ok());
		const std::vector<JPH::BodyID> &reference = m->world->impl().bodies;
		REQUIRE((*w)->static_body_count() == reference.size());
		size_t differ = 0;
		for (size_t i = 0; i < reference.size(); ++i) {
			differ += (*w)->static_body_id(i) == reference[i].GetIndexAndSequenceNumber() ? 0 : 1;
		}
		CHECK(differ == 0);
		std::vector<VehiclePlacement> at;
		for (const core::level::VehicleSpawnerDef &s : m->spawners) {
			at.push_back(placement_of(s.transform, 0.1f));
		}
		core::Result<std::vector<VehicleSettleReport>> r = measure_vehicle_settle(m->shapes, m->model, at);
		REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
		size_t settled = 0;
		for (const VehicleSettleReport &s : *r) {
			std::printf("S spawner (%.2f, %.2f, %.2f): drop %.3f m, drift y %.5f m, drift %.5f m, wheels in contact %u: %s\n", double(s.spawn[0]),
					double(s.spawn[1]), double(s.spawn[2]), double(s.drop), double(s.drift_y), double(s.drift), unsigned(s.wheels_in_contact),
					s.settled ? "settled" : "NOT settled");
			settled += s.settled ? 1 : 0;
		}
		std::printf("S: %zu of %zu spawners settle within %.2f m (report only)\n", settled, r->size(), double(kSettleDriftLimit));
	}

	TEST_CASE("sim.vehicle: MP_007 courses (gate C, queries per kind), then D, G1, G1r and G2x on every found course, G2 reported") {
		Caspian *m = caspian();
		if (m == nullptr) {
			return;
		}
		std::vector<Vec3> seeds;
		for (const core::level::VehicleSpawnerDef &s : m->spawners) {
			seeds.push_back(s.transform.trans);
		}
		auto start = std::chrono::steady_clock::now();
		core::Result<std::array<VehicleCourse, kVehicleCourseKindCount>> courses = find_vehicle_courses(*m->world, seeds, *m->model);
		REQUIRE_MESSAGE(courses.ok(), (courses.ok() ? std::string() : courses.error().message));
		std::printf("C: course search %.1f s (noisy)\n", seconds_since(start));
		for (const VehicleCourse &c : *courses) {
			std::printf("C %-10s %s: %zu queries%s; start (%.1f, %.1f, %.1f) a (%.1f, %.1f, %.1f) b (%.1f, %.1f, %.1f) slope %.1f deg feature %.3f seed %u\n",
					vehicle_course_name(c.kind), c.found ? "found" : "NOT FOUND", c.queries, c.budget_exhausted ? " (budget exhausted)" : "",
					double(c.start.position[0]), double(c.start.position[1]), double(c.start.position[2]), double(c.a[0]), double(c.a[1]), double(c.a[2]),
					double(c.b[0]), double(c.b[1]), double(c.b[2]), double(c.slope_degrees), double(c.feature), c.seed);
		}
		VehicleReplayOptions o;
		if (kAsan) {

			o.modes = (1u << uint32_t(VehicleRestoreMode::OwnHistory)) | (1u << uint32_t(VehicleRestoreMode::ExactPod));
		}
		start = std::chrono::steady_clock::now();
		uint64_t steps = 0;
		std::vector<VehicleCourseReport> reports;

		std::vector<std::optional<core::Result<VehicleCourseReport>>> runs = core::parallel_map<std::optional<core::Result<VehicleCourseReport>>>(
				courses->size(),
				[&](size_t i) -> std::optional<core::Result<VehicleCourseReport>> {
					if (!(*courses)[i].found) {
						return std::nullopt;
					}
					return run_vehicle_course(m->shapes, m->model, (*courses)[i], o);
				},
				kCourseLanes);
		for (size_t i = 0; i < courses->size(); ++i) {
			const VehicleCourse &c = (*courses)[i];
			VehicleCourseReport r;
			r.course = c;
			if (c.found) {
				core::Result<VehicleCourseReport> &run = *runs[i];
				REQUIRE_MESSAGE(run.ok(), (run.ok() ? std::string() : run.error().message));
				r = std::move(*run);
				std::printf("%s", format_vehicle_course_report(r).c_str());
				check_pod_bases(r);
				steps += r.steps;
			}
			reports.push_back(std::move(r));
		}
		std::printf("MP_007 courses: %llu steps in %.1f s (noisy)\n", (unsigned long long)steps, seconds_since(start));
		std::string why;
		CHECK_MESSAGE(vehicle_gate_courses(reports, &why), "C: " << why);
		why.clear();
		CHECK_MESSAGE(vehicle_gate_drove(reports, &why), "D: " << why);
		why.clear();
		CHECK_MESSAGE(vehicle_gate_g1(reports, &why), "G1: " << why);

		why.clear();
		const bool g2 = vehicle_gate_g2(reports, &why);
		std::printf("G2 (report only, quantised ghost): %s%s%s\n", g2 ? "pass" : "over 2 cm", why.empty() ? "" : ": ", why.c_str());
		why.clear();
		CHECK_MESSAGE(vehicle_gate_g2x(reports, &why), "G2x: " << why);
	}

	TEST_CASE("sim.vehicle: handling numbers of the real Humvee model on the flat ground (report H, unverified placeholders)") {
		Caspian *m = caspian();
		if (m == nullptr) {
			return;
		}
		core::Result<VehicleHandling> h = measure_vehicle_handling(m->model);
		REQUIRE_MESSAGE(h.ok(), (h.ok() ? std::string() : h.error().message));
		print_handling("MP_007 Humvee", *h);
	}

	TEST_CASE("sim.vehicle: the T-90 drives on its tracks: no track wheel steers (R5-G1-3 rule 4), the track term "
			  "pulls its sides apart at rest and under way it turns the jeep's way") {
		Caspian *m = caspian();
		if (m == nullptr) {
			return;
		}
		core::Result<std::unique_ptr<core::level::LoadedLevel>> level =
				core::level::load_level(m->install, "MP_007", "ConquestSmall0");
		REQUIRE_MESSAGE(level.ok(), (level.ok() ? std::string() : level.error().message));
		core::Result<std::shared_ptr<const VehicleModel>> t90 =
				load_vehicle_model((*level)->db(), (*level)->mount(), "vehicles/t90/t90", m->tuning);
		REQUIRE_MESSAGE(t90.ok(), (t90.ok() ? std::string() : t90.error().message));
		const VehicleModel &model = **t90;
		REQUIRE(model.wheel_count == 6);
		for (size_t i = 0; i < model.wheel_count; ++i) {
			CHECK(model.wheels[i].track_steer == 1);
			CHECK(model.wheels[i].steers == 0);
		}
		CHECK(model.land.track_forward_speed_limit == doctest::Approx(1.1f));
		CHECK(model.land.track_turn_speed_limit == doctest::Approx(2.0f));
		CHECK(model.land.steer_inertia_points == 6);
		core::Result<std::shared_ptr<const VehicleModel>> m1 =
				load_vehicle_model((*level)->db(), (*level)->mount(), "vehicles/m1a2/m1abrams", m->tuning);
		REQUIRE_MESSAGE(m1.ok(), (m1.ok() ? std::string() : m1.error().message));
		CHECK((*m1)->wheel_count == 6);
		CHECK((*m1)->wheels[0].track_steer == 1);

		const auto heading = [](const VehicleState &p_s) {
			const std::array<float, 4> &q = p_s.body.rotation;
			const float fx = 2.0f * (q[0] * q[2] + q[3] * q[1]);
			const float fz = 1.0f - 2.0f * (q[0] * q[0] + q[1] * q[1]);
			return std::atan2(fx, fz);
		};
		const auto planar = [](const Vec3 &p_a, const Vec3 &p_b) {
			return std::hypot(p_a[0] - p_b[0], p_a[2] - p_b[2]);
		};
		const std::shared_ptr<const StaticWorldShapes> shapes = ground_shapes(false);
		std::unique_ptr<VehicleWorld> pivot = world_at(shapes, *t90, placed(0, 0, -300));
		settle(*pivot);
		const VehicleState rest = pivot->state(0);
		for (int t = 0; t < 120; ++t) {
			step1(*pivot, command(0, 0, 127));
		}
		const VehicleState pivoted = pivot->state(0);
		const float pivot_turn = heading(pivoted) - heading(rest);
		const float pivot_drift = planar(pivoted.body.origin, rest.body.origin);
		std::printf(
				"T-90 pivot: steer +127 for 4 s at rest -> heading %.1f deg, drift %.2f m, track steer %.0f / %.0f\n",
				double(pivot_turn / core::kDegToRadF), double(pivot_drift), double(pivoted.driver.tyres[0].track_steer),
				double(pivoted.driver.tyres[1].track_steer));
		for (size_t i = 0; i < pivoted.wheel_count; ++i) {
			CHECK(pivoted.wheels[i].steer_angle == 0.0f);
		}
		CHECK(pivot_turn < -10.0f * core::kDegToRadF);
		CHECK(pivot_drift < 1.5f);
		for (size_t i = 0; i < pivoted.wheel_count; ++i) {
			const float term = pivoted.driver.tyres[i].track_steer;
			CHECK(std::fabs(term) <= vehicles::kTrackSteerForce);
			CHECK((model.wheels[i].side == 0 ? term >= 0.0f : term <= 0.0f));
		}

		std::unique_ptr<VehicleWorld> run = world_at(shapes, *t90, placed(0, 0, -300));
		settle(*run);
		for (int t = 0; t < 150; ++t) {
			step1(*run, command(127, 0, 0));
		}
		const VehicleState straight = run->state(0);
		const float straight_speed = std::hypot(straight.body.linear_velocity[0], straight.body.linear_velocity[2]);
		for (int t = 0; t < 90; ++t) {
			step1(*run, command(127, 0, 127));
		}
		const VehicleState turned = run->state(0);
		const float run_turn = heading(turned) - heading(straight);
		const float forward_x = std::sin(heading(turned)), forward_z = std::cos(heading(turned));
		const float along = turned.body.linear_velocity[0] * forward_x + turned.body.linear_velocity[2] * forward_z;
		const float across = turned.body.linear_velocity[0] * forward_z - turned.body.linear_velocity[2] * forward_x;
		std::printf("T-90 under way: %.1f km/h after 5 s, steer +127 for 3 s -> heading %.1f deg, %.1f km/h along, "
					"%.2f m/s across\n",
				double(straight_speed * 3.6f), double(run_turn / core::kDegToRadF), double(along * 3.6f),
				double(across));
		CHECK(straight_speed > 3.0f);
		CHECK(std::fabs(heading(straight) - heading(rest)) < 2.0f * core::kDegToRadF);
		for (size_t i = 0; i < turned.wheel_count; ++i) {
			CHECK(turned.wheels[i].steer_angle == 0.0f);
		}
		CHECK(run_turn < -10.0f * core::kDegToRadF);
		CHECK(along > 1.0f);
		CHECK(std::fabs(across) < 0.5f * along);
	}

	TEST_CASE("sim.vehicle: 200 seeded mutations of the Humvee partition through read_vehicle_drive_def and build_vehicle_model never crash") {
		Caspian *m = caspian();
		if (m == nullptr) {
			return;
		}
		const core::EbxDb &db = m->collision.level->db();
		const core::EbxPartition *p = db.partition_by_name(kHumvee);
		REQUIRE(p != nullptr);
		const std::vector<uint8_t> original(p->bytes().begin(), p->bytes().end());
		std::vector<std::pair<uint32_t, uint32_t>> instances;
		for (const core::EbxPartition::InstanceEntry &e : p->instance_entries()) {
			instances.emplace_back(e.offset, p->complex_descs()[e.complex].size);
		}
		REQUIRE(!instances.empty());
		const std::vector<std::vector<Vec3>> pieces = humvee_pieces();
		std::vector<ChassisPieceSource> sources;
		for (const auto &q : pieces) {
			sources.push_back({ std::span<const Vec3>(q), 0.03f });
		}
		std::mt19937 rng(0x5332u);
		size_t parsed = 0, read = 0, built = 0, refused = 0;
		const auto attempt = [&](std::vector<uint8_t> p_bytes) {
			core::Result<core::EbxPartition> mutated = core::EbxPartition::parse(std::move(p_bytes));
			if (!mutated.ok()) {
				return;
			}
			++parsed;
			const OverlayResolver overlay(db, kHumvee, *mutated);
			gp::WorkBudget budget;
			core::Result<gp::VehicleDriveDef> def = gp::read_vehicle_drive_def(overlay, kHumvee, &budget);
			if (!def.ok()) {
				++refused;
				return;
			}
			++read;
			core::Result<std::shared_ptr<const VehicleModel>> model = build_vehicle_model(*def, sources, m->tuning);
			(model.ok() ? built : refused) += 1;
		};
		for (int iter = 0; iter < 200; ++iter) {
			std::vector<uint8_t> bytes = original;
			const int flips = 1 + int(rng() % 8);
			for (int k = 0; k < flips; ++k) {
				const auto &[at, size] = instances[rng() % instances.size()];
				if (size == 0 || uint64_t(at) + size > bytes.size()) {
					continue;
				}
				bytes[at + rng() % size] ^= uint8_t(1u << (rng() % 8));
			}
			attempt(std::move(bytes));
		}
		std::printf("Humvee partition fuzz: %zu of 200 mutations parsed, %zu read, %zu built a model, %zu refused with an error\n", parsed, read, built, refused);
		CHECK(parsed > 0);

		const uint32_t words[] = { 0x7FC00000u, 0x7F800000u, 0xFF800000u, 0x7149F2CAu  , 0xF149F2CAu, 0xBF800000u  , 0u, 0xFFFFFFFFu,
			0x00010000u };
		const size_t parsed_flips = parsed, refused_flips = refused, built_flips = built;
		for (int iter = 0; iter < 400; ++iter) {
			std::vector<uint8_t> bytes = original;
			const auto &[at, size] = instances[rng() % instances.size()];
			if (size < 4 || uint64_t(at) + size > bytes.size()) {
				continue;
			}
			const uint32_t offset = at + 4u * uint32_t(rng() % (size / 4));
			const uint32_t w = words[rng() % std::size(words)];
			std::memcpy(bytes.data() + offset, &w, 4);
			attempt(std::move(bytes));
		}
		std::printf("Humvee partition word fuzz: %zu of 400 mutations parsed, %zu refused with an error, %zu built a model\n", parsed - parsed_flips,
				refused - refused_flips, built - built_flips);
		CHECK(parsed > 0);
	}

	TEST_CASE("sim.vehicle: MP_007: install unchanged (layout.toc, cas.cat, the .sb / .toc files)") {
		Caspian *m = caspian();
		if (m == nullptr) {
			return;
		}
		const core::SnapshotDiff diff = core::diff_snapshots(m->before, m->reader->snapshot());
		std::printf("install.unchanged: %s\n", diff.clean() ? "clean" : diff.summary().c_str());
		CHECK(diff.clean());
	}
}

namespace {

struct HandlingModels {
	std::unique_ptr<core::InstallReader> reader;
	std::shared_ptr<core::Install> install;
	core::InstallSnapshot before;
	std::unique_ptr<core::level::LoadedLevel> level, large, bazaar;
	std::shared_ptr<const VehicleModel> m1a2, growler, t90, lav_ad, bmp2, lav25, buggy, humvee;
};

float driven_wheels_rpm(const VehicleModel &p_model, const VehicleState &p_state) {
	const LandDriveModel &land = p_model.land;
	const float ratio = land_gear_ratio(land, p_state.driver.gearbox.gear);
	float sum = 0.0f;
	uint32_t driven = 0;
	for (size_t i = 0; i < p_model.wheel_count; ++i) {
		if (p_model.wheels[i].driven != 0) {
			sum += vehicles::wheel_rpm(std::span<const float>(&p_state.wheels[i].angular_velocity, 1), ratio,
					p_model.wheels[i].diff_gear_ratio, land.transmission_efficiency);
			++driven;
		}
	}
	return std::min(driven > 0 ? sum / float(driven) : 0.0f, land.engine.rpm_max);
}

struct GovernedRun {
	float top = 0.0f;
	float last = 0.0f;
	uint32_t over = 0;
	uint32_t gaining_with_engine_caught_up = 0;
};

GovernedRun full_throttle_on_flat(const std::shared_ptr<const StaticWorldShapes> &p_flat,
		const std::shared_ptr<const VehicleModel> &p_model, float p_governed) {
	std::unique_ptr<VehicleWorld> run = world_at(p_flat, p_model, placed(0, 0, -300));
	settle(*run);
	GovernedRun out;
	for (uint32_t t = 0; t < 30 * kSimHz; ++t) {
		step1(*run, command(127, 0, 0));
		const VehicleState s = run->state(0);
		const float previous = out.last;
		out.last = std::hypot(s.body.linear_velocity[0], s.body.linear_velocity[2]) * vehicles::kKmhPerMs;
		out.top = std::max(out.top, out.last);
		if (out.last > p_governed) {
			++out.over;
			const bool caught_up = s.driver.engine_rpm + 1.0f >= driven_wheels_rpm(*p_model, s);
			out.gaining_with_engine_caught_up += caught_up && out.last > previous ? 1u : 0u;
		}
	}
	return out;
}

HandlingModels *handling_models() {
	static std::unique_ptr<HandlingModels> s_models;
	static bool s_tried = false;
	if (s_tried) {
		if (s_models == nullptr) {
			bf3::test::skip_install_case("no BF3 install (see the first sim-vehicle-handling case)");
		}
		return s_models.get();
	}
	s_tried = true;
	auto h = std::make_unique<HandlingModels>();
	h->reader = std::make_unique<core::InstallReader>();
	if (!h->reader->locate({})) {
		bf3::test::skip_install_case(h->reader->describe().c_str());
		return nullptr;
	}
	h->before = h->reader->snapshot();
	core::Result<std::shared_ptr<core::Install>> opened = core::Install::open(*h->reader);
	REQUIRE_MESSAGE(opened.ok(), (opened.ok() ? std::string() : opened.error().message));
	h->install = *opened;
	const VehicleTuning tuning = shipped_vehicle_tuning();
	core::Result<std::unique_ptr<core::level::LoadedLevel>> level =
			core::level::load_level(h->install, "MP_007", "ConquestSmall0");
	REQUIRE_MESSAGE(level.ok(), (level.ok() ? std::string() : level.error().message));
	h->level = std::move(*level);
	const auto load = [&](const char *p_blueprint) {
		core::Result<std::shared_ptr<const VehicleModel>> m =
				load_vehicle_model(h->level->db(), h->level->mount(), p_blueprint, tuning);
		REQUIRE_MESSAGE(m.ok(), p_blueprint << ": " << (m.ok() ? std::string() : m.error().message));
		return *m;
	};
	h->m1a2 = load("vehicles/m1a2/m1abrams");
	h->growler = load("vehicles/growleritv/growleritv");
	h->t90 = load("vehicles/t90/t90");
	h->buggy = load("vehicles/vdv_buggy/vdv_buggy");
	core::Result<std::unique_ptr<core::level::LoadedLevel>> large =
			core::level::load_level(h->install, "MP_007", "ConquestLarge0");
	REQUIRE_MESSAGE(large.ok(), (large.ok() ? std::string() : large.error().message));
	h->large = std::move(*large);
	core::Result<std::shared_ptr<const VehicleModel>> lav =
			load_vehicle_model(h->large->db(), h->large->mount(), "vehicles/lav25/lav_ad", tuning);
	REQUIRE_MESSAGE(lav.ok(), (lav.ok() ? std::string() : lav.error().message));
	h->lav_ad = *lav;
	core::Result<std::unique_ptr<core::level::LoadedLevel>> bazaar =
			core::level::load_level(h->install, "MP_001", "ConquestSmall0");
	REQUIRE_MESSAGE(bazaar.ok(), (bazaar.ok() ? std::string() : bazaar.error().message));
	h->bazaar = std::move(*bazaar);
	for (const auto &[slot, blueprint] :
			{ std::pair{ &h->bmp2, "vehicles/bmp2/bmp2" }, std::pair{ &h->lav25, "vehicles/lav25/lav25" },
					std::pair{ &h->humvee, "vehicles/humveearmored/humveearmored" } }) {
		core::Result<std::shared_ptr<const VehicleModel>> ifv =
				load_vehicle_model(h->bazaar->db(), h->bazaar->mount(), blueprint, tuning);
		REQUIRE_MESSAGE(ifv.ok(), blueprint << ": " << (ifv.ok() ? std::string() : ifv.error().message));
		*slot = *ifv;
	}
	s_models = std::move(h);
	return s_models.get();
}

float yaw_of(const VehicleState &p_s) {
	const std::array<float, 4> &q = p_s.body.rotation;
	return std::atan2(2.0f * (q[0] * q[2] + q[3] * q[1]), 1.0f - 2.0f * (q[0] * q[0] + q[1] * q[1]));
}

}

TEST_SUITE("sim-vehicle-handling") {
	TEST_CASE("sim.vehicle.handling: the M1A2's and the Growler's MP_007 models carry the R5-G1 per-tick terms "
			  "(spring K, drive per wheel, forward term, TransmissionLoss, air drag, steer inertia, motion damping)") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		const VehicleModel &g = *h->growler;
		REQUIRE(g.wheel_count == 4);
		CHECK(g.wheels[0].spring_constant == doctest::Approx(14766.9f).epsilon(1e-4));
		const LandDriveModel &gl = g.land;
		const float growler_torque =
				vehicles::torque_curve_at(0.0f, std::span<const float>(gl.rpm_points.data(), gl.curve_points),
						std::span<const float>(gl.torque_points.data(), gl.curve_points)) *
				gl.power_multiplier;
		CHECK(vehicles::wheel_drive_torque(growler_torque, land_gear_ratio(gl, 1), g.wheels[0].diff_gear_ratio,
					  gl.transmission_efficiency, 1.0f) == doctest::Approx(106.875f));
		CHECK(gl.transmission_loss_points == 0);
		CHECK(!g.wind_resistance);
		CHECK(vehicle_steer_sensitivity(g, 20.0f / 3.6f) == doctest::Approx(-0.28f));
		CHECK(vehicles::motion_damping_angular(g.motion_damping, 1.0f / 30.0f)[1] ==
				doctest::Approx(0.935507f).epsilon(1e-5));

		const VehicleModel &t = *h->m1a2;
		REQUIRE(t.wheel_count == 6);
		const LandDriveModel &tl = t.land;
		const float tank_torque =
				vehicles::torque_curve_at(0.0f, std::span<const float>(tl.rpm_points.data(), tl.curve_points),
						std::span<const float>(tl.torque_points.data(), tl.curve_points)) *
				tl.power_multiplier;
		CHECK(vehicles::track_forward_term(tank_torque, land_gear_ratio(tl, 1)) == doctest::Approx(77.59125f));
		const std::span<const vehicles::CurvePoint> loss(tl.transmission_loss.data(), tl.transmission_loss_points);
		CHECK(vehicles::transmission_loss_resistance(loss, 10.0f, 1.0f, t.mass, t.wheel_count) ==
				doctest::Approx(31.79f).epsilon(1e-3));
		CHECK(vehicles::transmission_loss_resistance(loss, 58.0f / 3.6f, 1.0f, t.mass, t.wheel_count) ==
				doctest::Approx(166.667f).epsilon(1e-3));
		CHECK(t.wind_resistance);
		CHECK(vehicles::wind_drag(t.wind, 15.0f) == doctest::Approx(124.03f).epsilon(1e-3));
		CHECK(vehicles::wind_drag(t.wind, 40.0f) == doctest::Approx(1829.0f).epsilon(1e-3));
		const vehicles::TrackSteerRule rule{ tl.track_turn_speed_limit, tl.track_forward_speed_limit,
			std::span<const std::array<float, 2>>(tl.steer_inertia.data(), tl.steer_inertia_points) };
		CHECK(vehicles::track_steer_inertia(rule, 20.0f / 3.6f) == doctest::Approx(39.286f).epsilon(1e-4));
		CHECK(tl.track_turn_speed_limit == doctest::Approx(2.0f));
		CHECK(tl.track_forward_speed_limit == doctest::Approx(1.5f));
		CHECK(-vehicle_steer_sensitivity(t, 0.0f) == doctest::Approx(0.3f));
		for (size_t i = 0; i < t.wheel_count; ++i) {
			CHECK(t.wheels[i].steers == 0);
		}
	}

	TEST_CASE("sim.vehicle.handling: the shipped wheel step on MP_007's M1A2 shares its rolling resistance and "
			  "TransmissionLoss over its 6 physics wheels (R7-G1-wheels: 26.25 at 10 rad/s and 31.79 at 10 m/s)") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		const VehicleModel &t = *h->m1a2;
		REQUIRE(t.wheel_count == 6);
		LandSubstep step;
		step.dt = 1.0f / 90.0f;
		step.gear_ratio = land_gear_ratio(t.land, 1);
		step.planar_speed = 10.0f;
		LandWheelContact contact;
		contact.grounded = true;
		contact.load = 5000.0f * vehicles::kChassisGravity * 1.6f / 6.0f;
		contact.longitudinal_speed = 10.0f;
		LandWheelState s;
		s.spin = 10.0f;
		const LandWheelDrive d = land_wheel_drive(t, 0, step, contact, s);
		const float engine_brake =
				t.wheels[0].engine_brake != 0 ? vehicles::engine_brake_resistance(t.mass, step.planar_speed) : 0.0f;
		std::printf("sim.vehicle.handling: M1A2 track wheel at 10 rad/s and 10 m/s, no throttle: drive %.4f, "
					"resistance %.3f (engine brake %.3f)\n",
				double(d.drive), double(d.resistance), double(engine_brake));
		CHECK(d.drive == 0.0f);
		CHECK(d.resistance == doctest::Approx(-(26.25f + 31.79f) - engine_brake).epsilon(1e-3));

		std::unique_ptr<VehicleWorld> w = world_at(ground_shapes(false), h->m1a2, placed(0, 0, -300));
		settle(*w);
		std::array<float, 3> speeds{};
		for (uint32_t tick = 1; tick <= 5 * kSimHz; ++tick) {
			step1(*w, command(127, 0, 0));
			const Vec3 &v = w->state(0).body.linear_velocity;
			for (const auto &[seconds, slot] : { std::pair{ 1u, 0u }, std::pair{ 2u, 1u }, std::pair{ 5u, 2u } }) {
				if (tick == seconds * kSimHz) {
					speeds[slot] = std::hypot(v[0], v[2]);
				}
			}
		}
		std::printf("sim.vehicle.handling: M1A2 throttle 1 from rest on flat ground: %.2f / %.2f / %.2f m/s at 1 / 2 / "
					"5 s (R7-G1-vectors A's reduced model, inferred: 5.03 / 8.71 / 11.02)\n",
				double(speeds[0]), double(speeds[1]), double(speeds[2]));
	}

	TEST_CASE("sim.vehicle.handling: on flat ground the Growler's front wheels turn pi x 0.28 at full steer, its yaw "
			  "spin decays by MotionDamping and the body's 0.05 /s (the M1A2's by the latter alone), the M1A2's and "
			  "T-90's track wheels do not steer while their turn terms "
			  "pull their sides apart up to 800 x SteeringSensitivity with the hull below 1 rad/s, and each tank "
			  "stays under the speed where TransmissionLoss and rolling resistance meet its drive") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		const std::shared_ptr<const StaticWorldShapes> flat = ground_shapes(false);

		std::unique_ptr<VehicleWorld> steer = world_at(flat, h->growler, placed(0, 0, -300));
		settle(*steer);
		for (int t = 0; t < 60; ++t) {
			step1(*steer, command(0, 0, 127));
		}
		const VehicleState steered = steer->state(0);
		float front = 0.0f, rear = 0.0f;
		for (size_t i = 0; i < steered.wheel_count; ++i) {
			const float a = std::fabs(steered.wheels[i].steer_angle);
			(h->growler->wheels[i].data_centre[2] > 0.0f ? front : rear) = a;
		}
		std::printf(
				"sim.vehicle.handling: Growler full steer at rest: front wheel %.4f rad (%.1f deg), rear %.4f rad\n",
				double(front), double(front / core::kDegToRadF), double(rear));
		CHECK(front == doctest::Approx(3.14159265f * 0.28f).epsilon(1e-4));
		CHECK(rear == 0.0f);

		std::unique_ptr<VehicleWorld> spin = world_at(flat, h->growler, placed(0, 40, -300));
		VehicleState airborne = spin->state(0);
		airborne.body.angular_velocity = { 0.0f, 1.0f, 0.0f };
		REQUIRE(spin->restore_vehicle_state(0, airborne, vehicle_restore::kBody, ContactCachePolicy::Keep).ok());
		for (uint32_t t = 0; t < kSimHz; ++t) {
			step1(*spin, command(0, 0, 0));
		}
		const float yaw_rate = spin->state(0).body.angular_velocity[1];
		std::printf(
				"sim.vehicle.handling: Growler in the air, yaw 1 rad/s -> %.4f rad/s after 1 s\n", double(yaw_rate));
		CHECK(yaw_rate == doctest::Approx(std::exp(-2.0f - vehicles::kBodyDefaultAngularDamping)).epsilon(1e-3));

		std::unique_ptr<VehicleWorld> tank_spin = world_at(flat, h->m1a2, placed(0, 40, -300));
		VehicleState tank_airborne = tank_spin->state(0);
		tank_airborne.body.angular_velocity = { 0.0f, 1.0f, 0.0f };
		REQUIRE(tank_spin->restore_vehicle_state(0, tank_airborne, vehicle_restore::kBody, ContactCachePolicy::Keep)
						.ok());
		for (uint32_t t = 0; t < kSimHz; ++t) {
			step1(*tank_spin, command(0, 0, 0));
		}
		const float tank_yaw_rate = tank_spin->state(0).body.angular_velocity[1];
		std::printf("sim.vehicle.handling: M1A2 in the air, yaw 1 rad/s -> %.4f rad/s after 1 s (no MotionDamping; "
					"the body's 0.05 /s)\n",
				double(tank_yaw_rate));
		CHECK(h->m1a2->angular_damping == vehicles::kBodyDefaultAngularDamping);
		CHECK(tank_yaw_rate == doctest::Approx(std::exp(-vehicles::kBodyDefaultAngularDamping)).epsilon(1e-3));

		for (const std::shared_ptr<const VehicleModel> &tank : { h->m1a2, h->t90 }) {
			std::unique_ptr<VehicleWorld> pivot = world_at(flat, tank, placed(0, 0, -300));
			settle(*pivot);
			const VehicleState rest = pivot->state(0);
			float peak = 0.0f;
			for (uint32_t t = 0; t < 4 * kSimHz; ++t) {
				step1(*pivot, command(0, 0, 127));
				peak = std::max(peak, std::fabs(pivot->state(0).body.angular_velocity[1]));
			}
			const VehicleState turned = pivot->state(0);
			const float turn = yaw_of(turned) - yaw_of(rest);
			const float drift = std::hypot(
					turned.body.origin[0] - rest.body.origin[0], turned.body.origin[2] - rest.body.origin[2]);
			std::printf("sim.vehicle.handling: %s pivot, full steer 4 s at rest: turned %.1f deg, peak yaw rate %.3f "
						"rad/s, drift %.2f m\n",
					tank->blueprint.c_str(), double(turn / core::kDegToRadF), double(peak), double(drift));
			const float full_turn = vehicles::kTrackSteerForce * -vehicle_steer_sensitivity(*tank, 0.0f);
			CHECK(peak < 1.0f / (tank->land.track_turn_speed_limit * vehicles::kTrackSpinShare));
			for (size_t i = 0; i < turned.wheel_count; ++i) {
				const float term = turned.driver.tyres[i].track_steer;
				CHECK(turned.wheels[i].steer_angle == 0.0f);
				CHECK(std::fabs(term) <= full_turn);
				CHECK((tank->wheels[i].side == 0 ? term >= 0.0f : term <= 0.0f));
			}
			CHECK(turn < -10.0f * core::kDegToRadF);
			std::shared_ptr<VehicleModel> levelled = std::make_shared<VehicleModel>(*tank);
			float mount_difference = 0.0f;
			for (size_t i = 0; i < levelled->wheel_count; ++i) {
				VehicleWheelModel &left = levelled->wheels[i];
				const VehicleWheelModel *right = nullptr;
				for (size_t j = 0; j < levelled->wheel_count && left.side == 1; ++j) {
					const VehicleWheelModel &o = levelled->wheels[j];
					if (o.side == 0 &&
							(right == nullptr ||
									std::fabs(o.data_centre[2] - left.data_centre[2]) <
											std::fabs(right->data_centre[2] - left.data_centre[2]))) {
						right = &o;
					}
				}
				if (right != nullptr) {
					const float dy = right->data_centre[1] - left.data_centre[1];
					mount_difference = std::max(mount_difference, std::fabs(dy));
					left.data_centre[1] += dy;
					left.attachment[1] += dy;
				}
			}
			std::unique_ptr<VehicleWorld> twin = world_at(flat, levelled, placed(0, 0, -300));
			settle(*twin);
			const VehicleState twin_rest = twin->state(0);
			for (uint32_t t = 0; t < 4 * kSimHz; ++t) {
				step1(*twin, command(0, 0, 127));
			}
			const VehicleState twin_turned = twin->state(0);
			const float levelled_drift = std::hypot(twin_turned.body.origin[0] - twin_rest.body.origin[0],
					twin_turned.body.origin[2] - twin_rest.body.origin[2]);
			std::printf("sim.vehicle.handling: %s pivot with each left wheel mounted at its right twin's height (the "
						"data's mounts differ by up to %.3f m): drift %.2f m\n",
					tank->blueprint.c_str(), double(mount_difference), double(levelled_drift));
			CHECK(levelled_drift < 1.5f);
		}

		for (const std::shared_ptr<const VehicleModel> &model : { h->m1a2, h->t90 }) {
			const float governed = land_balance_speed_kmh(*model);
			const GovernedRun run = full_throttle_on_flat(flat, model, governed);
			std::printf(
					"sim.vehicle.handling: %s full throttle 30 s on flat ground: top %.1f km/h, %.1f km/h at 30 s, "
					"drive meets TransmissionLoss and rolling resistance at %.1f km/h; above it on %u ticks, gaining "
					"speed on %u of them with the engine rpm caught up with its driven wheels'\n",
					model->blueprint.c_str(), double(run.top), double(run.last), double(governed), run.over,
					run.gaining_with_engine_caught_up);
			CHECK(model->land.transmission_loss_points > 0);
			CHECK(run.top > 5.0f);
			CHECK(run.gaining_with_engine_caught_up == 0u);
			CHECK(run.last <= governed);
			std::shared_ptr<VehicleModel> no_lag = std::make_shared<VehicleModel>(*model);
			no_lag->land.engine.internal_acceleration = float(kSimHz);
			const GovernedRun prompt = full_throttle_on_flat(flat, no_lag, governed);
			std::printf(
					"sim.vehicle.handling: %s with InternalAccelerationFactor %.0f (the engine rpm reaches its target "
					"in one tick): top %.1f km/h, %.1f km/h at 30 s\n",
					model->blueprint.c_str(), double(no_lag->land.engine.internal_acceleration), double(prompt.top),
					double(prompt.last));
			CHECK(prompt.top <= governed);
		}
		const core::SnapshotDiff diff = core::diff_snapshots(h->before, h->reader->snapshot());
		CHECK(diff.clean());
	}

	TEST_CASE(
			"sim.vehicle.handling: MP_001's BMP-2 and LAV-25 on flat ground settle upright with every wheel down, "
			"the LAV-25's SteeringType 1 wheels turn pi x SteeringSensitivity and the BMP-2's track wheels not at "
			"all, and each drives on, under the speed where its drive meets TransmissionLoss and rolling resistance") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		const std::shared_ptr<const StaticWorldShapes> flat = ground_shapes(false);
		for (const std::shared_ptr<const VehicleModel> &model : { h->bmp2, h->lav25 }) {
			CAPTURE(model->blueprint);
			std::unique_ptr<VehicleWorld> w = world_at(flat, model, placed(0, 0, -300));
			settle(*w);
			const VehicleState rest = w->state(0);
			const std::array<float, 4> &q = rest.body.rotation;
			const float up_y = 1.0f - 2.0f * (q[0] * q[0] + q[2] * q[2]);
			uint32_t down = 0;
			for (size_t i = 0; i < rest.wheel_count; ++i) {
				down += rest.wheels[i].in_contact ? 1u : 0u;
			}
			std::printf("sim.vehicle.handling: %s settled on flat ground: up.y %.4f, %u of %zu wheels down, vertical "
						"speed %.4f m/s\n",
					model->blueprint.c_str(), double(up_y), down, size_t(rest.wheel_count),
					double(rest.body.linear_velocity[1]));
			CHECK(up_y > std::cos(2.0f * core::kDegToRadF));
			CHECK(down == rest.wheel_count);
			CHECK(std::fabs(rest.body.linear_velocity[1]) < 0.01f);

			for (int t = 0; t < 60; ++t) {
				step1(*w, command(0, 0, 127));
			}
			const VehicleState steered = w->state(0);
			const float speed = std::hypot(steered.body.linear_velocity[0], steered.body.linear_velocity[2]);
			const float lock = std::fabs(vehicles::steer_angle(1.0f, vehicle_steer_sensitivity(*model, speed)));
			uint32_t steering = 0;
			for (size_t i = 0; i < steered.wheel_count; ++i) {
				const float a = std::fabs(steered.wheels[i].steer_angle);
				if (model->wheels[i].steers != 0) {
					++steering;
					CHECK(a == doctest::Approx(lock).epsilon(1e-3));
				} else {
					CHECK(a == 0.0f);
				}
			}
			std::printf("sim.vehicle.handling: %s full steer: %u steering wheels at %.4f rad\n",
					model->blueprint.c_str(), steering, double(lock));
			CHECK((steering > 0) == (model == h->lav25));

			const float governed = land_balance_speed_kmh(*model);
			const GovernedRun run = full_throttle_on_flat(flat, model, governed);
			std::printf(
					"sim.vehicle.handling: %s full throttle 30 s on flat ground: top %.1f km/h, %.1f km/h at 30 s, "
					"drive meets TransmissionLoss and rolling resistance at %.1f km/h; above it on %u ticks, gaining "
					"speed on %u of them with the engine rpm caught up with its driven wheels'\n",
					model->blueprint.c_str(), double(run.top), double(run.last), double(governed), run.over,
					run.gaining_with_engine_caught_up);
			CHECK(run.top > 5.0f);
			CHECK(run.gaining_with_engine_caught_up == 0u);
			CHECK(run.last <= governed);
		}
	}

	TEST_CASE("sim.vehicle.handling: the handbrake bit locks the M1A2's wheels at once (HandBrakeFactor 25, R5-G1-8 "
			  "rule 2) and leaves the Growler's rear wheels spinning (HandBrakeFactor 0)") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		for (const std::shared_ptr<const VehicleModel> &model : { h->m1a2, h->growler }) {
			CAPTURE(model->blueprint);
			std::unique_ptr<VehicleWorld> w = world_at(ground_shapes(false), model, placed(0, 0, -300));
			settle(*w);
			for (uint32_t t = 0; t < 3 * kSimHz; ++t) {
				step1(*w, command(127, 0, 0));
			}
			const VehicleState rolling = w->state(0);
			step1(*w, command(127, 0, 0, vehicle_buttons::kHandbrake));
			const VehicleState held = w->state(0);
			float before = 0.0f, after = 0.0f, factor = 0.0f;
			for (size_t i = 0; i < held.wheel_count; ++i) {
				before += std::fabs(rolling.wheels[i].angular_velocity);
				after += std::fabs(held.wheels[i].angular_velocity);
				factor = std::max(factor, model->wheels[i].hand_brake_factor);
			}
			const LandDriveModel &land = model->land;
			const float peak =
					*std::max_element(land.torque_points.begin(), land.torque_points.begin() + land.curve_points) *
					land.power_multiplier;
			float loss_max = 0.0f;
			for (size_t p = 0; p < land.transmission_loss_points; ++p) {
				loss_max = std::max(loss_max, land.transmission_loss[p][1]);
			}
			float one_substep = 0.0f;
			for (size_t i = 0; i < held.wheel_count; ++i) {
				const VehicleWheelModel &w = model->wheels[i];
				const float torque = vehicles::track_forward_term(peak, land_gear_ratio(land, 1)) +
						w.rolling_base * vehicles::kRollingClamp * w.width * w.mass / float(model->wheel_count) +
						model->mass * loss_max / float(model->wheel_count) / vehicles::kLossDivisor +
						w.longitudinal_force_max * model->mass * w.radius * w.fx_torque_multiplier /
								(vehicles::kReactionDivisor * w.diff_gear_ratio);
				one_substep += torque * kTickSeconds / w.inertia;
			}
			std::printf("sim.vehicle.handling: %s handbrake under throttle: wheel spin %.2f -> %.2f rad/s in all, at "
						"most one substep's torque %.2f (HandBrakeFactor up to %.2f)\n",
					model->blueprint.c_str(), double(before), double(after), double(one_substep), double(factor));
			CHECK(before > 1.0f);
			if (factor >= 1.0f) {
				CHECK(after <= one_substep);
			} else {
				CHECK(factor == 0.0f);
				CHECK(after > 0.5f * before);
			}
		}
	}

	TEST_CASE("sim.vehicle.handling: the M1A2's first 1/90 s substep from rest in the world gives R6-G1-vectors' "
			  "track-wheel spin 0.431063 (throttle) and 0.026667 with turn term 4.8 (pivot), and the slide state") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		for (const bool pivot : { false, true }) {
			CAPTURE(pivot);
			std::unique_ptr<VehicleWorld> w = world_at(ground_shapes(false), h->m1a2, placed(0, 0, -300));
			settle(*w);
			VehicleState rest = w->state(0);
			rest.driver.substep_clock = 0;
			rest.driver.gearbox = vehicles::GearboxState{};
			rest.driver.engine_rpm = h->m1a2->land.engine.rpm_min;
			const std::array<float, 4> &q = rest.body.rotation;
			const float forward_up = 2.0f * (q[1] * q[2] - q[3] * q[0]);
			REQUIRE(w->restore_vehicle_state(0, rest, vehicle_restore::kDriver, ContactCachePolicy::Keep).ok());
			step1(*w, pivot ? command(0, 0, 127) : command(127, 0, 0));
			const VehicleState s = w->state(0);
			CHECK(s.driver.substep_clock == 1);
			for (size_t i = 0; i < s.wheel_count; ++i) {
				CAPTURE(i);
				const float sign = pivot && h->m1a2->wheels[i].side == 1 ? -1.0f : 1.0f;
				const VehicleTyreState &t = s.driver.tyres[i];
				std::printf("sim.vehicle.handling: M1A2 %s, wheel %zu after one substep: spin %.6f rad/s, turn term "
							"%.4f, %u slip samples, grip state %u\n",
						pivot ? "pivot" : "throttle", i, double(s.wheels[i].angular_velocity), double(t.track_steer),
						unsigned(t.slip_ratio_samples), unsigned(t.grip));
				const VehicleWheelModel &wm = h->m1a2->wheels[i];
				const float slope = vehicles::wheel_reaction_torque(0.0f, forward_up, h->m1a2->mass,
						h->m1a2->wheel_count, wm.radius, wm.fx_torque_multiplier, wm.diff_gear_ratio);
				CHECK(s.wheels[i].angular_velocity ==
						doctest::Approx(sign * (pivot ? 0.026667f : 0.431063f) - slope / 90.0f / wm.inertia)
								.epsilon(1e-3));
				CHECK(t.track_steer == doctest::Approx(pivot ? sign * 4.8f : 0.0f));
				CHECK(t.slip_ratio_samples == 1);
				CHECK(t.grip == uint8_t(vehicles::TyreGrip::Slide));
			}
		}
	}

	TEST_CASE("sim.vehicle.handling: the M1A2 on flat ground after 3 s of throttle turns more than 10 deg right in 2 s "
			  "of throttle and full right steer (godot.vehicle_drive's tank_turn, headless)") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		std::unique_ptr<VehicleWorld> w = world_at(ground_shapes(false), h->m1a2, placed(0, 0, -300));
		settle(*w);
		for (uint32_t t = 0; t < 3 * kSimHz; ++t) {
			step1(*w, command(127, 0, 0));
		}
		const VehicleState straight = w->state(0);
		for (uint32_t t = 0; t < 2 * kSimHz; ++t) {
			step1(*w, command(127, 0, 127));
		}
		const VehicleState turned = w->state(0);
		const float turn = std::remainder(yaw_of(turned) - yaw_of(straight), 2.0f * 3.14159265f);
		const Vec3 &v = turned.body.linear_velocity;
		std::printf("sim.vehicle.handling: M1A2 3 s throttle then 2 s throttle and right steer: heading %+.1f deg, "
					"%.1f km/h\n",
				double(turn / core::kDegToRadF), double(std::hypot(v[0], v[2]) * vehicles::kKmhPerMs));
		CHECK(turn < -10.0f * core::kDegToRadF);
	}

	TEST_CASE("sim.vehicle.handling: at full throttle over the synthetic bumps the VDV buggy keeps every wheel on the "
			  "ground over the bump line (the Growler's wheel lift is printed)") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		const VehicleCourse course = synthetic_vehicle_courses()[size_t(VehicleCourseKind::Bumps)];
		for (const std::shared_ptr<const VehicleModel> &model : { h->growler, h->buggy }) {
			CAPTURE(model->blueprint);
			const float lift =
					std::sqrt(model->tuning.gravity * model->gravity_factor / course.feature) * vehicles::kKmhPerMs;
			std::unique_ptr<VehicleWorld> w = world_at(ground_shapes(true), model, course.start);
			settle(*w);
			float top = 0.0f;
			uint32_t off = 0, bump_off = 0;
			constexpr float kBumpMargin = 3.0f;
			double vertical = 0.0;
			uint32_t samples = 0;
			for (uint32_t t = 0; t < 8 * kSimHz; ++t) {
				step1(*w, command(127, 0, 0));
				const VehicleState s = w->state(0);
				top = std::max(
						top, std::hypot(s.body.linear_velocity[0], s.body.linear_velocity[2]) * vehicles::kKmhPerMs);
				if (t < kSimHz) {
					continue;
				}
				const float kmh =
						std::hypot(s.body.linear_velocity[0], s.body.linear_velocity[2]) * vehicles::kKmhPerMs;
				const float z = s.body.origin[2];
				const bool on_bumps = z > synthetic_ground::kBumpZ0 - kBumpMargin &&
						z < synthetic_ground::kBumpZ0 +
										float(synthetic_ground::kBumpCount) * synthetic_ground::kBumpSpacing +
										kBumpMargin;
				for (size_t i = 0; i < s.wheel_count; ++i) {
					const uint32_t lifted = s.wheels[i].in_contact != 0 ? 0u : 1u;
					off += kmh < lift ? lifted : 0u;
					bump_off += on_bumps ? lifted : 0u;
				}
				vertical += double(s.body.linear_velocity[1]) * double(s.body.linear_velocity[1]);
				++samples;
			}
			std::printf("sim.vehicle.handling: %s full throttle 8 s over the bumps: top %.1f km/h (lift speed %.1f), "
						"%u wheel-off wheel-ticks under it, %u over the bump line, rms vertical speed %.3f m/s\n",
					model->blueprint.c_str(), double(top), double(lift), off, bump_off,
					std::sqrt(vertical / double(samples)));
			if (model == h->buggy) {
				CHECK(bump_off == 0u);
			}
		}
	}

	TEST_CASE("sim.vehicle.handling: a manned idle LAV-AD, M1A2 and Growler hold on a 12 deg slope (the stand-still "
			  "brake engages on the first tick, the rocking Growler's on flat ground on the second; the LAV-AD has "
			  "no low-speed auto brake)") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		const VehicleCourse slope = synthetic_vehicle_courses()[size_t(VehicleCourseKind::SlopeIdle)];
		for (const std::shared_ptr<const VehicleModel> &model : { h->lav_ad, h->m1a2, h->growler }) {
			for (const bool sloped : { true, false }) {
				CAPTURE(model->blueprint);
				CAPTURE(sloped);
				std::unique_ptr<VehicleWorld> w = sloped ? world_at(ground_shapes(true), model, slope.start)
														 : world_at(ground_shapes(false), model, placed(0, 0, -300));
				settle(*w);
				const Vec3 at = w->state(0).body.origin;
				VehicleCommand idle = command(0, 0, 0);
				idle.flags = vehicle_flags::kDriven;
				std::array<float, 2> planar{};
				std::optional<uint32_t> engaged;
				for (uint32_t t = 0; t < 5 * kSimHz; ++t) {
					step1(*w, idle);
					const VehicleState s = w->state(0);
					if (!engaged && s.driver.stand_still_ticks > 0) {
						engaged = t;
					}
					if (t + 1 == kSimHz || t + 1 == 5 * kSimHz) {
						planar[t + 1 == kSimHz ? 0 : 1] =
								std::hypot(s.body.linear_velocity[0], s.body.linear_velocity[2]);
					}
				}
				const Vec3 to = w->state(0).body.origin;
				const float moved = std::hypot(to[0] - at[0], to[2] - at[2]);
				std::printf(
						"sim.vehicle.handling: %s manned and idle 5 s on %s: stand-still from tick %d, moved %.4f m, "
						"horizontal speed %.5f / %.5f m/s at 1 / 5 s\n",
						model->blueprint.c_str(), sloped ? "the 12 deg slope" : "flat ground",
						engaged ? int(*engaged) : -1, double(moved), double(planar[0]), double(planar[1]));
				CHECK(model->stand_still_brake);
				REQUIRE(engaged.has_value());
				// WHY: the settled Growler still rocks on flat ground, and its first substep's yaw and pitch can trip
				// R7-G1-standstill's angular-speed release term, so the rule may engage one tick later.
				CHECK(*engaged <= (model == h->growler && !sloped ? 1u : 0u));
				CHECK(moved < 0.1f);
			}
		}
	}

	TEST_CASE("sim.vehicle.handling: a manned LAV-AD, M1A2 and Growler, driven up a 12 deg slope and left idle, are "
			  "taken by the stand-still damping in the first tick that starts under 1 m/s and then hold still "
			  "(R7-G1-vectors C; no time limit for wheeled or tracked vehicles)") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		const VehicleCourse slope = synthetic_vehicle_courses()[size_t(VehicleCourseKind::SlopeIdle)];
		for (const std::shared_ptr<const VehicleModel> &model : { h->lav_ad, h->m1a2, h->growler }) {
			CAPTURE(model->blueprint);
			std::unique_ptr<VehicleWorld> w = world_at(ground_shapes(true), model, slope.start);
			settle(*w);
			VehicleCommand climb = command(127, 0, 0);
			climb.flags = vehicle_flags::kDriven;
			for (uint32_t t = 0; t < 3 * kSimHz / 2; ++t) {
				step1(*w, climb);
			}
			VehicleCommand idle = command(0, 0, 0);
			idle.flags = vehicle_flags::kDriven;
			const Vec3 released = w->state(0).body.origin;
			std::optional<uint32_t> engaged;
			Vec3 at{};
			float fastest_after = 0.0f, fastest_before = 0.0f;
			for (uint32_t t = 0; t < 5 * kSimHz; ++t) {
				step1(*w, idle);
				const VehicleState s = w->state(0);
				const float planar = std::hypot(s.body.linear_velocity[0], s.body.linear_velocity[2]);
				if (!engaged && s.driver.stand_still_ticks > 0) {
					engaged = t;
					at = s.body.origin;
				} else if (engaged && t <= *engaged + 2 * kSimHz) {
					fastest_after = std::max(fastest_after, planar);
				}
				if (!engaged) {
					fastest_before = std::max(fastest_before, planar);
				}
			}
			REQUIRE(engaged.has_value());
			const VehicleState end = w->state(0);
			const float crept = std::hypot(at[0] - released[0], at[2] - released[2]);
			const float moved = std::hypot(end.body.origin[0] - at[0], end.body.origin[2] - at[2]);
			std::printf("sim.vehicle.handling: %s driven up the %.0f deg slope and left idle: stand-still from tick %u "
						"after %.2f m (fastest %.2f m/s), then at most %.3f m/s and %.3f m to 5 s\n",
					model->blueprint.c_str(), double(slope.slope_degrees), unsigned(*engaged), double(crept),
					double(fastest_before), double(fastest_after), double(moved));
			CHECK(model->stand_still_brake);
			CHECK(fastest_after < vehicles::kStandStillSpeedLimit);
			CHECK(moved < 0.1f);
		}
	}

	TEST_CASE("sim.vehicle.handling: the M1A2's, T-90's, BMP-2's, LAV-25's, LAV-AD's, Growler's and HMMWV's chassis "
			  "bodies carry R8-G1-inertia's and R11-G1-bmp's diagonal inertia, no product terms") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		const std::pair<std::shared_ptr<const VehicleModel>, Vec3> tanks[] = { { h->m1a2, { 13198, 41695, 9030 } },
			{ h->t90, { 25170, 21741, 7966 } }, { h->bmp2, { 27124, 42695, 6494 } },
			{ h->lav25, { 18777, 27573, 5384 } }, { h->lav_ad, { 18777, 27573, 5384 } },
			{ h->growler, { 1106, 971, 339 } }, { h->humvee, { 3976, 4717, 1365 } } };
		for (const auto &[model, want] : tanks) {
			CAPTURE(model->blueprint);
			std::unique_ptr<VehicleWorld> w = world_at(ground_shapes(false), model, placed(0, 0, -300));
			JPH::BodyLockRead lock(w->impl().system->GetBodyLockInterface(), w->impl().vehicles[0].body);
			REQUIRE(lock.Succeeded());
			const JPH::Mat44 inverse = lock.GetBody().GetMotionProperties()->GetLocalSpaceInverseInertia();
			const JPH::Mat44 inertia = inverse.Inversed3x3();
			std::printf("sim.vehicle.handling: %s chassis inertia (%.0f, %.0f, %.0f) kg m^2, products (%.1f, %.1f, "
						"%.1f), R8-G1-inertia / R11-G1-bmp (%.0f, %.0f, %.0f)\n",
					model->blueprint.c_str(), double(inertia(0, 0)), double(inertia(1, 1)), double(inertia(2, 2)),
					double(inertia(0, 1)), double(inertia(0, 2)), double(inertia(1, 2)), double(want[0]),
					double(want[1]), double(want[2]));
			for (int i = 0; i < 3; ++i) {
				CHECK(inertia(i, i) == doctest::Approx(want[size_t(i)]).epsilon(1e-3));
				for (int j = 0; j < 3; ++j) {
					if (i != j) {
						CHECK(std::fabs(inertia(i, j)) < 1e-3f * want[size_t(i)]);
					}
				}
			}
		}
	}

	TEST_CASE("sim.vehicle.handling: the M1A2's, T-90's, BMP-2's, LAV-25's, LAV-AD's, Growler's, VDV buggy's and "
			  "HMMWV's collision roots read as R8-G1-inertia's and R11-G1-bmp's leaves: volume, centroid and the shape "
			  "diagonal at RigidBodyData.Mass") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		struct Want {
			std::shared_ptr<const VehicleModel> model;
			float volume;
			Vec3 centroid;
			Vec3 diagonal;
			float mass;
		};
		const Want tanks[] = { { h->m1a2, 52.90f, { -0.017f, 1.261f, -0.343f }, { 19846, 24031, 6496 }, 5000 },
			{ h->t90, 36.00f, { -0.011f, 1.128f, -0.338f }, { 17359, 21741, 6128 }, 5000 },
			{ h->bmp2, 26.414f, { -0.066f, 1.165f, -0.129f }, { 14741, 17078, 3984 }, 5000 },
			{ h->lav25, 34.022f, { 0.007f, 1.593f, -0.165f }, { 17070, 18382, 4487 }, 5000 },
			{ h->lav_ad, 34.022f, { 0.007f, 1.593f, -0.165f }, { 17070, 18382, 4487 }, 5000 },
			{ h->growler, 7.052f, { 0.017f, 1.159f, 0.074f }, { 921, 971, 251 }, 800 },
			{ h->buggy, 6.568f, { 0.002f, 0.917f, -0.291f }, { 849, 986, 336 }, 1000 },
			{ h->humvee, 21.567f, { -0.003f, 1.072f, -0.256f }, { 2668, 3124, 910 }, 1500 } };
		for (const Want &t : tanks) {
			CAPTURE(t.model->blueprint);
			REQUIRE(t.model->chassis_volume.has_value());
			const vehicles::ChassisVolume &v = *t.model->chassis_volume;
			std::printf("sim.vehicle.handling: %s collision root: volume %.3f m^3, centroid (%.4f, %.4f, %.4f), "
						"diagonal at %.0f kg (%.0f, %.0f, %.0f)\n",
					t.model->blueprint.c_str(), double(v.volume), double(v.centroid[0]), double(v.centroid[1]),
					double(v.centroid[2]), double(t.mass), double(v.unit_inertia[0] * t.mass),
					double(v.unit_inertia[1] * t.mass), double(v.unit_inertia[2] * t.mass));
			CHECK(v.volume == doctest::Approx(t.volume).epsilon(1e-3));
			for (size_t i = 0; i < 3; ++i) {
				CHECK(std::fabs(v.centroid[i] - t.centroid[i]) < 1.5e-3f);
				CHECK(v.unit_inertia[i] * t.mass == doctest::Approx(t.diagonal[i]).epsilon(1e-3));
			}
		}
	}

	TEST_CASE("sim.vehicle.handling: R8-G1-vectors on flat ground: the M1A2 and the T-90 settle at R8-G1-topspeed's "
			  "39.70 and 38.69 km/h at throttle 1, the M1A2 pivots from rest at full steer as R8-G1-vectors B give and "
			  "the T-90 as R11-G1-vectors row 12 gives, with 5 of 6 wheels sliding (its right middle wheel gripping), "
			  "neither tank's stand-still brake engaging in the pivot") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		struct Want {
			std::shared_ptr<const VehicleModel> model;
			float top_kmh;
			std::array<float, 4> rates;
			float angle;
			int8_t steer;
			uint32_t sliding;
		};
		const vehicles::InputAxisRule &yaw_rule = h->t90->land.yaw;
		float shaped = 0.0f;
		for (const float want : { 0.3515f, 0.5030f, 0.6545f, 0.8061f, 0.9576f, 1.0f, 0.583f, 0.0f }) {
			shaped = vehicles::shape_inertia(shaped, want >= shaped ? 1.0f : 0.0f, 1.0f / 30.0f, yaw_rule);
			std::printf("sim.vehicle.handling: T-90 shaped yaw at 30 Hz: %.4f (R11-G1-vectors row 11: %.4f)\n",
					double(shaped), double(want));
			CHECK(shaped == doctest::Approx(want).epsilon(1e-3));
		}
		// WHY: R11-G1-vectors row 12 pivots at yaw 1, the command's steer -127 (land_drive's steer to yaw reading).
		const Want tanks[] = { { h->m1a2, 39.70f, { 0.3368f, 0.5688f, 0.7059f, 0.7337f }, 2.430f, 127, 0 },
			{ h->t90, 38.69f, { 0.454f, 0.713f, 0.780f, 0.795f }, 2.753f, -127, 5 } };
		// STAND-IN: 0.5 % covers the closed form's level hull against the slope term of our hull's pitch at speed.
		// Settle: a note on the tanks' attitude at speed, or a retail speed run.
		constexpr float kTopTolerance = 0.005f;
		// INFERRED: 2 % on the tanks' model pivots, the notes' own spread (dropping the 0.05 /s damping moves the 4 s
		// angle 1.6 %). Settle: a retail pivot run.
		constexpr float kPivotTolerance = 0.02f;
		const std::shared_ptr<const StaticWorldShapes> flat = ground_shapes(false);
		for (const Want &want : tanks) {
			const std::shared_ptr<const VehicleModel> &tank = want.model;
			CAPTURE(tank->blueprint);
			std::unique_ptr<VehicleWorld> run = world_at(flat, tank, placed(0, 0, -300));
			settle(*run);
			std::array<float, 4> speeds{};
			for (uint32_t tick = 1; tick <= 15 * kSimHz; ++tick) {
				step1(*run, command(127, 0, 0));
				const Vec3 &v = run->state(0).body.linear_velocity;
				for (const auto &[seconds, slot] :
						{ std::pair{ 1u, 0u }, std::pair{ 2u, 1u }, std::pair{ 5u, 2u }, std::pair{ 15u, 3u } }) {
					if (tick == seconds * kSimHz) {
						speeds[slot] = std::hypot(v[0], v[2]) * vehicles::kKmhPerMs;
					}
				}
			}
			std::printf("sim.vehicle.handling: %s throttle 1 from rest: %.2f / %.2f / %.2f / %.2f km/h at 1 / 2 / 5 / "
						"15 s (R8-G1-topspeed %.2f km/h)\n",
					tank->blueprint.c_str(), double(speeds[0]), double(speeds[1]), double(speeds[2]), double(speeds[3]),
					double(want.top_kmh));
			CHECK(speeds[3] == doctest::Approx(want.top_kmh).epsilon(kTopTolerance));

			std::unique_ptr<VehicleWorld> pivot = world_at(flat, tank, placed(0, 0, -300));
			settle(*pivot);
			float unwrapped = 0.0f, last = yaw_of(pivot->state(0));
			std::array<float, 4> rates{};
			std::array<uint32_t, 3> sliding{};
			std::array<bool, 3> right_middle_grips{};
			uint32_t standing = 0;
			for (uint32_t tick = 1; tick <= 4 * kSimHz; ++tick) {
				step1(*pivot, command(0, 0, want.steer));
				const VehicleState s = pivot->state(0);
				const float yaw = yaw_of(s);
				unwrapped += std::remainder(yaw - last, 2.0f * 3.14159265f);
				last = yaw;
				standing += s.driver.stand_still_ticks > 0 ? 1u : 0u;
				for (const auto &[half_seconds, slot] :
						{ std::pair{ 1u, 0u }, std::pair{ 2u, 1u }, std::pair{ 4u, 2u }, std::pair{ 8u, 3u } }) {
					if (2 * tick == half_seconds * kSimHz) {
						rates[slot] = std::fabs(s.body.angular_velocity[1]);
					}
				}
				for (const auto &[seconds, slot] : { std::pair{ 1u, 0u }, std::pair{ 2u, 1u }, std::pair{ 4u, 2u } }) {
					if (tick != seconds * kSimHz) {
						continue;
					}
					right_middle_grips[slot] = false;
					for (size_t i = 0; i < s.wheel_count; ++i) {
						const bool slides = s.driver.tyres[i].grip == uint8_t(vehicles::TyreGrip::Slide);
						sliding[slot] += slides ? 1u : 0u;
						const Vec3 &at = tank->wheels[i].data_centre;
						if (at[0] > 0.0f && std::fabs(at[2]) < 1.0f) {
							right_middle_grips[slot] = !slides;
						}
					}
				}
			}
			const float angle = std::fabs(unwrapped);
			std::printf(
					"sim.vehicle.handling: %s pivot from rest: yaw rate %.4f / %.4f / %.4f / %.4f rad/s at 0.5 / 1 / "
					"2 / 4 s, %.3f rad at 4 s, %u ticks under the stand-still brake, %u / %u / %u wheels sliding at 1 "
					"/ "
					"2 / 4 s (want %.4f / %.4f / %.4f / %.4f, %.3f rad)\n",
					tank->blueprint.c_str(), double(rates[0]), double(rates[1]), double(rates[2]), double(rates[3]),
					double(angle), standing, sliding[0], sliding[1], sliding[2], double(want.rates[0]),
					double(want.rates[1]), double(want.rates[2]), double(want.rates[3]), double(want.angle));
			CHECK(standing == 0u);
			for (size_t i = 0; i < rates.size(); ++i) {
				CHECK(rates[i] == doctest::Approx(want.rates[i]).epsilon(kPivotTolerance));
			}
			CHECK(angle == doctest::Approx(want.angle).epsilon(kPivotTolerance));
			if (want.sliding != 0) {
				for (size_t k = 0; k < sliding.size(); ++k) {
					CAPTURE(k);
					CHECK(sliding[k] == want.sliding);
					CHECK(right_middle_grips[k]);
				}
			}
		}
	}

	TEST_CASE("sim.vehicle.handling: R9-G1-vectors with the boost held: the M1A2 settles at 52.93 km/h, the T-90 at "
			  "54.81, the BMP-2 at 58.59 and the LAV-25 at 59.47; a 1/30 s tap at 5 s drains 1/30 s and refills; the "
			  "Growler drives the same with or without it while its boosting flag follows the key") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		const std::shared_ptr<const StaticWorldShapes> flat = ground_shapes(false);
		// WHY: R9-G1-vectors' tap is one 1/30 s BF3 tick, two of our 60 Hz ticks.
		constexpr uint32_t kTapTicks = kSimHz / 30u;
		const uint32_t tap_from = 5 * kSimHz;
		const auto run = [&](const std::shared_ptr<const VehicleModel> &p_model, uint32_t p_ticks, auto p_held) {
			std::unique_ptr<VehicleWorld> w = world_at(flat, p_model, placed(0, 0, -300));
			settle(*w);
			std::vector<VehicleState> states;
			states.reserve(p_ticks);
			for (uint32_t tick = 1; tick <= p_ticks; ++tick) {
				VehicleCommand c = command(127, 0, 0, p_held(tick) ? vehicle_buttons::kBoost : uint8_t(0));
				c.flags = vehicle_flags::kDriven;
				step1(*w, c);
				states.push_back(w->state(0));
			}
			return states;
		};
		const auto kmh = [](const VehicleState &p_s) {
			return std::hypot(p_s.body.linear_velocity[0], p_s.body.linear_velocity[2]) * vehicles::kKmhPerMs;
		};
		const auto at = [](const std::vector<VehicleState> &p_states, float p_seconds) -> const VehicleState & {
			return p_states[size_t(p_seconds * float(kSimHz)) - 1];
		};
		const auto never = [](uint32_t) { return false; };
		const auto always = [](uint32_t) { return true; };
		const auto tapped = [&](uint32_t p_tick) { return p_tick > tap_from && p_tick <= tap_from + kTapTicks; };
		const auto from_five = [&](uint32_t p_tick) { return p_tick > tap_from; };
		// STAND-IN: 0.5 %, the R8 case's allowance for our hull's pitch at speed against the closed forms' level hull.
		// Settle: a note on the tanks' attitude at speed, or a retail speed run.
		constexpr float kTopTolerance = 0.005f;

		const std::vector<VehicleState> none = run(h->m1a2, 15 * kSimHz, never);
		const std::vector<VehicleState> held = run(h->m1a2, 15 * kSimHz, always);
		const std::vector<VehicleState> tap = run(h->m1a2, 15 * kSimHz, tapped);
		const std::vector<VehicleState> late = run(h->m1a2, 20 * kSimHz, from_five);
		std::printf("sim.vehicle.handling: M1A2 from rest at throttle 1, km/h at 1 / 2 / 5 / 6 / 10 / 15 s: no boost "
					"%.2f / %.2f / %.2f / %.2f / %.2f / %.2f; held %.2f / %.2f / %.2f / %.2f / %.2f / %.2f; tap at 5 s "
					"%.3f at 6 s against %.3f; held from 5 s %.2f at 10 s, %.2f at 20 s (R9-G1-vectors A, model: held "
					"24.84 / 41.18 / 54.32 at 1 / 2 / 5 s, 52.93 steady)\n",
				double(kmh(at(none, 1))), double(kmh(at(none, 2))), double(kmh(at(none, 5))), double(kmh(at(none, 6))),
				double(kmh(at(none, 10))), double(kmh(at(none, 15))), double(kmh(at(held, 1))),
				double(kmh(at(held, 2))), double(kmh(at(held, 5))), double(kmh(at(held, 6))), double(kmh(at(held, 10))),
				double(kmh(at(held, 15))), double(kmh(at(tap, 6))), double(kmh(at(none, 6))), double(kmh(at(late, 10))),
				double(kmh(at(late, 20))));
		CHECK(kmh(at(held, 15)) == doctest::Approx(52.93f).epsilon(kTopTolerance));
		CHECK(kmh(at(late, 20)) == doctest::Approx(52.93f).epsilon(kTopTolerance));
		CHECK(kmh(at(none, 15)) == doctest::Approx(39.70f).epsilon(kTopTolerance));
		for (const float s : { 1.0f, 2.0f, 5.0f }) {
			CHECK(kmh(at(held, s)) > kmh(at(none, s)));
		}
		CHECK(kmh(at(tap, 6)) > kmh(at(none, 6)));
		std::printf("sim.vehicle.handling: M1A2 boost tank held: %.3f s at 1 s, %.3f s at 10 s; boosting from tick "
					"%u\n",
				double(at(held, 1).driver.boost_tank), double(at(held, 10).driver.boost_tank),
				unsigned(std::find_if(held.begin(), held.end(),
								 [](const VehicleState &p_s) { return p_s.driver.boosting != 0; }) -
						held.begin() + 1));
		CHECK(at(held, 1).driver.boost_tank >= 9998.0f);
		CHECK(at(held, 1).driver.boost_tank <= 9998.04f);
		CHECK(held.front().driver.boost_input == 1);
		for (size_t i = 1; i < held.size(); ++i) {
			CHECK(held[i].driver.boosting == 1);
		}
		for (const VehicleState &s : none) {
			CHECK(s.driver.boosting == 0);
			CHECK(s.driver.boost_tank == 9999.0f);
		}
		for (uint32_t tick = tap_from - 2; tick <= tap_from + kTapTicks + 2; ++tick) {
			const VehicleState &s = tap[tick - 1];
			const bool in_tap = tapped(tick);
			CAPTURE(tick);
			CHECK(s.driver.boost_input == (in_tap ? 1 : 0));
			CHECK(s.driver.boosting == (in_tap ? 1 : 0));
		}
		const float tapped_tank = tap[tap_from + kTapTicks - 1].driver.boost_tank;
		std::printf("sim.vehicle.handling: M1A2 tank after the 1/30 s tap at 5 s: %.3f s, the next tick %.3f s\n",
				double(tapped_tank), double(tap[tap_from + kTapTicks].driver.boost_tank));
		CHECK(tapped_tank >= 9998.966f);
		CHECK(tapped_tank <= 9998.968f);
		CHECK(tap[tap_from + kTapTicks].driver.boost_tank == 9999.0f);

		struct Want {
			std::shared_ptr<const VehicleModel> model;
			float none_kmh, boost_kmh;
		};
		const Want others[] = { { h->t90, 38.69f, 54.81f }, { h->bmp2, 39.17f, 58.59f }, { h->lav25, 50.14f, 59.47f } };
		for (const Want &want : others) {
			CAPTURE(want.model->blueprint);
			const std::vector<VehicleState> boosted = run(want.model, 20 * kSimHz, always);
			std::printf("sim.vehicle.handling: %s boost held 20 s on flat ground: %.2f km/h (R9-G1-wheeled %.2f, %.2f "
						"without)\n",
					want.model->blueprint.c_str(), double(kmh(boosted.back())), double(want.boost_kmh),
					double(want.none_kmh));
			CHECK(kmh(boosted.back()) == doctest::Approx(want.boost_kmh).epsilon(kTopTolerance));
		}

		const std::vector<VehicleState> plain = run(h->growler, 10 * kSimHz, never);
		const std::vector<VehicleState> jeep = run(h->growler, 10 * kSimHz, always);
		uint32_t same = 0, flagged = 0;
		for (size_t i = 0; i < plain.size(); ++i) {
			same += plain[i].body == jeep[i].body && plain[i].wheels == jeep[i].wheels ? 1u : 0u;
			flagged += jeep[i].driver.boosting != 0 ? 1u : 0u;
		}
		std::printf("sim.vehicle.handling: Growler 10 s at throttle 1 with and without the boost held: %u of %zu ticks "
					"identical, %.2f km/h at 10 s, boosting on %u ticks, tank %.3f s\n",
				same, plain.size(), double(kmh(jeep.back())), flagged, double(jeep.back().driver.boost_tank));
		CHECK(same == plain.size());
		CHECK(flagged + 1u >= jeep.size());
		CHECK(vehicles::boost_available(h->growler->land.boost));
		CHECK_FALSE(h->m1a2->land.boost_toggle);
	}

	TEST_CASE("sim.vehicle.handling: R9-G1-boost B 4 and E 2: the crawl key slows the M1A2 through CrawlStrength, "
			  "never boosts, and the boost key wins over the crawl key") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		const std::shared_ptr<const StaticWorldShapes> flat = ground_shapes(false);
		const auto run = [&](uint8_t p_buttons) {
			std::unique_ptr<VehicleWorld> w = world_at(flat, h->m1a2, placed(0, 0, -300));
			settle(*w);
			std::vector<VehicleState> states;
			for (uint32_t tick = 1; tick <= 15 * kSimHz; ++tick) {
				VehicleCommand c = command(127, 0, 0, p_buttons);
				c.flags = vehicle_flags::kDriven;
				step1(*w, c);
				states.push_back(w->state(0));
			}
			return states;
		};
		const auto kmh = [](const VehicleState &p_s) {
			return std::hypot(p_s.body.linear_velocity[0], p_s.body.linear_velocity[2]) * vehicles::kKmhPerMs;
		};
		const std::vector<VehicleState> none = run(0);
		const std::vector<VehicleState> crawl = run(vehicle_buttons::kCrawl);
		const std::vector<VehicleState> both = run(vehicle_buttons::kBoost | vehicle_buttons::kCrawl);
		uint32_t boosted_ticks = 0;
		for (const VehicleState &s : crawl) {
			boosted_ticks += s.driver.boosting != 0 ? 1u : 0u;
		}
		std::printf("sim.vehicle.handling: M1A2 15 s throttle 1: %.2f km/h plain, %.2f km/h crawl, %.2f km/h "
					"boost+crawl; crawl boosting on %u ticks\n",
				double(kmh(none.back())), double(kmh(crawl.back())), double(kmh(both.back())), unsigned(boosted_ticks));
		CHECK(kmh(crawl.back()) < kmh(none.back()) - 2.0f);
		CHECK(kmh(none.back()) - kmh(crawl.back()) > 28.0f);
		CHECK(kmh(crawl.back()) > 8.0f);
		CHECK(boosted_ticks == 0);
		CHECK(kmh(both.back()) == doctest::Approx(52.93f).epsilon(0.005f));
	}

	TEST_CASE("sim.vehicle.handling: the console boost toggle (VehicleBoostIsToggle) latches on a tap, stays "
			  "latched while the throttle holds and unlatches on a crawl tap") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		std::shared_ptr<VehicleModel> model = std::make_shared<VehicleModel>(*h->m1a2);
		model->land.boost_toggle = true;
		std::unique_ptr<VehicleWorld> w = world_at(ground_shapes(false), model, placed(0, 0, -300));
		settle(*w);
		VehicleCommand throttle = command(127, 0, 0);
		throttle.flags = vehicle_flags::kDriven;
		for (uint32_t t = 0; t < kSimHz; ++t) {
			step1(*w, throttle);
		}
		VehicleCommand tap = throttle;
		tap.buttons = vehicle_buttons::kBoost;
		step1(*w, tap);
		const VehicleState latched = w->state(0);
		for (uint32_t t = 0; t < 30; ++t) {
			step1(*w, throttle);
		}
		const VehicleState held = w->state(0);
		VehicleCommand crawl = throttle;
		crawl.buttons = vehicle_buttons::kCrawl;
		step1(*w, crawl);
		const VehicleState unlatched = w->state(0);
		std::printf("sim.vehicle.handling: M1A2 toggle tap: latch %u boost %u; 0.5 s later latch %u boost %u; "
					"crawl tap: latch %u boost %u crawl input %u\n",
				unsigned(latched.driver.boost_latch), unsigned(latched.driver.boosting),
				unsigned(held.driver.boost_latch), unsigned(held.driver.boosting),
				unsigned(unlatched.driver.boost_latch), unsigned(unlatched.driver.boosting),
				unsigned(unlatched.driver.boost_input));
		CHECK(latched.driver.boost_latch == 1);
		CHECK(latched.driver.boosting == 1);
		CHECK(held.driver.boost_latch == 1);
		CHECK(held.driver.boosting == 1);
		CHECK(unlatched.driver.boost_latch == 0);
		CHECK(unlatched.driver.boosting == 0);
	}

	TEST_CASE("sim.vehicle.handling: an M1A2 left boosting by a driver who bails out does not boost when the next "
			  "driver sits idle in it after it has gone to sleep") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		std::unique_ptr<VehicleWorld> w = world_at(ground_shapes(false), h->m1a2, placed(0, 0, -300));
		settle(*w);
		VehicleCommand held = command(127, 0, 0, vehicle_buttons::kBoost);
		held.flags = vehicle_flags::kDriven;
		for (uint32_t t = 0; t < 2 * kSimHz; ++t) {
			step1(*w, held);
		}
		REQUIRE(w->state(0).driver.boosting == 1);
		uint32_t empty = 0;
		while (w->state(0).body.active != 0 && empty < 60 * kSimHz) {
			step1(*w, command(0, 0, 0));
			++empty;
		}
		VehicleCommand idle = command(0, 0, 0);
		idle.flags = vehicle_flags::kDriven;
		step1(*w, idle);
		const VehicleState s = w->state(0);
		std::printf("sim.vehicle.handling: M1A2 asleep after %u driverless ticks; a new idle driver: body active %u, "
					"boosting %u\n",
				empty, unsigned(s.body.active), unsigned(s.driver.boosting));
		CHECK(empty < 60 * kSimHz);
		CHECK(s.driver.boosting == 0);
	}

	TEST_CASE(
			"sim.vehicle.handling: land_balance_speed_kmh solves R9-G1-wheeled's coupled balance to the next 0.5 km/h: "
			"Growler 85.67, VDV buggy 98.56, HMMWV 53.31, LAV-25 50.14, M1A2 39.70, T-90 38.69, BMP-2 39.17") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		const std::pair<std::shared_ptr<const VehicleModel>, float> wants[] = { { h->growler, 85.67f },
			{ h->buggy, 98.56f }, { h->humvee, 53.31f }, { h->lav25, 50.14f }, { h->m1a2, 39.70f }, { h->t90, 38.69f },
			{ h->bmp2, 39.17f } };
		for (const auto &[model, want] : wants) {
			CAPTURE(model->blueprint);
			const float balance = land_balance_speed_kmh(*model);
			std::printf("sim.vehicle.handling: %s balance %.1f km/h (R9-G1-wheeled / R8-G1-topspeed %.2f)\n",
					model->blueprint.c_str(), double(balance), double(want));
			CHECK(balance >= want - 0.01f);
			CHECK(balance <= want + kBalanceSpeedStepKmh);
		}
	}

	TEST_CASE(
			"sim.vehicle.handling: R11-G1-vectors rows 15 to 21 on flat ground: the shift rule's thresholds, the "
			"HMMWV held in gear 1 reaching 16.78 / 37.93 / 52.82 km/h at 1 / 2 / 5 s and settling at 53.31, its front "
			"wheels at 0.628 rad at full lock and 20 km/h, and its full-lock turn there near 0.94 rad/s with every "
			"wheel down") {
		HandlingModels *h = handling_models();
		if (h == nullptr) {
			return;
		}
		const VehicleModel &hum = *h->humvee;
		const vehicles::GearboxRule rule = land_gearbox_rule(hum.land);
		vehicles::GearboxState first;
		CHECK(vehicles::gearbox_request(rule, first, 1.0f, 0.0f, 53.31f / 3.6f) == vehicles::GearRequest::None);
		CHECK(vehicles::gearbox_request(rule, first, 1.0f, 0.0f, 69.5f) == vehicles::GearRequest::Up);
		CHECK(vehicles::gearbox_request(rule, first, 0.05f, 0.0f, 69.5f) == vehicles::GearRequest::None);
		const vehicles::GearboxRule tank = land_gearbox_rule(h->m1a2->land);
		CHECK(vehicles::gearbox_request(tank, first, 1.0f, 0.0f, 8.34f) == vehicles::GearRequest::Up);
		CHECK(vehicles::gearbox_request(tank, first, 1.0f, 0.0f, 8.32f) == vehicles::GearRequest::None);
		vehicles::GearboxState second;
		second.gear = 2;
		CHECK(vehicles::gearbox_request(tank, second, 1.0f, 0.0f, 7.91f) == vehicles::GearRequest::Down);
		CHECK(vehicles::gearbox_request(tank, second, 1.0f, 0.0f, 7.93f) == vehicles::GearRequest::None);

		const auto kmh = [](const VehicleState &p_s) {
			return std::hypot(p_s.body.linear_velocity[0], p_s.body.linear_velocity[2]) * vehicles::kKmhPerMs;
		};
		const std::shared_ptr<const StaticWorldShapes> flat = ground_shapes(false);
		std::unique_ptr<VehicleWorld> run = world_at(flat, h->humvee, placed(0, 0, -300));
		settle(*run);
		std::array<float, 4> speeds{};
		int32_t top_gear = 0, low_gear = 99;
		for (uint32_t tick = 1; tick <= 10 * kSimHz; ++tick) {
			VehicleCommand c = command(127, 0, 0);
			c.flags = vehicle_flags::kDriven;
			step1(*run, c);
			const VehicleState s = run->state(0);
			top_gear = std::max(top_gear, s.driver.gearbox.gear);
			low_gear = std::min(low_gear, s.driver.gearbox.gear);
			for (const auto &[seconds, slot] :
					{ std::pair{ 1u, 0u }, std::pair{ 2u, 1u }, std::pair{ 5u, 2u }, std::pair{ 10u, 3u } }) {
				if (tick == seconds * kSimHz) {
					speeds[slot] = kmh(s);
				}
			}
		}
		std::printf(
				"sim.vehicle.handling: HMMWV throttle 1 from rest: %.2f / %.2f / %.2f / %.2f km/h at 1 / 2 / 5 / 10 "
				"s, gears %d..%d (R11-G1-vectors row 17: 16.78 / 37.93 / 52.82 / 53.31, gear 1)\n",
				double(speeds[0]), double(speeds[1]), double(speeds[2]), double(speeds[3]), low_gear, top_gear);
		CHECK(low_gear == 1);
		CHECK(top_gear == 1);
		// INFERRED: 2 % on the notes' planar model at 1, 2 and 5 s, as the tanks' pivots.
		// Settle: a retail HMMWV speed run.
		constexpr float kModelTolerance = 0.02f;
		// STAND-IN: 0.5 %, the tanks' allowance for our hull's pitch against the closed form's level hull.
		// Settle: a note on the hull's attitude at speed, or a retail speed run.
		constexpr float kTopTolerance = 0.005f;
		const std::array<float, 3> model{ 16.78f, 37.93f, 52.82f };
		for (size_t i = 0; i < model.size(); ++i) {
			CAPTURE(i);
			CHECK(speeds[i] == doctest::Approx(model[i]).epsilon(kModelTolerance));
		}
		CHECK(speeds[3] == doctest::Approx(53.31f).epsilon(kTopTolerance));

		CHECK(std::fabs(vehicles::steer_angle(1.0f, vehicle_steer_sensitivity(hum, 20.0f / 3.6f))) ==
				doctest::Approx(0.628f).epsilon(1e-3));
		std::unique_ptr<VehicleWorld> turn = world_at(flat, h->humvee, placed(0, 0, -300));
		settle(*turn);
		constexpr float kHoldKmh = 20.2f;
		uint32_t ticks = 0;
		while (kmh(turn->state(0)) < kHoldKmh && ticks < 10 * kSimHz) {
			VehicleCommand c = command(127, 0, 0);
			c.flags = vehicle_flags::kDriven;
			step1(*turn, c);
			++ticks;
		}
		REQUIRE(kmh(turn->state(0)) >= kHoldKmh);
		std::array<float, 3> steer_in{};
		double steady = 0.0, held = 0.0;
		uint32_t steady_samples = 0, lifted = 0;
		float roll = 0.0f;
		for (uint32_t tick = 1; tick <= 5 * kSimHz; ++tick) {
			// WHY: row 20 holds the speed near 20 km/h by a throttle hold that is a test device, not a game rule.
			const float under = std::clamp(kHoldKmh - kmh(turn->state(0)), 0.0f, 1.0f);
			VehicleCommand c = command(int8_t(std::lround(127.0f * under)), 0, 127);
			c.flags = vehicle_flags::kDriven;
			step1(*turn, c);
			const VehicleState s = turn->state(0);
			for (const auto &[tenths, slot] : { std::pair{ 2u, 0u }, std::pair{ 5u, 1u }, std::pair{ 10u, 2u } }) {
				if (10 * tick == tenths * kSimHz) {
					steer_in[slot] = std::fabs(s.body.angular_velocity[1]);
				}
			}
			if (tick > 3 * kSimHz) {
				steady += std::fabs(double(s.body.angular_velocity[1]));
				held += double(kmh(s));
				++steady_samples;
				for (size_t i = 0; i < s.wheel_count; ++i) {
					lifted += s.wheels[i].in_contact != 0 ? 0u : 1u;
				}
				const std::array<float, 4> &q = s.body.rotation;
				roll = std::max(
						roll, std::fabs(std::asin(std::clamp(2.0f * (q[0] * q[1] + q[3] * q[2]), -1.0f, 1.0f))));
			}
		}
		const float rate = float(steady / double(steady_samples));
		std::printf(
				"sim.vehicle.handling: HMMWV full lock at %.1f km/h: %.3f / %.3f / %.3f rad/s at 0.2 / 0.5 / 1 s, "
				"%.3f rad/s over 3..5 s at %.1f km/h, roll up to %.4f rad, %u wheel-off wheel-ticks (R11-G1-vectors "
				"row 20: 0.34 / 0.65 / 0.89, steady 0.94; row 21: roll 0.0089 rad, no wheel lifts)\n",
				double(kHoldKmh), double(steer_in[0]), double(steer_in[1]), double(steer_in[2]), double(rate),
				held / double(steady_samples), double(roll), lifted);
		// INFERRED: the notes' hold gains give 0.88 to 0.94 rad/s (R11-G1-hmmwv checker), with the tanks' 2 % model
		// allowance. Settle: a retail HMMWV full-lock run.
		CHECK(rate >= 0.88f * (1.0f - kModelTolerance));
		CHECK(rate <= 0.94f * (1.0f + kModelTolerance));
		CHECK(steer_in[0] < steer_in[1]);
		CHECK(steer_in[1] < steer_in[2]);
		CHECK(steer_in[2] == doctest::Approx(0.89f).epsilon(kModelTolerance));
		CHECK(lifted == 0u);
		const core::SnapshotDiff diff = core::diff_snapshots(h->before, h->reader->snapshot());
		CHECK(diff.clean());
	}
}
