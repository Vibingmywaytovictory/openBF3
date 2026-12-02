// SOURCE: OpenBF2 Code/BF2/AI/AIInterface/BFKnowledge/BFGame.h and AIDLL/AI/Main/AIEventCourier.cpp @c47317b (the game
// and squad calls the courier and the AI make)
#pragma once

#include "bf3/ai/knowledge/ai_object.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace bf3::ai {

class Bot;

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/BotManager.cpp @c47317b (256 player-to-bot entries).
inline constexpr int kMaxPlayerIds = 256;

// SOURCE: OpenBF2 Code/BF2/AI/AIInterface/BFKnowledge/BFGame.h @c47317b for isPlaying, getMaxNumberOfPlayers,
// getRecomendedViewDistance and enemySpottedByAI; the other calls are openBF3's.
class AiGame {
public:
	virtual ~AiGame() = default;
	virtual bool is_playing() const = 0;
	virtual int max_number_of_players() const = 0;
	virtual bool is_valid_player_id(int p_player_id) const = 0;
	virtual int player_side(int p_player_id) const = 0;
	virtual bool player_is_ai(int p_player_id) const = 0;
	virtual bool add_bot(int &r_player_id, int &r_side, std::string &r_name) = 0;
	virtual void terminate_player(int p_player_id) = 0;
	virtual void give_damage(AiObject *p_target, int p_from_player_id, int p_side, float p_damage) = 0;
	virtual float recommended_view_distance() const = 0;
	virtual void respawn_bot(int p_player_id) = 0;
	virtual void set_bot_name_unused(const std::string &p_name) = 0;
	virtual AiObject *player_vehicle(int p_player_id) const = 0;
	virtual AiObject *player_default_vehicle(int p_player_id) const = 0;
	virtual void occupied_objects(std::vector<std::pair<int, AiObject *>> &r_out) const = 0;
	virtual uint32_t force_information(AiObject &r_object, int p_side, bool p_known) = 0;
	virtual bool player_camera(int p_player_id, Transform &r_camera) const = 0;
	virtual void enemy_spotted_by_ai(int p_spotter, const AiObject &p_spotted) = 0;
	virtual int player_score(int p_player_id) const = 0;
	virtual void set_player_side(int p_player_id, int p_side) = 0;
};

class StrategicAi {
public:
	virtual ~StrategicAi() = default;
	virtual void add_bot(Bot *p_bot) = 0;
	virtual void remove_bot(Bot *p_bot) = 0;
	virtual void update(double p_budget) = 0;
	virtual void set_bot_has_changed_equipment(int p_bot_id) = 0;
	virtual bool player_requests_artillery(int p_player_id, const Vec3 &p_position) = 0;
	virtual bool player_requests_uav(int p_player_id, const Vec3 &p_position) = 0;
	virtual bool player_requests_supply(int p_player_id, const Vec3 &p_position) = 0;
	virtual bool player_requests_vehicle_drop(int p_player_id, const Vec3 &p_position) = 0;
	virtual void set_player_is_commander(bool p_commander) = 0;
};

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AIEventCourier.cpp @c47317b (event_receivedRepairSquadOrder's type 3).
inline constexpr int kSquadReceivedRepairOrder = 3;

class SquadUpdater {
public:
	virtual ~SquadUpdater() = default;
	virtual void update(sim::Tick p_tick) = 0;
	virtual void new_squad_leader(int p_side, int p_squad) = 0;
	virtual void player_joins_squad(int p_player_id, int p_squad, int p_side) = 0;
	virtual bool remove_squad_member(int p_player_id, int p_side) = 0;
	virtual void set_squad_received_order(int, int) {}
	virtual void incoming_artillery(int, const Vec2 &) {}
	virtual void squad_member_killed(int, int) {}
	virtual void repeat_order(int, int) {}
};

class LevelListener {
public:
	virtual ~LevelListener() = default;
	virtual void post_load_init_areas() = 0;
};

class PathfindingService {
public:
	virtual ~PathfindingService() = default;
	virtual void update_pathfinding(double p_budget) = 0;
};

}
