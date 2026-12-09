#pragma once

#include "bf3/sim/sim_types.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace bf3::sim {
class CollisionWorld;
}

namespace bf3::host {
struct SharedLevel;
}

namespace bf3::godot_side {

class Bf3LevelSession;
class Bf3NativeHud;

struct MinimapVehicleInputs {
	bool alive = false;
	bool spawn_screen = false;
	uint8_t own_slot = 0xFF;
	std::shared_ptr<const bf3::host::SharedLevel> level;
	Bf3NativeHud *hud = nullptr;
	const bf3::sim::CollisionWorld *world = nullptr;
	std::function<void()> deploy;
	std::function<bool(const std::string &)> shot;
};

class MinimapVehicleRun {
public:
	explicit MinimapVehicleRun(std::string p_shot);
	bool step(Bf3LevelSession &r_session, const MinimapVehicleInputs &p_in, double p_delta);
	int exit_code() const { return failures_ == 0 && rows_ > 0 ? 0 : 1; }

private:
	enum class Phase : uint8_t { WaitScreen, Deploying, Seek, Holding, Moving, Before, Spotted, After, Done };

	void row(const std::string &p_name, bool p_pass, const std::string &p_detail);
	void enter(Phase p_phase);
	bool fail(const std::string &p_name, const std::string &p_detail);
	void send(Bf3LevelSession &r_session, uint8_t p_kind, uint8_t p_slot, uint32_t p_index, const bf3::sim::Vec3 &p_at);
	bool seek(Bf3LevelSession &r_session, const MinimapVehicleInputs &p_in);
	bool stand_near(const MinimapVehicleInputs &p_in);
	int presented(Bf3LevelSession &r_session) const;
	bool drawn(const MinimapVehicleInputs &p_in, std::string &r_detail) const;

	std::string shot_;
	Phase phase_ = Phase::WaitScreen;
	double t_ = 0.0;
	double next_press_ = 0.0;
	uint8_t team_ = 0;
	uint16_t spawner_ = 0;
	std::string icon_;
	bf3::sim::Vec3 hull_{};
	bf3::sim::Vec3 stand_{};
	uint32_t paints_before_ = 0;
	uint32_t maps_before_ = 0;
	double none_since_ = -1.0;
	bool marked_ = false;
	uint32_t request_id_ = 0;
	uint32_t reports_ = 0;
	uint32_t confirmed_ = 0;
	uint32_t rows_ = 0;
	uint32_t failures_ = 0;
};

}
