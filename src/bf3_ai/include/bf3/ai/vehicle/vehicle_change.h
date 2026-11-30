// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBChange.h and AIBotBehaviourPattern/BBPChange.h @c47317b
#pragma once

#include "bf3/ai/knowledge/ai_object.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace bf3::ai {

inline constexpr size_t kMaxChangeSeats = 8;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/ @c47317b, the 6 below: AIKnowledge/BFInformationEnvironment.cpp (75 m),
// Main/AIMain.cpp (-1000 s), AIBotBehaviour/VehicleUrgencyCalculator.cpp (15 s, 8 m) and BBChange.cpp (0.01, 10000).
inline constexpr float kHardwareRadius = 75.0f;
inline constexpr double kPossessionWindowSeconds = 15.0;
inline constexpr double kNeverPossessedSeconds = -1000.0;
inline constexpr float kUpsideDownUp = 0.01f;
inline constexpr float kChangeMaxAltitude = 8.0f;
inline constexpr float kGetOutUrgency = 10000.0f;
inline constexpr size_t kChangeStrengthCount = 6;
inline constexpr int kChangeInfantryStrength = 0;
inline constexpr int kChangeLightArmourStrength = 1;
// INFERRED: a unit's basic strength is its full health over a soldier's, so a soldier's is 1; BF3 data has no basicTemp.
// Settle: a BF3 field that ranks unit worth.
inline constexpr float kSoldierBasicStrength = 1.0f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b (updateBotVehicle: a bot's new equipment's strength
// rises by 4/3, its old one's drops by 3/4, so the unit it is in rates 4/3 of its basic).
inline constexpr float kCurrentEquipmentStrength = 1.3333334f;

using ChangeStrengths = std::array<float, kChangeStrengthCount>;

enum class ChangeUnitKind : uint8_t { Soldier, Ground, Air, Naval };

struct ChangeSeat {
	int occupant = -1;
	bool occupant_bot = false;
	bool same_order = true;
	int booked_by = -1;
	double possessed_s = kNeverPossessedSeconds;
	ChangeStrengths strengths{};
	float basic = 0.0f;
	bool armed = false;
	bool exposed = false;
	float min_range = 0.0f;
	float max_range = 0.0f;
	float aim_yaw_deg = 0.0f;
	// STAND-IN: a seat the host gives no turret limits turns all the way round and pitches -90 to 90 degrees. Settle: the
	// seat's turret limits from its BF3 data.
	float yaw_min_deg = -180.0f;
	float yaw_max_deg = 180.0f;
	float pitch_min_deg = -90.0f;
	float pitch_max_deg = 90.0f;

	bool operator==(const ChangeSeat &) const = default;
};

struct ChangeSensed {
	Vec3 position{};
	int strength_type = kChangeInfantryStrength;
	ChangeStrengths strengths{};
	bool sided = false;

	bool operator==(const ChangeSensed &) const = default;
};

struct ChangeVehicle {
	ChangeUnitKind kind = ChangeUnitKind::Ground;
	int side = 0;
	Vec3 position{};
	float up = 1.0f;
	float radius = 0.0f;
	float max_speed = 0.0f;
	float health = 1.0f;
	bool decaying = false;
	float altitude = 0.0f;
	bool on_nav = true;
	bool allowed_by_bots = true;
	float nav_gap = 0.0f;
	int strength_type = kChangeLightArmourStrength;
	Vec3 right{ 1.0f, 0.0f, 0.0f };
	Vec3 hull_up{ 0.0f, 1.0f, 0.0f };
	Vec3 forward{ 0.0f, 0.0f, 1.0f };
	uint8_t seats = 0;
	std::array<ChangeSeat, kMaxChangeSeats> seat{};
	int nav_map = 0;

	bool operator==(const ChangeVehicle &) const = default;
};

struct ChangeArea {
	bool takeable = false;
	bool control_point = false;
	std::array<Vec3, 2> order_positions{};
	Vec3 control_point_position{};
	float control_point_radius = 1.0f;
};

struct ChangeBot {
	int player_id = -1;
	int side = 0;
	Vec3 position{};
	float radius = 0.0f;
	float max_speed = 0.0f;
	float health = 1.0f;
	double now_s = 0.0;
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/BotManager.cpp @c47317b (the vehicle bail value 0.3).
	float bail_value = 0.3f;
	bool stuck = false;
	bool close_to_non_owned_target = false;
	bool idle_taking_flag = false;
	int vehicle = -1;
	uint8_t seat = 0;
	ChangeStrengths strengths{};
	float basic = 0.0f;
	ChangeStrengths enemy_strengths{};
	ChangeStrengths enemy_types{};
	std::span<const ChangeSensed> sensed;
	std::span<const ChangeSensed> known;
	std::span<const Vec3> neighbour_offsets;
	std::optional<ChangeArea> area;
	std::optional<Vec3> squad_position;
	bool side_owns_control_points = false;
};

struct ChangeTarget {
	int vehicle = -1;
	uint8_t seat = 0;

	bool soldier() const { return vehicle < 0; }
	bool operator==(const ChangeTarget &) const = default;
};

struct ChangeChoice {
	ChangeTarget target;
	bool change = false;
	bool same_vehicle = false;
	bool get_out = false;
	ChangeTarget best_target;
	float best = 0.0f;
	float current = 0.0f;
	float get_out_urgency = 0.0f;
	// WHY: the urgency comes back before the behaviour weight, which BotMain applies when it merges.
	float urgency = 0.0f;
};

float change_unit_urgency(
		const ChangeBot &p_bot, std::span<const ChangeVehicle> p_vehicles, ChangeTarget p_unit, bool p_other);

bool change_camera_valid(const ChangeVehicle &p_vehicle, uint8_t p_seat, const Vec3 &p_direction);

float change_driver_modifier(const ChangeVehicle &p_vehicle, bool p_current, double p_now_s);

bool close_and_should_avoid_vehicles(const ChangeBot &p_bot, std::span<const ChangeVehicle> p_vehicles, int p_vehicle);

ChangeChoice choose_change(const ChangeBot &p_bot, std::span<const ChangeVehicle> p_vehicles);

enum class ChangeStep : uint8_t { None, Approach, Enter, SelectSeat, GetOut, Hold };

struct ChangeOrder {
	ChangeStep step = ChangeStep::None;
	Vec3 goal{};
	uint8_t seat = 0;
};

ChangeOrder change_plan_step(
		const ChangeBot &p_bot, std::span<const ChangeVehicle> p_vehicles, const ChangeTarget &p_target);

}
