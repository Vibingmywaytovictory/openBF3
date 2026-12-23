#pragma once

#include "bf3/core/gameplay/vehicle_parts.h"
#include "bf3/core/math.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace bf3::present {

inline constexpr float kFakePhysicsGravity = 9.82f;
inline constexpr float kFakePhysicsDeadband = 0.01f;
inline constexpr float kFakePhysicsSettleThreshold = 0.01f;
inline constexpr uint32_t kFakePhysicsSettleSteps = 30;

struct FakePhysicsState {
	bool started = false;
	int32_t delta_reuse_steps = 0;
	core::Vec3 last_parent_translation{};
	core::Vec3 parent_velocity{};
	core::Vec3 parent_delta_velocity{};
	float last_dt = 0;
	float x = 0;
	float v = 0;
	float previous_x = 0;
	uint32_t spring_settle = 0;
	float angle = 0;
	float angular_velocity = 0;
	float previous_angle = 0;
	uint32_t hinge_settle = 0;
};

struct FakePhysicsOutput {
	core::Transform matrix;
	bool settled = false;
};

// SOURCE: notes R23-VG-parts C1/C2/C3 and its checker C20/C21/C22: shared update, FakeSpring and FakeHinge steps.
FakePhysicsOutput fake_physics_step(const core::gameplay::VehicleFakePhysicsDef &p_def, FakePhysicsState &r_state,
		const core::Transform &p_parent, float p_dt, float p_parent_max_speed = 0.0f, float p_max_speed_floor = 0.0f,
		float p_external_torque_dt = 0.0f);

FakePhysicsOutput fake_spring_step(const core::gameplay::VehicleFakePhysicsDef &p_def, FakePhysicsState &r_state,
		const core::Transform &p_parent, float p_dt, float p_parent_max_speed = 0.0f, float p_max_speed_floor = 0.0f);

FakePhysicsOutput fake_hinge_step(const core::gameplay::VehicleFakePhysicsDef &p_def, FakePhysicsState &r_state,
		const core::Transform &p_parent, float p_dt, float p_parent_max_speed = 0.0f, float p_max_speed_floor = 0.0f,
		float p_external_torque_dt = 0.0f);

struct VehicleBoneBinding {
	int32_t bone = -1;
	core::gameplay::VehicleFakePhysicsDef physics;
	FakePhysicsState state;
	core::Transform output;
	bool settled = false;
};

// SOURCE: notes R23-VG-parts A3/C3/C4 and its checker C2/C3/C26: per-bone target array, blend cache and composition.
class VehicleBoneRig {
public:
	VehicleBoneRig() = default;
	VehicleBoneRig(const core::gameplay::VehicleSkeletonDef &p_skeleton,
			std::span<const core::gameplay::VehicleBoneFakePhysicsDef> p_bindings);

	bool valid() const { return !skeleton_.local_pose.empty(); }
	size_t bone_count() const { return skeleton_.local_pose.size(); }

	void step(const core::Transform &p_mesh_world, float p_dt, float p_parent_max_speed = 0.0f,
			float p_max_speed_floor = 0.0f, float p_blend_weight = 1.0f, float p_blend_time = 0.0f);

	bool any_unsettled() const;
	const std::vector<core::Transform> &skeleton_pose() const { return skeleton_pose_; }
	const std::vector<core::Transform> &targets() const { return targets_; }
	const std::vector<core::Transform> &model() const { return model_; }
	const std::vector<core::Transform> &component_model() const { return component_model_; }
	core::Transform local(size_t p_bone) const;
	std::vector<VehicleBoneBinding> &bindings() { return bindings_; }

private:
	core::gameplay::VehicleSkeletonDef skeleton_;
	std::vector<VehicleBoneBinding> bindings_;
	std::vector<core::Transform> skeleton_pose_;
	std::vector<core::Transform> component_skeleton_;
	std::vector<core::Transform> previous_skeleton_;
	std::vector<core::Transform> targets_;
	std::vector<core::Transform> model_;
	std::vector<core::Transform> component_model_;
	bool cached_ = false;
	float cached_weight_ = 1;
	float cached_time_ = 0;
};

// STAND-IN: dirty and secondary are state fields without the retail averaging gate; see track_scroll_step below.
// Settle: notes R23-VG-parts B2/C13 on the dirty/secondary handshake.
struct TrackScrollState {
	float phase = 0;
	float average = 0;
	bool dirty = false;
	bool secondary = false;
};

// SOURCE: notes R23-VG-parts B2/C6 and its checker C10/C11/C12/C13/C16: average, scroll wrap and follow-wheel keys.
float track_normal_average(std::span<const float> p_normal_wheel_spin);

void track_scroll_step(TrackScrollState &r_state, float p_scroll_factor, float p_average, float p_dt);

struct FollowWheelSample {
	float z = 0;
	float y = 0;
};

std::optional<float> follow_wheel_y(std::span<const FollowWheelSample> p_normal_wheels, float p_follow_z,
		float p_follow_y);

// SOURCE: notes R23-VG-parts C6 and its checker C14/C15/C16/C17: normal wheel spin, follow interpolation, static rest.
class VehicleTrackRig {
public:
	VehicleTrackRig() = default;
	VehicleTrackRig(const core::gameplay::VehicleSkeletonDef &p_skeleton,
			const core::gameplay::VehicleSkinnedMeshDef &p_mesh);

	bool valid() const { return !skeleton_.local_pose.empty(); }
	size_t bone_count() const { return skeleton_.local_pose.size(); }
	size_t normal_count() const;

	void step(std::span<const float> p_wheel_spin, std::span<const float> p_suspension, float p_dt);

	const TrackScrollState &scroll() const { return scroll_; }
	const std::vector<core::Transform> &local_pose() const { return local_; }
	const std::vector<core::Transform> &model_pose() const { return model_; }
	float normal_wheel_angle(size_t p_wheel) const;

private:
	core::gameplay::VehicleSkeletonDef skeleton_;
	std::vector<core::gameplay::VehicleTrackWheelDef> wheels_;
	float scroll_factor_ = 0;
	TrackScrollState scroll_;
	std::vector<core::Transform> local_;
	std::vector<core::Transform> model_;
	std::vector<float> angles_;
	std::vector<float> baseline_suspension_;
	std::vector<bool> has_baseline_;
};

struct BangerExtrapolationPose {
	core::Vec3 position{};
	std::array<float, 4> rotation{ 0, 0, 0, 1 };
};

// SOURCE: notes R23-VG-parts D3 and its checker C34/C35: linear-velocity position, bounds clamp, relative-quaternion
// orientation correction; no angular-velocity vector.
class BangerExtrapolator {
public:
	void set_incoming(const core::Vec3 &p_position, const std::array<float, 4> &p_rotation,
			const core::Vec3 &p_linear_velocity);
	BangerExtrapolationPose step(float p_dt, float p_orientation_field, const core::Vec3 &p_bounds_min,
			const core::Vec3 &p_bounds_max);

	const BangerExtrapolationPose &pose() const { return pose_; }
	core::Vec3 linear_velocity() const { return linear_velocity_; }
	bool has_incoming() const { return has_incoming_; }

private:
	bool has_incoming_ = false;
	BangerExtrapolationPose pose_;
	core::Vec3 incoming_position_{};
	std::array<float, 4> incoming_rotation_{ 0, 0, 0, 1 };
	std::array<float, 4> last_incoming_rotation_{ 0, 0, 0, 1 };
	core::Vec3 linear_velocity_{};
};

}
