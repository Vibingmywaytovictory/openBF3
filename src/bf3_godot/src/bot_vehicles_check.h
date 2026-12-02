#pragma once

#include "game_vehicles.h"

#include "bf3/host/client_session.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/sim_types.h"

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace bf3::godot_side {

class Bf3LevelSession;

struct BotVehiclesInputs {
	std::function<bool(const std::string &)> shot;
	std::function<bool(uint8_t, sim::Vec3 &)> drawn_seated;
	std::function<bool(uint8_t, sim::Vec3 &, bool &, bool &)> drawn_root;
	std::span<const SeatedSoldierRoot> seat_roots;
	const GameVehicles *vehicles = nullptr;
	uint8_t own_slot = 0xFF;
	bool alive = false;
};

class BotVehiclesCheck {
public:
	explicit BotVehiclesCheck(std::string p_shots);
	bool step(Bf3LevelSession &r_session, const BotVehiclesInputs &p_in, double p_delta);
	int exit_code() const { return failures_ == 0 && rows_ > 0 ? 0 : 1; }

private:
	enum class Phase : uint8_t { WaitSeated, Frame, Sides, Drive, Crew, CrewSides, Enemy, EnemyUse, EnemyLeave, Done };

	void row(const std::string &p_name, bool p_pass, const std::string &p_detail);
	void aim(Bf3LevelSession &r_session) const;
	bool follow(const host::PresentationFrame &p_frame);
	void see_drawn(const host::PresentationFrame &p_frame, const BotVehiclesInputs &p_in, int p_only = -1);
	bool find_crew(const host::PresentationFrame &p_frame, const BotVehiclesInputs &p_in);
	void see_boarding(const host::PresentationFrame &p_frame, const BotVehiclesInputs &p_in);
	bool find_enemy_hull(const host::PresentationFrame &p_frame);
	bool find_friendly_hull(const host::PresentationFrame &p_frame);
	bool board_enemy_hull(Bf3LevelSession &r_session, const BotVehiclesInputs &p_in, double p_delta);
	bool leave_emptied_hull(Bf3LevelSession &r_session, const BotVehiclesInputs &p_in, double p_delta);
	bool enemy_inconclusive(const BotVehiclesInputs &p_in, bool p_aboard, const std::string &p_detail);

	std::string shots_;
	Phase phase_ = Phase::WaitSeated;
	double t_ = 0.0;
	double framed_ = 0.0;
	uint16_t spawner_ = 0;
	sim::Vec3 at_{};
	sim::Vec3 boarded_{};
	double driving_ = 0.0;
	float heading_ = 0.0f;
	float side_ = 0.0f;
	uint32_t seated_ = 0;
	uint32_t vehicles_ = 0;
	std::vector<SeatedSoldierRoot> last_roots_;
	uint32_t drawn_ = 0;
	uint32_t on_entry_ = 0;
	float drawn_off_ = -1.0f;
	float worst_off_ = 0.0f;
	std::array<sim::Vec3, net::kMaxSlots> foot_root_{};
	std::array<uint8_t, net::kMaxSlots> foot_seen_{};
	uint32_t boardings_ = 0;
	uint32_t boarding_held_ = 0;
	float boarding_worst_ = 0.0f;
	int crew_slot_ = -1;
	size_t crew_seat_ = 0;
	double crew_wait_ = 0.0;
	double enemy_wait_ = 0.0;
	double enemy_step_ = 0.0;
	bool enemy_near_ = false;
	float enemy_press_near_ = 0.0f;
	uint32_t enemy_deaths_ = 0;
	bool enemy_held_ = false;
	uint32_t enemy_inconclusive_ = 0;
	double leave_wait_ = 0.0;
	bool friendly_ = false;
	uint32_t request_id_ = 0;
	uint32_t rows_ = 0;
	uint32_t failures_ = 0;
};

}
