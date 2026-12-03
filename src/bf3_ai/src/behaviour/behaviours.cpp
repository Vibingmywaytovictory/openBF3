// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BotBehaviour.cpp, BBFireInfantery.cpp, BBMedicAssist.cpp and
// BBRandom.cpp, and AIBotBehaviourPattern/BBPRandom.cpp @c47317b
#include "bf3/ai/behaviour/behaviours.h"

#include "bf3/ai/bot/bot_main.h"
#include "bf3/ai/interpreter/bot_plan.h"
#include "bf3/ai/squad/squad_coordinator.h"
#include "bf3/ai/squad/squad_member.h"
#include "bf3/ai/squad/squad_world.h"

#include <algorithm>
#include <cmath>

namespace bf3::ai {

namespace {

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBMoveTo.cpp @c47317b (calculateUrgency's artillery urgency).
constexpr float kAvoidArtilleryUrgency = 1000.0f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBRandom.cpp @c47317b (the grenade urgency 1000, the warning
// dropped 5 s after the grenade's time, the pattern initiated from 0.001).
constexpr float kGrenadeUrgency = 1000.0f;
constexpr float kGrenadeWarningLinger = 5.0f;
constexpr float kInitiateUrgency = 0.001f;

using core::KeyDef;
using core::KeyKind;

// STAND-IN: the fire and cover situation values below are hand-picked; BF2's come from its behaviour patterns.
// Settle: port BBPFireInfantery's and BBPTakeCoverInfantry's urgencies.
constexpr float kFireThrowing = 1.0f;
constexpr float kFireSight = 0.55f;
constexpr float kFireThrow = 0.4f;
constexpr float kFireBlind = 0.3f;
constexpr float kCoverHold = 1.0f;
constexpr float kCoverWait = 0.9f;
constexpr float kCoverStart = 0.8f;

#define BF3_BB_FIELD(f) [](BehaviourTuning &t) -> void * { return &t.f; }

const KeyDef<BehaviourTuning> kKeys[] = {
	{ "bb.squad_far_m", KeyKind::Float, 1.0, 1000.0, BF3_BB_FIELD(squad_far_m) },
	{ "bb.squad_arrive_m", KeyKind::Float, 0.1, 100.0, BF3_BB_FIELD(squad_arrive_m) },
	{ "bb.mission_arrive_m", KeyKind::Float, 0.1, 1000.0, BF3_BB_FIELD(mission_arrive_m) },
	{ "bb.hunt_near_m", KeyKind::Float, 0.0, 1000.0, BF3_BB_FIELD(hunt_near_m) },
	{ "bb.assist_radius_m", KeyKind::Float, 0.0, 1000.0, BF3_BB_FIELD(assist_radius_m) },
	{ "bb.assist_below_hp", KeyKind::Float, 0.0, 1000.0, BF3_BB_FIELD(assist_below_hp) },
	{ "bb.call_below_hp", KeyKind::Float, 0.0, 1000.0, BF3_BB_FIELD(call_below_hp) },
	{ "bb.call_radius_m", KeyKind::Float, 0.0, 1000.0, BF3_BB_FIELD(call_radius_m) },
	{ "bb.call_s", KeyKind::Float, 0.1, 600.0, BF3_BB_FIELD(call_s) },
	{ "bb.assist_s", KeyKind::Float, 0.1, 600.0, BF3_BB_FIELD(assist_s) },
	{ "bb.rethrow_s", KeyKind::Float, 0.0, 600.0, BF3_BB_FIELD(rethrow_s) },
	{ "bb.throw_m", KeyKind::Float, 0.5, 50.0, BF3_BB_FIELD(throw_m) },
	{ "bb.resupply_used_mags", KeyKind::U32, 0, 100, BF3_BB_FIELD(resupply_used_mags) },
	{ "bb.order_detour_m", KeyKind::Float, 0.0, 1000.0, BF3_BB_FIELD(order_detour_m) },
};

#undef BF3_BB_FIELD

PlanArgs move_args(MoveGoal p_goal, const Vec3 &p_point = {}) {
	PlanArgs a;
	a.move = p_goal;
	a.point = p_point;
	return a;
}

PlanArgs object_args(ObjectGoal p_object) {
	PlanArgs a;
	a.object = p_object;
	return a;
}

PlanArgs pose_args(PoseRequest p_pose) {
	PlanArgs a;
	a.pose = p_pose;
	return a;
}

PlanArgs trigger_args(TriggerKind p_trigger) {
	PlanArgs a;
	a.trigger = p_trigger;
	return a;
}

PlanArgs sense_args(SenseFocus p_focus) {
	PlanArgs a;
	a.focus = p_focus;
	return a;
}

}

std::string_view infantry_behaviour_kind(InfantryBehaviour p_behaviour) {
	switch (p_behaviour) {
		case InfantryBehaviour::Revive:
			return "BBRevive";
		case InfantryBehaviour::FireInfantery:
			return "BBFireInfantery";
		case InfantryBehaviour::TakeCoverInfantry:
			return "BBTakeCoverInfantry";
		case InfantryBehaviour::Avoid:
			return "BBAvoid";
		case InfantryBehaviour::MoveTo:
			return "BBMoveTo";
		case InfantryBehaviour::Random:
			return "BBRandom";
		case InfantryBehaviour::Idle:
			return "BBIdle";
		case InfantryBehaviour::MedicAssist:
			return "BBMedicAssist";
		case InfantryBehaviour::CallForMedic:
			return "BBCallForMedic";
		case InfantryBehaviour::Resupply:
			return "BBResupply";
		case InfantryBehaviour::Change:
			return "BBChange";
	}
	return "?";
}

bool is_behaviour_key(std::string_view p_key) {
	return p_key.substr(0, kBehaviourSettingsPrefix.size()) == kBehaviourSettingsPrefix;
}

core::KeyOutcome parse_behaviour_setting(std::string_view p_key, std::string_view p_value, BehaviourTuning &r_tuning) {
	const auto key = std::find_if(std::begin(kKeys), std::end(kKeys),
			[&](const KeyDef<BehaviourTuning> &p_def) { return p_def.name == p_key; });
	if (key == std::end(kKeys)) {
		return { core::KeyFault::UnknownKey };
	}
	BehaviourTuning scratch = r_tuning;
	const core::KeyOutcome outcome = core::parse_key_value(*key, p_value, scratch);
	if (outcome.fault == core::KeyFault::None) {
		r_tuning = scratch;
	}
	return outcome;
}

std::string format_behaviour_tuning(const BehaviourTuning &p_tuning) {
	return core::format_key_values(p_tuning, std::span<const KeyDef<BehaviourTuning>>(kKeys));
}

BotBehaviour::BotBehaviour(InfantryBehaviour p_kind, const UrgeCurve &p_curve, InfantryBody &r_body) :
		kind_(p_kind), curve_(p_curve), body_(r_body) {}

float BotBehaviour::urgency(Bot *) {
	return urgency_;
}

float BotBehaviour::active_urgency(Bot *) {
	return active_urgency_;
}

float BotBehaviour::update_active_urgency(Bot *) {
	active_urgency_ = urgency_;
	return active_urgency_;
}

bool BotBehaviour::has_changed_target(Bot *) {
	return target_changed_;
}

bool BotBehaviour::quotient_changed(Bot *, float p_low, float p_high) {
	if (active_urgency_ == 0.0f) {
		return urgency_ > 0.0f;
	}
	if (urgency_ == 0.0f) {
		return true;
	}
	const float quotient = urgency_ / active_urgency_;
	return p_low > quotient || quotient > p_high;
}

bool BotBehaviour::has_changed(Bot *p_bot, float p_low, float p_high) {
	return has_changed_target(p_bot) && quotient_changed(p_bot, p_low, p_high);
}

void BotBehaviour::reset(Bot *) {
	situation_ = 0.0f;
	urgency_ = 0.0f;
	active_urgency_ = 1e-4f;
	target_changed_ = true;
	target_ = 0;
	refused_tick_ = UINT32_MAX;
}

// STAND-IN: urgency is the situation times the modifier, a stand-in for each BF2 behaviour's own calculateUrgency.
// Settle: follow the calculateUrgency bodies of AIBotBehaviour/BB*.cpp @c47317b.
float BotBehaviour::calculate_urgency(Bot *, float p_modifier) {
	situation_ = refused_tick_ == body_.tick() ? 0.0f : situation();
	const float u = situation_ > 0.0f ? situation_ * p_modifier : 0.0f;
	urgency_ = u > 0.0f ? u : 0.0f;
	target_changed_ = target() != target_;
	target_ = target();
	return urgency_;
}

// STAND-IN: the infantry behaviours' situations and plans below are openBF3's own over the host body's senses, where
// BF2's come from behaviour patterns and sensing agents. Settle: port the AIBotBehaviourPattern plans.
float BBRevive::situation() {
	return body_.senses().revive_target ? 1.0f : 0.0f;
}

bool BBRevive::plan(BotPlan &r_script, bool) {
	r_script.clear(InfantryActivity::Revive);
	r_script.add(BAPStatementType::MoveToObject, object_args(ObjectGoal::Corpse));
	r_script.add(BAPStatementType::SoldierPose, pose_args(PoseRequest::NearCorpse));
	r_script.add(BAPStatementType::Trigger, trigger_args(TriggerKind::Defib));
	return true;
}

float BBFireInfantery::situation() {
	const InfantrySenses &s = body_.senses();
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBFire.cpp @c47317b, calculateUrgency: a vehicle seat's
	// urgency is DS(2 x the best target's score), the host's choose_seat_fire.
	if (s.seated) {
		const float urgency = body_.seat_fire().urgency;
		mode_ = urgency > 0.0f ? Mode::Seat : Mode::None;
		return urgency;
	}
	if (s.grenade_running) {
		mode_ = Mode::Throwing;
		return kFireThrowing;
	}
	if (s.enemy_visible) {
		mode_ = Mode::Sight;
		return kFireSight;
	}
	if (s.vehicle_visible) {
		mode_ = Mode::Vehicle;
		return kFireSight;
	}
	if (body_.can_throw_grenade()) {
		mode_ = Mode::Throw;
		return kFireThrow;
	}
	if (s.blind_fire) {
		mode_ = Mode::Blind;
		return kFireBlind;
	}
	mode_ = Mode::None;
	return 0.0f;
}

bool BBFireInfantery::plan(BotPlan &r_script, bool) {
	switch (mode_) {
		case Mode::Throw:
			if (!body_.throw_grenade()) {
				return false;
			}
			[[fallthrough]];
		case Mode::Throwing:
			r_script.clear(InfantryActivity::Grenade);
			r_script.add(BAPStatementType::Trigger, trigger_args(TriggerKind::Grenade));
			return true;
		case Mode::Sight:
			r_script.clear(InfantryActivity::Fight);
			r_script.add(BAPStatementType::Sense, sense_args(SenseFocus::Target));
			r_script.add(BAPStatementType::Trigger, trigger_args(TriggerKind::Aimed));
			r_script.add(BAPStatementType::MoveToObject, object_args(ObjectGoal::Target));
			// STAND-IN: only the plan on a seen soldier is wrapped, as the host names no other fire target's
			// Information. Settle: BBPFireInfantery's BAPIWFire on every fire plan's target.
			r_script.fire_on(body_.target_information());
			return true;
		case Mode::Vehicle:
			r_script.clear(InfantryActivity::Fight);
			r_script.add(BAPStatementType::Sense, sense_args(SenseFocus::Vehicle));
			r_script.add(BAPStatementType::Trigger, trigger_args(TriggerKind::VehicleWeapon));
			r_script.add(BAPStatementType::MoveToObject, object_args(ObjectGoal::Vehicle));
			return true;
		case Mode::Seat:
			r_script.clear(InfantryActivity::Fight);
			r_script.add(BAPStatementType::Sense, sense_args(SenseFocus::SeatTarget));
			r_script.add(BAPStatementType::Trigger, trigger_args(TriggerKind::SeatWeapon));
			return true;
		case Mode::Blind:
			r_script.clear(InfantryActivity::Fight);
			r_script.add(BAPStatementType::Sense, sense_args(SenseFocus::BlindPoint));
			r_script.add(BAPStatementType::Trigger, trigger_args(TriggerKind::Blind));
			return true;
		case Mode::None:
			break;
	}
	return false;
}

void BBTakeCoverInfantry::reset(Bot *p_bot) {
	BotBehaviour::reset(p_bot);
	phase_ = Phase::None;
	want_ = Want::None;
}

float BBTakeCoverInfantry::situation() {
	const InfantrySenses &s = body_.senses();
	want_ = Want::None;
	if (phase_ != Phase::None && body_.cover_recovered(phase_ == Phase::Wait)) {
		phase_ = Phase::None;
	}
	if (phase_ == Phase::Move && !s.enemy_visible && body_.cover_cleared()) {
		want_ = Want::WaitFromMove;
		return kCoverHold;
	}
	if (phase_ == Phase::Move && body_.cover_running() && s.low_health) {
		want_ = Want::Move;
		return kCoverHold;
	}
	if (phase_ == Phase::Wait && !s.enemy_visible && !s.shot_at) {
		want_ = Want::Wait;
		return kCoverWait;
	}
	if (phase_ == Phase::None && s.low_health && (s.enemy_visible || s.shot_at) && s.navigable) {
		want_ = Want::Start;
		return kCoverStart;
	}
	return 0.0f;
}

bool BBTakeCoverInfantry::plan(BotPlan &r_script, bool) {
	switch (want_) {
		case Want::Start:
			if (!body_.take_cover()) {
				return false;
			}
			[[fallthrough]];
		case Want::Move:
			phase_ = Phase::Move;
			r_script.clear(InfantryActivity::Retreat);
			r_script.add(BAPStatementType::MoveTo, move_args(MoveGoal::Cover));
			return true;
		case Want::WaitFromMove:
			body_.wait_in_cover();
			[[fallthrough]];
		case Want::Wait:
			phase_ = Phase::Wait;
			r_script.clear(InfantryActivity::RegenWait);
			r_script.add(BAPStatementType::SoldierPose, pose_args(PoseRequest::Crouch));
			r_script.add(BAPStatementType::Sense, sense_args(SenseFocus::Threat));
			r_script.add(BAPStatementType::Sense, sense_args(SenseFocus::ShotOrigin));
			return true;
		case Want::None:
			break;
	}
	return false;
}

float BBAvoid::situation() {
	const InfantrySenses &s = body_.senses();
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBAvoid.cpp @c47317b: calculateUrgency scores only a soldier.
	if (s.seated) {
		return 0.0f;
	}
	return s.shot_at && !s.enemy_visible ? 1.0f : 0.0f;
}

bool BBAvoid::plan(BotPlan &r_script, bool) {
	const bool hunt = body_.senses().hunt_target;
	r_script.clear(hunt ? InfantryActivity::Hunt : InfantryActivity::Roam);
	r_script.add(BAPStatementType::MoveTo, move_args(hunt ? MoveGoal::Hunt : MoveGoal::Roam));
	r_script.add(BAPStatementType::Sense, sense_args(SenseFocus::ShotOrigin));
	return true;
}

float BBMoveTo::situation() {
	squad_ = false;
	hold_ = false;
	list_ = false;
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBMoveTo.cpp @c47317b (a squad member avoiding artillery
	// inside its danger zone moves first).
	if (goal_.avoiding_artillery) {
		squad_ = true;
		return kAvoidArtilleryUrgency;
	}
	// STAND-IN: only a bot with no squad goal and no order scores its waypoint list's urgency, as BBMoveTo.cpp
	// @c47317b, without the order weight or move inclination. Settle: port BBMoveTo::calculateUrgency for every bot.
	if (goal_.kind == SquadGoalKind::None && ordered_ != int(InfantryBehaviour::MoveTo)) {
		WaypointList *const waypoints = bot_.waypoints();
		const float urgency = waypoints->urgency(body_.position(), bot_.waypoint_bot());
		if (!(urgency > 0.0f) || waypoints->error() || !waypoints->goal_point(list_goal_)) {
			return 0.0f;
		}
		list_ = true;
		// STAND-IN: a new goal on the list is a new target here, where the pin's plan clears the list's changed flag.
		// Settle: port BBPGotoWaypointSoldier's plans.
		if (waypoints->changed()) {
			waypoints->clear_changed();
			++list_serial_;
		}
		return urgency;
	}
	const SquadMember *const member = bot_.squad_member();
	const bool mission = member != nullptr && member->squad().mission_status() == SquadMissionStatus::Accepted;
	// STAND-IN: openBF3's hunt urges only a bot whose squad holds an accepted mission; BBMoveTo.cpp @c47317b has no
	// hunt, so a member of a squad without one idles. Settle: port BBMoveTo::calculateUrgency for every bot.
	float x = mission && body_.senses().hunt_target ? 1.0f : 0.0f;
	const bool goal =
			goal_.kind != SquadGoalKind::None && std::isfinite(goal_.position.x) && std::isfinite(goal_.position.z);
	const bool waiting = goal_.kind == SquadGoalKind::SquadTarget && goal_.wait_for_members;
	const bool in_formation = goal_.kind != SquadGoalKind::Slot ||
			(goal && distance(body_.position(), goal_.position) <= tuning_.squad_far_m);
	if (body_.senses().hunt_near && in_formation) {
		return x;
	}
	if (ordered_ == int(InfantryBehaviour::MoveTo)) {
		hold_ = !goal || waiting || distance(body_.position(), goal_.position) <= tuning_.squad_arrive_m;
		squad_ = true;
		return std::max(x, 1.0f);
	}
	if (goal && !waiting) {
		const float d = distance(body_.position(), goal_.position);
		if (d > tuning_.squad_arrive_m) {
			const float squad = std::clamp(d / std::max(tuning_.squad_far_m, 1e-3f), 0.0f, 1.0f);
			if (squad > x || squad >= 1.0f) {
				x = squad;
				squad_ = true;
			}
		}
	}
	return x;
}

bool BBMoveTo::plan(BotPlan &r_script, bool) {
	if (holding()) {
		r_script.clear(InfantryActivity::Idle);
		r_script.add(BAPStatementType::Sense, sense_args(SenseFocus::Around));
		r_script.add(BAPStatementType::Sense, sense_args(SenseFocus::ShotOrigin));
	} else if (list_) {
		r_script.clear(InfantryActivity::Roam);
		r_script.add(BAPStatementType::MoveTo, move_args(MoveGoal::Squad, list_goal_));
	} else if (squad_) {
		r_script.clear(InfantryActivity::Roam);
		r_script.add(BAPStatementType::MoveTo, move_args(MoveGoal::Squad, goal_.position));
	} else {
		r_script.clear(InfantryActivity::Hunt);
		r_script.add(BAPStatementType::MoveTo, move_args(MoveGoal::Hunt));
	}
	if (body_.senses().call_medic) {
		r_script.add(BAPStatementType::Trigger, trigger_args(TriggerKind::CallMedic));
	}
	return true;
}

float BBRandom::calculate_urgency(Bot *, float) {
	return calculate_urgency(true);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBRandom.cpp @c47317b (calculateUrgency: only BotNavigation's
// grenade warning with its flag urges, at 1000 from the grenade's time to 5 s after it; the modifier is not read).
// INFERRED: each bot keeps its own warning, as the port gives every bot its own behaviours where the pin's object
// serves every bot of the vehicle type. Settle: one behaviour object per equipment type.
// WHY: the pin's line trace to the grenade is left out; its result is not used.
float BBRandom::calculate_urgency(bool p_active) {
	if (!p_active) {
		if (initiated_) {
			return urgency_;
		}
		urgency_ = 0.0f;
		return 0.0f;
	}
	const double now = double(body_.tick()) * sim::kTickSeconds;
	situation_ = 0.0f;
	if (!grenade_warning_) {
		Vec3 position{};
		double time_left = 0.0;
		if (bot_.grenade_warning(position, time_left) && bot_.grenade_flag()) {
			grenade_warning_ = true;
			warning_time_ = now;
			grenade_time_ = time_left;
			grenade_position_ = position;
		}
	} else {
		const double end = grenade_time_ + warning_time_;
		if (now > end) {
			if (now > end + double(kGrenadeWarningLinger)) {
				grenade_warning_ = false;
			}
			initiated_ = true;
			situation_ = kGrenadeUrgency;
			urgency_ = kGrenadeUrgency;
			return kGrenadeUrgency;
		}
	}
	initiated_ = situation_ >= kInitiateUrgency;
	urgency_ = situation_;
	return urgency_;
}

void BBRandom::reset(Bot *p_bot) {
	BotBehaviour::reset(p_bot);
	initiated_ = false;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviourPattern/BBPRandom.cpp @c47317b (createPlan: no plan while the
// pattern is not initiated).
// STAND-IN: the plan crouches, where BBPRandom draws a crouch or a lie and may hold weapon 1's fire under BAPIWIdle.
// Settle: port BBPRandom's plan.
bool BBRandom::plan(BotPlan &r_script, bool) {
	if (!initiated_) {
		return false;
	}
	r_script.clear(InfantryActivity::Idle);
	r_script.add(BAPStatementType::SoldierPose, pose_args(PoseRequest::Crouch));
	return true;
}

float BBIdle::situation() {
	return 1.0f;
}

bool BBIdle::plan(BotPlan &r_script, bool) {
	r_script.clear(InfantryActivity::Idle);
	r_script.add(BAPStatementType::Sense, sense_args(SenseFocus::Around));
	return true;
}

// STAND-IN: a heal target urges a flat 1 where the pin's BBMedicAssist scores its targets; only the repair path takes
// the body's urgency (assist_urgency, a cut of the pin's). Settle: follow BBMedicAssist::calculateUrgency @c47317b.
float BBMedicAssist::situation() {
	const InfantrySenses &s = body_.senses();
	repair_ = !s.heal_target && s.repair_target;
	return s.heal_target ? 1.0f : repair_ ? body_.repair_urgency() : 0.0f;
}

bool BBMedicAssist::plan(BotPlan &r_script, bool) {
	r_script.clear(InfantryActivity::Support);
	if (repair_) {
		r_script.add(BAPStatementType::MoveToObject, object_args(ObjectGoal::Repair));
		r_script.add(BAPStatementType::Sense, sense_args(SenseFocus::Repair));
		r_script.add(BAPStatementType::Trigger, trigger_args(TriggerKind::Repair));
		return true;
	}
	r_script.add(BAPStatementType::MoveToObject, object_args(ObjectGoal::Patient));
	r_script.add(BAPStatementType::Trigger, trigger_args(TriggerKind::Medkit));
	return true;
}

float BBCallForMedic::situation() {
	return body_.senses().call_medic ? 1.0f : 0.0f;
}

bool BBCallForMedic::plan(BotPlan &r_script, bool) {
	r_script.clear(InfantryActivity::CallMedic);
	r_script.add(BAPStatementType::Trigger, trigger_args(TriggerKind::CallMedic));
	r_script.add(BAPStatementType::MoveTo, move_args(MoveGoal::Medkit));
	return true;
}

float BBResupply::situation() {
	return body_.senses().supply_target ? 1.0f : 0.0f;
}

bool BBResupply::plan(BotPlan &r_script, bool) {
	r_script.clear(InfantryActivity::Support);
	r_script.add(BAPStatementType::MoveToObject, object_args(ObjectGoal::SupplyMate));
	r_script.add(BAPStatementType::Trigger, trigger_args(TriggerKind::AmmoBag));
	return true;
}

float BBChange::situation() {
	const ChangeSense sense = body_.change_sense();
	choice_ = sense.target;
	return sense.urgency;
}

bool BBChange::plan(BotPlan &r_script, bool) {
	r_script.clear(InfantryActivity::Roam);
	r_script.add(BAPStatementType::MoveToObject, object_args(ObjectGoal::Equipment));
	return true;
}

}
