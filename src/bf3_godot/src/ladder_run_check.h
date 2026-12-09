#pragma once

#include "bf3/sim/soldier_state.h"

#include <cstdint>
#include <functional>
#include <string>

namespace bf3::host {
class ClientSession;
}

namespace bf3::godot_side {

class Bf3LevelSession;

struct LadderRunInputs {
	bool alive = false;
	std::function<bool(const std::string &)> shot;
};

class LadderRunCheck {
public:
	explicit LadderRunCheck(std::string p_shots);
	bool step(Bf3LevelSession &r_session, const LadderRunInputs &p_in, double p_delta);
	int exit_code() const { return failures_ == 0 && rows_ > 0 ? 0 : 1; }

private:
	enum class Phase : uint8_t { WaitAlive, Arrive, Climb, Return, Sprint, Dive, Done };

	void row(const std::string &p_name, bool p_pass, const std::string &p_detail);
	void teleport(bf3::host::ClientSession &r_client, float p_yaw);
	bool arrived(const bf3::sim::Vec3 &p_at) const;
	void shoot(const LadderRunInputs &p_in, const char *p_name);

	std::string shots_;
	Phase phase_ = Phase::WaitAlive;
	double t_ = 0.0;
	double waited_ = 0.0;
	uint32_t request_id_ = 0;
	bf3::sim::Vec3 start_{};
	float yaw_ = 0.0f;
	float top_ = 0.0f;
	float base_ = 0.0f;
	uint32_t climb_frames_ = 0;
	uint32_t climb_shots_ = 0;
	uint32_t dive_frames_ = 0;
	bool dive_shot_ = false;
	bf3::sim::Vec3 press_at_{};
	uint32_t rows_ = 0;
	uint32_t failures_ = 0;
};

}
