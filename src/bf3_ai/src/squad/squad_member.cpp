// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp, AIBot/WPMoveTo.cpp and
// AIStrategicEntity/AIStrategicArea.cpp @c47317b (9 s path check, 0.01, 30 m formation distance, radius squared + 5)
#include "bf3/ai/squad/squad_member.h"

#include "bf3/ai/squad/squad_coordinator.h"
#include "bf3/ai/squad/squad_formation.h"

#include <algorithm>
#include <cmath>

namespace bf3::ai {

namespace {

constexpr sim::Tick kPathCheckTicks = sim::seconds_to_ticks(9.0f);
constexpr float kGoalDisplacedSq = 0.01f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (update drops a path below urgency 0.5, a member
// orders a move only beyond 8 m squared of the goto position, isSameWaypointList keeps a list within 10 m squared).
constexpr float kDropPathUrgency = 0.5f;
constexpr float kReorderSq = 8.0f;
constexpr float kSameListSq = 100.0f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIStrategicEntity/AIStrategicArea.cpp @c47317b (findOrderPosition's 0.8
// spread and twenty tries, orderNormalBot's goal radius of a quarter of the area size plus the unit's diameter).
constexpr float kOrderSpread = 0.8f;
constexpr int kOrderTries = 20;
constexpr float kOrderRadiusShare = 0.25f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/WPMoveTo.cpp @c47317b (the last goal's 1.5 radius-squared scale and its
// 0.1 to 1 clamp).
constexpr float kGoalUrgencyScale = 1.5f;
constexpr float kGoalUrgencyFloor = 0.1f;

bool seated(const SquadPlayer &p_player) {
	const AiObject *const vehicle = p_player.current_vehicle();
	return vehicle != nullptr && vehicle != p_player.soldier();
}
}

SquadMember::SquadMember(SquadCoordinator &r_squad, SquadPlayer &r_player, SquadBot *p_bot, int p_squad_index,
		int p_side, int p_member_index) :
		squad_index_(p_squad_index), member_index_(p_member_index), player_id_(r_player.id()), player_(&r_player),
		bot_(p_bot), squad_(&r_squad), side_(p_side) {
	if (bot_ != nullptr) {
		bot_->set_squad_member(this);
	}
}

SquadMember::~SquadMember() {
	if (bot_ != nullptr) {
		bot_->set_squad_member(nullptr);
	}
}

void SquadMember::set_have_path(bool p_have_path) {
	have_path_ = p_have_path;
	needs_path_ = !p_have_path;
}

// STAND-IN: of the pin's path drops only the defend spot's low urgency is here; not the 4 m unmoved drop, artillery,
// slot 2 or the mission. Settle: follow SquadMember.cpp update @c47317b once members hold waypoint lists.
void SquadMember::update(sim::Tick p_tick) {
	update_member_pos();
	if (p_tick > path_check_tick_ + kPathCheckTicks) {
		if (distance_sq(path_goal_, ordered_) > kGoalDisplacedSq) {
			set_have_path(false);
			path_goal_ = ordered_;
		} else if (patrol_ && patrol_urgency() < kDropPathUrgency) {
			set_have_path(false);
			redraw_ = true;
		}
		path_check_tick_ = p_tick;
	}
	if (squad_->formation().is_in_formation(member_index_)) {
		move_with_formation();
	} else {
		move_without_formation();
	}
}

void SquadMember::update_formation_status() {
	SquadFormation &formation = squad_->formation();
	const bool allowed = is_allowed_in_formation();
	if (formation.is_in_formation(member_index_) && !allowed) {
		formation.leave_formation(member_index_);
		have_path_ = false;
	}
	if (!formation.is_in_formation(member_index_) && allowed) {
		formation.join_formation(member_index_);
		have_path_ = false;
	}
}

bool SquadMember::position(Vec3 &r_position) const {
	r_position = position_;
	return position_valid_;
}

bool SquadMember::is_close_to_non_owned_target() const {
	const SquadArea *const area = squad_->squad_strategic_area_assignment();
	if (squad_->mission_status() != SquadMissionStatus::Accepted || area == nullptr || area->status(side_ + 1) == 0 ||
			!position_valid_) {
		return false;
	}
	return formation_distance_sq_ > distance_sq(squad_->squad_goto_position(), position_);
}

bool SquadMember::is_taking_flag() const {
	const SquadArea *const area = squad_->squad_strategic_area_assignment();
	Vec3 at{};
	if (!position(at) || area == nullptr || area->status(side_ + 1) == 0) {
		return false;
	}
	Vec3 point{};
	float radius = 0.0f;
	if (!area->control_point(point, radius)) {
		return false;
	}
	return player_->is_alive() && !player_->is_man_down() && distance_sq(at, point) < radius * radius + 5.0f;
}

// STAND-IN: the pin also wants a soldier with unit and mobile information and leaves the formation within the formation
// distance of the accepted area's position. Settle: follow AIBot/SquadMember.cpp isAllowedInFormation @c47317b.
bool SquadMember::is_allowed_in_formation() const {
	if (!player_->is_alive() || player_->is_man_down()) {
		return false;
	}
	const AiObject *const vehicle = player_->current_vehicle();
	return vehicle != nullptr && vehicle == player_->soldier();
}

// STAND-IN: the current vehicle's position, moved = horizontal speed above FormationTuning's moving speed; the pin takes
// the primary object's position, moved = over 0.1 m since the last update. Settle: follow updateMemberPos @c47317b.
void SquadMember::update_member_pos() {
	const AiObject *const vehicle = player_->current_vehicle();
	position_valid_ = false;
	moved_ = false;
	if (vehicle == nullptr) {
		return;
	}
	position_ = vehicle->position();
	position_valid_ = true;
	const AiObjectMobile *const mobile = vehicle->mobile();
	if (mobile == nullptr && !seated(*player_)) {
		return;
	}
	// INFERRED: a seat answers its vehicle's mobile part, as the pin reads a seated bot's equipment's mobile unguarded.
	// Settle: BF2's plug-ins on a seat's Information.
	const Vec3 speed = mobile != nullptr ? mobile->speed() : player_->seated_vehicle_speed();
	const float moving = squad_->services().formation.moving_speed_mps;
	moved_ = speed.x * speed.x + speed.z * speed.z > moving * moving;
}

bool SquadMember::is_mobile() const {
	const AiObject *const vehicle = player_->current_vehicle();
	if (vehicle == nullptr || !player_->is_alive() || player_->is_man_down()) {
		return false;
	}
	return vehicle->mobile() != nullptr;
}

void SquadMember::hand_goal(const SquadGoal &p_goal) {
	goal_ = p_goal;
	if (bot_ != nullptr) {
		bot_->set_squad_goal(p_goal);
	}
}

// STAND-IN: a member hands its bot a SquadGoal (the squad target or its slot) where BF2 drives the bot's waypoints.
// Settle: port BF2's member movement once bots take waypoint lists.
void SquadMember::move_with_formation() {
	const SquadFormation &formation = squad_->formation();
	SquadGoal goal;
	if (formation.squad_member_index_at_slot(0) == member_index_) {
		if (squad_->mission_status() == SquadMissionStatus::Accepted) {
			goal.kind = SquadGoalKind::SquadTarget;
			goal.position = squad_->squad_goto_position();
		}
		goal.max_speed = formation.formation_max_speed();
		goal.wait_for_members = !formation.should_squad_move_out();
	} else if (formation.slot_world_position(member_index_, goal.position)) {
		goal.kind = SquadGoalKind::Slot;
	}
	ordered_ = goal.position;
	if (goal.kind == SquadGoalKind::SquadTarget) {
		const SquadStrategy *const strategy = squad_->services().strategy;
		const bool commanded = strategy != nullptr && strategy->is_player_commander(side_ + 1);
		goal.position = defend_position(goal.position, formation.should_squad_move_out() || commanded);
	}
	hand_goal(goal);
}

void SquadMember::move_without_formation() {
	if (bot_ == nullptr || !player_->is_alive()) {
		return;
	}
	SquadGoal goal;
	if (squad_->mission_status() == SquadMissionStatus::Accepted) {
		goal.kind = SquadGoalKind::SquadTarget;
		goal.position = squad_->squad_goto_position();
	}
	ordered_ = goal.position;
	if (goal.kind == SquadGoalKind::SquadTarget) {
		goal.position = defend_position(goal.position, true);
	}
	hand_goal(goal);
}

// STAND-IN: the spot is the member's goal, where the pin orders a WPMoveTo; the attack arm (getControlpointPos) and the
// route arms are not ported. Settle: port moveToGoalPos with the waypoint lists @c47317b.
Vec3 SquadMember::defend_position(const Vec3 &p_goto, bool p_may_order) {
	const SquadArea *const area = squad_->squad_strategic_area_assignment();
	AIRandom *const random = squad_->services().random;
	const int side = side_ + 1;
	if (area == nullptr || random == nullptr || area->status(side) != 0) {
		patrol_.reset();
		redraw_ = false;
		return p_goto;
	}
	if (patrol_ && patrol_area_ != area->index()) {
		patrol_.reset();
	}
	const bool held = patrol_.has_value();
	if (held && !redraw_) {
		return *patrol_;
	}
	if (!p_may_order || !position_valid_ || !(distance_sq(p_goto, position_) > kReorderSq)) {
		return held ? *patrol_ : p_goto;
	}
	const SquadWorld *const world = squad_->services().world;
	Vec3 drawn{};
	// WHY: getDistances routes an area to itself as [itself], so a member already in its area reaches orderNormalBot's
	// one-object arm, findOrderPosition's spot, never the no-object arm's stay-put test.
	if (!area->randomize_position(side, kOrderSpread, *random, drawn)) {
		patrol_.reset();
		return p_goto;
	}
	for (int tries = 1; world != nullptr && !world->is_valid_position(drawn) && tries < kOrderTries; ++tries) {
		area->randomize_position(side, kOrderSpread, *random, drawn);
	}
	// STAND-IN: the spot is tested on the soldiers' map and falls back to its order position, where the pin uses the
	// member's vehicle number. Settle: a validity test per map in SquadWorld.
	const Vec3 spot = world == nullptr || world->is_valid_position(drawn) ? drawn : area->order_position(0);
	redraw_ = false;
	if (held && distance_sq(spot, *patrol_) <= kSameListSq) {
		return *patrol_;
	}
	patrol_area_ = area->index();
	patrol_ = spot;
	if (SquadPatrolCounts *const counts = squad_->services().patrol) {
		++counts->spots;
		counts->redraws += held ? 1u : 0u;
	}
	return *patrol_;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/WPMoveTo.cpp @c47317b (getUrgency of a last goal in an owned area: 0
// within the goal radius or inside the area, else the distance beyond the area's size against 1.5 radii squared).
float SquadMember::patrol_urgency() const {
	const SquadArea *const area = squad_->squad_strategic_area_assignment();
	if (!patrol_ || area == nullptr || !position_valid_) {
		return 1.0f;
	}
	const int side = side_ + 1;
	const float radius = std::ceil(area->size(side) * kOrderRadiusShare + 2.0f * vehicle_radius());
	const float radius_sq = radius * radius;
	float d_sq = distance_sq(*patrol_, position_);
	if (!(radius_sq <= d_sq) || area->inside(position_)) {
		return 0.0f;
	}
	d_sq -= area->size(side) * area->size(side);
	const float scaled = radius_sq * kGoalUrgencyScale;
	return std::clamp(d_sq / scaled, kGoalUrgencyFloor, 1.0f);
}

float SquadMember::vehicle_radius() const {
	const AiObject *const vehicle = player_->current_vehicle();
	const AiObjectPhysical *const physical = vehicle != nullptr ? vehicle->physical() : nullptr;
	if (physical == nullptr && seated(*player_)) {
		// INFERRED: a seat answers its vehicle's physical part, as orderNormalBot reads a seated bot's equipment's
		// radius unguarded. Settle: BF2's plug-ins on a seat's Information.
		return player_->seated_vehicle_radius();
	}
	return physical != nullptr ? physical->radius() : 0.0f;
}

}
