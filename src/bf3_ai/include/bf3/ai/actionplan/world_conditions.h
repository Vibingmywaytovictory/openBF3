// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ the BAPCon conditions of the world, the objects, the sensed
// record and the aim (AllowFire to TriggerableActive, but the weapon ones) .h and .cpp @c47317b
#pragma once

#include "bf3/ai/actionplan/aimer.h"
#include "bf3/ai/actionplan/object_conditions.h"
#include "bf3/ai/actionplan/variables.h"

#include <array>
#include <cstdint>

namespace bf3::ai {

class AIStrategicObject;
class Information;

class BAPConAllowFire final : public BAPCondition {
public:
	bool evaluate(PlanBot &r_bot) override { return r_bot.fire_allowed(); }
	BAPConditionType condition_type() const override { return BAPConditionType::AllowFire; }
};

class BAPConEndOfPath final : public BAPCondition {
public:
	bool evaluate(PlanBot &) override { return false; }
	BAPConditionType condition_type() const override { return BAPConditionType::EndOfPath; }
};

class BAPConInsideBattleZone final : public BAPCondition {
public:
	explicit BAPConInsideBattleZone(float p_distance) : distance_(p_distance) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::InsideBattleZone; }
	float distance() const { return distance_; }

private:
	float distance_ = 0.0f;
};

class BAPConIsSprinting final : public BAPCondition {
public:
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::IsSprinting; }
};

class BAPConLineOfFire final : public BAPCondition {
public:
	BAPConLineOfFire(const Vec3 &p_target, bool p_flag) : target_(p_target), use_camera_(true), flag_(p_flag) {}
	BAPConLineOfFire(const Vec3 &p_target, bool p_flag, SoldierPose p_pose) :
			target_(p_target), use_camera_(false), flag_(p_flag), pose_(p_pose) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::LineOfFire; }

private:
	Vec3 target_{};
	bool use_camera_ = true;
	bool flag_ = false;
	SoldierPose pose_ = SoldierPose::Standing;
};

class BAPConObjectEnemyOccupied final : public BAPConObject {
public:
	explicit BAPConObjectEnemyOccupied(uint32_t p_object) : BAPConObject(p_object) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectEnemyOccupied; }
};

class BAPConObjectInLandingZone final : public BAPConObject {
public:
	explicit BAPConObjectInLandingZone(uint32_t p_object) : BAPConObject(p_object) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectInLandingZone; }
};

struct PlanFrustum {
	std::array<Vec3, 6> normals{};
	std::array<float, 6> distances{};

	void set_perspective(float p_fov, float p_aspect, float p_near, float p_far, const Transform &p_camera);
	bool inside(const Vec3 &p_point, float p_radius) const;
};

class BAPConObjectInsideFrustum final : public BAPConObject {
public:
	BAPConObjectInsideFrustum(uint32_t p_object, int p_transform_type) :
			BAPConObject(p_object), transform_type_(p_transform_type) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectInsideFrustum; }

private:
	int transform_type_ = 0;
	PlanFrustum frustum_;
	bool initialize_ = true;
};

class BAPConObjectLineOfFire final : public BAPConObject {
public:
	BAPConObjectLineOfFire(uint32_t p_object, bool p_flag) : BAPConObject(p_object), flag_(p_flag) {}
	BAPConObjectLineOfFire(uint32_t p_object, bool p_flag, SoldierPose p_pose) :
			BAPConObject(p_object), any_pose_(false), flag_(p_flag), pose_(p_pose) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectLineOfFire; }

private:
	bool friends_in_line_of_fire(PlanBot &r_bot, const Information &p_self, const Information &p_target) const;

	bool any_pose_ = true;
	bool flag_ = false;
	SoldierPose pose_ = SoldierPose::Standing;
};

class BAPConObjectOccupied final : public BAPConObject {
public:
	explicit BAPConObjectOccupied(uint32_t p_object) : BAPConObject(p_object) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectOccupied; }
};

class BAPConObjectTouchingLand final : public BAPConObject {
public:
	explicit BAPConObjectTouchingLand(uint32_t p_object) : BAPConObject(p_object) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectTouchingLand; }
};

class BAPConObjectValidAiming : public BAPConObject {
public:
	BAPConObjectValidAiming(uint32_t p_object, const BAPVariable<bool> *p_aim_valid,
			const BAPVariable<Vec3> *p_aim_direction, bool p_track_static_attack) :
			BAPConObject(p_object), aim_valid_(p_aim_valid), aim_direction_(p_aim_direction),
			track_static_attack_(p_track_static_attack) {}
	BAPConObjectValidAiming(uint32_t p_object, uint32_t p_shooter, const BAPVariable<bool> *p_aim_valid,
			const BAPVariable<Vec3> *p_aim_direction, bool p_track_static_attack) :
			BAPConObject(p_object), shooter_(p_shooter), aim_valid_(p_aim_valid), aim_direction_(p_aim_direction),
			track_static_attack_(p_track_static_attack) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectValidAiming; }

protected:
	bool internal_aiming(PlanBot &r_bot, Vec3 &r_direction);
	const AiObjectControlInfo *shooter_controls(const PlanBot &p_bot) const;

	uint32_t shooter_ = kNoHandle;
	Aimer aimer_;
	const BAPVariable<bool> *aim_valid_ = nullptr;
	const BAPVariable<Vec3> *aim_direction_ = nullptr;
	bool track_static_attack_ = false;
};

// WHY: the pitch and yaw aims answer BF2's ObjectValidAiming type, not types of their own.
class BAPConObjectValidPitchAiming final : public BAPConObjectValidAiming {
public:
	BAPConObjectValidPitchAiming(
			uint32_t p_object, const BAPVariable<bool> *p_aim_valid, const BAPVariable<Vec3> *p_aim_direction) :
			BAPConObjectValidAiming(p_object, p_aim_valid, p_aim_direction, false) {}
	BAPConObjectValidPitchAiming(uint32_t p_object, uint32_t p_shooter, const BAPVariable<bool> *p_aim_valid,
			const BAPVariable<Vec3> *p_aim_direction) :
			BAPConObjectValidAiming(p_object, p_shooter, p_aim_valid, p_aim_direction, false) {}
	bool evaluate(PlanBot &r_bot) override;
};

class BAPConObjectValidYawAiming final : public BAPConObjectValidAiming {
public:
	BAPConObjectValidYawAiming(
			uint32_t p_object, const BAPVariable<bool> *p_aim_valid, const BAPVariable<Vec3> *p_aim_direction) :
			BAPConObjectValidAiming(p_object, p_aim_valid, p_aim_direction, false) {}
	BAPConObjectValidYawAiming(uint32_t p_object, uint32_t p_shooter, const BAPVariable<bool> *p_aim_valid,
			const BAPVariable<Vec3> *p_aim_direction) :
			BAPConObjectValidAiming(p_object, p_shooter, p_aim_valid, p_aim_direction, false) {}
	bool evaluate(PlanBot &r_bot) override;
};

class BAPConObjectValidPosition final : public BAPConObject {
public:
	BAPConObjectValidPosition(PlanBot &r_bot, uint32_t p_object);
	BAPConObjectValidPosition(uint32_t p_object, int p_vehicle, int p_equipment) :
			BAPConObject(p_object), vehicle_(p_vehicle), equipment_(p_equipment) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectValidPosition; }

private:
	int vehicle_ = 0;
	int equipment_ = 0;
};

class BAPConObjectVisible final : public BAPConObject {
public:
	explicit BAPConObjectVisible(uint32_t p_object) : BAPConObject(p_object) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::ObjectVisible; }
};

class BAPConOkToThrowGrenade final : public BAPConObject {
public:
	BAPConOkToThrowGrenade(
			uint32_t p_object, const BAPVariable<Vec3> &p_target_point, const BAPVariable<Vec3> &p_throw_direction) :
			BAPConObject(p_object), target_point_(p_target_point), throw_direction_(p_throw_direction) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::OkToThrowGrenade; }

private:
	Aimer aimer_;
	const BAPVariable<Vec3> &target_point_;
	const BAPVariable<Vec3> &throw_direction_;
};

class BAPConPointAt final : public BAPCondition {
public:
	BAPConPointAt(uint32_t p_object, const Vec3 &p_offset, float p_angle);
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::PointAt; }

private:
	uint32_t object_ = kNoHandle;
	float cos_angle_ = 1.0f;
	Vec3 offset_{};
};

class BAPConPosition final : public BAPCondition {
public:
	BAPConPosition(const Vec3 &p_point, float p_radius) :
			point_(p_point), radius_sq_(p_radius * p_radius), three_d_(true) {}
	BAPConPosition(const Vec2 &p_point, float p_radius) :
			point_{ p_point.x, p_point.y, 0.0f }, radius_sq_(p_radius * p_radius), three_d_(false) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::Position; }

private:
	Vec3 point_{};
	float radius_sq_ = 0.0f;
	bool three_d_ = true;
};

class BAPConSplashDamage final : public BAPConObject {
public:
	BAPConSplashDamage(uint32_t p_object, const BAPVariable<Vec3> &p_target_point, const BAPVariable<Vec3> *p_unused,
			float p_radius) :
			BAPConObject(p_object), target_point_(p_target_point), unused_(p_unused), radius_sq_(p_radius * p_radius) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::SplashDamage; }

private:
	Aimer aimer_;
	const BAPVariable<Vec3> &target_point_;
	const BAPVariable<Vec3> *unused_ = nullptr;
	float radius_sq_ = 0.0f;
};

class BAPConStrategicObjectStatus final : public BAPCondition {
public:
	BAPConStrategicObjectStatus(const AIStrategicObject &p_object, int p_side, bool p_zero) :
			object_(p_object), side_(p_side), zero_(p_zero) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::StrategicObjectStatus; }

private:
	const AIStrategicObject &object_;
	int side_ = 1;
	bool zero_ = true;
};

class BAPConTriggerableActive final : public BAPCondition {
public:
	explicit BAPConTriggerableActive(const PlanTriggerable &p_triggerable) : triggerable_(p_triggerable) {}
	bool evaluate(PlanBot &) override { return triggerable_.active(); }
	BAPConditionType condition_type() const override { return BAPConditionType::TriggerableActive; }

private:
	const PlanTriggerable &triggerable_;
};

}
