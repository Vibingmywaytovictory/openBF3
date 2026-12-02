// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b
#include "bf3/ai/squad/squad_coordinator.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/bot/communication_agent.h"
#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/main/ai_random.h"
#include "bf3/ai/main/ai_settings.h"
#include "bf3/ai/squad/squad_manager.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace bf3::ai {

namespace {

constexpr float kShooterMovedSq = 25.0f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (shotsFired: a shot whose XZ direction
// turns from the record's re-path direction to a normalised dot below 0.1 re-paths the squad).
constexpr float kRepathTurnDot = 0.1f;
constexpr float kLeaderNearGotoSq = 225.0f;
constexpr float kNoGotoDistanceSq = 1000.0f;
constexpr float kSquadPositionSetSq = 0.001f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (message 14's 1 s and message 6's 2 s
// delay).
constexpr float kNeedOrdersRadioDelay = 1.0f;
constexpr float kRejoinRadioDelay = 2.0f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (acceptMission: a valid point within 30 m,
// radio 7 2 s and 6 2.5 s on channel 4, the order's message 2 s on channel 3; getRandomValidPosition's 8 draws).
constexpr float kAcceptRadius = 30.0f;
constexpr float kDeclineRadioDelay = 2.0f;
constexpr float kCommanderAckRadioDelay = 2.5f;
constexpr float kOrderRadioDelay = 2.0f;
constexpr int kRandomPositionTries = 8;
constexpr float kRandomUnit = 2.3283064e-10f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (chooseSquadManeuver: two firing bots
// within 90 m alternate; a commander's held area 50 to 173 m off flanks), the 3 constants below.
constexpr float kManeuverRangeSq = 8100.0f;
constexpr float kFlankNearSq = 2500.0f;
constexpr float kFlankFarSq = 30000.0f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (squadManeuverAlternateFire: every 4 s, a
// half holds 1.5 s, pauses 1 to 3 s; a bot facing its target past a 0.85 dot beyond 40 m holds), the 5 below.
constexpr float kFireSwitchSeconds = 4.0f;
constexpr float kFireHalfSeconds = 1.5f;
constexpr float kFirePauseSeconds = 1.0f;
constexpr float kFacingDot = 0.85f;
constexpr float kHoldBeyondSq = 1600.0f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (flanks: static 65 %, dynamic 30 %, twice
// out of sight, 0.781 rad, half-way points within a quarter; ten draws; sight 1 m up; water material 4).
constexpr float kStaticFlankChance = 0.65f;
constexpr float kDynamicFlankChance = 0.3f;
constexpr float kDynamicFlankTurn = 0.781f;
constexpr float kFlankHalf = 0.5f;
constexpr float kFlankSpread = 0.25f;
constexpr int kFlankTries = 10;
constexpr float kSightHeight = 1.0f;
constexpr int kWaterMaterial = 4;

int order_code(SquadOrder p_order) {
	return int(p_order);
}
}

SquadCoordinator::SquadCoordinator(const SquadServices &p_services, int p_side, int p_squad_index) :
		services_(p_services), squad_index_(p_squad_index), side_(p_side) {
	const int members = services_.world != nullptr ? services_.world->max_number_of_squad_members() : 0;
	formation_ = std::make_unique<SquadFormation>(*this, members, services_.formation);
	reset_need_order_message_timer(services_.world != nullptr ? services_.world->game_tick() : 0);
}

void SquadCoordinator::update(sim::Tick p_tick) {
	now_ = p_tick;
	const SquadStrategy *const strategy = services_.strategy;
	bool defend_window = false;
	if (mission_status_ == SquadMissionStatus::Accepted && strategy != nullptr &&
			!strategy->is_player_commander(side_ + 1)) {
		if (order_ == SquadOrder::Attack) {
			if (area_ != nullptr && area_->status(side_ + 1) != 0) {
				if (!area_->is_takeable() && !strategy->own_all_takeable_control_points(side_ + 1)) {
					un_assign_squad();
				}
			} else if (area_ != nullptr && area_->status(side_ + 1) == 0) {
				un_assign_squad();
			}
		} else if (order_ == SquadOrder::Defend && area_ != nullptr && area_->status(side_ + 1) == 0) {
			const int other_side = (side_ == 0) + 1;
			if (strategy->have_any_owned_and_takeable_control_points(other_side)) {
				un_assign_squad();
			} else {
				defend_window = true;
			}
		}
	}
	set_defend_window(defend_window);

	if (members_.empty()) {
		return;
	}
	for (size_t index = 0; index < members_.size(); ++index) {
		members_[index]->update_formation_status();
	}
	formation_->update_closest_slots();
	for (size_t index = 0; index < members_.size(); ++index) {
		members_[index]->update(p_tick);
	}
	update_squad_maneuver();
	formation_->update(p_tick);
	update_squad_position();
	update_shots_fired();
	update_repair_request(p_tick);
	update_need_orders_message(p_tick);
	update_incoming_messages();
}

void SquadCoordinator::update_squad_position() {
	const int anchor_index = formation_->squad_member_index_at_slot(0);
	SquadMember *member = anchor_index >= 0 && anchor_index < number_of_squad_members()
			? members_[size_t(anchor_index)].get()
			: squad_leader();
	if (member == nullptr || !member->player().is_alive()) {
		member = nullptr;
		for (const std::unique_ptr<SquadMember> &candidate : members_) {
			if (candidate->player().is_alive()) {
				member = candidate.get();
				break;
			}
		}
	}
	if (member != nullptr) {
		member->position(squad_position_);
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (shotsFired(int, const Vec3 &): the
// shooter's record keeps its latest direction, position and the bot's firing target until the game time plus 10 s).
// STAND-IN: a shooter who is not a member sends nothing; the pin reads him unguarded. Settle: a caller that reports
// only squad members.
void SquadCoordinator::shots_fired(int p_player_id, const Vec3 &p_direction) {
	int index = 0;
	SquadMember *const shooter = squad_member(p_player_id, index);
	Vec3 position{};
	if (shooter == nullptr || !shooter->position(position)) {
		return;
	}
	const sim::Tick now = services_.world != nullptr ? services_.world->game_tick() : now_;
	const sim::Tick expires = now + kSquadFireRecordTicks;
	const uint32_t target = shooter->is_bot() ? shooter->bot()->squad_firing_target() : kNoHandle;
	for (SquadMemberFire &fire : fires_) {
		if (fire.player_id != p_player_id) {
			continue;
		}
		Vec2 previous{ fire.repath_direction.x, fire.repath_direction.z };
		Vec2 shot{ p_direction.x, p_direction.z };
		normalize(previous);
		normalize(shot);
		if (shot.x * previous.x + shot.y * previous.y < kRepathTurnDot) {
			fire.repath_direction = p_direction;
			update_squad_paths();
			formation_->update_movement_flag(true);
		}
		fire.direction = p_direction;
		fire.latest_position = position;
		fire.expires = expires;
		fire.target = target;
		return;
	}
	SquadMemberFire fire;
	fire.expires = expires;
	fire.direction = p_direction;
	fire.repath_direction = p_direction;
	fire.player_id = p_player_id;
	fire.latest_position = position;
	fire.position = position;
	fire.target = target;
	fires_.push_back(fire);
	update_squad_paths();
	formation_->update_movement_flag(true);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (shotsFired(int, unsigned): every other bot
// of the squad sees the target's primary object at the origin, part -1, neither direct nor flag 0x40).
void SquadCoordinator::shots_fired(int p_player_id, uint32_t p_target) {
	const InformationManager *const information = services_.information;
	Information *const target =
			information != nullptr && (p_target & kHandleIndexMask) != 0 ? information->information(p_target) : nullptr;
	if (target == nullptr) {
		return;
	}
	const uint32_t primary = target->primary_object(side_ + 1);
	Information *const primary_information =
			(primary & kHandleIndexMask) != 0 ? information->information(primary) : nullptr;
	if (primary_information == nullptr) {
		return;
	}
	for (const std::unique_ptr<SquadMember> &member : members_) {
		if (member->is_bot() && member->player_id() != p_player_id) {
			member->bot()->seen_object(primary, Vec3{}, kNoHandle, *primary_information);
			if (services_.patrol != nullptr) {
				++services_.patrol->target_shots_seen;
			}
		}
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (getClosestFiringMember: another live
// shooter in formation whose target the asker can damage, not a leader the formation left; distance set on a find).
SquadMember *SquadCoordinator::closest_firing_member(const SquadMember &p_member, float &r_distance_sq) const {
	SquadMember *closest = nullptr;
	Vec3 position{};
	float nearest = std::numeric_limits<float>::max();
	if (!p_member.position(position)) {
		return closest;
	}
	for (const SquadMemberFire &fire : fires_) {
		int index = 0;
		SquadMember *const candidate = squad_member(fire.player_id, index);
		Vec3 at{};
		if (candidate == nullptr || candidate->player_id() == p_member.player_id() || !candidate->position(at) ||
				!candidate->player().is_alive() || !formation_->is_in_formation(candidate->member_index()) ||
				!p_member.can_damage_target(fire.target)) {
			continue;
		}
		if (candidate->is_squad_leader() && formation_->should_leave_squad_leader()) {
			continue;
		}
		const float d = distance_sq(position, at);
		if (nearest > d) {
			nearest = d;
			closest = candidate;
			r_distance_sq = d;
		}
	}
	return closest;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (getFiringDir: the member's latest shot
// direction, (1, 0, 0) without a record).
Vec3 SquadCoordinator::firing_dir(const SquadMember &p_member) const {
	for (const SquadMemberFire &fire : fires_) {
		if (fire.player_id == p_member.player_id()) {
			return fire.direction;
		}
	}
	return { 1.0f, 0.0f, 0.0f };
}

void SquadCoordinator::update_shots_fired() {
	for (auto it = fires_.begin(); it != fires_.end();) {
		int index = 0;
		const SquadMember *const member = squad_member(it->player_id, index);
		Vec3 position{};
		if (member == nullptr || !member->position(position)) {
			it = fires_.erase(it);
		} else if (now_ > it->expires || distance_sq(it->position, position) > kShooterMovedSq) {
			it = fires_.erase(it);
			for (const std::unique_ptr<SquadMember> &each : members_) {
				each->set_have_path(false);
			}
			formation_->update_movement_flag(true);
		} else {
			++it;
		}
	}
}

void SquadCoordinator::request_repair(const Vec3 &p_position, sim::Tick p_tick) {
	repair_requested_ = true;
	repair_confirmed_ = false;
	repair_position_ = p_position;
	repair_deadline_ = p_tick + kSquadRepairRequestTicks;
}

void SquadCoordinator::update_repair_request(sim::Tick p_tick) {
	if (repair_requested_ && p_tick > repair_deadline_) {
		repair_requested_ = false;
		repair_confirmed_ = false;
	}
}

void SquadCoordinator::update_need_orders_message(sim::Tick p_tick) {
	const SquadStrategy *const strategy = services_.strategy;
	if (strategy != nullptr && strategy->is_player_commander(side_ + 1) && !is_squad_taking_flag() &&
			(order_ == SquadOrder::Attack || order_ == SquadOrder::Move || order_ == SquadOrder::None)) {
		const SquadMember *const leader = squad_leader();
		if (leader != nullptr) {
			float distance = kNoGotoDistanceSq;
			Vec3 position{};
			if (leader->position(position)) {
				distance = distance_sq(position, goto_position_);
			}
			if (leader->is_bot() && !leader->is_moving() && leader->player().is_alive() &&
					!leader->player().is_man_down() &&
					(distance < kLeaderNearGotoSq || (area_ != nullptr && area_->status(side_ + 1) == 0))) {
				if (!(p_tick > need_order_message_tick_ + kSquadNeedOrdersTicks)) {
					return;
				}
				if (services_.squads != nullptr) {
					services_.squads->request_new_commander_order(squad_index_ + 1, leader->player());
				}
				if (CommunicationAgent *const radio = leader->bot()->communication()) {
					radio->enqueue_radio_message(kRadioNeedOrders, kRadioChannelLeader, kRadioSquadPriority,
							kNeedOrdersRadioDelay, 0, double(p_tick) * double(sim::kTickSeconds));
				}
			}
		}
	}
	reset_need_order_message_timer(p_tick);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (updateIncomingMessages: the first live bot
// hears the human leader's message 12, the formation rejoins him and the bot answers with message 6).
void SquadCoordinator::update_incoming_messages() {
	const SquadMember *const leader = squad_leader();
	if (leader == nullptr || leader->is_bot() || !formation_->should_leave_squad_leader()) {
		return;
	}
	const SquadMember *member = nullptr;
	for (const std::unique_ptr<SquadMember> &candidate : members_) {
		if (candidate->is_bot() && candidate->player().is_alive()) {
			member = candidate.get();
			break;
		}
	}
	CommunicationAgent *const radio = member != nullptr ? member->bot()->communication() : nullptr;
	if (radio == nullptr) {
		return;
	}
	const std::list<ReceivedRadioMessage> &messages = radio->received_messages(kRadioRejoinLeader);
	if (messages.empty() || messages.front().sender != leader->player_id()) {
		return;
	}
	formation_->join_squad_leader();
	radio->enqueue_radio_message(kRadioPositionAcknowledged, kRadioChannelSquad, kRadioSquadPriority, kRejoinRadioDelay,
			0, double(now_) * double(sim::kTickSeconds));
	update_squad_paths();
}

bool SquadCoordinator::is_squad_taking_flag() const {
	if (area_ == nullptr || area_->status(side_ + 1) == 0) {
		return false;
	}
	Vec3 control_point{};
	float radius = 0.0f;
	if (!area_->control_point(control_point, radius)) {
		return false;
	}
	const float radius_sq = radius * radius;
	for (const std::unique_ptr<SquadMember> &member : members_) {
		Vec3 position{};
		if (member->player().is_alive() && !member->player().is_man_down() && member->position(position) &&
				distance_sq(control_point, position) < radius_sq) {
			return true;
		}
	}
	return false;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (requestMission's squad-leader arm: a
// changed position beyond FLT_EPSILON per axis from a human leader).
void SquadCoordinator::request_squad_leader_mission(const Vec3 &p_position) {
	if (members_.empty()) {
		return;
	}
	const float epsilon = std::numeric_limits<float>::epsilon();
	const bool same = std::fabs(p_position.x - leader_goto_position_.x) <= epsilon &&
			std::fabs(p_position.y - leader_goto_position_.y) <= epsilon &&
			std::fabs(p_position.z - leader_goto_position_.z) <= epsilon;
	const SquadMember *const leader = squad_leader();
	if (same || leader == nullptr || leader->is_bot()) {
		return;
	}
	roger_that_position_message_ = true;
	leader_goto_position_ = p_position;
	update_squad_paths();
	formation_->leave_squad_leader();
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (requestMission's commander arm: taken with
// a player commander, else only by a squad without a mission that is not close to a non-owned target).
void SquadCoordinator::request_mission(SquadOrder p_order, const Vec3 &p_position, const SquadArea *p_target) {
	const SquadStrategy *const strategy = services_.strategy;
	const bool commander = strategy != nullptr && strategy->is_player_commander(side_ + 1);
	if (((!commander && is_squad_close_to_non_owned_target()) || mission_status_ != SquadMissionStatus::None) &&
			!commander) {
		return;
	}
	mission_status_ = SquadMissionStatus::Issued;
	request_position_ = p_position;
	request_order_ = p_order;
	request_tick_ = now_;
	request_commander_ = true;
	requested_area_ = nullptr;
	// STAND-IN: while the order waits the squad shows the commander's target area and position, as StrategyDecisions
	// counts squads by their area; the pin's SAI keeps its own record. Settle: port the SAI's mission bookkeeping.
	area_ = p_target;
	goto_position_ = p_position;
	update_squad_paths();
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (getMissionRequest: the requested
// mission's record by value).
SquadMissionRequest SquadCoordinator::mission_request() const {
	return SquadMissionRequest{ nullptr, request_position_, request_order_, request_tick_, request_commander_ };
}

bool SquadCoordinator::random_valid_position(const SquadMember &p_member, Vec3 &r_position, float p_radius) {
	if (p_member.valid_position(r_position)) {
		return true;
	}
	AIRandom *const random = services_.random;
	if (random == nullptr) {
		return false;
	}
	for (int attempt = 0; attempt < kRandomPositionTries; ++attempt) {
		Vec3 candidate{};
		const float low_x = r_position.x - p_radius;
		candidate.x = float(double(random->next()) * double(kRandomUnit) * 2.0 * double(p_radius) + double(low_x));
		const float low_z = r_position.z - p_radius;
		candidate.z = float(double(random->next()) * double(kRandomUnit) * 2.0 * double(p_radius) + double(low_z));
		// INFERRED: the host's terrain altitude (the top of the level's collision) stands for BF2's heightfield height.
		// Settle: a BF3 ground-height query for stacked floors.
		candidate.y = services_.world != nullptr ? services_.world->terrain_altitude(candidate.x, candidate.z) : 0.0f;
		if (p_member.valid_position(candidate)) {
			r_position = candidate;
			return true;
		}
	}
	return false;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (acceptMission: the closest area when the
// goal is inside it, or within the ignore-commander distance plus its size and not owned; its centre the goto).
bool SquadCoordinator::accept_mission(SquadMember &r_member) {
	const SquadStrategy *const strategy = services_.strategy;
	const bool commander = strategy != nullptr && strategy->is_player_commander(side_ + 1);
	const int side = side_ + 1;
	const double now = double(now_) * double(sim::kTickSeconds);
	bool accepted = false;
	area_ = nullptr;
	const SquadArea *const closest = strategy != nullptr ? strategy->closest_area(request_position_, side) : nullptr;
	if (!commander && closest != nullptr && request_order_ == SquadOrder::Attack && closest->status(side) == 0) {
		un_assign_squad();
		return false;
	}
	if (!commander && order_ == request_order_ && area_ == closest) {
		return true;
	}
	if (closest != nullptr) {
		const Vec2 at = closest->position(side);
		// STAND-IN: the centre takes the area's height where the pin reads the terrain under it, as BF3 levels stack
		// floors under the terrain (MP_Subway's TDM is underground). Settle: the height BF3 gives an order position.
		const Vec3 centre{ at.x, closest->height(), at.y };
		const float slack = services_.settings != nullptr ? services_.settings->ignore_commander_distance_m : 0.0f;
		bool take = closest->inside(request_position_);
		if (!take) {
			take = !(slack + closest->size(side) <= distance(request_position_, centre)) && closest->status(side) != 0;
		}
		if (take) {
			request_position_ = centre;
			goto_position_ = centre;
			mission_status_ = SquadMissionStatus::Accepted;
			order_ = request_order_;
			area_ = closest;
			accepted_commander_ = request_commander_;
			accepted = true;
		}
	}
	if (area_ == nullptr) {
		Vec3 position = request_position_;
		if (random_valid_position(r_member, position, kAcceptRadius)) {
			request_position_ = position;
			mission_status_ = SquadMissionStatus::Accepted;
			goto_position_ = position;
			order_ = request_order_;
			accepted_commander_ = request_commander_;
			accepted = true;
		} else if (r_member.is_bot()) {
			if (CommunicationAgent *const radio = r_member.bot()->communication()) {
				radio->enqueue_radio_message(kRadioPositionUnreachable, kRadioChannelLeader, kRadioSquadPriority,
						kDeclineRadioDelay, 0, now);
			}
			if (r_member.is_squad_leader() && services_.squads != nullptr && request_order_ != SquadOrder::None) {
				services_.squads->decline_commander_order(
						squad_index_ + 1, order_code(request_order_), r_member.player());
			}
			un_assign_squad();
			update_squad_paths();
		}
	}
	if (!accepted) {
		return false;
	}
	const SquadMember *const leader = squad_leader();
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (acceptMission: a human leader without a
	// player commander gets the commander's attack or defend message 3 s later).
	if (leader != nullptr && !leader->is_bot() && !commander && services_.commander_messages != nullptr &&
			(order_ == SquadOrder::Attack || order_ == SquadOrder::Defend)) {
		services_.commander_messages->enqueue(side_, squad_index_, order_ == SquadOrder::Attack ? 0 : 1,
				sim::seconds_to_ticks(kCommanderMessageSeconds), now_);
	}
	if (leader != nullptr && leader->is_bot()) {
		CommunicationAgent *const radio = leader->bot()->communication();
		if (commander && radio != nullptr) {
			radio->enqueue_radio_message(kRadioPositionAcknowledged, kRadioChannelLeader, kRadioSquadPriority,
					kCommanderAckRadioDelay, 0, now);
		}
		int message = -1;
		if (order_ == SquadOrder::Attack) {
			message = kRadioAttackAccepted;
		} else if (order_ == SquadOrder::Defend) {
			message = kRadioDefendAccepted;
		} else if (order_ == SquadOrder::Move) {
			message = kRadioMoveAccepted;
		}
		if (message != -1) {
			if (services_.squads != nullptr) {
				services_.squads->issue_squad_order(squad_index_ + 1, side, order_code(order_), goto_position_);
				services_.squads->accept_commander_order(squad_index_ + 1, order_code(order_), r_member.player());
			}
			if (radio != nullptr) {
				radio->enqueue_radio_message(
						message, kRadioChannelSquad, kRadioSquadPriority, kOrderRadioDelay, 0, now);
			}
		}
	}
	update_squad_paths();
	// WHY: acceptMission runs inside update's member loop, after the defend window was set, so the window follows the
	// new mission at once.
	set_defend_window(defend_window_now());
	return true;
}

bool SquadCoordinator::defend_window_now() const {
	const SquadStrategy *const strategy = services_.strategy;
	return mission_status_ == SquadMissionStatus::Accepted && strategy != nullptr &&
			!strategy->is_player_commander(side_ + 1) && order_ == SquadOrder::Defend && area_ != nullptr &&
			area_->status(side_ + 1) == 0 && !strategy->have_any_owned_and_takeable_control_points((side_ == 0) + 1);
}

void SquadCoordinator::set_defend_window(bool p_window) {
	if (p_window && !defend_window_ && services_.patrol != nullptr) {
		++services_.patrol->windows;
	}
	defend_window_ = p_window;
}

void SquadCoordinator::update_squad_paths() {
	for (const std::unique_ptr<SquadMember> &member : members_) {
		member->set_have_path(false);
	}
}

bool SquadCoordinator::is_squad_assigned_to_area(int p_area_index) const {
	return area_ != nullptr && area_->index() == p_area_index;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (isSquadCloseToNonOwnedTarget).
bool SquadCoordinator::is_squad_close_to_non_owned_target() const {
	if (area_ == nullptr || area_->status(side_ + 1) == 0) {
		return false;
	}
	return std::any_of(members_.begin(), members_.end(),
			[](const std::unique_ptr<SquadMember> &p_member) { return p_member->is_close_to_non_owned_target(); });
}

int SquadCoordinator::strategic_strength(int p_type) const {
	float total = 0.0f;
	if (p_type < 0 || p_type >= kStrategicStrengthCount || services_.information == nullptr) {
		return 0;
	}
	for (const std::unique_ptr<SquadMember> &member : members_) {
		const SquadPlayer &player = member->player();
		if (!player.is_alive() || player.is_man_down()) {
			continue;
		}
		const AiObject *const vehicle = player.current_vehicle();
		if (vehicle == nullptr) {
			continue;
		}
		const uint32_t handle = vehicle->information(side_ + 1);
		const Information *const information =
				(handle & kHandleIndexMask) != 0 ? services_.information->information(handle) : nullptr;
		const IPIUnit *const unit = information != nullptr ? information->unit() : nullptr;
		if (unit != nullptr) {
			total += unit->strategic_strengths()[p_type];
		}
	}
	return int(total + 0.5f);
}

SquadMember *SquadCoordinator::squad_leader() const {
	if (leader_index_ < 0 || size_t(leader_index_) >= members_.size()) {
		return nullptr;
	}
	return members_[size_t(leader_index_)].get();
}

bool SquadCoordinator::squad_has_position() const {
	return !(distance_sq(squad_position_, Vec3{}) < kSquadPositionSetSq);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (reset: the assignment, the orders and the
// fire records cleared, the formation rejoins its leader, the need-orders timer restarts, every member resets).
// STAND-IN: the formation keeps its slots, where the pin reassigns them. Settle: port SquadFormation::reassignSlots.
void SquadCoordinator::reset(sim::Tick p_tick) {
	area_ = nullptr;
	order_ = SquadOrder::None;
	request_order_ = SquadOrder::None;
	requested_area_ = nullptr;
	mission_status_ = SquadMissionStatus::None;
	formation_->join_squad_leader();
	fires_.clear();
	squad_position_ = {};
	repair_requested_ = false;
	repair_confirmed_ = false;
	maneuver_ = 0;
	fire_phase_ = 0;
	fire_switch_time_ = 0.0;
	flanked_ = false;
	flank_tried_ = false;
	leader_goto_position_ = {};
	reset_need_order_message_timer(p_tick);
	roger_that_position_message_ = false;
	for (const std::unique_ptr<SquadMember> &member : members_) {
		member->reset();
	}
}

void SquadCoordinator::allow_all_bots_fire() {
	for (const std::unique_ptr<SquadMember> &member : members_) {
		if (member->is_bot()) {
			member->bot()->set_allow_fire(true);
		}
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (updateSquadManeuver: none lets every bot
// fire, 1 alternates the fire, 2 flanks).
void SquadCoordinator::update_squad_maneuver() {
	maneuver_ = choose_squad_maneuver();
	switch (maneuver_) {
		case 0:
			allow_all_bots_fire();
			break;
		case 1:
			if (services_.patrol != nullptr) {
				++services_.patrol->alternate_fire;
			}
			squad_maneuver_alternate_fire();
			break;
		case 2:
			if (services_.patrol != nullptr) {
				++services_.patrol->static_flank;
			}
			squad_maneuver_static_flank();
			break;
		default:
			break;
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (chooseSquadManeuver: two live bots firing
// on the ground within 90 m alternate; a commander's status-1 area 50 to 173 m off flanks, a new flank resetting).
// INFERRED: the host's terrain altitude (the top of the level's collision) stands for BF2's heightfield height.
// Settle: a BF3 ground-height query for stacked floors.
int SquadCoordinator::choose_squad_maneuver() {
	int firing_members = 0;
	for (const std::unique_ptr<SquadMember> &member : members_) {
		if (!member->is_bot() || !member->player().is_alive() || !member->bot()->is_firing()) {
			continue;
		}
		const Information *const info = member->object_information();
		Vec3 position{};
		if (info != nullptr && !info->is_of_type(InformationType::Air) &&
				!info->is_of_type(InformationType::Helicopter) && !info->is_of_type(InformationType::Naval) &&
				member->position(position) && distance_sq(squad_position_, position) < kManeuverRangeSq) {
			++firing_members;
		}
	}
	if (firing_members > 1) {
		return 1;
	}
	if (mission_status_ != SquadMissionStatus::Accepted) {
		return 0;
	}
	const float height =
			services_.world != nullptr ? services_.world->terrain_altitude(goto_position_.x, goto_position_.z) : 0.0f;
	const float dx = goto_position_.x - squad_position_.x;
	const float dy = height - squad_position_.y;
	const float dz = goto_position_.z - squad_position_.z;
	const float d = dx * dx + dy * dy + dz * dz;
	if (d < kFlankFarSq && kFlankNearSq < d && accepted_commander_ && area_ != nullptr &&
			area_->status(side_ + 1) == 1) {
		if (maneuver_ != 2) {
			flanked_ = false;
			flank_tried_ = false;
		}
		return 2;
	}
	return 0;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (squadManeuverAlternateFire: live bots
// firing a mobile ground primary within 90 m take turns in halves; a held bot stops facing its target past 40 m).
void SquadCoordinator::squad_maneuver_alternate_fire() {
	const double now = double(now_) * double(sim::kTickSeconds);
	if (!(fire_switch_time_ < now)) {
		return;
	}
	fire_switch_time_ = now + kFireSwitchSeconds;
	allow_all_bots_fire();
	std::vector<SquadMember *> firing;
	for (const std::unique_ptr<SquadMember> &member : members_) {
		if (!member->is_bot() || !member->player().is_alive() || !member->bot()->is_firing()) {
			continue;
		}
		const Information *const equipment = member->object_information();
		Vec3 position{};
		if (equipment == nullptr || !equipment->is_primary() || !equipment->has_mobile() ||
				equipment->is_of_type(InformationType::Air) || equipment->is_of_type(InformationType::Helicopter) ||
				equipment->is_of_type(InformationType::Naval) || !member->position(position)) {
			continue;
		}
		if (distance_sq(squad_position_, position) < kManeuverRangeSq) {
			firing.push_back(member.get());
		}
	}
	const size_t count = firing.size();
	if (count < 2) {
		return;
	}
	size_t start = 0;
	size_t end = 0;
	AIRandom *const random = services_.random;
	const auto pause = [random]() {
		return random != nullptr ? double(random->next()) * double(kRandomUnit) * 2.0 : 0.0;
	};
	switch (fire_phase_) {
		case 0:
			end = count >> 1;
			fire_phase_ = 1;
			fire_switch_time_ = double(kFireHalfSeconds) + now;
			break;
		case 1:
			fire_switch_time_ = (double(kFirePauseSeconds) + now) + pause();
			++fire_phase_;
			break;
		case 2:
			end = count;
			start = count >> 1;
			fire_phase_ = 3;
			fire_switch_time_ = double(kFireHalfSeconds) + now;
			break;
		case 3:
			fire_switch_time_ = (double(kFirePauseSeconds) + now) + pause();
			fire_phase_ = 0;
			break;
		default:
			break;
	}
	const InformationManager *const information = services_.information;
	for (size_t i = start; i < end; ++i) {
		SquadMember *const member = firing[i];
		const uint32_t handle = member->bot()->squad_firing_target();
		const Information *const target =
				information != nullptr && (handle & kHandleIndexMask) != 0 ? information->information(handle) : nullptr;
		Vec3 position{};
		if (target == nullptr || !member->position(position)) {
			continue;
		}
		const Vec3 &at = target->position();
		Vec3 direction{ at.x - position.x, at.y - position.y, at.z - position.z };
		normalize(direction);
		const Information *const equipment = member->object_information();
		const Vec3 facing = equipment != nullptr ? equipment->facing() : Vec3{};
		if (kFacingDot < facing.z * direction.z + facing.x * direction.x + facing.y * direction.y &&
				kHoldBeyondSq < distance_sq(at, position)) {
			member->bot()->set_allow_fire(false);
			if (services_.patrol != nullptr) {
				++services_.patrol->fire_holds;
			}
		}
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (squadManeuverStaticFlank: once, at 65 %,
// the area's flanking pair closest to the squad, both valid for the leader, marks the flank and re-paths him).
void SquadCoordinator::squad_maneuver_static_flank() {
	allow_all_bots_fire();
	if (flank_tried_ || mission_status_ != SquadMissionStatus::Accepted) {
		return;
	}
	const int leader_index = formation_->squad_member_index_at_slot(0);
	if (leader_index < 0 || leader_index >= number_of_squad_members() || area_ == nullptr) {
		return;
	}
	flank_tried_ = true;
	AIRandom *const random = services_.random;
	if (services_.patrol != nullptr) {
		++services_.patrol->flank_draws;
	}
	if (random == nullptr || !(random->next_float() < kStaticFlankChance)) {
		return;
	}
	SquadMember &leader = *members_[size_t(leader_index)];
	if (area_->closest_flanking_positions(squad_position_, flank_[0], flank_[1]) && leader.valid_position(flank_[0]) &&
			leader.valid_position(flank_[1])) {
		flanked_ = true;
		leader.set_have_path(false);
		if (services_.patrol != nullptr) {
			++services_.patrol->flanks;
		}
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (squadManeuverDynamicFlank, which nothing
// calls: once per flank, the leader gets two points turned 0.781 rad off the line to the goal, else the other side).
void SquadCoordinator::squad_maneuver_dynamic_flank() {
	allow_all_bots_fire();
	const int leader_index = formation_->squad_member_index_at_slot(0);
	if (flank_tried_ || mission_status_ != SquadMissionStatus::Accepted || leader_index < 0 ||
			leader_index >= number_of_squad_members()) {
		return;
	}
	flank_tried_ = true;
	SquadMember &leader = *members_[size_t(leader_index)];
	AIRandom *const random = services_.random;
	if (random == nullptr) {
		return;
	}
	Vec3 direction{ goto_position_.x - squad_position_.x, goto_position_.y - squad_position_.y,
		goto_position_.z - squad_position_.z };
	float span = std::sqrt(direction.x * direction.x + direction.y * direction.y + direction.z * direction.z);
	normalize(direction);
	Vec3 target = goto_position_;
	target.y = services_.world != nullptr ? services_.world->terrain_altitude(target.x, target.z) : 0.0f;
	float probability = kDynamicFlankChance;
	float angle = kDynamicFlankTurn;
	if (!can_see_pos(squad_position_, target)) {
		probability = probability + probability;
	}
	if (!(random->next_float() < probability) || !leader.player().is_alive()) {
		return;
	}
	const float half = kFlankHalf;
	if (half < random->next_float()) {
		angle = -angle;
	}
	Vec3 turned = rotate_xz(direction, angle);
	flank_[0] = Vec3{ span * turned.x * half + squad_position_.x, span * turned.y * half + squad_position_.y,
		span * turned.z * half + squad_position_.z };
	flank_[1] = Vec3{ span * direction.x * half + flank_[0].x, span * direction.y * half + flank_[0].y,
		half * span * direction.z + flank_[0].z };
	const float radius = span * kFlankSpread;
	if (!random_valid_flank_pos(leader, radius, flank_[0]) || !random_valid_flank_pos(leader, radius, flank_[1])) {
		angle = -angle;
		turned = rotate_xz(direction, angle);
		flank_[0] = Vec3{ span * turned.x * half + squad_position_.x, span * turned.y * half + squad_position_.y,
			span * turned.z * half + squad_position_.z };
		flank_[1] = Vec3{ span * direction.x * half + flank_[0].x, span * direction.y * half + flank_[0].y,
			span * direction.z * half + flank_[0].z };
		span = span * kFlankSpread;
		if (!random_valid_flank_pos(leader, span, flank_[0]) || !random_valid_flank_pos(leader, span, flank_[1])) {
			return;
		}
	}
	flanked_ = true;
	leader.set_have_path(false);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (canSeePos: a line 1 m above both points
// that hits nothing but the squad's own objects).
bool SquadCoordinator::can_see_pos(const Vec3 &p_from, const Vec3 &p_to) const {
	Vec3 start = p_from;
	start.y = p_from.y + kSightHeight;
	Vec3 end = p_to;
	end.y = kSightHeight + p_to.y;
	std::vector<AiObject *> ignore;
	squad_ignore_list(ignore);
	return services_.world == nullptr || !services_.world->collide_line_with_world(start, end, ignore);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (getRandomValidFlankPos: the point on the
// terrain when valid and dry, the point itself keeping its height; else ten draws in the square of half-side radius).
bool SquadCoordinator::random_valid_flank_pos(const SquadMember &p_member, float p_radius, Vec3 &r_position) {
	const SquadWorld *const world = services_.world;
	Vec3 candidate = r_position;
	candidate.y = world != nullptr ? world->terrain_altitude(candidate.x, candidate.z) : 0.0f;
	if (p_member.valid_position(candidate) && !is_pos_on_water(p_member, candidate)) {
		return true;
	}
	AIRandom *const random = services_.random;
	if (random == nullptr) {
		return false;
	}
	for (int attempt = 0; attempt < kFlankTries; ++attempt) {
		const float low_x = r_position.x - p_radius;
		const float draw_x = random->next_float() * p_radius;
		candidate.x = draw_x + draw_x + low_x;
		const float low_z = r_position.z - p_radius;
		const float draw_z = random->next_float() * p_radius;
		candidate.z = draw_z + draw_z + low_z;
		candidate.y = world != nullptr ? world->terrain_altitude(candidate.x, candidate.z) : 0.0f;
		if (p_member.valid_position(candidate) && !is_pos_on_water(p_member, candidate)) {
			r_position = candidate;
			return true;
		}
	}
	return false;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (isPosOnWater: navigation material 4 under
// the point for the member's vehicle map; true without a vehicle).
bool SquadCoordinator::is_pos_on_water(const SquadMember &p_member, const Vec3 &p_position) const {
	if (p_member.player().current_vehicle() == nullptr) {
		return true;
	}
	return services_.world != nullptr &&
			services_.world->navigation_material(p_position, p_member.player().vehicle_number()) == kWaterMaterial;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (getSquadMissionTargetPos: the accepted
// goal of a mission without a target object; the port's missions carry no object).
bool SquadCoordinator::squad_mission_target_pos(Vec3 &r_position) const {
	r_position = goto_position_;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (isFiring, getBotInSquad,
// squadHasHumanPlayer, getSquadIgnoreList: the members' current vehicles).
bool SquadCoordinator::is_firing(int p_player_id) const {
	return std::any_of(fires_.begin(), fires_.end(),
			[p_player_id](const SquadMemberFire &p_f) { return p_f.player_id == p_player_id; });
}

SquadMember *SquadCoordinator::bot_in_squad() const {
	for (const std::unique_ptr<SquadMember> &member : members_) {
		if (member->is_bot()) {
			return member.get();
		}
	}
	return nullptr;
}

bool SquadCoordinator::squad_has_human_player() const {
	return std::any_of(members_.begin(), members_.end(),
			[](const std::unique_ptr<SquadMember> &p_member) { return !p_member->is_bot(); });
}

void SquadCoordinator::squad_ignore_list(std::vector<AiObject *> &r_ignore) const {
	for (const std::unique_ptr<SquadMember> &member : members_) {
		if (AiObject *const vehicle = member->player().current_vehicle()) {
			r_ignore.push_back(vehicle);
		}
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (isSameMission and isSameRequest: the
// accepted or the requested order and its position within FLT_EPSILON per axis).
// STAND-IN: the target object is not compared; the port's missions carry none. Settle: port the requests' objects.
bool SquadCoordinator::is_same_mission(SquadOrder p_order, const Vec3 &p_position) const {
	const float e = std::numeric_limits<float>::epsilon();
	return order_ == p_order && !(e < std::fabs(goto_position_.x - p_position.x)) &&
			!(e < std::fabs(goto_position_.y - p_position.y)) && !(e < std::fabs(goto_position_.z - p_position.z));
}

bool SquadCoordinator::is_same_request(SquadOrder p_order, const Vec3 &p_position) const {
	const float e = std::numeric_limits<float>::epsilon();
	return request_order_ == p_order && std::fabs(request_position_.x - p_position.x) <= e &&
			std::fabs(request_position_.y - p_position.y) <= e && std::fabs(request_position_.z - p_position.z) <= e;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (isSquadRequestedToArea: the requested
// area's index; requestMission clears that area, so only a request that names one answers true).
bool SquadCoordinator::is_squad_requested_to_area(int p_area_index) const {
	return requested_area_ != nullptr && requested_area_->index() == p_area_index;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (removeSquadMemberFire: every fire record
// of the member's player goes).
void SquadCoordinator::remove_squad_member_fire(const SquadMember &p_member) {
	const int player_id = p_member.player().id();
	fires_.remove_if([player_id](const SquadMemberFire &p_fire) { return p_fire.player_id == player_id; });
}

bool SquadCoordinator::is_any_squad_member_responding_to_request(uint32_t p_handle, int p_action) const {
	return std::any_of(members_.begin(), members_.end(), [&](const std::unique_ptr<SquadMember> &p_member) {
		return p_member->is_same_request(p_handle, p_action);
	});
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadCoordinator.cpp @c47317b (removeAll: every member record goes).
void SquadCoordinator::remove_all() {
	for (const std::unique_ptr<SquadMember> &member : members_) {
		if (formation_->is_in_formation(member->member_index())) {
			formation_->leave_formation(member->member_index());
		}
	}
	members_.clear();
	leader_index_ = -1;
}

void SquadCoordinator::un_assign_squad() {
	area_ = nullptr;
	order_ = SquadOrder::None;
	mission_status_ = SquadMissionStatus::None;
}

void SquadCoordinator::assign_squad(
		const SquadArea *p_area, const Vec3 &p_goto, SquadOrder p_order, SquadMissionStatus p_status) {
	area_ = p_area;
	goto_position_ = p_goto;
	order_ = p_order;
	mission_status_ = p_status;
	update_squad_paths();
}

void SquadCoordinator::add_squad_member(SquadPlayer &r_player) {
	SquadBot *const bot = services_.world != nullptr ? services_.world->bot_from_player_id(r_player.id()) : nullptr;
	auto member = std::make_unique<SquadMember>(*this, r_player, bot, squad_index_, side_, int(members_.size()));
	if (!member->is_bot() && services_.strategy != nullptr && !services_.strategy->is_player_commander(side_ + 1)) {
		un_assign_squad();
	}
	SquadMember &added = *member;
	members_.push_back(std::move(member));
	if (added.is_allowed_in_formation()) {
		formation_->join_formation(added.member_index());
		formation_->update_movement_flag(true);
	}
	added.update_member_pos();
}

// STAND-IN: openBF3's own slot reindexing and leader fix-up around updateSquadLeader; the pin only re-elects through
// updateSquadLeader and calls reassignSlots. Settle: follow removeSquadMember and destroySquadMember @c47317b.
bool SquadCoordinator::remove_squad_member(int p_player_id) {
	int index = 0;
	if (squad_member(p_player_id, index) == nullptr) {
		return false;
	}
	if (formation_->is_in_formation(index)) {
		formation_->leave_formation(index);
	}
	fires_.remove_if([p_player_id](const SquadMemberFire &p_fire) { return p_fire.player_id == p_player_id; });
	members_.erase(members_.begin() + index);
	for (size_t moved = size_t(index); moved < members_.size(); ++moved) {
		formation_->reindex_member(int(moved) + 1, int(moved));
		members_[moved]->set_member_index(int(moved));
	}
	const bool leader_left = leader_index_ == index;
	if (leader_left) {
		leader_index_ = -1;
	} else if (leader_index_ > index) {
		--leader_index_;
	}
	update_squad_leader();
	if (leader_left && squad_leader() != nullptr) {
		on_leader_changed();
	}
	return true;
}

// STAND-IN: a new human leader of a squad of more than one does not unassign the squad without a player commander, as
// the pin's does. Settle: follow updateSquadLeader @c47317b.
void SquadCoordinator::update_squad_leader() {
	const int old_leader = leader_index_;
	bool found = false;
	for (size_t index = 0; index < members_.size(); ++index) {
		SquadMember &member = *members_[index];
		member.set_is_squad_leader(
				services_.squads != nullptr && services_.squads->is_squad_leader(squad_index_ + 1, member.player()));
		if (member.is_squad_leader()) {
			leader_index_ = int(index);
			found = true;
			break;
		}
	}
	if (!found) {
		return;
	}
	if (old_leader != leader_index_ && old_leader != -1 && !members_.empty()) {
		on_leader_changed();
	}
	if (members_.size() == 1) {
		formation_->reset_trailing_positions();
	}
}

void SquadCoordinator::on_leader_changed() {
	members_[size_t(leader_index_)]->update_member_pos();
	formation_->join_squad_leader();
	update_squad_position();
	update_squad_paths();
}

SquadMember *SquadCoordinator::squad_member(int p_player_id, int &r_index) const {
	for (size_t index = 0; index < members_.size(); ++index) {
		if (members_[index]->player_id() == p_player_id) {
			r_index = int(index);
			return members_[index].get();
		}
	}
	return nullptr;
}

bool SquadCoordinator::has_member_with_kit(int p_kit) const {
	return std::any_of(members_.begin(), members_.end(),
			[p_kit](const std::unique_ptr<SquadMember> &p_member) { return p_member->player().spawn_kit() == p_kit; });
}

}
