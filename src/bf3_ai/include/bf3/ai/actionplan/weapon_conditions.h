// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ BAPConWeapon*, BAPConTotalAmmo, BAPConDistanceToProj,
// BAPCConPrecision, BAPCConPrecision3d, BAPCConBombPrecision3d and BAPCConLookDeviation .h and .cpp @c47317b
#pragma once

#include "bf3/ai/actionplan/aimer.h"
#include "bf3/ai/actionplan/statement.h"
#include "bf3/ai/actionplan/variables.h"

#include <cfloat>
#include <cstdint>

namespace bf3::ai {

class BAPAAimAt;
class BAPAAimAt3d;
class BAPALook;
class IPIArmament;
class WeaponInfo;

WeaponInfo *plan_active_weapon(const PlanBot &p_bot);

class BAPConWeapon : public BAPCondition {
public:
	explicit BAPConWeapon(const BAPVariable<WeaponInfo *> &p_weapon) : weapon_(p_weapon) {}

protected:
	const BAPVariable<WeaponInfo *> &weapon_;
};

class BAPConWeaponDetonatorIsActive final : public BAPConWeapon {
public:
	using BAPConWeapon::BAPConWeapon;
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::WeaponDetonatorIsActive; }
};

class BAPConWeaponHasLockOnTarget final : public BAPConWeapon {
public:
	BAPConWeaponHasLockOnTarget(const BAPVariable<WeaponInfo *> &p_weapon, uint32_t p_target) :
			BAPConWeapon(p_weapon), target_(p_target) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::WeaponHasLockOnTarget; }

private:
	uint32_t target_ = kNoHandle;
};

class BAPConWeaponHeat final : public BAPConWeapon {
public:
	BAPConWeaponHeat(const BAPVariable<WeaponInfo *> &p_weapon, float p_limit) :
			BAPConWeapon(p_weapon), overheat_(p_limit), cooled_(p_limit) {}
	BAPConWeaponHeat(const BAPVariable<WeaponInfo *> &p_weapon, float p_overheat, float p_cooled) :
			BAPConWeapon(p_weapon), overheat_(p_overheat), cooled_(p_cooled) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::WeaponHeat; }

private:
	float overheat_ = 0.0f;
	float cooled_ = 0.0f;
	bool overheated_ = false;
};

class BAPConWeaponIsActive final : public BAPConWeapon {
public:
	using BAPConWeapon::BAPConWeapon;
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::WeaponIsActive; }
};

class BAPConWeaponIsZoomed final : public BAPCondition {
public:
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::WeaponIsZoomed; }
};

class BAPConWeaponMagAmmo final : public BAPConWeapon {
public:
	BAPConWeaponMagAmmo(const BAPVariable<WeaponInfo *> &p_weapon, const BAPVariable<int> &p_count, bool p_not_equal) :
			BAPConWeapon(p_weapon), count_(p_count), not_equal_(p_not_equal) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::WeaponMagAmmo; }

private:
	const BAPVariable<int> &count_;
	bool not_equal_ = false;
};

class BAPConWeaponReadyToFire final : public BAPConWeapon {
public:
	using BAPConWeapon::BAPConWeapon;
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::WeaponReadyToFire; }
};

class BAPConWeaponTargetReachable final : public BAPConWeapon {
public:
	BAPConWeaponTargetReachable(BAPVariable<Vec3> &r_position, const BAPVariable<WeaponInfo *> &p_weapon,
			const BAPVariable<uint32_t> &p_target) : BAPConWeapon(p_weapon), position_(r_position), target_(p_target) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::WeaponTargetReachable; }

private:
	BAPVariable<Vec3> &position_;
	const BAPVariable<uint32_t> &target_;
	Aimer aimer_;
};

class BAPConWeaponTotalAmmo final : public BAPConWeapon {
public:
	BAPConWeaponTotalAmmo(const BAPVariable<WeaponInfo *> &p_weapon, const BAPVariable<int> &p_ammo, bool p_not_equal) :
			BAPConWeapon(p_weapon), ammo_(p_ammo), not_equal_(p_not_equal) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::WeaponTotalAmmo; }

private:
	const BAPVariable<int> &ammo_;
	bool not_equal_ = false;
};

class BAPConTotalAmmo final : public BAPCondition {
public:
	BAPConTotalAmmo(uint32_t p_object, float p_threshold) : object_(p_object), threshold_(p_threshold) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::TotalAmmo; }

private:
	uint32_t object_ = kNoHandle;
	float threshold_ = 0.0f;
};

class BAPConDistanceToProj final : public BAPCondition {
public:
	BAPConDistanceToProj(const IPIArmament &p_armament, float p_distance) :
			armament_(p_armament), distance_sq_(p_distance * p_distance) {}
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::DistanceToProj; }

private:
	const IPIArmament &armament_;
	float distance_sq_ = 0.0f;
};

class BAPCConPrecision final : public BAPCondition {
public:
	BAPCConPrecision(uint32_t p_target, const BAPAAimAt &p_aim, float p_precision, bool p_wait_for_best,
			bool p_limit_positive_y, bool p_no_angle_check);
	BAPCConPrecision(uint32_t p_target, const BAPVariable<bool> &p_aim_valid, const BAPVariable<Vec3> &p_aim_direction,
			const BAPVariable<Vec3> &p_aim_point, float p_precision, bool p_wait_for_best, bool p_limit_positive_y,
			bool p_no_angle_check);
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::Precision; }

private:
	bool stamp(PlanBot &r_bot) const;

	uint32_t target_ = kNoHandle;
	float precision_sq_ = 0.0f;
	float precision_ = 0.0f;
	const BAPAAimAt *aim_ = nullptr;
	float best_distance_sq_ = FLT_MAX;
	bool wait_for_best_ = false;
	const BAPVariable<bool> *aim_valid_ = nullptr;
	const BAPVariable<Vec3> *aim_direction_ = nullptr;
	const BAPVariable<Vec3> *aim_point_ = nullptr;
	bool limit_positive_y_ = false;
	bool no_angle_check_ = false;
	float angle_limit_ = 0.0f;
};

class BAPCConPrecision3d final : public BAPCondition {
public:
	BAPCConPrecision3d(uint32_t p_object, const BAPAAimAt3d &p_aim, float p_precision, bool p_wait_for_closest);
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::Precision3d; }

private:
	uint32_t object_ = kNoHandle;
	float precision_sq_ = 0.0f;
	const BAPAAimAt3d &aim_;
	bool wait_for_closest_ = false;
	float best_distance_sq_ = FLT_MAX;
	float max_angle_ = 0.0f;
};

class BAPCConBombPrecision3d final : public BAPCondition {
public:
	BAPCConBombPrecision3d(const BAPAAimAt3d &p_aim, float p_precision, bool p_wait_for_closest);
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::BombPrecision3d; }

private:
	float precision_sq_ = 0.0f;
	const BAPAAimAt3d &aim_;
	float best_distance_sq_ = FLT_MAX;
	bool wait_for_closest_ = false;
};

class BAPCConLookDeviation final : public BAPCondition {
public:
	BAPCConLookDeviation(BAPALook &r_look, float p_angle, bool p_flat);
	bool evaluate(PlanBot &r_bot) override;
	BAPConditionType condition_type() const override { return BAPConditionType::LookDeviation; }

private:
	float cos_limit_ = 1.0f;
	BAPALook &look_;
	bool flat_ = false;
};

}
