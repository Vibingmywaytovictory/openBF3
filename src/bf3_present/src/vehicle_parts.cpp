#include "bf3/present/vehicle_parts.h"

#include <algorithm>
#include <cmath>

namespace bf3::present {

namespace vec = core::vec;

namespace {

struct Quat {
	float x = 0, y = 0, z = 0, w = 1;
};

Quat q_mul(const Quat &p_a, const Quat &p_b) {
	return { p_a.w * p_b.x + p_a.x * p_b.w + p_a.y * p_b.z - p_a.z * p_b.y,
		p_a.w * p_b.y - p_a.x * p_b.z + p_a.y * p_b.w + p_a.z * p_b.x,
		p_a.w * p_b.z + p_a.x * p_b.y - p_a.y * p_b.x + p_a.z * p_b.w,
		p_a.w * p_b.w - p_a.x * p_b.x - p_a.y * p_b.y - p_a.z * p_b.z };
}

Quat q_normalize(const Quat &p_q) {
	const float len = std::sqrt(p_q.x * p_q.x + p_q.y * p_q.y + p_q.z * p_q.z + p_q.w * p_q.w);
	if (len <= 1e-12f) {
		return {};
	}
	const float inv = 1.0f / len;
	return { p_q.x * inv, p_q.y * inv, p_q.z * inv, p_q.w * inv };
}

Quat q_axis_angle(const core::Vec3 &p_axis, float p_radians) {
	const float half = 0.5f * p_radians;
	const float s = std::sin(half);
	return { p_axis[0] * s, p_axis[1] * s, p_axis[2] * s, std::cos(half) };
}

core::Vec3 rodrigues(const core::Vec3 &p_axis, float p_radians, const core::Vec3 &p_v) {
	const float c = std::cos(p_radians), s = std::sin(p_radians);
	const core::Vec3 cross = vec::cross(p_axis, p_v);
	const float d = vec::dot(p_axis, p_v);
	core::Vec3 out;
	for (size_t k = 0; k < 3; ++k) {
		out[k] = p_v[k] * c + cross[k] * s + p_axis[k] * d * (1.0f - c);
	}
	return out;
}

core::Transform rot_axis_angle(const core::Vec3 &p_axis, float p_radians, const core::Vec3 &p_translation) {
	const Quat q = q_axis_angle(p_axis, p_radians);
	return core::Transform::from_rotation_translation({ q.x, q.y, q.z, q.w }, p_translation);
}

core::Transform lerp_transform(const core::Transform &p_a, const core::Transform &p_b, float p_alpha) {
	core::Transform out;
	const auto lerp3 = [&](const core::Vec3 &u, const core::Vec3 &v) {
		return core::Vec3{ u[0] + (v[0] - u[0]) * p_alpha, u[1] + (v[1] - u[1]) * p_alpha,
			u[2] + (v[2] - u[2]) * p_alpha };
	};
	out.right = lerp3(p_a.right, p_b.right);
	out.up = lerp3(p_a.up, p_b.up);
	out.forward = lerp3(p_a.forward, p_b.forward);
	out.trans = lerp3(p_a.trans, p_b.trans);
	return out;
}

void fake_physics_parent(FakePhysicsState &r_state, const core::Vec3 &p_translation, float p_dt,
		float p_parent_max_speed) {
	if (!r_state.started) {
		r_state.started = true;
		r_state.last_parent_translation = p_translation;
		r_state.parent_velocity = {};
		r_state.parent_delta_velocity = {};
		r_state.delta_reuse_steps = 0;
		r_state.previous_x = r_state.x;
		r_state.previous_angle = r_state.angle;
		r_state.last_dt = p_dt;
		return;
	}
	core::Vec3 velocity = vec::scale(vec::sub(p_translation, r_state.last_parent_translation), 1.0f / p_dt);
	if (p_parent_max_speed > 0.0f) {
		const float speed = vec::length(velocity);
		if (speed > p_parent_max_speed) {
			velocity = vec::scale(velocity, p_parent_max_speed / speed);
		}
	}
	const core::Vec3 change = vec::sub(velocity, r_state.parent_velocity);
	if (r_state.delta_reuse_steps < 1) {
		r_state.parent_delta_velocity = change;
		if (vec::dot(velocity, velocity) < 0.01f && vec::dot(change, change) < 0.01f) {
			velocity = {};
			r_state.parent_delta_velocity = {};
		}
		r_state.delta_reuse_steps = 4;
	} else {
		--r_state.delta_reuse_steps;
	}
	r_state.parent_velocity = velocity;
	r_state.last_parent_translation = p_translation;
	r_state.last_dt = p_dt;
}

void update_settle(float p_delta, uint32_t &r_settle) {
	if (std::fabs(p_delta) >= kFakePhysicsSettleThreshold) {
		r_settle = 0;
	} else {
		r_settle = std::min<uint32_t>(r_settle + 1, kFakePhysicsSettleSteps);
	}
}

}

FakePhysicsOutput fake_spring_step(const core::gameplay::VehicleFakePhysicsDef &p_def, FakePhysicsState &r_state,
		const core::Transform &p_parent, float p_dt, float p_parent_max_speed, float p_max_speed_floor) {
	FakePhysicsOutput out;
	fake_physics_parent(r_state, p_parent.trans, p_dt, p_parent_max_speed);
	const core::Vec3 direction = vec::normalize_or(p_def.direction, core::Vec3{ 0, 0, 1 });
	const core::Vec3 world_direction = p_parent.transform_vector(direction);
	const core::Vec3 parent_acceleration = vec::scale(r_state.parent_delta_velocity, 1.0f / p_dt);
	const float length = p_def.length > 1e-6f ? p_def.length : 1e-6f;
	float progressive = 1.0f;
	if (p_def.progressive_exponent != 0.0f) {
		progressive = std::pow(p_def.progressive_exponent, std::fabs(r_state.x) / length);
	}
	const core::Vec3 gravity{ 0.0f, -kFakePhysicsGravity, 0.0f };
	const float g_term = p_def.gravity_modifier * vec::dot(world_direction, gravity);
	const float dv = p_dt * (-progressive * (r_state.x / length) * p_def.acceleration -
									 vec::dot(parent_acceleration, world_direction) + g_term);
	float v_new = (1.0f - p_def.damping) * (r_state.v + dv);
	if (std::fabs(v_new) < p_def.min_speed + kFakePhysicsDeadband) {
		v_new = 0.0f;
	}
	float x_new = r_state.x + 0.5f * p_dt * (r_state.v + v_new) + 0.5f * p_dt * dv;
	const float max_speed = std::max(p_max_speed_floor, p_def.max_speed);
	if (max_speed > 0.0f && std::fabs(x_new - r_state.x) > max_speed * p_dt) {
		const float sign = x_new > r_state.x ? 1.0f : (x_new < r_state.x ? -1.0f : 0.0f);
		x_new = r_state.x + sign * max_speed * p_dt;
	}
	if (x_new > p_def.length) {
		x_new = p_def.length;
		v_new = -(1.0f - p_def.end_dampening) * v_new;
	} else if (x_new < -p_def.length) {
		x_new = -p_def.length;
		v_new = -(1.0f - p_def.start_dampening) * v_new;
	}
	update_settle(x_new - r_state.previous_x, r_state.spring_settle);
	r_state.previous_x = x_new;
	r_state.v = v_new;
	const float moved = x_new;
	r_state.x = x_new;
	out.matrix = core::Transform::from_translation(vec::scale(direction, moved));
	out.settled = r_state.spring_settle >= kFakePhysicsSettleSteps;
	return out;
}

FakePhysicsOutput fake_hinge_step(const core::gameplay::VehicleFakePhysicsDef &p_def, FakePhysicsState &r_state,
		const core::Transform &p_parent, float p_dt, float p_parent_max_speed, float p_max_speed_floor,
		float p_external_torque_dt) {
	FakePhysicsOutput out;
	fake_physics_parent(r_state, p_parent.trans, p_dt, p_parent_max_speed);
	const core::Vec3 axis = vec::normalize_or(p_def.rotation_axis, core::Vec3{ 1, 0, 0 });
	const core::Vec3 extension = vec::normalize_or(p_def.extension_axis, core::Vec3{ 0, 1, 0 });
	const float min_angle = p_def.min_angle * core::kDegToRadF;
	const float max_angle = p_def.max_angle * core::kDegToRadF;
	const float limit = r_state.angle <= 0.0f ? min_angle : max_angle;
	const float normalizer = std::max(1.0f, std::fabs(limit));
	float progressive = 1.0f;
	if (p_def.progressive_exponent != 0.0f) {
		progressive = std::pow(p_def.progressive_exponent, std::fabs(r_state.angle) / normalizer);
	}
	const core::Vec3 arm = rodrigues(axis, r_state.angle, vec::cross(axis, extension));
	const core::Vec3 lever = p_parent.transform_vector(arm);
	const core::Vec3 parent_acceleration = vec::scale(r_state.parent_delta_velocity, 1.0f / p_dt);
	const float inertia = p_def.inertia_modifier != 0.0f ? p_def.inertia_modifier : 1.0f;
	const float alpha_dt =
			p_dt * (-vec::dot(parent_acceleration, lever) / inertia +
						   p_def.gravity_modifier * (-kFakePhysicsGravity * lever[1]) / inertia -
						   progressive * r_state.angle * p_def.pullback_acceleration + p_external_torque_dt);
	float v_new = (1.0f - p_def.angular_dampening) * (r_state.angular_velocity + alpha_dt);
	if (std::fabs(v_new) < p_def.min_speed + kFakePhysicsDeadband) {
		v_new = 0.0f;
	}
	float angle_new = r_state.angle + 0.5f * p_dt * (r_state.angular_velocity + v_new) + 0.5f * p_dt * alpha_dt;
	const float max_speed = std::max(p_max_speed_floor, p_def.max_speed);
	if (max_speed > 0.0f && std::fabs(angle_new - r_state.angle) > max_speed * p_dt) {
		const float sign = angle_new > r_state.angle ? 1.0f : (angle_new < r_state.angle ? -1.0f : 0.0f);
		angle_new = r_state.angle + sign * max_speed * p_dt;
	}
	if (angle_new > max_angle) {
		angle_new = max_angle;
		v_new = -(1.0f - p_def.end_dampening) * v_new;
	} else if (angle_new < min_angle) {
		angle_new = min_angle;
		v_new = -(1.0f - p_def.start_dampening) * v_new;
	}
	update_settle(angle_new - r_state.previous_angle, r_state.hinge_settle);
	r_state.previous_angle = angle_new;
	r_state.angular_velocity = v_new;
	r_state.angle = angle_new;
	const core::Transform rotation = rot_axis_angle(axis, angle_new, {});
	out.matrix = core::Transform::from_translation(p_def.pivot).then_inner(rotation).then_inner(
			core::Transform::from_translation(vec::scale(p_def.pivot, -1.0f)));
	out.settled = r_state.hinge_settle >= kFakePhysicsSettleSteps;
	return out;
}

FakePhysicsOutput fake_physics_step(const core::gameplay::VehicleFakePhysicsDef &p_def, FakePhysicsState &r_state,
		const core::Transform &p_parent, float p_dt, float p_parent_max_speed, float p_max_speed_floor,
		float p_external_torque_dt) {
	FakePhysicsOutput out = p_def.spring
			? fake_spring_step(p_def, r_state, p_parent, p_dt, p_parent_max_speed, p_max_speed_floor)
			: fake_hinge_step(p_def, r_state, p_parent, p_dt, p_parent_max_speed, p_max_speed_floor,
					  p_external_torque_dt);
	bool settled = out.settled;
	// STAND-IN: each child fake-physics state starts fresh every step; all sampled retail ChildFakePhysics links are
	// null. Settle: a child spring or hinge observed across steps and its retained state.
	for (const core::gameplay::VehicleFakePhysicsDef &child : p_def.children) {
		FakePhysicsState child_state;
		const core::Transform child_parent = out.matrix.then_inner(p_parent);
		const FakePhysicsOutput child_out =
				fake_physics_step(child, child_state, child_parent, p_dt, p_parent_max_speed, p_max_speed_floor,
						p_external_torque_dt);
		out.matrix = out.matrix.then_inner(child_out.matrix);
		settled = settled && child_out.settled;
	}
	out.settled = settled;
	return out;
}

VehicleBoneRig::VehicleBoneRig(const core::gameplay::VehicleSkeletonDef &p_skeleton,
		std::span<const core::gameplay::VehicleBoneFakePhysicsDef> p_bindings) :
		skeleton_(p_skeleton) {
	const size_t n = skeleton_.local_pose.size();
	skeleton_pose_.assign(n, core::Transform::identity());
	previous_skeleton_.assign(n, core::Transform::identity());
	targets_.assign(n, core::Transform::identity());
	model_.assign(n, core::Transform::identity());
	component_model_.assign(n, core::Transform::identity());
	component_skeleton_.assign(n, core::Transform::identity());
	for (size_t b = 0; b < n; ++b) {
		const int32_t parent = b < skeleton_.parents.size() ? skeleton_.parents[b] : -1;
		component_skeleton_[b] = parent >= 0 && size_t(parent) < b
				? component_skeleton_[size_t(parent)].then_inner(skeleton_.local_pose[b])
				: skeleton_.local_pose[b];
	}
	for (const core::gameplay::VehicleBoneFakePhysicsDef &b : p_bindings) {
		int32_t bone = b.bone_id;
		if (bone < 0 || size_t(bone) >= n) {
			bone = skeleton_.find(b.bone_name);
		}
		if (bone >= 0 && size_t(bone) < n) {
			bindings_.push_back(VehicleBoneBinding{ bone, b.physics, FakePhysicsState{}, core::Transform::identity() });
		}
	}
}

void VehicleBoneRig::step(const core::Transform &p_mesh_world, float p_dt, float p_parent_max_speed,
		float p_max_speed_floor, float p_blend_weight, float p_blend_time) {
	const size_t n = skeleton_.local_pose.size();
	if (n == 0) {
		return;
	}
	std::vector<core::Transform> current(n);
	for (size_t b = 0; b < n; ++b) {
		current[b] = p_mesh_world.then_inner(component_skeleton_[b]);
	}
	skeleton_pose_.resize(n);
	if (cached_ && p_blend_weight != 1.0f) {
		const float alpha = (1.0f - p_blend_weight) /
				std::max(p_blend_time + 1.0f - p_blend_weight, 0.001f);
		for (size_t b = 0; b < n; ++b) {
			skeleton_pose_[b] = lerp_transform(previous_skeleton_[b], current[b], alpha);
		}
	} else {
		skeleton_pose_ = current;
	}
	targets_.assign(n, core::Transform::identity());
	for (VehicleBoneBinding &binding : bindings_) {
		if (p_dt > 1e-6f) {
			const FakePhysicsOutput out = fake_physics_step(binding.physics, binding.state,
					skeleton_pose_[size_t(binding.bone)], p_dt, p_parent_max_speed, p_max_speed_floor);
			binding.output = out.matrix;
			binding.state.last_dt = p_dt;
			binding.settled = out.settled;
		}
		targets_[size_t(binding.bone)] = binding.output.then_inner(targets_[size_t(binding.bone)]);
	}
	model_.resize(n);
	component_model_.resize(n);
	const core::Transform inverse_world = p_mesh_world.inverse();
	for (size_t b = 0; b < n; ++b) {
		model_[b] = skeleton_pose_[b].then_inner(targets_[b]);
		component_model_[b] = inverse_world.then_inner(model_[b]);
	}
	previous_skeleton_ = std::move(current);
	cached_ = true;
	cached_weight_ = p_blend_weight;
	cached_time_ = p_blend_time;
}

bool VehicleBoneRig::any_unsettled() const {
	for (const VehicleBoneBinding &b : bindings_) {
		if (!b.settled) {
			return true;
		}
	}
	return false;
}

core::Transform VehicleBoneRig::local(size_t p_bone) const {
	if (p_bone >= component_model_.size()) {
		return core::Transform::identity();
	}
	const int32_t parent = p_bone < skeleton_.parents.size() ? skeleton_.parents[p_bone] : -1;
	if (parent >= 0 && size_t(parent) < p_bone) {
		return component_model_[size_t(parent)].inverse().then_inner(component_model_[p_bone]);
	}
	return component_model_[p_bone];
}

float track_normal_average(std::span<const float> p_normal_wheel_spin) {
	float sum = 0.0f;
	for (const float spin : p_normal_wheel_spin) {
		sum += spin;
	}
	return sum / std::max(1.0f, float(p_normal_wheel_spin.size()));
}

// STAND-IN: averaging and scroll run together and dirty is set while secondary is unused; retail gates them with a
// handshake. Settle: notes R23-VG-parts B2/C13 on the scroll pass, the averaging pass and their cadence.
void track_scroll_step(TrackScrollState &r_state, float p_scroll_factor, float p_average, float p_dt) {
	r_state.average = p_average;
	r_state.phase += p_scroll_factor * p_average * p_dt;
	if (r_state.phase > 1.0f) {
		r_state.phase = 0.0f;
	} else if (r_state.phase < 0.0f) {
		r_state.phase = 1.0f;
	}
	r_state.dirty = true;
}

std::optional<float> follow_wheel_y(std::span<const FollowWheelSample> p_normal_wheels, float p_follow_z,
		float p_follow_y) {
	(void)p_follow_y;
	if (p_normal_wheels.size() < 2) {
		return std::nullopt;
	}
	size_t first = p_normal_wheels.size(), second = p_normal_wheels.size();
	float first_diff = 1e30f, second_diff = 1e30f;
	for (size_t i = 0; i < p_normal_wheels.size(); ++i) {
		const float diff = std::fabs(p_normal_wheels[i].z - p_follow_z);
		if (diff < first_diff) {
			second = first;
			second_diff = first_diff;
			first = i;
			first_diff = diff;
		} else if (diff < second_diff) {
			second = i;
			second_diff = diff;
		}
	}
	if (first >= p_normal_wheels.size() || second >= p_normal_wheels.size()) {
		return std::nullopt;
	}
	const float az = p_normal_wheels[first].z, bz = p_normal_wheels[second].z;
	if (az == bz) {
		return std::nullopt;
	}
	const float ratio = (p_follow_z - az) / (bz - az);
	return p_normal_wheels[first].y + (p_normal_wheels[second].y - p_normal_wheels[first].y) * ratio;
}

VehicleTrackRig::VehicleTrackRig(const core::gameplay::VehicleSkeletonDef &p_skeleton,
		const core::gameplay::VehicleSkinnedMeshDef &p_mesh) :
		skeleton_(p_skeleton), wheels_(p_mesh.track_wheels), scroll_factor_(p_mesh.scroll_factor) {
	const size_t n = skeleton_.local_pose.size();
	local_ = skeleton_.local_pose;
	model_.assign(n, core::Transform::identity());
	for (size_t b = 0; b < n; ++b) {
		const int32_t parent = b < skeleton_.parents.size() ? skeleton_.parents[b] : -1;
		model_[b] = parent >= 0 && size_t(parent) < b
				? model_[size_t(parent)].then_inner(local_[b])
				: local_[b];
	}
	angles_.assign(wheels_.size(), 0.0f);
	baseline_suspension_.assign(wheels_.size(), 0.0f);
	has_baseline_.assign(wheels_.size(), false);
}

size_t VehicleTrackRig::normal_count() const {
	return size_t(std::count_if(wheels_.begin(), wheels_.end(),
			[](const core::gameplay::VehicleTrackWheelDef &w) {
				return w.physics == core::gameplay::VehicleWheelPhysics::Normal;
			}));
}

void VehicleTrackRig::step(std::span<const float> p_wheel_spin, std::span<const float> p_suspension, float p_dt) {
	if (wheels_.empty()) {
		return;
	}
	std::vector<float> spins;
	for (const core::gameplay::VehicleTrackWheelDef &w : wheels_) {
		if (w.physics == core::gameplay::VehicleWheelPhysics::Normal && w.sim_wheel >= 0 &&
				size_t(w.sim_wheel) < p_wheel_spin.size()) {
			spins.push_back(p_wheel_spin[size_t(w.sim_wheel)]);
		}
	}
	const float average = track_normal_average(spins);
	track_scroll_step(scroll_, scroll_factor_, average, p_dt);
	local_ = skeleton_.local_pose;
	for (size_t w = 0; w < wheels_.size(); ++w) {
		const core::gameplay::VehicleTrackWheelDef &wheel = wheels_[w];
		const int32_t bone = skeleton_.find(wheel.bone_name);
		if (wheel.physics == core::gameplay::VehicleWheelPhysics::Normal && bone >= 0 &&
				size_t(bone) < local_.size()) {
			if (std::fabs(average) > 1e-6f) {
				angles_[w] += average * p_dt * 0.5f;
			}
			// STAND-IN: the normal wheel's bone shifts in local Y by its physics suspension length from the first
			// step's baseline; no note describes that motion. Settle: the retail normal-wheel bone transform.
			if (wheel.sim_wheel >= 0 && size_t(wheel.sim_wheel) < p_suspension.size()) {
				const float susp = p_suspension[size_t(wheel.sim_wheel)];
				if (!has_baseline_[w]) {
					baseline_suspension_[w] = susp;
					has_baseline_[w] = true;
				}
				local_[size_t(bone)].trans[1] += susp - baseline_suspension_[w];
			}
			const core::Transform spin = core::Transform::from_rotation_translation(
					{ std::sin(0.5f * angles_[w]), 0.0f, 0.0f, std::cos(0.5f * angles_[w]) }, {});
			local_[size_t(bone)] = local_[size_t(bone)].then_inner(spin);
		}
	}
	std::vector<FollowWheelSample> samples;
	for (size_t w = 0; w < wheels_.size(); ++w) {
		const core::gameplay::VehicleTrackWheelDef &wheel = wheels_[w];
		if (wheel.physics != core::gameplay::VehicleWheelPhysics::Normal) {
			continue;
		}
		const int32_t bone = skeleton_.find(wheel.bone_name);
		if (bone >= 0 && size_t(bone) < local_.size()) {
			samples.push_back(FollowWheelSample{ local_[size_t(bone)].trans[2], local_[size_t(bone)].trans[1] });
		}
	}
	for (size_t w = 0; w < wheels_.size(); ++w) {
		const core::gameplay::VehicleTrackWheelDef &wheel = wheels_[w];
		if (wheel.physics != core::gameplay::VehicleWheelPhysics::Follow) {
			continue;
		}
		const int32_t bone = skeleton_.find(wheel.bone_name);
		if (bone < 0 || size_t(bone) >= local_.size()) {
			continue;
		}
		const core::Transform &rest = skeleton_.local_pose[size_t(bone)];
		if (const std::optional<float> y = follow_wheel_y(samples, rest.trans[2], rest.trans[1])) {
			local_[size_t(bone)].trans[1] = *y;
		}
	}
	for (size_t b = 0; b < local_.size(); ++b) {
		const int32_t parent = b < skeleton_.parents.size() ? skeleton_.parents[b] : -1;
		model_[b] = parent >= 0 && size_t(parent) < b
				? model_[size_t(parent)].then_inner(local_[b])
				: local_[b];
	}
}

float VehicleTrackRig::normal_wheel_angle(size_t p_wheel) const {
	return p_wheel < wheels_.size() && wheels_[p_wheel].physics == core::gameplay::VehicleWheelPhysics::Normal
			? angles_[p_wheel]
			: 0.0f;
}

void BangerExtrapolator::set_incoming(const core::Vec3 &p_position, const std::array<float, 4> &p_rotation,
		const core::Vec3 &p_linear_velocity) {
	incoming_position_ = p_position;
	const Quat q = q_normalize(Quat{ p_rotation[0], p_rotation[1], p_rotation[2], p_rotation[3] });
	incoming_rotation_ = { q.x, q.y, q.z, q.w };
	linear_velocity_ = p_linear_velocity;
	if (!has_incoming_) {
		has_incoming_ = true;
		pose_.position = incoming_position_;
		pose_.rotation = incoming_rotation_;
	}
	last_incoming_rotation_ = incoming_rotation_;
}

BangerExtrapolationPose BangerExtrapolator::step(float p_dt, float p_orientation_field, const core::Vec3 &p_bounds_min,
		const core::Vec3 &p_bounds_max) {
	if (!has_incoming_) {
		return pose_;
	}
	core::Vec3 candidate = vec::add(incoming_position_, vec::scale(linear_velocity_, p_dt));
	bool clamped = false;
	for (size_t k = 0; k < 3; ++k) {
		const float v = std::clamp(candidate[k], p_bounds_min[k], p_bounds_max[k]);
		if (v != candidate[k]) {
			clamped = true;
		}
		candidate[k] = v;
	}
	if (clamped) {
		pose_.position = incoming_position_;
		linear_velocity_ = {};
	} else {
		pose_.position = candidate;
	}
	const Quat from{ pose_.rotation[0], pose_.rotation[1], pose_.rotation[2], pose_.rotation[3] };
	const Quat to{ incoming_rotation_[0], incoming_rotation_[1], incoming_rotation_[2], incoming_rotation_[3] };
	float dot = from.x * to.x + from.y * to.y + from.z * to.z + from.w * to.w;
	Quat target = to;
	if (dot < 0.0f) {
		dot = -dot;
		target = { -to.x, -to.y, -to.z, -to.w };
	}
	dot = std::clamp(dot, -1.0f, 1.0f);
	const float angle = std::acos(dot);
	const float fraction = p_orientation_field > 0.0f ? std::clamp(p_dt / p_orientation_field, 0.0f, 1.0f) : 0.0f;
	Quat corrected;
	if (angle < 1e-5f) {
		corrected = q_normalize(Quat{ from.x + (target.x - from.x) * fraction, from.y + (target.y - from.y) * fraction,
				from.z + (target.z - from.z) * fraction, from.w + (target.w - from.w) * fraction });
	} else {
		const float v = std::sqrt(std::max(0.0f, 1.0f - dot * dot));
		if (v < 1e-6f) {
			corrected = from;
		} else {
			const float a = std::sin((1.0f - fraction) * angle) / v;
			const float b = std::sin(fraction * angle) / v;
			corrected = q_normalize(Quat{ from.x * a + target.x * b, from.y * a + target.y * b,
				from.z * a + target.z * b, from.w * a + target.w * b });
		}
	}
	pose_.rotation = { corrected.x, corrected.y, corrected.z, corrected.w };
	last_incoming_rotation_ = incoming_rotation_;
	return pose_;
}

}
