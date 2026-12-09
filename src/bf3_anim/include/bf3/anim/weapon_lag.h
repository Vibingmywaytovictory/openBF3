#pragma once

#include "bf3/core/ant/ant_library.h"
#include "bf3/core/result.h"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::anim {

inline constexpr std::string_view kWeaponLagDatabase = "1P_WeaponLagDataContextDatabase";

struct LagPid {
	float proportional = 0;
	float integral = 0;
	float differential = 0;
	float input = 0;
	float max_angle_deg = 0;

	bool operator==(const LagPid &) const = default;
};

enum class LagAxis : uint8_t { Pitch = 0, Yaw = 1, Roll = 2 };

struct LagData {
	std::string name;
	std::array<LagPid, 3> axes{};
};

struct LagEntry {
	bool zoomed = false;
	bool supported = false;
	uint32_t weapon_bits = 0;
	LagData data;
};

struct LagTable {
	std::vector<LagEntry> entries;

	const LagData *pick(bool p_zoomed, bool p_supported, uint32_t p_weapon_type) const;
};

core::Result<LagTable> read_weapon_lag_table(const core::ant::AntLibrary &p_library);

struct LagAxisState {
	float lagged = 0;
	float integral = 0;
	float previous_error = 0;
	float last_input = 0;
};

float lag_axis_reset(LagAxisState &r_state, const LagPid &p_pid, float p_input);
float lag_axis_step(LagAxisState &r_state, const LagPid &p_pid, float p_input, float p_dt);

class WeaponLagFollower {
public:
	std::array<float, 3> step(const LagData *p_data, float p_pitch, float p_yaw, float p_dt);
	void reset() { data_ = nullptr; }

private:
	const LagData *data_ = nullptr;
	std::array<LagAxisState, 3> axes_{};
};

}
