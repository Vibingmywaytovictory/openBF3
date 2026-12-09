#pragma once

#include "bf3/sim/sim_types.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace bf3::sim {
class CollisionWorld;
}

namespace bf3::fx {
class FxWorld;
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
	std::function<const bf3::fx::FxWorld *()> fx_world;
	std::function<std::string(uint16_t)> detonation_effect;
	std::function<bf3::sim::Vec3()> camera_eye;
	const bf3::sim::CollisionWorld *world = nullptr;
};

struct SmokeCloud {
	uint32_t particles = 0;
	uint32_t visible = 0;
	bf3::sim::Vec3 low{};
	bf3::sim::Vec3 high{};
	float max_alpha = 0;
	float max_size = 0;
	uint32_t mate_cover = 0;
	uint32_t enemy_cover = 0;
};

class SmokeSightRun {
public:
	explicit SmokeSightRun(std::string p_shot);
	bool step(Bf3LevelSession &r_session, const SmokeSightInputs &p_in, double p_delta);
	int exit_code() const { return failures_ == 0 && rows_ > 0 ? 0 : 1; }

private:
	enum class Phase : uint8_t { WaitScreen, Deploying, Moving, Select, Place, Fire, Cloud, Done };

	void row(const std::string &p_name, bool p_pass, const std::string &p_detail);
	void enter(Phase p_phase);
	bool fail(const std::string &p_name, const std::string &p_detail);
	void send(Bf3LevelSession &r_session, uint8_t p_kind, uint8_t p_slot, const bf3::sim::Vec3 &p_at, float p_yaw);
	bool clear_lane(const SmokeSightInputs &p_in, const bf3::sim::Vec3 &p_feet, float p_yaw) const;
	bool choose_lane(const SmokeSightInputs &p_in);
	bf3::sim::Vec3 ahead(float p_metres) const;
	bf3::sim::Vec3 on_floor(const SmokeSightInputs &p_in, bf3::sim::Vec3 p_at) const;
	SmokeCloud cloud(const SmokeSightInputs &p_in, const bf3::sim::Vec3 &p_eye) const;
	bool bots_in_place(Bf3LevelSession &r_session, std::string &r_detail) const;
	void capture(Bf3LevelSession &r_session, const SmokeSightInputs &p_in, size_t p_index);

	std::string shot_;
	Phase phase_ = Phase::WaitScreen;
	double t_ = 0.0;
	double next_press_ = 0.0;
	uint16_t smoke_def_ = 0xFFFF;
	std::string smoke_effect_;
	uint8_t team_ = 0;
	uint8_t mate_ = 0xFF;
	uint8_t enemy_ = 0xFF;
	std::array<uint8_t, 8> bots_{};
	uint8_t bot_count_ = 0;
	uint32_t spawn_index_ = 0;
	float yaw_ = 0.0f;
	bf3::sim::Vec3 feet_{};
	bf3::sim::Vec3 aim_{};
	bf3::sim::Vec3 mate_at_{};
	bf3::sim::Vec3 enemy_at_{};
	uint64_t detonations_before_ = 0;
	uint32_t confirmed_ = 0;
	uint32_t reports_ = 0;
	uint32_t request_id_ = 0;
	size_t captures_ = 0;
	bool unspotted_ = false;
	bool enemy_unspotted_ = false;
	uint32_t rows_ = 0;
	uint32_t failures_ = 0;
};

}
