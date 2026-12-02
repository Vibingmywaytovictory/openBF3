// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.h and SquadManager.cpp @c47317b (the split at 3 members)
#pragma once

#include "bf3/ai/main/ai_game.h"
#include "bf3/ai/squad/squad_coordinator.h"

#include <array>
#include <list>
#include <map>
#include <memory>
#include <string_view>
#include <vector>

namespace bf3::ai {

class Information;

inline constexpr int kSquadSplitSize = 3;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (addSquadMember: GSGameMode gpm_coop splits a
// squad one short of the maximum).
inline constexpr std::string_view kCoopGameMode = "gpm_coop";
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (the artillery safe distance 40 m and the 25 s
// strike, whose warning the other side hears after a random delay in [12.5 s, 25 s)).
inline constexpr float kArtillerySafeDistance = 40.0f;
inline constexpr double kArtilleryStrikeSeconds = 25.0;

class SquadArtillery {
public:
	explicit SquadArtillery(const SquadServices &p_services) : services_(p_services) {}

	void incoming(const Vec3 &p_position, int p_side);
	bool is_in_danger_zone(const Vec3 &p_position, int p_side, sim::Tick &r_since, int &r_artillery_side) const;
	bool expire(int p_side, sim::Tick p_tick);
	bool is_incoming(int p_side) const { return sides_[size_t(p_side - 1)].incoming; }
	void clear_incoming() {
		sides_[0].incoming = false;
		sides_[1].incoming = false;
	}
	const Vec3 &target_position(int p_side) const { return sides_[size_t(p_side - 1)].position; }
	float safe_distance() const { return kArtillerySafeDistance; }
	bool have_valid_flee_position(const SquadMember &p_member, Vec3 &r_position) const;
	void set_valid_flee_position(const SquadMember &p_member, const Vec3 &p_position);

private:
	struct Side {
		bool incoming = false;
		sim::Tick start = 0;
		Vec3 position{};
		sim::Tick delay = 0;
		std::array<bool, 2> valid_flee{};
		std::array<Vec3, 2> flee{};
	};
	int flee_slot(const SquadMember &p_member) const;

	const SquadServices &services_;
	std::array<Side, 2> sides_{};
};

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (a commander message 3 s after an accepted
// order, 2 s after a repeated one; one queued per side and squad).
inline constexpr float kCommanderMessageSeconds = 3.0f;
inline constexpr float kRepeatedOrderMessageSeconds = 2.0f;

class SquadCommanderMessages {
public:
	struct Message {
		sim::Tick due = 0;
		int type = 0;
		int side_index = 0;
		int squad_index = 0;
	};

	void enqueue(int p_side_index, int p_squad_index, int p_type, sim::Tick p_delay, sim::Tick p_now);
	void update(sim::Tick p_now, const SquadStrategy *p_strategy, SquadService *p_service);
	void clear() { messages_.clear(); }
	const std::list<Message> &messages() const { return messages_; }

private:
	std::list<Message> messages_;
};

class SquadManager final : public SquadUpdater {
public:
	explicit SquadManager(const SquadServices &p_services);
	SquadManager(const SquadManager &) = delete;
	SquadManager &operator=(const SquadManager &) = delete;

	void update(sim::Tick p_tick) override;
	void new_squad_leader(int p_side, int p_squad) override;
	void player_joins_squad(int p_player_id, int p_squad, int p_side) override;

	void set_squad_received_order(int p_type, int p_player_id) override;
	void incoming_artillery(int p_side, const Vec2 &p_position) override;
	void squad_member_killed(int p_player_id, int p_side) override;
	void update_artillery_status(sim::Tick p_tick);
	SquadArtillery &artillery() { return artillery_; }
	void update_human_players(sim::Tick p_tick);
	void set_player_on_valid_position(const SquadPlayer &p_player, bool p_valid, sim::Tick p_tick);
	void add_squad_member(int p_player_id, int p_side);
	bool remove_squad_member(int p_player_id, int p_side) override;
	SquadMember *squad_member(int p_player_id, int p_side) const;
	SquadCoordinator *squad_from_player(int p_player_id, int p_side) const;
	void shots_fired(int p_player_id, int p_side, const Vec3 &p_direction);
	void shots_fired(int p_player_id, int p_side, uint32_t p_target);
	bool is_in_same_squad(int p_first_player_id, int p_second_player_id, int p_side) const;
	bool is_in_any_squad(int p_player_id, int p_side) const;
	SquadMember *squad_leader_closest_to(const Vec3 &p_position) const;
	int squad_strengths(int p_side, int p_area_index, int p_type) const;
	void clear_player_valid_positions() { player_valid_positions_.clear(); }
	void reset(sim::Tick p_tick);
	void repeat_order(int p_side, int p_squad) override;
	SquadCommanderMessages &commander_messages() { return commander_messages_; }
	SquadMember *squad_member_of_object(uint32_t p_handle, int p_side) const;
	SquadCoordinator *squad_of_object(uint32_t p_handle, int p_side) const;
	bool is_any_squad_member_responding_to_request(uint32_t p_handle, int p_action, int p_side) const;
	float request_response_modifier(SquadMember &r_member, uint32_t p_handle, int p_action, int p_side) const;
	void remove_all_squads(const std::vector<std::pair<int, int>> &p_bots);

	int coordinator_count(int p_side) const { return int(coordinators_[size_t(p_side - 1)].size()); }
	SquadCoordinator &coordinator(int p_side, int p_squad) const {
		return *coordinators_[size_t(p_side - 1)][size_t(p_squad - 1)];
	}
	const std::map<int, sim::Tick> &player_valid_positions() const { return player_valid_positions_; }

private:
	void join(SquadCoordinator &r_squad, SquadPlayer &r_player);
	float squad_response_modifier(
			const SquadCoordinator &p_squad, SquadMember &r_member, uint32_t p_handle, int p_action) const;
	const Information *information(uint32_t p_handle) const;

	SquadServices services_;
	SquadArtillery artillery_{ services_ };
	SquadCommanderMessages commander_messages_;
	std::array<std::vector<std::unique_ptr<SquadCoordinator>>, 2> coordinators_;
	size_t squad_cursor_ = 0;
	int side_cursor_ = 1;
	std::map<int, sim::Tick> player_valid_positions_;
};

}
