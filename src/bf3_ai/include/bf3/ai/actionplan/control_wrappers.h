// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ BAPInterruptControl, BAPICChangeVehicle, BAPICTurnLock, the
// BAPIW* info wrappers, BAPWrapperAiming, BAPWrapperLookAt and BAPWrapperWeapon .h and .cpp @c47317b
#pragma once

#include "bf3/ai/actionplan/aimer.h"
#include "bf3/ai/actionplan/flow_control.h"
#include "bf3/ai/actionplan/variables.h"

#include <cstdint>
#include <memory>

namespace bf3::ai {

class WeaponInfo;

class BAPICChangeVehicle final : public BAPAction {
public:
	explicit BAPICChangeVehicle(uint32_t p_target) : target_(p_target) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::ICChangeVehicle; }

private:
	uint32_t target_ = kNoHandle;
};

class BAPICTurnLock final : public BAPAction {
public:
	explicit BAPICTurnLock(bool p_lock) : lock_(p_lock) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::ICTurnLock; }

private:
	bool lock_ = false;
};

class BAPIWChange final : public BAPInfoWrapper {
public:
	BAPIWChange(const PlanBot &p_bot, uint32_t p_target, std::unique_ptr<BAPStatement> p_statement, int p_pattern_id,
			int p_player_id);
	int info_type() const override { return 8; }
	uint32_t target() const { return target_; }

private:
	uint32_t target_ = kNoHandle;
	int player_id_ = -1;
};

class BAPIWDefuseMines final : public BAPInfoWrapper {
public:
	BAPIWDefuseMines(PlanBot &r_bot, uint32_t p_mine, std::unique_ptr<BAPStatement> p_statement, int p_pattern_id);
	int info_type() const override { return 1; }

private:
	uint32_t mine_ = kNoHandle;
};

class BAPIWFire final : public BAPInfoWrapper {
public:
	BAPIWFire(PlanBot &r_bot, uint32_t p_target, bool p_first_flag, bool p_second_flag, int p_weapon, int p_second,
			std::unique_ptr<BAPStatement> p_statement, int p_pattern_id);
	~BAPIWFire() override;
	BAPIWFire(const BAPIWFire &) = delete;
	BAPIWFire &operator=(const BAPIWFire &) = delete;
	int info_type() const override { return 0; }
	uint32_t target() const { return target_; }
	int weapon() const { return weapon_; }
	bool use_static_attack() const { return use_static_attack_; }

private:
	PlanBot &bot_;
	uint32_t target_ = kNoHandle;
	int weapon_ = -1;
	int second_ = 0;
	bool first_flag_ = false;
	bool second_flag_ = false;
	bool use_static_attack_ = false;
};

class BAPIWIdle final : public BAPInfoWrapper {
public:
	BAPIWIdle(const Vec3 &p_position, std::unique_ptr<BAPStatement> p_statement, int p_pattern_id, PlanBot *p_bot);
	int info_type() const override { return 4; }
	const Vec3 &position() const { return position_; }

private:
	Vec3 position_{};
};

class BAPIWMoveTo final : public BAPInfoWrapper {
public:
	BAPIWMoveTo(const Vec3 &p_position, std::unique_ptr<BAPStatement> p_statement, int p_pattern_id) :
			BAPInfoWrapper(std::move(p_statement), p_pattern_id), position_(p_position) {}
	int info_type() const override { return 2; }
	const Vec3 &position() const { return position_; }

private:
	Vec3 position_{};
};

class BAPIWRoam final : public BAPInfoWrapper {
public:
	BAPIWRoam(uint32_t p_object, std::unique_ptr<BAPStatement> p_statement, int p_pattern_id) :
			BAPInfoWrapper(std::move(p_statement), p_pattern_id), object_(p_object) {}
	int info_type() const override { return 5; }
	uint32_t object() const { return object_; }

private:
	uint32_t object_ = kNoHandle;
};

class BAPIWTakeCover final : public BAPInfoWrapper {
public:
	BAPIWTakeCover(const Vec3 &p_position, std::unique_ptr<BAPStatement> p_statement, int p_pattern_id) :
			BAPInfoWrapper(std::move(p_statement), p_pattern_id), position_(p_position) {}
	BAPIWTakeCover(
			const PlanBot &p_bot, uint32_t p_object, std::unique_ptr<BAPStatement> p_statement, int p_pattern_id);
	int info_type() const override { return 7; }
	const Vec3 &position() const { return position_; }

private:
	Vec3 position_{};
	uint32_t object_ = kNoHandle;
	bool use_object_ = false;
};

class BAPWrapperAiming final : public BAPStatement {
public:
	BAPWrapperAiming(BAPVariable<Vec3> &r_aim_direction, BAPVariable<bool> &r_aim_valid, BAPVariable<Vec3> *r_aim_point,
			uint32_t p_shooter, uint32_t p_target, bool p_continuous) :
			aim_direction_(r_aim_direction), aim_point_(r_aim_point), aim_valid_(r_aim_valid), shooter_(p_shooter),
			target_(p_target), continuous_(p_continuous) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::AimingWrapper; }
	bool ground_level_at(const PlanBot &p_bot, const Vec3 &p_position, float &r_level);

private:
	Aimer aimer_;
	BAPVariable<Vec3> &aim_direction_;
	BAPVariable<Vec3> *aim_point_ = nullptr;
	BAPVariable<bool> &aim_valid_;
	uint32_t shooter_ = kNoHandle;
	uint32_t target_ = kNoHandle;
	bool continuous_ = false;
	Vec3 ground_query_{};
	float ground_level_ = 0.0f;
};

class BAPWrapperLookAt final : public BAPStatement {
public:
	BAPWrapperLookAt(uint32_t p_target, BAPVariable<Vec3> &r_look_point, bool p_continuous, bool p_lead,
			BAPVariable<Vec3> *r_look_direction, BAPVariable<bool> *r_valid) :
			target_(p_target), look_point_(r_look_point), look_direction_(r_look_direction), valid_(r_valid),
			continuous_(p_continuous), lead_(p_lead) {}
	BAPWrapperLookAt(const Vec3 &p_point, BAPVariable<Vec3> &r_look_point, bool p_continuous,
			BAPVariable<Vec3> *r_look_direction, BAPVariable<bool> *r_valid) :
			look_point_(r_look_point), look_direction_(r_look_direction), valid_(r_valid), point_(p_point),
			continuous_(p_continuous) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::LookAtWrapper; }

private:
	uint32_t target_ = kNoHandle;
	BAPVariable<Vec3> &look_point_;
	BAPVariable<Vec3> *look_direction_ = nullptr;
	BAPVariable<bool> *valid_ = nullptr;
	Vec3 point_{};
	bool continuous_ = false;
	bool lead_ = false;
};

class BAPWrapperWeapon final : public BAPStatement {
public:
	enum class ValueId : int { ShotsInMag = 0, Heat = 1 };

	BAPWrapperWeapon(BAPVariable<int> &r_value, const BAPVariable<WeaponInfo *> &p_weapon, bool p_repeat) :
			value_id_(ValueId::ShotsInMag), integer_(&r_value), weapon_(p_weapon), repeat_(p_repeat) {}
	BAPWrapperWeapon(BAPVariable<float> &r_value, const BAPVariable<WeaponInfo *> &p_weapon, bool p_repeat) :
			value_id_(ValueId::Heat), float_(&r_value), weapon_(p_weapon), repeat_(p_repeat) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::WeaponWrapper; }

private:
	ValueId value_id_ = ValueId::ShotsInMag;
	BAPVariable<int> *integer_ = nullptr;
	BAPVariable<float> *float_ = nullptr;
	const BAPVariable<WeaponInfo *> &weapon_;
	bool repeat_ = false;
};

}
