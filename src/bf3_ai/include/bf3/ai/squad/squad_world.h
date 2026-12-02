// SOURCE: OpenBF2 Code/BF2/AI/AIInterface/BFKnowledge/AIPlayer.h, BFSquad.h and BFGame.h @c47317b (cut to the calls used)
#pragma once

#include "bf3/ai/knowledge/ai_object.h"

#include <cmath>
#include <cstdint>
#include <list>
#include <string_view>
#include <utility>
#include <vector>

namespace bf3::ai {

struct AiSettings;
class AIRandom;
class CommunicationAgent;
class Information;
class InformationManager;
class SquadArtillery;
class SquadCommanderMessages;
class SquadMember;
class WaypointAreas;
class WaypointList;

using SquadOrderGoals = std::list<std::pair<Vec3, int>>;

inline float distance_sq(const Vec3 &p_a, const Vec3 &p_b) {
	const float dx = p_a.x - p_b.x;
	const float dy = p_a.y - p_b.y;
	const float dz = p_a.z - p_b.z;
	return dx * dx + dy * dy + dz * dz;
}
inline float distance(const Vec3 &p_a, const Vec3 &p_b) {
	return std::sqrt(distance_sq(p_a, p_b));
}

class SquadPlayer {
public:
	virtual ~SquadPlayer() = default;
	virtual int id() const = 0;
	virtual bool is_ai() const = 0;
	virtual bool is_alive() const = 0;
	virtual bool is_man_down() const = 0;
	virtual int side() const = 0;
	virtual int spawn_group() const = 0;
	virtual int spawn_kit() const = 0;
	virtual AiObject *soldier() const = 0;
	virtual AiObject *current_vehicle() const = 0;
	virtual float seated_vehicle_radius() const { return 0.0f; }
	virtual int vehicle_number() const { return 0; }
};

enum class SquadGoalKind : uint8_t { None, Slot, SquadTarget };

struct SquadGoal {
	SquadGoalKind kind = SquadGoalKind::None;
	Vec3 position{};
	float max_speed = 0.0f;
	bool wait_for_members = false;
	bool avoiding_artillery = false;
};

class SquadBot {
public:
	virtual ~SquadBot() = default;
	virtual void set_squad_member(SquadMember *p_member) = 0;
	virtual bool join_squad(int p_squad) = 0;
	virtual void set_squad_goal(const SquadGoal &p_goal) = 0;
	virtual void set_waypoints(WaypointList *) {}
	virtual WaypointList *waypoints() const { return nullptr; }
	virtual CommunicationAgent *communication() const { return nullptr; }
	virtual uint32_t current_equipment() const { return kNoHandle; }
	virtual bool is_firing() const { return false; }
	virtual bool is_idle() const { return false; }
	virtual uint32_t squad_firing_target() const { return kNoHandle; }
	virtual void set_allow_fire(bool) {}
	virtual void set_input(int, float) {}
	virtual void seen_object(uint32_t, const Vec3 &, uint32_t, Information &) {}
};

class SquadService {
public:
	virtual ~SquadService() = default;
	virtual bool join_squad(int p_squad, const SquadPlayer &p_player) = 0;
	virtual bool exit_squad(int p_squad, const SquadPlayer &p_player) = 0;
	virtual bool is_squad_leader(int p_squad, const SquadPlayer &p_player) const = 0;
	virtual void request_new_commander_order(int p_squad, const SquadPlayer &p_player) = 0;
	virtual bool squad_order_position(int, int, Vec3 &) const { return false; }
	// WHY: BF3 answers no squad or commander order (notes R13-SO-b A), so a host leaves the accepts and declines empty,
	// and the issue below is the leader's order on a flag (notes R13-SO-a B).
	virtual void accept_squad_order(int, const SquadPlayer &) {}
	virtual void decline_squad_order(int, const SquadPlayer &) {}
	virtual void issue_squad_order(int, int, int, const Vec3 &) {}
	virtual void accept_commander_order(int, int, const SquadPlayer &) {}
	virtual void decline_commander_order(int, int, const SquadPlayer &) {}
	// WHY: BF3 multiplayer has no commander to voice an order, so a host leaves the commander's message empty.
	virtual void send_commander_message(int, int, int) {}
};

struct SquadOrderRequest {
	int side = 0;
	int from_area = -1;
	Vec3 goal{};
	Vec3 position{};
	int map = 0;
	float diameter = 0.0f;
};

class SquadArea {
public:
	virtual ~SquadArea() = default;
	virtual int index() const = 0;
	virtual int status(int p_side) const = 0;
	virtual bool is_takeable() const = 0;
	virtual bool control_point(Vec3 &r_position, float &r_radius) const = 0;
	virtual Vec2 position(int) const { return {}; }
	virtual bool is_control_point() const { return false; }
	virtual Vec3 order_position(int) const { return {}; }
	virtual float size(int) const { return 0.0f; }
	virtual bool inside(const Vec3 &) const { return false; }
	virtual float height() const { return 0.0f; }
	virtual bool order_goals(const SquadOrderRequest &, AIRandom &, SquadOrderGoals &, float &) const { return false; }
	// WHY: BF2's flanking pairs come from its strategic-area scripts; BF3 levels carry none, so an area answers none.
	virtual bool closest_flanking_positions(const Vec3 &, Vec3 &, Vec3 &) const { return false; }
};

class SquadStrategy {
public:
	virtual ~SquadStrategy() = default;
	virtual bool is_player_commander(int p_side) const = 0;
	virtual bool own_all_takeable_control_points(int p_side) const = 0;
	virtual bool have_any_owned_and_takeable_control_points(int p_side) const = 0;
	virtual int bot_current_area(int, int) const { return -1; }
	virtual const SquadArea *closest_area(const Vec3 &, int) const { return nullptr; }
};

class SquadWorld {
public:
	virtual ~SquadWorld() = default;
	virtual int max_number_of_squads() const = 0;
	virtual int max_number_of_squad_members() const = 0;
	virtual sim::Tick game_tick() const = 0;
	virtual SquadPlayer *player(int p_player_id) const = 0;
	virtual std::vector<SquadPlayer *> all_players() const = 0;
	virtual SquadBot *bot_from_player_id(int p_player_id) const = 0;
	virtual bool is_valid_position(const Vec3 &p_position) const = 0;
	virtual bool is_valid_position_on(const Vec3 &p_position, int p_map) const {
		return p_map == 0 && is_valid_position(p_position);
	}
	virtual float terrain_altitude(float, float) const { return 0.0f; }
	// WHY: only the dynamic flank asks these two, and nothing calls it in a match, so a host may leave them
	// unanswered.
	virtual bool collide_line_with_world(const Vec3 &, const Vec3 &, const std::vector<AiObject *> &) const {
		return false;
	}
	virtual int navigation_material(const Vec3 &, int) const { return -1; }
	// WHY: addSquadMember reads the server's game mode name; a host without one splits as any mode but gpm_coop.
	virtual std::string_view game_mode() const { return {}; }
};

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadFormation.cpp @c47317b (setLineFormation's spacing 1.0).
// INFERRED: 0.5 m/s is BF2's 0.25 squared-speed test on the anchor. Settle: compare with BF2's 3-D speed test.
// STAND-IN: the 10 s member wait is hand-picked. Settle: BF2's arrival-based member wait.
// WHY: openBF3's own trailing mode is off by default, as the pin has none.
struct FormationTuning {
	float line_spacing_m = 1.0f;
	float moving_speed_mps = 0.5f;
	bool trail_while_moving = false;
	float max_wait_s = 10.0f;
};

struct SquadPatrolCounts {
	uint64_t spots = 0;
	uint64_t redraws = 0;
	uint64_t routed = 0;
	uint64_t windows = 0;
	uint64_t window_orders = 0;
	uint64_t window_spots = 0;
	uint64_t window_drops = 0;
	uint64_t outside_spots = 0;
	uint64_t slot_paths = 0;
	uint64_t alternate_fire = 0;
	uint64_t static_flank = 0;
	uint64_t fire_holds = 0;
	uint64_t flank_draws = 0;
	uint64_t flanks = 0;
	uint64_t target_shots_seen = 0;
};

struct SquadServices {
	SquadWorld *world = nullptr;
	SquadService *squads = nullptr;
	const SquadStrategy *strategy = nullptr;
	const InformationManager *information = nullptr;
	AIRandom *random = nullptr;
	const WaypointAreas *waypoint_areas = nullptr;
	SquadPatrolCounts *patrol = nullptr;
	SquadArtillery *artillery = nullptr;
	SquadCommanderMessages *commander_messages = nullptr;
	const AiSettings *settings = nullptr;
	FormationTuning formation;
};

}
