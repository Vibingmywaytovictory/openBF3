#pragma once

#include "bf3/ai/actionplan/move_actions.h"
#include "bf3/ai/actionplan/vehicle_actions.h"
#include "bf3/ai/vehicle/car_control.h"
#include "bf3/host/ai_debug.h"
#include "bf3/sim/command.h"
#include "bf3/sim/nav_query.h"
#include "bf3/sim/sim_types.h"
#include "bot_vehicle_plan.h"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

namespace bf3::sim::bots {
class PathService;
}

namespace bf3::host {

struct TdmShared;
struct BotNav;
struct LevelVehicleKind;

inline constexpr uint32_t kVehiclePathKey = 0x10000u;

sim::NavQuery &drive_query(BotNav &r_nav, const LevelVehicleKind &p_kind);
sim::bots::PathService &drive_paths(BotNav &r_nav, const LevelVehicleKind &p_kind);

// STAND-IN: the host's Detour corridor stands in for BotNavigation behind BAPAMoveToFinding: the move hands the
// interpreter the corridor's next corner and largest turn. Settle: a PlanNavigation over the hull's corridor.
class HostCorridorMove final : public ai::BAPAMoveTo {
public:
	explicit HostCorridorMove(ai::PlanBot &r_bot) : ai::BAPAMoveTo(r_bot) {}
	void set(const ai::Vec2 &p_point, float p_largest) {
		point_ = p_point;
		largest_ = p_largest;
	}
	int update(ai::Vec2 &r_point, bool &r_reached, bool &r_done, float) override {
		r_point = point_;
		r_reached = false;
		r_done = false;
		return 1;
	}
	bool largest_angle_diff(float &r_angle) override {
		r_angle = largest_;
		return true;
	}
	bool uses_pathfinding() const override { return false; }
	bool within_distance() override { return false; }

private:
	ai::Vec2 point_{};
	float largest_ = 0.0f;
};

class BotDriver {
public:
	void new_life();
	bool drive(TdmShared &r_shared, uint8_t p_slot, sim::Tick p_tick, const std::optional<sim::Vec3> &p_goal,
			float p_arrive_m, sim::Command &r_cmd, AiDriveRecord *r_trace = nullptr);
	bool stuck() const { return stuck_; }
	bool wants_move() const { return wants_move_; }
	int8_t mode() const { return mode_; }

private:
	void request(TdmShared &r_shared, uint8_t p_slot, const LevelVehicleKind &p_kind, const sim::Vec3 &p_from,
			float p_radius, const sim::Vec3 &p_goal);
	void release(TdmShared &r_shared, sim::Command &r_cmd);
	void trace(AiDriveRecord *r_trace, AiDriveState p_state, const std::optional<sim::Vec3> &p_goal, float p_arrive_m,
			float p_to_goal, const sim::Command &p_cmd) const;
	uint32_t steer_corners(sim::NavQuery &r_query, const LevelVehicleKind &p_kind, const sim::Vec3 &p_position,
			float p_arrive_m, std::array<sim::NavCorner, sim::kMaxNavCorners> &r_corners, uint32_t &r_first);
	void trace_path(AiDriveRecord *r_trace, sim::NavQuery &r_query, const LevelVehicleKind &p_kind,
			const sim::Vec3 &p_position, float p_arrive_m);
	bool progressing(sim::Tick p_tick, const sim::Vec3 &p_position, float p_throttle, float p_turn);

	std::optional<sim::Vec3> path_goal_;
	sim::NavCorridor corridor_;
	std::vector<sim::NavPolyRef> polys_;
	bool requested_ = false;
	bool following_ = false;
	bool stuck_ = false;
	bool wants_move_ = false;
	int8_t mode_ = 0;
	ai::VehicleMoveMemory memory_;
	std::vector<ai::VehicleObstacle> obstacles_;
	ai::CarProgress progress_;
	sim::Tick checked_ = 0;
	ai::CarAngleDiff angles_;
	uint32_t path_requests_ = 0;
	uint32_t path_failures_ = 0;
	VehiclePlanBot plan_;
	ai::BAPAResetControls stop_{ true, false, false, 0 };
	HostCorridorMove move_{ plan_ };
	ai::VehicleMoveContext move_context_;
};

}
