// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BotBehaviour.cpp, BBFireInfantery.cpp, BBMedicAssist.cpp,
// BBRandom.cpp and BBIdle.cpp, and AIBotBehaviourPattern/BBPRandom.cpp and BBPIdle.cpp @c47317b
#include "bf3/ai/behaviour/behaviours.h"

#include "bf3/ai/bot/bot_main.h"
#include "bf3/ai/bot/communication_agent.h"
#include "bf3/ai/interpreter/bot_plan.h"
#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/knowledge/plug_ins.h"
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
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBIdle.cpp @c47317b (calculateUrgency and waitForPickup: an air
// vehicle above 3 m/s moves, under 0.9 health is damaged, a repair waits at 60 x the modifier and ends after 3 s).
constexpr float kIdleMovingSpeed = 3.0f;
constexpr float kIdleDamagedHealth = 0.9f;
constexpr float kIdleRepairUrgency = 60.0f;
constexpr double kIdleRepairSeconds = 3.0;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBIdle.cpp @c47317b (a repair gaining over 0.25 health is
// acknowledged once; a pickup is waited for under 10 s within 50 m of an air vehicle or an open call, else 25 m).
constexpr float kIdleRepairGain = 0.25f;
constexpr double kIdlePickupSeconds = 10.0;
constexpr float kIdleAirPickupDistanceSqr = 2500.0f;
constexpr float kIdlePickupDistanceSqr = 625.0f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBIdle.cpp @c47317b (the sender 0xFF calls anyone, pickup
// offers are radio type 2, a repair is told as type 8, a horn call is answered 6 or 7 on channel 7).
constexpr int kIdleAnySender = 0xFF;
constexpr int kIdleRadioPickup = 2;
constexpr int kIdleRadioRepaired = 8;
constexpr int kIdleRadioComing = 6;
constexpr int kIdleRadioDecline = 7;
constexpr int kIdleRadioAnswerChannel = 7;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBIdle.cpp @c47317b (every message it sends has priority 3 and
// delay 1, a repair and a declined pickup on channel 6, a declined pickup as type 7).
constexpr unsigned kIdleRadioPriority = 3;
constexpr float kIdleRadioDelay = 1.0f;
// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/CommunicationAgent.cpp @c47317b (reset sets m_int92 to -1, and
// waitForPickup compares a sender agent's with the pickup's primary player).
// STAND-IN: every sender agent keeps -1, as BBPChange::createPlan's ride request (it sets the driver's player or 0xFF)
// is not ported. Settle: port that ride request and read the sender agent's m_int92.
constexpr int kIdleSenderAgentPlayer = -1;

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

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBIdle.cpp @c47317b (reset: urgency 1, no changed target, no
// repair or pickup wait, and BotBehaviour::reset uncalled).
// STAND-IN: only this bot's slot is cleared, where the pin's BBIdle, shared by the bots, clears every bot's slot.
// Settle: share one BBIdle among the bots, as the pin's AI settings do.
void BBIdle::reset(Bot *) {
	urgency_ = 1.0f;
	target_changed_ = false;
	wait_start_time_ = 0.0;
	waiting_for_pickup_ = false;
	health_at_wait_start_ = 0.0f;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBIdle.cpp @c47317b (calculateUrgency: a primary vehicle waits
// for a repair or a pickup and answers horn calls from its own vehicle, anything else idles at the modifier).
// WHY: the pin's bot always has its agent and the Information pool; a bot without either idles at the modifier.
// STAND-IN: the vehicle idle patterns BBPIdle2d and BBPIdle3d are not ported, so the pickup player is only kept.
// Settle: port BBPIdle2d::init and BBPIdle3d::init.
float BBIdle::calculate_urgency(Bot *p_bot, float p_modifier) {
	const InformationManager *const pool = bot_.plan().information();
	const uint32_t equipment = p_bot != nullptr ? p_bot->current_equipment() : kNoHandle;
	Information *const info = pool != nullptr ? pool->information(equipment) : nullptr;
	CommunicationAgent *const agent = p_bot != nullptr ? p_bot->communication() : nullptr;
	const double now = double(body_.tick()) * sim::kTickSeconds;
	bool active = false;
	float urgency = p_modifier;
	int pickup_player = -1;
	if (info != nullptr && agent != nullptr && info->is_primary() && !info->is_of_type(InformationType::Soldier) &&
			info->mobile() != nullptr) {
		const int side = p_bot->side();
		const bool moving = bot_.plan().is_air_born() ||
				(info->is_of_type(InformationType::Air) && info->mobile()->speed_magnitude() > kIdleMovingSpeed);
		IPIPhysical *const physical = info->physical();
		const bool damaged = physical != nullptr && physical->health() < kIdleDamagedHealth;
		const bool wait = !moving && damaged && (bot_.is_repaired() || bot_.is_engineer_target());
		bot_.set_should_wait_for_repairs(wait);
		if (!wait && health_at_wait_start_ > 0.0f && physical != nullptr &&
				physical->health() - health_at_wait_start_ > kIdleRepairGain) {
			agent->enqueue_radio_message(
					kIdleRadioRepaired, kRadioChannelVehicle, kIdleRadioPriority, kIdleRadioDelay, -1, now);
			health_at_wait_start_ = 0.0f;
		}
		const std::list<ReceivedRadioMessage> &calls = agent->received_messages(kRadioHorn);
		bool had_calls = false;
		if (wait) {
			if (waiting_for_pickup_ || wait_start_time_ == 0.0) {
				wait_start_time_ = now;
				health_at_wait_start_ = physical->health();
			}
			if (now - wait_start_time_ > kIdleRepairSeconds) {
				bot_.set_is_repaired(false);
			}
			had_calls = !calls.empty();
			waiting_for_pickup_ = false;
			urgency = p_modifier * kIdleRepairUrgency;
			active = true;
		} else {
			wait_for_pickup(*info, moving, p_modifier, urgency, pickup_player, active);
		}
		const SquadWorld *const players = bot_.players();
		if (!calls.empty() && agent->general_confirm_received_message(kRadioHorn) && pickup_player != kIdleAnySender &&
				players != nullptr) {
			for (const ReceivedRadioMessage &call : calls) {
				const SquadPlayer *const player = players->player(call.sender);
				const AiObject *const vehicle = player != nullptr ? player->current_vehicle() : nullptr;
				const Information *const vehicle_info =
						vehicle != nullptr ? pool->information(vehicle->information(side)) : nullptr;
				if (vehicle_info == nullptr ||
						pool->information(vehicle_info->primary_object(side)) !=
								pool->information(info->primary_object(side))) {
					continue;
				}
				agent->enqueue_radio_message(had_calls ? kIdleRadioDecline : kIdleRadioComing, kIdleRadioAnswerChannel,
						kIdleRadioPriority, kIdleRadioDelay, -1, now);
				active = active && had_calls;
			}
		}
	}
	if (!active) {
		bot_.set_is_repaired(false);
		bot_.set_should_wait_for_repairs(false);
		wait_start_time_ = 0.0;
		waiting_for_pickup_ = false;
		health_at_wait_start_ = 0.0f;
		urgency = p_modifier;
	}
	pickup_player_ = pickup_player;
	situation_ = urgency;
	urgency_ = urgency;
	target_changed_ = false;
	return urgency_;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BBIdle.cpp @c47317b (waitForPickup: the first received pickup
// offer from a soldier close enough to the bot's own vehicle is waited for; a refused one is declined once).
// WHY: the pin reads the bot's primary Information and its object unchecked; a missing one skips the offer.
void BBIdle::wait_for_pickup(const Information &p_equipment, bool p_moving, float p_modifier, float &r_urgency,
		int &r_pickup_player, bool &r_active) {
	CommunicationAgent *const agent = bot_.communication();
	const InformationManager *const pool = bot_.plan().information();
	const SquadWorld *const players = bot_.players();
	if (agent == nullptr || pool == nullptr || players == nullptr) {
		return;
	}
	const int side = bot_.side();
	const double now = double(body_.tick()) * sim::kTickSeconds;
	const std::list<ReceivedRadioMessage> &offers = agent->received_messages(kIdleRadioPickup);
	for (const ReceivedRadioMessage &offer : offers) {
		const SquadBot *const sender = players->bot_from_player_id(offer.sender);
		const Information *const primary = pool->information(p_equipment.primary_object(side));
		const AiObject *const primary_object = primary != nullptr ? primary->ai_object() : nullptr;
		if (primary_object == nullptr) {
			continue;
		}
		const bool from_anyone = offer.sender == kIdleAnySender;
		if ((r_pickup_player >= 0 && !from_anyone) || p_equipment.is_of_type(InformationType::Soldier)) {
			continue;
		}
		if (sender != nullptr && sender->communication() != nullptr &&
				kIdleSenderAgentPlayer != primary_object->player_id()) {
			continue;
		}
		const SquadPlayer *const player = players->player(offer.sender);
		const AiObject *const vehicle = player != nullptr ? player->current_vehicle() : nullptr;
		const Information *const carrier = vehicle != nullptr ? pool->information(vehicle->information(side)) : nullptr;
		if (carrier == nullptr || !carrier->is_of_type(InformationType::Soldier)) {
			continue;
		}
		const float max_distance_sqr = p_equipment.is_of_type(InformationType::Helicopter) ||
						p_equipment.is_of_type(InformationType::Air) || from_anyone
				? kIdleAirPickupDistanceSqr
				: kIdlePickupDistanceSqr;
		const Vec3 &own = primary->position();
		const Vec3 &at = carrier->position();
		const float dx = own.x - at.x;
		const float dy = own.y - at.y;
		const float dz = own.z - at.z;
		const float distance_sqr = dx * dx + dy * dy + dz * dz;
		const bool decline = from_anyone
				? !free_position(p_equipment.handle(), side) || distance_sqr > max_distance_sqr || p_moving
				: distance_sqr > max_distance_sqr || p_moving;
		if (decline) {
			if (!agent->confirm_received_message(offer)) {
				continue;
			}
			agent->enqueue_radio_message(
					kIdleRadioDecline, kRadioChannelVehicle, kIdleRadioPriority, kIdleRadioDelay, -1, now);
			return;
		}
		if (!waiting_for_pickup_ || wait_start_time_ == 0.0) {
			wait_start_time_ = now;
		}
		const double waited = now - wait_start_time_;
		if (primary != &p_equipment || p_equipment.mobile() == nullptr || p_moving || !(waited < kIdlePickupSeconds)) {
			continue;
		}
		r_urgency = p_modifier * offer.modifier;
		r_active = true;
		r_pickup_player = offer.sender;
		waiting_for_pickup_ = true;
		if (r_pickup_player == kIdleAnySender) {
			return;
		}
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviourPattern/BBPIdle.cpp @c47317b (freePosition: an unoccupied unit
// or any unoccupied seat of the primary object).
// WHY: the pin reads the primary's Information unchecked; a missing one has no free position.
bool BBIdle::free_position(uint32_t p_equipment, int p_side) const {
	const InformationManager *const pool = bot_.plan().information();
	const Information *info = pool != nullptr ? pool->information(p_equipment) : nullptr;
	if (info != nullptr && !info->is_primary()) {
		info = pool->information(info->primary_object(p_side));
	}
	if (info == nullptr || info->unit() == nullptr) {
		return false;
	}
	if (!info->unit()->is_occupied()) {
		return true;
	}
	int iterator = 0;
	for (const Information *seat = pool->information(info->first_secondary_object(iterator, p_side)); seat != nullptr;
			seat = pool->information(info->secondary_object(iterator, p_side))) {
		if (seat->unit() != nullptr && !seat->unit()->is_occupied()) {
			return true;
		}
	}
	return false;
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
