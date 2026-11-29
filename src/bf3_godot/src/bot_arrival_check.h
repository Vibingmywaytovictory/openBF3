#pragma once

#include "bf3/host/client_session.h"
#include "bf3/sim/sim_types.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace bf3::host {
struct LevelVehicles;
}

namespace bf3::sim::logic {
struct ConquestParams;
}

namespace bf3::godot_side {

class Bf3LevelSession;

struct BotArrivalInputs {
	std::function<bool(const std::string &)> shot;
	const sim::logic::ConquestParams *conquest = nullptr;
	const host::LevelVehicles *vehicles = nullptr;
};

class BotArrivalCheck {
public:
	explicit BotArrivalCheck(std::string p_shots);
	bool step(Bf3LevelSession &r_session, const BotArrivalInputs &p_in, double p_delta);
	int exit_code() const { return failures_ == 0 && rows_ > 0 ? 0 : 1; }

private:
	enum class Phase : uint8_t { Watch, Arrive, Out, OutFrame, Done };

	void row(const std::string &p_name, bool p_pass, const std::string &p_detail);
	void aim(Bf3LevelSession &r_session) const;
	void aim_at_soldier(Bf3LevelSession &r_session);
	void tank_driver(const host::PresentationFrame &p_frame, const BotArrivalInputs &p_in) const;
	bool follow(const host::PresentationFrame &p_frame);
	bool face_exit(const host::PresentationFrame &p_frame);
	int hull_class(const BotArrivalInputs &p_in, uint16_t p_spawner) const;
	std::string shot_path(const char *p_what) const;
	bool find_arrival(const host::PresentationFrame &p_frame, const BotArrivalInputs &p_in, bool p_lock);
	int find_exit(const host::PresentationFrame &p_frame, const BotArrivalInputs &p_in);
	bool drive_sequence(Bf3LevelSession &r_session, const BotArrivalInputs &p_in, double p_delta);

	std::string shots_;
	Phase phase_ = Phase::Watch;
	double t_ = 0.0;
	double framed_ = 0.0;
	double waited_ = 0.0;
	std::map<uint16_t, int> start_flag_;
	std::map<uint16_t, sim::Vec3> start_at_;
	float driven_m_ = 0.0f;
	std::array<bool, 2> done_{};
	int class_ = -1;
	int flag_ = -1;
	uint16_t spawner_ = 0;
	sim::Vec3 at_{};
	float heading_ = 0.0f;
	int out_slot_ = -1;
	std::vector<uint8_t> crew_;
	uint32_t arrivals_ = 0;
	bool sequence_done_ = false;
	bool sequencing_ = false;
	double sequence_t_ = 0.0;
	uint32_t sequence_shots_ = 0;
	sim::Vec3 sequence_from_{};
	sim::Vec3 sequence_last_{};
	int sequence_travel_ = 0;
	uint32_t sequence_reversals_ = 0;
	float sequence_path_m_ = 0.0f;
	uint32_t rows_ = 0;
	uint32_t failures_ = 0;
};

}
