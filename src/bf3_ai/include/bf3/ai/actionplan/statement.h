// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPTypes.h, BAPStatement.h, BAPAction.h and BAPCondition.h,
// and AIPlanInterpreter/PlanInterpreter.h @c47317b
#pragma once

#include "bf3/ai/actionplan/plan_input.h"
#include "bf3/ai/actionplan/plan_world.h"
#include "bf3/ai/main/bot.h"

#include <cstdint>

namespace bf3::ai {

enum class BAPStatementType : int {
	Parallel = 0,
	Serial = 1,
	PlanEnd = 2,
	If = 3,
	Wait = 4,
	While = 5,
	AimAt = 6,
	MoveTo = 7,
	MoveToDirection = 8,
	MoveToObject = 9,
	MoveAwayFromObject = 10,
	Trigger = 11,
	TriggerContinously = 12,
	Idle = 13,
	ResetControls = 14,
	InfoWrapper = 15,
	AimingWrapper = 16,
	FinishedWrapper = 17,
	WeaponWrapper = 18,
	LookAtWrapper = 19,
	Sense = 20,
	OverrideSensingAgent = 21,
	PlaceC4 = 22,
	LookAt = 23,
	Turn = 24,
	Roll3d = 25,
	SoldierPose = 26,
	UpdateVehicle = 27,
	ChangeWeapon = 28,
	ICChangeVehicle = 29,
	ICTurnLock = 31,
	Evaluate = 32,
	NotifyBot = 33,
	PhysicsEnable = 34,
	SetSensingAgentFocus = 35,
	MergeSoldierInputs = 36,
	SendRadioMessage = 37,
	Debug = 38,
	ForgetTarget = 39,
	UseFlareOnMissileLock = 40,
	RunOverObject = 41,
	HonkHorn = 42,
	EvaluateCondition = 43,
	Revive = 44,
};
inline constexpr int kBAPStatementTypeCount = 45;

enum class BAPConditionType : int {
	LookDeviation = 0,
	Precision = 1,
	Precision3d = 2,
	BombPrecision3d = 3,
	And = 4,
	EndOfPath = 5,
	False = 6,
	Generic1Arg = 7,
	Generic2Arg = 8,
	InsideBattleZone = 9,
	Iteration = 10,
	LineOfFire = 11,
	PointDistance = 12,
	PointInFront = 13,
	Not = 14,
	DistanceToProj = 15,
	StrategicObjectStatus = 16,
	ObjectBehind = 17,
	ObjectDistance = 18,
	ObjectDistanceToPoint = 19,
	ObjectEnemyOccupied = 20,
	ObjectExists = 21,
	ObjectHealth = 22,
	ObjectInFront = 23,
	ObjectInLandingZone = 24,
	ObjectInsideFrustum = 25,
	ObjectLineOfFire = 26,
	ObjectManDown = 27,
	ObjectMoved = 28,
	ObjectOccupied = 29,
	ObjectSpeed = 30,
	ObjectTouchingLand = 31,
	ObjectValidAiming = 32,
	ObjectValidPosition = 33,
	ObjectVisible = 34,
	Or = 35,
	PointAt = 36,
	Position = 37,
	SharedCondition = 38,
	Time = 39,
	True = 40,
	WeaponMagAmmo = 41,
	WeaponTotalAmmo = 42,
	TotalAmmo = 43,
	WeaponReadyToFire = 44,
	WeaponTargetReachable = 45,
	WeaponHeat = 46,
	WeaponHasLockOnTarget = 47,
	IsTriggered = 49,
	AllowFire = 50,
	IsSprinting = 51,
	WeaponIsZoomed = 52,
	WeaponDetonatorIsActive = 53,
	WeaponIsActive = 54,
	OpLessThan = 55,
	OkToThrowGrenade = 56,
	SplashDamage = 57,
	TriggerableActive = 58,
};

class AIRandom;
class AIStrategicObject;
class CommunicationAgent;
class InfantryBody;
class InformationManager;
class PlanInterpreter;
class AerialHeightMap;
struct VehicleMoveContext;

class PlanBot {
public:
	virtual ~PlanBot() = default;
	virtual const PlanInterpreter &plan_interpreter() const = 0;
	virtual bool is_just_spawned() = 0;
	virtual BotLodLevel lod_level() const = 0;
	virtual double game_time() const = 0;
	virtual InfantryBody *infantry() = 0;
	virtual uint32_t current_equipment() const { return kNoHandle; }
	virtual const InformationManager *information() const { return nullptr; }
	virtual PlanInput *input() { return nullptr; }
	virtual int side() const { return 0; }
	virtual double time_increase() const { return 0.0; }
	virtual int player_id() const { return -1; }
	virtual const PlanWorld *world() const { return nullptr; }
	// WHY: BotSenses and SensingAgent are not ported; a bot's plan reads its sensed record through this hook.
	virtual const PlanSensed *sensed_object(uint32_t) const { return nullptr; }
	virtual PlanFireState *fire_state() { return nullptr; }
	virtual bool fire_allowed() const { return false; }
	virtual const Transform *camera() const { return nullptr; }
	virtual float view_distance() const { return 0.0f; }
	virtual int spawn_kit() const { return -1; }
	virtual bool in_landing_zone(const Vec3 &) const { return false; }
	virtual Vec3 pose_camera_position(SoldierPose) const { return {}; }
	virtual PlanSensing *sensing() { return nullptr; }
	virtual CommunicationAgent *communication() { return nullptr; }
	virtual AIRandom *random() { return nullptr; }
	virtual bool request_soldier_pose(SoldierPose, bool) { return false; }
	virtual bool c4_placed() const { return false; }
	virtual void place_c4(int, const Vec3 &, const AIStrategicObject *) {}
	virtual void remove_c4() {}
	virtual void set_update_current_equipment() {}
	virtual void honk_horn(uint32_t) {}
	virtual void set_change_target(uint32_t) {}
	virtual void set_plan_lock(bool) {}
	virtual void set_is_firing(bool) {}
	virtual void set_firing_target(uint32_t) {}
	virtual void set_squad_member_idle(bool) {}
	virtual void set_mine_target(uint32_t) {}
	virtual double time_of_grenade_thrown() const { return -1000.0; }
	virtual float bot_skill() const { return 0.0f; }
	virtual uint32_t firing_target() const { return kNoHandle; }
	virtual sim::Tick firing_target_time() const { return 0; }
	virtual bool in_pose_transition() const { return false; }
	virtual bool is_bot_object(const AiObject *) const { return false; }
	virtual PlanNavigation *navigation() { return nullptr; }
	virtual bool should_wait_for_repairs() const { return false; }
	virtual uint32_t change_target() const { return kNoHandle; }
	virtual uint32_t repair_target() const { return kNoHandle; }
	virtual void set_move_to_status(int) {}
	virtual double last_check_move_to_finished_time() const { return -1000.0; }
	virtual void set_last_check_move_to_finished_time(double) {}
	virtual bool in_artillery_danger_zone(const Vec3 &) const { return false; }
	virtual bool avoiding_artillery() const { return false; }
	virtual float squad_max_speed() const { return 0.0f; }
	virtual float vehicle_bail_value() const { return 0.0f; }
	virtual void suicide() {}
	virtual const AerialHeightMap *aerial_height_map() const { return nullptr; }
	virtual bool is_air_born() const { return false; }
	virtual void event_airborn() {}
	virtual Vec3 take_off_position() const { return {}; }
	virtual void set_take_off_position(const Vec3 &) {}
	// WHY: CarControl's and TankControl's action status reads the engine's traces and obstacles; the host answers them.
	virtual VehicleMoveContext *vehicle_move() { return nullptr; }
	// WHY: the host counts the entries a bot's plan hands its statements to; BF2's interpreter keeps no such count.
	virtual void entry_dispatched(BAPStatementType) {}
};

class BotScript {
public:
	virtual ~BotScript() = default;
	virtual bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) = 0;
};

class BAPStatement : public BotScript {
public:
	virtual uint64_t controls() const { return controls_; }
	virtual BAPStatementType id() const = 0;
	int pattern_id() const { return pattern_id_; }

protected:
	explicit BAPStatement(int p_pattern_id = 0, uint64_t p_controls = 0) :
			controls_(p_controls), pattern_id_(p_pattern_id) {}

	uint64_t controls_ = 0;
	int pattern_id_ = 0;
};

class BAPAction : public BAPStatement {
public:
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;

protected:
	using BAPStatement::BAPStatement;
};

class BAPCondition {
public:
	virtual ~BAPCondition() = default;
	virtual bool evaluate(PlanBot &r_bot) = 0;
	virtual BAPConditionType condition_type() const = 0;
};

class PlanInterpreter {
public:
	virtual ~PlanInterpreter() = default;
	virtual bool execute(BAPStatement &r_statement, PlanBot &r_bot, bool &r_ok, bool &r_finished) const = 0;
};

}
