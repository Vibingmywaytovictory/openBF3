#pragma once

#include <cstdint>

namespace bf3::core::gameplay {
struct SoldierDef;
}

namespace bf3::sim::weapons {

// SOURCE: notes R-C4 constants (the 0.1 m/s speed gate, the 2 per second blend, the 0.5 s penalty knee, the 10.0
// sway phase rate) and its checker (holds start and run out below 1e-6 s).
inline constexpr float kBreathMaxSpeed = 0.1f;
inline constexpr float kBreathBlendRate = 2.0f;
inline constexpr float kBreathPenaltyKnee = 0.5f;
inline constexpr float kBreathEpsilon = 1e-6f;
inline constexpr double kScopeSwayPhaseRate = 10.0;

struct BreathParams {
	bool present = false;
	float time = 0;
	float release_time = 0;
	float penalty_multiplier = 0;
	float penalty_timeout = 0;

	constexpr bool operator==(const BreathParams &) const = default;
};

struct BreathState {
	float timer = 0;
	float blend = 1;
	float penalty_timer = 0;
	float penalty = 1;
	bool holding = false;
	bool request = false;
	bool request_prev = false;
	bool button_prev = false;

	constexpr bool operator==(const BreathState &) const = default;
};

struct BreathInput {
	bool button = false;
	bool hold_mode = true;
	bool aimed = false;
	bool allowed = false;
	float speed = 0;
	float dt = 0;
};

struct BreathEvents {
	bool started = false;
	bool stopped = false;
	bool ran_out = false;
};

BreathParams make_breath_params(const core::gameplay::SoldierDef &p_soldier);

BreathEvents step_breath(BreathState &r_state, const BreathParams &p_params, const BreathInput &p_input);
float breath_factor(const BreathState &p_state, const BreathParams &p_params);

struct ScopeSwayLevel {
	float sway_pitch = 0;
	float sway_yaw = 0;
	float supported_sway_pitch = 0;
	float supported_sway_yaw = 0;
	float time_pitch = 0;
	float time_yaw = 0;

	constexpr bool operator==(const ScopeSwayLevel &) const = default;
};

struct ScopeSwayState {
	double phase = 0;
	double phase_yaw = 0;
	double phase_pitch = 0;
	float yaw = 0;
	float pitch = 0;
};

struct ScopeSwayInput {
	float dt = 0;
	float steadiness = 1;
	bool supported = false;
	float breath = 1;
	float suppression = 0;
	const ScopeSwayLevel *level = nullptr;
};

struct ScopeSwayDelta {
	float yaw = 0;
	float pitch = 0;
};

ScopeSwayDelta step_scope_sway(ScopeSwayState &r_state, const ScopeSwayInput &p_input);

}
