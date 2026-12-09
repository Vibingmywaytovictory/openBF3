#include "bf3/sim/parachute.h"

#include <Jolt/Jolt.h>

#include <Jolt/Math/Trigonometry.h>

#include <algorithm>
#include <cmath>

namespace bf3::sim {

namespace {

float dot(const Vec3 &p_a, const Vec3 &p_b) {
	return p_a[0] * p_b[0] + p_a[1] * p_b[1] + p_a[2] * p_b[2];
}

Vec3 cross(const Vec3 &p_a, const Vec3 &p_b) {
	return { p_a[1] * p_b[2] - p_a[2] * p_b[1], p_a[2] * p_b[0] - p_a[0] * p_b[2], p_a[0] * p_b[1] - p_a[1] * p_b[0] };
}

Vec3 normalised(const Vec3 &p_v) {
	const float length = std::sqrt(dot(p_v, p_v));
	return length > 0.0f ? Vec3{ p_v[0] / length, p_v[1] / length, p_v[2] / length } : Vec3{ 0.0f, 0.0f, 0.0f };
}

// SOURCE: notes R16-SM-parachute B4 and its checker (angle = dt x sign(r) x min(|r| dt, Max), the dt taken twice).
// INFERRED: the inner dt is BF3's 30 Hz tick, so the 60 Hz sim turns at BF3's rate. Settle: R-A0 on the character tick.
float limited_angle(float p_rate, float p_max_degrees, float p_dt, float p_reference_hz) {
	if (p_rate == 0.0f) {
		return 0.0f;
	}
	const float magnitude = std::min(std::fabs(p_rate) / p_reference_hz, p_max_degrees * JPH::JPH_PI / 180.0f);
	return p_dt * (p_rate > 0.0f ? magnitude : -magnitude);
}

}

// SOURCE: notes R16-SM-parachute A and its checker (f is minus the facing; forward row f / |f|, right row
// normalise(f.z, 0, -f.x), up row forward x right; p = 0).
ParachuteState open_parachute(uint16_t p_yaw) {
	const float yaw = yaw_radians(p_yaw);
	const Vec3 f{ -JPH::Sin(yaw), 0.0f, -JPH::Cos(yaw) };
	ParachuteState s;
	s.forward = normalised(f);
	s.right = normalised({ f[2], 0.0f, -f[0] });
	s.up = cross(s.forward, s.right);
	s.deploy = 0.0f;
	return s;
}

// SOURCE: notes R16-SM-parachute B2-B7 and its checker (signed quadratic drag x p, the three turn rates and their
// limits, M = Rx.Ry.Rz on the frame's rows, |dV| clamped to |v|, p += dt / DeployTime); returns v - dV before gravity.
Vec3 parachute_velocity(const ParachuteParams &p_params, ParachuteState &r_state, const Vec3 &p_velocity,
		float p_throttle, float p_strafe, float p_gravity, float p_dt, float p_reference_hz) {
	ParachuteState &s = r_state;
	const float p = s.deploy;
	const float la = dot(p_velocity, s.right);
	const float lb = dot(p_velocity, s.up);
	const float lc = dot(p_velocity, s.forward);
	const float tv = p_params.terminal_velocity;
	// SOURCE: notes R16-SM-parachute B3 (the side drag coefficient 1.0, the vertical one |g| / TerminalVelocity^2).
	const float fa = la * std::fabs(la) * 1.0f * p;
	const float fb = tv > 0.0f ? lb * std::fabs(lb) * p_gravity / (tv * tv) * p : 0.0f;
	const float fc = lc * std::fabs(lc) * p_params.forward_drag * p;
	Vec3 dv{};
	for (size_t k = 0; k < 3; ++k) {
		dv[k] = (fa * s.right[k] + fb * s.up[k] + fc * s.forward[k]) * p_dt;
	}

	const float q = JPH::Sin(p_params.angle_of_attack_degrees * JPH::JPH_PI / 180.0f) +
			p_throttle * (p_throttle > 0.0f ? p_params.throttle_offset : p_params.brake_offset);
	// SOURCE: notes R16-SM-parachute B4 (the gains 5 and 10 and B = BankOffset x LR x 5).
	// INFERRED: LR is the strafe throttle, positive to the right. Settle: R16-SM-parachute Not found (the sign of LR).
	const float bank = p_params.bank_offset * p_strafe * 5.0f;
	const float x = limited_angle(5.0f * (fb * q - fc), p_params.max_pitch_degrees, p_dt, p_reference_hz);
	const float y = limited_angle(10.0f * bank * fc, p_params.max_roll_degrees, p_dt, p_reference_hz);
	const float z = limited_angle(5.0f * fa - bank * fb, p_params.max_yaw_degrees, p_dt, p_reference_hz);
	const float cx = JPH::Cos(x), sx = JPH::Sin(x);
	const float cy = JPH::Cos(y), sy = JPH::Sin(y);
	const float cz = JPH::Cos(z), sz = JPH::Sin(z);
	const float rx[3][3] = { { 1.0f, 0.0f, 0.0f }, { 0.0f, cx, sx }, { 0.0f, -sx, cx } };
	const float ry[3][3] = { { cy, 0.0f, -sy }, { 0.0f, 1.0f, 0.0f }, { sy, 0.0f, cy } };
	const float rz[3][3] = { { cz, sz, 0.0f }, { -sz, cz, 0.0f }, { 0.0f, 0.0f, 1.0f } };
	float xy[3][3]{};
	float m[3][3]{};
	for (size_t i = 0; i < 3; ++i) {
		for (size_t j = 0; j < 3; ++j) {
			for (size_t k = 0; k < 3; ++k) {
				xy[i][j] += rx[i][k] * ry[k][j];
			}
		}
	}
	for (size_t i = 0; i < 3; ++i) {
		for (size_t j = 0; j < 3; ++j) {
			for (size_t k = 0; k < 3; ++k) {
				m[i][j] += xy[i][k] * rz[k][j];
			}
		}
	}
	const Vec3 rows[3] = { s.right, s.up, s.forward };
	Vec3 next[3]{};
	for (size_t i = 0; i < 3; ++i) {
		for (size_t k = 0; k < 3; ++k) {
			next[i][k] = m[i][0] * rows[0][k] + m[i][1] * rows[1][k] + m[i][2] * rows[2][k];
		}
	}
	s.right = next[0];
	s.up = next[1];
	s.forward = next[2];

	const float speed = std::sqrt(dot(p_velocity, p_velocity));
	const float change = std::sqrt(dot(dv, dv));
	if (change > speed && change > 0.0f) {
		for (float &f : dv) {
			f *= speed / change;
		}
	}
	// SOURCE: notes R16-SM-parachute B7 (p + 1 when DeployTime is at most 1e-6 s).
	s.deploy = std::min(1.0f, p_params.deploy_time > 1e-6f ? p + p_dt / p_params.deploy_time : p + 1.0f);
	return { p_velocity[0] - dv[0], p_velocity[1] - dv[1], p_velocity[2] - dv[2] };
}

}
