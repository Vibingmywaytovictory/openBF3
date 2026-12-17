#pragma once

#include "bf3/core/gameplay/weapon_def.h"
#include "bf3/sim/sim_types.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bf3::host {
class ClientSession;
struct PresentationFrame;
}

namespace bf3::godot_side {

class Bf3LevelSession;

struct TreeRamInputs {
	bool alive = false;
	uint8_t own_slot = 0xFF;
	std::function<bool(const std::string &)> shot;
};

class TreeRamRun {
public:
	explicit TreeRamRun(std::string p_shots);

	void step(Bf3LevelSession &r_session, const TreeRamInputs &p_in, double p_delta);
	bool finished() const { return finished_; }
	int exit_code() const { return failures_ == 0 ? 0 : 1; }

private:
	enum class Phase : uint8_t {
		Wait,
		Teleport,
		Walk,
		Enter,
		Drive,
		Capture,
		Done,
	};

	bool pick(Bf3LevelSession &r_session, const bf3::host::PresentationFrame &p_frame);
	void fail(const std::string &p_why);

	std::string shots_;
	Phase phase_ = Phase::Wait;
	double t_ = 0.0;
	double phase_t_ = 0.0;
	uint32_t failures_ = 0;
	bool finished_ = false;
	uint16_t spawner_ = 0xFFFF;
	size_t tree_ = 0;
	uint32_t tree_object_ = 0;
	bf3::sim::Vec3 target_{};
	bf3::sim::Vec3 aim_{};
	bf3::sim::Vec3 beside_{};
	bf3::sim::Vec3 lane_dir_{};
	float lane_reach_ = 0.0f;
	uint32_t request_id_ = 500;
	bool use_held_ = false;
	double use_hold_ = 0.0;
	double drive_time_ = 0.0;
	uint64_t contacts_seen_ = 0;
	uint64_t contacts_on_tree_ = 0;
	uint64_t breaks_before_ = 0;
	bool break_seen_ = false;
	bool shot_saved_ = false;
	bool aligned_ = false;
	float contact_speed_ = 0.0f;
	uint32_t capture_frames_ = 0;
	double capture_time_ = 0.0;
};

class TreeHitsRun {
public:
	explicit TreeHitsRun(const std::string &p_spec);

	bool ok() const { return error_.empty(); }
	const std::string &error() const { return error_; }
	using ViewClock = std::function<std::optional<double>(std::string_view)>;

	void step(bf3::host::ClientSession *p_client, const bf3::host::PresentationFrame &p_frame,
			std::span<const bf3::core::gameplay::WeaponDef> p_defs,
			std::span<const bf3::core::gameplay::WeaponDef> p_vehicle_defs, double p_delta,
			const ViewClock &p_seconds_to_view);

private:
	enum class Kind : uint8_t {
		Shots,
		Shell,
		Ram,
		Uproot,
	};
	struct Hit {
		Kind kind = Kind::Shots;
		bf3::sim::Vec3 at{};
		std::string view;
	};

	std::vector<Hit> hits_;
	std::string error_;
	double waited_ = 0.0;
	size_t next_hit_ = 0;
	uint32_t next_id_ = 900;
	bool sent_ = false;
	double since_told_ = 0.0;
	uint32_t breaks_told_ = 0;
	uint64_t poses_told_ = 0;
};

}
