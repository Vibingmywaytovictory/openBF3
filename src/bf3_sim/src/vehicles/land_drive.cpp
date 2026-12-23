#include "land_drive.h"

#include "../jolt_convert.h"

#include "bf3/sim/vehicles/chassis_rules.h"
#include "bf3/sim/vehicles/land_rules.h"
#include "bf3/sim/vehicles/land_wheel.h"
#include "bf3/sim/vehicles/tracked_rules.h"
#include "bf3/sim/vehicles/tyre_rules.h"

#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Vehicle/WheeledVehicleController.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace bf3::sim {

namespace {

constexpr float kLockedWheelTorque = std::numeric_limits<float>::max() * kTickSeconds * kTickSeconds;

// INFERRED: the pedals swap in a reverse gear, or in neutral with the direction bit set (R2-G1 C2 swaps them when the
// direction flag changes). Settle: a note on the swap's condition.
bool channels_swapped(const vehicles::GearboxState &p_gearbox) {
	return p_gearbox.gear < 0 || (p_gearbox.gear == 0 && p_gearbox.reverse_direction != 0);
}

bool track_steered(const VehicleModel &p_model) {
	for (size_t i = 0; i < p_model.wheel_count; ++i) {
		if (p_model.wheels[i].track_steer != 0) {
			return true;
		}
	}
	return false;
}

JPH::Vec3 on_plane(const JPH::Vec3 &p_axis, const JPH::Vec3 &p_normal) {
	const JPH::Vec3 projected = p_axis - p_normal * p_axis.Dot(p_normal);
	const float length = projected.Length();
	return length > vehicles::kAxisEpsilon ? projected / length : JPH::Vec3::sZero();
}

LandWheelState wheel_state(const VehicleTyreState &p_tyre, float p_spin) {
	LandWheelState s;
	s.spin = p_spin;
	s.slip_ratio = { p_tyre.slip_ratio_sum, p_tyre.slip_ratio_samples };
	s.slip_angle = { p_tyre.slip_angle_sum, p_tyre.slip_angle_samples };
	s.grip = vehicles::TyreGrip(p_tyre.grip);
	s.track_steer = p_tyre.track_steer;
	return s;
}

void store_wheel_state(const LandWheelState &p_state, VehicleTyreState &r_tyre) {
	r_tyre.slip_ratio_sum = p_state.slip_ratio.sum;
	r_tyre.slip_ratio_samples = p_state.slip_ratio.count;
	r_tyre.slip_angle_sum = p_state.slip_angle.sum;
	r_tyre.slip_angle_samples = p_state.slip_angle.count;
	r_tyre.grip = uint8_t(p_state.grip);
	r_tyre.track_steer = p_state.track_steer;
}

// SOURCE: notes R5-G1-6 2 (more than 2 wheels; front bar on the two largest z, rear bar on the two smallest).
// INFERRED: the sort key is the wheel's data z, as the note infers. Settle: a note on the wheel list's sort key.
void anti_roll_bars(const VehicleModel &p_model, std::array<float, kMaxVehicleWheels> &r_loads) {
	if (p_model.wheel_count <= 2 || (p_model.anti_roll_front == 0.0f && p_model.anti_roll_rear == 0.0f)) {
		return;
	}
	std::array<uint8_t, kMaxVehicleWheels> order{};
	for (uint8_t i = 0; i < p_model.wheel_count; ++i) {
		order[i] = i;
	}
	std::stable_sort(order.begin(), order.begin() + p_model.wheel_count, [&](uint8_t p_a, uint8_t p_b) {
		return p_model.wheels[p_a].data_centre[2] > p_model.wheels[p_b].data_centre[2];
	});
	const auto bar = [&](uint8_t p_a, uint8_t p_b, float p_stiffness) {
		if (p_stiffness == 0.0f ||
				!(std::fabs(p_model.wheels[p_a].data_centre[2] - p_model.wheels[p_b].data_centre[2]) <
						vehicles::kAntiRollSameAxle)) {
			return;
		}
		const std::array<float, 2> barred = vehicles::anti_roll_loads(r_loads[p_a], r_loads[p_b], p_stiffness);
		r_loads[p_a] = barred[0];
		r_loads[p_b] = barred[1];
	};
	bar(order[0], order[1], p_model.anti_roll_front);
	bar(order[p_model.wheel_count - 2u], order[p_model.wheel_count - 1u], p_model.anti_roll_rear);
}

// SOURCE: notes R7-G1-standstill 1, 3b and 3c (BF3's tick dt in every substep call; every wheel's spin zeroed).
void stand_still_sleep(JPH::Body &r_body, std::array<LandWheelState, kMaxVehicleWheels> &r_states, size_t p_wheels) {
	const JPH::Vec3 v = r_body.GetLinearVelocity();
	const JPH::Vec3 w = r_body.GetAngularVelocity();
	const vehicles::ChassisVelocity damped = vehicles::stand_still_damped(
			{ { v.GetX(), v.GetY(), v.GetZ() }, { w.GetX(), w.GetY(), w.GetZ() } }, 1.0f / vehicles::kChassisTickHz);
	r_body.SetLinearVelocity(JPH::Vec3(damped.linear[0], damped.linear[1], damped.linear[2]));
	r_body.SetAngularVelocity(JPH::Vec3(damped.angular[0], damped.angular[1], damped.angular[2]));
	for (size_t i = 0; i < p_wheels; ++i) {
		r_states[i].spin = 0.0f;
	}
}

struct WheelGeometry {
	bool grounded = false;
	JPH::RVec3 contact;
	JPH::RVec3 applied;
	JPH::Vec3 normal, longitudinal, lateral, suspension;
	JPH::Vec3 ground_velocity;
	float compression = 0;
};
}

JPH::SpringSettings land_spring(const VehicleModel &p_model, const VehicleWheelModel &p_wheel, float p_speed,
		float p_compression, float p_extension_speed) {
	const uint32_t substeps = vehicles::chassis_substeps(p_speed, true);
	const float ratio = p_wheel.suspension_max > 0.0f ? p_compression / p_wheel.suspension_max : 0.0f;
	const float progressive = vehicles::spring_progressive(
			ratio, p_wheel.progressive_start, p_wheel.progressive_exponent, vehicles::kProgressiveSetting);
	const float stiffness = vehicles::spring_substep_factor(substeps) * p_wheel.spring_constant * progressive;
	const float damping = vehicles::damper_coefficient(p_model.mass, p_model.wheel_count, p_wheel.spring_damping,
			progressive, 1.0f / (vehicles::kChassisTickHz * float(substeps)));
	return JPH::SpringSettings(JPH::ESpringMode::StiffnessAndDamping, stiffness,
			vehicles::damper_clamped_coefficient(damping, stiffness * p_compression, p_extension_speed));
}

VehicleDriverState land_driver_at_rest(const VehicleModel &p_model) {
	VehicleDriverState d;
	d.engine_rpm = p_model.land.engine.rpm_min;
	// SOURCE: notes R9-G1-boost D checker (the tank starts at the raw DissipationTime, unfloored).
	d.boost_tank = p_model.land.boost.dissipation_time;
	return d;
}

void land_drive(VehicleWorld::Impl &r_world, VehicleSlot p_slot, const VehicleCommand &p_command) {
	VehicleWorld::Impl::Vehicle &v = r_world.vehicles[p_slot];
	const VehicleModel &m = *v.model;
	const LandDriveModel &land = m.land;
	VehicleDriverState &d = v.driver;
	const float dt = kTickSeconds;

	const float throttle_axis = float(std::max<int>(p_command.throttle, -127)) / 127.0f;
	const float brake_axis = float(p_command.brake) / 255.0f;
	const float steer_axis = float(std::max<int>(p_command.steer, -127)) / 127.0f;
	const bool hand_brake = (p_command.buttons & vehicle_buttons::kHandbrake) != 0;
	const float forward_pedal = std::max(throttle_axis, 0.0f);
	const float back_pedal = std::max(-throttle_axis, 0.0f);

	const bool swapped = channels_swapped(d.gearbox);
	const float throttle_in =
			vehicles::shape_deadzone(swapped ? back_pedal : forward_pedal, land.throttle.deadzone, false);
	const float brake_in = vehicles::shape_deadzone(swapped ? forward_pedal : back_pedal, land.brake.deadzone, false);
	const float steer_in = vehicles::shape_deadzone(steer_axis, land.yaw.deadzone, true);
	d.throttle_filter = vehicles::shape_inertia(d.throttle_filter, throttle_in, dt, land.throttle);
	d.brake_filter = vehicles::shape_inertia(d.brake_filter, brake_in, dt, land.brake);
	// SOURCE: notes R-G1 checker 1 (the clamp after inertia is on the yaw channel only).
	d.steer_filter = std::clamp(vehicles::shape_inertia(d.steer_filter, steer_in, dt, land.yaw), -1.0f, 1.0f);
	d.reversing = swapped ? 1 : 0;

	JPH::BodyInterface &bi = r_world.system->GetBodyInterfaceNoLock();
	const JPH::Vec3 velocity = bi.GetLinearVelocity(v.body);
	const JPH::Quat rotation = bi.GetRotation(v.body);
	const float speed = velocity.Length();

	const vehicles::GearboxRule rule = land_gearbox_rule(land);
	vehicles::gearbox_accept(
			rule, d.gearbox, vehicles::gearbox_request(rule, d.gearbox, d.throttle_filter, d.brake_filter, speed));
	vehicles::gearbox_advance(rule, d.gearbox, dt);

	const int32_t gear = d.gearbox.gear;
	// INFERRED: BackwardThrottleLimit is in m/s and cuts the engine torque (R2-G1 E names no unit).
	// Settle: a note on its unit.
	const bool backward_limited = land.limit_backward_throttle && gear < 0 && speed >= land.backward_throttle_limit;
	const float engine_torque = backward_limited
			? 0.0f
			: vehicles::engine_torque(d.engine_rpm, std::span<const float>(land.rpm_points.data(), land.curve_points),
					  std::span<const float>(land.torque_points.data(), land.curve_points), land.power_multiplier,
					  d.throttle_filter, d.gearbox.clutch);
	d.stuck_seconds = vehicles::stuck_seconds_step(d.stuck_seconds, speed * speed, d.throttle_filter, dt);

	const bool tracked = track_steered(m);
	const float steer_max = vehicles::steer_angle(1.0f, vehicle_steer_sensitivity(m, speed));
	const bool idle = forward_pedal == 0.0f && back_pedal == 0.0f && (!tracked || steer_axis == 0.0f);
	// INFERRED: a driven vehicle is in R7-G1-standstill 2's started mode with its engine flag clear, which the notes
	// leave open. Settle: a note on the vehicle mode and the engine type.
	const bool started = (p_command.flags & vehicle_flags::kDriven) != 0;
	// WHY: Jolt applies the suspension inside its solver before it moves the hull, where BF3's damping follows its own
	// suspension impulse, so a vehicle the stand-still rule held keeps Jolt's hold for the next step.
	const bool standing = m.stand_still_sleep && d.stand_still_ticks > 0;
	// STAND-IN: Jolt's tyre friction and an unlimited Jolt brake hold an idle vehicle, driverless or stand-still-held, for
	// R7-G1-standstill's rule (land_wheel_pass skips a driverless one). Settle: run that rule for a driverless vehicle.
	const bool hold = idle && (!started || standing);

	// INFERRED: the command's steer +1 is the notes' yaw -1 (toward data -x). Settle: retail footage of a full right steer.
	// STAND-IN: the command's brake axis brakes the wheels without asking the gearbox to turn.
	// Settle: a note on the brake key.
	v.tick = { engine_torque, land_gear_ratio(land, gear), d.throttle_filter, -d.steer_filter,
		std::max(d.brake_filter, brake_axis), hand_brake ? 1.0f : 0.0f, hold, started };
	v.tick.reversed = swapped;
	// SOURCE: notes R9-G1-boost B 6 (with AllowNegativeThrottle the throttle is clamp(throttle - brake, -1, 1)).
	v.tick.physics_throttle = land.allow_negative_throttle ? std::clamp(d.throttle_filter - d.brake_filter, -1.0f, 1.0f)
														   : d.throttle_filter;
	const bool sprint_held = (p_command.buttons & vehicle_buttons::kBoost) != 0;
	const bool crawl_held = (p_command.buttons & vehicle_buttons::kCrawl) != 0;
	const vehicles::BoostDecision decision = vehicles::boost_decision(land.boost, land.boost_toggle,
			d.boost_latch != 0, sprint_held, crawl_held, sprint_held && !v.boost_was_held, crawl_held && !v.crawl_was_held,
			d.throttle_filter, v.tick.brake, d.boost_tank == 0.0f);
	v.boost_was_held = sprint_held;
	v.crawl_was_held = crawl_held;
	v.tick.boost_bit = decision.boost_bit;
	v.tick.crawl_bit = decision.crawl_bit;
	d.boost_latch = decision.latch ? 1 : 0;
	d.boost_input = v.tick.boost_bit ? 1 : 0;
	// WHY: a sleeping or driverless hull skips the wheel pass, where rule D would find no drain and clear the flag.
	if (!started || !v.tick.boost_bit || v.tick.physics_throttle == 0.0f) {
		d.boosting = 0;
	}
	v.jolt_grip = hold ? 1.0f : 0.0f;

	for (size_t i = 0; i < m.wheel_count; ++i) {
		const VehicleWheelModel &wm = m.wheels[i];
		JPH::Wheel *wheel = v.constraint->GetWheel(JPH::uint(i));
		JPH::WheelSettingsWV &settings = *v.wheel_settings[i];
		const bool grounded = wheel->HasContact();
		const float extension = grounded
				? -(bi.GetPointVelocity(v.body, wheel->GetContactPosition()) -
						  bi.GetPointVelocity(wheel->GetContactBodyID(), wheel->GetContactPosition()))
						   .Dot(rotation * settings.mSuspensionDirection)
				: 0.0f;
		settings.mSuspensionSpring = land_spring(
				m, wm, speed, grounded ? wm.suspension_max - wheel->GetSuspensionLength() : 0.0f, extension);
		settings.mMaxSteerAngle = wm.steers != 0 ? steer_max : 0.0f;
		settings.mMaxBrakeTorque = hold ? kLockedWheelTorque : 0.0f;
		if (hold) {
			wheel->SetAngularVelocity(0.0f);
		}
	}

	if (p_command.throttle != 0 || p_command.brake != 0 || p_command.steer != 0 || hand_brake) {
		bi.ActivateBody(v.body);
	}
	// WHY: Jolt keeps the suspension, contacts and steer angle; its transmission stays neutral and its tyre friction is 0
	// unless held, as land_wheel_pass applies BF3's drive and tyre forces.
	JPH::WheeledVehicleController *controller =
			static_cast<JPH::WheeledVehicleController *>(v.constraint->GetController());
	controller->GetTransmission().Set(0, 0.0f);
	controller->SetDriverInput(0.0f, d.steer_filter, hold ? 1.0f : 0.0f, hand_brake ? 1.0f : 0.0f);
	if (m.wind_resistance && speed > 0.0f) {
		bi.AddForce(v.body, velocity * (-vehicles::wind_drag(m.wind, speed) / speed), JPH::EActivation::DontActivate);
	}
	if (m.down_force) {
		uint32_t grounded_wheels = 0;
		for (size_t i = 0; i < m.wheel_count; ++i) {
			grounded_wheels += v.constraint->GetWheel(JPH::uint(i))->HasContact() ? 1u : 0u;
		}
		const float down = vehicles::down_force(speed, m.wind.air_density, m.down_force_base, m.down_force_wheel_factor,
				m.down_force_per_wheel, m.wheel_count, grounded_wheels);
		bi.AddForce(v.body, JPH::Vec3(0.0f, -down, 0.0f), JPH::EActivation::DontActivate);
	}
}

// SOURCE: notes R6-G1-apply 0 to 5 (per substep: drive, anti-roll on the loads, impulses F x dt at the contact moved by
// CenterOfMassHandlingOffset, then the spin) and R7-G1-standstill 0 (after each substep's impulses).
void land_wheel_pass(VehicleWorld::Impl &r_world, VehicleSlot p_slot) {
	VehicleWorld::Impl::Vehicle &v = r_world.vehicles[p_slot];
	if (!v.used || (v.tick.hold && !v.tick.started)) {
		return;
	}
	JPH::Body &body = *v.constraint->GetVehicleBody();
	if (!body.IsActive()) {
		return;
	}
	const VehicleModel &m = *v.model;
	VehicleDriverState &d = v.driver;
	const JPH::Quat rotation = body.GetRotation();
	const JPH::Vec3 up_axis = rotation * JPH::Vec3::sAxisY();
	const JPH::Vec3 right_axis = rotation * JPH::Vec3::sAxisX();
	const JPH::Vec3 forward_axis = rotation * JPH::Vec3::sAxisZ();
	const float start_speed = body.GetLinearVelocity().Length();
	const uint32_t substeps = vehicles::land_substeps_due(d.substep_clock, start_speed);
	const float dt = vehicles::land_substep_seconds(start_speed);
	const JPH::Vec3 handling = rotation * -to_jolt(m.center_of_mass_handling_offset);
	bool still = false;

	std::array<WheelGeometry, kMaxVehicleWheels> geometry{};
	std::array<LandWheelState, kMaxVehicleWheels> states{};
	for (size_t i = 0; i < m.wheel_count; ++i) {
		const JPH::Wheel *wheel = v.constraint->GetWheel(JPH::uint(i));
		states[i] = wheel_state(d.tyres[i], wheel->GetAngularVelocity());
		WheelGeometry &g = geometry[i];
		g.grounded = wheel->HasContact();
		if (!g.grounded) {
			continue;
		}
		JPH::Vec3 forward, up, right;
		v.constraint->GetWheelLocalBasis(wheel, forward, up, right);
		g.contact = wheel->GetContactPosition();
		g.applied = g.contact + handling;
		g.normal = wheel->GetContactNormal();
		g.longitudinal = on_plane(rotation * forward, g.normal);
		g.lateral = on_plane(rotation * right, g.normal);
		g.suspension = rotation * v.wheel_settings[i]->mSuspensionDirection;
		g.ground_velocity = wheel->GetContactPointVelocity();
		g.compression = m.wheels[i].suspension_max - wheel->GetSuspensionLength();
	}
	uint32_t grounded = 0;
	for (size_t i = 0; i < m.wheel_count; ++i) {
		grounded += geometry[i].grounded ? 1u : 0u;
	}

	for (uint32_t s = 0; s < substeps; ++s) {
		const JPH::Vec3 velocity = body.GetLinearVelocity();
		LandSubstep step;
		// SOURCE: notes R9-G1-boost D (once per substep inside the drive block of a started vehicle) and E 1, E 2.
		// INFERRED: the tank steps before the substep's drive terms read its strength. Settle: a note on the order.
		if (v.tick.started) {
			const vehicles::BoostStep boost = vehicles::boost_engine_step(
					m.land.boost, d.boost_tank, v.tick.boost_bit, v.tick.physics_throttle, v.tick.reversed, dt);
			d.boost_tank = boost.tank;
			d.boosting = boost.active ? 1 : 0;
			step.boost_drive = vehicles::boost_drive_factor(m.land.boost.acceleration_scale, boost.strength);
		}
		step.loss_strength =
				vehicles::boost_loss_strength(m.land.boost, v.tick.boost_bit, v.tick.crawl_bit, velocity.Dot(forward_axis));
		step.dt = dt;
		step.engine_torque = v.tick.engine_torque;
		step.gear_ratio = v.tick.gear_ratio;
		step.throttle = v.tick.throttle;
		step.yaw = v.tick.yaw;
		step.brake = v.tick.brake;
		step.hand_brake = v.tick.hand_brake;
		step.planar_speed = (velocity - up_axis * velocity.Dot(up_axis)).Length();
		step.angular_speed = body.GetAngularVelocity().Length();
		step.right_horizontal_length = std::hypot(right_axis.GetX(), right_axis.GetZ());
		step.forward_up = forward_axis.GetY();
		step.stuck_seconds = d.stuck_seconds;

		std::array<LandWheelContact, kMaxVehicleWheels> contacts{};
		std::array<float, kMaxVehicleWheels> loads{};
		for (size_t i = 0; i < m.wheel_count; ++i) {
			const WheelGeometry &g = geometry[i];
			LandWheelContact &c = contacts[i];
			c.grounded = g.grounded;
			if (!g.grounded) {
				continue;
			}
			const JPH::Vec3 relative = body.GetPointVelocity(g.contact) - g.ground_velocity;
			c.longitudinal_speed = relative.Dot(g.longitudinal);
			c.lateral_speed = relative.Dot(g.lateral);
			c.up_dot_normal = up_axis.Dot(g.normal);
			c.drive_axis_up = g.longitudinal.GetY();
			const float extension = -relative.Dot(g.suspension);
			const JPH::SpringSettings spring = land_spring(m, m.wheels[i], start_speed, g.compression, extension);
			// INFERRED: N is the spring settings' force at the contact's compression and rebound speed, floored at 0 (R2-G1 B).
			// Settle: compare with R2-G1 B's force from the contact distance.
			loads[i] = std::max(spring.mStiffness * g.compression - spring.mDamping * extension, 0.0f);
		}
		// SOURCE: notes R11-G1-t90 A5 and its checker (the loads after the bars push the chassis at the contact moved
		// by -CenterOfMassHandlingOffset; Jolt's own push of the spring load at the contact is taken back).
		const std::array<float, kMaxVehicleWheels> spring_loads = loads;
		anti_roll_bars(m, loads);
		// STAND-IN: the push runs along the contact normal, as Jolt's suspension, where A5 reads chassis up.
		// Settle: a note on the hull's attitude at speed, or a retail top-speed run of a tank on flat ground.
		for (size_t i = 0; i < m.wheel_count; ++i) {
			const WheelGeometry &g = geometry[i];
			if (g.grounded && (loads[i] != spring_loads[i] || handling != JPH::Vec3::sZero())) {
				body.AddImpulse(g.normal * (loads[i] * dt), g.applied);
				body.AddImpulse(g.normal * (-spring_loads[i] * dt), g.contact);
			}
		}

		std::array<LandWheelDrive, kMaxVehicleWheels> drives{};
		bool any_drive = false;
		for (size_t i = 0; i < m.wheel_count; ++i) {
			contacts[i].load = loads[i];
			drives[i] = land_wheel_drive(m, i, step, contacts[i], states[i]);
			any_drive |= land_wheel_drives(drives[i]);
		}
		std::array<JPH::Vec3, kMaxVehicleWheels> impulses{};
		std::array<bool, kMaxVehicleWheels> applied{};
		for (size_t i = 0; i < m.wheel_count; ++i) {
			const LandWheelForce f = land_wheel_apply(m, i, step, contacts[i], drives[i], any_drive, states[i]);
			applied[i] = f.applied;
			impulses[i] = (geometry[i].longitudinal * f.longitudinal - geometry[i].lateral * f.lateral) * dt;
		}
		for (size_t i = 0; i < m.wheel_count; ++i) {
			if (applied[i]) {
				body.AddImpulse(impulses[i], geometry[i].applied);
			}
		}
		if (m.stand_still_brake) {
			still = vehicles::standing_still({ start_speed, body.GetAngularVelocity().Length(), m.wheel_count, grounded,
					any_drive, v.tick.started, v.tick.throttle });
			if (still && m.stand_still_sleep) {
				stand_still_sleep(body, states, m.wheel_count);
			}
		}
	}
	// WHY: R7-G1-standstill 3a's timer is compared with nothing on wheeled vehicles; this count only marks a vehicle the
	// rule held for the next tick's hold.
	if (m.stand_still_brake) {
		d.stand_still_ticks = still
				? uint16_t(std::min<uint32_t>(d.stand_still_ticks + 1u, std::max<uint32_t>(m.stand_still_ticks, 1u)))
				: uint16_t(0);
	}

	for (size_t i = 0; i < m.wheel_count; ++i) {
		v.constraint->GetWheel(JPH::uint(i))->SetAngularVelocity(states[i].spin);
		store_wheel_state(states[i], d.tyres[i]);
	}
}

// SOURCE: notes R5-G1-4 1 (once per tick after the substeps, skipped for an inactive body).
void land_motion_damping(VehicleWorld::Impl &r_world, VehicleSlot p_slot) {
	VehicleWorld::Impl::Vehicle &v = r_world.vehicles[p_slot];
	const VehicleModel &m = *v.model;
	JPH::BodyInterface &bi = r_world.system->GetBodyInterfaceNoLock();
	if (!bi.IsActive(v.body)) {
		return;
	}
	const std::array<float, 3> angular = vehicles::motion_damping_angular(m.motion_damping, kTickSeconds);
	const std::array<float, 3> linear = vehicles::motion_damping_linear(m.motion_damping, kTickSeconds);
	const JPH::Quat rotation = bi.GetRotation(v.body);
	const std::array<JPH::Vec3, 3> axes{ rotation * JPH::Vec3::sAxisX(), rotation * JPH::Vec3::sAxisY(),
		rotation * JPH::Vec3::sAxisZ() };
	JPH::Vec3 w = bi.GetAngularVelocity(v.body);
	JPH::Vec3 u = bi.GetLinearVelocity(v.body);
	for (size_t a = 0; a < 3; ++a) {
		w -= (1.0f - angular[a]) * w.Dot(axes[a]) * axes[a];
		u -= (1.0f - linear[a]) * u.Dot(axes[a]) * axes[a];
	}
	bi.SetLinearAndAngularVelocity(v.body, u, w);
}

// SOURCE: notes R2-G1 D and checker A (after the drive, so the next drive uses this rpm; floor 0 on the gearbox path).
void land_engine_update(VehicleWorld::Impl &r_world, VehicleSlot p_slot) {
	VehicleWorld::Impl::Vehicle &v = r_world.vehicles[p_slot];
	const VehicleModel &m = *v.model;
	const LandDriveModel &land = m.land;
	VehicleDriverState &d = v.driver;
	const float ratio = land_gear_ratio(land, d.gearbox.gear);
	float wheel_rpm_sum = 0.0f;
	uint32_t driven = 0;
	bool grounded = false;
	for (size_t i = 0; i < m.wheel_count; ++i) {
		const VehicleWheelModel &wm = m.wheels[i];
		if (wm.driven == 0) {
			continue;
		}
		const JPH::Wheel *wheel = v.constraint->GetWheel(JPH::uint(i));
		const float omega = wheel->GetAngularVelocity();
		wheel_rpm_sum += vehicles::wheel_rpm(
				std::span<const float>(&omega, 1), ratio, wm.diff_gear_ratio, land.transmission_efficiency);
		grounded |= wheel->HasContact();
		++driven;
	}
	const float wheel_rpm = driven > 0 ? wheel_rpm_sum / float(driven) : 0.0f;
	const vehicles::GearboxRule rule = land_gearbox_rule(land);
	const float target = vehicles::engine_rpm_target(land.engine, d.gearbox.gear != 0,
			vehicles::gearbox_clutch_pressed(rule, d.gearbox), d.gearbox.clutch, d.throttle_filter, wheel_rpm);
	float load = 0.0f;
	if (grounded) {
		const JPH::BodyInterface &bi = r_world.system->GetBodyInterfaceNoLock();
		const JPH::Vec3 forward_axis = bi.GetRotation(v.body) * JPH::Vec3::sAxisZ();
		load = vehicles::engine_load(
				wheel_rpm, d.engine_rpm, forward_axis.GetY(), bi.GetLinearVelocity(v.body).Dot(forward_axis));
	}
	d.engine_rpm = vehicles::engine_rpm_step(
			land.engine, d.engine_rpm, vehicles::engine_rpm_desired(target, load, 0.0f), 0.0f, kTickSeconds);
}

}
