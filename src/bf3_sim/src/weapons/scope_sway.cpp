#include "bf3/sim/weapons/scope_sway.h"

#include "bf3/core/gameplay/soldier_def.h"

#include <algorithm>
#include <cmath>

namespace bf3::sim::weapons {

BreathParams make_breath_params(const core::gameplay::SoldierDef &p_soldier) {
	BreathParams out;
	if (!p_soldier.breath_control) {
		return out;
	}
	const core::gameplay::BreathControlDef &b = *p_soldier.breath_control;
	const auto ok = [](float p_v) { return std::isfinite(p_v) && p_v >= 0.0f && p_v <= 600.0f; };
	if (!ok(b.time) || !ok(b.release_time) || !ok(b.penalty_multiplier) || !ok(b.penalty_timeout)) {
		return out;
	}
	out.present = true;
	out.time = b.time;
	out.release_time = b.release_time;
	out.penalty_multiplier = b.penalty_multiplier;
	out.penalty_timeout = b.penalty_timeout;
	return out;
}

// SOURCE: notes R-C4 rule A, steps 1 to 6, in that order each update.
BreathEvents step_breath(BreathState &r_state, const BreathParams &p_params, const BreathInput &p_input) {
	BreathEvents ev;
	const float dt = p_input.dt;
	if (p_input.hold_mode) {
		r_state.request = p_input.button;
	} else if (p_input.button && !r_state.button_prev) {
		r_state.request = !r_state.request;
	}
	r_state.button_prev = p_input.button;
	const bool still = p_input.speed <= kBreathMaxSpeed;
	const float t = p_params.present ? p_params.time : 0.0f;
	if (!r_state.holding && r_state.request && !r_state.request_prev && r_state.timer < kBreathEpsilon &&
			p_input.aimed && p_input.allowed && t > 0.0f && still) {
		r_state.holding = true;
		r_state.timer = t;
		ev.started = true;
	}
	r_state.timer = std::max(0.0f, r_state.timer - dt);
	if (r_state.holding) {
		const bool ran_out = r_state.timer < kBreathEpsilon;
		if (ran_out || !(r_state.request && p_input.aimed && still)) {
			r_state.request = false;
			r_state.holding = false;
			if (ran_out) {
				r_state.penalty_timer = p_params.penalty_timeout;
			}
			r_state.timer = p_params.release_time * (t - r_state.timer) / t;
			ev.stopped = true;
			ev.ran_out = ran_out;
		}
	}
	r_state.request_prev = r_state.request;
	const float p = p_params.penalty_multiplier;
	if (r_state.penalty_timer > 0.0f) {
		r_state.penalty_timer = std::max(0.0f, r_state.penalty_timer - dt);
	}
	if (r_state.penalty_timer > kBreathPenaltyKnee) {
		r_state.penalty = std::min(p, r_state.penalty + 2.0f * p * dt);
	} else {
		r_state.penalty = std::max(1.0f, r_state.penalty - 2.0f * p * dt);
	}
	r_state.blend = r_state.holding ? std::max(0.0f, r_state.blend - kBreathBlendRate * dt)
									: std::min(1.0f, r_state.blend + kBreathBlendRate * dt);
	return ev;
}

float breath_factor(const BreathState &p_state, const BreathParams &p_params) {
	return p_params.present ? p_state.blend * p_state.penalty : 1.0f;
}

// SOURCE: notes R-C4 rule B (suppression lifts the breath factor to 1, one phase unsupported and two supported, the
// supported sway frozen without suppression, no sway at hip, the offset applied as its change since the last update).
ScopeSwayDelta step_scope_sway(ScopeSwayState &r_state, const ScopeSwayInput &p_input) {
	float f = p_input.breath;
	if (p_input.suppression > 0.0f && f < 1.0f) {
		f = 1.0f;
	}
	double inc = double(p_input.dt) * double(f) * kScopeSwayPhaseRate;
	if (!p_input.supported) {
		r_state.phase += inc;
	} else {
		inc *= p_input.suppression == 0.0f ? 0.0 : 1.0;
		r_state.phase_yaw += inc;
		r_state.phase_pitch += inc;
	}
	float yaw = 0.0f;
	float pitch = 0.0f;
	if (p_input.level != nullptr) {
		const ScopeSwayLevel &z = *p_input.level;
		const double a = p_input.steadiness;
		const double phase_yaw = p_input.supported ? r_state.phase_yaw : r_state.phase;
		const double phase_pitch = p_input.supported ? r_state.phase_pitch : r_state.phase;
		const double my = p_input.supported ? z.supported_sway_yaw : z.sway_yaw;
		const double mp = p_input.supported ? z.supported_sway_pitch : z.sway_pitch;
		yaw = float(a * my * std::sin(a * double(z.time_yaw) * phase_yaw));
		pitch = float(a * mp * std::cos(a * double(z.time_pitch) * phase_pitch));
	}
	const ScopeSwayDelta delta{ yaw - r_state.yaw, pitch - r_state.pitch };
	r_state.yaw = yaw;
	r_state.pitch = pitch;
	return delta;
}

}
