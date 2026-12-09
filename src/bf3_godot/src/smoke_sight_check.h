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
struct PresentedWeapon;
struct SharedLevel;
}

namespace bf3::godot_side {

class Bf3LevelSession;

struct SmokeSightInputs {
	bool alive = false;
	bool spawn_screen = false;
	uint8_t own_slot = 0xFF;
	const bf3::host::PresentedWeapon *weapon = nullptr;
	std::shared_ptr<const bf3::host::SharedLevel> level;
	std::function<void()> deploy;
	std::function<bool(const std::string &)> shot;
	std::function<uint64_t()> fx_detonations;
	std::function<uint32_t()> fx_particles;
	const bf3::sim::CollisionWorld *world = nullptr;
};

class SmokeSightRun {
public:
	explicit SmokeSightRun(std::string p_shot);
	bool step(Bf3LevelSession &r_session, const SmokeSightInputs &p_in, double p_delta);
	int exit_code() const { return failures_ == 0 && rows_ > 0 ? 0 : 1; }

private:
	enum class Phase : uint8_t { WaitScreen, Deploying, Place, Select, Fire, Cloud, Done };

	void row(const std::string &p_name, bool p_pass, const std::string &p_detail);
	void enter(Phase p_phase);
	bool fail(const std::string &p_name, const std::string &p_detail);
	void place(Bf3LevelSession &r_session, const SmokeSightInputs &p_in, uint8_t p_slot, float p_ahead);
	bool clear_lane(const SmokeSightInputs &p_in, float p_yaw) const;

	std::string shot_;
	Phase phase_ = Phase::WaitScreen;
	double t_ = 0.0;
	double next_press_ = 0.0;
	uint16_t smoke_def_ = 0xFFFF;
	uint8_t team_ = 0;
	uint8_t mate_ = 0xFF;
	uint8_t enemy_ = 0xFF;
	float yaw_ = 0.0f;
	bf3::sim::Vec3 feet_{};
	bf3::sim::Vec3 eye_{};
	bf3::sim::Vec3 aim_{};
	uint64_t detonations_before_ = 0;
	uint32_t particles_before_ = 0;
	uint32_t placed_ok_ = 0;
	uint32_t reports_ = 0;
	uint32_t request_id_ = 0;
	bool unspotted_ = false;
	bool enemy_unspotted_ = false;
	uint32_t rows_ = 0;
	uint32_t failures_ = 0;
};

}
