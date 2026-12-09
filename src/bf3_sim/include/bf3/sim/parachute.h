#pragma once

#include "bf3/sim/sim_types.h"
#include "bf3/sim/soldier_state.h"

#include <cstdint>
#include <type_traits>

namespace bf3::sim {

struct ParachuteParams {
	bool present = false;
	float deploy_time = 0;
	float terminal_velocity = 0;
	float forward_drag = 0;
	float angle_of_attack_degrees = 0;
	float bank_offset = 0;
	float throttle_offset = 0;
	float brake_offset = 0;
	float max_roll_degrees = 0;
	float max_pitch_degrees = 0;
	float max_yaw_degrees = 0;
};
static_assert(std::is_trivially_copyable_v<ParachuteParams>);

ParachuteState open_parachute(uint16_t p_yaw);

Vec3 parachute_velocity(const ParachuteParams &p_params, ParachuteState &r_state, const Vec3 &p_velocity,
		float p_throttle, float p_strafe, float p_gravity, float p_dt, float p_reference_hz);

}
