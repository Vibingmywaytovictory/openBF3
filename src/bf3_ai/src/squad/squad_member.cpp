// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp and AIBot/SquadCoordinator.cpp @c47317b (9 s path check,
// 0.01, 30 m formation distance, radius squared + 5, getValidSaPos)
#include "bf3/ai/squad/squad_member.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/behaviour/weapon_choice.h"
#include "bf3/ai/bot/communication_agent.h"
#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/ai/main/ai_random.h"

#include "bf3/ai/squad/squad_coordinator.h"
#include "bf3/ai/squad/squad_formation.h"
#include "bf3/ai/squad/squad_manager.h"
#include "bf3/ai/strategic/bot_spawner.h"

#include <cmath>

namespace bf3::ai {

namespace {

constexpr sim::Tick kPathCheckTicks = sim::seconds_to_ticks(9.0f);
constexpr float kGoalDisplacedSq = 0.01f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (update drops a path below urgency 0.5 or 4 m
// from its goal unmoved, a member orders beyond 8 m squared, WPMoveTo(radius, 60, 2), isSameWaypointList within 10 m).
constexpr float kDropPathUrgency = 0.5f;
constexpr float kUnmovedDropSq = 16.0f;
constexpr float kReorderSq = 8.0f;
constexpr float kStepRadius = 60.0f;
constexpr float kSameListSq = 100.0f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (moveWithFormation: a bot within sqrt(10) m of
// its slot is at the slot).
constexpr float kAtSlotSq = 10.0f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (getRandomAssistPos: ten draws, a 0.436 to
// 1.221 rad turn, four radii out; getAssistFiringSquadMember: a shooter within 75 m, a point beyond 0.001 squared).
constexpr int kAssistTries = 10;
constexpr float kAssistTurnBase = 0.436329991f;
constexpr float kAssistTurnRange = 0.785398006f;
constexpr float kAssistRadii = 4.0f;
constexpr float kAssistRangeSq = 5625.0f;
constexpr float kAssistFoundSq = 0.001f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (updateMemberPos: moved over 0.1 m since the last
// update).
constexpr float kMovedSq = 0.01f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (moveToGoalPos's aircraft arm, the 4 constants
// below).
constexpr float kAircraftAltitude = 70.0f;
constexpr float kAircraftRadius = 30.0f;
constexpr float kHelicopterAltitude = 20.0f;
constexpr float kHelicopterRadius = 5.0f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (avoidArtillery: five tries at the safe distance
// plus 5 m, the swing's random step in [0.6, 0.8) rad).
constexpr int kFleeTries = 4;
constexpr float kFleeMargin = 5.0f;
constexpr float kFleeSwingBase = 0.6f;
constexpr float kFleeSwingRange = 0.2f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (update's idle soldier: the medic keeps a heal
// weapon at no more than 95 % health, kit 3 its ammo weapon while his other ammunition is at most 90 %, slot 2).
constexpr int kAmmoKit = 3;
constexpr int kHealWeapon = int(WeaponType::Heal);
constexpr int kAmmoWeapon = int(WeaponType::Ammo);
constexpr float kMedicKeepHealth = 0.95f;
constexpr float kAmmoKeepShare = 0.9f;
constexpr int kPrimaryWeaponSlot = 2;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (acknowledgePosition's 2 s delay).
constexpr float kAcknowledgeDelay = 2.0f;

bool seated(const SquadPlayer &p_player) {
	const AiObject *const vehicle = p_player.current_vehicle();
	return vehicle != nullptr && vehicle != p_player.soldier();
}

bool same_waypoint_list(const WaypointList *p_current, const WPMoveTo &p_candidate) {
	if (p_current == nullptr || p_current->kind() != WaypointKind::MoveTo) {
		return false;
	}
	std::vector<Vec3> a;
	std::vector<Vec3> b;
	static_cast<const WPMoveTo *>(p_current)->coords(a);
	p_candidate.coords(b);
	if (a.empty() || a.size() != b.size()) {
		return false;
	}
	for (size_t i = 0; i < a.size(); ++i) {
		if (distance_sq(a[i], b[i]) > kSameListSq) {
			return false;
		}
	}
	return true;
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

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (reset: the per-round state, the position
// invalid, the idle and forced-path flags set, the artillery flag, the path check time and both goals cleared).
void SquadMember::reset() {
	position_valid_ = false;
	idle_ = true;
	force_path_ = true;
	avoiding_artillery_ = false;
	path_check_tick_ = 0;
	path_goal_ = {};
	ordered_ = {};
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (setHavePath writes the inverse into the flag
// setForcePathUpdate sets).
void SquadMember::set_have_path(bool p_have_path) {
	have_path_ = p_have_path;
	force_path_ = !p_have_path;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPIWIdle.cpp @c47317b (the idle wrapper sets the member idle
// when it is built and clears it when it is destroyed).
// INFERRED: the port's Idle behaviour's plan stands for the wrapped idle plan, so the flag follows its start and end.
// Settle: port the idle patterns' BAPIWIdle wrappers.
void SquadMember::follow_idle_plan() {
	const bool idle_plan = bot_ != nullptr && bot_->is_idle();
	if (idle_plan != idle_plan_) {
		idle_ = idle_plan;
		idle_plan_ = idle_plan;
	}
}

void SquadMember::update(sim::Tick p_tick) {
	update_member_pos();
	follow_idle_plan();
	if (p_tick > path_check_tick_ + kPathCheckTicks) {
		if (distance_sq(path_goal_, ordered_) > kGoalDisplacedSq) {
			set_have_path(false);
			path_goal_ = ordered_;
		} else if (bot_ != nullptr && position_valid_) {
			if (waypoint_urgency() < kDropPathUrgency) {
				set_have_path(false);
				if (squad_->in_defend_window() && waypoints_ != nullptr && squad_->services().patrol != nullptr) {
					++squad_->services().patrol->window_drops;
				}
			} else if (!moved_ && distance_sq(ordered_, position_) > kUnmovedDropSq) {
				set_have_path(false);
			}
		}
		path_check_tick_ = p_tick;
	}
	SquadArtillery *const artillery = squad_->services().artillery;
	Vec3 at{};
	if (bot_ != nullptr && player_->is_alive() && artillery != nullptr && position(at)) {
		sim::Tick since = 0;
		int striking = 0;
		if (is_mobile() && artillery->is_in_danger_zone(at, side_ + 1, since, striking)) {
			if (avoid_artillery(at, striking)) {
				// STAND-IN: the flight hands its bot the WPMoveTo's goal as a SquadGoal, as move_with_formation does.
				// Settle: as there, once bots take waypoint lists.
				SquadGoal goal;
				goal.kind = SquadGoalKind::SquadTarget;
				goal.position = waypoint_goal(flee_);
				goal.avoiding_artillery = true;
				hand_goal(goal);
				return;
			}
		} else {
			avoiding_artillery_ = false;
		}
	}
	if (bot_ != nullptr && !bot_->is_firing()) {
		switch_to_primary_weapon();
	}
	if (squad_->mission_status() == SquadMissionStatus::Issued) {
		SquadMember *member = squad_->squad_leader();
		if (member == nullptr || !member->player().is_alive() || member->player().is_man_down()) {
			member = this;
			if (!player_->is_alive() || player_->is_man_down()) {
				member = nullptr;
			}
		}
		if (member != nullptr) {
			SquadService *const engine = squad_->services().squads;
			const bool accepted = squad_->accept_mission(*member);
			if (engine != nullptr && accepted) {
				engine->accept_squad_order(squad_index_ + 1, *player_);
			} else if (engine != nullptr) {
				engine->decline_squad_order(squad_index_ + 1, *player_);
			}
		}
	}
	assist_member_ = nullptr;
	if (squad_->formation().is_in_formation(member_index_)) {
		move_with_formation();
	} else {
		move_without_formation();
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (moveToAssistSquadMember: without a path, a
// slot path to the point, typed by the assisted member's object).
void SquadMember::move_to_assist_squad_member(const SquadMember &p_member, const Vec3 &p_position) {
	if (have_path_) {
		return;
	}
	move_to_slot_pos(p_position, p_member);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (getRandomAssistPos: the shooter's direction
// turned to this member's side, four of his radii out plus a share of both diameters; zero when no draw is valid).
Vec3 SquadMember::random_assist_pos(
		const SquadMember &p_member, const Vec3 &p_position, const Vec3 &p_direction) const {
	Vec3 result{};
	AIRandom *const random = squad_->services().random;
	const Vec2 normal{ p_direction.z, -p_direction.x };
	const float radius = p_member.vehicle_radius();
	const float diameter = radius + radius;
	const float self_radius = vehicle_radius();
	const float range = self_radius + self_radius + diameter;
	Vec3 self{};
	if (!position(self) || random == nullptr) {
		return result;
	}
	for (int attempt = 0; attempt < kAssistTries; ++attempt) {
		float angle = random->next_float() * kAssistTurnRange + kAssistTurnBase;
		Vec2 toward{ self.x - p_position.x, self.z - p_position.z };
		normalize(toward);
		if (toward.x * normal.x + toward.y * normal.y > 0.0f) {
			angle = -angle;
		}
		const Vec3 rotated = rotate_xz(p_direction, angle);
		const Vec3 base{ radius * rotated.x * kAssistRadii + p_position.x,
			radius * rotated.y * kAssistRadii + p_position.y, radius * rotated.z * kAssistRadii + p_position.z };
		const float draw = random->next_float();
		const Vec3 candidate{ rotated.x * draw * range + base.x, rotated.y * draw * range + base.y,
			draw * rotated.z * range + base.z };
		if (valid_position(candidate)) {
			return candidate;
		}
	}
	return result;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (getAssistFiringSquadMember: a member who is
// not firing assists the closest other shooter within 75 m; a new one drops the path).
SquadMember *SquadMember::assist_firing_squad_member(Vec3 &r_position) {
	if (!squad_->any_firing() || squad_->is_firing(player_id_)) {
		return nullptr;
	}
	float distance_sq_to = 0.0f;
	SquadMember *const member = squad_->closest_firing_member(*this, distance_sq_to);
	if (member == nullptr || !(distance_sq_to < kAssistRangeSq)) {
		return nullptr;
	}
	if (assist_member_ != member) {
		have_path_ = false;
	}
	assist_member_ = member;
	Vec3 at{};
	if (member->position(at)) {
		r_position = random_assist_pos(*member, at, squad_->firing_dir(*member));
		if (!(r_position.x * r_position.x + r_position.y * r_position.y + r_position.z * r_position.z <
					kAssistFoundSq)) {
			return member;
		}
	}
	assist_member_ = nullptr;
	return nullptr;
}

bool SquadMember::avoid_artillery(const Vec3 &p_position, int p_side) {
	if (avoiding_artillery_) {
		return true;
	}
	SquadArtillery *const artillery = squad_->services().artillery;
	const WaypointAreas *const areas = squad_->services().waypoint_areas;
	AIRandom *const random = squad_->services().random;
	if (artillery == nullptr || areas == nullptr || random == nullptr || bot_ == nullptr) {
		return false;
	}
	const Vec3 target = artillery->target_position(p_side);
	Vec3 away{ p_position.x - target.x, p_position.y - target.y, p_position.z - target.z };
	normalize(away);
	const float radius = artillery->safe_distance() + kFleeMargin;
	Vec3 direction = away;
	Vec3 candidate{};
	float angle = 0.0f;
	bool found = false;
	for (int tries = 0; tries <= kFleeTries;) {
		candidate = Vec3{ radius * direction.x + target.x, radius * direction.y + target.y,
			radius * direction.z + target.z };
		if (valid_position(candidate)) {
			found = true;
			break;
		}
		++tries;
		if (0.0f < angle) {
			angle = (angle - (angle + angle)) - (random->next_float() * kFleeSwingRange + kFleeSwingBase);
		} else {
			angle = (angle + angle + angle) + (random->next_float() * kFleeSwingRange + kFleeSwingBase);
		}
		direction = rotate_xz(away, angle);
	}
	if (!found && !artillery->have_valid_flee_position(*this, candidate)) {
		return false;
	}
	have_path_ = true;
	avoiding_artillery_ = true;
	SquadOrderGoals goals;
	goals.emplace_back(candidate, -1);
	lay(waypoints_, std::make_unique<WPMoveTo>(0.0f, kStepRadius, goals, *areas));
	waypoints_area_ = -1;
	flee_ = candidate;
	if (found) {
		artillery->set_valid_flee_position(*this, candidate);
	}
	return true;
}

void SquadMember::switch_to_primary_weapon() {
	const InformationManager *const information = squad_->services().information;
	// STAND-IN: a bot's equipment lives in AIMain's Information pool, the squads' objects in another, so the squad
	// reads its soldier's handle (a seated bot's equipment is his vehicle). Settle: one Information pool for the AI.
	const AiObject *const soldier = seated(*player_) ? nullptr : player_->soldier();
	const uint32_t handle = soldier != nullptr ? soldier->information(side_ + 1) : kNoHandle;
	const Information *const info =
			information != nullptr && (handle & kHandleIndexMask) != 0 ? information->information(handle) : nullptr;
	const IPIArmament *const armament = info != nullptr ? info->armament() : nullptr;
	const WeaponInfoManager *const weapons = info != nullptr ? info->context().weapons : nullptr;
	// STAND-IN: a soldier without a physical part keeps his weapon; the pin reads the part unguarded.
	// Settle: every soldier Information carrying a physical part.
	if (info == nullptr || !info->is_of_type(InformationType::Soldier) || armament == nullptr || weapons == nullptr ||
			info->physical() == nullptr || armament->active_weapon() == -1) {
		return;
	}
	const WeaponInfo *const active = weapons->information(armament->weapon(armament->active_weapon()));
	if (active == nullptr) {
		return;
	}
	const IPIPhysical *const physical = info->physical();
	bool keep = false;
	if (player_->spawn_kit() == kKitMedic && active->weapon_type() == kHealWeapon &&
			!(physical->health() > kMedicKeepHealth)) {
		keep = true;
	} else {
		if (player_->spawn_kit() == kAmmoKit && active->weapon_type() == kAmmoWeapon) {
			float ratio = 1.0f;
			for (const uint32_t carried : armament->weapons()) {
				const WeaponInfo *const weapon = weapons->information(carried);
				if (weapon != nullptr && weapon->weapon_type() != kHealWeapon && weapon->weapon_type() != kAmmoWeapon &&
						weapon->ammo() != -1 && weapon->max_ammo() != 0) {
					ratio = (float(weapon->current_ammo()) / float(weapon->max_ammo())) * ratio;
				}
			}
			keep = ratio <= kAmmoKeepShare;
		}
		// WHY: the pin asks isFiring again here, inside the not-firing arm, so this clause never keeps a weapon.
		if (!keep && active->weapon_type() != kHealWeapon && active->weapon_type() != kAmmoWeapon &&
				bot_->is_firing()) {
			keep = true;
		}
	}
	// STAND-IN: a soldier carrying fewer than three weapons has no slot 2; the pin reads it unguarded.
	// Settle: BF3's soldier armament always filling slot 2.
	if (armament->weapons().size() <= size_t(kPrimaryWeaponSlot)) {
		return;
	}
	const WeaponInfo *const primary = weapons->information(armament->weapon(kPrimaryWeaponSlot));
	if (primary != nullptr && !keep && active != primary) {
		bot_->set_input(primary->weapon_activate(), 1.0f);
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (squadMemberKilled).
void SquadMember::squad_member_killed() {
	SquadFormation &formation = squad_->formation();
	if (formation.is_in_formation(member_index_)) {
		formation.leave_formation(member_index_);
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

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (isCloseToNonOwnedTarget(float, float): a status
// of 1 takes the second squared threshold, any other non-zero status the first, measured in the XZ plane).
bool SquadMember::is_close_to_non_owned_target(float p_other_distance_sq, float p_status_one_distance_sq) const {
	const SquadArea *const area = squad_->squad_strategic_area_assignment();
	if (squad_->mission_status() != SquadMissionStatus::Accepted || area == nullptr) {
		return false;
	}
	const int status = area->status(side_ + 1);
	if (status == 0 || !position_valid_) {
		return false;
	}
	const float limit = status == 1 ? p_status_one_distance_sq : p_other_distance_sq;
	const Vec3 &target = squad_->squad_goto_position();
	const float dx = position_.x - target.x;
	const float dz = position_.z - target.z;
	return limit > dx * dx + dz * dz;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (canDamageTarget: missing data permits it, man
// down refuses, else a type-0 weapon's strength above 0.1 against the target's type; air only for anti-aircraft).
bool SquadMember::can_damage_target(uint32_t p_target) const {
	if (bot_ == nullptr || p_target == kNoHandle) {
		return true;
	}
	if (player_->is_man_down()) {
		return false;
	}
	const InformationManager *const information = squad_->services().information;
	const Information *const target =
			information != nullptr && (p_target & kHandleIndexMask) != 0 ? information->information(p_target) : nullptr;
	if (target == nullptr || target->physical() == nullptr || !position_valid_) {
		return true;
	}
	const uint32_t handle = bot_->current_equipment();
	const Information *const equipment = (handle & kHandleIndexMask) != 0 ? information->information(handle) : nullptr;
	const IPIArmament *const armament = equipment != nullptr ? equipment->armament() : nullptr;
	const WeaponInfoManager *const weapons = equipment != nullptr ? equipment->context().weapons : nullptr;
	if (armament == nullptr || weapons == nullptr) {
		return true;
	}
	float strength = 0.0f;
	if (armament->is_anti_aircraft() != 0 || !target->is_of_type(InformationType::Air)) {
		for (const uint32_t carried : armament->weapons()) {
			const WeaponInfo *const weapon = weapons->information(carried);
			if (weapon != nullptr && weapon->weapon_type() == 0) {
				strength = std::max(strength, float(weapon->strength(target->physical()->strength_type())));
			}
		}
	}
	return strength > 0.1f;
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

// INFERRED: a soldier on foot carries the pin's unit and mobile parts, as is_mobile reads him. Settle: BF2's plug-ins
// on a soldier's Information.
// STAND-IN: only a control point's area lets a member leave, as a TDM spawn cluster's has no route arm and would park
// him on its position. Settle: give spawn-cluster areas their route arm.
bool SquadMember::is_allowed_in_formation() const {
	if (!player_->is_alive() || player_->is_man_down()) {
		return false;
	}
	const AiObject *const vehicle = player_->current_vehicle();
	if (vehicle == nullptr || vehicle != player_->soldier()) {
		return false;
	}
	const SquadArea *const area = squad_->squad_strategic_area_assignment();
	if (squad_->mission_status() == SquadMissionStatus::Accepted && area != nullptr && area->is_control_point()) {
		Vec3 goal = squad_->squad_goto_position();
		valid_sa_pos(goal);
		if (position_valid_ && distance_sq(goal, position_) < formation_distance_sq_) {
			return false;
		}
	}
	return true;
}

// INFERRED: a seat's position is its vehicle's, the pin's primary object's position. Settle: BF2's seat Information.
void SquadMember::update_member_pos() {
	const AiObject *const vehicle = player_->current_vehicle();
	position_valid_ = false;
	moved_ = false;
	if (vehicle == nullptr) {
		return;
	}
	const Vec3 last = position_;
	position_ = vehicle->position();
	position_valid_ = true;
	moved_ = distance_sq(last, position_) > kMovedSq;
}

bool SquadMember::is_mobile() const {
	const AiObject *const vehicle = player_->current_vehicle();
	if (vehicle == nullptr || !player_->is_alive() || player_->is_man_down()) {
		return false;
	}
	// INFERRED: a seat answers its vehicle's mobile part and a soldier on foot is mobile, as BF2's soldier Information
	// carries a mobile plug-in. Settle: BF2's plug-ins on a seat's and a soldier's Information.
	return vehicle->mobile() != nullptr || seated(*player_) || vehicle == player_->soldier();
}

void SquadMember::hand_goal(const SquadGoal &p_goal) {
	goal_ = p_goal;
	if (bot_ != nullptr) {
		bot_->set_squad_goal(p_goal);
	}
}

// STAND-IN: a member hands its bot a SquadGoal, the front of its WPMoveTo or, following, its live slot, where BF2 hands
// the bot the waypoint list moveToSlotPos laid. Settle: BF2's BBMoveTo on the member's list and BAPIWIdle in the bots.
void SquadMember::move_with_formation() {
	const SquadFormation &formation = squad_->formation();
	Vec3 slot{};
	if (!formation.slot_world_position(member_index_, slot)) {
		return;
	}
	const float slot_distance_sq = distance_sq(slot, position_);
	const AiObject *const vehicle = player_->current_vehicle();
	const AiObjectMobile *const mobile = vehicle != nullptr ? vehicle->mobile() : nullptr;
	// STAND-IN: a member whose object has no mobile part keeps a zero speed; the pin reads the part unguarded.
	// Settle: every member's Information carrying a mobile part.
	max_speed_ = mobile != nullptr ? mobile->max_speed() : 0.0f;
	estimated_arrival_ = float(double(slot_distance_sq) / double(max_speed_));
	if (bot_ == nullptr) {
		return;
	}
	// STAND-IN: arriving at the slot keeps the member's path where the pin drops it, as a re-order redraws the port's
	// defend patrol spot. Settle: one waypoint list per bot, so a re-order keeps the same list.
	if (slot_distance_sq <= kAtSlotSq) {
		at_slot_ = true;
	} else {
		at_slot_ = false;
	}
	SquadGoal goal;
	if (formation.squad_member_index_at_slot(0) == member_index_) {
		const bool mission = squad_->mission_status() == SquadMissionStatus::Accepted;
		if (mission && formation.should_squad_move_out()) {
			max_speed_ = formation.formation_max_speed();
			Vec3 target = squad_->squad_goto_position();
			valid_sa_pos(target);
			if (!have_path_ && distance_sq(target, position_) > kReorderSq) {
				move_to_goal_pos();
			}
		} else if (!have_path_) {
			const SquadStrategy *const strategy = squad_->services().strategy;
			if (strategy != nullptr && strategy->is_player_commander(side_ + 1)) {
				move_to_goal_pos();
			}
		}
		if (mission) {
			goal.kind = SquadGoalKind::SquadTarget;
			goal.position = waypoint_goal(squad_->squad_goto_position());
		}
		goal.max_speed = formation.formation_max_speed();
		goal.wait_for_members = !formation.should_squad_move_out();
	} else {
		if (idle_ || force_path_) {
			force_path_ = false;
			move_to_slot_pos(slot, *this);
		}
		goal.kind = SquadGoalKind::Slot;
		goal.position = slot;
	}
	hand_goal(goal);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (moveToSlotPos: a one-goal WPMoveTo(0, 60) on the
// ground, an aircraft's WPAltitudeMoveTo as in moveToGoalPos, typed by the given member's object).
// STAND-IN: the slot path is the member's own record beside its order list, where BF2's bot follows the one list this
// replaces. Settle: BF2's BBMoveTo on the member's waypoint list, so bots take one list.
// WHY: the pin samples the terrain under the slot at its (x, y), not (x, z), and so does this port.
void SquadMember::move_to_slot_pos(const Vec3 &p_position, const SquadMember &p_dimensions) {
	have_path_ = true;
	ordered_ = p_position;
	if (SquadPatrolCounts *const counts = squad_->services().patrol) {
		++counts->slot_paths;
	}
	if (!p_dimensions.is_of_type(InformationType::Air)) {
		const WaypointAreas *const areas = squad_->services().waypoint_areas;
		if (areas == nullptr) {
			lay(slot_waypoints_, nullptr);
			return;
		}
		SquadOrderGoals goals;
		goals.emplace_back(p_position, -1);
		lay(slot_waypoints_, std::make_unique<WPMoveTo>(0.0f, kStepRadius, goals, *areas));
		return;
	}
	const bool helicopter = p_dimensions.is_of_type(InformationType::Helicopter);
	const float altitude = helicopter ? kHelicopterAltitude : kAircraftAltitude;
	const float radius = helicopter ? kHelicopterRadius : kAircraftRadius;
	const SquadWorld *const world = squad_->services().world;
	Vec3 raised = p_position;
	raised.y = (world != nullptr ? world->terrain_altitude(p_position.x, p_position.y) : 0.0f) + altitude;
	lay(slot_waypoints_, std::make_unique<WPAltitudeMoveTo>(radius, radius, altitude, std::vector<Vec3>{ raised }));
}

void SquadMember::move_without_formation() {
	if (bot_ == nullptr || !player_->is_alive()) {
		return;
	}
	const SquadStrategy *const strategy = squad_->services().strategy;
	const bool commanded = strategy != nullptr && strategy->is_player_commander(side_ + 1);
	const bool mission = squad_->mission_status() == SquadMissionStatus::Accepted;
	if (!have_path_) {
		if (mission && distance_sq(squad_->squad_goto_position(), position_) > kReorderSq) {
			move_to_goal_pos();
		} else if (commanded) {
			move_to_goal_pos();
		}
	}
	SquadGoal goal;
	if (mission) {
		goal.kind = SquadGoalKind::SquadTarget;
		goal.position = waypoint_goal(squad_->squad_goto_position());
	}
	hand_goal(goal);
}

// INFERRED: the strategic object closest to the squad's goto position is its assigned area, whose order position the
// goto is. Settle: getClosestObject over BF3's strategic areas.
bool SquadMember::valid_sa_pos(Vec3 &r_position) const {
	const SquadArea *const area = squad_->squad_strategic_area_assignment();
	if (area == nullptr || !is_mobile()) {
		return false;
	}
	r_position = area->order_position(player_->vehicle_number());
	return true;
}

bool SquadMember::valid_sa_pos(const SquadArea &p_area, Vec3 &r_position) const {
	if (!is_mobile()) {
		return false;
	}
	r_position = p_area.order_position(player_->vehicle_number());
	return true;
}

bool SquadMember::valid_position(const Vec3 &p_position) const {
	const SquadWorld *const world = squad_->services().world;
	return world == nullptr || world->is_valid_position_on(p_position, player_->vehicle_number());
}

// STAND-IN: a bot's equipment lives in AIMain's Information pool, the squads' objects in another, so the squads read
// the member's current object where the pin reads the bot's equipment. Settle: one Information pool for the AI.
const Information *SquadMember::object_information() const {
	const AiObject *const vehicle = player_->current_vehicle();
	const InformationManager *const information = squad_->services().information;
	if (vehicle == nullptr || information == nullptr) {
		return nullptr;
	}
	const uint32_t handle = vehicle->information(side_ + 1);
	return (handle & kHandleIndexMask) != 0 ? information->information(handle) : nullptr;
}

bool SquadMember::is_of_type(InformationType p_type) const {
	const AiObject *const vehicle = player_->current_vehicle();
	const InformationManager *const information = squad_->services().information;
	if (vehicle == nullptr || information == nullptr) {
		return false;
	}
	const uint32_t handle = vehicle->information(side_ + 1);
	const Information *const info = (handle & kHandleIndexMask) != 0 ? information->information(handle) : nullptr;
	return info != nullptr && info->is_of_type(p_type);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (moveToGoalPos's follow-the-leader arm: a ground
// member follows to the leader's goto position, snapped to the order position of the closest area holding it).
bool SquadMember::follow_squad_leader() {
	if (is_of_type(InformationType::Air) || !squad_->formation().should_leave_squad_leader() ||
			squad_->is_squad_close_to_non_owned_target()) {
		return false;
	}
	const SquadArea *const area = squad_->squad_strategic_area_assignment();
	Vec3 goal = squad_->squad_leader_goto_position();
	if (area != nullptr && area->inside(goal)) {
		return false;
	}
	if (area != nullptr) {
		const SquadStrategy *const strategy = squad_->services().strategy;
		const SquadArea *const closest = strategy != nullptr ? strategy->closest_area(goal, side_ + 1) : nullptr;
		if (closest != nullptr && closest->inside(goal)) {
			valid_sa_pos(*closest, goal);
		}
	}
	const WaypointAreas *const areas = squad_->services().waypoint_areas;
	if (areas == nullptr || !valid_position(goal)) {
		acknowledge_position(kRadioPositionUnreachable);
		return false;
	}
	have_path_ = true;
	SquadOrderGoals goals;
	goals.emplace_back(goal, -1);
	lay(waypoints_, std::make_unique<WPMoveTo>(0.0f, kStepRadius, goals, *areas));
	waypoints_area_ = -1;
	ordered_ = goal;
	acknowledge_position(kRadioPositionAcknowledged);
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (moveToGoalPos's aircraft arm: a WPAltitudeMoveTo
// at the terrain height under the goal plus 70 m and radius 30 m, a helicopter's 20 m and 5 m; no path flag).
void SquadMember::fly_to(const Vec3 &p_goal) {
	const bool helicopter = is_of_type(InformationType::Helicopter);
	const float altitude = helicopter ? kHelicopterAltitude : kAircraftAltitude;
	const float radius = helicopter ? kHelicopterRadius : kAircraftRadius;
	const SquadWorld *const world = squad_->services().world;
	Vec3 raised = p_goal;
	raised.y = (world != nullptr ? world->terrain_altitude(p_goal.x, p_goal.z) : 0.0f) + altitude;
	lay(waypoints_, std::make_unique<WPAltitudeMoveTo>(radius, radius, altitude, std::vector<Vec3>{ raised }));
	waypoints_area_ = -1;
	ordered_ = p_goal;
	acknowledge_position(kRadioPositionAcknowledged);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (acknowledgePosition: a bot tells the squad once
// per order, 2 s after it, as the roger-that flag allows).
void SquadMember::acknowledge_position(int p_message) {
	if (!squad_->roger_that_position_message() || bot_ == nullptr) {
		return;
	}
	if (CommunicationAgent *const radio = bot_->communication()) {
		radio->enqueue_radio_message(p_message, kRadioChannelSquad, kRadioSquadPriority, kAcknowledgeDelay, 0,
				double(squad_->last_update()) * double(sim::kTickSeconds));
	}
	squad_->set_roger_that_position_message(false);
}

void SquadMember::move_to_goal_pos() {
	if (!is_mobile() || squad_->mission_status() != SquadMissionStatus::Accepted || bot_ == nullptr) {
		return;
	}
	if (follow_squad_leader()) {
		return;
	}
	const SquadArea *const area = squad_->squad_strategic_area_assignment();
	const SquadServices &services = squad_->services();
	const int side = side_ + 1;
	const int map = player_->vehicle_number();
	Vec3 goal = squad_->squad_goto_position();
	valid_sa_pos(goal);
	if (is_of_type(InformationType::Air)) {
		fly_to(goal);
		return;
	}
	if (!valid_position(goal)) {
		acknowledge_position(kRadioPositionUnreachable);
		return;
	}
	have_path_ = true;
	SquadOrderGoals goals;
	float radius = 0.0f;
	SquadOrderRequest request;
	request.side = side;
	request.from_area = services.strategy != nullptr ? services.strategy->bot_current_area(player_id_, side) : -1;
	request.goal = goal;
	request.position = position_;
	request.map = map;
	request.diameter = vehicle_radius() + vehicle_radius();
	const bool routed = area != nullptr && services.random != nullptr &&
			area->order_goals(request, *services.random, goals, radius);
	if (squad_->in_defend_window() && area != nullptr && request.from_area == area->index() &&
			services.patrol != nullptr) {
		++services.patrol->window_orders;
		services.patrol->window_spots += routed && goals.size() == 1 && area->inside(goals.front().first) ? 1u : 0u;
	}
	if (!routed) {
		goals.clear();
		goals.emplace_back(goal, -1);
		if (set_waypoints(goals, 0.0f)) {
			ordered_ = goal;
			if (area == nullptr) {
				acknowledge_position(kRadioPositionAcknowledged);
			}
		}
		return;
	}
	if (services.patrol != nullptr) {
		++services.patrol->routed;
	}
	goal.y = area->height();
	ordered_ = goal;
	set_waypoints(goals, radius);
	acknowledge_position(kRadioPositionAcknowledged);
}

bool SquadMember::set_waypoints(const SquadOrderGoals &p_goals, float p_radius) {
	const WaypointAreas *const areas = squad_->services().waypoint_areas;
	if (areas == nullptr) {
		return false;
	}
	auto candidate = std::make_unique<WPMoveTo>(p_radius, kStepRadius, p_goals, *areas);
	const bool same = same_waypoint_list(followed_waypoints(), *candidate);
	const SquadArea *const area = squad_->squad_strategic_area_assignment();
	const bool defending = area != nullptr && area->status(side_ + 1) == 0 && squad_->order() == SquadOrder::Defend;
	if (defending && !same && squad_->services().patrol != nullptr) {
		SquadPatrolCounts &counts = *squad_->services().patrol;
		++counts.spots;
		counts.redraws += waypoints_ != nullptr && waypoints_area_ == area->index() ? 1u : 0u;
		counts.outside_spots += squad_->in_defend_window() ? 0u : 1u;
	}
	if (same) {
		return false;
	}
	lay(waypoints_, std::move(candidate));
	waypoints_area_ = area != nullptr ? area->index() : -1;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (every list the member lays is its bot's one
// waypoint list, through setWaypoints).
// STAND-IN: the member keeps its order and slot lists as its own records and its bot follows the last one laid, where
// the pin's bot owns the one list. Settle: SquadMember's SquadGoal and record readers moved onto the bot's list.
void SquadMember::lay(std::unique_ptr<WaypointList> &r_record, std::unique_ptr<WaypointList> p_list) {
	if (bot_ != nullptr && (p_list != nullptr || bot_->waypoints() == r_record.get())) {
		bot_->set_waypoints(p_list.get());
	}
	r_record = std::move(p_list);
}

// WHY: a SquadBot that keeps no list of its own is followed through the member's order record.
WaypointList *SquadMember::followed_waypoints() const {
	WaypointList *const list = bot_ != nullptr ? bot_->waypoints() : nullptr;
	return list != nullptr ? list : waypoints_.get();
}

void SquadMember::detach_bot() {
	if (bot_ != nullptr) {
		bot_->set_waypoints(nullptr);
		bot_->set_squad_member(nullptr);
	}
	bot_ = nullptr;
}

WaypointBot SquadMember::waypoint_bot() const {
	WaypointBot bot;
	bot.side = side_ + 1;
	bot.smallest_radius = vehicle_radius();
	return bot;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SquadMember.cpp @c47317b (update's path check reads the bot's own
// waypoint list).
float SquadMember::waypoint_urgency() {
	WaypointList *const list = followed_waypoints();
	if (list == nullptr) {
		return 0.0f;
	}
	return list->urgency(position_, waypoint_bot());
}

Vec3 SquadMember::waypoint_goal(const Vec3 &p_fallback) {
	Vec3 out = p_fallback;
	if (waypoints_ != nullptr && position_valid_) {
		waypoints_->urgency(position_, waypoint_bot());
		waypoints_->goal_point(out);
	}
	return out;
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
