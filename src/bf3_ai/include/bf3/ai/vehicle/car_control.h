// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/CarControl.h, TankControl.h, CommonControls.h,
// EntryCarMoveTo.h, EntryTankMoveTo.h and AIBot/BotNavigation.h @c47317b
#pragma once

#include "bf3/ai/actionplan/plan_input.h"
#include "bf3/ai/knowledge/ai_object.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>

namespace bf3::ai {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/ @c47317b: AIPlanInterpreter/CarControl.cpp (666 arrived), CommonControls.cpp (9999
// no slow-down) and AIBot/BotNavigation.cpp (the 0.5 s angle test), the 3 below.
inline constexpr float kCarArrivedMode = 666.0f;
inline constexpr float kCarNoSlowDown = 9999.0f;
inline constexpr double kCarAngleTestSeconds = 0.5;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotNavigation.cpp @c47317b (updateObstacles' 50 m radius).
inline constexpr float kVehicleObstacleRadius = 50.0f;
// STAND-IN: a hull whose move-to machine turns its commanded direction more than 8 times (four back-and-forth cycles)
// inside one progress radius makes no progress. Settle: BF2's reaction to a hull cycling its move-to statuses.
inline constexpr uint32_t kMostDirectionTurnsInPlace = 8;

struct CarControls {
	float turn = 0.0f;
	float throttle = 0.0f;

	bool operator==(const CarControls &) const = default;
};

// STAND-IN: the yaw rate turnTowardsDirection strives for through BF2's physics (striveForRotationalSpeed) is returned,
// not applied; the host drives hulls through VehicleCommand inputs only. Settle: a BF3 physics hook for it, if any.
struct TankTurn {
	CarControls controls;
	float rotational_speed = 0.0f;
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/TankControl.cpp @c47317b (striveForRotationalSpeed's
	// step).
	float rotational_speed_step = 0.05f;
};

struct TankTurnTo {
	TankTurn turn;
	bool turning = false;
};

struct CarCommand {
	float mode = 1.0f;
	float angle = 0.0f;
	float speed_sign = 1.0f;
	float speed_limit = 0.0f;
};

struct CarSpace {
	float front = 0.0f;
	float back = 0.0f;
	float left = 0.0f;
	float right = 0.0f;
};

struct VehicleObstacle {
	uint32_t handle = kNoHandle;
	Vec3 position{};
	Vec3 velocity{};
	float radius = 0.0f;
	float smallest_radius = 0.0f;
	bool soldier = false;
	bool alive = true;
	bool mobile = true;
	bool human_driver = false;
};

struct VehicleMoveMemory {
	int status = 0;
	uint32_t collided = kNoHandle;
	Vec3 collided_at{};
	int avoid_side = 0;
	bool avoid_side_changed = false;
	bool ignore_obstacles = false;
	uint32_t slow_down_target = kNoHandle;

	bool set_avoid_side(int p_side);
};

struct VehicleSideRoom {
	bool on_nav = false;
	Vec3 at{};
	float right = 0.0f;
	float left = 0.0f;
};

using VehicleSideRoomTrace = std::function<VehicleSideRoom(const VehicleObstacle &, float)>;

struct CarSituation {
	bool tracked = false;
	uint32_t self = kNoHandle;
	float radius = 0.0f;
	float smallest_radius = 0.0f;
	float max_speed = 0.0f;
	Vec3 position{};
	Vec3 facing{ 0.0f, 0.0f, 1.0f };
	Vec3 velocity{};
	Vec2 forward{ 0.0f, 1.0f };
	Vec2 normal{ 1.0f, 0.0f };
	Vec2 desired{ 0.0f, 1.0f };
	float desired_speed = 0.0f;
	Vec2 goal{};
	float goal_distance = 0.0f;
	float forward_speed = 0.0f;
	CarSpace space;
	Vec3 space_origin{};
	std::span<const Vec3> back_axes;
	std::span<const VehicleObstacle> obstacles;
	VehicleSideRoomTrace side_room;
	float slow_down = kCarNoSlowDown;
	bool slow_down_stop = false;
};

// WHY: CarControl's actionStatusDecision reads the engine's traces and obstacle lists; the host fills the situation
// from its nav mesh and vehicles, and the move entry fills the direction and distance and reads the command back.
struct VehicleMoveContext {
	CarSituation situation;
	VehicleMoveMemory *memory = nullptr;
	CarCommand command;
};

struct VehicleCollision {
	bool collision = false;
	float dot_forward = 0.0f;
	float angle_to_obstacle = 0.0f;
	bool out_of_our_way = false;
	bool passing = false;
	uint32_t obstacle = kNoHandle;
	bool collided_seen = false;
	float avoid_angle = 0.0f;
	float tangent_angle = 0.0f;
	bool touching = false;
};

struct VehicleSlowDown {
	float limit = kCarNoSlowDown;
	bool stop = false;
};

float car_signed_angle(const Vec2 &p_from, const Vec2 &p_normal, const Vec2 &p_to);
void car_reverse_angle(float &r_angle);
float car_trace_length(float p_radius);
float car_space_radius(float p_radius);

void vehicle_space_with_obstacles(std::span<const VehicleObstacle> p_obstacles, uint32_t p_self, const Vec3 &p_origin,
		const Vec3 &p_direction, float &r_front, float &r_back, uint32_t p_ignore);
VehicleCollision vehicle_check_collisions(
		const CarSituation &p_situation, uint32_t &r_collided, int p_side, float p_speed_sign, bool p_tight);
VehicleSlowDown vehicle_check_slow_down(
		VehicleMoveMemory &r_memory, const CarSituation &p_situation, uint32_t p_change_vehicle);

CarControls car_control_towards_direction(
		const Vec2 &p_velocity, const Vec3 &p_rotational_speed, float p_speed, const CarCommand &p_command);
CarControls tank_control_towards_direction(const Vec2 &p_velocity, float p_speed, const CarCommand &p_command);
TankTurn tank_turn_towards_direction(float p_angle, bool p_forward, const Vec2 &p_velocity);
float tank_turn_to_angle(Vec2 p_forward, Vec2 p_right, Vec2 p_direction);
TankTurnTo tank_turn_to(const Vec2 &p_forward, const Vec2 &p_right, const Vec2 &p_direction, float p_turn_speed,
		const Vec2 &p_velocity, float p_forward_speed);
Vec2 tank_centre_of_facing_side(
		const Vec2 &p_origin, const Vec2 &p_minimum, const Vec2 &p_maximum, const Vec2 &p_facing);
float car_reset_throttle(float p_forward_speed);
bool car_reset_controls(PlanInput &r_input, bool p_move, bool p_look, bool p_trigger, float p_forward_speed);
bool tank_reset_controls(PlanInput &r_input, bool p_move, bool p_look, bool p_trigger, float p_forward_speed);
void tank_apply_turn(const TankTurn &p_turn, const AiObjectControlInfo &p_controls, PlanInput &r_input);
float car_turn_factor(float p_speed_magnitude, std::optional<float> p_largest_angle);
float car_approach_factor(float p_remaining, float p_smallest_radius);
float tank_turn_factor(float p_speed_magnitude, std::optional<float> p_largest_angle);
float tank_approach_factor(float p_remaining, float p_smallest_radius);

CarCommand car_action_status(VehicleMoveMemory &r_memory, const CarSituation &p_situation);

class CarAngleDiff {
public:
	float largest(
			double p_now, const Vec3 &p_position, const Vec2 &p_facing, float p_speed, std::span<const Vec3> p_points);

private:
	double last_test_ = -1.0e9;
	float largest_ = 0.0f;
};

class CarProgress {
public:
	void clear(double p_now);
	bool check(double p_now, const Vec3 &p_position, float p_throttle, float p_turn);
	bool left(const Vec3 &p_position) const;
	void commanded(int p_direction);
	void resume(double p_paused_seconds);
	uint32_t direction_turns() const { return direction_turns_; }

private:
	Vec3 anchor_{};
	double no_throttle_ = 0.0;
	double no_progress_ = 0.0;
	int direction_ = 0;
	uint32_t direction_turns_ = 0;
};

}
