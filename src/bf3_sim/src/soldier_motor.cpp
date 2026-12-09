#include "bf3/sim/soldier_motor.h"

#include "collision_world_internal.h"
#include "jolt_runtime.h"
#include "soldier_water.h"
#include "vehicles/vehicle_obstacles_internal.h"

#include <Jolt/Math/Trigonometry.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>

#include <algorithm>
#include <cassert>
#include <cfloat>
#include <cmath>
#include <optional>
#include <span>
#include <vector>

namespace bf3::sim {

namespace {

constexpr float kClipTolerance = 1e-4f;

constexpr float kSpeedSnap = 1e-4f;

constexpr float kHugProbeRadius = 0.05f;

// STAND-IN: the prone footprint box starts 0.1 m above the feet. Settle: a note on the prone collision box.
constexpr float kFootprintFloorClearance = 0.1f;

// SOURCE: notes R-B1 B and its checker (only a contact whose normal's up component is above 0.2 supports).
constexpr float kSupportUp = 0.2f;

// SOURCE: notes R-B1 G (the frame step changes the velocity by at most 100 m/s a tick).
constexpr float kMaxFrameStep = 100.0f;

constexpr float kMaxCoordinate = 1.0e6f;
constexpr float kMaxSpeed = 500.0f;

bool finite3(const Vec3 &p_v, float p_limit) {
	for (const float f : p_v) {
		if (!std::isfinite(f) || std::fabs(f) > p_limit) {
			return false;
		}
	}
	return true;
}

JPH::Vec3 to_jolt(const Vec3 &p_v) {
	return JPH::Vec3(p_v[0], p_v[1], p_v[2]);
}

Vec3 from_jolt(JPH::Vec3Arg p_v) {
	return { p_v.GetX(), p_v.GetY(), p_v.GetZ() };
}

int pose_rank(Pose p_pose) {
	return p_pose == Pose::Stand ? 2 : (p_pose == Pose::Crouch ? 1 : 0);
}

Pose smaller_pose(Pose p_a, Pose p_b) {
	return pose_rank(p_a) <= pose_rank(p_b) ? p_a : p_b;
}

// SOURCE: notes R-B1 G (a gain closes that fraction of the gap per tick) and the R-B1 checker C8 (a negative
// gain moves the velocity |gain| x dt toward the target, the Linear model).
void apply_gain(GainModel p_model, float p_factor, const float p_target[2], float r_v[2]) {
	switch (p_model) {
		case GainModel::FractionPerReferenceTick:
			r_v[0] += (p_target[0] - r_v[0]) * p_factor;
			r_v[1] += (p_target[1] - r_v[1]) * p_factor;
			break;
		case GainModel::Linear: {
			const float dx = p_target[0] - r_v[0];
			const float dz = p_target[1] - r_v[1];
			const float len = std::sqrt(dx * dx + dz * dz);
			if (len <= p_factor) {
				r_v[0] = p_target[0];
				r_v[1] = p_target[1];
			} else {
				const float s = p_factor / len;
				r_v[0] += dx * s;
				r_v[1] += dz * s;
			}
			break;
		}
		case GainModel::Instant:
			r_v[0] = p_target[0];
			r_v[1] = p_target[1];
			break;
	}
	const float dx = p_target[0] - r_v[0];
	const float dz = p_target[1] - r_v[1];
	if (dx * dx + dz * dz <= kSpeedSnap * kSpeedSnap) {
		r_v[0] = p_target[0];
		r_v[1] = p_target[1];
	}
}

const StateSpeed &speed_of(const MotorParams &p_params, Pose p_pose, bool p_grounded, MoveMode p_mode) {
	const PoseParams &pp = p_params.poses[size_t(p_pose)];
	if (p_grounded) {
		return pp.on_ground;
	}
	return p_mode == MoveMode::Falling ? pp.falling : pp.in_air;
}

const StateSpeed &move_speed(const MotorParams &p_params, const SoldierState &p_state, bool p_grounded) {
	const StateSpeed *speed = &speed_of(p_params, p_state.pose, p_grounded, p_state.mode);
	if (p_state.target_pose != p_state.pose) {
		const StateSpeed &other = speed_of(p_params, p_state.target_pose, p_grounded, p_state.mode);
		if (!p_params.tuning.transition_uses_slower_pose || other.velocity < speed->velocity) {
			speed = &other;
		}
	}
	return *speed;
}

// STAND-IN: the direction constants blended by the squared input shares, where notes R-B1 E scale by
// sqrt((u Cf)^2 + (s Cs)^2) / m. Settle: R-B1 E.
float directional_speed(const StateSpeed &p_speed, float p_forward, float p_right) {
	const float along = p_forward >= 0.0f ? p_speed.forward : p_speed.backward;
	const float side = p_right >= 0.0f ? p_speed.right : p_speed.left;
	const float w_forward = (p_forward * p_forward) / (p_forward * p_forward + p_right * p_right);
	return p_speed.velocity * (w_forward * along + (1.0f - w_forward) * side);
}

// STAND-IN: Jolt's OnSteepGround (the supporting contact steeper than MaxAscendAngle) for notes R-B1 B3's averaged
// contact normal against MaxAscendAngle. Settle: R-B1 B3 and its checker on the support classification.
bool on_sliding_support(const JPH::CharacterVirtual &p_character) {
	return p_character.GetGroundState() == JPH::CharacterBase::EGroundState::OnSteepGround &&
			p_character.GetGroundNormal().GetY() > kSupportUp;
}

std::vector<JPH::Vec3> hull_recovery(const JPH::CharacterVirtual &p_character) {
	std::vector<JPH::Vec3> pushes;
	for (const JPH::CharacterContact &c : p_character.GetActiveContacts()) {
		if (!c.mCharacterIDB.IsInvalid() && c.mDistance < 0.0f) {
			pushes.push_back(c.mContactNormal * -c.mDistance);
		}
	}
	return pushes;
}

// WHY: Jolt's push out of a vehicle hull the soldier already overlapped is not his own motion, so it is taken off
// the realised displacement before that sets his velocity.
JPH::Vec3 without_recovery(const JPH::Vec3 &p_moved, const std::vector<JPH::Vec3> &p_pushes) {
	JPH::Vec3 moved = p_moved;
	for (const JPH::Vec3 &push : p_pushes) {
		const float depth = push.Length();
		if (depth > 0.0f) {
			const JPH::Vec3 out = push / depth;
			moved -= out * std::clamp(moved.Dot(out), 0.0f, depth);
		}
	}
	return moved;
}
}

float walk_speed(const MotorParams &p_params, const SoldierState &p_state) {
	const float yaw = yaw_radians(p_state.yaw);
	const float sy = JPH::Sin(yaw);
	const float cy = JPH::Cos(yaw);
	const float vx = p_state.velocity[0];
	const float vz = p_state.velocity[2];
	const float forward = sy * vx + cy * vz;
	const float right = sy * vz - cy * vx;
	const bool still = forward * forward + right * right <= 0.0f;
	return directional_speed(move_speed(p_params, p_state, true), still ? 1.0f : forward, still ? 0.0f : right) *
			eval(p_params.poses[size_t(p_state.pose)].throttle, 1.0f);
}

float sprint_speed(const MotorParams &p_params) {
	const StateSpeed &ground = p_params.poses[size_t(Pose::Stand)].on_ground;
	return ground.velocity * ground.forward * ground.sprint_multiplier * p_params.body_sprint_multiplier;
}

float run_speed(const MotorParams &p_params) {
	const StateSpeed &ground = p_params.poses[size_t(Pose::Stand)].on_ground;
	return ground.velocity * ground.forward;
}

// STAND-IN: Jolt's CharacterVirtual collide-and-slide on a capsule (a sphere prone) in place of BF3's character
// proxy and its hull (notes R-B1 J). Settle: R-B1 J's hull and C's per-tick rules.
struct SoldierMotor::Impl {
	std::shared_ptr<void> runtime;
	const CollisionWorld *world = nullptr;
	MotorParams params;
	std::array<JPH::RefConst<JPH::Shape>, kPoseCount> shapes;
	std::array<float, kPoseCount> shape_height{};
	JPH::Ref<JPH::CharacterVirtual> character;
	const VehicleObstacles *obstacles = nullptr;
	std::unique_ptr<ObstacleContacts> touches = std::make_unique<ObstacleContacts>();
	const WaterSurface *water = nullptr;
	const LadderSet *ladders = nullptr;

	const CollisionWorld::Impl &w() const { return world->impl(); }

	bool pose_fits(Pose p_pose, const Vec3 &p_feet, uint16_t p_yaw) const;
	bool footprint_free(const Vec3 &p_feet, uint16_t p_yaw) const;
	void begin_pose(SoldierState &r_s, Pose p_to) const;
	void request_move_pose(SoldierState &r_s, uint8_t p_pose) const;
	void begin_vault(SoldierState &r_s, const VaultStart &p_start) const;
	void begin_dive(SoldierState &r_s) const;
	void step_vault(SoldierState &r_s, bool p_blocked, MotorStepInfo *r_info) const;
	void step_swim(SoldierState &r_s, const Command &p_command, const WaterDepth &p_water, bool p_blocked,
			MotorStepInfo *r_info) const;
	void enter_climb(SoldierState &r_s, uint8_t p_flags, size_t p_ladder, bool p_blocked) const;
	bool step_climb(SoldierState &r_s, const Command &p_command, const LadderProbe &p_probe, bool p_in_water,
			bool p_supported, bool p_blocked, MotorStepInfo *r_info) const;
	void move_free(SoldierState &r_s, const Vec3 &p_velocity, bool p_gravity) const;
	JPH::Vec3 move_body(SoldierState &r_s, const JPH::Vec3 &p_velocity, float p_gravity_scale,
			const std::vector<JPH::Vec3> &p_recovery) const;
	void land(SoldierState &r_s, float p_fallen, float p_v_prev) const;
	void settle_body(SoldierState &r_s, const JPH::Vec3 &p_disp, float p_v_prev, MoveMode p_air_mode, bool p_blocked,
			float p_target_speed, MotorStepInfo *r_info) const;
	void step_slide(SoldierState &r_s, const Command &p_command, bool p_sprint_held, const JPH::Vec3 &p_normal,
			const std::vector<JPH::Vec3> &p_recovery, bool p_blocked, MotorStepInfo *r_info) const;
	void step_parachute(SoldierState &r_s, const Command &p_command, const std::vector<JPH::Vec3> &p_recovery,
			bool p_blocked, MotorStepInfo *r_info) const;
	void set_still_flags(SoldierState &r_s, bool p_blocked) const;
};

void SoldierMotor::Impl::begin_pose(SoldierState &r_s, Pose p_to) const {
	uint16_t n = params.poses[size_t(r_s.pose)].transition_ticks[size_t(p_to)];
	n = n == 0 ? 1 : n;
	r_s.target_pose = p_to;
	r_s.transition_total = n;
	r_s.transition_ticks = uint16_t(n - 1);
	r_s.events |= soldier_events::kPoseStarted;
	if (r_s.transition_ticks == 0) {
		r_s.pose = r_s.target_pose;
		r_s.events |= soldier_events::kPoseFinished;
	}
}

void SoldierMotor::Impl::request_move_pose(SoldierState &r_s, uint8_t p_pose) const {
	if (p_pose >= kPoseCount || Pose(p_pose) == r_s.target_pose) {
		return;
	}
	const Pose to = Pose(p_pose);
	if (to != Pose::Stand && !pose_fits(to, r_s.position, r_s.yaw)) {
		r_s.events |= soldier_events::kPoseRefused;
		return;
	}
	begin_pose(r_s, to);
}

void SoldierMotor::Impl::begin_vault(SoldierState &r_s, const VaultStart &p_start) const {
	VaultState v;
	v.kind = uint8_t(p_start.kind);
	v.variant = choose_vault_variant(params.vault, p_start.kind, p_start.measure);
	v.yaw = r_s.yaw;
	v.distance = p_start.measure.distance;
	v.height = p_start.measure.height;
	v.length = p_start.measure.length;
	r_s.vault = v;
	r_s.mode = MoveMode::AnimationControlled;
	r_s.events |= soldier_events::kVaulted;
	request_move_pose(r_s, vault_move(params.vault, p_start.kind, v.variant).override_pose);
}

// SOURCE: notes R16-SM-slide B and its checker (the dive enters AnimationControlled with the facing stored and its
// OverridePose applied forced and immediate; a blocked prone hull refuses the pose).
void SoldierMotor::Impl::begin_dive(SoldierState &r_s) const {
	VaultState v;
	v.kind = kSprintToProneMove;
	v.yaw = r_s.yaw;
	r_s.vault = v;
	r_s.mode = MoveMode::AnimationControlled;
	const uint8_t pose = params.vault.sprint_to_prone.override_pose;
	if (pose >= kPoseCount || Pose(pose) == r_s.pose) {
		return;
	}
	if (!pose_fits(Pose(pose), r_s.position, r_s.yaw)) {
		r_s.events |= soldier_events::kPoseRefused;
		return;
	}
	r_s.pose = Pose(pose);
	r_s.target_pose = Pose(pose);
	r_s.transition_ticks = 0;
	r_s.transition_total = 1;
	r_s.events |= soldier_events::kPoseStarted | soldier_events::kPoseFinished;
}

void SoldierMotor::Impl::step_vault(SoldierState &r_s, bool p_blocked, MotorStepInfo *r_info) const {
	const float dt = kTickSeconds;
	const CollisionWorld::Impl &cw = w();
	const uint32_t mask = query_mask::kMovement;
	JPH::CharacterVirtual &ch = *character;
	SoldierState &s = r_s;
	const bool dive = s.vault.kind == kSprintToProneMove;
	const VaultKind kind = VaultKind(std::min<uint8_t>(s.vault.kind, uint8_t(kVaultKindCount - 1)));
	const SpecialMoveParams &move =
			dive ? params.vault.sprint_to_prone : vault_move(params.vault, kind, s.vault.variant);
	const std::span<const MoveKey> keys(move.motion.data(), std::min<size_t>(move.motion_count, kMaxMoveKeys));
	const float t0 = float(s.vault.ticks) * dt;
	const Vec3 fall = vault_fall_velocity(move, s.vault.ticks, s.air_ticks);
	s.vault.ticks = uint16_t(std::min<uint32_t>(uint32_t(s.vault.ticks) + 1u, 0xFFFFu));
	const float t1 = float(s.vault.ticks) * dt;
	const std::optional<Vec3> from = sample_move_keys(keys, t0);
	const std::optional<Vec3> to = sample_move_keys(keys, t1);
	Vec3 local{};
	if (from && to) {
		local = { (*to)[0] - (*from)[0], (*to)[1] - (*from)[1], (*to)[2] - (*from)[2] };
	}
	const float frame = yaw_radians(move.keep_initial_direction ? s.vault.yaw : s.yaw);
	const float sy = JPH::Sin(frame);
	const float cy = JPH::Cos(frame);
	const VaultMeasure measure{ s.vault.distance, s.vault.height, s.vault.length };
	const VaultScales scales = vault_scales(move, measure);
	const float sh = vault_horizontal_scale(scales, measure, s.vault.moved);
	const float sv = scales.on ? scales.height : 1.0f;
	const JPH::Vec3 motion((sy * local[2] - cy * local[0]) * sh, local[1] * sv, (cy * local[2] + sy * local[0]) * sh);
	JPH::Vec3 wanted = motion + (to_jolt(fall) + 0.5f * dt * to_jolt(vault_gravity(move, s.vault.ticks))) * dt;
	// SOURCE: notes R16-SM-slide C3 and D and its checker (the tick that reaches the last key adds no curve motion).
	// INFERRED: the character carries its velocity through that tick. Settle: notes R16-SM-slide D's same-tick order.
	if (dive && (keys.empty() || t1 >= move_duration(move))) {
		wanted = to_jolt(s.velocity) * dt;
	}

	const JPH::Vec3 p0 = JPH::Vec3(ch.GetPosition());
	ch.SetLinearVelocity(wanted / dt);
	JPH::CharacterVirtual::ExtendedUpdateSettings update;
	update.mStickToFloorStepDown = JPH::Vec3::sZero();
	update.mWalkStairsStepUp = JPH::Vec3::sZero();
	ch.ExtendedUpdate(dt, JPH::Vec3::sZero(), update, cw.broadphase_filter(mask), cw.object_filter(mask),
			cw.body_filter, cw.shape_filter, *cw.temp);
	const JPH::Vec3 p1 = JPH::Vec3(ch.GetPosition());
	const JPH::Vec3 disp = p1 - p0;
	if (s.vault.ticks > 1) {
		s.vault.moved += std::sqrt(disp.GetX() * disp.GetX() + disp.GetZ() * disp.GetZ());
	}
	bool aborted = false;
	for (const JPH::CharacterContact &c : ch.GetActiveContacts()) {
		if (c.mHadCollision &&
				vault_contact_aborts(
						from_jolt(JPH::Vec3(c.mPosition) - p1), from_jolt(c.mContactNormal), from_jolt(wanted))) {
			aborted = true;
			break;
		}
	}
	const bool finished =
			aborted || keys.empty() || t1 >= move_duration(move) || motion.Length() / dt < move.exit_velocity;

	const JPH::CharacterBase::EGroundState ground_state = ch.GetGroundState();
	const bool grounded = ground_state == JPH::CharacterBase::EGroundState::OnGround;
	s.position = from_jolt(p1);
	s.velocity = aborted ? Vec3{ 0.0f, 0.0f, 0.0f } : from_jolt(disp / dt);
	if (grounded || ground_state == JPH::CharacterBase::EGroundState::OnSteepGround) {
		const JPH::Vec3 n = ch.GetGroundNormal();
		s.ground_normal = n.LengthSq() > 1e-6f ? from_jolt(n.Normalized()) : Vec3{ 0.0f, 1.0f, 0.0f };
	} else {
		s.ground_normal = { 0.0f, 1.0f, 0.0f };
	}
	if (finished) {
		s.vault = VaultState{};
		s.events |= soldier_events::kVaultEnded;
		s.mode = grounded ? MoveMode::OnGround : MoveMode::InAir;
		request_move_pose(s, move.reset_pose);
	}
	uint16_t flags = soldier_flags::kAlive;
	flags |= grounded ? soldier_flags::kGrounded : 0;
	flags |= p_blocked ? soldier_flags::kStandBlocked : 0;
	flags |= s.protect_ticks > 0 ? soldier_flags::kSpawnProtected : 0;
	s.flags = flags;
	s.air_ticks = grounded ? 0 : uint16_t(std::min<uint32_t>(uint32_t(s.air_ticks) + 1u, 0xFFFFu));
	if (r_info != nullptr) {
		r_info->horizontal_speed = std::sqrt(s.velocity[0] * s.velocity[0] + s.velocity[2] * s.velocity[2]);
		r_info->pose_blocked = p_blocked;
		r_info->contacts = uint32_t(ch.GetActiveContacts().size());
	}
}

// SOURCE: notes R-B5 D (the Swimming PoseInfo through the ground formula and gains, the vertical speed set by depth).
void SoldierMotor::Impl::step_swim(SoldierState &r_s, const Command &p_command, const WaterDepth &p_water,
		bool p_blocked, MotorStepInfo *r_info) const {
	const float dt = kTickSeconds;
	const CollisionWorld::Impl &cw = w();
	const uint32_t mask = query_mask::kMovement;
	const MotorTuning &tun = params.tuning;
	JPH::CharacterVirtual &ch = *character;
	SoldierState &s = r_s;
	const float yaw = yaw_radians(s.yaw);
	const StateSpeed &speed = params.poses[size_t(smaller_pose(s.pose, s.target_pose))].swimming;
	float f = axis_value(p_command.move_forward);
	float rgt = axis_value(p_command.move_right);
	const float mag2 = f * f + rgt * rgt;
	const bool sprinting = (p_command.buttons & buttons::kSprint) != 0 && f > 0.0f && speed.sprint_multiplier > 0.0f;
	float target[2] = { 0.0f, 0.0f };
	float target_speed = 0.0f;
	if (mag2 > 0.0f) {
		float mag = std::sqrt(mag2);
		if (mag > 1.0f) {
			f /= mag;
			rgt /= mag;
			mag = 1.0f;
		}
		float value = directional_speed(speed, f, rgt) * eval(params.poses[size_t(s.pose)].throttle, mag);
		if (sprinting) {
			value *= speed.sprint_multiplier * params.body_sprint_multiplier;
		}
		const float sy = JPH::Sin(yaw);
		const float cy = JPH::Cos(yaw);
		const float lf = f / mag;
		const float lr = rgt / mag;
		target[0] = (sy * lf - cy * lr) * value;
		target[1] = (cy * lf + sy * lr) * value;
		target_speed = value;
	}
	float vh[2] = { s.velocity[0], s.velocity[2] };
	if (mag2 <= 0.0f) {
		apply_gain(tun.deceleration_model, speed.deceleration_factor, target, vh);
	} else if (sprinting) {
		apply_gain(tun.sprint_model, speed.sprint_factor, target, vh);
	} else {
		apply_gain(tun.acceleration_model, speed.acceleration_factor, target, vh);
	}
	const float vy = swim_vertical_speed(params.swim, p_water, s.position[1], dt);
	const JPH::Vec3 p0 = JPH::Vec3(ch.GetPosition());
	ch.SetLinearVelocity(JPH::Vec3(vh[0], vy, vh[1]));
	JPH::CharacterVirtual::ExtendedUpdateSettings update;
	update.mStickToFloorStepDown = JPH::Vec3::sZero();
	update.mWalkStairsStepUp = JPH::Vec3::sZero();
	ch.ExtendedUpdate(dt, JPH::Vec3::sZero(), update, cw.broadphase_filter(mask), cw.object_filter(mask),
			cw.body_filter, cw.shape_filter, *cw.temp);
	const JPH::Vec3 p1 = JPH::Vec3(ch.GetPosition());
	const JPH::Vec3 v_after = ch.GetLinearVelocity();
	s.position = from_jolt(p1);
	s.velocity = { v_after.GetX(), (p1 - p0).GetY() / dt, v_after.GetZ() };
	const JPH::CharacterBase::EGroundState ground_state = ch.GetGroundState();
	if (ground_state == JPH::CharacterBase::EGroundState::OnGround ||
			ground_state == JPH::CharacterBase::EGroundState::OnSteepGround) {
		const JPH::Vec3 n = ch.GetGroundNormal();
		s.ground_normal = n.LengthSq() > 1e-6f ? from_jolt(n.Normalized()) : Vec3{ 0.0f, 1.0f, 0.0f };
	} else {
		s.ground_normal = { 0.0f, 1.0f, 0.0f };
	}
	uint16_t flags = soldier_flags::kAlive;
	flags |= sprinting ? soldier_flags::kSprinting : 0;
	flags |= p_blocked ? soldier_flags::kStandBlocked : 0;
	flags |= s.protect_ticks > 0 ? soldier_flags::kSpawnProtected : 0;
	s.flags = flags;
	s.air_ticks = 0;
	if (r_info != nullptr) {
		r_info->target_speed = target_speed;
		r_info->horizontal_speed = std::sqrt(s.velocity[0] * s.velocity[0] + s.velocity[2] * s.velocity[2]);
		r_info->pose_blocked = p_blocked;
		r_info->contacts = uint32_t(ch.GetActiveContacts().size());
	}
}

void SoldierMotor::Impl::set_still_flags(SoldierState &r_s, bool p_blocked) const {
	uint16_t flags = soldier_flags::kAlive;
	flags |= p_blocked ? soldier_flags::kStandBlocked : 0;
	flags |= r_s.protect_ticks > 0 ? soldier_flags::kSpawnProtected : 0;
	r_s.flags = flags;
	r_s.air_ticks = 0;
	r_s.ground_normal = { 0.0f, 1.0f, 0.0f };
}

void SoldierMotor::Impl::move_free(SoldierState &r_s, const Vec3 &p_velocity, bool p_gravity) const {
	const float dt = kTickSeconds;
	const CollisionWorld::Impl &cw = w();
	const uint32_t mask = query_mask::kMovement;
	JPH::CharacterVirtual &ch = *character;
	const float g = p_gravity ? params.tuning.gravity : 0.0f;
	const JPH::Vec3 v_mid(p_velocity[0], p_velocity[1] - 0.5f * g * dt, p_velocity[2]);
	ch.SetPosition(JPH::RVec3(to_jolt(r_s.position)));
	ch.SetLinearVelocity(v_mid);
	JPH::CharacterVirtual::ExtendedUpdateSettings update;
	update.mStickToFloorStepDown = JPH::Vec3::sZero();
	update.mWalkStairsStepUp = JPH::Vec3::sZero();
	ch.ExtendedUpdate(dt, JPH::Vec3(0.0f, -g, 0.0f), update, cw.broadphase_filter(mask), cw.object_filter(mask),
			cw.body_filter, cw.shape_filter, *cw.temp);
	const JPH::Vec3 v_after = ch.GetLinearVelocity();
	r_s.position = from_jolt(JPH::Vec3(ch.GetPosition()));
	r_s.velocity = { v_after.GetX(), v_after.GetY() - 0.5f * g * dt, v_after.GetZ() };
}

JPH::Vec3 SoldierMotor::Impl::move_body(SoldierState &r_s, const JPH::Vec3 &p_velocity, float p_gravity_scale,
		const std::vector<JPH::Vec3> &p_recovery) const {
	const float dt = kTickSeconds;
	const CollisionWorld::Impl &cw = w();
	const uint32_t mask = query_mask::kMovement;
	JPH::CharacterVirtual &ch = *character;
	const float g = params.tuning.gravity * p_gravity_scale;
	const JPH::Vec3 v_mid(p_velocity.GetX(), p_velocity.GetY() - 0.5f * g * dt, p_velocity.GetZ());
	const JPH::Vec3 p0 = JPH::Vec3(ch.GetPosition());
	ch.SetLinearVelocity(v_mid);
	JPH::CharacterVirtual::ExtendedUpdateSettings update;
	update.mStickToFloorStepDown = JPH::Vec3::sZero();
	update.mWalkStairsStepUp = JPH::Vec3::sZero();
	ch.ExtendedUpdate(dt, JPH::Vec3(0.0f, -g, 0.0f), update, cw.broadphase_filter(mask), cw.object_filter(mask),
			cw.body_filter, cw.shape_filter, *cw.temp);
	const JPH::Vec3 p1 = JPH::Vec3(ch.GetPosition());
	const JPH::Vec3 disp = without_recovery(p1 - p0, p_recovery);
	const JPH::Vec3 free = v_mid * dt;
	Vec3 v{ p_velocity.GetX(), p_velocity.GetY() - g * dt, p_velocity.GetZ() };
	if (std::fabs(disp.GetX() - free.GetX()) > kClipTolerance ||
			std::fabs(disp.GetZ() - free.GetZ()) > kClipTolerance) {
		v[0] = disp.GetX() / dt;
		v[2] = disp.GetZ() / dt;
	}
	if (std::fabs(disp.GetY() - free.GetY()) > kClipTolerance) {
		v[1] = disp.GetY() / dt - 0.5f * g * dt;
	}
	r_s.position = from_jolt(p1);
	r_s.velocity = v;
	return disp;
}

void SoldierMotor::Impl::land(SoldierState &r_s, float p_fallen, float p_v_prev) const {
	const float g = params.tuning.gravity;
	const float vc2 = p_v_prev * p_v_prev + 2.0f * g * p_fallen;
	const float impact = vc2 > 0.0f ? std::sqrt(vc2) : 0.0f;
	if (impact >= params.tuning.min_landing_speed) {
		r_s.events |= soldier_events::kLanded;
		r_s.impact_speed = impact;
		// INFERRED: fall damage is CollisionData.DamageAtVerticalVelocity at the landing impact speed (notes R-A5 7 did
		// not find its evaluation). Settle: a note on the fall damage evaluation.
		const float damage = eval(params.fall_damage_vertical, impact);
		if (damage >= 1.0f && r_s.protect_ticks == 0) {
			r_s.damage = damage;
			r_s.health = std::max(0.0f, r_s.health - damage);
			r_s.events |= soldier_events::kDamaged;
		}
	}
}

// SOURCE: notes R16-SM-slide A2 and R16-SM-parachute B1 and their checkers (supported -> OnGround, steep -> Sliding).
void SoldierMotor::Impl::settle_body(SoldierState &r_s, const JPH::Vec3 &p_disp, float p_v_prev, MoveMode p_air_mode,
		bool p_blocked, float p_target_speed, MotorStepInfo *r_info) const {
	const JPH::CharacterVirtual &ch = *character;
	const JPH::CharacterBase::EGroundState ground_state = ch.GetGroundState();
	const bool grounded = ground_state == JPH::CharacterBase::EGroundState::OnGround;
	const bool steep = ground_state == JPH::CharacterBase::EGroundState::OnSteepGround;
	const bool sliding = on_sliding_support(ch);
	if (grounded) {
		land(r_s, -p_disp.GetY(), p_v_prev);
		r_s.mode = MoveMode::OnGround;
		r_s.velocity[1] = 0.0f;
	} else if (sliding && params.slide.present) {
		r_s.mode = MoveMode::Sliding;
	} else {
		r_s.mode = p_air_mode;
	}
	if (grounded || steep) {
		const JPH::Vec3 n = ch.GetGroundNormal();
		r_s.ground_normal = n.LengthSq() > 1e-6f ? from_jolt(n.Normalized()) : Vec3{ 0.0f, 1.0f, 0.0f };
	} else {
		r_s.ground_normal = { 0.0f, 1.0f, 0.0f };
	}
	uint16_t flags = soldier_flags::kAlive;
	flags |= grounded ? soldier_flags::kGrounded : 0;
	flags |= steep ? soldier_flags::kSteepGround : 0;
	flags |= p_blocked ? soldier_flags::kStandBlocked : 0;
	flags |= r_s.protect_ticks > 0 ? soldier_flags::kSpawnProtected : 0;
	if (r_s.health <= 0.0f) {
		r_s.health = 0.0f;
		r_s.mode = MoveMode::Dead;
		r_s.events |= soldier_events::kDied;
		flags = uint16_t(flags & ~soldier_flags::kAlive);
	}
	r_s.flags = flags;
	r_s.air_ticks = grounded ? 0 : uint16_t(std::min<uint32_t>(uint32_t(r_s.air_ticks) + 1u, 0xFFFFu));
	if (r_info != nullptr) {
		r_info->target_speed = p_target_speed;
		r_info->horizontal_speed = std::sqrt(r_s.velocity[0] * r_s.velocity[0] + r_s.velocity[2] * r_s.velocity[2]);
		r_info->pose_blocked = p_blocked;
		r_info->contacts = uint32_t(ch.GetActiveContacts().size());
		if (!grounded) {
			StaticHit hit;
			r_info->ground_distance = world->ground_below(r_s.position, 1000.0f, query_mask::kMovement, &hit)
					? r_s.position[1] - hit.position[1]
					: 1000.0f;
		}
	}
}

// SOURCE: notes R16-SM-slide A3 and its checker (the Sliding row, HorizontalInputScale on both throttles, R-B1 G's
// frame step; only the change along the contour normalise(n.z, 0, -n.x) is kept; then g x GravityScale x dt).
void SoldierMotor::Impl::step_slide(SoldierState &r_s, const Command &p_command, bool p_sprint_held,
		const JPH::Vec3 &p_normal, const std::vector<JPH::Vec3> &p_recovery, bool p_blocked,
		MotorStepInfo *r_info) const {
	SoldierState &s = r_s;
	const SlideParams &sp = params.slide;
	const StateSpeed &speed = params.poses[size_t(smaller_pose(s.pose, s.target_pose))].sliding;
	float f = axis_value(p_command.move_forward) * sp.horizontal_input_scale;
	float rgt = axis_value(p_command.move_right) * sp.horizontal_input_scale;
	const float mag2 = f * f + rgt * rgt;
	const bool sprinting = p_sprint_held && speed.sprint_multiplier > 0.0f;
	float along = 0.0f;
	float side = 0.0f;
	float target_speed = 0.0f;
	if (mag2 > 0.0f) {
		float mag = std::sqrt(mag2);
		if (mag > 1.0f) {
			f /= mag;
			rgt /= mag;
			mag = 1.0f;
		}
		float value = directional_speed(speed, f, rgt) * eval(params.poses[size_t(s.pose)].throttle, mag);
		if (sprinting) {
			value *= speed.sprint_multiplier * params.body_sprint_multiplier;
		}
		along = value * f / mag;
		side = value * rgt / mag;
		target_speed = value;
	}
	float gain = speed.acceleration_factor;
	if (sprinting) {
		gain = speed.sprint_factor;
	} else if (along == 0.0f && side == 0.0f) {
		gain = speed.deceleration_factor;
	}
	const JPH::Vec3 n = p_normal;
	const float yaw = yaw_radians(s.yaw);
	const JPH::Vec3 facing(JPH::Sin(yaw), 0.0f, JPH::Cos(yaw));
	// INFERRED: the frame's forward axis is the facing projected on the surface and normalised, its side axis forward x
	// n. Settle: notes R-B1 G on how the facing axes are made tangent.
	const JPH::Vec3 projected = facing - facing.Dot(n) * n;
	const JPH::Vec3 contour(n.GetZ(), 0.0f, -n.GetX());
	const JPH::Vec3 v = to_jolt(s.velocity);
	JPH::Vec3 kept = JPH::Vec3::sZero();
	if (projected.LengthSq() > 1e-12f && contour.LengthSq() > 1e-12f) {
		const JPH::Vec3 ft = projected.Normalized();
		const JPH::Vec3 st = ft.Cross(n);
		const JPH::Vec3 delta = (along - v.Dot(ft)) * ft + (side - v.Dot(st)) * st - v.Dot(n) * n;
		JPH::Vec3 change = gain * delta;
		const float change_length = change.Length();
		if (change_length > kMaxFrameStep) {
			change *= kMaxFrameStep / change_length;
		}
		const JPH::Vec3 c = contour.Normalized();
		kept = c * c.Dot(change);
	}
	const float v_prev = s.velocity[1];
	const JPH::Vec3 disp = move_body(s, v + kept, sp.gravity_scale, p_recovery);
	settle_body(s, disp, v_prev, MoveMode::InAir, p_blocked, target_speed, r_info);
	if (sprinting && (s.flags & soldier_flags::kAlive) != 0) {
		s.flags |= soldier_flags::kSprinting;
	}
}

// SOURCE: notes R16-SM-parachute B and its checker (UD and LR are the forward and strafe throttles; v - dV + g dt).
void SoldierMotor::Impl::step_parachute(SoldierState &r_s, const Command &p_command,
		const std::vector<JPH::Vec3> &p_recovery, bool p_blocked, MotorStepInfo *r_info) const {
	SoldierState &s = r_s;
	const MotorTuning &tun = params.tuning;
	const Vec3 v = parachute_velocity(params.parachute, s.parachute, s.velocity, axis_value(p_command.move_forward),
			axis_value(p_command.move_right), tun.gravity, kTickSeconds, tun.reference_hz);
	const float v_prev = s.velocity[1];
	const JPH::Vec3 disp = move_body(s, to_jolt(v), 1.0f, p_recovery);
	settle_body(s, disp, v_prev, MoveMode::Parachute, p_blocked, 0.0f, r_info);
	if (s.mode != MoveMode::Parachute) {
		s.parachute = ParachuteState{};
	}
}

// INFERRED: the tick that enters Climbing moves the soldier no further; the climbing step starts the next tick (notes
// R16-SM-vectors V1 tick 0). Settle: notes R16-SM-ladder B on the entry tick's integration.
void SoldierMotor::Impl::enter_climb(SoldierState &r_s, uint8_t p_flags, size_t p_ladder, bool p_blocked) const {
	r_s.mode = MoveMode::Climbing;
	r_s.ladder = LadderState{};
	r_s.ladder.flags = p_flags;
	r_s.ladder.index = uint16_t(p_ladder);
	set_still_flags(r_s, p_blocked);
}

// SOURCE: notes R16-SM-ladder D and E and their checker (the sub-states P0..P4, their exits in order, the climbing
// step in the ladder frame without gravity, the climb-off teleports and progress values).
bool SoldierMotor::Impl::step_climb(SoldierState &r_s, const Command &p_command, const LadderProbe &p_probe,
		bool p_in_water, bool p_supported, bool p_blocked, MotorStepInfo *r_info) const {
	const float dt = kTickSeconds;
	const LadderParams &lp = params.ladder;
	SoldierState &s = r_s;
	LadderState &l = s.ladder;
	// INFERRED: while the overlap is lost (the climb-off phases) the state keeps the last ladder's base and height.
	// Settle: notes R16-SM-ladder D on which ladder the climb-off reads once the remembered ladder is cleared.
	if (p_probe.at) {
		l.index = uint16_t(p_probe.index);
	}
	const std::span<const LadderVolume> volumes = ladders->volumes();
	const LadderVolume &vol = volumes[std::min<size_t>(l.index, volumes.size() - 1)];
	const Vec3 out = vol.out;
	const float forward_in = axis_value(p_command.move_forward);
	const float base_y = vol.origin[1];
	const float height = vol.max[1];
	const float dist_to_top = height - (s.position[1] - base_y + lp.climb_height_offset);
	const float vd = lp.off_vertical_distance;
	const float hd = lp.off_horizontal_distance;
	const auto horizontal_from_anchor = [&] {
		const float dx = s.position[0] - l.anchor[0];
		const float dz = s.position[2] - l.anchor[2];
		return std::sqrt(dx * dx + dz * dz);
	};
	const auto teleport = [&](const Vec3 &p_feet) {
		s.position = p_feet;
		character->SetPosition(JPH::RVec3(to_jolt(p_feet)));
	};
	const auto leave = [&](MoveMode p_mode) {
		s.mode = p_mode;
		s.ladder = LadderState{};
		return false;
	};

	if (l.phase == LadderPhase::Entering) {
		const bool from_air = (l.flags & ladder_flags::kFromAir) != 0;
		if ((from_air && forward_in > 0.0f) || std::fabs(s.position[1] - (base_y + height)) >= vd) {
			l.phase = LadderPhase::Climbing;
		} else {
			l.phase = LadderPhase::Mounting;
			l.anchor = s.position;
			l.flags = uint8_t(l.flags | ladder_flags::kFromTop);
		}
	}
	if (!p_probe.at && l.phase == LadderPhase::Climbing) {
		return leave(l.off_progress >= 1.0f ? MoveMode::OnGround : MoveMode::InAir);
	}
	if (p_in_water) {
		for (size_t k = 0; k < 3; ++k) {
			s.velocity[k] += lp.push_away_velocity * out[k];
		}
		return leave(MoveMode::Swimming);
	}
	if (l.phase == LadderPhase::Climbing && dist_to_top < vd && s.velocity[1] > 0.0f) {
		l.phase = LadderPhase::OffUp;
		l.anchor = s.position;
	}
	const float off_share = vd / (hd + vd);
	switch (l.phase) {
		case LadderPhase::Entering:
		case LadderPhase::Climbing: {
			float sign = 1.0f;
			if (pitch_radians(s.pitch) < -lp.down_angle_degrees * core::kDegToRadF) {
				sign = -1.0f;
				l.flags = uint8_t(l.flags & ~ladder_flags::kFromTop);
			} else if ((l.flags & ladder_flags::kFromTop) != 0 && forward_in > 0.0f) {
				sign = -1.0f;
			}
			if (forward_in <= 0.0f) {
				l.flags = uint8_t(l.flags & ~ladder_flags::kFromTop);
			}
			if (p_supported && forward_in < 0.0f) {
				for (size_t k = 0; k < 3; ++k) {
					s.velocity[k] += lp.push_away_velocity * out[k];
				}
				return leave(MoveMode::OnGround);
			}
			if ((p_command.buttons & buttons::kJump) != 0) {
				for (size_t k = 0; k < 3; ++k) {
					s.velocity[k] += lp.push_away_velocity * out[k];
				}
				return leave(MoveMode::InAir);
			}
			const StateSpeed &speed = params.poses[size_t(smaller_pose(s.pose, s.target_pose))].climbing;
			float f = forward_in;
			float rgt = axis_value(p_command.move_right) * lp.lateral_input_scale;
			const float mag2 = f * f + rgt * rgt;
			float along = 0.0f;
			float side = 0.0f;
			if (mag2 > 0.0f) {
				float mag = std::sqrt(mag2);
				if (mag > 1.0f) {
					f /= mag;
					rgt /= mag;
					mag = 1.0f;
				}
				const float value = directional_speed(speed, f, rgt) * eval(params.poses[size_t(s.pose)].throttle, mag);
				along = sign * value * f / mag;
				side = sign * value * rgt / mag;
			}
			const JPH::Vec3 d = to_jolt(out);
			JPH::Vec3 a1 = JPH::Vec3::sAxisY() - JPH::Vec3::sAxisY().Dot(d) * d;
			a1 = a1.LengthSq() > 1e-12f ? a1.Normalized() : JPH::Vec3::sAxisY();
			const JPH::Vec3 a2 = a1.Cross(d);
			const JPH::Vec3 v = to_jolt(s.velocity);
			const float r[3] = { v.Dot(a1), v.Dot(a2), v.Dot(d) };
			const float desired[3] = { along, side, -lp.attraction_velocity };
			const bool still = along == 0.0f && side == 0.0f;
			const float gain = still ? speed.deceleration_factor : speed.acceleration_factor;
			float next[3];
			for (size_t k = 0; k < 3; ++k) {
				next[k] = r[k] + gain * (desired[k] - r[k]);
			}
			const JPH::Vec3 nv = a1 * next[0] + a2 * next[1] + d * next[2];
			move_free(s, from_jolt(nv), false);
			if (r_info != nullptr) {
				r_info->target_speed = std::fabs(along);
			}
			break;
		}
		case LadderPhase::OffUp:
			l.off_progress = std::clamp((vd - dist_to_top) / (hd + vd), 0.0f, 1.0f);
			if (dist_to_top <= 0.0f) {
				l.phase = LadderPhase::OffOver;
			} else {
				teleport({ s.position[0], s.position[1] + vd * dt / lp.off_vertical_time, s.position[2] });
			}
			// INFERRED: the teleporting phases zero the whole velocity, where notes R16-SM-ladder D6 and D8 read the
			// vertical part 0. Settle: the horizontal output of those phases.
			s.velocity = { 0.0f, 0.0f, 0.0f };
			break;
		case LadderPhase::OffOver: {
			const float h = horizontal_from_anchor();
			l.off_progress = std::clamp(h / hd * (1.0f - off_share) + off_share, 0.0f, 1.0f);
			if (h <= hd) {
				const float step = hd * dt / lp.off_horizontal_time;
				teleport({ s.position[0] - out[0] * step, s.position[1] - out[1] * step,
						s.position[2] - out[2] * step });
				s.velocity = { 0.0f, 0.0f, 0.0f };
			} else {
				l.phase = LadderPhase::Climbing;
				const float t = lp.off_horizontal_time;
				move_free(s, { (s.position[0] - l.anchor[0]) / t, 0.0f, (s.position[2] - l.anchor[2]) / t }, false);
			}
			break;
		}
		case LadderPhase::Mounting: {
			const float end = ((l.flags & ladder_flags::kFromTop) != 0 ? ladder_rules::kTopMountEnd : 1.0f) * vd;
			l.off_progress = std::clamp((vd - dist_to_top) / (hd + vd), 0.0f, 1.0f);
			if (dist_to_top >= end) {
				l.phase = LadderPhase::Climbing;
			} else {
				teleport({ s.position[0], s.position[1] - vd * dt / lp.off_vertical_time, s.position[2] });
			}
			s.velocity = { 0.0f, 0.0f, 0.0f };
			break;
		}
	}
	set_still_flags(s, p_blocked);
	if (r_info != nullptr) {
		r_info->horizontal_speed = std::sqrt(s.velocity[0] * s.velocity[0] + s.velocity[2] * s.velocity[2]);
		r_info->pose_blocked = p_blocked;
		r_info->contacts = uint32_t(character->GetActiveContacts().size());
	}
	return true;
}

bool SoldierMotor::Impl::footprint_free(const Vec3 &p_feet, uint16_t p_yaw) const {
	const PoseParams &prone = params.poses[size_t(Pose::Prone)];
	const float half_x = 0.5f * (prone.box_min_expand[0] + prone.box_max_expand[0]);
	const float half_z = 0.5f * (prone.box_min_expand[2] + prone.box_max_expand[2]);
	const float top = params.tuning.prone_footprint_height;
	if (!params.tuning.prone_footprint_check || half_x <= 0.0f || half_z <= 0.0f || top <= kFootprintFloorClearance) {
		return true;
	}

	const float center_x = 0.5f * (prone.box_max_expand[0] - prone.box_min_expand[0]);
	const float center_z = 0.5f * (prone.box_max_expand[2] - prone.box_min_expand[2]);
	const float yaw = yaw_radians(p_yaw);
	const float s = JPH::Sin(yaw);
	const float c = JPH::Cos(yaw);

	const Vec3 center = { p_feet[0] + center_x * c + center_z * s, p_feet[1] + 0.5f * (top + kFootprintFloorClearance),
		p_feet[2] - center_x * s + center_z * c };
	const Vec3 half = { half_x, 0.5f * (top - kFootprintFloorClearance), half_z };
	return !world->overlap_box(center, half, yaw, query_mask::kMovement, params.tuning.pose_change_max_penetration);
}

bool SoldierMotor::Impl::pose_fits(Pose p_pose, const Vec3 &p_feet, uint16_t p_yaw) const {

	const Vec3 bottom = { p_feet[0], p_feet[1] + params.tuning.character_padding, p_feet[2] };
	if (world->overlap_capsule(bottom, params.radius, shape_height[size_t(p_pose)], query_mask::kMovement, params.tuning.pose_change_max_penetration)) {
		return false;
	}
	return p_pose != Pose::Prone || footprint_free(p_feet, p_yaw);
}

SoldierMotor::SoldierMotor() :
		impl_(std::make_unique<Impl>()) {}

SoldierMotor::~SoldierMotor() = default;

const MotorParams &SoldierMotor::params() const {
	return impl_->params;
}

core::Status SoldierMotor::init(const CollisionWorld &p_world, const MotorParams &p_params) {
	Impl &m = *impl_;
	const auto usable = [](float p_v, float p_max) { return std::isfinite(p_v) && p_v > 0.0f && p_v <= p_max; };
	if (!usable(p_params.radius, 5.0f)) {
		return core::make_error("soldier motor: unusable radius");
	}
	for (size_t i = 0; i < kPoseCount; ++i) {
		if (!usable(p_params.poses[i].height, 10.0f)) {
			return core::make_error("soldier motor: unusable height of pose " + std::to_string(i));
		}
	}
	if (p_params.poses[size_t(Pose::Stand)].height < 2.0f * p_params.radius || p_params.poses[size_t(Pose::Crouch)].height < 2.0f * p_params.radius) {
		return core::make_error("soldier motor: stand or crouch height below the capsule diameter");
	}
	if (!usable(p_params.tuning.gravity, 100.0f) || !(p_params.max_ascend_degrees > 0.0f && p_params.max_ascend_degrees < 90.0f) ||
			!usable(p_params.tuning.character_padding, 0.2f) || !usable(p_params.tuning.predictive_contact_distance, 1.0f) ||
			p_params.tuning.max_collision_iterations == 0 || p_params.tuning.max_collision_iterations > 64 ||
			p_params.tuning.max_constraint_iterations == 0 || p_params.tuning.max_constraint_iterations > 256) {
		return core::make_error("soldier motor: tuning out of range (gravity, slope, padding, contact distance or iterations)");
	}
	m.runtime = jolt_runtime_acquire();
	m.world = &p_world;
	m.params = p_params;
	const float r = p_params.radius;
	for (size_t i = 0; i < kPoseCount; ++i) {
		const float h = i == size_t(Pose::Prone) ? 2.0f * r : p_params.poses[i].height;
		m.shape_height[i] = h;
		JPH::RefConst<JPH::Shape> inner;
		if (h - 2.0f * r <= 1e-6f) {
			inner = new JPH::SphereShape(r);
		} else {
			inner = new JPH::CapsuleShape(0.5f * h - r, r);
		}
		m.shapes[i] = new JPH::RotatedTranslatedShape(JPH::Vec3(0.0f, 0.5f * h, 0.0f), JPH::Quat::sIdentity(), inner);
	}
	JPH::CharacterVirtualSettings settings;
	settings.mShape = m.shapes[size_t(Pose::Stand)];
	settings.mUp = JPH::Vec3::sAxisY();

	settings.mSupportingVolume = JPH::Plane(JPH::Vec3::sAxisY(), -r);
	settings.mMaxSlopeAngle = JPH::DegreesToRadians(p_params.max_ascend_degrees);
	settings.mMass = p_params.mass;
	settings.mBackFaceMode = JPH::EBackFaceMode::CollideWithBackFaces;
	settings.mCharacterPadding = p_params.tuning.character_padding;
	settings.mPredictiveContactDistance = p_params.tuning.predictive_contact_distance;
	settings.mPenetrationRecoverySpeed = p_params.tuning.penetration_recovery_speed;
	settings.mMaxCollisionIterations = p_params.tuning.max_collision_iterations;
	settings.mMaxConstraintIterations = p_params.tuning.max_constraint_iterations;
	settings.mEnhancedInternalEdgeRemoval = p_params.tuning.enhanced_internal_edge_removal;
	const CollisionWorld::Impl &w = m.w();

	const Vec3 top = p_world.shapes()->max();
	const JPH::RVec3 far(0.0f, std::max(top[1], 0.0f) + 10000.0f, 0.0f);
	m.character = new JPH::CharacterVirtual(&settings, far, JPH::Quat::sIdentity(), 0, w.system.get());
	m.touches->world = &w;
	set_obstacles(m.obstacles);

	const uint32_t mask = query_mask::kMovement;
	// WHY: one zero-velocity Update far above the level primes Jolt's last delta time, which RefreshContacts reads
	// before the first step, so a fresh motor steps like a used one.
	m.character->SetLinearVelocity(JPH::Vec3::sZero());
	m.character->Update(kTickSeconds, JPH::Vec3(0.0f, -p_params.tuning.gravity, 0.0f), w.broadphase_filter(mask), w.object_filter(mask), w.body_filter,
			w.shape_filter, *w.temp);
	return core::Status::success();
}

void SoldierMotor::set_obstacles(const VehicleObstacles *p_obstacles) {
	impl_->obstacles = p_obstacles;
	impl_->touches->obstacles = p_obstacles != nullptr ? &p_obstacles->impl() : nullptr;
	impl_->touches->contacts.clear();
	if (impl_->character != nullptr) {
		impl_->character->SetCharacterVsCharacterCollision(
				p_obstacles != nullptr ? &p_obstacles->impl().collision : nullptr);
		impl_->character->SetListener(impl_->touches.get());
	}
}

std::span<const ObstacleContact> SoldierMotor::obstacle_contacts() const {
	return impl_->touches->contacts;
}

void SoldierMotor::set_water(const WaterSurface *p_water) {
	impl_->water = p_water;
}

void SoldierMotor::set_ladders(const LadderSet *p_ladders) {
	impl_->ladders = p_ladders != nullptr && !p_ladders->volumes().empty() ? p_ladders : nullptr;
}

MotorModifiers motor_modifiers(const MotorParams &p_params) {
	MotorModifiers out;
	out.body_sprint_multiplier = p_params.body_sprint_multiplier;
	return out;
}

void SoldierMotor::step(SoldierState &r_state, const Command &p_command, MotorStepInfo *r_info) const {
	step(r_state, p_command, motor_modifiers(impl_->params), r_info);
}

void SoldierMotor::step(SoldierState &r_state, const Command &p_command, const MotorModifiers &p_modifiers,
		MotorStepInfo *r_info) const {
	const Impl &m = *impl_;
	const MotorParams &p = m.params;
	const MotorTuning &tun = p.tuning;
	const float dt = kTickSeconds;
	const float g = tun.gravity;
	assert(p_command.tick == r_state.tick + 1 && "SoldierMotor::step: command tick must follow the state tick");
	SoldierState &s = r_state;
	s.tick = p_command.tick;
	s.events = 0;
	s.damage = 0.0f;
	m.touches->contacts.clear();
	if (r_info != nullptr) {
		*r_info = MotorStepInfo();
	}
	if (m.character == nullptr || (s.flags & soldier_flags::kAlive) == 0 || s.mode == MoveMode::Dead || !finite3(s.position, kMaxCoordinate) ||
			!finite3(s.velocity, kMaxSpeed) || uint8_t(s.pose) >= kPoseCount || uint8_t(s.target_pose) >= kPoseCount) {
		return;
	}
	if (s.mode != MoveMode::AnimationControlled) {
		s.vault = VaultState{};
	}
	if (s.mode != MoveMode::Climbing) {
		s.ladder = LadderState{};
	}
	if (s.mode != MoveMode::Parachute) {
		s.parachute = ParachuteState{};
	}

	if (s.protect_ticks > 0) {
		--s.protect_ticks;
	}

	const bool abort_moved = p.protect_abort_move && (p_command.move_forward != 0 || p_command.move_right != 0);
	if (s.protect_ticks > 0 && ((p_command.buttons & p.protect_abort_buttons) != 0 || abort_moved)) {
		s.protect_ticks = 0;
	}
	if (s.jump_penalty_ticks > 0) {
		--s.jump_penalty_ticks;
	}
	bool grounded0 = (s.flags & soldier_flags::kGrounded) != 0;
	const WaterDepth water = water_depth(m.water, s.position);
	const float forward_in = axis_value(p_command.move_forward);
	const float right_in = axis_value(p_command.move_right);
	const bool sprint_held = (p_command.buttons & buttons::kSprint) != 0 && forward_in > 0.0f;
	s.pitch = p_command.pitch;
	// INFERRED: a still prone soldier turns only when the prone footprint box is free at the new yaw.
	// Settle: a note on prone turning.
	if (p_command.yaw != s.yaw) {

		const bool prone_still = s.pose == Pose::Prone && s.target_pose == Pose::Prone;
		if (!prone_still || m.footprint_free(s.position, p_command.yaw) || !m.footprint_free(s.position, s.yaw)) {
			s.yaw = p_command.yaw;
		}
	}

	// SOURCE: notes R-B3 D and R16-SM-slide B and their checkers (the prone input while OnGround, in Stand and
	// sprinting starts SprintToProneState).
	if (s.mode == MoveMode::OnGround && p.vault.dive && grounded0 && s.pose == Pose::Stand &&
			s.target_pose == Pose::Stand && s.transition_ticks == 0 && (s.flags & soldier_flags::kSprinting) != 0 &&
			(p_command.buttons & buttons::kProne) != 0) {
		m.begin_dive(s);
	}
	bool blocked = (s.flags & soldier_flags::kStandBlocked) != 0;
	if (s.transition_ticks > 0) {
		--s.transition_ticks;
		if (s.transition_ticks == 0) {

			const bool growing = pose_rank(s.target_pose) > pose_rank(s.pose);
			if (growing && !m.pose_fits(s.target_pose, s.position, s.yaw)) {
				s.transition_ticks = 1;
				blocked = true;
			} else {
				s.pose = s.target_pose;
				s.events |= soldier_events::kPoseFinished;
				blocked = false;
			}
		}
	} else if (s.mode != MoveMode::AnimationControlled) {
		Pose requested = p_command.pose;
		if (uint8_t(requested) >= kPoseCount) {
			requested = s.pose;
		}
		// INFERRED: sprint input in crouch or prone asks for Stand. Settle: a note on sprint from a low pose.
		if (tun.sprint_stands_up && sprint_held && requested != Pose::Stand) {
			requested = Pose::Stand;
		}
		if (requested != Pose::Stand && requested != s.pose && water_blocks_low_pose(p, water)) {
			requested = s.pose;
		}
		if (requested == s.pose) {
			s.target_pose = s.pose;
			blocked = false;
		} else if (requested == Pose::Prone && !grounded0) {

		} else if (m.pose_fits(requested, s.position, s.yaw)) {
			m.begin_pose(s, requested);
			blocked = false;
		} else {
			if (!blocked) {
				s.events |= soldier_events::kPoseRefused;
			}
			blocked = true;
		}
	}
	if (s.mode != MoveMode::AnimationControlled && water_forces_stand(p, water, s.target_pose) &&
			(s.transition_ticks == 0 || p.swim.pose_change_during_transition) &&
			m.pose_fits(Pose::Stand, s.position, s.yaw)) {
		m.begin_pose(s, Pose::Stand);
		blocked = false;
	}
	const Pose move_pose = smaller_pose(s.pose, s.target_pose);

	const CollisionWorld::Impl &w = m.w();
	const uint32_t mask = query_mask::kMovement;
	JPH::CharacterVirtual &ch = *m.character;
	const float yaw = yaw_radians(s.yaw);
	JPH::Vec3 p0 = to_jolt(s.position);
	// WHY: the velocity is set before RefreshContacts, which takes it as the active-edge direction; else one soldier's
	// velocity would reach the next soldier's contacts on the shared character.
	ch.SetShape(m.shapes[size_t(move_pose)], FLT_MAX, w.broadphase_filter(mask), w.object_filter(mask), w.body_filter, w.shape_filter, *w.temp);
	ch.SetPosition(JPH::RVec3(p0));
	ch.SetRotation(JPH::Quat::sRotation(JPH::Vec3::sAxisY(), yaw));
	ch.SetLinearVelocity(to_jolt(s.velocity));
	ch.RefreshContacts(w.broadphase_filter(mask), w.object_filter(mask), w.body_filter, w.shape_filter, *w.temp);
	const std::vector<JPH::Vec3> recovery = hull_recovery(ch);
	JPH::Vec3 ground_plane = JPH::Vec3::sAxisY();
	if (ch.IsSupported()) {
		const JPH::Vec3 n = ch.GetGroundNormal();
		if (n.LengthSq() > 1e-6f) {
			ground_plane = n.Normalized();
		}
	}
	const auto in_water_now = [&](bool p_swimming) {
		if (!p.swim.present) {
			return false;
		}
		SwimTest test;
		test.supported = ch.IsSupported();
		test.swimming = p_swimming;
		test.forward = forward_in;
		test.right = right_in;
		test.ground_normal = from_jolt(ground_plane);
		test.yaw = yaw;
		return soldier_in_water(p.swim, water, test, *m.world, s.position);
	};
	LadderProbe ladder;
	// SOURCE: notes R16-SM-ladder B and R-B2 D and their checkers (Falling, Sliding and Parachute have no ladder
	// transition).
	const bool ladder_mode = s.mode == MoveMode::OnGround || s.mode == MoveMode::Jumping || s.mode == MoveMode::InAir ||
			s.mode == MoveMode::Swimming || s.mode == MoveMode::Climbing;
	if (m.ladders != nullptr && p.ladder.present && ladder_mode) {
		LadderProbeInput in;
		in.feet = s.position;
		in.radius = p.radius;
		// STAND-IN: the phantom reaches 0.01 m past the Jolt character's padding, so a soldier held at that padding
		// against the ladder body is inside it. Settle: notes R16-SM-ladder Not found (the phantom's extent).
		in.phantom = p.radius + tun.character_padding + 0.01f;
		in.height = m.shape_height[size_t(move_pose)];
		in.facing = { JPH::Sin(yaw), 0.0f, JPH::Cos(yaw) };
		in.pitch = pitch_radians(s.pitch);
		in.forward = forward_in;
		in.climbing = s.mode == MoveMode::Climbing;
		ladder = probe_ladder(*m.ladders, p.ladder, in);
		if (ladder.snap) {
			s.position = ladder_snap_feet(
					m.ladders->volumes()[ladder.index], s.position, p.radius, tun.character_padding, ladder.from_top);
			if (ladder.from_top) {
				s.velocity = { 0.0f, 0.0f, 0.0f };
			}
			p0 = to_jolt(s.position);
			ch.SetPosition(JPH::RVec3(p0));
			ch.SetLinearVelocity(to_jolt(s.velocity));
		}
	}
	// SOURCE: notes R16-SM-parachute B1 and its checker (Parachute: supported -> OnGround, steep -> Sliding, before
	// water; each clears the parachute).
	if (s.mode == MoveMode::Parachute && ch.IsSupported()) {
		s.parachute = ParachuteState{};
		const bool steep_now = ch.GetGroundState() == JPH::CharacterBase::EGroundState::OnSteepGround;
		if (!steep_now) {
			s.mode = MoveMode::OnGround;
		} else {
			s.mode = on_sliding_support(ch) && p.slide.present ? MoveMode::Sliding : MoveMode::InAir;
		}
		grounded0 = s.mode == MoveMode::OnGround;
	}
	const bool swam_before = s.mode == MoveMode::Swimming;
	if (s.mode == MoveMode::Climbing) {
		if (m.ladders == nullptr || !p.ladder.present) {
			s.mode = MoveMode::InAir;
			s.ladder = LadderState{};
		} else if (m.step_climb(s, p_command, ladder, in_water_now(false), ch.IsSupported(), blocked, r_info)) {
			return;
		}
		grounded0 = s.mode == MoveMode::OnGround;
	}
	if (s.mode != MoveMode::AnimationControlled && p.swim.present) {
		const bool supported = ch.IsSupported();
		const bool in_water = in_water_now(s.mode == MoveMode::Swimming);
		if (in_water &&
				(s.mode == MoveMode::OnGround || s.mode == MoveMode::InAir || s.mode == MoveMode::Falling ||
						s.mode == MoveMode::Sliding || s.mode == MoveMode::Parachute)) {
			s.mode = MoveMode::Swimming;
			s.parachute = ParachuteState{};
		} else if (!in_water && s.mode == MoveMode::Swimming && supported) {
			s.mode = MoveMode::OnGround;
			grounded0 = true;
		}
		if (s.mode == MoveMode::Swimming && swam_before && ladder.at) {
			s.velocity[1] += ladder_rules::kWaterGrabLift;
			m.enter_climb(s, 0, ladder.index, blocked);
			return;
		}
		if (s.mode == MoveMode::Swimming) {
			m.step_swim(s, p_command, water, blocked, r_info);
			return;
		}
	}
	// SOURCE: notes R16-SM-slide A2 and its checker (Sliding: supported -> OnGround, unsupported -> InAir, after
	// water).
	if (s.mode == MoveMode::Sliding) {
		const JPH::CharacterBase::EGroundState ground_state = ch.GetGroundState();
		if (on_sliding_support(ch) && p.slide.present) {
			m.step_slide(s, p_command, sprint_held, ground_plane, recovery, blocked, r_info);
			return;
		}
		s.mode = ground_state == JPH::CharacterBase::EGroundState::OnGround ? MoveMode::OnGround : MoveMode::InAir;
		grounded0 = s.mode == MoveMode::OnGround;
	}
	// SOURCE: notes R16-SM-parachute A and R-B2 D and their checkers (only Falling opens the parachute, on the input's
	// parachute flag, after its supported, sliding and water transitions).
	// INFERRED: the opening tick already runs the Parachute step with p = 0. Settle: notes R16-SM-parachute A.
	if (s.mode == MoveMode::Falling && p.parachute.present && (p_command.buttons & buttons::kParachute) != 0 &&
			!ch.IsSupported()) {
		s.mode = MoveMode::Parachute;
		s.parachute = open_parachute(s.yaw);
	}
	if (s.mode == MoveMode::Parachute) {
		if (p.parachute.present) {
			m.step_parachute(s, p_command, recovery, blocked, r_info);
			return;
		}
		s.mode = MoveMode::Falling;
		s.parachute = ParachuteState{};
	}
	if (s.mode != MoveMode::AnimationControlled && p.vault.present && (p_command.buttons & buttons::kJump) != 0 &&
			grounded0 && s.pose == Pose::Stand && s.target_pose == Pose::Stand && s.transition_ticks == 0 &&
			vault_input_allows(forward_in)) {
		const Vec3 facing{ JPH::Sin(yaw), 0.0f, JPH::Cos(yaw) };
		const float reach = vault_probe_reach(s.velocity);
		if (const std::optional<VaultStart> start = probe_vault(*m.world, s.position, facing, mask, reach)) {
			m.begin_vault(s, *start);
		}
	}
	if (s.mode == MoveMode::AnimationControlled) {
		m.step_vault(s, blocked, r_info);
		return;
	}
	// SOURCE: notes R16-SM-ladder B and its checker (OnGround with u >= 0 after the jump test; InAir with
	// v_hat . D below 0.5; Falling has no ladder transition).
	// INFERRED: Jumping takes the InAir test. Settle: notes R16-SM-ladder B on the Jumping state's transitions.
	if (ladder.at) {
		const bool jump_fires = (p_command.buttons & buttons::kJump) != 0 && grounded0 && s.pose != Pose::Prone &&
				s.target_pose != Pose::Prone && s.transition_ticks == 0 && s.target_pose == s.pose;
		const Vec3 &out = m.ladders->volumes()[ladder.index].out;
		const float speed2 =
				s.velocity[0] * s.velocity[0] + s.velocity[1] * s.velocity[1] + s.velocity[2] * s.velocity[2];
		const float away = speed2 > 0.0f
				? (s.velocity[0] * out[0] + s.velocity[1] * out[1] + s.velocity[2] * out[2]) / std::sqrt(speed2)
				: 0.0f;
		if (grounded0 && !jump_fires && forward_in >= 0.0f) {
			m.enter_climb(s, 0, ladder.index, blocked);
			return;
		}
		if (!grounded0 && (s.mode == MoveMode::InAir || s.mode == MoveMode::Jumping) &&
				away < ladder_rules::kAirGrabCos) {
			m.enter_climb(s, ladder_flags::kFromAir, ladder.index, blocked);
			return;
		}
	}

	float target[2] = { 0.0f, 0.0f };
	float target_speed = 0.0f;
	const StateSpeed *speed = &move_speed(p, s, grounded0);
	float f = forward_in;
	float rgt = right_in;
	const float mag2 = f * f + rgt * rgt;
	// STAND-IN: sprint has no energy meter (notes R-B2 F). Settle: R-B2 F's SprintPowerDecrease and Increase rules.
	const bool sprinting = sprint_held && grounded0 && speed->sprint_multiplier > 0.0f;
	if (mag2 > 0.0f) {
		float mag = std::sqrt(mag2);
		if (mag > 1.0f) {
			f /= mag;
			rgt /= mag;
			mag = 1.0f;
		}
		const float throttle = eval(p.poses[size_t(s.pose)].throttle, mag);
		float value = directional_speed(*speed, f, rgt) * throttle;
		if (sprinting) {
			value *= speed->sprint_multiplier * p_modifiers.body_sprint_multiplier;
		}

		const float sy = JPH::Sin(yaw);
		const float cy = JPH::Cos(yaw);
		const float inv = 1.0f / mag;
		const float lf = f * inv;
		const float lr = rgt * inv;
		target[0] = (sy * lf - cy * lr) * value;
		target[1] = (cy * lf + sy * lr) * value;
		target_speed = value;
	}
	float vh[2] = { s.velocity[0], s.velocity[2] };
	if (mag2 <= 0.0f) {
		apply_gain(tun.deceleration_model, speed->deceleration_factor, target, vh);
	} else if (sprinting) {
		apply_gain(tun.sprint_model, speed->sprint_factor, target, vh);
	} else {
		apply_gain(tun.acceleration_model, speed->acceleration_factor, target, vh);
	}

	// STAND-IN: a jump from Stand or Crouch, v0 = sqrt(2 g h) at once, the penalty on its height within JumpPenaltyTime,
	// where notes R-B2 A-B, E allow Stand only, run two Jumping ticks and let the landing penalty scale speeds. Settle: R-B2.
	const bool jumped = (p_command.buttons & buttons::kJump) != 0 && grounded0 && s.pose != Pose::Prone && s.target_pose != Pose::Prone &&
			s.transition_ticks == 0 && s.target_pose == s.pose;
	float vy0 = grounded0 ? 0.0f : s.velocity[1];
	if (jumped) {
		const bool penalised = s.jump_penalty_ticks > 0;
		float height = p.jump_height;
		if (penalised && tun.jump_penalty_scales_height) {
			height *= p.jump_penalty_factor;
		}
		vy0 = std::sqrt(2.0f * g * height);
		if (penalised && !tun.jump_penalty_scales_height) {
			vy0 *= p.jump_penalty_factor;
		}
		s.jump_penalty_ticks = p.jump_penalty_ticks;
		s.events |= soldier_events::kJumped;
	}
	const bool airborne = !grounded0 || jumped;
	const float vy_mid = airborne ? vy0 - 0.5f * g * dt : 0.0f;
	const JPH::Vec3 v_mid(vh[0], vy_mid, vh[1]);
	ch.SetLinearVelocity(v_mid);

	JPH::CharacterVirtual::ExtendedUpdateSettings update;
	update.mStickToFloorStepDown = JPH::Vec3::sZero();
	update.mWalkStairsStepUp = airborne ? JPH::Vec3::sZero() : JPH::Vec3(0.0f, p.poses[size_t(move_pose)].step_height, 0.0f);
	ch.ExtendedUpdate(dt, JPH::Vec3(0.0f, -g, 0.0f), update, w.broadphase_filter(mask), w.object_filter(mask), w.body_filter, w.shape_filter, *w.temp);

	// STAND-IN: a 0.05 m sphere swept the whole AllowedDistanceFromGround, where notes R-B1 C3 cast a ray from 0.05 m
	// above the feet to (1 - k) x AllowedDistanceFromGround, k the seconds unsupported. Settle: R-B1 C3.
	const bool hug = grounded0 && !jumped && p.ground_hugging && p.allowed_distance_from_ground > 0.0f;
	if (hug && ch.GetGroundState() != JPH::CharacterBase::EGroundState::OnGround && JPH::Vec3(ch.GetPosition()).GetY() - p0.GetY() <= 1e-6f) {
		const JPH::Vec3 at = JPH::Vec3(ch.GetPosition());
		const float reach = p.allowed_distance_from_ground;
		if (m.world->sweep_capsule({ at.GetX(), at.GetY() + 0.01f, at.GetZ() }, kHugProbeRadius, 2.0f * kHugProbeRadius, { 0.0f, -(reach + 0.01f), 0.0f }, mask)) {
			ch.StickToFloor(JPH::Vec3(0.0f, -reach, 0.0f), w.broadphase_filter(mask), w.object_filter(mask), w.body_filter, w.shape_filter, *w.temp);
		}
	}

	const JPH::Vec3 p1 = JPH::Vec3(ch.GetPosition());
	const JPH::Vec3 disp = without_recovery(p1 - p0, recovery);
	const JPH::CharacterBase::EGroundState ground_state = ch.GetGroundState();
	const bool grounded1 = ground_state == JPH::CharacterBase::EGroundState::OnGround && !jumped;
	const bool steep = ground_state == JPH::CharacterBase::EGroundState::OnSteepGround;
	const JPH::Vec3 v_after = ch.GetLinearVelocity();
	float vx = v_after.GetX();
	float vz = v_after.GetZ();
	{
		float ex = v_mid.GetX() * dt;
		float ez = v_mid.GetZ() * dt;
		// WHY: sliding along a walkable slope shortens the horizontal step by v dt sin^2, which is no obstruction and must
		// not slow the soldier.
		if (!airborne) {

			const JPH::Vec3 step = v_mid * dt;
			const JPH::Vec3 along = step - step.Dot(ground_plane) * ground_plane;
			ex = along.GetX();
			ez = along.GetZ();
		}
		const float rx = disp.GetX();
		const float rz = disp.GetZ();
		if (std::fabs(rx - ex) > kClipTolerance || std::fabs(rz - ez) > kClipTolerance) {
			float nx = rx / dt;
			float nz = rz / dt;
			const float wanted2 = vh[0] * vh[0] + vh[1] * vh[1];
			const float got2 = nx * nx + nz * nz;
			if (!airborne && got2 > wanted2 && got2 > 0.0f) {

				const float k = std::sqrt(wanted2 / got2);
				nx *= k;
				nz *= k;
			}
			vx = nx;
			vz = nz;
		}
	}
	float vy = 0.0f;
	if (!grounded1 && airborne) {
		if (std::fabs(disp.GetY() - vy_mid * dt) > kClipTolerance) {
			vy = disp.GetY() / dt - 0.5f * g * dt;
		} else {
			vy = vy0 - g * dt;
		}
	}

	if (grounded1 && !grounded0) {
		m.land(s, -disp.GetY(), s.velocity[1]);
	}

	s.position = from_jolt(p1);
	s.velocity = { vx, vy, vz };
	if (grounded1 || steep) {
		const JPH::Vec3 n = ch.GetGroundNormal();
		s.ground_normal = n.LengthSq() > 1e-6f ? from_jolt(n.Normalized()) : Vec3{ 0.0f, 1.0f, 0.0f };
	} else {
		s.ground_normal = { 0.0f, 1.0f, 0.0f };
	}
	uint16_t flags = soldier_flags::kAlive;
	flags |= grounded1 ? soldier_flags::kGrounded : 0;
	flags |= steep ? soldier_flags::kSteepGround : 0;
	flags |= sprinting ? soldier_flags::kSprinting : 0;
	flags |= blocked ? soldier_flags::kStandBlocked : 0;
	flags |= s.protect_ticks > 0 ? soldier_flags::kSpawnProtected : 0;
	const bool sliding = steep && on_sliding_support(ch);
	if (grounded1) {
		s.mode = MoveMode::OnGround;
	} else if (jumped || (s.mode == MoveMode::Jumping && vy > 0.0f)) {
		s.mode = MoveMode::Jumping;
	} else if (sliding && p.slide.present) {
		s.mode = MoveMode::Sliding;
	} else if (s.mode == MoveMode::Falling || vy < -p.free_fall_velocity) {
		s.mode = MoveMode::Falling;
	} else {
		s.mode = MoveMode::InAir;
	}
	if (s.health <= 0.0f) {
		s.health = 0.0f;
		s.mode = MoveMode::Dead;
		s.events |= soldier_events::kDied;
		flags = uint16_t(flags & ~(soldier_flags::kAlive | soldier_flags::kSprinting));
	}
	s.flags = flags;
	s.air_ticks = grounded1 ? 0 : uint16_t(std::min<uint32_t>(uint32_t(s.air_ticks) + 1u, 0xFFFFu));

	if (r_info != nullptr) {
		r_info->target_speed = target_speed;
		r_info->horizontal_speed = std::sqrt(vx * vx + vz * vz);
		r_info->pose_blocked = blocked;
		r_info->contacts = uint32_t(ch.GetActiveContacts().size());
		if (!grounded1) {
			StaticHit hit;
			r_info->ground_distance = m.world->ground_below(s.position, 1000.0f, mask, &hit) ? s.position[1] - hit.position[1] : 1000.0f;
		}
	}
}

SoldierState SoldierMotor::spawn_state(const Vec3 &p_feet, uint16_t p_yaw, uint32_t p_life, Tick p_tick, bool p_protect) const {
	const MotorParams &p = impl_->params;
	SoldierState s;
	s.tick = p_tick;
	s.life = p_life;
	s.position = p_feet;
	s.yaw = p_yaw;
	s.pose = Pose::Stand;
	s.target_pose = Pose::Stand;

	s.mode = MoveMode::InAir;
	s.flags = soldier_flags::kAlive;
	s.protect_ticks = p_protect ? p.immortal_ticks : 0;
	if (s.protect_ticks > 0) {
		s.flags |= soldier_flags::kSpawnProtected;
	}
	s.health = p.max_health;
	return s;
}

float eye_height(const MotorParams &p_params, const SoldierState &p_state) {
	const size_t from = std::min<size_t>(uint8_t(p_state.pose), kPoseCount - 1);
	const size_t to = std::min<size_t>(uint8_t(p_state.target_pose), kPoseCount - 1);
	const float a = p_params.poses[from].eye_height;
	if (from == to || p_state.transition_ticks == 0 || p_state.transition_total == 0) {
		return from == to ? a : p_params.poses[to].eye_height;
	}
	// INFERRED: the eye height moves linearly over a pose transition. Settle: a note on the camera during a pose change.
	const float progress = 1.0f - float(std::min(p_state.transition_ticks, p_state.transition_total)) / float(p_state.transition_total);
	return a + (p_params.poses[to].eye_height - a) * progress;
}

// INFERRED: a soldier's bounding-box centre is half its pose's Height above the feet; how CollisionBoxMinExpand and
// CollisionBoxMaxExpand shift it is not in the notes. Settle: a note on the soldier's world bounding box.
Vec3 soldier_box_centre(const MotorParams &p_params, const Vec3 &p_feet, Pose p_pose) {
	const float height = p_params.poses[std::min<size_t>(size_t(p_pose), kPoseCount - 1)].height;
	return { p_feet[0], p_feet[1] + 0.5f * height, p_feet[2] };
}

float SoldierMotor::eye_height(const SoldierState &p_state) const {
	return sim::eye_height(impl_->params, p_state);
}

bool SoldierMotor::fits_standing(const Vec3 &p_feet) const {
	const Impl &m = *impl_;
	if (m.world == nullptr) {
		return false;
	}

	const float pad = m.params.tuning.character_padding;
	return !m.world->overlap_capsule(p_feet, m.params.radius + pad, m.shape_height[size_t(Pose::Stand)] + 2.0f * pad, query_mask::kMovement, 1e-3f);
}

}
