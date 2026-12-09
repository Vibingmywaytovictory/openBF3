#include <doctest/doctest.h>

#include "bf3/core/cache/disk_cache.h"
#include "bf3/core/gameplay/soldier_def.h"
#include "bf3/core/install.h"
#include "bf3/core/install_reader.h"
#include "bf3/core/install_snapshot.h"
#include "bf3/core/level/collision_soup.h"
#include "bf3/core/level/ladders.h"
#include "bf3/core/level/spawn_points.h"
#include "bf3/core/level/water_mesh.h"
#include "bf3/core/util/elapsed.h"
#include "bf3/sim/bots/walker_brain.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/command.h"
#include "bf3/sim/nav.h"
#include "bf3/sim/nav_query.h"
#include "bf3/sim/prediction.h"
#include "bf3/sim/soldier_motor.h"
#include "bf3/sim/soldier_state.h"
#include "bf3/sim/spawn.h"
#include "bf3/sim/static_world.h"
#include "bf3/sim/water.h"
#include "bf3/sim_harness/vault_spots.h"
#include "bf3/sim_harness/water_spots.h"
#include "test_scratch.h"
#include "test_support.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

using namespace bf3;
using namespace bf3::sim;
namespace gameplay = bf3::core::gameplay;

namespace {

void add_tri(std::vector<StaticTriangle> &r_out, const Vec3 &p_a, const Vec3 &p_b, const Vec3 &p_c, StaticLayer p_layer = StaticLayer::Collision) {
	StaticTriangle t;
	t.v = { p_a, p_b, p_c };
	t.layer = p_layer;
	r_out.push_back(t);
}

void add_quad(std::vector<StaticTriangle> &r_out, const Vec3 &p_a, const Vec3 &p_b, const Vec3 &p_c, const Vec3 &p_d,
		StaticLayer p_layer = StaticLayer::Collision) {
	add_tri(r_out, p_a, p_b, p_c, p_layer);
	add_tri(r_out, p_a, p_c, p_d, p_layer);
}

void add_floor(std::vector<StaticTriangle> &r_out, float p_x0, float p_z0, float p_x1, float p_z1, float p_y) {
	for (float x = p_x0; x < p_x1; x += 8.0f) {
		for (float z = p_z0; z < p_z1; z += 8.0f) {
			const float xe = std::min(x + 8.0f, p_x1);
			const float ze = std::min(z + 8.0f, p_z1);
			add_quad(r_out, { x, p_y, z }, { x, p_y, ze }, { xe, p_y, ze }, { xe, p_y, z });
		}
	}
}

void add_box(std::vector<StaticTriangle> &r_out, const Vec3 &p_lo, const Vec3 &p_hi, StaticLayer p_layer = StaticLayer::Collision) {
	const float x0 = p_lo[0], y0 = p_lo[1], z0 = p_lo[2], x1 = p_hi[0], y1 = p_hi[1], z1 = p_hi[2];
	add_quad(r_out, { x0, y1, z0 }, { x0, y1, z1 }, { x1, y1, z1 }, { x1, y1, z0 }, p_layer);
	add_quad(r_out, { x0, y0, z0 }, { x1, y0, z0 }, { x1, y0, z1 }, { x0, y0, z1 }, p_layer);
	add_quad(r_out, { x0, y0, z0 }, { x0, y0, z1 }, { x0, y1, z1 }, { x0, y1, z0 }, p_layer);
	add_quad(r_out, { x1, y0, z0 }, { x1, y1, z0 }, { x1, y1, z1 }, { x1, y0, z1 }, p_layer);
	add_quad(r_out, { x0, y0, z0 }, { x0, y1, z0 }, { x1, y1, z0 }, { x1, y0, z0 }, p_layer);
	add_quad(r_out, { x0, y0, z1 }, { x1, y0, z1 }, { x1, y1, z1 }, { x0, y1, z1 }, p_layer);
}

void add_ramp(std::vector<StaticTriangle> &r_out, float p_x0, float p_x1, float p_z0, float p_y0, float p_degrees, float p_length, float p_top_length) {
	const float rise = p_length * std::tan(p_degrees * kPi / 180.0f);
	const float z1 = p_z0 + p_length;
	add_quad(r_out, { p_x0, p_y0, p_z0 }, { p_x0, p_y0 + rise, z1 }, { p_x1, p_y0 + rise, z1 }, { p_x1, p_y0, p_z0 });
	add_quad(r_out, { p_x0, p_y0 + rise, z1 }, { p_x0, p_y0 + rise, z1 + p_top_length }, { p_x1, p_y0 + rise, z1 + p_top_length },
			{ p_x1, p_y0 + rise, z1 });
}

std::shared_ptr<const StaticWorldShapes> build(const std::vector<StaticTriangle> &p_triangles) {
	core::Result<std::shared_ptr<const StaticWorldShapes>> r = build_static_world(std::span<const StaticTriangle>(p_triangles));
	REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
	return *r;
}

std::unique_ptr<CollisionWorld> world_of(std::shared_ptr<const StaticWorldShapes> p_shapes) {
	core::Result<std::unique_ptr<CollisionWorld>> r = CollisionWorld::create(std::move(p_shapes));
	REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
	return std::move(*r);
}

gameplay::StatePoseSpeed speed(gameplay::SoldierPose p_pose, float p_v, float p_f, float p_b, float p_side, float p_accel, float p_decel,
		float p_sprint_gain, float p_sprint) {
	gameplay::StatePoseSpeed s;
	s.pose = p_pose;
	s.velocity = p_v;
	s.forward = p_f;
	s.backward = p_b;
	s.left = p_side;
	s.right = p_side;
	s.acceleration_gain = p_accel;
	s.deceleration_gain = p_decel;
	s.sprint_gain = p_sprint_gain;
	s.sprint_multiplier = p_sprint;
	return s;
}

using Keys = std::vector<std::array<float, 4>>;

gameplay::SpecialMoveDef special_move(
		const Keys &p_motion, const Keys &p_gravity, const std::array<float, 9> &p_scale, bool p_keep_direction) {
	gameplay::SpecialMoveDef m;
	for (const auto &[t, x, y, z] : p_motion) {
		m.motion.push_back({ { x, y, z }, t });
	}
	for (const auto &[t, x, y, z] : p_gravity) {
		m.gravity.push_back({ { x, y, z }, t });
	}
	m.optimum_distance = p_scale[0];
	m.optimum_height = p_scale[1];
	m.optimum_length = p_scale[2];
	m.min_distance_scale = p_scale[3];
	m.max_distance_scale = p_scale[4];
	m.min_height_scale = p_scale[5];
	m.max_height_scale = p_scale[6];
	m.min_length_scale = p_scale[7];
	m.max_length_scale = p_scale[8];
	m.scale_with_distance = true;
	m.keep_initial_direction = p_keep_direction;
	m.exit_velocity = -1.0f;
	m.override_pose = gameplay::SoldierPose::Crouch;
	m.reset_pose = gameplay::SoldierPose::Stand;
	return m;
}

gameplay::VaultVariantDef vault_variant(const std::array<float, 6> &p_band, gameplay::SpecialMoveDef p_move) {
	gameplay::VaultVariantDef v;
	v.distance = p_band[0];
	v.distance_tolerance = p_band[1];
	v.height = p_band[2];
	v.height_tolerance = p_band[3];
	v.length = p_band[4];
	v.length_tolerance = p_band[5];
	v.move = std::move(p_move);
	return v;
}

gameplay::SpecialMovesDef synthetic_special_moves() {
	const Keys over_high = { { 0, 0, 0, 0 }, { 0.2f, 0, 0.8f, 0.8f }, { 0.4f, 0, 1.1f, 0.8f }, { 0.7f, 0, 0, 2.0f },
		{ 0.75f, 0, 0, 2.2f } };
	const Keys over_high_gravity = { { 0, 0, 0, 0 }, { 0.4f, 0, 0, 0 }, { 0.41f, 0, -9.81f, 0 },
		{ 0.7f, 0, -9.81f, 0 } };
	const std::array<float, 9> over_high_scale = { 0.6f, 0.6f, 0.05f, 0.9f, 1.6f, 0.7f, 2.0f, 1.0f, 1.7f };
	gameplay::SpecialMovesDef s;
	s.vault[0] = special_move(over_high, over_high_gravity, over_high_scale, true);
	s.vault[1] = special_move({ { 0, 0, 0, 0 }, { 0.1f, 0, 0.7f, 0.3f }, { 0.2f, 0, 1.25f, 0.6f },
									  { 0.25f, 0, 1.25f, 0.7f }, { 0.3f, 0, 1.25f, 0.8f }, { 0.35f, 0, 1.25f, 0.9f },
									  { 0.375f, 0, 1.25f, 0.95f }, { 0.4f, 0, 1.25f, 1.0f } },
			{ { 0, 0, 0, 0 }, { 0.4f, 0, 0, 0 }, { 0.5f, 0, -9.81f, 0 } },
			{ 0.7f, 1.2f, 0.05f, 0.4f, 2.0f, 0.5f, 1.0f, 1.0f, 1.3f }, true);
	s.vault[2] = special_move({ { 0, 0, 0, 0 }, { 0.3f, 0, 0.8f, 0.9f }, { 0.35f, 0, 0.85f, 1.4f },
									  { 0.4f, 0, 0.85f, 1.6f }, { 0.45f, 0, 0.8f, 1.8f }, { 0.5f, 0, 0.7f, 2.0f },
									  { 0.65f, 0, 0.6f, 2.8f }, { 0.75f, 0, 0.5f, 3.1f }, { 0.8f, 0, 0.5f, 3.3f } },
			{ { 0, 0, 0, 0 }, { 0.4f, 0, 0, 0 }, { 0.8f, 0, -9.81f, 0 } },
			{ 1.8f, 0.45f, 0.1f, 0.1f, 1.5f, 0.4f, 1.5f, 1.0f, 1.0f }, true);
	Keys over_high_second = over_high;
	over_high_second[1] = { 0.2f, 0, 0.8f, 0.4f };
	s.vault_variants[0] = {
		vault_variant({ 0.4f, 0.2f, 1, 1, 1, 1 },
				special_move({ { 0, 0, 0, 0 }, { 0.2f, 0, 0.6f, -0.2f }, { 0.4f, 0, 1.25f, 0 }, { 0.7f, 0, 0, 1.4f },
									 { 0.75f, 0, 0, 1.6f } },
						{ { 0, 0, 0, 0 }, { 0.2f, 0, 0, 0 }, { 0.21f, 0, -9.81f, 0 }, { 0.75f, 0, -9.81f, 0 } },
						{ 0.4f, 1.0f, 0.1f, 1.0f, 1.3f, 1.4f, 2.0f, 1.0f, 1.2f }, true)),
		vault_variant({ 1, 1, 1, 1, 1, 1 }, special_move(over_high_second, over_high_gravity, over_high_scale, true)),
	};
	s.vault_variants[1] = {
		vault_variant({ 0.4f, 0.2f, 1, 1, 1, 1 },
				special_move({ { 0, 0, 0, 0 }, { 0.15f, 0, 0.5f, -0.2f }, { 0.25f, 0, 1.0f, -0.2f },
									 { 0.3f, 0, 1.25f, 0.2f }, { 0.35f, 0, 1.25f, 0.3f }, { 0.4f, 0, 1.25f, 0.4f },
									 { 0.45f, 0, 1.25f, 0.5f } },
						{ { 0, 0, 0, 0 }, { 0.4f, 0, 0, 0 }, { 0.41f, 0, -9.81f, 0 }, { 0.7f, 0, -9.81f, 0 } },
						{ 0.9f, 1.0f, 0.05f, 0.1f, 1.2f, 0.1f, 2.0f, 1.0f, 2.0f }, false)),
		vault_variant({ 0.75f, 0.6f, 1, 1, 1, 1 },
				special_move({ { 0, 0, 0, 0 }, { 0.15f, 0, 0.5f, 0.35f }, { 0.25f, 0, 1.0f, 0.65f },
									 { 0.315f, 0, 1.2f, 0.85f }, { 0.365f, 0, 1.2f, 1.0f }, { 0.3815f, 0, 1.2f, 1.05f },
									 { 0.388f, 0, 1.2f, 1.07f }, { 0.388f, 0, 1.2f, 1.07f } },
						{ { 0, 0, 0, 0 }, { 0.5f, 0, 0, 0 }, { 1.0f, 0, -9.81f, 0 } },
						{ 1.0f, 1.2f, 0.05f, 0.8f, 2.0f, 0.9f, 1.0f, 1.0f, 1.3f }, true)),
	};
	s.vault_variants[2] = {
		vault_variant({ 0.6f, 0.3f, 1, 1, 1, 1 },
				special_move(
						{ { 0, 0, 0, 0 }, { 0.2f, 0, 0.5f, -0.1f }, { 0.4f, 0, 0.5f, 0.5f }, { 0.6f, 0, 0.2f, 1.1f } },
						{}, { 0.5f, 0.45f, 0.05f, 0.8f, 2.0f, 0.9f, 2.0f, 1.0f, 1.7f }, false)),
		vault_variant({ 1.2f, 0.4f, 1, 1, 1, 1 },
				special_move({ { 0, 0, 0, 0 }, { 0.2f, 0, 0.5f, 0.07f }, { 0.6f, 0, 0.5f, 1.25f } },
						{ { 0, 0, 0, 0 }, { 0.3f, 0, 0, 0 }, { 0.31f, 0, -9.81f, 0 }, { 1.0f, 0, -9.81f, 0 } },
						{ 1.0f, 0.45f, 0.05f, 0.8f, 2.0f, 0.9f, 2.0f, 1.0f, 1.7f }, false)),
	};
	s.sprint_to_prone = special_move({ { 0, 0, 0, 0 }, { 0.4f, 0, 0, 2.5f }, { 0.6f, 0, 0, 3.0f } },
			{ { 0, 0, 0, 0 }, { 0.3f, 0, -9.81f, 0 }, { 0.4f, 0, -9.81f, 0 }, { 1.0f, 0, -9.81f, 0 } },
			{ 1.0f, 1.0f, 0.05f, 0.8f, 2.0f, 0.9f, 2.0f, 1.0f, 1.7f }, true);
	s.sprint_to_prone->scale_with_distance = false;
	s.sprint_to_prone->override_pose = gameplay::SoldierPose::Prone;
	s.sprint_to_prone->reset_pose = gameplay::SoldierPose::Prone;
	return s;
}

gameplay::SoldierDef synthetic_soldier() {
	using gameplay::SoldierPose;
	gameplay::SoldierDef d;
	d.blueprint = "characters/soldiers/mpsoldier";
	d.max_health = 100;
	d.immortal_time_after_spawn = 2;
	d.mass = 100;
	d.radius = 0.35f;
	d.max_ascend_angle = 50;
	d.jump_penalty_time = 1;
	d.jump_penalty_factor = 0.3f;
	d.allow_pose_change_during_transition = true;
	d.body_sprint_multiplier = 1;
	const std::vector<gameplay::CurvePoint> throttle = { { 0, 0 }, { 0.1f, 0 }, { 1, 1 } };
	gameplay::PoseDef stand;
	stand.pose = SoldierPose::Stand;
	stand.height = 1.8f;
	stand.eye_height = 1.6f;
	stand.step_height = 0.3f;
	stand.throttle_curve = throttle;
	stand.min_look_pitch = -45;
	stand.max_look_pitch = 45;
	stand.transition_to[1] = 0.3f;
	stand.transition_to[2] = 0.7f;
	stand.box_min_expand = { 0.2f, 0.0f, 0.1f };
	stand.box_max_expand = { 0.1f, 0.6f, 0.2f };
	gameplay::PoseDef crouch = stand;
	crouch.pose = SoldierPose::Crouch;
	crouch.height = 1.15f;
	crouch.eye_height = 1.0f;
	crouch.box_min_expand = { 0.1f, 0.0f, 0.6f };
	crouch.box_max_expand = { 0.2f, 0.1f, 0.4f };
	crouch.transition_to = {};
	crouch.transition_to[0] = 0.3f;
	crouch.transition_to[2] = 0.5f;
	gameplay::PoseDef prone = stand;
	prone.pose = SoldierPose::Prone;
	prone.height = 0.3f;
	prone.eye_height = 0.3f;
	prone.box_min_expand = { 0.3f, 0.0f, 1.3f };
	prone.box_max_expand = { 0.3f, 0.0f, 1.1f };
	prone.min_look_pitch = -30;
	prone.transition_to = {};
	prone.transition_to[0] = 0.7f;
	prone.transition_to[1] = 1.05f;
	d.poses = { stand, crouch, prone };
	gameplay::MovementStateDef ground;
	ground.type = "OnGroundStateData";
	ground.poses = { speed(SoldierPose::Stand, 4, 1, 0.75f, 0.75f, 0.35f, -15, 0.25f, 1.625f), speed(SoldierPose::Crouch, 2, 1, 0.8f, 0.8f, 0.35f, -15, 1, 0),
		speed(SoldierPose::Prone, 0.9f, 1, 0.5f, 0.7f, 0.35f, -15, 1, 0) };
	ground.scalars = { { "AllowedDistanceFromGround", 0.5 }, { "GroundHugging", 1 } };
	gameplay::MovementStateDef jump;
	jump.type = "JumpStateData";
	jump.poses = { speed(SoldierPose::Stand, 4, 1, 1, 1, 0, 0, 0, 1.2f) };
	jump.scalars = { { "JumpHeight", 0.6 } };
	gameplay::MovementStateDef air;
	air.type = "InAirStateData";
	for (SoldierPose p : { SoldierPose::Stand, SoldierPose::Crouch, SoldierPose::Prone }) {
		air.poses.push_back(speed(p, 6, 1, 0.5f, 0.5f, 0.1f, 0, 0.1f, 1.5f));
	}
	air.scalars = { { "FreeFallVelocity", 16 } };
	gameplay::MovementStateDef falling;
	falling.type = "FallingStateData";
	for (SoldierPose p : { SoldierPose::Stand, SoldierPose::Crouch, SoldierPose::Prone }) {
		falling.poses.push_back(speed(p, 15, 1, 1, 1, 0.05f, 0, 0, 1));
	}
	gameplay::MovementStateDef swimming;
	swimming.type = "SwimmingStateData";
	swimming.poses = { speed(SoldierPose::Stand, 3, 1, 0.34f, 0.34f, 0.05f, 0.8f, 0, 0) };
	swimming.scalars = { { "BodyUnderWater", 1.4 } };
	d.water_depth_limit = 1.4f;
	gameplay::MovementStateDef climbing;
	climbing.type = "ClimbingStateData";
	climbing.poses = { speed(SoldierPose::Stand, 1.32f, 1, 1, 1, 1, 1, 1, 0) };
	climbing.scalars = { { "LateralInputScale", 0 }, { "DownAngleLimit", 35 }, { "DropOffAngle", 30 },
		{ "AttractionVelocity", 1 }, { "PushAwayVelocity", 5 }, { "ClimbHeightOffset", 0 },
		{ "ClimbOffVerticalDistance", 1.76019 }, { "ClimbOffVerticalTime", 0.75 },
		{ "ClimbOffHorizontalDistance", 0.99288 }, { "ClimbOffHorizontalTime", 0.75 } };
	d.ladder_accept_angle = 90;
	d.ladder_accept_angle_pitch = -10;
	gameplay::MovementStateDef sliding;
	sliding.type = "SlidingStateData";
	sliding.poses = { speed(SoldierPose::Stand, 4, 1, 1, 1, 0.2f, 0.8f, 1, 0),
		speed(SoldierPose::Crouch, 2, 1, 1, 1, 0.32f, 0.8f, 1, 0),
		speed(SoldierPose::Prone, 0.9f, 1, 1, 1, 0.64f, 0.8f, 1, 0) };
	sliding.scalars = { { "HorizontalInputScale", 0.3 }, { "GravityScale", 1 } };
	gameplay::MovementStateDef chute;
	chute.type = "ParachuteStateData";
	chute.poses = { speed(SoldierPose::Stand, 9, 1, 1, 1, 0, 0, 0, 0) };
	chute.scalars = { { "DeployTime", 1 }, { "TerminalVelocity", 5 }, { "ForwardDragCoefficient", 0.02 },
		{ "AngleOfAttack", 10 }, { "BankOffset", 0.3 }, { "ThrottleOffset", 0.3 }, { "BrakeOffset", 0.175 },
		{ "MaxRollVelocity", 45 }, { "MaxPitchVelocity", 100 }, { "MaxYawVelocity", 30 } };
	d.states = { ground, jump, air, falling, swimming, climbing, sliding, chute };
	d.fall_damage_vertical = { { 0, 0 }, { 13.9f, 0 }, { 14, 20 }, { 22, 40 }, { 30, 100 } };
	d.fall_damage_horizontal = d.fall_damage_vertical;
	d.special_moves = synthetic_special_moves();
	return d;
}

std::string read_text(const char *p_path) {
	std::ifstream in(p_path, std::ios::binary);
	std::ostringstream s;
	s << in.rdbuf();
	return s.str();
}

MotorTuning shipped_tuning() {
	const std::string text = read_text(OPENBF3_MOTOR_TUNING_CFG);
	REQUIRE_MESSAGE(!text.empty(), OPENBF3_MOTOR_TUNING_CFG);
	core::Result<MotorTuning> t = parse_motor_tuning(text);
	REQUIRE_MESSAGE(t.ok(), (t.ok() ? std::string() : t.error().message));
	return *t;
}

MotorParams params_with(const MotorTuning &p_tuning) {
	core::Result<MotorParams> p = make_motor_params(synthetic_soldier(), p_tuning);
	REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
	return *p;
}

MotorParams instant_params() {
	MotorTuning t = shipped_tuning();
	t.acceleration_model = GainModel::Instant;
	t.deceleration_model = GainModel::Instant;
	t.sprint_model = GainModel::Instant;
	return params_with(t);
}

struct Rig {
	std::unique_ptr<CollisionWorld> world;
	std::unique_ptr<SoldierMotor> motor;
};

Rig rig_of(const std::vector<StaticTriangle> &p_triangles, const MotorParams &p_params) {
	Rig r;
	r.world = world_of(build(p_triangles));
	r.motor = std::make_unique<SoldierMotor>();
	const core::Status s = r.motor->init(*r.world, p_params);
	REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
	return r;
}

std::vector<StaticTriangle> flat_world(float p_half = 200.0f) {
	std::vector<StaticTriangle> t;
	add_floor(t, -p_half, -p_half, p_half, p_half, 0.0f);
	return t;
}

Command move_command(Tick p_tick, int8_t p_forward, int8_t p_right, uint16_t p_yaw, Pose p_pose = Pose::Stand, uint32_t p_buttons = 0) {
	Command c;
	c.tick = p_tick;
	c.sequence = p_tick;
	c.move_forward = p_forward;
	c.move_right = p_right;
	c.yaw = p_yaw;
	c.pose = p_pose;
	c.buttons = p_buttons;
	return c;
}

std::vector<SoldierState> run(const SoldierMotor &p_motor, SoldierState &r_state, uint32_t p_ticks, const std::function<Command(Tick)> &p_make) {
	std::vector<SoldierState> out;
	out.reserve(p_ticks);
	for (uint32_t i = 0; i < p_ticks; ++i) {
		const Command c = p_make(r_state.tick + 1);
		p_motor.step(r_state, c);
		out.push_back(r_state);
	}
	return out;
}

SoldierState at_rest(const SoldierMotor &p_motor, const Vec3 &p_feet, uint16_t p_yaw = 0, Tick p_tick = 1000) {
	SoldierState s = p_motor.spawn_state({ p_feet[0], p_feet[1] + p_motor.params().tuning.character_padding, p_feet[2] }, p_yaw, 1, p_tick, false);
	run(p_motor, s, 30, [&](Tick t) { return idle_command(t, p_yaw, 0, Pose::Stand); });
	return s;
}

float horizontal(const Vec3 &p_v) {
	return std::sqrt(p_v[0] * p_v[0] + p_v[2] * p_v[2]);
}

bool grounded(const SoldierState &p_s) {
	return (p_s.flags & soldier_flags::kGrounded) != 0;
}

std::vector<StaticTriangle> course_world() {
	std::vector<StaticTriangle> t;
	add_floor(t, 1.0f, 1.0f, 61.0f, 61.0f, 0.0f);
	add_box(t, { 0.5f, 0.0f, 0.5f }, { 1.0f, 4.0f, 61.5f });
	add_box(t, { 61.0f, 0.0f, 0.5f }, { 61.5f, 4.0f, 61.5f });
	add_box(t, { 0.5f, 0.0f, 0.5f }, { 61.5f, 4.0f, 1.0f });
	add_box(t, { 0.5f, 0.0f, 61.0f }, { 61.5f, 4.0f, 61.5f });
	add_ramp(t, 40.0f, 50.0f, 10.0f, 0.0f, 20.0f, 8.0f, 4.0f);
	for (int i = 0; i < 4; ++i) {
		add_box(t, { 10.0f, 0.0f, 40.0f + 0.3f * float(i) }, { 20.0f, 0.2f * float(i + 1), 50.0f });
	}
	add_box(t, { 22.0f, 1.5f, 10.0f }, { 32.0f, 1.7f, 18.0f });
	add_box(t, { 45.0f, 0.0f, 45.0f }, { 47.0f, 1.0f, 47.0f });
	add_box(t, { 30.0f, 0.0f, 50.0f }, { 31.0f, 3.0f, 58.0f });
	const float tan55 = std::tan(55.0f * kPi / 180.0f);
	add_quad(t, { 52.0f, 4.0f, 30.0f }, { 60.0f, 4.0f, 30.0f }, { 60.0f, 0.0f, 30.0f + 4.0f / tan55 }, { 52.0f, 0.0f, 30.0f + 4.0f / tan55 });
	return t;
}

Command busy_command(std::mt19937 &r_rng, Tick p_tick) {
	Command c;
	c.tick = p_tick;
	c.sequence = p_tick;
	const uint32_t r = r_rng();

	const int8_t forward[] = { 127, 127, 127, 127, 64, 0, -127, 127 };
	const int8_t side[] = { 0, 0, 0, 0, 127, -127, 64, -40 };
	c.move_forward = forward[r % 8];
	c.move_right = side[(r >> 3) % 8];
	uint32_t segment = (p_tick / 120u) * 0x9E3779B1u;
	segment ^= segment >> 15;
	c.yaw = uint16_t(segment * 0x2C1B3C6Du + ((r >> 8) & 0x1FFu));
	c.pitch = int16_t(int32_t((r >> 4) & 0xFFFu) - 2048);
	c.buttons = ((r >> 20) % 3 == 0 ? buttons::kSprint : 0u) | ((r >> 22) % 45 == 0 ? buttons::kJump : 0u);
	const uint32_t phase = (p_tick / 150u) % 5u;
	c.pose = phase == 1 ? Pose::Crouch : (phase == 3 ? Pose::Prone : Pose::Stand);
	return c;
}

uint64_t busy_course_chain() {
	Rig r = rig_of(course_world(), params_with(shipped_tuning()));
	SoldierState s = r.motor->spawn_state({ 30.0f, 0.02f, 30.0f }, 0, 1, 10, true);
	std::mt19937 rng(20261015u);
	uint64_t chain = 0;
	for (int i = 0; i < 10000; ++i) {
		r.motor->step(s, busy_command(rng, s.tick + 1));
		chain = chain * 0x100000001B3ull ^ soldier_state_hash(s);
	}
	return chain;
}

}

TEST_SUITE("sim-motor-unit") {
	TEST_CASE("sim.motor: a soldier comes to rest on a flat floor and stays there bit for bit") {
		Rig r = rig_of(flat_world(), instant_params());
		SoldierState s = r.motor->spawn_state({ 1.0f, 0.5f, 2.0f }, 0, 1, 0, false);
		const std::vector<SoldierState> drop = run(*r.motor, s, 120, [](Tick t) { return idle_command(t, 0, 0, Pose::Stand); });
		REQUIRE(grounded(s));
		std::printf("rest: feet y %.7f (floor 0), mode %d, flags 0x%x\n", double(s.position[1]), int(s.mode), unsigned(s.flags));
		CHECK(std::fabs(s.position[1]) <= 0.021f);
		const SoldierState rest = s;
		run(*r.motor, s, 600, [](Tick t) { return idle_command(t, 0, 0, Pose::Stand); });
		CHECK(s.position == rest.position);
		CHECK(s.velocity == Vec3{ 0.0f, 0.0f, 0.0f });
		CHECK(s.mode == MoveMode::OnGround);
	}

	TEST_CASE("sim.motor: E1a steady speeds on a flat floor (walk 4.0, sprint 6.5, crouch 2.0, prone 0.9; +-1 %)") {
		struct Course {
			const char *name;
			Pose pose;
			uint32_t buttons;
			float expected;
		};
		const Course courses[] = { { "walk", Pose::Stand, 0, 4.0f }, { "sprint", Pose::Stand, buttons::kSprint, 6.5f }, { "crouch", Pose::Crouch, 0, 2.0f },
			{ "prone", Pose::Prone, 0, 0.9f } };
		for (const bool instant : { true, false }) {
			const MotorParams params = instant ? instant_params() : params_with(shipped_tuning());
			Rig r = rig_of(flat_world(400.0f), params);
			for (const Course &c : courses) {
				SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, -300.0f });

				run(*r.motor, s, 80, [&](Tick t) { return idle_command(t, 0, 0, c.pose); });
				REQUIRE(s.pose == c.pose);
				const Vec3 start = s.position;
				std::vector<SoldierState> trace = run(*r.motor, s, 240, [&](Tick t) { return move_command(t, kAxisMax, 0, 0, c.pose, c.buttons); });
				float lo = 1e9f, hi = 0.0f;
				for (size_t i = 120; i < 240; ++i) {
					const float v = horizontal(trace[i].velocity);
					lo = std::min(lo, v);
					hi = std::max(hi, v);
				}
				const float mean = (trace[239].position[2] - trace[119].position[2]) / (120.0f * kTickSeconds);

				size_t reach = 0;
				while (reach < trace.size() && horizontal(trace[reach].velocity) < 0.99f * c.expected) {
					++reach;
				}
				std::printf("E1a %s %s: speed %.5f..%.5f m/s, mean %.5f (expected %.2f), 99 %% at tick %zu, drift x %.2e\n", instant ? "instant" : "default",
						c.name, double(lo), double(hi), double(mean), double(c.expected), reach + 1, double(s.position[0] - start[0]));
				CHECK(lo >= 0.99f * c.expected);
				CHECK(hi <= 1.01f * c.expected);
				CHECK(std::fabs(mean - c.expected) <= 0.01f * c.expected);
				CHECK(std::fabs(s.position[0] - start[0]) < 1e-3f);
				CHECK(grounded(s));
				CHECK(((s.flags & soldier_flags::kSprinting) != 0) == (c.buttons != 0));
				if (!instant) {

					CHECK(reach + 1 <= (c.buttons != 0 ? 40u : 30u));
				}
			}
		}
	}

	TEST_CASE("sim.motor: E1a direction factors and diagonals (back 0.75, strafe 0.75, unit-length input)") {
		Rig r = rig_of(flat_world(400.0f), instant_params());
		struct Dir {
			int8_t f, rgt;
			float expected;
			float dx, dz;
		};
		const float d = 0.70710678f;
		const Dir dirs[] = { { -127, 0, 3.0f, 0, -1 }, { 0, 127, 3.0f, -1, 0 }, { 0, -127, 3.0f, 1, 0 }, { 127, 127, 4.0f * 0.5f + 3.0f * 0.5f, -d, d } };
		for (const Dir &dir : dirs) {
			SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f });
			run(*r.motor, s, 60, [&](Tick t) { return move_command(t, dir.f, dir.rgt, 0); });
			const float v = horizontal(s.velocity);
			CHECK(v == doctest::Approx(dir.expected).epsilon(1e-4));
			CHECK(s.velocity[0] / v == doctest::Approx(dir.dx).epsilon(1e-4));
			CHECK(s.velocity[2] / v == doctest::Approx(dir.dz).epsilon(1e-4));
		}

		SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f }, 16384);
		run(*r.motor, s, 60, [&](Tick t) { return move_command(t, kAxisMax, 0, 16384); });
		CHECK(s.velocity[0] == doctest::Approx(4.0f).epsilon(1e-4));
		CHECK(std::fabs(s.velocity[2]) < 1e-4f);
	}

	TEST_CASE("sim.motor: deceleration stops a walker exactly (linear 15 m/s^2) and the rest is bit-stable") {
		Rig r = rig_of(flat_world(), params_with(shipped_tuning()));
		SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f });
		run(*r.motor, s, 120, [&](Tick t) { return move_command(t, kAxisMax, 0, 0); });
		const std::vector<SoldierState> stop = run(*r.motor, s, 60, [&](Tick t) { return idle_command(t, 0, 0, Pose::Stand); });
		size_t still = 0;
		while (still < stop.size() && horizontal(stop[still].velocity) > 0.0f) {
			++still;
		}
		std::printf("stop: 4 m/s -> 0 in %zu ticks\n", still + 1);
		CHECK(still + 1 <= 18);
		CHECK(stop.back().velocity == Vec3{ 0.0f, 0.0f, 0.0f });
		CHECK(stop.back().position == stop[still].position);
	}

	TEST_CASE("sim.motor: E1b jump apex 0.6 m (+-1 mm; the take-off tick is airborne, not 0.657 m), landing, the jump penalty") {
		Rig r = rig_of(flat_world(), params_with(shipped_tuning()));
		SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f });
		const float take_off = s.position[1];
		const Tick jump_tick = s.tick + 1;
		const std::vector<SoldierState> trace = run(*r.motor, s, 90, [&](Tick t) {
			Command c = move_command(t, 0, 0, 0);
			c.buttons = t == jump_tick ? buttons::kJump : 0;
			return c;
		});
		REQUIRE((trace[0].events & soldier_events::kJumped) != 0);
		CHECK(trace[0].mode == MoveMode::Jumping);
		CHECK_FALSE(grounded(trace[0]));
		float apex = -1.0f;
		size_t apex_at = 0;
		size_t landed_at = 0;
		for (size_t i = 0; i < trace.size(); ++i) {
			if (trace[i].position[1] - take_off > apex) {
				apex = trace[i].position[1] - take_off;
				apex_at = i;
			}
			if (landed_at == 0 && (trace[i].events & soldier_events::kLanded) != 0) {
				landed_at = i;
			}
		}
		std::printf("E1b apex %.6f m at tick %zu, landed at tick %zu, impact %.4f m/s\n", double(apex), apex_at + 1, landed_at + 1,
				double(trace[landed_at].impact_speed));
		CHECK(std::fabs(apex - 0.6f) <= 0.001f);
		CHECK(trace[apex_at + 1].mode == MoveMode::InAir);
		REQUIRE(landed_at > 0);
		CHECK(trace[landed_at].impact_speed == doctest::Approx(std::sqrt(2.0f * 9.81f * 0.6f)).epsilon(1e-3));
		CHECK(trace[landed_at].health == 100.0f);
		CHECK(trace[landed_at].mode == MoveMode::OnGround);
		CHECK(std::fabs(trace.back().position[1] - take_off) < 1e-6f);

		const auto apex_of = [&](uint32_t p_wait) {
			SoldierState q = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f });
			run(*r.motor, q, 1, [&](Tick t) { return move_command(t, 0, 0, 0, Pose::Stand, buttons::kJump); });
			run(*r.motor, q, p_wait, [&](Tick t) { return move_command(t, 0, 0, 0); });
			REQUIRE(grounded(q));
			const float base = q.position[1];
			const Tick second_tick = q.tick + 1;
			float top = 0.0f;
			const std::vector<SoldierState> second =
					run(*r.motor, q, 80, [&](Tick t) { return move_command(t, 0, 0, 0, Pose::Stand, t == second_tick ? buttons::kJump : 0); });
			for (const SoldierState &e : second) {
				top = std::max(top, e.position[1] - base);
			}
			return top;
		};
		const float penalised = apex_of(50);
		const float free = apex_of(70);
		std::printf("E1b penalised apex %.5f m, after the penalty %.5f m\n", double(penalised), double(free));
		CHECK(penalised == doctest::Approx(0.18f).epsilon(0.01));
		CHECK(std::fabs(free - 0.6f) <= 0.001f);
	}

	TEST_CASE("sim.motor: E1c the six pose transitions take 18 / 42 / 18 / 30 / 42 / 63 ticks (finished - started + 1)") {
		Rig r = rig_of(flat_world(), params_with(shipped_tuning()));
		struct Change {
			Pose from, to;
			uint32_t ticks;
		};
		const Change changes[] = { { Pose::Stand, Pose::Crouch, 18 }, { Pose::Stand, Pose::Prone, 42 }, { Pose::Crouch, Pose::Stand, 18 },
			{ Pose::Crouch, Pose::Prone, 30 }, { Pose::Prone, Pose::Stand, 42 }, { Pose::Prone, Pose::Crouch, 63 } };
		for (const Change &c : changes) {
			SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f });
			run(*r.motor, s, 90, [&](Tick t) { return idle_command(t, 0, 0, c.from); });
			REQUIRE(s.pose == c.from);
			REQUIRE(s.transition_ticks == 0);
			const std::vector<SoldierState> trace = run(*r.motor, s, 120, [&](Tick t) { return idle_command(t, 0, 0, c.to); });
			int64_t started = -1, finished = -1;
			for (size_t i = 0; i < trace.size(); ++i) {
				if (started < 0 && (trace[i].events & soldier_events::kPoseStarted) != 0) {
					started = int64_t(trace[i].tick);
					CHECK(trace[i].transition_ticks == c.ticks - 1);
					CHECK(trace[i].transition_total == c.ticks);
					CHECK(trace[i].target_pose == c.to);
				} else if (started >= 0 && finished < 0 && trace[i].transition_ticks == 0 && (trace[i].events & soldier_events::kPoseFinished) != 0) {
					finished = int64_t(trace[i].tick);
					CHECK(trace[i].pose == c.to);
				}
			}
			REQUIRE(started >= 0);
			REQUIRE(finished >= 0);
			std::printf("E1c %d -> %d: %lld ticks\n", int(c.from), int(c.to), static_cast<long long>(finished - started + 1));
			CHECK(finished - started + 1 == int64_t(c.ticks));
			CHECK(started == int64_t(trace.front().tick));
		}
	}

	TEST_CASE("sim.motor: the eye height blends linearly over a transition") {
		Rig r = rig_of(flat_world(), params_with(shipped_tuning()));
		SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f });
		CHECK(r.motor->eye_height(s) == doctest::Approx(1.6f));
		const std::vector<SoldierState> trace = run(*r.motor, s, 20, [&](Tick t) { return idle_command(t, 0, 0, Pose::Crouch); });
		CHECK(r.motor->eye_height(trace[0]) == doctest::Approx(1.6f + (1.0f - 1.6f) * (1.0f / 18.0f)));
		CHECK(r.motor->eye_height(trace[8]) == doctest::Approx(1.6f + (1.0f - 1.6f) * (9.0f / 18.0f)));
		CHECK(r.motor->eye_height(trace[17]) == doctest::Approx(1.0f));
	}

	TEST_CASE("sim.motor: E1d fall damage: 9.8 m -> 0 hp, 10.1 m -> 20-21 hp, 46 m -> dead; impact = sqrt(2 g h), fall = h") {
		Rig r = rig_of(flat_world(), params_with(shipped_tuning()));
		struct Drop {
			float h;
			float min_damage, max_damage;
			bool dies;
		};
		const Drop drops[] = { { 9.8f, 0, 0, false }, { 10.1f, 20, 21, false }, { 46.0f, 100, 100, true } };
		for (const Drop &d : drops) {

			SoldierState s = r.motor->spawn_state({ 3.0f, d.h, 4.0f }, 0, 2, 5000, false);
			const float start = s.position[1];
			SoldierState landed;
			bool seen = false;
			bool falling = false;
			for (int i = 0; i < 600 && !seen; ++i) {
				r.motor->step(s, idle_command(s.tick + 1, 0, 0, Pose::Stand));
				falling = falling || s.mode == MoveMode::Falling;
				if ((s.events & soldier_events::kLanded) != 0) {
					landed = s;
					seen = true;
				}
			}
			REQUIRE(seen);
			const float fall = start - landed.position[1];
			const float expected = std::sqrt(2.0f * 9.81f * d.h);
			std::printf("E1d %.1f m: fell %.5f m, impact %.5f m/s (sqrt(2gh) %.5f), damage %.3f, health %.3f, mode %d, Falling seen %d\n", double(d.h),
					double(fall), double(landed.impact_speed), double(expected), double(landed.damage), double(landed.health), int(landed.mode), falling ? 1 : 0);
			CHECK(std::fabs(fall - d.h) <= 0.001f);
			CHECK(std::fabs(landed.impact_speed - expected) <= 1e-3f);
			CHECK(landed.damage >= d.min_damage);
			CHECK(landed.damage <= d.max_damage);
			CHECK(((landed.events & soldier_events::kDied) != 0) == d.dies);
			CHECK((landed.mode == MoveMode::Dead) == d.dies);
			CHECK(falling == (d.h > 13.0f));
			if (d.dies) {

				SoldierState next = landed;
				r.motor->step(next, move_command(landed.tick + 1, kAxisMax, 0, 0, Pose::Stand, buttons::kJump));
				CHECK(next.tick == landed.tick + 1);
				CHECK(next.position == landed.position);
				CHECK(next.events == 0);
			}
		}

		SoldierState s = r.motor->spawn_state({ 3.0f, 10.1f, 4.0f }, 0, 2, 5000, true);
		run(*r.motor, s, 100, [&](Tick t) { return idle_command(t, 0, 0, Pose::Stand); });
		CHECK(s.health == 100.0f);
		CHECK(s.impact_speed > 13.9f);
	}

	TEST_CASE("sim.motor: a 49 degree ramp is walkable, a 51 degree ramp is not") {
		for (const float degrees : { 49.0f, 51.0f }) {
			std::vector<StaticTriangle> t;
			add_floor(t, -20.0f, -20.0f, 20.0f, 2.0f, 0.0f);
			add_ramp(t, -20.0f, 20.0f, 2.0f, 0.0f, degrees, 6.0f, 10.0f);
			Rig r = rig_of(t, instant_params());
			SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f });
			float top = 0.0f;
			bool steep_seen = false;
			const std::vector<SoldierState> trace = run(*r.motor, s, 360, [&](Tick tick) { return move_command(tick, kAxisMax, 0, 0); });
			for (const SoldierState &e : trace) {
				top = std::max(top, e.position[1]);
				steep_seen = steep_seen || (e.flags & soldier_flags::kSteepGround) != 0;
			}
			std::printf("ramp %.0f deg: highest feet %.3f m, end z %.3f, steep seen %d\n", double(degrees), double(top), double(s.position[2]), steep_seen ? 1 : 0);
			if (degrees < 50.0f) {
				CHECK(top > 6.0f);
				CHECK(grounded(s));
			} else {
				CHECK(top < 0.7f);
				CHECK(s.position[2] < 3.0f);
			}
		}
	}

	TEST_CASE("sim.motor: a steady walk up a 10 degree ramp keeps the target speed (the grounded clip uses the ground plane)") {
		std::vector<StaticTriangle> t;
		add_floor(t, -20.0f, -20.0f, 20.0f, 2.0f, 0.0f);
		add_ramp(t, -20.0f, 20.0f, 2.0f, 0.0f, 10.0f, 60.0f, 10.0f);
		Rig r = rig_of(t, params_with(shipped_tuning()));
		SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, -10.0f });
		const std::vector<SoldierState> trace = run(*r.motor, s, 600, [&](Tick tick) { return move_command(tick, kAxisMax, 0, 0); });
		float lo = 1e9f;
		size_t on_ramp = 0;
		for (size_t i = 200; i < 600; ++i) {
			if (trace[i].position[1] > 0.5f && trace[i].position[2] < 55.0f) {
				lo = std::min(lo, horizontal(trace[i].velocity));
				++on_ramp;
				CHECK(grounded(trace[i]));
			}
		}
		std::printf("10 deg ramp: lowest state speed %.5f m/s over %zu ramp ticks\n", double(lo), on_ramp);
		CHECK(on_ramp > 200);
		CHECK(lo >= 0.99f * 4.0f);
	}

	TEST_CASE("sim.motor: steps of 0.29 m are climbed, 0.45 m block; the measured limit is printed") {
		const auto climbs = [](float p_height) {
			std::vector<StaticTriangle> t;
			add_floor(t, -20.0f, -20.0f, 20.0f, 20.0f, 0.0f);
			add_box(t, { -20.0f, 0.0f, 2.0f }, { 20.0f, p_height, 12.0f });
			Rig r = rig_of(t, instant_params());
			SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f });
			run(*r.motor, s, 180, [&](Tick tick) { return move_command(tick, kAxisMax, 0, 0); });
			return s.position[1] > p_height - 0.01f && s.position[2] > 4.0f;
		};
		CHECK(climbs(0.29f));
		CHECK(climbs(0.30f));
		CHECK_FALSE(climbs(0.45f));
		float limit = 0.29f;
		for (float h = 0.30f; h <= 0.45f; h += 0.01f) {
			if (!climbs(h)) {
				break;
			}
			limit = h;
		}
		std::printf("step limit: climbs up to %.2f m (StepHeight 0.3 + the capsule's rounded bottom)\n", double(limit));
		CHECK(limit >= 0.30f);
		CHECK(limit < 0.45f);
	}

	TEST_CASE("sim.motor: pushing into a steep wall for 60 ticks neither climbs nor jitters") {
		std::vector<StaticTriangle> t;
		add_floor(t, -20.0f, -20.0f, 20.0f, 20.0f, 0.0f);
		add_box(t, { -20.0f, 0.0f, 2.0f }, { 20.0f, 3.0f, 4.0f });
		Rig r = rig_of(t, params_with(shipped_tuning()));
		SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f });
		run(*r.motor, s, 60, [&](Tick tick) { return move_command(tick, kAxisMax, 0, 0); });
		const std::vector<SoldierState> push = run(*r.motor, s, 60, [&](Tick tick) { return move_command(tick, kAxisMax, 0, 0); });
		float zlo = 1e9f, zhi = -1e9f, ylo = 1e9f, yhi = -1e9f;
		for (const SoldierState &e : push) {
			zlo = std::min(zlo, e.position[2]);
			zhi = std::max(zhi, e.position[2]);
			ylo = std::min(ylo, e.position[1]);
			yhi = std::max(yhi, e.position[1]);
			CHECK(grounded(e));
		}
		std::printf("wall push: z %.6f..%.6f, y %.6f..%.6f, end speed %.6f\n", double(zlo), double(zhi), double(ylo), double(yhi),
				double(horizontal(s.velocity)));
		CHECK(zhi - zlo < 0.001f);
		CHECK(yhi < 0.001f);
		CHECK(zhi < 2.0f - 0.35f + 0.001f);
		CHECK(horizontal(s.velocity) < 0.01f);
	}

	TEST_CASE("sim.motor: pushing diagonally into a wall keeps a velocity parallel to it") {
		std::vector<StaticTriangle> t;
		add_floor(t, -40.0f, -40.0f, 40.0f, 40.0f, 0.0f);
		add_box(t, { 2.0f, 0.0f, -40.0f }, { 4.0f, 3.0f, 40.0f });
		Rig r = rig_of(t, instant_params());

		SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, -20.0f }, 8192);
		const std::vector<SoldierState> trace = run(*r.motor, s, 120, [&](Tick tick) { return move_command(tick, kAxisMax, 0, 8192); });
		const SoldierState &e = trace.back();
		std::printf("diagonal wall: x %.5f, v (%.6f, %.6f, %.6f)\n", double(e.position[0]), double(e.velocity[0]), double(e.velocity[1]),
				double(e.velocity[2]));
		CHECK(e.position[0] < 2.0f - 0.35f + 0.001f);
		CHECK(std::fabs(e.velocity[0]) <= 1e-3f);
		CHECK(e.velocity[2] > 2.0f);
	}

	TEST_CASE("sim.motor: walking off 0.4 m stays grounded (ground hugging), off 0.6 m goes InAir") {
		for (const float drop : { 0.4f, 0.6f }) {
			std::vector<StaticTriangle> t;
			add_floor(t, -20.0f, -20.0f, 20.0f, 4.0f, 0.0f);
			add_floor(t, -20.0f, 4.0f, 20.0f, 30.0f, -drop);
			add_quad(t, { -20.0f, 0.0f, 4.0f }, { 20.0f, 0.0f, 4.0f }, { 20.0f, -drop, 4.0f }, { -20.0f, -drop, 4.0f });
			Rig r = rig_of(t, instant_params());
			SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f });
			const std::vector<SoldierState> trace = run(*r.motor, s, 120, [&](Tick tick) { return move_command(tick, kAxisMax, 0, 0); });
			bool air = false;
			for (const SoldierState &e : trace) {
				air = air || !grounded(e);
			}
			std::printf("walk off %.1f m: airborne seen %d, end y %.4f z %.4f\n", double(drop), air ? 1 : 0, double(s.position[1]), double(s.position[2]));
			CHECK(air == (drop > 0.5f));

			size_t at_floor = 0;
			for (size_t i = trace.size() - 20; i < trace.size(); ++i) {
				CHECK(std::fabs(trace[i].position[1] + drop) < 0.005f);
				at_floor += std::fabs(trace[i].position[1] + drop) < 1e-4f ? 1 : 0;
				CHECK(grounded(trace[i]));
			}
			CHECK(at_floor >= 18);
		}
	}

	TEST_CASE("sim.motor: a 1.5 s slide down a 55 degree bank lands without damage and never enters Falling") {
		std::vector<StaticTriangle> t;

		const float tan55 = std::tan(55.0f * kPi / 180.0f);
		const float run_z = 10.0f / tan55;
		add_floor(t, -20.0f, run_z, 20.0f, 40.0f, 0.0f);
		add_quad(t, { -20.0f, 10.0f, 0.0f }, { 20.0f, 10.0f, 0.0f }, { 20.0f, 0.0f, run_z }, { -20.0f, 0.0f, run_z });
		Rig r = rig_of(t, params_with(shipped_tuning()));
		SoldierState s = r.motor->spawn_state({ 0.0f, 10.0f - 1.0f * tan55 + 0.3f, 1.0f }, 0, 1, 100, false);
		const std::vector<SoldierState> trace = run(*r.motor, s, 240, [&](Tick tick) { return idle_command(tick, 0, 0, Pose::Stand); });
		float fastest = 0.0f;
		bool falling = false, steep = false, damaged = false;
		size_t landed_at = 0;
		for (size_t i = 0; i < trace.size(); ++i) {
			fastest = std::min(fastest, trace[i].velocity[1]);
			falling = falling || trace[i].mode == MoveMode::Falling;
			steep = steep || (trace[i].flags & soldier_flags::kSteepGround) != 0;
			damaged = damaged || (trace[i].events & soldier_events::kDamaged) != 0;
			if (landed_at == 0 && grounded(trace[i]) && trace[i].position[1] < 0.01f) {
				landed_at = i;
			}
		}
		std::printf("55 deg slide: down in %zu ticks, fastest v_y %.3f m/s, steep seen %d, landing impact %.3f\n", landed_at + 1, double(fastest), steep ? 1 : 0,
				double(trace[landed_at].impact_speed));
		CHECK(steep);
		CHECK_FALSE(falling);
		CHECK_FALSE(damaged);
		CHECK(landed_at > 60);
		CHECK(fastest > -13.9f);
		CHECK(s.health == 100.0f);
		CHECK(grounded(s));
	}

	TEST_CASE("sim.motor: a jump under a 2.0 m ceiling turns down on the contact tick") {
		std::vector<StaticTriangle> t;
		add_floor(t, -20.0f, -20.0f, 20.0f, 20.0f, 0.0f);
		add_box(t, { -20.0f, 2.0f, -20.0f }, { 20.0f, 2.2f, 20.0f });
		Rig r = rig_of(t, params_with(shipped_tuning()));
		SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f });
		const Tick jump = s.tick + 1;
		const std::vector<SoldierState> trace = run(*r.motor, s, 60, [&](Tick tick) { return move_command(tick, 0, 0, 0, Pose::Stand, tick == jump ? buttons::kJump : 0); });
		size_t top = 0;
		for (size_t i = 1; i < trace.size(); ++i) {
			if (trace[i].position[1] > trace[top].position[1]) {
				top = i;
			}
		}
		size_t landed = 0;
		while (landed < trace.size() && !(landed > 0 && grounded(trace[landed]))) {
			++landed;
		}
		std::printf("ceiling jump: top %.4f m at tick %zu, v_y there %.4f, landed at tick %zu\n", double(trace[top].position[1]), top + 1,
				double(trace[top].velocity[1]), landed + 1);
		CHECK(trace[top].position[1] < 0.2f + 0.001f);
		CHECK(trace[top].velocity[1] <= 0.0f);
		CHECK(trace[top].mode == MoveMode::InAir);
		CHECK(landed < 25);
	}

	TEST_CASE("sim.motor: standing up under a low ceiling is refused (kStandBlocked) until there is room") {
		std::vector<StaticTriangle> t;
		add_floor(t, -20.0f, -20.0f, 20.0f, 40.0f, 0.0f);
		add_box(t, { -20.0f, 1.5f, 5.0f }, { 20.0f, 1.7f, 15.0f });
		Rig r = rig_of(t, instant_params());
		SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f });
		run(*r.motor, s, 40, [&](Tick tick) { return idle_command(tick, 0, 0, Pose::Crouch); });
		REQUIRE(s.pose == Pose::Crouch);

		for (int i = 0; i < 600 && s.position[2] < 10.0f; ++i) {
			r.motor->step(s, move_command(s.tick + 1, kAxisMax, 0, 0, Pose::Crouch));
		}
		run(*r.motor, s, 20, [&](Tick tick) { return idle_command(tick, 0, 0, Pose::Crouch); });
		const std::vector<SoldierState> refused = run(*r.motor, s, 30, [&](Tick tick) { return idle_command(tick, 0, 0, Pose::Stand); });
		CHECK((refused[0].events & soldier_events::kPoseRefused) != 0);
		CHECK((refused[1].events & soldier_events::kPoseRefused) == 0);
		for (const SoldierState &e : refused) {
			CHECK((e.flags & soldier_flags::kStandBlocked) != 0);
			CHECK(e.pose == Pose::Crouch);
			CHECK(e.target_pose == Pose::Crouch);
		}

		const std::vector<SoldierState> out = run(*r.motor, s, 240, [&](Tick tick) { return move_command(tick, kAxisMax, 0, 0, Pose::Stand); });
		size_t started = 0;
		while (started < out.size() && (out[started].events & soldier_events::kPoseStarted) == 0) {
			++started;
		}
		REQUIRE(started < out.size());
		std::printf("stand-blocked: stand starts at z %.3f (the ceiling ends at 15 + radius)\n", double(out[started].position[2]));
		CHECK(out[started].position[2] > 15.0f);
		CHECK(s.pose == Pose::Stand);
		CHECK((s.flags & soldier_flags::kStandBlocked) == 0);
	}

	TEST_CASE("sim.motor: prone needs the footprint free; a prone soldier cannot turn its body into a wall") {
		std::vector<StaticTriangle> t;
		add_floor(t, -20.0f, -20.0f, 20.0f, 20.0f, 0.0f);
		add_box(t, { -20.0f, 0.0f, 1.0f }, { 20.0f, 2.0f, 3.0f });
		Rig r = rig_of(t, instant_params());

		SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f }, 0);
		std::vector<SoldierState> trace = run(*r.motor, s, 5, [&](Tick tick) { return idle_command(tick, 0, 0, Pose::Prone); });
		CHECK((trace[0].events & soldier_events::kPoseRefused) != 0);
		CHECK(s.pose == Pose::Stand);

		s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f }, 32768);
		trace = run(*r.motor, s, 5, [&](Tick tick) { return idle_command(tick, 32768, 0, Pose::Prone); });
		CHECK((trace[0].events & soldier_events::kPoseRefused) != 0);
		s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f }, 16384);
		trace = run(*r.motor, s, 60, [&](Tick tick) { return idle_command(tick, 16384, 0, Pose::Prone); });
		CHECK((trace[0].events & soldier_events::kPoseStarted) != 0);
		CHECK(s.pose == Pose::Prone);

		run(*r.motor, s, 5, [&](Tick tick) { return idle_command(tick, 0, 0, Pose::Prone); });
		CHECK(s.yaw == 16384);
		run(*r.motor, s, 5, [&](Tick tick) { return idle_command(tick, 49152, 0, Pose::Prone); });
		CHECK(s.yaw == 49152);
	}

	TEST_CASE("sim.motor: the shipped motor_tuning.cfg parses and names every key; format / parse round trip; errors") {
		const std::string text = read_text(OPENBF3_MOTOR_TUNING_CFG);
		const MotorTuning shipped = shipped_tuning();
		CHECK(shipped == MotorTuning());

		const std::string all = format_motor_tuning(MotorTuning());
		size_t keys = 0;
		for (size_t at = 0; at < all.size();) {
			const size_t end = all.find('\n', at);
			const std::string line = all.substr(at, end - at);
			const std::string key = line.substr(0, line.find(' '));
			CHECK_MESSAGE(text.find("\n" + key + " = ") != std::string::npos, key);
			++keys;
			at = end + 1;
		}
		CHECK(keys == 19);

		MotorTuning t;
		t.gravity = 9.80665f;
		t.reference_hz = 33.3f;
		t.acceleration_model = GainModel::Linear;
		t.deceleration_model = GainModel::Instant;
		t.sprint_model = GainModel::Linear;
		t.air_control_scale = 0.25f;
		t.transition_uses_slower_pose = false;
		t.jump_penalty_scales_height = false;
		t.sprint_stands_up = false;
		t.prone_footprint_check = false;
		t.prone_footprint_height = 0.4f;
		t.character_padding = 0.03f;
		t.predictive_contact_distance = 0.15f;
		t.penetration_recovery_speed = 0.5f;
		t.pose_change_max_penetration = 0.02f;
		t.max_collision_iterations = 7;
		t.max_constraint_iterations = 20;
		t.enhanced_internal_edge_removal = false;
		t.min_landing_speed = 0.75f;
		core::Result<MotorTuning> back = parse_motor_tuning(format_motor_tuning(t));
		REQUIRE(back.ok());
		CHECK(*back == t);

		core::Result<MotorTuning> spaced = parse_motor_tuning("# c\r\n\r\n  gravity=9.5   # trailing\r\n\tsprint_model =\tinstant\r\n");
		REQUIRE(spaced.ok());
		CHECK(spaced->gravity == 9.5f);
		CHECK(spaced->sprint_model == GainModel::Instant);
		CHECK(parse_motor_tuning("").ok());
		const core::Result<MotorTuning> large = parse_motor_tuning(std::string(kMaxMotorTuningBytes + 1, '#'));
		REQUIRE_FALSE(large.ok());
		CHECK(large.error().message ==
				"motor tuning: " + std::to_string(kMaxMotorTuningBytes + 1) + " bytes (limit " +
						std::to_string(kMaxMotorTuningBytes) + ")");
		const core::Result<MotorTuning> tall = parse_motor_tuning(std::string(kMaxMotorTuningLines, '\n'));
		REQUIRE_FALSE(tall.ok());
		CHECK(tall.error().message ==
				"motor tuning: " + std::to_string(kMaxMotorTuningLines + 1) + " lines (limit " +
						std::to_string(kMaxMotorTuningLines) + ")");
		CHECK(parse_motor_tuning(std::string(kMaxMotorTuningLines - 1, '\n')).ok());

		const char *bad[] = { "gravity = 9.81\nnope = 1\n", "gravity = abc\n", "gravity = 9.81 m\n", "gravity = 1e30\n", "gravity = nan\n", "gravity\n",
			"gravity = 9\ngravity = 9\n", "acceleration_model = quadratic\n", "sprint_stands_up = yes\n", "max_collision_iterations = -1\n",
			"max_collision_iterations = 0\n", "character_padding = 0\n", " = 3\n" };
		for (const char *b : bad) {
			const core::Result<MotorTuning> r = parse_motor_tuning(b);
			CHECK_MESSAGE(!r.ok(), b);
			if (!r.ok()) {
				CHECK(r.error().message.find("line") != std::string::npos);
			}
		}

		std::mt19937 rng(77u);
		for (int i = 0; i < 2000; ++i) {
			std::string m = text;
			const int edits = 1 + int(rng() % 8);
			for (int e = 0; e < edits && !m.empty(); ++e) {
				m[rng() % m.size()] = char(rng() & 0xFF);
			}
			(void)parse_motor_tuning(m);
			std::string junk(size_t(rng() % 200), '\0');
			for (char &c : junk) {
				c = char(rng() & 0xFF);
			}
			(void)parse_motor_tuning(junk);
		}
	}

	TEST_CASE("sim.motor: make_motor_params from a synthetic SoldierDef; motor_params_hash covers every tuning key") {
		const MotorParams p = params_with(MotorTuning());
		CHECK(p.radius == 0.35f);
		CHECK(p.jump_height == 0.6f);
		CHECK(p.jump_penalty_ticks == 60);
		CHECK(p.immortal_ticks == 120);
		CHECK(p.free_fall_velocity == 16.0f);
		CHECK(p.allowed_distance_from_ground == 0.5f);
		CHECK(p.ground_hugging);
		CHECK(p.fall_damage_vertical.count == 5);
		CHECK(eval(p.fall_damage_vertical, 13.9f) == 0.0f);
		CHECK(eval(p.fall_damage_vertical, 14.0f) == 20.0f);
		CHECK(eval(p.fall_damage_vertical, 18.0f) == doctest::Approx(30.0f));
		CHECK(eval(p.fall_damage_vertical, 99.0f) == 100.0f);
		const PoseParams &stand = p.poses[size_t(Pose::Stand)];
		const PoseParams &crouch = p.poses[size_t(Pose::Crouch)];
		const PoseParams &prone = p.poses[size_t(Pose::Prone)];
		CHECK(stand.transition_ticks == std::array<uint16_t, 3>{ 0, 18, 42 });
		CHECK(crouch.transition_ticks == std::array<uint16_t, 3>{ 18, 0, 30 });
		CHECK(prone.transition_ticks == std::array<uint16_t, 3>{ 42, 63, 0 });
		CHECK(stand.on_ground.velocity == 4.0f);
		CHECK(stand.on_ground.sprint_multiplier == 1.625f);
		CHECK(sprint_speed(p) == doctest::Approx(synthetic_soldier().sprint_speed().value_or(-1.0f)));
		CHECK(crouch.on_ground.velocity == 2.0f);
		CHECK(prone.on_ground.velocity == 0.9f);
		CHECK(stand.on_ground.acceleration_factor == doctest::Approx(1.0 - std::pow(0.65, 0.5)).epsilon(1e-6));
		CHECK(stand.on_ground.deceleration_factor == doctest::Approx(15.0f / 60.0f).epsilon(1e-6));
		CHECK(stand.on_ground.sprint_factor == doctest::Approx(1.0 - std::pow(0.75, 0.5)).epsilon(1e-6));
		CHECK(stand.in_air.velocity == 6.0f);
		CHECK(stand.in_air.deceleration_factor == 0.0f);
		CHECK(prone.box_min_expand == bf3::core::Vec3{ 0.3f, 0.0f, 1.3f });

		const uint64_t base = motor_params_hash(p);
		CHECK(base == motor_params_hash(params_with(MotorTuning())));
		const std::string text = format_motor_tuning(MotorTuning());
		size_t changed = 0, keys = 0;
		for (size_t at = 0; at < text.size();) {
			const size_t end = text.find('\n', at);
			const std::string line = text.substr(at, end - at);
			at = end + 1;
			const std::string key = line.substr(0, line.find(' '));
			const std::string value = line.substr(line.find('=') + 2);
			std::string other;
			if (value == "true" || value == "false") {
				other = value == "true" ? "false" : "true";
			} else if (value == "linear" || value == "instant" || value == "fraction_per_reference_tick") {
				other = value == "linear" ? "instant" : "linear";
			} else if (key == "max_collision_iterations" || key == "max_constraint_iterations") {
				other = "9";
			} else {
				other = std::to_string(std::stof(value) * 0.9f);
			}
			core::Result<MotorTuning> t = parse_motor_tuning(key + " = " + other + "\n");
			REQUIRE_MESSAGE(t.ok(), key);
			++keys;
			changed += motor_params_hash(params_with(*t)) != base ? 1 : 0;
		}
		CHECK(changed == keys);

		gameplay::SoldierDef d = synthetic_soldier();
		d.states.erase(d.states.begin());
		CHECK_FALSE(make_motor_params(d).ok());
		d = synthetic_soldier();
		d.fall_damage_vertical.clear();
		CHECK_FALSE(make_motor_params(d).ok());
		d = synthetic_soldier();
		d.poses.pop_back();
		CHECK_FALSE(make_motor_params(d).ok());
		d = synthetic_soldier();
		d.radius = std::nanf("");
		CHECK_FALSE(make_motor_params(d).ok());
		d = synthetic_soldier();
		d.fall_damage_vertical.resize(9);
		CHECK_FALSE(make_motor_params(d).ok());
	}

	TEST_CASE("sim.motor: a fresh motor's first step equals a used motor's; sequence and flags never change a state") {
		const std::vector<StaticTriangle> t = flat_world();
		Rig used = rig_of(t, params_with(shipped_tuning()));

		SoldierState warm = at_rest(*used.motor, { 5.0f, 0.0f, 5.0f });
		run(*used.motor, warm, 200, [&](Tick tick) { return move_command(tick, kAxisMax, 20, uint16_t(tick * 97), Pose::Stand, tick % 50 == 0 ? buttons::kJump : 0); });
		SoldierState a = used.motor->spawn_state({ -3.0f, 0.02f, 1.0f }, 1234, 3, 77, false);
		SoldierState b = a;
		Rig fresh = rig_of(t, params_with(shipped_tuning()));
		for (int i = 0; i < 120; ++i) {
			Command c = move_command(a.tick + 1, int8_t(i % 3 == 0 ? 127 : -50), int8_t(i % 5), uint16_t(1234 + i * 40), i > 60 ? Pose::Crouch : Pose::Stand,
					i == 30 ? buttons::kJump : 0);
			Command c2 = c;
			c2.sequence = 999999u - uint32_t(i);
			c2.flags = command_flags::kRepeated | command_flags::kLocalSource;
			used.motor->step(a, c);
			fresh.motor->step(b, c2);
			REQUIRE(soldier_state_hash(a) == soldier_state_hash(b));
		}
		CHECK(a == b);
	}

	TEST_CASE("sim.motor: a refused pose leaves the next step as a fresh motor's (the fit check is on the CollisionWorld)") {
		std::vector<StaticTriangle> t;
		add_floor(t, 1.0f, 1.0f, 60.0f, 60.0f, 0.0f);
		add_box(t, { 1.0f, 1.5f, 10.0f }, { 60.0f, 1.7f, 30.0f });
		Rig a = rig_of(t, instant_params());
		Rig b = rig_of(t, instant_params());
		SoldierState s = at_rest(*a.motor, { 20.0f, 0.0f, 5.0f });
		run(*a.motor, s, 40, [&](Tick tick) { return idle_command(tick, 0, 0, Pose::Crouch); });
		for (int i = 0; i < 600 && s.position[2] < 20.0f; ++i) {
			a.motor->step(s, move_command(s.tick + 1, kAxisMax, 0, 0, Pose::Crouch));
		}

		a.motor->step(s, move_command(s.tick + 1, kAxisMax, 0, 0, Pose::Stand));
		REQUIRE((s.events & soldier_events::kPoseRefused) != 0);
		SoldierState sa = s, sb = s;
		const Command next = move_command(s.tick + 1, kAxisMax, 0, 0, Pose::Stand);
		a.motor->step(sa, next);
		b.motor->step(sb, next);
		CHECK(soldier_state_hash(sa) == soldier_state_hash(sb));
	}

	TEST_CASE("sim.motor: determinism: two worlds, 10,000 steps of a busy course, equal hash every tick; save / restore") {
		const std::vector<StaticTriangle> t = course_world();
		Rig a = rig_of(t, params_with(shipped_tuning()));
		Rig b = rig_of(t, params_with(shipped_tuning()));
		SoldierState sa = a.motor->spawn_state({ 30.0f, 0.02f, 30.0f }, 0, 1, 10, true);
		SoldierState sb = sa;
		std::mt19937 rng(20261015u);
		std::vector<Command> log;
		uint64_t chain = 0;
		std::array<uint32_t, kMoveModeCount> modes{};
		std::array<uint32_t, kPoseCount> poses{};
		uint32_t jumps = 0, landings = 0, refused = 0;
		Vec3 lo = sa.position, hi = sa.position;
		const auto start = std::chrono::steady_clock::now();
		for (int i = 0; i < 10000; ++i) {
			const Command c = busy_command(rng, sa.tick + 1);
			log.push_back(c);
			a.motor->step(sa, c);
			b.motor->step(sb, c);
			REQUIRE(soldier_state_hash(sa) == soldier_state_hash(sb));
			chain = chain * 0x100000001B3ull ^ soldier_state_hash(sa);
			++modes[size_t(sa.mode)];
			++poses[size_t(sa.pose)];
			jumps += (sa.events & soldier_events::kJumped) != 0 ? 1 : 0;
			landings += (sa.events & soldier_events::kLanded) != 0 ? 1 : 0;
			refused += (sa.events & soldier_events::kPoseRefused) != 0 ? 1 : 0;
			for (int k = 0; k < 3; ++k) {
				lo[size_t(k)] = std::min(lo[size_t(k)], sa.position[size_t(k)]);
				hi[size_t(k)] = std::max(hi[size_t(k)], sa.position[size_t(k)]);
			}
		}
		std::printf("busy course: modes ground %u jump %u air %u fall %u dead %u; poses %u/%u/%u; %u jumps, %u landings, %u refusals; "
					"x %.1f..%.1f y %.2f..%.2f z %.1f..%.1f\n",
				modes[0], modes[1], modes[2], modes[3], modes[8], poses[0], poses[1], poses[2], jumps, landings, refused, double(lo[0]), double(hi[0]),
				double(lo[1]), double(hi[1]), double(lo[2]), double(hi[2]));
		CHECK(modes[size_t(MoveMode::Dead)] == 0);
		CHECK(jumps > 20);
		CHECK(poses[size_t(Pose::Prone)] > 1000);
		CHECK(hi[1] > 0.5f);
		const double us = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / 20000.0;
		std::printf("determinism: 10,000 steps, chain %016llx, %.1f us per step (noisy: other builds run on this machine)\n",
				static_cast<unsigned long long>(chain), us);
		CHECK(chain == busy_course_chain());

		SoldierState s = a.motor->spawn_state({ 30.0f, 0.02f, 30.0f }, 0, 1, 10, true);
		for (int i = 0; i < 300; ++i) {
			a.motor->step(s, log[size_t(i)]);
		}
		const SoldierState saved = s;
		std::vector<uint64_t> first;
		for (int i = 300; i < 600; ++i) {
			a.motor->step(s, log[size_t(i)]);
			first.push_back(soldier_state_hash(s));
		}
		s = saved;
		for (int i = 300; i < 600; ++i) {
			b.motor->step(s, log[size_t(i)]);
			REQUIRE(soldier_state_hash(s) == first[size_t(i - 300)]);
		}
	}

	TEST_CASE("sim.motor: determinism across processes (the busy course's hash chain in a child process)") {
		wchar_t exe[1024] = {};
		REQUIRE(GetModuleFileNameW(nullptr, exe, 1024) > 0);
		const std::wstring command = L"\"\"" + std::wstring(exe) + L"\" --test-case=\"sim.motor: busy course chain (child)\" --no-version 2>&1\"";
		FILE *pipe = _wpopen(command.c_str(), L"r");
		REQUIRE(pipe != nullptr);
		std::string out;
		char buffer[512];
		while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) {
			out += buffer;
		}
		const int rc = _pclose(pipe);
		const size_t at = out.find("BUSY CHAIN ");
		REQUIRE_MESSAGE(at != std::string::npos, out);
		const unsigned long long child = std::strtoull(out.c_str() + at + 11, nullptr, 16);
		std::printf("child process chain %016llx (rc %d)\n", child, rc);
		CHECK(rc == 0);
		CHECK(child == static_cast<unsigned long long>(busy_course_chain()));
	}

	TEST_CASE("sim.motor: busy course chain (child)") {
		std::printf("BUSY CHAIN %016llx\n", static_cast<unsigned long long>(busy_course_chain()));
	}

	TEST_CASE("sim.motor: interleaving: one motor stepping soldiers in turn gives each its isolated run") {
		const std::vector<StaticTriangle> t = course_world();
		const MotorParams params = params_with(shipped_tuning());
		Rig shared = rig_of(t, params);
		constexpr int kSoldiers = 8;
		std::vector<std::unique_ptr<SoldierMotor>> own;
		std::vector<SoldierState> together, alone;
		std::vector<std::mt19937> rngs;
		for (int i = 0; i < kSoldiers; ++i) {
			own.push_back(std::make_unique<SoldierMotor>());
			REQUIRE(own.back()->init(*shared.world, params).ok());

			const Vec3 at = { 12.0f + 5.0f * float(i), i % 3 == 0 ? 3.0f : 0.02f, 8.0f + 3.0f * float(i % 4) };
			together.push_back(shared.motor->spawn_state(at, uint16_t(i * 8000), uint32_t(i + 1), 50, false));
			alone.push_back(together.back());
			rngs.emplace_back(1000u + uint32_t(i));
		}
		std::vector<std::mt19937> rngs2 = rngs;
		for (int tick = 0; tick < 1200; ++tick) {
			for (int i = 0; i < kSoldiers; ++i) {
				Command c = busy_command(rngs[size_t(i)], together[size_t(i)].tick + 1);
				shared.motor->step(together[size_t(i)], c);
				Command c2 = busy_command(rngs2[size_t(i)], alone[size_t(i)].tick + 1);
				c2.sequence += 17;
				c2.flags = command_flags::kRepeated;
				own[size_t(i)]->step(alone[size_t(i)], c2);
				REQUIRE_MESSAGE(soldier_state_hash(together[size_t(i)]) == soldier_state_hash(alone[size_t(i)]), "soldier " << i << " tick " << tick);
			}
		}
		std::set<int> poses, modes;
		for (const SoldierState &s : together) {
			poses.insert(int(s.pose));
			modes.insert(int(s.mode));
		}
		std::printf("interleaving: 8 soldiers x 1200 ticks equal; end poses %zu kinds, modes %zu kinds\n", poses.size(), modes.size());
	}

	TEST_CASE("sim.motor: hostile states only advance the tick; unknown enum values do not crash") {
		Rig r = rig_of(flat_world(), instant_params());
		SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, 0.0f });
		for (int k = 0; k < 6; ++k) {
			SoldierState h = s;
			switch (k) {
				case 0:
					h.position[1] = std::nanf("");
					break;
				case 1:
					h.velocity[0] = INFINITY;
					break;
				case 2:
					h.position[0] = 1e30f;
					break;
				case 3:
					h.pose = Pose(7);
					break;
				case 4:
					h.target_pose = Pose(200);
					break;
				case 5:
					h.velocity[2] = -1e9f;
					break;
			}
			const SoldierState before = h;
			r.motor->step(h, move_command(h.tick + 1, kAxisMax, 0, 0, Pose(9), 0xFFFFFFu));
			CHECK(h.tick == before.tick + 1);
			CHECK(std::memcmp(&h.position, &before.position, sizeof(Vec3)) == 0);
		}

		SoldierState q = s;
		Command c = move_command(q.tick + 1, -128, -128, 0, Pose(3));
		r.motor->step(q, c);
		CHECK(q.pose == Pose::Stand);
		CHECK(horizontal(q.velocity) == doctest::Approx(4.0f * 0.75f).epsilon(1e-4));
	}

	TEST_CASE("sim.motor: PredictionRing find / newest_at_or_below / discard_after, at the ring's wrap") {
		for (const uint32_t capacity : { 128u, 100u, 1u }) {
			PredictionRing ring(capacity);
			CHECK(ring.capacity() == capacity);
			CHECK(ring.find(0) == nullptr);
			CHECK(ring.newest_at_or_below(1000) == nullptr);
			const auto put = [&](Tick p_tick) {
				PredictionEntry e;
				e.command.tick = p_tick;
				e.state.tick = p_tick;
				e.sent = true;
				ring.put(e);
			};
			put(5);
			CHECK(ring.find(5) != nullptr);
			CHECK(ring.find(5 + capacity) == nullptr);
			put(5 + capacity);
			CHECK(ring.find(5) == nullptr);
			CHECK(ring.find(5 + capacity) != nullptr);
			ring.clear();
			CHECK(ring.find(5 + capacity) == nullptr);
			if (capacity < 16) {
				continue;
			}

			const Tick lo = capacity - 8, hi = capacity + 7;
			for (Tick t = lo; t <= hi; ++t) {
				put(t);
			}
			for (Tick t = lo; t <= hi; ++t) {
				REQUIRE(ring.find(t) != nullptr);
				CHECK(ring.find(t)->state.tick == t);
			}
			CHECK(ring.newest_at_or_below(hi + 50)->state.tick == hi);
			CHECK(ring.newest_at_or_below(lo)->state.tick == lo);
			CHECK(ring.newest_at_or_below(lo - 1) == nullptr);
			CHECK(ring.newest_at_or_below(hi + capacity) == nullptr);
			ring.discard_after(capacity + 2);
			CHECK(ring.find(capacity + 2) != nullptr);
			CHECK(ring.find(capacity + 3) == nullptr);
			CHECK(ring.find(hi) == nullptr);
			CHECK(ring.find(lo) != nullptr);
			CHECK(ring.newest_at_or_below(hi)->state.tick == capacity + 2);
			ring.discard_after(0);
			CHECK(ring.newest_at_or_below(hi) == nullptr);

			put(0);
			CHECK(ring.newest_at_or_below(3)->state.tick == 0);
		}
	}

	TEST_CASE("sim.motor: catch_up from a mismatch, a forward and a backward reset, a 3 s stall and a spawn equals the server's stepping") {
		const std::vector<StaticTriangle> t = course_world();
		Rig server = rig_of(t, params_with(shipped_tuning()));
		Rig client = rig_of(t, params_with(shipped_tuning()));
		std::mt19937 rng(4242u);

		const SoldierState spawn = server.motor->spawn_state({ 30.0f, 0.02f, 30.0f }, 0, 1, 100, true);
		std::map<Tick, Command> sent;
		for (Tick tick = spawn.tick + 1; tick < spawn.tick + 600; ++tick) {
			Command c = busy_command(rng, tick);
			c.sequence = tick * 3;
			sent[tick] = c;
		}

		const auto server_run = [&](const SoldierState &p_from, Tick p_to, const std::set<Tick> &p_lost, const std::set<Tick> &p_unsent) {
			std::map<Tick, SoldierState> out;
			SoldierState s = p_from;
			Command last = hold_command(p_from);
			out[s.tick] = s;
			for (Tick tick = p_from.tick + 1; tick <= p_to; ++tick) {
				const bool have = sent.count(tick) != 0 && p_lost.count(tick) == 0 && p_unsent.count(tick) == 0;
				const Command c = have ? sent[tick] : repeated_command(last, tick);
				server.motor->step(s, c);
				out[tick] = s;
				last = c;
			}
			return out;
		};

		const auto client_ring = [&](Tick p_until, const std::set<Tick> &p_unsent) {
			PredictionRing ring(128);
			catch_up(*client.motor, spawn, ring, spawn.tick + 1);
			SoldierState s = spawn;
			for (Tick tick = spawn.tick + 1; tick < p_until; ++tick) {
				const bool real = p_unsent.count(tick) == 0;
				const Command c = real ? sent[tick] : repeated_command(ring.find(tick - 1)->command, tick);
				client.motor->step(s, c);
				ring.put({ c, s, real });
			}
			return ring;
		};
		const auto check_ring = [&](const PredictionRing &p_ring, Tick p_from, Tick p_until, const std::map<Tick, SoldierState> &p_server, const char *p_what) {
			for (Tick tick = p_from; tick < p_until; ++tick) {
				const PredictionEntry *e = p_ring.find(tick);
				REQUIRE_MESSAGE(e != nullptr, p_what << " tick " << tick);
				CHECK(e->command.tick == tick);
				CHECK(e->state.tick == tick);
				REQUIRE_MESSAGE(soldier_state_hash(e->state) == soldier_state_hash(p_server.at(tick)), p_what << " tick " << tick);
			}
		};

		SUBCASE("mismatch: the server lost three commands, the snapshot at T differs, catch_up(S, C) re-derives T..C-1") {
			const std::set<Tick> lost = { 140, 141, 142 };
			const Tick T = 150, C = 160;
			PredictionRing ring = client_ring(C, {});
			const std::map<Tick, SoldierState> srv = server_run(spawn, C - 1, lost, {});
			REQUIRE(soldier_state_hash(ring.find(T)->state) != soldier_state_hash(srv.at(T)));
			const CatchUpStats st = catch_up(*client.motor, srv.at(T), ring, C);
			CHECK(st.steps == C - 1 - T);
			CHECK(st.synthesized == 0);
			check_ring(ring, T, C, srv, "mismatch");
		}
		SUBCASE("forward clock reset: no entry at C - 1, the base fill synthesises the repeats the server runs") {
			const Tick C_old = 200, C_new = 230;
			const std::set<Tick> unsent = [&] {
				std::set<Tick> u;
				for (Tick tick = C_old; tick < C_new; ++tick) {
					u.insert(tick);
				}
				return u;
			}();
			PredictionRing ring = client_ring(C_old, {});
			REQUIRE(ring.find(C_new - 1) == nullptr);
			const PredictionEntry *base = ring.newest_at_or_below(C_new - 1);
			REQUIRE(base != nullptr);
			REQUIRE(base->state.tick == C_old - 1);
			const SoldierState from = base->state;
			const CatchUpStats st = catch_up(*client.motor, from, ring, C_new);
			CHECK(st.steps == C_new - C_old);
			CHECK(st.synthesized == C_new - C_old);
			const std::map<Tick, SoldierState> srv = server_run(spawn, C_new - 1, {}, unsent);
			check_ring(ring, C_old - 1, C_new, srv, "forward");
			CHECK_FALSE(ring.find(C_new - 1)->sent);
			CHECK(ring.find(C_new - 1)->command == repeated_command(sent[C_old - 1], C_new - 1));
		}
		SUBCASE("backward clock reset: the entries after the new C - 1 are dropped and re-predicted with the newer commands") {
			const Tick C_old = 260, C_new = 245;
			PredictionRing ring = client_ring(C_old, {});
			ring.discard_after(C_new - 1);
			CHECK(ring.find(C_new) == nullptr);
			REQUIRE(ring.find(C_new - 1) != nullptr);

			SoldierState s = ring.find(C_new - 1)->state;
			for (Tick tick = C_new; tick < C_old; ++tick) {
				Command c = busy_command(rng, tick);
				c.sequence = 100000 + tick;
				sent[tick] = c;
				client.motor->step(s, c);
				ring.put({ c, s, true });
			}
			const std::map<Tick, SoldierState> srv = server_run(spawn, C_old - 1, {}, {});
			check_ring(ring, C_old - 128, C_old, srv, "backward");
		}
		SUBCASE("a 3 s stall: the ring holds nothing near C - 1; catch_up from the snapshots recovers") {
			const Tick last_predicted = 199, C = 200 + 180;

			const std::set<Tick> unsent = [&] {
				std::set<Tick> u;
				for (Tick tick = last_predicted + 1; tick < C; ++tick) {
					u.insert(tick);
				}
				return u;
			}();
			PredictionRing ring = client_ring(last_predicted + 1, {});
			REQUIRE(ring.newest_at_or_below(C - 1) == nullptr);
			const std::map<Tick, SoldierState> srv = server_run(spawn, C + 20, {}, unsent);

			const CatchUpStats first = catch_up(*client.motor, srv.at(375), ring, C);
			CHECK(first.steps == 4);
			CHECK(ring.find(375)->command == hold_command(srv.at(375)));

			SoldierState s = ring.find(C - 1)->state;
			for (Tick tick = C; tick < C + 10; ++tick) {
				client.motor->step(s, sent[tick]);
				ring.put({ sent[tick], s, true });
			}
			catch_up(*client.motor, srv.at(385), ring, C + 10);
			check_ring(ring, 385, C + 10, srv, "stall, second snapshot");

			PredictionRing ring2 = client_ring(last_predicted + 1, {});
			catch_up(*client.motor, srv.at(150), ring2, C);
			check_ring(ring2, C - 128, C, srv, "stall from an old base");
		}
		SUBCASE("spawn: an own state with a newer life at the spawn tick N; the ring had the dead soldier's entries") {
			PredictionRing ring = client_ring(300, {});
			const SoldierState respawn = server.motor->spawn_state({ 40.0f, 0.02f, 20.0f }, 4000, 2, 290, true);

			std::map<Tick, SoldierState> srv;
			{
				SoldierState s = respawn;
				Command last = hold_command(respawn);
				srv[s.tick] = s;
				for (Tick tick = respawn.tick + 1; tick < 300; ++tick) {
					const Command c = sent[tick];
					server.motor->step(s, c);
					srv[tick] = s;
					last = c;
				}
				for (Tick tick = 300; tick < 306; ++tick) {
					const Command c = repeated_command(last, tick);
					server.motor->step(s, c);
					srv[tick] = s;
					last = c;
				}
			}
			catch_up(*client.motor, respawn, ring, 306);
			check_ring(ring, 290, 306, srv, "spawn");

			PredictionRing empty(128);
			std::map<Tick, SoldierState> hold;
			{
				SoldierState s = respawn;
				Command last = hold_command(respawn);
				hold[s.tick] = s;
				for (Tick tick = respawn.tick + 1; tick < 296; ++tick) {
					last = repeated_command(last, tick);
					server.motor->step(s, last);
					hold[tick] = s;
				}
			}
			const CatchUpStats st = catch_up(*client.motor, respawn, empty, 296);
			CHECK(st.synthesized == 5);
			check_ring(empty, 290, 296, hold, "spawn, hold");
			CHECK(empty.find(290)->command == hold_command(respawn));
		}
		SUBCASE("synthesised entries are re-derived from a changed prev") {
			PredictionRing ring = client_ring(150, {});
			catch_up(*client.motor, ring.find(149)->state, ring, 160);
			CHECK(ring.find(155)->command == repeated_command(sent[149], 155));

			Command changed = sent[149];
			changed.move_forward = int8_t(-changed.move_forward);
			changed.yaw = uint16_t(changed.yaw + 5000);
			SoldierState s = ring.find(148)->state;
			client.motor->step(s, changed);
			ring.put({ changed, s, true });
			catch_up(*client.motor, ring.find(148)->state, ring, 160);
			CHECK(ring.find(155)->command == repeated_command(changed, 155));
			CHECK(ring.find(149)->command == changed);
		}
		SUBCASE("a base at or past p_until only stores the base; a gap beyond a minute is bounded") {
			PredictionRing ring(128);
			const CatchUpStats none = catch_up(*client.motor, spawn, ring, spawn.tick);
			CHECK(none.steps == 0);
			CHECK(ring.find(spawn.tick) != nullptr);
			const auto start = std::chrono::steady_clock::now();
			const CatchUpStats bounded = catch_up(*client.motor, spawn, ring, spawn.tick + 4000000000u);
			const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
			CHECK(bounded.steps == 60u * kSimHz);
			CHECK(s < 5.0);
			REQUIRE(ring.find(spawn.tick + 4000000000u - 1) != nullptr);
			CHECK(ring.find(spawn.tick + 4000000000u - 1)->command.tick == spawn.tick + 4000000000u - 1);
		}
	}

	TEST_CASE("sim.motor: settle_spawn on synthetic points; place_spawn + idle ticks + judge_settle equals settle_spawn; stamp_spawn") {
		std::vector<StaticTriangle> t;
		add_floor(t, 1.0f, 1.0f, 61.0f, 61.0f, 0.0f);
		add_box(t, { 20.0f, 0.0f, 10.0f }, { 21.0f, 3.0f, 30.0f });
		add_box(t, { 40.0f, 0.0f, 40.0f }, { 50.0f, 0.5f, 50.0f });
		add_box(t, { 5.0f, 1.2f, 50.0f }, { 15.0f, 1.4f, 58.0f });
		Rig r = rig_of(t, params_with(shipped_tuning()));
		const float pad = r.motor->params().tuning.character_padding;
		struct Case {
			Vec3 at;
			bool ok;
			const char *what;
		};
		const Case cases[] = {
			{ { 10.0f, 0.0f, 10.0f }, true, "on the floor" },
			{ { 10.0f, 0.4f, 12.0f }, true, "40 cm above the floor" },
			{ { 10.0f, -0.3f, 14.0f }, true, "30 cm below the floor" },
			{ { 19.85f, 0.0f, 20.0f }, true, "inside the wall's reach (shifted out)" },
			{ { 45.0f, 0.45f, 45.0f }, true, "on the platform, a little low" },
			{ { 10.0f, 0.0f, 54.0f }, false, "under the crawl space" },
			{ { 10.0f, 5.0f, 30.0f }, false, "no floor within 2 m below" },
		};
		for (const Case &c : cases) {
			SpawnPoint p;
			p.position = c.at;
			p.yaw = 12345;
			p.index = 7;
			const SettleResult full = settle_spawn(*r.motor, *r.world, p, 3, 500);
			std::printf("settle %s: ok %d (%s) lift %.3f shift %.3f gap %.4f\n", c.what, full.ok ? 1 : 0, full.failure.c_str(), double(full.lift), double(full.shift),
					double(full.gap));
			CHECK_MESSAGE(full.ok == c.ok, c.what << ": " << full.failure);

			SettleResult parts = place_spawn(*r.motor, *r.world, p, 9, 77777);
			if (parts.failure.empty()) {
				for (uint32_t i = 0; i < SettleOptions().settle_ticks; ++i) {
					const SoldierState &s = parts.state;
					r.motor->step(parts.state, idle_command(s.tick + 1, s.yaw, s.pitch, s.target_pose));
				}
				judge_settle(*r.motor, *r.world, p, SettleOptions(), parts);
			}
			CHECK(parts.ok == full.ok);
			CHECK(parts.failure == full.failure);
			CHECK(std::memcmp(&parts.placed, &full.placed, sizeof(Vec3)) == 0);
			CHECK(std::memcmp(&parts.state.position, &full.state.position, sizeof(Vec3)) == 0);
			CHECK(parts.lift == full.lift);
			CHECK(parts.shift == full.shift);
			CHECK(parts.gap == full.gap);
			CHECK(parts.overlapping == full.overlapping);
			if (!c.ok) {
				continue;
			}
			CHECK(full.gap >= -1e-4f);
			CHECK(full.gap <= pad + 0.01f);
			CHECK_FALSE(full.overlapping);

			const SoldierState &s = full.state;
			CHECK(s.tick == 500);
			CHECK(s.life == 3);
			CHECK(s.yaw == 12345);
			CHECK(s.events == soldier_events::kSpawned);
			CHECK(s.protect_ticks == 120);
			CHECK((s.flags & soldier_flags::kSpawnProtected) != 0);
			CHECK((s.flags & soldier_flags::kGrounded) != 0);
			CHECK(s.air_ticks == 0);
			CHECK(s.impact_speed == 0.0f);
			CHECK(s.health == 100.0f);
			CHECK(hold_command(s).yaw == 12345);

			SoldierState next = s;
			r.motor->step(next, repeated_command(hold_command(s), 501));
			CHECK(next.tick == 501);
			CHECK(next.position == s.position);
			CHECK(next.protect_ticks == 119);
		}
	}

	TEST_CASE("sim.motor: choose_spawn: team, protection radius, priority, seeded pick") {
		std::vector<SpawnPoint> points;
		for (int i = 0; i < 6; ++i) {
			SpawnPoint p;
			p.position = { float(i) * 20.0f, 0.0f, 0.0f };
			p.team = i == 0 ? 1 : (i == 1 ? 2 : 0);
			p.priority = i == 5 ? 0.5f : 1.0f;
			p.index = uint32_t(i);
			points.push_back(p);
		}

		std::set<size_t> picks;
		for (uint64_t seed = 0; seed < 200; ++seed) {
			const size_t k = choose_spawn(points, 2, {}, 10.0f, seed);
			REQUIRE(k < points.size());
			picks.insert(k);
		}
		CHECK(picks == std::set<size_t>{ 1, 2, 3, 4 });
		CHECK(choose_spawn(points, 2, {}, 10.0f, 5) == choose_spawn(points, 2, {}, 10.0f, 5));

		const std::vector<Vec3> live = { { 20.0f, 0.0f, 3.0f }, { 40.0f, 0.0f, 0.0f }, { 60.0f, 1.0f, 0.0f }, { 85.0f, 0.0f, 0.0f } };
		CHECK(choose_spawn(points, 2, live, 10.0f, 1) == 5);
		CHECK(choose_spawn(points, 2, live, 1.0f, 1) != 5);
		CHECK(choose_spawn({}, 1, {}, 10.0f, 1) == SIZE_MAX);
		const std::vector<Vec3> all = { { 0, 0, 0 }, { 20, 0, 0 }, { 40, 0, 0 }, { 60, 0, 0 }, { 80, 0, 0 }, { 100, 0, 0 } };
		CHECK(choose_spawn(points, 1, all, 10.0f, 1) == SIZE_MAX);
	}

	TEST_CASE("sim.motor: find_clear_heading and find_drop_spot on a synthetic world") {
		std::vector<StaticTriangle> t;
		add_floor(t, 1.0f, 1.0f, 61.0f, 61.0f, 0.0f);
		add_box(t, { 1.0f, 0.0f, 33.0f }, { 61.0f, 3.0f, 34.0f });
		add_box(t, { 33.0f, 0.0f, 1.0f }, { 34.0f, 3.0f, 33.0f });
		add_ramp(t, 1.0f, 33.0f, 5.0f, 0.0f, 10.0f, 10.0f, 2.0f);
		add_box(t, { 40.0f, 6.0f, 40.0f }, { 61.0f, 6.2f, 61.0f });
		Rig r = rig_of(t, params_with(shipped_tuning()));
		const Vec3 feet = { 30.0f, 0.0f, 30.0f };
		const std::optional<uint16_t> yaw = find_clear_heading(*r.motor, *r.world, feet, 20.0f);
		REQUIRE(yaw.has_value());
		const float a = yaw_radians(*yaw);
		std::printf("clear heading %.1f deg\n", double(a) * 180.0 / 3.14159265);

		const Vec3 end = { feet[0] + 20.0f * std::sin(a), 0.0f, feet[2] + 20.0f * std::cos(a) };
		CHECK(end[2] < 33.0f - 0.35f);
		CHECK(end[0] < 33.0f - 0.35f);
		CHECK(end[0] > 1.0f);

		SoldierState s = at_rest(*r.motor, feet, *yaw);
		run(*r.motor, s, 300, [&](Tick tick) { return move_command(tick, kAxisMax, 0, *yaw); });
		CHECK(horizontal(s.velocity) == doctest::Approx(4.0f).epsilon(0.01));
		CHECK(std::fabs(s.position[1]) < 1e-3f);

		CHECK_FALSE(find_clear_heading(*r.motor, *r.world, feet, 40.0f).has_value());

		CHECK_FALSE(find_clear_heading(*r.motor, *r.world, { 33.2f, 0.0f, 20.0f }, 5.0f).has_value());

		const std::optional<Vec3> drop = find_drop_spot(*r.motor, *r.world);
		REQUIRE(drop.has_value());
		std::printf("drop spot (%.2f, %.2f, %.2f)\n", double((*drop)[0]), double((*drop)[1]), double((*drop)[2]));

		CHECK((*drop)[0] == doctest::Approx(6.0f));
		CHECK((*drop)[2] == doctest::Approx(16.0f));
		CHECK((*drop)[1] == doctest::Approx(10.0f * std::tan(10.0f * kPi / 180.0f)).epsilon(1e-4));
		const bool under_roof = (*drop)[0] > 40.0f && (*drop)[2] > 40.0f;
		CHECK_FALSE(under_roof);
		CHECK_FALSE(find_drop_spot(*r.motor, *r.world, 50.0f, 0.0f).has_value());
		CHECK_FALSE(find_drop_spot(*r.motor, *r.world, std::nanf("")).has_value());

		SoldierState d = r.motor->spawn_state({ (*drop)[0], (*drop)[1] + 10.1f, (*drop)[2] }, 0, 1, 10, false);
		run(*r.motor, d, 200, [&](Tick tick) { return idle_command(tick, 0, 0, Pose::Stand); });
		CHECK(d.impact_speed == doctest::Approx(std::sqrt(2.0f * 9.81f * 10.1f)).epsilon(1e-4));
		CHECK(d.health < 81.0f);
	}

	TEST_CASE("sim.motor: to_spawn_points: order, yaw from the forward axis, team and priority") {
		core::level::LevelSpawns spawns;
		for (int i = 0; i < 4; ++i) {
			core::level::SpawnPointDef d;
			d.object = uint32_t(100 + i);
			d.transform.trans = { float(i), 60.0f, -float(i) };
			const float a = float(i) * kPi * 0.5f;
			d.transform.forward = { std::sin(a), 0.0f, std::cos(a) };
			d.team = i == 3 ? 2 : 0;
			d.priority = i == 2 ? 0.5f : 1.0f;
			spawns.points.push_back(d);
		}
		const std::vector<SpawnPoint> p = to_spawn_points(spawns);
		REQUIRE(p.size() == 4);
		CHECK(p[0].yaw == 0);
		CHECK(p[1].yaw == 16384);
		CHECK(p[2].yaw == 32768);
		CHECK(p[3].yaw == 49152);
		CHECK(p[3].team == 2);
		CHECK(p[2].priority == 0.5f);
		CHECK(p[1].index == 1);
		CHECK(p[2].position == Vec3{ 2.0f, 60.0f, -2.0f });
	}
	TEST_CASE("sim.motor: floor cracks, slopes by walls and edges (found on Metro): settle and the ground hug") {
		std::vector<StaticTriangle> t;

		add_floor(t, 1.0f, 1.0f, 30.0f, 61.0f, 0.0f);
		add_floor(t, 30.01f, 1.0f, 61.0f, 61.0f, 0.0f);
		add_ramp(t, 40.0f, 50.0f, 30.0f, 0.0f, 27.0f, 10.0f, 2.0f);
		add_box(t, { 43.65f, 0.0f, 30.0f }, { 44.0f, 8.0f, 42.0f });
		add_box(t, { 10.0f, 0.0f, 10.0f }, { 15.0f, 0.1f, 15.0f });
		Rig r = rig_of(t, params_with(shipped_tuning()));
		const float pad = r.motor->params().tuning.character_padding;
		const float tol = SettleOptions().hover_tolerance;
		const float slope_y = 5.0f * std::tan(27.0f * kPi / 180.0f);
		struct Case {
			Vec3 at;
			const char *what;
			bool shifted;
		};
		const Case cases[] = {
			{ { 30.005f, 0.0f, 20.0f }, "over the crack (the centre ray falls through; the rings find the floor)", true },
			{ { 44.35f, slope_y, 35.0f }, "on the slope, 0.35 m from the wall (lifts at a ring sample)", true },
			{ { 9.8f, 0.0f, 12.0f }, "at the slab's edge (rests on it: the drop gap is 0, the ray's 0.1 m)", false },
		};
		for (const Case &c : cases) {
			SpawnPoint p;
			p.position = c.at;
			const SettleResult s = settle_spawn(*r.motor, *r.world, p, 1, 100);
			std::printf("settle %s: ok %d (%s) lift %.3f shift %.3f gap %.5f, at (%.3f %.4f %.3f)\n", c.what, s.ok ? 1 : 0, s.failure.c_str(), double(s.lift),
					double(s.shift), double(s.gap), double(s.state.position[0]), double(s.state.position[1]), double(s.state.position[2]));
			CHECK_MESSAGE(s.ok, c.what << ": " << s.failure);
			CHECK(std::fabs(s.gap) <= pad + tol);
			CHECK((s.shift > 0.05f) == c.shifted);
		}

		for (const uint32_t b : { 0u, buttons::kSprint }) {
			SoldierState s = at_rest(*r.motor, { 26.0f, 0.0f, 20.0f }, 16384);
			const std::vector<SoldierState> trace = run(*r.motor, s, 90, [&](Tick tick) { return move_command(tick, kAxisMax, 0, 16384, Pose::Stand, b); });
			REQUIRE(trace.back().position[0] > 31.0f);
			const float expected = b != 0 ? 6.5f : 4.0f;
			size_t airborne = 0;
			float lo_y = 0.0f, hi_y = 0.0f, lo_v = 1e9f;
			for (size_t i = 0; i < trace.size(); ++i) {
				const SoldierState &e = trace[i];
				airborne += grounded(e) && e.mode == MoveMode::OnGround ? 0 : 1;
				lo_y = std::min(lo_y, e.position[1]);
				hi_y = std::max(hi_y, e.position[1]);
				lo_v = i >= 35 ? std::min(lo_v, horizontal(e.velocity)) : lo_v;
			}
			std::printf("crossing the crack (%s): %zu ticks not grounded, y %.5f..%.5f, lowest speed %.5f, end speed %.5f\n", b != 0 ? "sprint" : "walk",
					airborne, double(lo_y), double(hi_y), double(lo_v), double(horizontal(trace.back().velocity)));
			CHECK(airborne == 0);
			CHECK(lo_y > -2e-3f);
			CHECK(hi_y < 0.015f);
			CHECK(lo_v >= 0.95f * expected);
			CHECK(horizontal(trace.back().velocity) == doctest::Approx(expected).epsilon(0.01));
		}
	}

	TEST_CASE("sim.motor: Q10 / R-B4 vault rules: trigger 0.2, probe heights, one-sided vault up, first-match bands, "
			  "scales, abort cone") {
		CHECK_FALSE(vault_input_allows(0.1f));
		CHECK_FALSE(vault_input_allows(axis_value(25)));
		CHECK(vault_input_allows(0.2f));
		CHECK(vault_input_allows(axis_value(26)));
		CHECK(vault_probe_height(0.5f) == doctest::Approx(0.9f).epsilon(1e-6));
		CHECK(vault_probe_height(0.97f) == 0.1f);
		CHECK(vault_probe_height(1.0f) == 0.1f);
		CHECK(vault_up_or_over(VaultKind::OverHigh, 1.0f, 0.9f) == VaultKind::UpHigh);
		CHECK(vault_up_or_over(VaultKind::OverHigh, 1.0f, 0.7f) == VaultKind::OverHigh);
		CHECK(vault_up_or_over(VaultKind::OverHigh, 1.0f, 1.6f) == VaultKind::UpHigh);
		CHECK(vault_up_or_over(VaultKind::OverLow, 1.0f, 1.0f) == VaultKind::OverLow);

		VaultParams bands;
		bands.variant_count[0] = 2;
		bands.variants[0][0] = { 1.0f, 0.5f, 1.0f, 0.2f, 0.5f, 0.3f, {} };
		bands.variants[0][1] = { 1.0f, 1.0f, 1.0f, 0.5f, 1.0f, 1.0f, {} };
		CHECK(choose_vault_variant(bands, VaultKind::OverHigh, { 1.2f, 1.15f, 0.6f }) == 0);
		CHECK(choose_vault_variant(bands, VaultKind::OverHigh, { 1.2f, 1.25f, 0.6f }) == 1);
		CHECK(choose_vault_variant(bands, VaultKind::OverHigh, { 1.2f, 1.2f, 0.6f }) == 1);
		CHECK(choose_vault_variant(bands, VaultKind::OverHigh, { 3.0f, 1.0f, 1.0f }) == kPlainVaultMove);
		CHECK(choose_vault_variant(bands, VaultKind::OverLow, { 1.0f, 1.0f, 0.5f }) == kPlainVaultMove);
		bands.plain[0].optimum_distance = 7.0f;
		CHECK(vault_move(bands, VaultKind::OverHigh, kPlainVaultMove).optimum_distance == 7.0f);

		SpecialMoveParams move;
		move.scale_with_distance = true;
		move.optimum_distance = 1.0f;
		move.optimum_height = 1.0f;
		move.optimum_length = 0.5f;
		move.min_distance_scale = 0.5f;
		move.max_distance_scale = 1.5f;
		move.min_height_scale = 0.8f;
		move.max_height_scale = 1.3f;
		move.min_length_scale = 0.5f;
		move.max_length_scale = 2.0f;
		const VaultMeasure measured{ 1.5f, 1.2f, 0.3f };
		const VaultScales s = vault_scales(move, measured);
		CHECK(s.on);
		CHECK(s.distance == doctest::Approx(1.5f));
		CHECK(s.height == doctest::Approx(1.2f));
		CHECK(s.length == doctest::Approx(0.6f));
		CHECK(vault_horizontal_scale(s, measured, 1.29f) == doctest::Approx(1.5f));
		CHECK(vault_horizontal_scale(s, measured, 1.31f) == doctest::Approx(0.6f));
		CHECK(vault_horizontal_scale(s, measured, 1.99f) == doctest::Approx(0.6f));
		CHECK(vault_horizontal_scale(s, measured, 2.01f) == 1.0f);
		CHECK_FALSE(vault_scales(move, measured, true).on);
		CHECK(vault_horizontal_scale(vault_scales(move, measured, true), measured, 0.0f) == 1.0f);
		SpecialMoveParams zero = move;
		zero.optimum_distance = 0.0f;
		zero.optimum_height = 0.0f;
		zero.optimum_length = 0.0f;
		const VaultScales z = vault_scales(zero, measured);
		CHECK(z.distance == 0.0f);
		CHECK(z.height == 0.0f);
		CHECK(z.length == 1.0f);

		const std::vector<MoveKey> keys = { { { 0, 0, 0 }, 0.0f }, { { 0, 1.1f, 0.8f }, 0.4f },
			{ { 0, 0, 2.2f }, 0.75f } };
		CHECK(*sample_move_keys(keys, 0.2f) == Vec3{ 0.0f, 0.55f, 0.4f });
		CHECK(*sample_move_keys(keys, 2.0f) == Vec3{ 0.0f, 0.0f, 2.2f });
		CHECK_FALSE(sample_move_keys({}, 0.1f));
		SpecialMoveParams timed;
		timed.motion[0] = { {}, 0.0f };
		timed.motion[1] = { { 0, 0, 1 }, 0.9f };
		timed.motion_count = 2;
		CHECK(move_duration(timed) == 0.9f);
		CHECK(seconds_to_ticks(move_duration(timed)) == 54);

		CHECK_FALSE(vault_contact_aborts({ 0.2f, 0.0f, 0.0f }, { -0.8f, 0.6f, 0.0f }, { 1.0f, 0.0f, 0.0f }));
		CHECK(vault_contact_aborts({ 0.5f, 0.0f, 0.0f }, { -0.8f, 0.6f, 0.0f }, { 1.0f, 0.0f, 0.0f }));
		CHECK_FALSE(vault_contact_aborts({ 0.5f, 0.0f, 0.0f }, { -0.3f, 0.9539392f, 0.0f }, { 1.0f, 0.0f, 0.0f }));
		CHECK_FALSE(vault_contact_aborts({ 0.5f, 0.0f, 0.0f }, { -1.0f, 0.0f, 0.0f }, { 1e-4f, 0.0f, 0.0f }));

		const MotorParams p = params_with(shipped_tuning());
		REQUIRE(p.vault.present);
		const auto probe_kind = [](float p_height) -> std::optional<VaultKind> {
			using namespace vault_rules;
			if (kMiddleHeight + kHighOffset < p_height) {
				return std::nullopt;
			}
			if (kMiddleHeight + kMiddleOffset < p_height) {
				return VaultKind::OverHigh;
			}
			if (kMiddleHeight + kLowOffset < p_height) {
				return VaultKind::OverLow;
			}
			return std::nullopt;
		};
		CHECK(probe_kind(p.vault.plain[size_t(VaultKind::OverHigh)].optimum_height) == VaultKind::OverHigh);
		CHECK(probe_kind(p.vault.plain[size_t(VaultKind::UpHigh)].optimum_height) == VaultKind::OverHigh);
		CHECK(probe_kind(p.vault.plain[size_t(VaultKind::OverLow)].optimum_height) == VaultKind::OverLow);
		CHECK(p.vault.variant_count == std::array<uint8_t, 3>{ 2, 2, 2 });
		CHECK(move_duration(p.vault.plain[0]) == 0.75f);
		CHECK(move_duration(p.vault.plain[1]) == 0.4f);
		CHECK(move_duration(p.vault.plain[2]) == 0.8f);
		CHECK(p.vault.plain[0].override_pose == uint8_t(Pose::Crouch));
		CHECK(p.vault.plain[0].reset_pose == uint8_t(Pose::Stand));
		gameplay::SoldierDef d = synthetic_soldier();
		d.special_moves->vault[1].reset();
		CHECK_FALSE(make_motor_params(d).ok());
		d = synthetic_soldier();
		d.special_moves->vault[2]->motion.resize(kMaxMoveKeys + 1);
		CHECK_FALSE(make_motor_params(d).ok());
		d.special_moves.reset();
		REQUIRE(make_motor_params(d).ok());
		CHECK_FALSE(make_motor_params(d)->vault.present);
	}

	TEST_CASE("sim.motor: motor vault cases: a 1 m wall is vaulted and landed beyond, 2 m is refused, a 1 m block is "
			  "climbed, prediction matches") {
		const auto world_with = [](float p_height, float p_depth) {
			std::vector<StaticTriangle> t = flat_world(50.0f);
			add_box(t, { -3.0f, 0.0f, 2.0f }, { 3.0f, p_height, 2.0f + p_depth });
			return t;
		};
		const auto attempt = [](const SoldierMotor &p_motor, int8_t p_forward, uint32_t p_ticks) {
			SoldierState s = at_rest(p_motor, { 0.0f, 0.0f, 0.8f });
			run(p_motor, s, 30, [&](Tick t) { return move_command(t, kAxisMax, 0, 0); });
			const Tick jump = s.tick + 1;
			return run(p_motor, s, p_ticks, [&](Tick t) {
				return move_command(t, p_forward, 0, 0, Pose::Stand, t == jump ? buttons::kJump : 0);
			});
		};
		const auto first_with = [](const std::vector<SoldierState> &p_trace, uint16_t p_event) {
			for (size_t i = 0; i < p_trace.size(); ++i) {
				if ((p_trace[i].events & p_event) != 0) {
					return i;
				}
			}
			return p_trace.size();
		};
		const MotorParams params = params_with(shipped_tuning());

		SUBCASE("a 1 m wall, 0.2 m thick: VaultOverHigh, its first variant, 0.75 s, then standing beyond the wall") {
			const std::vector<StaticTriangle> t = world_with(1.0f, 0.2f);
			Rig server = rig_of(t, params);
			const std::vector<SoldierState> trace = attempt(*server.motor, kAxisMax, 150);
			REQUIRE((trace[0].events & soldier_events::kVaulted) != 0);
			CHECK((trace[0].events & soldier_events::kJumped) == 0);
			CHECK(trace[0].mode == MoveMode::AnimationControlled);
			CHECK(trace[0].vault.kind == uint8_t(VaultKind::OverHigh));
			CHECK(trace[0].vault.variant == 0);
			CHECK(trace[0].vault.distance == doctest::Approx(0.37f).epsilon(0.03));
			CHECK(trace[0].vault.height == doctest::Approx(1.0f).epsilon(1e-3));
			CHECK(trace[0].vault.length == doctest::Approx(0.2f).epsilon(1e-3));
			CHECK(trace[0].target_pose == Pose::Crouch);
			const size_t ended = first_with(trace, soldier_events::kVaultEnded);
			std::printf("vault 1 m wall: D %.4f H %.4f L %.4f, ended after %zu ticks at (%.3f, %.3f, %.3f)\n",
					double(trace[0].vault.distance), double(trace[0].vault.height), double(trace[0].vault.length),
					ended + 1, double(trace[ended].position[0]), double(trace[ended].position[1]),
					double(trace[ended].position[2]));
			CHECK(ended == 44);
			float lowest = 1e9f;
			for (size_t i = 0; i < ended; ++i) {
				CHECK(trace[i].mode == MoveMode::AnimationControlled);
				lowest = std::min(lowest, trace[i].position[1]);
			}
			CHECK(lowest >= -0.01f);
			CHECK(trace[ended].vault == VaultState{});
			CHECK(trace[ended].target_pose == Pose::Stand);
			const SoldierState &last = trace.back();
			CHECK(grounded(last));
			CHECK(last.mode == MoveMode::OnGround);
			CHECK(last.position[2] > 2.2f + params.radius);
			CHECK(std::fabs(last.position[1]) < 0.03f);
			CHECK(last.pose == Pose::Stand);

			Rig client = rig_of(t, params);
			const std::vector<SoldierState> predicted = attempt(*client.motor, kAxisMax, 150);
			REQUIRE(predicted.size() == trace.size());
			for (size_t i = 0; i < trace.size(); ++i) {
				REQUIRE_MESSAGE(soldier_state_hash(predicted[i]) == soldier_state_hash(trace[i]), "tick " << i);
			}
			PredictionRing ring(128);
			const size_t mid = 20;
			for (size_t i = 0; i + 1 < trace.size() && i < 100; ++i) {
				SoldierState wrong = trace[i + 1];
				wrong.vault = {};
				wrong.position[1] += 0.5f;
				Command c = move_command(trace[i + 1].tick, kAxisMax, 0, 0);
				ring.put({ c, wrong, true });
			}
			const CatchUpStats stats = catch_up(*client.motor, trace[mid], ring, trace[60].tick);
			CHECK(stats.steps == 60 - mid - 1);
			for (size_t i = mid; i < 60; ++i) {
				const PredictionEntry *e = ring.find(trace[i].tick);
				REQUIRE(e != nullptr);
				REQUIRE_MESSAGE(soldier_state_hash(e->state) == soldier_state_hash(trace[i]), "resimulated tick " << i);
			}
		}
		SUBCASE("a 2 m wall: the high probe hits, no vault, a plain jump that stays in front of the wall") {
			Rig r = rig_of(world_with(2.0f, 0.2f), params);
			const std::vector<SoldierState> trace = attempt(*r.motor, kAxisMax, 90);
			CHECK((trace[0].events & soldier_events::kVaulted) == 0);
			CHECK((trace[0].events & soldier_events::kJumped) != 0);
			for (const SoldierState &s : trace) {
				CHECK(s.mode != MoveMode::AnimationControlled);
				CHECK(s.position[2] < 2.0f - 0.3f);
			}
		}
		SUBCASE("the forward input gate: 25/127 jumps, 26/127 vaults") {
			Rig r = rig_of(world_with(1.0f, 0.2f), params);
			const std::vector<SoldierState> below = attempt(*r.motor, 25, 10);
			CHECK((below[0].events & soldier_events::kVaulted) == 0);
			CHECK((below[0].events & soldier_events::kJumped) != 0);
			const std::vector<SoldierState> at = attempt(*r.motor, 26, 10);
			CHECK((at[0].events & soldier_events::kVaulted) != 0);
		}
		SUBCASE("a 1 m crate, 10 m deep: the top continues 0.25 m in, VaultUpHigh, walking on the top") {
			Rig r = rig_of(world_with(1.0f, 10.0f), params);
			const std::vector<SoldierState> trace = attempt(*r.motor, kAxisMax, 120);
			REQUIRE((trace[0].events & soldier_events::kVaulted) != 0);
			CHECK(trace[0].vault.kind == uint8_t(VaultKind::UpHigh));
			CHECK(trace[0].vault.length == vault_rules::kUpLength);
			const SoldierState &last = trace.back();
			std::printf("vault up 1 m crate: variant %u, end (%.3f, %.3f, %.3f)\n", unsigned(trace[0].vault.variant),
					double(last.position[0]), double(last.position[1]), double(last.position[2]));
			CHECK(grounded(last));
			CHECK(last.position[1] == doctest::Approx(1.0f + params.tuning.character_padding).epsilon(0.03));
			CHECK(last.position[2] > 2.0f);
		}
	}

	TEST_CASE("sim.motor: vault detection reach: 0.5 m x the speed clamped to 1.2..5; every state of the data is "
			  "chosen by its "
			  "distance band; GravityPoints fall while airborne") {
		CHECK(vault_probe_reach(0.0f) == doctest::Approx(0.6f));
		CHECK(vault_probe_reach(1.0f) == doctest::Approx(0.6f));
		CHECK(vault_probe_reach(3.0f) == doctest::Approx(1.5f));
		CHECK(vault_probe_reach(4.0f) == doctest::Approx(2.0f));
		CHECK(vault_probe_reach(6.5f) == doctest::Approx(2.5f));
		CHECK(vault_probe_reach(20.0f) == doctest::Approx(2.5f));

		const MotorParams params = params_with(shipped_tuning());
		struct Band {
			VaultKind kind;
			float distance;
			uint8_t variant;
		};
		const Band bands[] = { { VaultKind::OverHigh, 0.45f, 0 }, { VaultKind::OverHigh, 0.61f, 1 },
			{ VaultKind::OverHigh, 1.99f, 1 }, { VaultKind::OverHigh, 2.01f, kPlainVaultMove },
			{ VaultKind::UpHigh, 0.45f, 0 }, { VaultKind::UpHigh, 0.61f, 1 }, { VaultKind::UpHigh, 1.34f, 1 },
			{ VaultKind::UpHigh, 1.36f, kPlainVaultMove }, { VaultKind::OverLow, 0.45f, 0 },
			{ VaultKind::OverLow, 0.89f, 0 }, { VaultKind::OverLow, 0.91f, 1 }, { VaultKind::OverLow, 1.59f, 1 },
			{ VaultKind::OverLow, 1.61f, kPlainVaultMove } };
		std::set<std::pair<uint8_t, uint8_t>> chosen;
		for (const Band &b : bands) {
			const float length = b.kind == VaultKind::UpHigh ? vault_rules::kUpLength : 0.2f;
			const uint8_t variant = choose_vault_variant(params.vault, b.kind, { b.distance, 1.0f, length });
			CHECK_MESSAGE(variant == b.variant, "kind " << int(b.kind) << " at " << b.distance << " m");
			chosen.insert({ uint8_t(b.kind), variant });
			CHECK(b.distance < vault_probe_reach(6.5f));
			if (b.distance < vault_probe_reach(0.0f)) {
				CHECK(variant == 0);
			}
		}
		CHECK(chosen.size() == 9);
		CHECK(choose_vault_variant(params.vault, VaultKind::OverLow, { 0.7f, 0.45f, 2.5f }) == kPlainVaultMove);

		const SpecialMoveParams &standing_high = vault_move(params.vault, VaultKind::OverHigh, 0);
		CHECK(std::fabs(vault_gravity(standing_high, 12)[1]) < 1e-3f);
		CHECK(vault_gravity(standing_high, 13)[1] == doctest::Approx(-9.81f).epsilon(1e-4));
		CHECK(vault_gravity(standing_high, 44)[1] == doctest::Approx(-9.81f).epsilon(1e-4));
		CHECK(vault_gravity(standing_high, 47)[1] == doctest::Approx(-9.81f).epsilon(1e-4));
		CHECK(std::fabs(vault_fall_velocity(standing_high, 12, 12)[1]) < 1e-3f);
		CHECK(vault_fall_velocity(standing_high, 24, 24)[1] == doctest::Approx(-9.81f * 12.0f / 60.0f).epsilon(1e-4));
		CHECK(vault_fall_velocity(standing_high, 24, 6)[1] == doctest::Approx(-9.81f * 6.0f / 60.0f).epsilon(1e-4));
		CHECK(vault_fall_velocity(standing_high, 24, 0) == Vec3{ 0.0f, 0.0f, 0.0f });
		CHECK(vault_fall_velocity(standing_high, 24, 500)[1] == doctest::Approx(-9.81f * 12.0f / 60.0f).epsilon(1e-4));
		const SpecialMoveParams &standing_low = vault_move(params.vault, VaultKind::OverLow, 0);
		CHECK(standing_low.gravity_count == 0);
		CHECK(vault_fall_velocity(standing_low, 30, 30) == Vec3{ 0.0f, 0.0f, 0.0f });
		const SpecialMoveParams &hurdle = vault_move(params.vault, VaultKind::OverLow, kPlainVaultMove);
		CHECK(vault_gravity(hurdle, 36)[1] == doctest::Approx(-9.81f * 0.5f).epsilon(1e-3));
	}

	TEST_CASE("sim.motor: squad spawn search per notes R16-RQ-squadspawn D: 2 m behind the mate first (TV1), the "
			  "next offset when the street below is more than 10 m down (TV3), refused outside every combat area") {
		const MotorParams params = params_with(shipped_tuning());
		Rig open = rig_of(flat_world(30.0f), params);
		SquadSpawnSearch search;
		search.origin = { 0.0f, 0.0f, 0.0f };
		search.yaw = 0;
		search.pose_height = params.poses[size_t(Pose::Stand)].height;
		search.radius = params.radius;
		const auto anywhere = [](const Vec3 &) { return true; };
		const std::optional<Vec3> behind = squad_spawn_position(*open.motor, *open.world, search, anywhere);
		REQUIRE(behind.has_value());
		CHECK((*behind)[0] == doctest::Approx(0.0f).epsilon(1e-4));
		CHECK((*behind)[1] == doctest::Approx(params.radius).epsilon(1e-3));
		CHECK((*behind)[2] == doctest::Approx(-2.0f).epsilon(1e-4));
		CHECK_FALSE(squad_spawn_position(*open.motor, *open.world, search, [](const Vec3 &) { return false; }));

		std::vector<StaticTriangle> roofed = flat_world(30.0f);
		add_box(roofed, { -1.5f, 0.0f, -1.5f }, { 1.5f, 12.0f, 1.5f });
		Rig roof = rig_of(roofed, params);
		search.origin = { 0.0f, 12.0f, 0.0f };
		const std::optional<Vec3> on_roof = squad_spawn_position(*roof.motor, *roof.world, search, anywhere);
		REQUIRE(on_roof.has_value());
		CHECK((*on_roof)[0] == doctest::Approx(0.0f).epsilon(1e-4));
		CHECK((*on_roof)[1] == doctest::Approx(12.0f + params.radius).epsilon(1e-3));
		CHECK((*on_roof)[2] == doctest::Approx(-1.0f).epsilon(1e-4));
	}

	TEST_CASE("sim.motor: vault probes per notes R16-RQ-vault: reach 0.5 m x the 3D speed clamped to 1.2..5 along the "
			  "facing, GravityPoints held after the last key and extrapolated before the first") {
		using namespace vault_rules;
		CHECK(vault_probe_reach(Vec3{ 0.0f, -2.0f, 1.0f }) == doctest::Approx(0.5f * std::sqrt(5.0f)));
		CHECK(vault_probe_reach(Vec3{ 0.0f, 0.0f, 0.0f }) == doctest::Approx(0.6f));
		CHECK(vault_probe_reach(Vec3{ 0.0f, 0.0f, 6.5f }) == doctest::Approx(2.5f));

		const Vec3 feet{ 0.0f, 0.0f, 0.0f };
		const Vec3 facing{ 0.0f, 0.0f, 1.0f };
		std::vector<StaticTriangle> wall = flat_world(20.0f);
		add_box(wall, { -3.0f, 0.0f, 0.5f }, { 3.0f, 1.0f, 0.7f });
		const std::unique_ptr<CollisionWorld> tv1 = world_of(build(wall));
		const std::optional<VaultStart> still =
				probe_vault(*tv1, feet, facing, query_mask::kMovement, vault_probe_reach(0.0f));
		REQUIRE(still);
		CHECK(still->kind == VaultKind::OverHigh);
		CHECK(still->measure.distance == doctest::Approx(0.5f).epsilon(1e-3));

		std::vector<StaticTriangle> crate = flat_world(20.0f);
		add_box(crate, { -3.0f, 0.0f, 1.0f }, { 3.0f, 1.0f, 1.3f });
		const std::unique_ptr<CollisionWorld> tv4 = world_of(build(crate));
		CHECK_FALSE(
				probe_vault(*tv4, feet, facing, query_mask::kMovement, vault_probe_reach(Vec3{ 0.0f, 0.0f, 1.0f })));
		const std::optional<VaultStart> falling =
				probe_vault(*tv4, feet, facing, query_mask::kMovement, vault_probe_reach(Vec3{ 0.0f, -2.0f, 1.0f }));
		REQUIRE(falling);
		CHECK(falling->measure.distance == doctest::Approx(1.0f).epsilon(1e-3));

		SpecialMoveParams late;
		late.gravity[0] = { { 0.0f, 0.0f, 0.0f }, 0.3f };
		late.gravity[1] = { { 0.0f, -9.81f, 0.0f }, 0.7f };
		late.gravity_count = 2;
		CHECK(vault_gravity(late, 30)[1] == doctest::Approx(-4.905f).epsilon(1e-4));
		CHECK(vault_gravity(late, 54)[1] == doctest::Approx(-9.81f).epsilon(1e-4));
		CHECK(vault_gravity(late, 6)[1] == doctest::Approx(9.81f * 0.2f / 0.4f).epsilon(1e-4));
		CHECK(vault_gravity(SpecialMoveParams{}, 6) == Vec3{ 0.0f, 0.0f, 0.0f });
	}

	TEST_CASE("sim.motor: a soldier running at an obstacle vaults from where jump is pressed: each kind and each of "
			  "its states, "
			  "the vault ends beyond or on the obstacle, prediction matches") {
		const MotorParams params = params_with(shipped_tuning());
		const float face = 2.0f;
		struct Approach {
			const char *name;
			float height, depth, press_at;
			bool sprint;
			bool vault;
			VaultKind kind;
			uint8_t variant;
		};
		const Approach approaches[] = {
			{ "1 m wall, walk, 1.0 m", 1.0f, 0.2f, 1.0f, false, true, VaultKind::OverHigh, 1 },
			{ "1 m wall, walk, 1.9 m", 1.0f, 0.2f, 1.9f, false, true, VaultKind::OverHigh, 1 },
			{ "1 m wall, sprint, 2.3 m", 1.0f, 0.2f, 2.3f, true, true, VaultKind::OverHigh, kPlainVaultMove },
			{ "1 m wall, walk, 2.3 m", 1.0f, 0.2f, 2.3f, false, false, VaultKind::OverHigh, 0 },
			{ "1 m wall, sprint, 2.8 m", 1.0f, 0.2f, 2.8f, true, false, VaultKind::OverHigh, 0 },
			{ "1 m block, walk, 1.0 m", 1.0f, 10.0f, 1.0f, false, true, VaultKind::UpHigh, 1 },
			{ "1 m block, walk, 1.7 m", 1.0f, 10.0f, 1.7f, false, true, VaultKind::UpHigh, kPlainVaultMove },
			{ "0.45 m wall, walk, 0.7 m", 0.45f, 0.1f, 0.7f, false, true, VaultKind::OverLow, 0 },
			{ "0.45 m wall, walk, 1.2 m", 0.45f, 0.1f, 1.2f, false, true, VaultKind::OverLow, 1 },
			{ "0.45 m wall, walk, 1.8 m", 0.45f, 0.1f, 1.8f, false, true, VaultKind::OverLow, kPlainVaultMove },
			{ "0.45 m wall, sprint, 2.3 m", 0.45f, 0.1f, 2.3f, true, true, VaultKind::OverLow, kPlainVaultMove },
			{ "2 m wall, sprint, 1.5 m", 2.0f, 0.2f, 1.5f, true, false, VaultKind::OverHigh, 0 },
		};
		for (const Approach &a : approaches) {
			std::vector<StaticTriangle> t = flat_world(50.0f);
			add_box(t, { -3.0f, 0.0f, face }, { 3.0f, a.height, face + a.depth });
			const auto attempt = [&](const SoldierMotor &p_motor) {
				SoldierState s = at_rest(p_motor, { 0.0f, 0.0f, -8.0f });
				std::vector<SoldierState> trace;
				bool pressed = false;
				uint32_t after = 0;
				while (after < 150 && trace.size() < 900) {
					uint32_t held = a.sprint ? buttons::kSprint : 0u;
					if (!pressed && face - s.position[2] <= a.press_at) {
						held |= buttons::kJump;
						pressed = true;
						trace.clear();
					}
					p_motor.step(s, move_command(s.tick + 1, kAxisMax, 0, 0, Pose::Stand, held));
					trace.push_back(s);
					after += pressed ? 1 : 0;
				}
				return trace;
			};
			Rig server = rig_of(t, params);
			const std::vector<SoldierState> trace = attempt(*server.motor);
			const SoldierState &first = trace.front();
			const SoldierState &last = trace.back();
			CAPTURE(a.name);
			REQUIRE(((first.events & soldier_events::kVaulted) != 0) == a.vault);
			if (!a.vault) {
				CHECK((first.events & soldier_events::kJumped) != 0);
				continue;
			}
			CHECK(first.vault.kind == uint8_t(a.kind));
			CHECK(first.vault.variant == a.variant);
			CHECK(first.vault.distance == doctest::Approx(a.press_at).epsilon(0.12));
			size_t ended = trace.size();
			float highest = 0.0f;
			for (size_t i = 0; i < trace.size() && ended == trace.size(); ++i) {
				highest = std::max(highest, trace[i].position[1]);
				if ((trace[i].events & soldier_events::kVaultEnded) != 0) {
					ended = i;
				}
			}
			REQUIRE(ended < trace.size());
			const bool stopped = trace[ended].velocity == Vec3{ 0.0f, 0.0f, 0.0f };
			std::printf("vault %-26s: kind %u variant %3u D %.2f H %.2f L %.2f, %zu ticks, feet up to %.2f m, ends at "
						"z %.2f y %.2f%s, "
						"after 150 ticks z %.2f y %.2f\n",
					a.name, unsigned(first.vault.kind), unsigned(first.vault.variant), double(first.vault.distance),
					double(first.vault.height), double(first.vault.length), ended + 1, double(highest),
					double(trace[ended].position[2]), double(trace[ended].position[1]), stopped ? " STOPPED" : "",
					double(last.position[2]), double(last.position[1]));
			CHECK_FALSE(stopped);
			CHECK(grounded(last));
			if (a.kind == VaultKind::UpHigh) {
				CHECK(last.position[1] == doctest::Approx(a.height + params.tuning.character_padding).epsilon(0.03));
				CHECK(last.position[2] > face);
			} else {
				CHECK(std::fabs(last.position[1]) < 0.03f);
				CHECK(last.position[2] > face + a.depth + params.radius);
			}
			Rig client = rig_of(t, params);
			const std::vector<SoldierState> predicted = attempt(*client.motor);
			REQUIRE(predicted.size() == trace.size());
			for (size_t i = 0; i < trace.size(); ++i) {
				REQUIRE_MESSAGE(soldier_state_hash(predicted[i]) == soldier_state_hash(trace[i]), "tick " << i);
			}
			PredictionRing ring(256);
			const size_t mid = std::min<size_t>(ended / 2, 20);
			for (size_t i = 0; i + 1 < trace.size() && i < 120; ++i) {
				SoldierState wrong = trace[i + 1];
				wrong.vault = {};
				wrong.position[1] += 0.5f;
				ring.put({ move_command(
								   trace[i + 1].tick, kAxisMax, 0, 0, Pose::Stand, a.sprint ? buttons::kSprint : 0u),
						wrong, true });
			}
			const size_t until = std::min<size_t>(ended + 10, 110);
			(void)catch_up(*client.motor, trace[mid], ring, trace[until].tick);
			for (size_t i = mid; i < until; ++i) {
				const PredictionEntry *e = ring.find(trace[i].tick);
				REQUIRE(e != nullptr);
				REQUIRE_MESSAGE(soldier_state_hash(e->state) == soldier_state_hash(trace[i]), "resimulated tick " << i);
			}
		}
	}

	TEST_CASE("sim.motor: a vault's GravityPoints pull the soldier down while he is off the ground: over a 1 m wall "
			  "the vault's arc "
			  "sinks below the same moves' without them") {
		const MotorParams data = params_with(shipped_tuning());
		MotorParams stripped = data;
		for (size_t k = 0; k < kVaultKindCount; ++k) {
			stripped.vault.plain[k].gravity_count = 0;
			for (VaultVariant &v : stripped.vault.variants[k]) {
				v.move.gravity_count = 0;
			}
		}
		std::vector<StaticTriangle> t = flat_world(50.0f);
		add_box(t, { -3.0f, 0.0f, 2.0f }, { 3.0f, 1.0f, 2.2f });
		const auto heights = [&](const MotorParams &p_params) {
			Rig rig = rig_of(t, p_params);
			SoldierState s = at_rest(*rig.motor, { 0.0f, 0.0f, -8.0f });
			bool pressed = false, vaulted = false;
			std::vector<float> ys;
			for (uint32_t i = 0; ys.size() < 90 && i < 900; ++i) {
				uint32_t held = 0;
				if (!pressed && 2.0f - s.position[2] <= 1.0f) {
					held = buttons::kJump;
					pressed = true;
				}
				rig.motor->step(s, move_command(s.tick + 1, kAxisMax, 0, 0, Pose::Stand, held));
				vaulted = vaulted || (s.events & soldier_events::kVaulted) != 0;
				if (vaulted) {
					ys.push_back(s.position[1]);
				}
				if ((s.events & soldier_events::kVaultEnded) != 0) {
					break;
				}
			}
			REQUIRE(vaulted);
			return ys;
		};
		const std::vector<float> fall = heights(data);
		const std::vector<float> glide = heights(stripped);
		size_t lower = 0, higher = 0;
		float most = 0.0f;
		for (size_t i = 0; i < std::min(fall.size(), glide.size()); ++i) {
			lower += fall[i] < glide[i] ? 1 : 0;
			higher += fall[i] > glide[i] ? 1 : 0;
			most = std::max(most, glide[i] - fall[i]);
		}
		std::printf("vault over a 1 m wall: feet up to %.2f m with GravityPoints, %.2f m without; lower on %zu and "
					"higher on %zu of %zu vault ticks, by up to %.2f m\n",
				double(*std::max_element(fall.begin(), fall.end())),
				double(*std::max_element(glide.begin(), glide.end())), lower, higher, fall.size(), double(most));
		CHECK(lower > 0);
	}

	TEST_CASE("sim.motor: a walker bot crosses a 1 m wall over its vault link: the path's kVault corner, the jump, the "
			  "vault") {
		std::vector<StaticTriangle> t = flat_world(32.0f);
		add_box(t, { -32.0f, 0.0f, 0.0f }, { 32.0f, 1.0f, 0.2f });
		const MotorParams params = params_with(shipped_tuning());
		Rig r = rig_of(t, params);
		NavBakeOptions bake;
		bake.params = nav_params_from_motor(params);
		bake.link_shapes = r.world->shapes();
		core::Result<std::shared_ptr<const NavWorld>> nav = bake_nav_world(std::span<const StaticTriangle>(t),
				std::vector<NavTileKey>{ { -1, -1 }, { -1, 0 }, { 0, -1 }, { 0, 0 } }, bake);
		REQUIRE_MESSAGE(nav.ok(), (nav.ok() ? std::string() : nav.error().message));
		REQUIRE((*nav)->stats().vault_links > 0);
		const NavComponents components = nav_components(**nav);
		NavQueryOptions vaulting;
		vaulting.include_flags = nav_flags::kAll;
		core::Result<std::unique_ptr<NavQuery>> query = NavQuery::create(*nav, vaulting);
		REQUIRE(query.ok());
		bots::PathService paths(**query, {});
		bots::BotGoal goal;
		REQUIRE((*query)->nearest({ 3.0f, 0.0f, 12.0f }, { 1.0f, 2.0f, 1.0f }, &goal.poly, &goal.position));
		const std::vector<bots::BotGoal> objectives{ goal };
		bots::WalkerParams walker;
		walker.objective_share = 1.0f;
		walker.sprint_share = 0.0f;
		walker.crouch_share = 0.0f;
		bots::WalkerBrain brain(0, 77, walker);
		SoldierState s = at_rest(*r.motor, { 2.0f, 0.0f, -10.0f });
		bool vaulted = false, arrived = false;
		uint32_t ticks = 0;
		for (; ticks < 1800 && !arrived; ++ticks) {
			bots::WalkerView view;
			view.tick = s.tick + 1;
			view.self = &s;
			view.objectives = objectives;
			view.components = &components;
			view.main_component = components.largest;
			view.query = query->get();
			view.paths = &paths;
			paths.run();
			r.motor->step(s, brain.command(view));
			vaulted = vaulted || (s.events & soldier_events::kVaulted) != 0;
			arrived = s.position[2] > 10.0f && grounded(s);
		}
		std::printf("walker over a 1 m wall: %u ticks, vault jumps %llu, at (%.2f, %.2f, %.2f)\n", ticks,
				static_cast<unsigned long long>(brain.stats().vault_jumps), double(s.position[0]),
				double(s.position[1]), double(s.position[2]));
		CHECK(vaulted);
		CHECK(arrived);
		CHECK(brain.stats().vault_jumps >= 1);
	}
}

namespace {

struct Metro {
	std::unique_ptr<core::InstallReader> reader;
	std::shared_ptr<core::Install> install;
	core::InstallSnapshot before;
	core::level::LevelCollision collision;
	std::shared_ptr<const StaticWorldShapes> shapes;
	std::unique_ptr<CollisionWorld> world;
	gameplay::SoldierDef soldier;
	MotorParams params;
	std::unique_ptr<SoldierMotor> motor;
	core::level::LevelSpawns spawns;
	std::vector<SpawnPoint> points;
	double seconds_soup = 0, seconds_shapes = 0;
};

using bf3::core::seconds_since;

Metro *loaded_level(const char *p_level, const char *p_mode) {
	static std::map<std::string, std::unique_ptr<Metro>> s_levels;
	const std::string key = std::string(p_level) + "/" + p_mode;
	if (const auto found = s_levels.find(key); found != s_levels.end()) {
		if (found->second == nullptr) {
			bf3::test::skip_install_case("no BF3 install (see the first case of the suite)");
		}
		return found->second.get();
	}
	std::unique_ptr<Metro> &slot = s_levels[key];
	auto m = std::make_unique<Metro>();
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
	core::Result<core::level::LevelCollision> c = core::level::load_level_collision(m->install, p_level, p_mode);
	REQUIRE_MESSAGE(c.ok(), (c.ok() ? std::string() : c.error().message));
	m->collision = std::move(*c);
	m->seconds_soup = seconds_since(start);
	start = std::chrono::steady_clock::now();
	core::Result<std::shared_ptr<const StaticWorldShapes>> shapes = build_static_world(m->collision.soup);
	REQUIRE_MESSAGE(shapes.ok(), (shapes.ok() ? std::string() : shapes.error().message));
	m->shapes = *shapes;
	m->seconds_shapes = seconds_since(start);
	m->world = world_of(m->shapes);
	core::Result<gameplay::SoldierDef> soldier = gameplay::read_soldier_def(m->collision.level->db());
	REQUIRE_MESSAGE(soldier.ok(), (soldier.ok() ? std::string() : soldier.error().message));
	m->soldier = std::move(*soldier);
	core::Result<MotorParams> params = make_motor_params(m->soldier, shipped_tuning());
	REQUIRE_MESSAGE(params.ok(), (params.ok() ? std::string() : params.error().message));
	m->params = *params;
	m->motor = std::make_unique<SoldierMotor>();
	const core::Status s = m->motor->init(*m->world, m->params);
	REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
	core::Result<core::level::LevelSpawns> spawns = core::level::read_level_spawns(*m->collision.world);
	REQUIRE_MESSAGE(spawns.ok(), (spawns.ok() ? std::string() : spawns.error().message));
	m->spawns = std::move(*spawns);
	m->points = to_spawn_points(m->spawns);
	const Vec3 lo = m->shapes->min(), hi = m->shapes->max();
	std::printf("%s: soup %.2f s, shapes %.2f s, %zu tiles, bounds (%.1f, %.1f, %.1f)..(%.1f, %.1f, %.1f), %zu spawn "
				"points\n",
			std::string_view(p_level) == "MP_Subway" ? "Metro" : p_level, m->seconds_soup, m->seconds_shapes,
			m->shapes->tile_count(), double(lo[0]), double(lo[1]), double(lo[2]), double(hi[0]), double(hi[1]),
			double(hi[2]), m->points.size());
	slot = std::move(m);
	return slot.get();
}

Metro *metro() {
	return loaded_level("MP_Subway", "TeamDeathMatch0");
}

float heading_distance(const Vec3 &p_from, const Vec3 &p_to, uint16_t p_yaw) {
	const float a = yaw_radians(p_yaw);
	return (p_to[0] - p_from[0]) * std::sin(a) + (p_to[2] - p_from[2]) * std::cos(a);
}

}

TEST_SUITE("sim-motor") {
	TEST_CASE("sim.motor: Metro: make_motor_params from the level's soldier with the shipped tuning equals docs 6.4") {
		Metro *m = metro();
		if (m == nullptr) {
			return;
		}
		const MotorParams &p = m->params;
		CHECK(p.tuning == shipped_tuning());
		CHECK(p.radius == 0.35f);
		CHECK(p.mass == 100.0f);
		CHECK(p.max_ascend_degrees == 50.0f);
		CHECK(p.allowed_distance_from_ground == 0.5f);
		CHECK(p.ground_hugging);
		CHECK(p.jump_height == doctest::Approx(0.6f));
		CHECK(p.jump_penalty_ticks == 60);
		CHECK(p.jump_penalty_factor == doctest::Approx(0.3f));
		CHECK(p.free_fall_velocity == 16.0f);
		CHECK(p.max_health == 100.0f);
		CHECK(p.immortal_ticks == 120);
		CHECK(eval(p.fall_damage_vertical, 13.8f) == 0.0f);
		CHECK(eval(p.fall_damage_vertical, 14.08f) == doctest::Approx(20.2f).epsilon(0.01));
		CHECK(eval(p.fall_damage_vertical, 30.04f) >= 100.0f);
		const PoseParams &stand = p.poses[size_t(Pose::Stand)];
		const PoseParams &crouch = p.poses[size_t(Pose::Crouch)];
		const PoseParams &prone = p.poses[size_t(Pose::Prone)];
		CHECK(stand.height == doctest::Approx(1.8f));
		CHECK(crouch.height == doctest::Approx(1.15f));
		CHECK(prone.height == doctest::Approx(0.3f));
		CHECK(stand.eye_height == doctest::Approx(1.6f));
		CHECK(crouch.eye_height == doctest::Approx(1.0f));
		CHECK(prone.eye_height == doctest::Approx(0.3f));
		for (const PoseParams *q : { &stand, &crouch, &prone }) {
			CHECK(q->step_height == doctest::Approx(0.3f));
			REQUIRE(q->throttle.count == 3);
			CHECK(q->throttle.points[1].x == doctest::Approx(0.1f));
			CHECK(q->throttle.points[1].y == 0.0f);
			CHECK(q->throttle.points[2].x == 1.0f);
			CHECK(q->throttle.points[2].y == 1.0f);
			CHECK(q->on_ground.acceleration_gain == doctest::Approx(0.35f));
			CHECK(q->on_ground.deceleration_gain == doctest::Approx(-15.0f));
			CHECK(q->in_air.velocity == doctest::Approx(6.0f));
			CHECK(q->in_air.backward == doctest::Approx(0.5f));
			CHECK(q->in_air.left == doctest::Approx(0.5f));
			CHECK(q->in_air.acceleration_gain == doctest::Approx(0.1f));
			CHECK(q->in_air.sprint_multiplier == doctest::Approx(1.5f));
			CHECK(q->falling.velocity == doctest::Approx(15.0f));
			CHECK(q->falling.acceleration_gain == doctest::Approx(0.05f));
		}
		CHECK(stand.transition_ticks == std::array<uint16_t, 3>{ 0, 18, 42 });
		CHECK(crouch.transition_ticks == std::array<uint16_t, 3>{ 18, 0, 30 });
		CHECK(prone.transition_ticks == std::array<uint16_t, 3>{ 42, 63, 0 });
		CHECK(stand.on_ground.velocity == doctest::Approx(4.0f));
		CHECK(stand.on_ground.backward == doctest::Approx(0.75f));
		CHECK(stand.on_ground.left == doctest::Approx(0.75f));
		CHECK(stand.on_ground.right == doctest::Approx(0.75f));
		CHECK(stand.on_ground.sprint_gain == doctest::Approx(0.25f));
		CHECK(stand.on_ground.sprint_multiplier == doctest::Approx(1.625f));
		CHECK(crouch.on_ground.velocity == doctest::Approx(2.0f));
		CHECK(crouch.on_ground.backward == doctest::Approx(0.8f));
		CHECK(crouch.on_ground.left == doctest::Approx(0.8f));
		CHECK(crouch.on_ground.sprint_multiplier == 0.0f);
		CHECK(prone.on_ground.velocity == doctest::Approx(0.9f));
		CHECK(prone.on_ground.backward == doctest::Approx(0.5f));
		CHECK(prone.on_ground.left == doctest::Approx(0.7f));
		CHECK(prone.on_ground.sprint_multiplier == 0.0f);
		CHECK(prone.box_min_expand[2] == doctest::Approx(1.3f));
		CHECK(prone.box_max_expand[2] == doctest::Approx(1.1f));

		const uint64_t metro_hash = motor_params_hash(p);
		const uint64_t synthetic_hash = motor_params_hash(params_with(shipped_tuning()));
		std::printf("Metro params hash %016llx, synthetic %016llx\n", static_cast<unsigned long long>(metro_hash), static_cast<unsigned long long>(synthetic_hash));
		CHECK(metro_hash == synthetic_hash);
	}

	TEST_CASE("sim.motor: Metro: the 102 TDM spawn points and the two spawners") {
		Metro *m = metro();
		if (m == nullptr) {
			return;
		}
		REQUIRE(m->points.size() == 102);
		float lo = 1e9f, hi = -1e9f;
		for (size_t i = 0; i < m->points.size(); ++i) {
			const SpawnPoint &p = m->points[i];
			CHECK(p.index == i);
			CHECK(p.team == 0);
			CHECK(p.priority == 1.0f);
			CHECK((std::isfinite(p.position[0]) && std::isfinite(p.position[1]) && std::isfinite(p.position[2])));
			lo = std::min(lo, p.position[1]);
			hi = std::max(hi, p.position[1]);
		}
		std::printf("Metro spawn points: y %.3f..%.3f\n", double(lo), double(hi));
		CHECK(lo > 59.0f);
		CHECK(hi < 74.0f);
		REQUIRE(m->spawns.spawners.size() == 2);
		std::set<int> teams;
		for (const core::level::CharacterSpawnerDef &s : m->spawns.spawners) {
			teams.insert(s.team);
			CHECK(s.protection_radius == 10.0f);
		}
		CHECK(teams == std::set<int>{ 1, 2 });
	}

	TEST_CASE("sim.motor: Metro E3: settle_spawn on all 102 points (all ok; worst lift, shift and gap printed)") {
		Metro *m = metro();
		if (m == nullptr) {
			return;
		}
		const float pad = m->params.tuning.character_padding;
		const auto start = std::chrono::steady_clock::now();
		size_t ok = 0;
		float worst_lift = 0, worst_shift = 0, worst_gap = 0, min_gap = 1e9f;
		size_t lifted = 0, shifted = 0;
		for (const SpawnPoint &p : m->points) {
			const SettleResult r = settle_spawn(*m->motor, *m->world, p, 1, 1000);
			CHECK_MESSAGE(r.ok, "point " << p.index << ": " << r.failure);
			ok += r.ok ? 1 : 0;
			if (std::fabs(r.lift) > std::fabs(worst_lift)) {
				worst_lift = r.lift;
			}
			worst_shift = std::max(worst_shift, r.shift);
			worst_gap = std::max(worst_gap, r.gap);
			min_gap = std::min(min_gap, r.gap);
			lifted += std::fabs(r.lift) > 0.05f ? 1 : 0;
			shifted += r.shift > 0.0f ? 1 : 0;
			if (r.ok) {
				CHECK(r.gap <= pad + SettleOptions().hover_tolerance);
				CHECK_FALSE(r.overlapping);
				CHECK((r.state.flags & soldier_flags::kGrounded) != 0);
				CHECK(r.state.tick == 1000);
				CHECK(r.state.protect_ticks == m->params.immortal_ticks);
			}
		}
		std::printf("E3 Metro settle: %zu / %zu ok in %.3f s; worst lift %.4f m (%zu over 5 cm), worst shift %.3f m (%zu shifted), gap %.5f..%.5f m\n", ok,
				m->points.size(), seconds_since(start), double(worst_lift), lifted, double(worst_shift), shifted, double(min_gap), double(worst_gap));
		CHECK(ok == 102);
	}

	TEST_CASE("sim.motor: Metro E1a-E1c at 6 spawn points along find_clear_heading courses") {
		Metro *m = metro();
		if (m == nullptr) {
			return;
		}
		const SoldierMotor &motor = *m->motor;
		struct Course {
			const char *name;
			Pose pose;
			uint32_t buttons;
			float expected;
		};
		const Course courses[] = { { "walk", Pose::Stand, 0, 4.0f }, { "sprint", Pose::Stand, buttons::kSprint, 6.5f }, { "crouch", Pose::Crouch, 0, 2.0f },
			{ "prone", Pose::Prone, 0, 0.9f } };
		struct Change {
			Pose from, to;
			uint32_t ticks;
		};
		const Change changes[] = { { Pose::Stand, Pose::Crouch, 18 }, { Pose::Stand, Pose::Prone, 42 }, { Pose::Crouch, Pose::Stand, 18 },
			{ Pose::Crouch, Pose::Prone, 30 }, { Pose::Prone, Pose::Stand, 42 }, { Pose::Prone, Pose::Crouch, 63 } };
		size_t used = 0, skipped = 0;
		for (const SpawnPoint &p : m->points) {
			if (used == 6) {
				break;
			}
			const SettleResult settled = settle_spawn(motor, *m->world, p, 1, 1000);
			if (!settled.ok) {
				++skipped;
				continue;
			}
			const Vec3 feet = settled.state.position;
			const std::optional<uint16_t> heading = find_clear_heading(motor, *m->world, feet, 20.0f);
			if (!heading) {
				++skipped;
				continue;
			}
			++used;
			const uint16_t yaw = *heading;

			SoldierState base = settled.state;
			run(motor, base, 1, [&](Tick t) { return idle_command(t, yaw, 0, Pose::Stand); });
			REQUIRE(grounded(base));
			std::printf("Metro course %zu: point %u at (%.2f, %.3f, %.2f), heading %.1f deg\n", used, p.index, double(feet[0]), double(feet[1]),
					double(feet[2]), double(yaw_radians(yaw)) * 180.0 / 3.14159265358979323846);

			for (const Course &c : courses) {
				SoldierState s = base;
				run(motor, s, 80, [&](Tick t) { return idle_command(t, yaw, 0, c.pose); });
				REQUIRE(s.pose == c.pose);
				const std::vector<SoldierState> trace = run(motor, s, 120, [&](Tick t) { return move_command(t, kAxisMax, 0, yaw, c.pose, c.buttons); });
				float lo = 1e9f, hi = 0.0f, rise = 0.0f;
				size_t slow = 0, bumps = 0;
				for (size_t i = 59; i < 120; ++i) {
					const float v = horizontal(trace[i].velocity);
					lo = std::min(lo, v);
					hi = std::max(hi, v);
					rise = std::max(rise, std::fabs(trace[i].position[1] - feet[1]));
					slow += v < 0.99f * c.expected ? 1 : 0;
				}
				for (size_t i = 1; i < 120; ++i) {
					bumps += std::fabs(trace[i].position[1] - trace[i - 1].position[1]) > 2e-4f ? 1 : 0;
				}
				const float mean = heading_distance(trace[59].position, trace[119].position, yaw) / (60.0f * kTickSeconds);
				std::printf("  E1a %s: speed %.5f..%.5f m/s, mean %.5f (expected %.2f), |dy| %.4f m, %zu ticks under 99 %%, %zu seam bumps\n", c.name,
						double(lo), double(hi), double(mean), double(c.expected), double(rise), slow, bumps);

				CHECK_MESSAGE(lo >= 0.95f * c.expected, "point " << p.index << " " << c.name);
				CHECK_MESSAGE(hi <= 1.01f * c.expected, "point " << p.index << " " << c.name);
				CHECK_MESSAGE(std::fabs(mean - c.expected) <= 0.01f * c.expected, "point " << p.index << " " << c.name);
				CHECK(grounded(trace.back()));
			}

			{
				SoldierState s = base;
				const float take_off = s.position[1];
				const Tick jump_tick = s.tick + 1;
				const std::vector<SoldierState> trace =
						run(motor, s, 90, [&](Tick t) { return move_command(t, 0, 0, yaw, Pose::Stand, t == jump_tick ? buttons::kJump : 0); });
				float apex = -1.0f;
				bool landed = false;
				for (const SoldierState &e : trace) {
					apex = std::max(apex, e.position[1] - take_off);
					landed = landed || (e.events & soldier_events::kLanded) != 0;
				}
				std::printf("  E1b apex %.6f m, landed %d, end dy %.2e\n", double(apex), landed ? 1 : 0, double(trace.back().position[1] - take_off));
				CHECK_MESSAGE(std::fabs(apex - 0.6f) <= 0.001f, "point " << p.index);
				CHECK(landed);
				CHECK(grounded(trace.back()));
			}

			std::string ticks;
			for (const Change &c : changes) {
				SoldierState s = base;
				run(motor, s, 90, [&](Tick t) { return idle_command(t, yaw, 0, c.from); });
				REQUIRE(s.pose == c.from);
				const std::vector<SoldierState> trace = run(motor, s, 120, [&](Tick t) { return idle_command(t, yaw, 0, c.to); });
				int64_t started = -1, finished = -1;
				for (const SoldierState &e : trace) {
					if (started < 0 && (e.events & soldier_events::kPoseStarted) != 0) {
						started = int64_t(e.tick);
					} else if (started >= 0 && finished < 0 && e.transition_ticks == 0 && (e.events & soldier_events::kPoseFinished) != 0) {
						finished = int64_t(e.tick);
					}
				}
				const int64_t n = started >= 0 && finished >= 0 ? finished - started + 1 : -1;
				ticks += " " + std::to_string(n);
				CHECK_MESSAGE(n == int64_t(c.ticks), "point " << p.index << ": " << int(c.from) << " -> " << int(c.to));
				CHECK(started == int64_t(trace.front().tick));
			}
			std::printf("  E1c ticks:%s\n", ticks.c_str());
		}
		std::printf("Metro E1a-E1c: %zu courses, %zu points without a 20 m heading skipped\n", used, skipped);
		CHECK(used == 6);
	}

	TEST_CASE("sim.motor: Metro E1d drops of 9.8 / 10.1 / 46 m at find_drop_spot (fall = h within 1 mm, impact within 1e-3 m/s)") {
		Metro *m = metro();
		if (m == nullptr) {
			return;
		}
		const auto start = std::chrono::steady_clock::now();
		const std::optional<Vec3> drop = find_drop_spot(*m->motor, *m->world);
		REQUIRE(drop.has_value());
		std::printf("Metro drop spot (%.2f, %.4f, %.2f) found in %.3f s\n", double((*drop)[0]), double((*drop)[1]), double((*drop)[2]), seconds_since(start));
		struct Drop {
			float h;
			float min_damage, max_damage;
			bool dies;
		};
		const Drop drops[] = { { 9.8f, 0, 0, false }, { 10.1f, 20, 21, false }, { 46.0f, 100, 100, true } };
		for (const Drop &d : drops) {

			SoldierState s = m->motor->spawn_state({ (*drop)[0], (*drop)[1] + d.h, (*drop)[2] }, 0, 1, 5000, false);
			const float top = s.position[1];
			SoldierState landed;
			bool seen = false;
			for (int i = 0; i < 600 && !seen; ++i) {
				m->motor->step(s, idle_command(s.tick + 1, 0, 0, Pose::Stand));
				if ((s.events & soldier_events::kLanded) != 0) {
					landed = s;
					seen = true;
				}
			}
			REQUIRE(seen);
			const float fall = top - landed.position[1];
			const float expected = std::sqrt(2.0f * 9.81f * d.h);
			std::printf("E1d Metro %.1f m: fell %.5f m, impact %.5f m/s (sqrt(2gh) %.5f), damage %.3f, health %.3f\n", double(d.h), double(fall),
					double(landed.impact_speed), double(expected), double(landed.damage), double(landed.health));
			CHECK(std::fabs(fall - d.h) <= 0.001f);
			CHECK(std::fabs(landed.impact_speed - expected) <= 1e-3f);
			CHECK(landed.damage >= d.min_damage);
			CHECK(landed.damage <= d.max_damage);
			CHECK(((landed.events & soldier_events::kDied) != 0) == d.dies);
			CHECK((landed.mode == MoveMode::Dead) == d.dies);
		}
	}

	TEST_CASE("sim.motor: Metro through the cache (load_static_world_cached, the game's path): cold and warm shapes give the motor the direct build's answers bit for bit") {
		Metro *m = metro();
		if (m == nullptr) {
			return;
		}

		namespace fs = std::filesystem;
		const bf3::test::ScratchDir scratch("motor-cache");
		const fs::path root = scratch.path() / L"cache";
		const auto load = [&](bool p_warm) {
			core::Cache cache;
			core::CacheOptions o;
			o.root = root;
			o.guard = m->reader->write_guard();
			std::string detail;
			REQUIRE_MESSAGE(cache.open(o, &detail) == core::CacheStatus::Ok, detail);
			const auto start = std::chrono::steady_clock::now();
			core::Result<std::shared_ptr<const StaticWorldShapes>> w = load_static_world_cached(&cache, *m->collision.level, *m->collision.world);
			REQUIRE_MESSAGE(w.ok(), (w.ok() ? std::string() : w.error().message));
			cache.close();
			const StaticWorldStats &st = (*w)->stats();
			std::printf("Metro shapes through the cache (%s): %.2f s, world hit %d, %zu tiles hit, %zu cooked\n", p_warm ? "warm" : "cold", seconds_since(start),
					st.world_hit ? 1 : 0, st.tiles_hit, st.tiles_cooked);
			CHECK(st.world_hit == p_warm);
			CHECK(st.tiles_hit == (p_warm ? (*w)->tile_count() : 0));
			return *w;
		};
		const std::shared_ptr<const StaticWorldShapes> cold = load(false);
		const std::shared_ptr<const StaticWorldShapes> warm = load(true);

		const SoldierMotor &motor = *m->motor;
		std::vector<SettleResult> settles;
		for (const SpawnPoint &p : m->points) {
			settles.push_back(settle_spawn(motor, *m->world, p, 1, 1000));
		}
		std::vector<std::optional<uint16_t>> headings;
		for (const SettleResult &r : settles) {
			headings.push_back(r.ok ? find_clear_heading(motor, *m->world, r.state.position, 20.0f) : std::nullopt);
		}
		const std::optional<Vec3> drop = find_drop_spot(motor, *m->world);
		const auto sprint = [](const SoldierMotor &p_motor, SoldierState p_state, uint16_t p_yaw) {
			return run(p_motor, p_state, 120, [&](Tick t) { return move_command(t, kAxisMax, 0, p_yaw, Pose::Stand, buttons::kSprint); });
		};
		std::vector<std::vector<SoldierState>> traces;
		for (size_t i = 0; i < settles.size(); ++i) {
			if (headings[i]) {
				traces.push_back(sprint(motor, settles[i].state, *headings[i]));
			}
		}
		REQUIRE(traces.size() >= 6);

		for (const auto &[name, shapes] : { std::pair{ "cold", cold }, std::pair{ "warm", warm } }) {
			REQUIRE(shapes->tile_count() == m->shapes->tile_count());
			std::unique_ptr<CollisionWorld> world = world_of(shapes);
			SoldierMotor other;
			const core::Status s = other.init(*world, m->params);
			REQUIRE_MESSAGE(s.ok(), (s.ok() ? std::string() : s.error().message));
			size_t settle_diff = 0, heading_diff = 0, trace_diff = 0, ok = 0;
			for (size_t i = 0; i < m->points.size(); ++i) {
				const SettleResult r = settle_spawn(other, *world, m->points[i], 1, 1000);
				ok += r.ok ? 1 : 0;
				const bool same = r.ok == settles[i].ok && r.state == settles[i].state && std::memcmp(&r.lift, &settles[i].lift, sizeof(float)) == 0 &&
						std::memcmp(&r.shift, &settles[i].shift, sizeof(float)) == 0 && std::memcmp(&r.gap, &settles[i].gap, sizeof(float)) == 0;
				settle_diff += same ? 0 : 1;
				CHECK_MESSAGE(same, name << " point " << i);
				const std::optional<uint16_t> h = r.ok ? find_clear_heading(other, *world, r.state.position, 20.0f) : std::nullopt;
				heading_diff += h == headings[i] ? 0 : 1;
				CHECK_MESSAGE(h == headings[i], name << " point " << i);
			}
			size_t t = 0;
			for (size_t i = 0; i < settles.size(); ++i) {
				if (!headings[i]) {
					continue;
				}
				const std::vector<SoldierState> trace = sprint(other, settles[i].state, *headings[i]);
				trace_diff += trace == traces[t] ? 0 : 1;
				CHECK_MESSAGE(trace == traces[t], name << " course at point " << i);
				++t;
			}
			const std::optional<Vec3> d = find_drop_spot(other, *world);
			const bool drop_same =
					d.has_value() == drop.has_value() && (!d || std::memcmp(&*d, &*drop, sizeof(Vec3)) == 0);
			CHECK(drop_same);
			std::printf("Metro motor on the %s cached world: settle %zu / %zu ok; differences from the direct build: %zu settles, %zu headings, "
					"%zu of %zu sprint traces; drop spot %s\n",
					name, ok, m->points.size(), settle_diff, heading_diff, trace_diff, traces.size(), drop_same ? "equal" : "DIFFERS");
			CHECK(ok == 102);
		}
	}

	TEST_CASE("sim.motor: Metro: install unchanged (layout.toc, cas.cat, the .sb / .toc files)") {
		Metro *m = metro();
		if (m == nullptr) {
			return;
		}
		const core::SnapshotDiff diff = core::diff_snapshots(m->before, m->reader->snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
		std::printf("install.unchanged: %s\n", diff.clean() ? "clean" : diff.summary().c_str());
	}
}

namespace {

struct VaultSpotTally {
	size_t vaults = 0;
	size_t on_foot = 0;
};

void vault_spot_case(const VaultSpot &p_spot, const VaultSpotRun &p_run, const char *p_how, float p_press_at,
		VaultSpotTally &r_tally) {
	const VaultSpotPress &p = p_run.press;
	std::printf("    %s, jump at %.1f m: %s %s variant %u D %.2f H %.2f L %.2f, %u ticks, feet up to %.2f m%s%s | at "
				"the press: %s, mode %u, "
				"pose %u, transition %u, %.2f m/s, reach %.2f m, face %.2f m, rays high %.2f middle %.2f low %.2f "
				"sides %.2f %.2f, front "
				"height %.2f, 0.25 m further %.2f\n",
			p_how, double(p_press_at), p_run.vaulted ? "vault" : "no vault",
			p_run.vaulted ? vault_kind_name(VaultKind(p_run.kind)) : "", unsigned(p_run.variant),
			double(p_run.distance), double(p_run.height), double(p_run.length), p_run.ticks, double(p_run.highest),
			p_run.stopped ? ", stopped by a contact" : "", p_run.crossed ? ", over the face" : ", short of the face",
			p.grounded ? "grounded" : "not grounded", unsigned(p.mode), unsigned(p.pose), unsigned(p.transition),
			double(p.speed), double(p.reach), double(p.face), double(p.rays[0]), double(p.rays[1]), double(p.rays[2]),
			double(p.rays[3]), double(p.rays[4]), double(p.front), double(p.further));
	CHECK(p_run.vaulted);
	CHECK(p_run.ended);
	CHECK_FALSE(p_run.stopped);
	CHECK(p_run.crossed);
	CHECK(std::fabs(p_run.distance - p.face) <= 0.15f);
	const bool on_foot = p_run.height <= vault_rules::kMinHeight;
	const bool on_top = std::fabs(p_run.height - p_spot.top) <= 0.15f;
	CHECK_MESSAGE((on_foot || on_top), "measured height " << p_run.height << " m against a " << p_spot.top << " m top");
	r_tally.on_foot += on_foot ? 1 : 0;
	r_tally.vaults += p_run.vaulted && p_run.ended && !p_run.stopped && p_run.crossed ? 1 : 0;
}
void vault_level_case(const char *p_level, const char *p_mode, size_t p_spots, size_t p_on_foot,
		std::array<bool, kVaultKindCount> p_kinds) {
	Metro *m = loaded_level(p_level, p_mode);
	if (m == nullptr) {
		return;
	}
	const std::vector<VaultSpot> spots = find_vault_spots(*m->motor, *m->world, m->points, 24);
	const VaultParams &data = m->motor->params().vault;
	std::printf("%s %s: OptimumHeightOfObject over high %.3f, up %.3f, over low %.3f m\n", p_level, p_mode,
			double(data.plain[size_t(VaultKind::OverHigh)].optimum_height),
			double(data.plain[size_t(VaultKind::UpHigh)].optimum_height),
			double(data.plain[size_t(VaultKind::OverLow)].optimum_height));
	std::printf("%s %s: %zu vault spots (a flat, square, non-terrain face %.0f..%.0f m ahead of a settled start on or "
				"6 m around a spawn point, top %.1f..%.1f m, "
				"clear above for %.1f m beyond, flat run-up)\n",
			p_level, p_mode, spots.size(), double(kVaultSpotRunUp), double(kVaultSpotReach), double(kVaultSpotLowest),
			double(kVaultSpotHighest), double(kVaultSpotClearBeyond));
	CHECK(spots.size() == p_spots);
	std::array<size_t, kVaultKindCount> kinds{};
	VaultSpotTally walks, sprints;
	for (const VaultSpot &spot : spots) {
		CAPTURE(spot.point);
		CAPTURE(spot.yaw);
		std::printf("  point %zu yaw %5u: face %.2f m ahead, top %.2f m\n", spot.point, unsigned(spot.yaw),
				double(spot.face), double(spot.top));
		const VaultSpotRun walk = run_at_vault_spot(*m->motor, *m->world, spot, 1.0f, false);
		const VaultSpotRun sprint = run_at_vault_spot(*m->motor, *m->world, spot, 1.5f, true);
		vault_spot_case(spot, walk, "walk", 1.0f, walks);
		vault_spot_case(spot, sprint, "sprint", 1.5f, sprints);
		for (const VaultSpotRun *run : { &walk, &sprint }) {
			if (run->vaulted) {
				++kinds[std::min<size_t>(run->kind, kVaultKindCount - 1)];
			}
		}
	}
	std::printf("%s %s: %zu / %zu walks and %zu / %zu sprints vault over or onto the obstacle: %zu over high, %zu up, "
				"%zu over low\n",
			p_level, p_mode, walks.vaults, spots.size(), sprints.vaults, spots.size(), kinds[0], kinds[1], kinds[2]);
	std::printf("%s %s: %zu vaults measured the floor-level 0.1 m height: the front ray, 1e-6 m past the face, reached "
				"the floor at its foot\n",
			p_level, p_mode, walks.on_foot + sprints.on_foot);
	CHECK(walks.on_foot + sprints.on_foot == p_on_foot);
	for (size_t k = 0; k < kVaultKindCount; ++k) {
		CHECK_MESSAGE((kinds[k] > 0) == p_kinds[k], vault_kind_name(VaultKind(k)));
	}
	const core::SnapshotDiff diff = core::diff_snapshots(m->before, m->reader->snapshot());
	CHECK_MESSAGE(diff.clean(), diff.summary());
	std::printf("install.unchanged: %s\n", diff.clean() ? "clean" : diff.summary().c_str());
}

}

TEST_SUITE("sim-vault-levels") {
	TEST_CASE("sim.vault: Metro: a soldier running at the level's own low obstacles vaults over or onto each with jump "
			  "pressed 1.0 m "
			  "(walk) and 1.5 m (sprint) from the face") {
		vault_level_case("MP_Subway", "TeamDeathMatch0", 23, 1, { true, true, false });
	}

	TEST_CASE("sim.vault: Caspian Border: a soldier running at the level's own low obstacles vaults over or onto each "
			  "with jump pressed "
			  "1.0 m (walk) and 1.5 m (sprint) from the face") {
		vault_level_case("MP_007", "ConquestLarge0", 10, 1, { true, true, true });
	}
}

namespace {

std::vector<StaticTriangle> river_world() {
	std::vector<StaticTriangle> t;
	add_floor(t, -50.0f, -40.0f, 50.0f, 0.0f, 0.0f);
	add_quad(t, { -50.0f, 0.0f, 0.0f }, { -50.0f, -4.0f, 10.0f }, { 50.0f, -4.0f, 10.0f }, { 50.0f, 0.0f, 0.0f });
	add_floor(t, -50.0f, 10.0f, 50.0f, 60.0f, -4.0f);
	add_floor(t, 100.0f, 10.0f, 120.0f, 60.0f, -2.0f);
	add_floor(t, 120.0f, 10.0f, 140.0f, 60.0f, -1.5f);
	add_floor(t, 140.0f, 10.0f, 160.0f, 60.0f, -1.25f);
	return t;
}

constexpr float kRiverSurface = -1.0f;

std::shared_ptr<const WaterSurface> river_water() {
	WaterBodyMesh mesh;
	const float y = kRiverSurface;
	mesh.triangles.push_back({ Vec3{ -60.0f, y, 2.0f }, Vec3{ -60.0f, y, 70.0f }, Vec3{ 170.0f, y, 70.0f } });
	mesh.triangles.push_back({ Vec3{ -60.0f, y, 2.0f }, Vec3{ 170.0f, y, 70.0f }, Vec3{ 170.0f, y, 2.0f } });
	core::Result<std::shared_ptr<const WaterSurface>> w = WaterSurface::build(std::span<const WaterBodyMesh>(&mesh, 1));
	REQUIRE(w.ok());
	return *w;
}

bool any_event(const std::vector<SoldierState> &p_states, uint16_t p_event) {
	return std::any_of(
			p_states.begin(), p_states.end(), [&](const SoldierState &s) { return (s.events & p_event) != 0; });
}

bool ever_mode(const std::vector<SoldierState> &p_states, MoveMode p_mode) {
	return std::any_of(p_states.begin(), p_states.end(), [&](const SoldierState &s) { return s.mode == p_mode; });
}

bool ever_pose(const std::vector<SoldierState> &p_states, Pose p_pose) {
	return std::any_of(p_states.begin(), p_states.end(), [&](const SoldierState &s) { return s.pose == p_pose; });
}

}

TEST_SUITE("sim-swim-unit") {
	TEST_CASE(
			"sim.swim: the water surface is the height of the triangle under a point, the highest of several, and none "
			"outside them") {
		WaterBodyMesh a;
		a.triangles.push_back({ Vec3{ 0.0f, 10.0f, 0.0f }, Vec3{ 0.0f, 10.0f, 40.0f }, Vec3{ 40.0f, 14.0f, 0.0f } });
		WaterBodyMesh b;
		b.triangles.push_back({ Vec3{ 0.0f, 11.0f, 0.0f }, Vec3{ 0.0f, 11.0f, 10.0f }, Vec3{ 10.0f, 11.0f, 0.0f } });
		const std::array<WaterBodyMesh, 2> bodies{ a, b };
		core::Result<std::shared_ptr<const WaterSurface>> w = WaterSurface::build(bodies);
		REQUIRE(w.ok());
		CHECK((*w)->body_count() == 2);
		CHECK((*w)->triangle_count() == 2);
		CHECK((*w)->height(20.0f, 10.0f).value_or(-1.0f) == doctest::Approx(12.0f));
		CHECK((*w)->height(2.0f, 2.0f).value_or(-1.0f) == doctest::Approx(11.0f));
		CHECK_FALSE((*w)->height(39.0f, 39.0f).has_value());
		CHECK_FALSE((*w)->height(-1.0f, 5.0f).has_value());
		CHECK_FALSE((*w)->height(NAN, 5.0f).has_value());
		core::Result<std::shared_ptr<const WaterSurface>> again = WaterSurface::build(bodies);
		REQUIRE(again.ok());
		CHECK((*again)->digest() == (*w)->digest());
		WaterBodyMesh bad;
		bad.triangles.push_back({ Vec3{ 0.0f, INFINITY, 0.0f }, Vec3{ 1.0f, 0.0f, 0.0f }, Vec3{ 0.0f, 0.0f, 1.0f } });
		CHECK_FALSE(WaterSurface::build(std::span<const WaterBodyMesh>(&bad, 1)).ok());
	}

	TEST_CASE("sim.swim: a soldier walking down a bank into water deeper than WaterDepthLimit swims with the feet "
			  "BodyUnderWater under the surface, cannot jump or crouch there, and walks back out") {
		const MotorParams params = params_with(shipped_tuning());
		REQUIRE(params.swim.present);
		CHECK(params.swim.depth_limit == doctest::Approx(1.4f));
		CHECK(params.swim.body_under_water == doctest::Approx(1.4f));
		Rig r = rig_of(river_world(), params);
		const std::shared_ptr<const WaterSurface> water = river_water();
		r.motor->set_water(water.get());
		SoldierState s = at_rest(*r.motor, { 0.0f, 0.0f, -5.0f });
		const std::vector<SoldierState> in = run(*r.motor, s, 300, [](Tick t) { return move_command(t, 127, 0, 0); });
		const auto first =
				std::find_if(in.begin(), in.end(), [](const SoldierState &x) { return x.mode == MoveMode::Swimming; });
		REQUIRE(first != in.end());
		const SoldierState &before = *(first - 1);
		std::printf("swim: starts at tick %td, feet %.3f m, %.3f m under the surface the tick before\n",
				first - in.begin(), double(first->position[1]), double(kRiverSurface - before.position[1]));
		CHECK(kRiverSurface - before.position[1] > params.swim.depth_limit);
		CHECK(kRiverSurface - before.position[1] < params.swim.depth_limit + 0.2f);
		const std::vector<SoldierState> still =
				run(*r.motor, s, 120, [](Tick t) { return idle_command(t, 0, 0, Pose::Stand); });
		CHECK(s.mode == MoveMode::Swimming);
		CHECK(s.position[1] == doctest::Approx(kRiverSurface - params.swim.body_under_water).epsilon(0.001));
		CHECK(std::fabs(s.velocity[1]) < 0.01f);
		CHECK_FALSE(grounded(s));
		CHECK(s.position[2] > 10.0f);
		CHECK(s.health == doctest::Approx(params.max_health));
		CHECK_FALSE(any_event(in, soldier_events::kDamaged));
		CHECK_FALSE(any_event(still, soldier_events::kDamaged));
		const std::vector<SoldierState> jumps =
				run(*r.motor, s, 30, [](Tick t) { return move_command(t, 0, 0, 0, Pose::Stand, buttons::kJump); });
		CHECK_FALSE(any_event(jumps, soldier_events::kJumped));
		CHECK(s.mode == MoveMode::Swimming);
		const std::vector<SoldierState> crouch =
				run(*r.motor, s, 60, [](Tick t) { return move_command(t, 0, 0, 0, Pose::Crouch); });
		CHECK_FALSE(ever_pose(crouch, Pose::Crouch));
		CHECK(s.target_pose == Pose::Stand);
		run(*r.motor, s, 300, [](Tick t) { return move_command(t, 127, 0, 0); });
		CHECK(horizontal(s.velocity) == doctest::Approx(3.0f).epsilon(0.02));
		const std::vector<SoldierState> out =
				run(*r.motor, s, 1200, [](Tick t) { return move_command(t, 127, 0, 0x8000); });
		std::printf("swim: walked back out to (%.2f, %.2f, %.2f), mode %u\n", double(s.position[0]),
				double(s.position[1]), double(s.position[2]), unsigned(s.mode));
		CHECK(s.mode == MoveMode::OnGround);
		CHECK(grounded(s));
		CHECK(s.position[2] < 0.0f);
		CHECK(s.position[1] == doctest::Approx(0.0f).epsilon(0.02));
		CHECK_FALSE(any_event(out, soldier_events::kDamaged));
		CHECK(s.health == doctest::Approx(params.max_health));
	}

	TEST_CASE("sim.swim: a soldier falling into deep water swims without fall damage") {
		const MotorParams params = params_with(shipped_tuning());
		Rig r = rig_of(river_world(), params);
		const std::shared_ptr<const WaterSurface> water = river_water();
		r.motor->set_water(water.get());
		SoldierState s = r.motor->spawn_state({ 0.0f, 12.0f, 30.0f }, 0, 1, 1000, false);
		const std::vector<SoldierState> fall =
				run(*r.motor, s, 240, [](Tick t) { return idle_command(t, 0, 0, Pose::Stand); });
		CHECK(s.mode == MoveMode::Swimming);
		CHECK(s.position[1] == doctest::Approx(kRiverSurface - params.swim.body_under_water).epsilon(0.001));
		CHECK_FALSE(any_event(fall, soldier_events::kDamaged));
		CHECK_FALSE(any_event(fall, soldier_events::kLanded));
		CHECK(s.health == doctest::Approx(params.max_health));
	}

	TEST_CASE(
			"sim.swim: in shallow water the soldier walks on the bottom; crouch is refused from Crouch Height - 0.3 m "
			"and prone from Prone Height - 0.1 m deep") {
		const MotorParams params = params_with(shipped_tuning());
		Rig r = rig_of(river_world(), params);
		const std::shared_ptr<const WaterSurface> water = river_water();
		r.motor->set_water(water.get());
		struct Plateau {
			float x;
			float y;
			bool crouch;
			bool prone;
		};
		for (const Plateau p : { Plateau{ 110.0f, -2.0f, false, false }, Plateau{ 130.0f, -1.5f, true, false },
					 Plateau{ 150.0f, -1.25f, true, false } }) {
			CAPTURE(p.y);
			SoldierState s = at_rest(*r.motor, { p.x, p.y, 20.0f });
			const std::vector<SoldierState> walk =
					run(*r.motor, s, 120, [](Tick t) { return move_command(t, 127, 0, 0); });
			CHECK_FALSE(ever_mode(walk, MoveMode::Swimming));
			CHECK(grounded(s));
			CHECK(s.position[1] == doctest::Approx(p.y).epsilon(0.02));
			const std::vector<SoldierState> crouch =
					run(*r.motor, s, 60, [](Tick t) { return move_command(t, 0, 0, 0, Pose::Crouch); });
			CHECK(ever_pose(crouch, Pose::Crouch) == p.crouch);
			run(*r.motor, s, 60, [](Tick t) { return move_command(t, 0, 0, 0, Pose::Stand); });
			const std::vector<SoldierState> prone =
					run(*r.motor, s, 90, [](Tick t) { return move_command(t, 0, 0, 0, Pose::Prone); });
			CHECK(ever_pose(prone, Pose::Prone) == p.prone);
			CHECK_FALSE(ever_mode(prone, MoveMode::Swimming));
		}
		SoldierState dry = at_rest(*r.motor, { 0.0f, 0.0f, -20.0f });
		const std::vector<SoldierState> prone =
				run(*r.motor, dry, 90, [](Tick t) { return move_command(t, 0, 0, 0, Pose::Prone); });
		CHECK(ever_pose(prone, Pose::Prone));
	}
}

TEST_SUITE("sim-swim-levels") {
	TEST_CASE("sim.swim: Caspian Border: a soldier walking from a bank into the river swims at the surface the data "
			  "gives, not on the river bed, and walks back out") {
		Metro *m = loaded_level("MP_007", "ConquestLarge0");
		if (m == nullptr) {
			return;
		}
		core::Result<std::vector<core::level::WaterMesh>> meshes =
				core::level::read_water_meshes(*m->collision.level, *m->collision.world);
		REQUIRE_MESSAGE(meshes.ok(), (meshes.ok() ? std::string() : meshes.error().message));
		REQUIRE(meshes->size() == 1);
		std::vector<WaterBodyMesh> bodies;
		float lo = INFINITY, hi = -INFINITY;
		for (const core::level::WaterMesh &mesh : *meshes) {
			for (const std::array<Vec3, 3> &t : mesh.triangles) {
				for (const Vec3 &v : t) {
					lo = std::min(lo, v[1]);
					hi = std::max(hi, v[1]);
				}
			}
			bodies.push_back(WaterBodyMesh{ mesh.triangles });
			std::printf("MP_007 water mesh %s: %zu triangles\n", mesh.asset.c_str(), mesh.triangles.size());
		}
		std::printf("MP_007 water surface y %.3f..%.3f\n", double(lo), double(hi));
		CHECK((*meshes)[0].triangles.size() == 412);
		CHECK(lo == doctest::Approx(129.125f).epsilon(0.0001));
		CHECK(hi == doctest::Approx(130.0f).epsilon(0.0001));
		core::Result<std::shared_ptr<const WaterSurface>> water = WaterSurface::build(bodies);
		REQUIRE(water.ok());
		m->motor->set_water(water->get());
		const std::optional<WaterSpot> spot = find_water_spot(*m->motor, *m->world, **water, m->points);
		REQUIRE(spot.has_value());
		std::printf("MP_007 water spot: bank (%.2f, %.2f, %.2f) yaw %u, %.1f m to (%.2f, %.2f) where the bed is %.2f m "
					"under "
					"the surface at %.2f\n",
				double(spot->bank[0]), double(spot->bank[1]), double(spot->bank[2]), unsigned(spot->yaw),
				double(spot->run), double(spot->deep[0]), double(spot->deep[2]), double(spot->surface - spot->deep[1]),
				double(spot->surface));
		const WaterSpotRun run_in = run_at_water_spot(*m->motor, *m->world, **water, *spot);
		m->motor->set_water(nullptr);
		std::printf("MP_007 water run: reached %d, %u ticks swimming from tick %u, feet %.3f m with the surface at "
					"%.3f and "
					"the bed at %.3f, mode %u; back out %d at (%.2f, %.2f, %.2f) mode %u, health %.1f\n",
				int(run_in.reached), run_in.swim_ticks, run_in.first_swim_tick, double(run_in.in.position[1]),
				double(run_in.surface), double(run_in.bed), unsigned(run_in.in.mode), int(run_in.left),
				double(run_in.out.position[0]), double(run_in.out.position[1]), double(run_in.out.position[2]),
				unsigned(run_in.out.mode), double(run_in.out.health));
		CHECK(run_in.reached);
		CHECK(run_in.in.mode == MoveMode::Swimming);
		CHECK(run_in.in.position[1] ==
				doctest::Approx(run_in.surface - m->params.swim.body_under_water).epsilon(0.0002));
		CHECK(run_in.in.position[1] - run_in.bed >= 0.5f);
		CHECK(run_in.left);
		CHECK(run_in.out.health == doctest::Approx(m->params.max_health));
		const core::SnapshotDiff diff = core::diff_snapshots(m->before, m->reader->snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
		std::printf("install.unchanged: %s\n", diff.clean() ? "clean" : diff.summary().c_str());
	}
}

namespace {

// SOURCE: notes R16-SM-vectors V1 (a vertical 5.0 m ladder with its base on the ground), built here as a 0.1 m deep
// ladder body in front of a 5 m block whose top is the platform.
constexpr float kLadderHeight = 5.0f;
constexpr float kLadderDepth = 0.1f;

struct LadderRig {
	Rig rig;
	std::shared_ptr<const LadderSet> ladders;
};

LadderRig ladder_rig() {
	std::vector<StaticTriangle> t;
	add_floor(t, -40.0f, -40.0f, 40.0f, 40.0f, 0.0f);
	add_box(t, { -5.0f, 0.0f, -6.0f }, { 5.0f, kLadderHeight, 0.0f });
	add_box(t, { -0.3f, 0.0f, 0.0f }, { 0.3f, kLadderHeight, kLadderDepth });
	LadderRig r{ rig_of(t, params_with(shipped_tuning())), nullptr };
	LadderVolume v;
	v.origin = { 0.0f, 0.0f, 0.5f * kLadderDepth };
	v.min = { -0.3f, 0.0f, -0.5f * kLadderDepth };
	v.max = { 0.3f, kLadderHeight, 0.5f * kLadderDepth };
	core::Result<std::shared_ptr<const LadderSet>> set = LadderSet::build(std::span<const LadderVolume>(&v, 1));
	REQUIRE(set.ok());
	r.ladders = *set;
	r.rig.motor->set_ladders(r.ladders.get());
	return r;
}

constexpr uint16_t kFaceLadder = 32768;

Command ladder_command(
		Tick p_tick, int8_t p_forward, uint16_t p_yaw, float p_pitch_degrees = 0.0f, uint32_t p_buttons = 0) {
	Command c = move_command(p_tick, p_forward, 0, p_yaw, Pose::Stand, p_buttons);
	c.pitch = quantize_pitch(p_pitch_degrees * kPi / 180.0f);
	return c;
}

SoldierState walk_onto_ladder(const LadderRig &p_r, uint32_t *r_ticks = nullptr) {
	SoldierState s = at_rest(*p_r.rig.motor, { 0.0f, 0.0f, 2.0f }, kFaceLadder);
	for (uint32_t i = 0; i < 120; ++i) {
		p_r.rig.motor->step(s, ladder_command(s.tick + 1, 127, kFaceLadder));
		if (s.mode == MoveMode::Climbing) {
			if (r_ticks != nullptr) {
				*r_ticks = i + 1;
			}
			return s;
		}
	}
	FAIL("the walker never reached the ladder");
	return s;
}

}

TEST_SUITE("sim-ladder-unit") {
	TEST_CASE("sim.ladder: R16-SM-vectors V1 at 60 Hz: walk into a 5 m ladder, snap, climb at 1.32 m/s, climb off over "
			  "the top in 0.75 + 0.75 s and stand on the platform") {
		LadderRig r = ladder_rig();
		const SoldierMotor &motor = *r.rig.motor;
		const LadderParams &lp = motor.params().ladder;
		REQUIRE(lp.present);
		uint32_t walked = 0;
		SoldierState s = walk_onto_ladder(r, &walked);
		const float radius = motor.params().radius;
		const float pad = motor.params().tuning.character_padding;
		std::printf("V1: snapped after %u ticks of walking at (%.4f, %.4f, %.4f)\n", walked, double(s.position[0]),
				double(s.position[1]), double(s.position[2]));
		CHECK(s.position[0] == doctest::Approx(0.0f).epsilon(1e-6));
		CHECK(s.position[2] == doctest::Approx(0.5f * kLadderDepth + radius + pad + 0.5f * kLadderDepth).epsilon(1e-5));
		CHECK(s.ladder.phase == LadderPhase::Entering);

		const float y0 = s.position[1];
		motor.step(s, ladder_command(s.tick + 1, 127, kFaceLadder));
		CHECK(s.mode == MoveMode::Climbing);
		CHECK(s.ladder.phase == LadderPhase::Climbing);
		CHECK(s.velocity[1] == doctest::Approx(1.32f).epsilon(1e-4));
		CHECK(s.position[1] - y0 == doctest::Approx(1.32f * kTickSeconds).epsilon(1e-3));

		uint32_t climb = 1, off_up = 0, off_over = 0, total = 1;
		float last_y = s.position[1];
		float off_up_step = 0.0f, off_over_step = 0.0f;
		Vec3 last = s.position;
		while (s.mode == MoveMode::Climbing && total < 600) {
			motor.step(s, ladder_command(s.tick + 1, 127, kFaceLadder));
			++total;
			if (s.mode != MoveMode::Climbing) {
				break;
			}
			if (s.ladder.phase == LadderPhase::Climbing && off_over == 0) {
				++climb;
				CHECK(s.position[1] - last_y == doctest::Approx(1.32f * kTickSeconds).epsilon(2e-3));
			} else if (s.ladder.phase == LadderPhase::OffUp) {
				off_up_step = s.position[1] - last_y;
				++off_up;
			} else if (s.ladder.phase == LadderPhase::OffOver) {
				off_over_step = last[2] - s.position[2];
				++off_over;
			}
			last_y = s.position[1];
			last = s.position;
		}
		std::printf(
				"V1: %u climbing ticks, %u off-up (%.6f m per tick), %u off-over (%.6f m per tick), %u ticks in all; "
				"then mode %u at (%.4f, %.4f, %.4f)\n",
				climb, off_up, double(off_up_step), off_over, double(off_over_step), total, unsigned(s.mode),
				double(s.position[0]), double(s.position[1]), double(s.position[2]));
		const float vd = lp.off_vertical_distance;
		CHECK(off_up_step == doctest::Approx(vd * kTickSeconds / lp.off_vertical_time).epsilon(1e-3));
		CHECK(off_over_step ==
				doctest::Approx(lp.off_horizontal_distance * kTickSeconds / lp.off_horizontal_time).epsilon(1e-3));
		CHECK(float(climb) * kTickSeconds == doctest::Approx((kLadderHeight - vd) / 1.32f).epsilon(0.02));
		CHECK(float(off_up) * kTickSeconds == doctest::Approx(lp.off_vertical_time).epsilon(0.05));
		CHECK(float(off_over) * kTickSeconds == doctest::Approx(lp.off_horizontal_time).epsilon(0.05));
		CHECK(s.mode == MoveMode::OnGround);
		CHECK(s.position[2] < 0.0f);
		CHECK(s.position[1] >= kLadderHeight - 0.05f);
		for (int i = 0; i < 30; ++i) {
			motor.step(s, ladder_command(s.tick + 1, 0, kFaceLadder));
		}
		CHECK(grounded(s));
		CHECK(s.position[1] == doctest::Approx(kLadderHeight).epsilon(0.002));
		CHECK(s.health == doctest::Approx(motor.params().max_health));
	}

	TEST_CASE("sim.ladder: R16-SM-ladder variants: looking 40 degrees down climbs down, backing off at the bottom "
			  "pushes 5 m/s away onto the ground, a jump pushes off into the air, turning away drops off") {
		LadderRig r = ladder_rig();
		const SoldierMotor &motor = *r.rig.motor;
		SoldierState s = walk_onto_ladder(r);
		for (int i = 0; i < 90; ++i) {
			motor.step(s, ladder_command(s.tick + 1, 127, kFaceLadder));
		}
		REQUIRE(s.mode == MoveMode::Climbing);
		const float high = s.position[1];
		motor.step(s, ladder_command(s.tick + 1, 127, kFaceLadder, -40.0f));
		CHECK(s.velocity[1] == doctest::Approx(-1.32f).epsilon(1e-4));
		CHECK(s.position[1] < high);
		SoldierState jumper = s;
		SoldierState turner = s;

		uint32_t down = 0;
		while (s.mode == MoveMode::Climbing && down < 600) {
			motor.step(s, ladder_command(s.tick + 1, -127, kFaceLadder, 0.0f));
			++down;
		}
		std::printf("back-off: left the ladder after %u ticks at y %.4f, velocity (%.3f, %.3f, %.3f), mode %u\n", down,
				double(s.position[1]), double(s.velocity[0]), double(s.velocity[1]), double(s.velocity[2]),
				unsigned(s.mode));
		CHECK(s.mode == MoveMode::OnGround);
		CHECK(s.position[1] < 0.1f);
		CHECK(s.velocity[2] > 1.0f);

		for (const int8_t forward : { int8_t(0), int8_t(127) }) {
			SoldierState j = jumper;
			motor.step(j, ladder_command(j.tick + 1, forward, kFaceLadder, 0.0f, buttons::kJump));
			CHECK(j.mode != MoveMode::Climbing);
			CHECK(j.velocity[2] == doctest::Approx(5.0f).epsilon(0.1));
			bool regrabbed = false;
			float farthest = j.position[2];
			for (int i = 0; i < 120 && !grounded(j) && !regrabbed; ++i) {
				motor.step(j, ladder_command(j.tick + 1, forward, kFaceLadder));
				regrabbed |= j.mode == MoveMode::Climbing;
				farthest = std::max(farthest, j.position[2]);
			}
			std::printf("jump-off with forward %d: %.3f m out at most, landed at z %.3f, regrabbed %d\n", int(forward),
					double(farthest), double(j.position[2]), int(regrabbed));
			CHECK(farthest > 0.6f);
			if (forward == 0) {
				CHECK_FALSE(regrabbed);
				CHECK(grounded(j));
				CHECK(j.position[2] > 1.0f);
			}
		}

		const uint16_t away = uint16_t(kFaceLadder + uint16_t(100.0f / 360.0f * 65536.0f));
		motor.step(turner, ladder_command(turner.tick + 1, 127, away));
		motor.step(turner, ladder_command(turner.tick + 1, 127, away));
		CHECK(turner.mode != MoveMode::Climbing);
		CHECK(turner.ladder == LadderState{});
	}

	TEST_CASE("sim.ladder: R16-SM-vectors V2 as its checker reads it: the top approach looking down snaps 0.5 m below "
			  "the top, lowers 1.05 x ClimbOffVerticalDistance in 0.75 s steps and, still facing out, drops off") {
		LadderRig r = ladder_rig();
		const SoldierMotor &motor = *r.rig.motor;
		const LadderParams &lp = motor.params().ladder;
		const uint16_t out = 0;
		SoldierState s = at_rest(motor, { 0.0f, kLadderHeight, -1.5f }, out);
		uint32_t ticks = 0;
		while (s.mode != MoveMode::Climbing && ticks < 120) {
			motor.step(s, ladder_command(s.tick + 1, 127, out, -15.0f));
			++ticks;
		}
		REQUIRE(s.mode == MoveMode::Climbing);
		CHECK(s.position[1] == doctest::Approx(kLadderHeight - 0.5f).epsilon(1e-4));
		CHECK(s.velocity == Vec3{ 0.0f, 0.0f, 0.0f });
		uint32_t lowered = 0;
		float step = 0.0f;
		float last = s.position[1];
		for (;;) {
			motor.step(s, ladder_command(s.tick + 1, 127, out, -15.0f));
			if (s.mode != MoveMode::Climbing || s.ladder.phase != LadderPhase::Mounting) {
				break;
			}
			step = last - s.position[1];
			last = s.position[1];
			++lowered;
		}
		std::printf("V2: %u lowering ticks of %.6f m, then mode %u phase %u at y %.4f\n", lowered, double(step),
				unsigned(s.mode), unsigned(s.ladder.phase), double(s.position[1]));
		CHECK(step == doctest::Approx(lp.off_vertical_distance * kTickSeconds / lp.off_vertical_time).epsilon(1e-3));
		CHECK(kLadderHeight - s.position[1] >= ladder_rules::kTopMountEnd * lp.off_vertical_distance);
		motor.step(s, ladder_command(s.tick + 1, 127, out, -15.0f));
		CHECK(s.mode == MoveMode::InAir);
	}

	TEST_CASE("sim.ladder: R16-SM-ladder B: a soldier falling faster than FreeFallVelocity past the face, facing it "
			  "with forward held, cannot grab the ladder and lands with the fall's damage") {
		LadderRig r = ladder_rig();
		const SoldierMotor &motor = *r.rig.motor;
		SoldierState s = motor.spawn_state({ 0.0f, 25.0f, 0.47f }, kFaceLadder, 1, 1000, false);
		bool climbed = false;
		bool fell = false;
		for (int i = 0; i < 240 && !grounded(s); ++i) {
			motor.step(s, ladder_command(s.tick + 1, 127, kFaceLadder));
			climbed |= s.mode == MoveMode::Climbing;
			fell |= s.mode == MoveMode::Falling;
		}
		std::printf("fast fall: landed at y %.3f with %.1f damage, health %.1f, climbed %d\n", double(s.position[1]),
				double(s.damage), double(s.health), int(climbed));
		CHECK(fell);
		CHECK_FALSE(climbed);
		CHECK(grounded(s));
		CHECK(s.health < motor.params().max_health);
	}

	TEST_CASE("sim.ladder: without ladders, or walking backwards away from one, nobody climbs") {
		LadderRig r = ladder_rig();
		const SoldierMotor &motor = *r.rig.motor;
		SoldierState s = at_rest(motor, { 0.0f, 0.0f, 2.0f }, 0);
		for (int i = 0; i < 120; ++i) {
			motor.step(s, ladder_command(s.tick + 1, -127, 0));
		}
		CHECK(s.mode != MoveMode::Climbing);
		r.rig.motor->set_ladders(nullptr);
		SoldierState plain = at_rest(motor, { 0.0f, 0.0f, 2.0f }, kFaceLadder);
		for (int i = 0; i < 120; ++i) {
			motor.step(plain, ladder_command(plain.tick + 1, 127, kFaceLadder));
			CHECK(plain.mode != MoveMode::Climbing);
		}
		CHECK(plain.position[2] > 0.0f);
	}
}

namespace {

struct LadderRun {
	bool reached = false;
	bool left = false;
	uint32_t walk_ticks = 0;
	uint32_t climb_ticks = 0;
	float start_y = 0;
	float top_y = 0;
	float max_y = 0;
	SoldierState end;
};

LadderRun climb_level_ladder(const SoldierMotor &p_motor, const CollisionWorld &p_world, const LadderVolume &p_v) {
	LadderRun out;
	const float radius = p_motor.params().radius;
	const float reach = radius + p_motor.params().tuning.character_padding + 0.5f * (p_v.max[2] - p_v.min[2]) + 1.5f;
	Vec3 start = p_v.origin;
	for (size_t k = 0; k < 3; ++k) {
		start[k] += p_v.out[k] * reach + p_v.up[k] * (p_v.min[1] + 1.0f);
	}
	StaticHit hit;
	REQUIRE(p_world.ground_below(start, 3.0f, query_mask::kMovement, &hit));
	const uint16_t yaw = quantize_yaw(std::atan2(-p_v.out[0], -p_v.out[2]));
	SoldierState s = at_rest(p_motor, hit.position, yaw);
	out.start_y = s.position[1];
	out.max_y = s.position[1];
	out.top_y = ladder_top(p_v);
	for (uint32_t i = 0; i < 180 && s.mode != MoveMode::Climbing; ++i) {
		p_motor.step(s, ladder_command(s.tick + 1, 127, yaw));
		++out.walk_ticks;
		out.max_y = std::max(out.max_y, s.position[1]);
	}
	out.reached = s.mode == MoveMode::Climbing;
	for (uint32_t i = 0; i < 1800 && s.mode == MoveMode::Climbing; ++i) {
		p_motor.step(s, ladder_command(s.tick + 1, 127, yaw));
		++out.climb_ticks;
		out.max_y = std::max(out.max_y, s.position[1]);
	}
	out.left = s.mode != MoveMode::Climbing;
	for (int i = 0; i < 60; ++i) {
		p_motor.step(s, ladder_command(s.tick + 1, 0, yaw));
	}
	out.end = s;
	return out;
}

}

TEST_SUITE("sim-ladder-levels") {
	TEST_CASE("sim.ladder: Caspian Border: the two ladder_04_5m ladders from their Havok bodies; a soldier walks into "
			  "each, climbs it at the data's speed and climbs off onto what is at its top (no ladders: never climbs)") {
		Metro *m = loaded_level("MP_007", "ConquestLarge0");
		if (m == nullptr) {
			return;
		}
		core::Result<core::level::LadderRead> read =
				core::level::read_ladders(*m->collision.level, *m->collision.world);
		REQUIRE_MESSAGE(read.ok(), (read.ok() ? std::string() : read.error().message));
		const std::vector<core::level::LadderPlacement> *placed = &read->ladders;
		CHECK(read->hidden == 0);
		CHECK(read->unbuilt == 0);
		std::vector<LadderVolume> volumes;
		for (const core::level::LadderPlacement &l : *placed) {
			const LadderVolume v = ladder_volume(l.frame, l.local_min, l.local_max);
			std::printf("MP_007 ladder %s: %zu triangles, local box (%.4f, %.4f, %.4f)..(%.4f, %.4f, %.4f), origin "
						"(%.3f, %.3f, %.3f), up (%.3f, %.3f, %.3f), out (%.3f, %.3f, %.3f), top %.3f\n",
					l.res.c_str(), l.triangles, double(v.min[0]), double(v.min[1]), double(v.min[2]), double(v.max[0]),
					double(v.max[1]), double(v.max[2]), double(v.origin[0]), double(v.origin[1]), double(v.origin[2]),
					double(v.up[0]), double(v.up[1]), double(v.up[2]), double(v.out[0]), double(v.out[1]),
					double(v.out[2]), double(ladder_top(v)));
			volumes.push_back(v);
		}
		REQUIRE(placed->size() == 2);
		for (const core::level::LadderPlacement &l : *placed) {
			CHECK(l.res == "Objects/Ladder_04/Ladder_04_5m_Physics_0_Win32");
		}
		core::Result<std::shared_ptr<const LadderSet>> set = LadderSet::build(volumes);
		REQUIRE(set.ok());
		const LadderParams &lp = m->motor->params().ladder;
		REQUIRE(lp.present);
		for (const LadderVolume &v : volumes) {
			m->motor->set_ladders(nullptr);
			const LadderRun plain = climb_level_ladder(*m->motor, *m->world, v);
			m->motor->set_ladders(set->get());
			const LadderRun run = climb_level_ladder(*m->motor, *m->world, v);
			m->motor->set_ladders(nullptr);
			const float rise = v.max[1] - (run.start_y - v.origin[1]);
			const float expected =
					(rise - lp.off_vertical_distance) / 1.32f + lp.off_vertical_time + lp.off_horizontal_time;
			std::printf("MP_007 ladder at (%.2f, %.2f, %.2f): no ladders: max rise %.3f m; ladders: walked %u ticks, "
						"climbed %u ticks (%.2f s, rules give %.2f s), mode %u at (%.3f, %.3f, %.3f), top %.3f, "
						"health %.1f\n",
					double(v.origin[0]), double(v.origin[1]), double(v.origin[2]), double(plain.max_y - plain.start_y),
					run.walk_ticks, run.climb_ticks, double(float(run.climb_ticks) * kTickSeconds), double(expected),
					unsigned(run.end.mode), double(run.end.position[0]), double(run.end.position[1]),
					double(run.end.position[2]), double(run.top_y), double(run.end.health));
			CHECK(plain.max_y - plain.start_y < 0.5f);
			CHECK(run.reached);
			CHECK(run.left);
			CHECK(float(run.climb_ticks) * kTickSeconds == doctest::Approx(expected).epsilon(0.05));
			CHECK(run.end.position[1] >= run.top_y - 0.1f);
			CHECK(grounded(run.end));
			CHECK(run.end.health == doctest::Approx(m->params.max_health));
		}
		const core::SnapshotDiff diff = core::diff_snapshots(m->before, m->reader->snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
		std::printf("install.unchanged: %s\n", diff.clean() ? "clean" : diff.summary().c_str());
	}
}

TEST_SUITE("sim-dive-unit") {
	TEST_CASE(
			"sim.dive: R16-SM-vectors V3 at 60 Hz: prone pressed in a full sprint dives 6.25 m/s for 0.4 s and 2.5 m/s "
			"to 0.6 s along the stored facing, prone at once, then the prone row's -15 decay stops it") {
		Rig r = rig_of(flat_world(), params_with(shipped_tuning()));
		const SoldierMotor &motor = *r.motor;
		REQUIRE(motor.params().vault.dive);
		SoldierState s = at_rest(motor, { 0.0f, 0.0f, 0.0f }, 0);
		for (int i = 0; i < 120; ++i) {
			motor.step(s, move_command(s.tick + 1, 127, 0, 0, Pose::Stand, buttons::kSprint));
		}
		REQUIRE((s.flags & soldier_flags::kSprinting) != 0);
		CHECK(s.velocity[2] == doctest::Approx(6.5f).epsilon(0.01));
		const float z0 = s.position[2];
		motor.step(s, move_command(s.tick + 1, 127, 0, 0, Pose::Prone, buttons::kSprint | buttons::kProne));
		CHECK(s.mode == MoveMode::AnimationControlled);
		CHECK(s.vault.kind == kSprintToProneMove);
		CHECK(s.pose == Pose::Prone);
		CHECK(s.target_pose == Pose::Prone);
		CHECK((s.events & soldier_events::kVaulted) == 0);
		uint32_t curve = 1;
		float fast = s.velocity[2];
		float slow = 0.0f;
		while (s.mode == MoveMode::AnimationControlled && curve < 120) {
			const float before = s.position[2];
			motor.step(s, move_command(s.tick + 1, 0, 0, 7000, Pose::Prone));
			if (s.mode != MoveMode::AnimationControlled) {
				std::printf("V3: end tick moved %.5f m (the carried velocity)\n", double(s.position[2] - before));
				CHECK(s.position[2] - before == doctest::Approx(2.5f * kTickSeconds).epsilon(0.01));
				break;
			}
			++curve;
			slow = s.velocity[2];
			CHECK(std::fabs(s.position[0]) < 1e-4f);
		}
		const float curve_distance = s.position[2] - z0 - 2.5f * kTickSeconds;
		std::printf("V3: %u curve ticks (first %.4f m/s, last %.4f m/s), %.5f m of curve, then mode %u pose %u\n",
				curve, double(fast), double(slow), double(curve_distance), unsigned(s.mode), unsigned(s.pose));
		CHECK(fast == doctest::Approx(6.25f).epsilon(1e-3));
		CHECK(slow == doctest::Approx(2.5f).epsilon(1e-3));
		CHECK(curve == 35);
		CHECK(curve_distance == doctest::Approx(2.5f + 0.5f * (35.0f / 60.0f - 0.4f) / 0.2f).epsilon(1e-3));
		CHECK(s.mode == MoveMode::OnGround);
		CHECK(s.pose == Pose::Prone);
		uint32_t decay = 0;
		while (horizontal(s.velocity) > 0.0f && decay < 60) {
			motor.step(s, move_command(s.tick + 1, 0, 0, 7000, Pose::Prone));
			++decay;
		}
		std::printf("V3: stopped %u ticks later, %.4f m from the press\n", decay, double(s.position[2] - z0));
		CHECK(decay == doctest::Approx(2.5f / 15.0f / kTickSeconds).epsilon(0.1));
		CHECK(s.position[2] - z0 ==
				doctest::Approx(curve_distance + 2.5f * kTickSeconds + 2.5f * 2.5f / 30.0f).epsilon(0.01));
		CHECK(s.pose == Pose::Prone);
		CHECK(s.health == doctest::Approx(motor.params().max_health));
	}

	TEST_CASE("sim.dive: a prone soldier holding sprint and forward with prone still requested stands and runs; only "
			  "a fresh prone press in a sprint dives") {
		Rig r = rig_of(flat_world(), params_with(shipped_tuning()));
		const SoldierMotor &motor = *r.motor;
		SoldierState s = at_rest(motor, { 0.0f, 0.0f, 0.0f }, 0);
		for (int i = 0; i < 90; ++i) {
			motor.step(s, move_command(s.tick + 1, 0, 0, 0, Pose::Prone));
		}
		REQUIRE(s.pose == Pose::Prone);
		bool dived = false;
		for (int i = 0; i < 180; ++i) {
			motor.step(s, move_command(s.tick + 1, 127, 0, 0, Pose::Prone, buttons::kSprint));
			dived |= s.mode == MoveMode::AnimationControlled;
		}
		CHECK_FALSE(dived);
		CHECK(s.pose == Pose::Stand);
		CHECK((s.flags & soldier_flags::kSprinting) != 0);
		motor.step(s, move_command(s.tick + 1, 127, 0, 0, Pose::Prone, buttons::kSprint | buttons::kProne));
		CHECK(s.mode == MoveMode::AnimationControlled);
	}

	TEST_CASE("sim.dive: prone without sprint is the normal pose change and no dive") {
		Rig r = rig_of(flat_world(), params_with(shipped_tuning()));
		const SoldierMotor &motor = *r.motor;
		SoldierState s = at_rest(motor, { 0.0f, 0.0f, 0.0f }, 0);
		for (int i = 0; i < 60; ++i) {
			motor.step(s, move_command(s.tick + 1, 127, 0, 0, Pose::Stand));
		}
		motor.step(s, move_command(s.tick + 1, 127, 0, 0, Pose::Prone, buttons::kProne));
		CHECK(s.mode == MoveMode::OnGround);
		CHECK(s.pose == Pose::Stand);
		CHECK(s.target_pose == Pose::Prone);
	}
}

struct SlideRun {
	std::vector<SoldierState> trace;
	size_t first = 0;
	size_t count = 0;
};

SlideRun slide_down_bank(int8_t p_forward, int8_t p_right) {
	std::vector<StaticTriangle> t;
	const float tan55 = std::tan(55.0f * kPi / 180.0f);
	const float run_z = 10.0f / tan55;
	add_floor(t, -20.0f, run_z, 20.0f, 40.0f, 0.0f);
	add_quad(t, { -20.0f, 10.0f, 0.0f }, { 20.0f, 10.0f, 0.0f }, { 20.0f, 0.0f, run_z }, { -20.0f, 0.0f, run_z });
	Rig r = rig_of(t, params_with(shipped_tuning()));
	REQUIRE(r.motor->params().slide.present);
	// WHY: the quad's two triangles meet on a diagonal that reaches x = 16 only 1 m above the floor; Jolt's contact
	// on that internal edge is walkable and would end the slide early.
	SoldierState s = r.motor->spawn_state({ 16.0f, 10.0f - 0.5f * tan55 + 0.3f, 0.5f }, 0, 1, 100, false);
	SlideRun out;
	bool started = false;
	bool ended = false;
	for (int i = 0; i < 240; ++i) {
		const bool input = started && !ended;
		r.motor->step(s, move_command(s.tick + 1, input ? p_forward : 0, input ? p_right : 0, 0));
		out.trace.push_back(s);
		if (s.mode == MoveMode::Sliding && !ended) {
			out.first = started ? out.first : out.trace.size() - 1;
			started = true;
			++out.count;
		} else if (started) {
			ended = true;
		}
	}
	return out;
}

float downhill(const Vec3 &p_v) {
	const float a = 55.0f * kPi / 180.0f;
	return -p_v[1] * std::sin(a) + p_v[2] * std::cos(a);
}

TEST_SUITE("sim-slide-unit") {
	TEST_CASE("sim.slide: R16-SM-vectors V4 at 60 Hz: on a 55 degree bank the soldier slides (never Falling), gaining "
			  "g dt a tick that the slope turns into g sin(55) dt downhill, no sideways drift, OnGround on the floor") {
		const SlideRun idle = slide_down_bank(0, 0);
		REQUIRE(idle.count > 40);
		bool falling = false;
		for (const SoldierState &e : idle.trace) {
			falling = falling || e.mode == MoveMode::Falling;
		}
		const size_t a = idle.first + 5;
		const size_t b = idle.first + 35;
		const float gain = (downhill(idle.trace[b].velocity) - downhill(idle.trace[a].velocity)) / float(b - a);
		const float want = 9.81f * std::sin(55.0f * kPi / 180.0f) * kTickSeconds;
		float drift = 0.0f;
		for (size_t i = idle.first; i < idle.first + idle.count; ++i) {
			drift = std::max(drift, std::fabs(idle.trace[i].velocity[0]));
		}
		std::printf("V4: %zu Sliding ticks from tick %zu, %.5f m/s a tick downhill (g sin55 dt %.5f), sideways %.6f\n",
				idle.count, idle.first + 1, double(gain), double(want), double(drift));
		CHECK_FALSE(falling);
		CHECK(gain == doctest::Approx(want).epsilon(0.01));
		CHECK(drift < 1e-4f);
		CHECK(idle.trace.back().mode == MoveMode::OnGround);
		CHECK(grounded(idle.trace.back()));
		CHECK(idle.trace.back().health == 100.0f);
	}

	TEST_CASE("sim.slide: R16-SM-slide A3: steering keeps only the change along the contour; strafe x "
			  "HorizontalInputScale reaches the Sliding row's speed sideways, forward input changes nothing") {
		const MotorParams params = params_with(shipped_tuning());
		const PoseParams &stand = params.poses[size_t(Pose::Stand)];
		const float m = params.slide.horizontal_input_scale;
		const float want = stand.sliding.velocity * stand.sliding.right * eval(stand.throttle, m);
		const SlideRun idle = slide_down_bank(0, 0);
		const SlideRun strafe = slide_down_bank(0, kAxisMax);
		const SlideRun forward = slide_down_bank(kAxisMax, 0);
		REQUIRE(strafe.count > 50);
		REQUIRE(forward.count > 50);
		const size_t at = strafe.first + 40;
		const SoldierState &e = strafe.trace[at];
		std::printf("A3: strafe sideways %.4f m/s after 40 Sliding ticks (row %.4f), downhill %.4f vs idle %.4f; "
					"forward input sideways %.6f, downhill %.4f\n",
				double(e.velocity[0]), double(want), double(downhill(e.velocity)),
				double(downhill(idle.trace[at].velocity)), double(forward.trace[at].velocity[0]),
				double(downhill(forward.trace[at].velocity)));
		CHECK(m == doctest::Approx(0.3f));
		CHECK(e.mode == MoveMode::Sliding);
		CHECK(-e.velocity[0] == doctest::Approx(want).epsilon(0.02));
		CHECK(downhill(e.velocity) == doctest::Approx(downhill(idle.trace[at].velocity)).epsilon(0.01));
		CHECK(std::fabs(forward.trace[at].velocity[0]) < 1e-4f);
		CHECK(downhill(forward.trace[at].velocity) == doctest::Approx(downhill(idle.trace[at].velocity)).epsilon(1e-4));
		CHECK(forward.first == idle.first);
		CHECK(strafe.first == idle.first);
	}
}

Vec3 chute_glide(const ParachuteParams &p_params, float p_throttle, float p_strafe, uint32_t p_ticks,
		ParachuteState *r_state = nullptr, std::vector<Vec3> *r_trace = nullptr) {
	const float dt = 1.0f / 30.0f;
	ParachuteState c = open_parachute(quantize_yaw(kPi));
	Vec3 v{ 0.0f, -16.5f, 0.0f };
	for (uint32_t i = 0; i < p_ticks; ++i) {
		v = parachute_velocity(p_params, c, v, p_throttle, p_strafe, 9.81f, dt, 30.0f);
		v[1] -= 9.81f * dt;
		if (r_trace != nullptr) {
			r_trace->push_back(v);
		}
	}
	if (r_state != nullptr) {
		*r_state = c;
	}
	return v;
}

TEST_SUITE("sim-chute-unit") {
	TEST_CASE("sim.chute: R16-SM-parachute's test vectors at 30 Hz: opened at 16.5 m/s, ticks 1 / 2 / 10 / 30; after "
			  "30 s no input sinks 6.46 and glides 8.18 m/s along the facing, throttle 10.5 / 11.06, brake 5.00 and "
			  "0.5 m/s backward") {
		const MotorParams params = params_with(shipped_tuning());
		const ParachuteParams &c = params.parachute;
		REQUIRE(c.present);
		const ParachuteState open = open_parachute(quantize_yaw(kPi));
		CHECK(open.forward[2] == doctest::Approx(1.0f));
		CHECK(open.right[0] == doctest::Approx(1.0f));
		CHECK(open.up[1] == doctest::Approx(1.0f));
		CHECK(open.deploy == 0.0f);
		std::vector<Vec3> trace;
		chute_glide(c, 0.0f, 0.0f, 30, nullptr, &trace);
		std::printf("chute: ticks 1 %.4f, 2 %.4f, 10 %.4f, 30 %.4f (glide %.4f)\n", double(trace[0][1]),
				double(trace[1][1]), double(trace[9][1]), double(trace[29][1]), double(trace[29][2]));
		CHECK(trace[0][1] == doctest::Approx(-16.827f).epsilon(1e-4));
		CHECK(trace[1][1] == doctest::Approx(-17.0305f).epsilon(1e-4));
		CHECK(trace[9][1] == doctest::Approx(-14.6454f).epsilon(1e-3));
		CHECK(trace[29][1] == doctest::Approx(-8.5155f).epsilon(1e-3));
		CHECK(trace[29][2] == doctest::Approx(-4.1877f).epsilon(1e-3));
		const Vec3 idle = chute_glide(c, 0.0f, 0.0f, 900);
		const Vec3 throttle = chute_glide(c, 1.0f, 0.0f, 900);
		const Vec3 brake = chute_glide(c, -1.0f, 0.0f, 900);
		std::printf("chute 30 s: idle %.4f / %.4f, throttle %.4f / %.4f, brake %.4f / %.4f\n", double(idle[1]),
				double(idle[2]), double(throttle[1]), double(throttle[2]), double(brake[1]), double(brake[2]));
		CHECK(idle[1] == doctest::Approx(-6.46f).epsilon(2e-3));
		CHECK(idle[2] == doctest::Approx(-8.18f).epsilon(2e-3));
		CHECK(std::fabs(idle[0]) < 1e-3f);
		CHECK(throttle[1] == doctest::Approx(-10.5f).epsilon(2e-3));
		CHECK(throttle[2] == doctest::Approx(-11.06f).epsilon(2e-3));
		CHECK(brake[1] == doctest::Approx(-5.00f).epsilon(2e-3));
		CHECK(brake[2] == doctest::Approx(0.515f).epsilon(0.02));
	}

	TEST_CASE("sim.chute: R16-SM-parachute B4-B5: a bank keeps the canopy frame orthonormal and turns the glide; "
			  "no turn exceeds its Max rate") {
		const MotorParams params = params_with(shipped_tuning());
		ParachuteState c;
		std::vector<Vec3> trace;
		const Vec3 banked = chute_glide(params.parachute, 0.0f, 1.0f, 900, &c, &trace);
		const auto dot3 = [](const Vec3 &p_a, const Vec3 &p_b) {
			return p_a[0] * p_b[0] + p_a[1] * p_b[1] + p_a[2] * p_b[2];
		};
		std::printf("chute bank: v %.4f %.4f %.4f, |up| %.6f, right.forward %.6f\n", double(banked[0]),
				double(banked[1]), double(banked[2]), double(std::sqrt(dot3(c.up, c.up))),
				double(dot3(c.right, c.forward)));
		CHECK(std::sqrt(dot3(c.up, c.up)) == doctest::Approx(1.0f).epsilon(1e-3));
		CHECK(std::fabs(dot3(c.right, c.forward)) < 1e-3f);
		CHECK(std::fabs(dot3(c.up, c.forward)) < 1e-3f);
		CHECK(std::fabs(banked[0]) > 0.1f);
		float max_turn = 0.0f;
		ParachuteState a = open_parachute(quantize_yaw(kPi));
		Vec3 v{ 0.0f, -16.5f, 0.0f };
		for (int i = 0; i < 300; ++i) {
			const ParachuteState before = a;
			v = parachute_velocity(params.parachute, a, v, 0.0f, 1.0f, 9.81f, 1.0f / 30.0f, 30.0f);
			v[1] -= 9.81f / 30.0f;
			max_turn = std::max(max_turn, std::acos(std::clamp(dot3(before.forward, a.forward), -1.0f, 1.0f)));
		}
		const float limit = (100.0f + 45.0f + 30.0f) * kPi / 180.0f / 30.0f;
		std::printf("chute bank: largest forward-row turn %.5f rad a tick (sum of the limits %.5f)\n", double(max_turn),
				double(limit));
		CHECK(max_turn <= limit);
	}

	TEST_CASE("sim.chute: the motor at 60 Hz: the parachute flag does nothing InAir, opens once Falling (the first "
			  "tick only gravity), glides to the 30 Hz steady state and lands OnGround with the parachute cleared") {
		Rig r = rig_of(flat_world(600.0f), params_with(shipped_tuning()));
		const SoldierMotor &motor = *r.motor;
		const uint16_t yaw = quantize_yaw(kPi);
		SoldierState s = motor.spawn_state({ 0.0f, 400.0f, 0.0f }, yaw, 1, 100, false);
		const auto chute = [&](Tick p_tick) {
			return move_command(p_tick, 0, 0, yaw, Pose::Stand, buttons::kParachute);
		};
		bool early = false;
		while (s.mode != MoveMode::Parachute && s.tick < 400) {
			const SoldierState before = s;
			motor.step(s, chute(s.tick + 1));
			early = early || (s.mode == MoveMode::Parachute && before.mode != MoveMode::Falling);
			if (s.mode == MoveMode::Parachute) {
				CHECK(before.velocity[1] < -motor.params().free_fall_velocity);
				CHECK(s.velocity[1] == doctest::Approx(before.velocity[1] - 9.81f * kTickSeconds).epsilon(1e-5));
				CHECK(s.parachute.deploy == doctest::Approx(kTickSeconds));
			}
		}
		CHECK_FALSE(early);
		REQUIRE(s.mode == MoveMode::Parachute);
		for (int i = 0; i < 1800; ++i) {
			motor.step(s, chute(s.tick + 1));
		}
		std::printf("chute 60 Hz after 30 s: v %.4f %.4f %.4f at %.1f m\n", double(s.velocity[0]),
				double(s.velocity[1]), double(s.velocity[2]), double(s.position[1]));
		CHECK(s.mode == MoveMode::Parachute);
		CHECK(s.velocity[1] == doctest::Approx(-6.46f).epsilon(5e-3));
		CHECK(s.velocity[2] == doctest::Approx(-8.18f).epsilon(5e-3));
		bool fell = false;
		while (s.mode == MoveMode::Parachute && s.tick < 20000) {
			motor.step(s, chute(s.tick + 1));
			fell = fell || s.mode == MoveMode::Falling;
		}
		std::printf("chute landed at tick %u, mode %u, impact %.3f m/s\n", unsigned(s.tick), unsigned(s.mode),
				double(s.impact_speed));
		CHECK_FALSE(fell);
		CHECK(s.mode == MoveMode::OnGround);
		CHECK(s.parachute == ParachuteState{});
		CHECK(s.health == 100.0f);
	}
}

TEST_SUITE("sim-ladder-census") {
	TEST_CASE("sim.ladder: every MP level's ladders (largest Conquest or Domination mode) read from their collision "
			  "bodies: none hidden or unbuilt, each at least 1 m tall") {
		core::InstallReader reader;
		if (!reader.locate({})) {
			bf3::test::skip_install_case(reader.describe().c_str());
			return;
		}
		const core::InstallSnapshot before = reader.snapshot();
		core::Result<std::shared_ptr<core::Install>> install = core::Install::open(reader);
		REQUIRE_MESSAGE(install.ok(), (install.ok() ? std::string() : install.error().message));
		const std::pair<const char *, const char *> levels[] = { { "MP_001", "ConquestLarge0" },
			{ "MP_003", "ConquestLarge0" }, { "MP_007", "ConquestLarge0" }, { "MP_011", "ConquestLarge0" },
			{ "MP_012", "ConquestLarge0" }, { "MP_013", "ConquestLarge0" }, { "MP_017", "ConquestLarge0" },
			{ "MP_018", "ConquestLarge0" }, { "MP_Subway", "ConquestLarge0" }, { "XP1_001", "ConquestAssaultLarge0" },
			{ "XP1_002", "ConquestLarge0" }, { "XP1_003", "ConquestAssaultLarge0" },
			{ "XP1_004", "ConquestAssaultLarge0" }, { "XP2_Factory", "Domination0" }, { "XP2_Office", "Domination0" },
			{ "XP2_Palace", "Domination0" }, { "XP2_Skybar", "Domination0" }, { "XP3_Desert", "ConquestLarge0" },
			{ "XP3_Alborz", "ConquestLarge0" }, { "XP3_Shield", "ConquestLarge0" }, { "XP3_Valley", "ConquestLarge0" },
			{ "XP4_Quake", "ConquestLarge0" }, { "XP4_FD", "ConquestLarge0" }, { "XP4_Parl", "ConquestLarge0" },
			{ "XP4_Rubble", "ConquestAssaultLarge0" }, { "XP5_001", "ConquestLarge0" }, { "XP5_002", "ConquestLarge0" },
			{ "XP5_003", "ConquestLarge0" }, { "XP5_004", "ConquestLarge0" } };
		size_t total = 0, with = 0, hidden = 0, unbuilt = 0;
		std::set<std::string> kinds;
		for (const auto &[level, mode] : levels) {
			core::Result<std::unique_ptr<core::level::LoadedLevel>> loaded =
					core::level::load_level(*install, level, mode);
			REQUIRE_MESSAGE(loaded.ok(), level, ": ", (loaded.ok() ? std::string() : loaded.error().message));
			core::Result<std::unique_ptr<core::level::World>> world = core::level::World::traverse(**loaded);
			REQUIRE_MESSAGE(world.ok(), level, ": ", (world.ok() ? std::string() : world.error().message));
			core::Result<core::level::LadderRead> read = core::level::read_ladders(**loaded, **world);
			REQUIRE_MESSAGE(read.ok(), level, ": ", (read.ok() ? std::string() : read.error().message));
			std::printf("%s %s: %zu ladders, %zu hidden, %zu unbuilt\n", level, mode, read->ladders.size(),
					read->hidden, read->unbuilt);
			total += read->ladders.size();
			with += read->ladders.empty() ? 0 : 1;
			hidden += read->hidden;
			unbuilt += read->unbuilt;
			for (const core::level::LadderPlacement &l : read->ladders) {
				const LadderVolume v = ladder_volume(l.frame, l.local_min, l.local_max);
				kinds.insert(l.res);
				CHECK_MESSAGE(v.max[1] - v.min[1] >= 1.0f, level, " ", l.res);
			}
			std::vector<LadderVolume> volumes;
			for (const core::level::LadderPlacement &l : read->ladders) {
				volumes.push_back(ladder_volume(l.frame, l.local_min, l.local_max));
			}
			CHECK(LadderSet::build(volumes).ok());
		}
		std::printf("ladders: %zu placements on %zu levels, %zu ladder bodies, %zu hidden, %zu unbuilt\n", total, with,
				kinds.size(), hidden, unbuilt);
		CHECK(unbuilt == 0);
		CHECK(hidden == 0);
		CHECK(total == 334);
		CHECK(with == 21);
		CHECK(kinds.size() == 20);
		const core::SnapshotDiff diff = core::diff_snapshots(before, reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
		std::printf("install.unchanged: %s\n", diff.clean() ? "clean" : diff.summary().c_str());
	}
}
