// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b
#include "bf3/ai/squad/squad_manager.h"

#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/ai/main/ai_random.h"
#include "bf3/ai/strategic/bot_spawner.h"
#include "bf3/core/util/text.h"

#include <limits>

namespace bf3::ai {

SquadManager::SquadManager(const SquadServices &p_services) : services_(p_services) {
	services_.artillery = &artillery_;
	services_.commander_messages = &commander_messages_;
	const int squads = services_.world != nullptr ? services_.world->max_number_of_squads() : 1;
	for (int index = 0; index + 1 < squads; ++index) {
		coordinators_[0].push_back(std::make_unique<SquadCoordinator>(services_, 0, index));
		coordinators_[1].push_back(std::make_unique<SquadCoordinator>(services_, 1, index));
	}
}

void SquadManager::update(sim::Tick p_tick) {
	update_artillery_status(p_tick);
	commander_messages_.update(p_tick, services_.strategy, services_.squads);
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
	commander_messages_.clear();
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

const Information *SquadManager::information(uint32_t p_handle) const {
	const InformationManager *const manager = services_.information;
	return manager != nullptr && (p_handle & kHandleIndexMask) != 0 ? manager->information(p_handle) : nullptr;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (getSquadMember and getSquadFromPlayer by
// handle: the object's occupying player selects them).
SquadMember *SquadManager::squad_member_of_object(uint32_t p_handle, int p_side) const {
	const Information *const info = information(p_handle);
	const int player_id = info != nullptr && info->unit() != nullptr ? info->unit()->occupying_player_id() : -1;
	return player_id != -1 ? squad_member(player_id, p_side) : nullptr;
}

SquadCoordinator *SquadManager::squad_of_object(uint32_t p_handle, int p_side) const {
	const Information *const info = information(p_handle);
	const int player_id = info != nullptr && info->unit() != nullptr ? info->unit()->occupying_player_id() : -1;
	return player_id != -1 ? squad_from_player(player_id, p_side) : nullptr;
}

bool SquadManager::is_any_squad_member_responding_to_request(uint32_t p_handle, int p_action, int p_side) const {
	if (p_side < 1 || p_side > 2) {
		return false;
	}
	for (const std::unique_ptr<SquadCoordinator> &coordinator : coordinators_[size_t(p_side - 1)]) {
		if (coordinator->is_any_squad_member_responding_to_request(p_handle, p_action)) {
			return true;
		}
	}
	return false;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (requestResponseModifier: 1 for the member's
// own request, else its squad's answer, 0 without a squad).
float SquadManager::request_response_modifier(
		SquadMember &r_member, uint32_t p_handle, int p_action, int p_side) const {
	const SquadCoordinator *const squad = squad_from_player(r_member.player_id(), p_side);
	if (squad == nullptr) {
		return 0.0f;
	}
	return r_member.is_same_request(p_handle, p_action) ? 1.0f
														: squad_response_modifier(*squad, r_member, p_handle, p_action);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (requestResponseModifier: the 20000 and
// 1000 squared distances, the medic, kit-3 and kit-4 tests, x0.75 for action 5, 0.1 and 0.5, a human doubles it).
// WHY: the body reads the manager's lookups, and the port's coordinators hold no manager, so it lives here.
float SquadManager::squad_response_modifier(
		const SquadCoordinator &p_squad, SquadMember &r_member, uint32_t p_handle, int p_action) const {
	constexpr int kSupplyKit = 3;
	const int side = p_squad.side() + 1;
	Vec3 squad_position{};
	p_squad.squad_position(squad_position);
	SquadMember *const target = squad_member_of_object(p_handle, side);
	float modifier = 1.0f;
	bool zero = false;
	if (target == nullptr) {
		if (is_any_squad_member_responding_to_request(p_handle, p_action, side)) {
			zero = true;
		} else if (const Information *const info = information(p_handle)) {
			if (distance_sq(info->position(), squad_position) > 20000.0f) {
				modifier = 0.0f;
			}
			if (info->unit() != nullptr) {
				const int occupant = info->unit()->occupying_player_id();
				const SquadWorld *const world = services_.world;
				if (occupant != -1 && world != nullptr && world->bot_from_player_id(occupant) == nullptr) {
					modifier = modifier + modifier;
				}
			}
		}
	} else if (target->squad_index() == r_member.squad_index()) {
		const Information *const info = information(p_handle);
		const IPIPhysical *const physical = info != nullptr ? info->physical() : nullptr;
		const bool living = physical != nullptr && 0.001f < physical->health();
		const bool other = target->member_index() != r_member.member_index();
		bool skip_requests = false;
		if (other && p_action == 1 && living && target->player().spawn_kit() == kKitMedic) {
			zero = true;
		}
		if (!zero && p_action == 4 && other && living && target->player().spawn_kit() == kSupplyKit) {
			modifier = 0.0f;
			skip_requests = true;
		}
		for (int i = 0; !zero && !skip_requests && i < p_squad.number_of_squad_members(); ++i) {
			const SquadMember *const member = p_squad.squad_member(i);
			if (member->member_index() != r_member.member_index() && member->is_same_request(p_handle, p_action)) {
				if (p_action != 5) {
					zero = true;
				} else {
					modifier = modifier * 0.75f;
				}
			}
		}
	} else {
		const bool responding = is_any_squad_member_responding_to_request(p_handle, p_action, side);
		float distance = 0.0f;
		Vec3 position{};
		if (target->position(position)) {
			distance = distance_sq(position, squad_position);
		}
		const int kit = p_action == 1 ? kKitMedic : p_action == 2 ? kKitEngineer : p_action == 4 ? kSupplyKit : -1;
		if (kit >= 0) {
			const SquadCoordinator *const squad = squad_from_player(target->player_id(), side);
			if (!responding && distance < 1000.0f && squad != nullptr) {
				modifier = squad->has_member_with_kit(kit) ? 0.1f : 0.5f;
			} else {
				zero = true;
			}
		}
	}
	if (zero) {
		modifier = 0.0f;
	}
	if (target != nullptr && !target->is_bot()) {
		modifier = modifier + modifier;
	}
	return modifier;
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

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (enqueueCommanderMessage: a message for a side
// and squad already queued keeps its place).
void SquadCommanderMessages::enqueue(
		int p_side_index, int p_squad_index, int p_type, sim::Tick p_delay, sim::Tick p_now) {
	for (const Message &m : messages_) {
		if (m.side_index == p_side_index && m.squad_index == p_squad_index) {
			return;
		}
	}
	messages_.push_back(Message{ p_now + p_delay, p_type, p_side_index, p_squad_index });
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (updateCommanderMessages: a side with a player
// commander drops its messages; a due message, type 0 attack or 1 defend, goes to the engine and every due one goes).
void SquadCommanderMessages::update(sim::Tick p_now, const SquadStrategy *p_strategy, SquadService *p_service) {
	for (int side = 0; side < 2; ++side) {
		if (p_strategy != nullptr && p_strategy->is_player_commander(side + 1)) {
			messages_.remove_if([side](const Message &p_m) { return p_m.side_index == side; });
		}
	}
	for (auto it = messages_.begin(); it != messages_.end();) {
		if (p_now > it->due) {
			if (p_service != nullptr && (it->type == 0 || it->type == 1)) {
				p_service->send_commander_message(it->side_index + 1, it->squad_index + 1, it->type);
			}
			it = messages_.erase(it);
		} else {
			++it;
		}
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (repeatOrder: without a player commander, a
// squad with a mission requested by the commander gets it again, and its commander message is due in 2 s).
// INFERRED: the commander interface's giveAttackOrder and giveDefendOrder request the mission again. Settle: port
// OpenBF2's CommanderInterface.
void SquadManager::repeat_order(int p_side, int p_squad) {
	if (p_side < 1 || p_side > 2 || p_squad < 1 || p_squad > coordinator_count(p_side)) {
		return;
	}
	const SquadStrategy *const strategy = services_.strategy;
	SquadCoordinator &squad = coordinator(p_side, p_squad);
	if ((strategy != nullptr && strategy->is_player_commander(p_side)) ||
			squad.mission_status() == SquadMissionStatus::None) {
		return;
	}
	const SquadMissionRequest request = squad.mission_request();
	if (!request.commander) {
		return;
	}
	const bool attack = request.order == SquadOrder::Attack;
	squad.request_mission(attack ? SquadOrder::Attack : SquadOrder::Defend, request.position,
			squad.squad_strategic_area_assignment());
	const sim::Tick now = services_.world != nullptr ? services_.world->game_tick() : 0;
	commander_messages_.enqueue(
			p_side - 1, p_squad - 1, attack ? 0 : 1, sim::seconds_to_ticks(kRepeatedOrderMessageSeconds), now);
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

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (addSquadMember: the last member of the
// smallest squad moves to the empty next one at 3 members, at the maximum - 1 in gpm_coop; both squads re-elect).
// STAND-IN: exitSquad is sent before the member leaves its coordinator. Settle: follow the pin's order.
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
		const int split_at =
				core::iequals_ascii(services_.world->game_mode(), kCoopGameMode) ? maximum - 1 : kSquadSplitSize;
		best = selected->number_of_squad_members();
		if (best >= split_at) {
			SquadPlayer &moved = selected->squad_member(best - 1)->player();
			if (services_.squads != nullptr) {
				services_.squads->exit_squad(selected->squad_id() + 1, moved);
			}
			selected->remove_squad_member(moved.id());
			selected->update_squad_leader();
			selected = coordinators[next].get();
			join(*selected, moved);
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

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (shotsFired(int, int, const Vec3 &): only a
// type-0 active weapon of the player's current object reaches his squad's fire record).
// STAND-IN: a missing player, object, Information or active weapon sends nothing; the pin reads them unguarded.
// Settle: every caller reporting a live player whose object carries an armament with an active weapon.
void SquadManager::shots_fired(int p_player_id, int p_side, const Vec3 &p_direction) {
	const SquadPlayer *const player = services_.world != nullptr ? services_.world->player(p_player_id) : nullptr;
	const AiObject *const vehicle = player != nullptr ? player->current_vehicle() : nullptr;
	const Information *const info = vehicle != nullptr ? information(vehicle->information(p_side)) : nullptr;
	const IPIArmament *const armament = info != nullptr ? info->armament() : nullptr;
	const int active = armament != nullptr ? armament->active_weapon() : -1;
	if (armament == nullptr || info->context().weapons == nullptr || active < 0 ||
			size_t(active) >= armament->weapons().size()) {
		return;
	}
	const WeaponInfo *const weapon = info->context().weapons->information(armament->weapon(active));
	if (weapon != nullptr && weapon->weapon_type() == 0) {
		if (SquadCoordinator *const squad = squad_from_player(p_player_id, p_side)) {
			squad->shots_fired(p_player_id, p_direction);
		}
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (shotsFired(int, int, unsigned): a new fire plan
// reaches the shooter's squad, when he has one).
void SquadManager::shots_fired(int p_player_id, int p_side, uint32_t p_target) {
	if (SquadCoordinator *const squad = squad_from_player(p_player_id, p_side)) {
		squad->shots_fired(p_player_id, p_target);
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (isInSameSquad: both players' squads on the
// side, compared by id).
bool SquadManager::is_in_same_squad(int p_first_player_id, int p_second_player_id, int p_side) const {
	const SquadCoordinator *const first = squad_from_player(p_first_player_id, p_side);
	const SquadCoordinator *const second = squad_from_player(p_second_player_id, p_side);
	return first != nullptr && second != nullptr && first->squad_id() == second->squad_id();
}

bool SquadManager::is_in_any_squad(int p_player_id, int p_side) const {
	return squad_from_player(p_player_id, p_side) != nullptr;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadManager.cpp @c47317b (getSquadLeaderClosestTo: over both sides, the
// positioned leader of a non-empty squad strictly closest, starting below FLT_MAX).
// STAND-IN: a squad without an elected leader is skipped; the pin reads its leader unguarded. Settle: a leader
// elected in every non-empty squad.
SquadMember *SquadManager::squad_leader_closest_to(const Vec3 &p_position) const {
	float best = std::numeric_limits<float>::max();
	SquadMember *closest = nullptr;
	for (const std::vector<std::unique_ptr<SquadCoordinator>> &coordinators : coordinators_) {
		for (const std::unique_ptr<SquadCoordinator> &coordinator : coordinators) {
			if (coordinator->number_of_squad_members() <= 0) {
				continue;
			}
			SquadMember *const leader = coordinator->squad_leader();
			Vec3 at{};
			if (leader == nullptr || !leader->position(at)) {
				continue;
			}
			const float d = distance_sq(p_position, at);
			if (d < best) {
				best = d;
				closest = leader;
			}
		}
	}
	return closest;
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
