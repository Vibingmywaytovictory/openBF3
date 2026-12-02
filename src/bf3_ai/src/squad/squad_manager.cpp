// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b
#include "bf3/ai/squad/squad_manager.h"

#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/main/ai_random.h"

namespace bf3::ai {

SquadManager::SquadManager(const SquadServices &p_services) : services_(p_services) {
	services_.artillery = &artillery_;
	const int squads = services_.world != nullptr ? services_.world->max_number_of_squads() : 1;
	for (int index = 0; index + 1 < squads; ++index) {
		coordinators_[0].push_back(std::make_unique<SquadCoordinator>(services_, 0, index));
		coordinators_[1].push_back(std::make_unique<SquadCoordinator>(services_, 1, index));
	}
}

// STAND-IN: the pin's updateCommanderMessages is left out. Settle: follow SquadManager::update @c47317b once
// commander messages are ported.
void SquadManager::update(sim::Tick p_tick) {
	update_artillery_status(p_tick);
	side_cursor_ = side_cursor_ == 0;
	if (coordinators_[0].empty()) {
		return;
	}
	coordinators_[size_t(side_cursor_)][squad_cursor_]->update(p_tick);
	if (side_cursor_ == 1) {
		if (squad_cursor_ + 1 < coordinators_[0].size()) {
			++squad_cursor_;
		} else {
			squad_cursor_ = 0;
			update_human_players(p_tick);
		}
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (reset: both sides unassigned, the player
// positions cleared, both strikes off, the update cursors back to their start, then every coordinator resets).
void SquadManager::reset(sim::Tick p_tick) {
	for (const std::vector<std::unique_ptr<SquadCoordinator>> &coordinators : coordinators_) {
		for (const std::unique_ptr<SquadCoordinator> &coordinator : coordinators) {
			coordinator->un_assign_squad();
		}
	}
	clear_player_valid_positions();
	artillery_.clear_incoming();
	squad_cursor_ = 0;
	side_cursor_ = 1;
	for (const std::vector<std::unique_ptr<SquadCoordinator>> &coordinators : coordinators_) {
		for (const std::unique_ptr<SquadCoordinator> &coordinator : coordinators) {
			coordinator->reset(p_tick);
		}
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (removeAllSquads: both sides' squads emptied,
// then every active bot added again, given as player id and side).
void SquadManager::remove_all_squads(const std::vector<std::pair<int, int>> &p_bots) {
	for (const std::vector<std::unique_ptr<SquadCoordinator>> &coordinators : coordinators_) {
		for (const std::unique_ptr<SquadCoordinator> &coordinator : coordinators) {
			coordinator->remove_all();
		}
	}
	for (const auto &[player_id, side] : p_bots) {
		add_squad_member(player_id, side);
	}
}

void SquadManager::update_artillery_status(sim::Tick p_tick) {
	for (int side = 1; side <= 2; ++side) {
		if (!artillery_.expire(side, p_tick)) {
			continue;
		}
		for (const std::vector<std::unique_ptr<SquadCoordinator>> &coordinators : coordinators_) {
			for (const std::unique_ptr<SquadCoordinator> &coordinator : coordinators) {
				coordinator->update_squad_paths();
			}
		}
	}
}

// WHY: the pin's courier reads the terrain under the strike before the call; here the manager holds the world.
void SquadManager::incoming_artillery(int p_side, const Vec2 &p_position) {
	if (p_side < 1 || p_side > 2) {
		return;
	}
	const float height =
			services_.world != nullptr ? services_.world->terrain_altitude(p_position.x, p_position.y) : 0.0f;
	artillery_.incoming(Vec3{ p_position.x, height, p_position.y }, p_side);
}

// INFERRED: the strike's warning delay in game seconds becomes the nearest 60 Hz tick, where the pin keeps x87
// seconds. Settle: compare a strike's warning time with BF2's game clock.
void SquadArtillery::incoming(const Vec3 &p_position, int p_side) {
	Side &own = sides_[size_t(p_side - 1)];
	Side &other = sides_[size_t(2 - p_side)];
	const double half = 0.5 * kArtilleryStrikeSeconds;
	own.incoming = true;
	own.start = services_.world != nullptr ? services_.world->game_tick() : 0;
	own.position = p_position;
	// STAND-IN: without the AI's random the delay is its lower bound. Settle: SquadServices always carries AIRandom.
	const uint32_t r = services_.random != nullptr ? services_.random->next() : 0u;
	own.valid_flee = {};
	const double delay = half + (double(r) * double(2.3283064e-10f)) * half;
	own.delay = sim::Tick(delay * double(sim::kSimHz) + 0.5);
	other.valid_flee = {};
}

bool SquadArtillery::is_in_danger_zone(
		const Vec3 &p_position, int p_side, sim::Tick &r_since, int &r_artillery_side) const {
	const Side &own = sides_[size_t(p_side - 1)];
	const Side &other = sides_[size_t(2 - p_side)];
	const sim::Tick now = services_.world != nullptr ? services_.world->game_tick() : 0;
	const float safe = kArtillerySafeDistance * kArtillerySafeDistance;
	r_since = 0;
	r_artillery_side = 0;
	if (own.incoming && distance_sq(own.position, p_position) < safe) {
		r_since = now - own.start;
		r_artillery_side = p_side;
		return true;
	}
	if (other.incoming && distance_sq(other.position, p_position) < safe && other.start + other.delay < now) {
		r_since = now - other.start;
		r_artillery_side = 3 - p_side;
		return true;
	}
	return false;
}

bool SquadArtillery::expire(int p_side, sim::Tick p_tick) {
	Side &side = sides_[size_t(p_side - 1)];
	if (!side.incoming || p_tick <= side.start + sim::seconds_to_ticks(float(kArtilleryStrikeSeconds))) {
		return false;
	}
	side.incoming = false;
	return true;
}

int SquadArtillery::flee_slot(const SquadMember &p_member) const {
	const AiObject *const vehicle = p_member.player().current_vehicle();
	const InformationManager *const information = services_.information;
	if (vehicle == nullptr || information == nullptr) {
		return -1;
	}
	const uint32_t handle = vehicle->information(p_member.side() + 1);
	const Information *const info = (handle & kHandleIndexMask) != 0 ? information->information(handle) : nullptr;
	if (info == nullptr || info->unit() == nullptr) {
		return -1;
	}
	return info->is_of_type(InformationType::Soldier) ? 0 : 1;
}

bool SquadArtillery::have_valid_flee_position(const SquadMember &p_member, Vec3 &r_position) const {
	const int slot = flee_slot(p_member);
	const Side &side = sides_[size_t(p_member.side())];
	if (slot < 0 || !side.valid_flee[size_t(slot)]) {
		return false;
	}
	r_position = side.flee[size_t(slot)];
	return true;
}

void SquadArtillery::set_valid_flee_position(const SquadMember &p_member, const Vec3 &p_position) {
	const int slot = flee_slot(p_member);
	if (slot < 0) {
		return;
	}
	Side &side = sides_[size_t(p_member.side())];
	side.valid_flee[size_t(slot)] = true;
	side.flee[size_t(slot)] = p_position;
}

void SquadManager::set_player_on_valid_position(const SquadPlayer &p_player, bool p_valid, sim::Tick p_tick) {
	const int id = p_player.id();
	auto found = player_valid_positions_.find(id);
	if (p_valid) {
		if (found != player_valid_positions_.end()) {
			player_valid_positions_.erase(found);
		}
	} else if (found == player_valid_positions_.end()) {
		player_valid_positions_.emplace(id, p_tick);
	}
}

void SquadManager::update_human_players(sim::Tick p_tick) {
	if (services_.world == nullptr) {
		return;
	}
	for (const SquadPlayer *const player : services_.world->all_players()) {
		if (player == nullptr || player->is_ai()) {
			continue;
		}
		bool valid = true;
		const AiObject *const vehicle = player->current_vehicle();
		if (player->is_alive() && !player->is_man_down() && vehicle != nullptr) {
			// STAND-IN: one navmesh test for every object; the pin asks pathfinding by vehicle number and equipment type, and
			// only for an object with mobile information. Settle: follow updateHumanPlayers once vehicles have nav classes.
			valid = services_.world->is_valid_position(vehicle->position());
		}
		set_player_on_valid_position(*player, valid, p_tick);
	}
	for (auto it = player_valid_positions_.begin(); it != player_valid_positions_.end();) {
		const SquadPlayer *const player = services_.world->player(it->first);
		if (player == nullptr || player->is_ai() || !player->is_alive() || player->is_man_down()) {
			it = player_valid_positions_.erase(it);
		} else {
			++it;
		}
	}
}

void SquadManager::join(SquadCoordinator &r_squad, SquadPlayer &r_player) {
	r_squad.add_squad_member(r_player);
	SquadBot *const bot = services_.world->bot_from_player_id(r_player.id());
	if (bot != nullptr) {
		bot->join_squad(r_squad.squad_id() + 1);
	} else if (services_.squads != nullptr) {
		services_.squads->join_squad(r_squad.squad_id() + 1, r_player);
	}
	r_squad.update_squad_leader();
}

// STAND-IN: the pin's split at 3 members, without its gpm_coop split at the squad size - 1 and with exitSquad sent
// before the member leaves its coordinator. Settle: follow SquadManager::addSquadMember @c47317b.
void SquadManager::add_squad_member(int p_player_id, int p_side) {
	if (services_.world == nullptr || p_side < 1 || p_side > 2) {
		return;
	}
	SquadPlayer *const player = services_.world->player(p_player_id);
	std::vector<std::unique_ptr<SquadCoordinator>> &coordinators = coordinators_[size_t(p_side - 1)];
	if (player == nullptr || coordinators.empty()) {
		return;
	}
	const int maximum = services_.world->max_number_of_squad_members();
	int best = maximum;
	SquadCoordinator *selected = nullptr;
	for (const std::unique_ptr<SquadCoordinator> &coordinator : coordinators) {
		const int members = coordinator->number_of_squad_members();
		if (members <= best && members > 0) {
			best = members;
			selected = coordinator.get();
		}
	}
	if (selected == nullptr) {
		selected = coordinators[0].get();
	}
	const size_t next = size_t(selected->squad_id()) + 1;
	if (next < coordinators.size() && coordinators[next]->number_of_squad_members() == 0) {
		best = selected->number_of_squad_members();
		if (best >= kSquadSplitSize) {
			SquadPlayer &moved = selected->squad_member(best - 1)->player();
			if (services_.squads != nullptr) {
				services_.squads->exit_squad(selected->squad_id() + 1, moved);
			}
			selected->remove_squad_member(moved.id());
			join(*coordinators[next], moved);
		}
	}
	join(*selected, *player);
}

// INFERRED: exitSquad goes before the coordinator's removal (the pin sends it after) so the leader handover reads the
// game's roster without the player. Settle: follow removeSquadMember @c47317b if the order matters to the game.
bool SquadManager::remove_squad_member(int p_player_id, int p_side) {
	SquadCoordinator *const squad = squad_from_player(p_player_id, p_side);
	if (squad == nullptr) {
		return false;
	}
	SquadPlayer *const player = services_.world != nullptr ? services_.world->player(p_player_id) : nullptr;
	if (player != nullptr && services_.squads != nullptr) {
		services_.squads->exit_squad(squad->squad_id() + 1, *player);
	}
	return squad->remove_squad_member(p_player_id);
}

void SquadManager::new_squad_leader(int p_side, int p_squad) {
	if (p_side < 1 || p_side > 2 || p_squad < 1 || p_squad > coordinator_count(p_side)) {
		return;
	}
	coordinator(p_side, p_squad).update_squad_leader();
}

SquadMember *SquadManager::squad_member(int p_player_id, int p_side) const {
	if (p_side < 1 || p_side > 2) {
		return nullptr;
	}
	for (const std::unique_ptr<SquadCoordinator> &coordinator : coordinators_[size_t(p_side - 1)]) {
		int index = 0;
		if (SquadMember *const member = coordinator->squad_member(p_player_id, index)) {
			return member;
		}
	}
	return nullptr;
}

SquadCoordinator *SquadManager::squad_from_player(int p_player_id, int p_side) const {
	if (p_side < 1 || p_side > 2) {
		return nullptr;
	}
	for (const std::unique_ptr<SquadCoordinator> &coordinator : coordinators_[size_t(p_side - 1)]) {
		int index = 0;
		if (coordinator->squad_member(p_player_id, index) != nullptr) {
			return coordinator.get();
		}
	}
	return nullptr;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (setSquadReceivedOrder's squad-leader arm: side
// 1 searched first, getSquadOrder's position, type 3 a repair request).
void SquadManager::set_squad_received_order(int p_type, int p_player_id) {
	int side = 1;
	SquadCoordinator *squad = squad_from_player(p_player_id, side);
	if (squad == nullptr) {
		side = 2;
		squad = squad_from_player(p_player_id, side);
	}
	if (squad == nullptr) {
		return;
	}
	Vec3 position{};
	if (services_.squads != nullptr) {
		services_.squads->squad_order_position(side, squad->squad_id() + 1, position);
	}
	if (p_type == kSquadReceivedRepairOrder) {
		squad->request_repair(position, services_.world != nullptr ? services_.world->game_tick() : 0);
	} else {
		squad->request_squad_leader_mission(position);
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/Main/AIEventCourier.cpp @c47317b (eventPlayerKilled: the side's squad member).
void SquadManager::squad_member_killed(int p_player_id, int p_side) {
	if (SquadMember *const member = squad_member(p_player_id, p_side)) {
		member->squad_member_killed();
	}
}

void SquadManager::player_joins_squad(int p_player_id, int p_squad, int p_side) {
	if (p_squad == 0 || p_side < 1 || p_side > 2 || p_squad > coordinator_count(p_side) ||
			squad_member(p_player_id, p_side) != nullptr || services_.world == nullptr) {
		return;
	}
	SquadPlayer *const player = services_.world->player(p_player_id);
	if (player == nullptr) {
		return;
	}
	SquadCoordinator &squad = coordinator(p_side, p_squad);
	squad.add_squad_member(*player);
	squad.update_squad_leader();
}

int SquadManager::squad_strengths(int p_side, int p_area_index, int p_type) const {
	int total = 0;
	for (const std::unique_ptr<SquadCoordinator> &coordinator : coordinators_[size_t(p_side - 1)]) {
		if (coordinator->mission_status() == SquadMissionStatus::Accepted &&
				coordinator->is_squad_assigned_to_area(p_area_index)) {
			total += coordinator->strategic_strength(p_type);
		}
	}
	return total;
}

}
