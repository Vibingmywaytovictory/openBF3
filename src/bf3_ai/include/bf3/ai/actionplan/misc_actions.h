// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ BAPAChangeWeapon to BAPAUseFlareOnMissileLock (the misc
// actions), BAPATriggerContinously, BAPAComponentSoldierPose and BAPExpression .h and .cpp @c47317b
#pragma once

#include "bf3/ai/actionplan/statement.h"
#include "bf3/ai/actionplan/variables.h"

#include <cstdint>
#include <memory>

namespace bf3::ai {

class WeaponInfo;

class BAPAChangeWeapon final : public BAPAction {
public:
	BAPAChangeWeapon(PlanBot &r_bot, int p_weapon_index, int p_pattern_id);
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::ChangeWeapon; }
	int weapon_index() const { return weapon_index_; }

private:
	int weapon_index_ = 0;
	WeaponInfo *weapon_ = nullptr;
};

class BAPADebug final : public BAPAction {
public:
	explicit BAPADebug(int p_value) : value_(p_value) {}
	bool execute(PlanBot &, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::Debug; }
	int value() const { return value_; }

private:
	int value_ = 0;
};

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPExpression.h @c47317b (an expression has one unnamed slot
// that BAPAEvaluate calls; neither shipped image constructs one).
class BAPExpression {
public:
	virtual ~BAPExpression() = default;
	virtual void evaluate() = 0;
};

class BAPAEvaluate final : public BAPAction {
public:
	explicit BAPAEvaluate(std::unique_ptr<BAPExpression> p_expression) : expression_(std::move(p_expression)) {}
	bool execute(PlanBot &, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::Evaluate; }

private:
	std::unique_ptr<BAPExpression> expression_;
};

class BAPAForgetTarget final : public BAPAction {
public:
	explicit BAPAForgetTarget(uint32_t p_target) : target_(p_target) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::ForgetTarget; }

private:
	uint32_t target_ = kNoHandle;
};

class BAPAHonkHorn final : public BAPAction {
public:
	BAPAHonkHorn(uint32_t p_object, int p_pattern_id) : BAPAction(p_pattern_id), object_(p_object) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::HonkHorn; }

private:
	uint32_t object_ = kNoHandle;
};

class BAPANotifyBot final : public BAPAction {
public:
	enum class Type : int { SensedObject = 0 };

	BAPANotifyBot(Type p_type, const BAPVariable<int> &p_amount, const BAPVariable<uint32_t> &p_object) :
			type_(p_type), amount_(p_amount), object_(p_object) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::NotifyBot; }

private:
	Type type_ = Type::SensedObject;
	const BAPVariable<int> &amount_;
	const BAPVariable<uint32_t> &object_;
};

class BAPAOverrideSensingAgent final : public BAPAction {
public:
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::OverrideSensingAgent; }
};

class BAPAPhysicsEnable final : public BAPAction {
public:
	explicit BAPAPhysicsEnable(bool p_enable) : enable_(p_enable) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::PhysicsEnable; }
	bool enable() const { return enable_; }

private:
	bool enable_ = true;
};

class BAPAPlaceC4 final : public BAPAction {
public:
	BAPAPlaceC4(int p_placement_type, const AIStrategicObject *p_target, bool p_place) :
			placement_type_(p_placement_type), target_(p_target), place_(p_place) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::PlaceC4; }

private:
	int placement_type_ = 0;
	const AIStrategicObject *target_ = nullptr;
	bool place_ = true;
};

class BAPARevive final : public BAPAction {
public:
	explicit BAPARevive(int p_pattern_id) : BAPAction(p_pattern_id) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::Revive; }

private:
	bool fire_pressed_ = false;
};

class BAPARunOverObject final : public BAPAction {
public:
	BAPARunOverObject(uint32_t p_object, uint64_t p_controls, int p_pattern_id) :
			BAPAction(p_pattern_id), object_(p_object), run_over_controls_(p_controls) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::RunOverObject; }
	uint64_t run_over_controls() const { return run_over_controls_; }

private:
	uint32_t object_ = kNoHandle;
	uint64_t run_over_controls_ = 0;
};

class BAPASendRadioMessage final : public BAPAction {
public:
	BAPASendRadioMessage(
			int p_type, int p_channel, unsigned p_priority, float p_delay, int p_pattern_id, int p_target) :
			BAPAction(p_pattern_id), type_(p_type), channel_(p_channel), priority_(p_priority), target_(p_target),
			delay_(p_delay) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::SendRadioMessage; }

private:
	int type_ = 0;
	int channel_ = 0;
	unsigned priority_ = 0;
	int target_ = -1;
	float delay_ = 0.0f;
};

class BAPASetSensingAgentFocus final : public BAPAction {
public:
	BAPASetSensingAgentFocus(float p_weight, uint32_t p_target, int p_pattern_id, bool p_flag) :
			BAPAction(p_pattern_id), weight_(p_weight), flag_(p_flag), target_(p_target), is_target_(true) {}
	BAPASetSensingAgentFocus(float p_weight, const Vec3 &p_direction, int p_pattern_id, bool p_flag) :
			BAPAction(p_pattern_id), weight_(p_weight), flag_(p_flag), direction_(p_direction), is_target_(false) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::SetSensingAgentFocus; }

private:
	float weight_ = 0.0f;
	bool flag_ = false;
	uint32_t target_ = kNoHandle;
	Vec3 direction_{};
	bool is_target_ = true;
};

class BAPATriggerContinously final : public BAPAction {
public:
	BAPATriggerContinously(PlayerInputMap p_input, std::unique_ptr<BAPCondition> p_start,
			std::unique_ptr<BAPCondition> p_stop, std::unique_ptr<BAPCondition> p_abort, uint64_t p_controls,
			int p_pattern_id, double p_now, double p_duration) :
			BAPAction(p_pattern_id, p_controls), input_(p_input), start_(std::move(p_start)), stop_(std::move(p_stop)),
			abort_(std::move(p_abort)), end_time_(p_now + p_duration) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::TriggerContinously; }
	PlayerInputMap input() const { return input_; }
	BAPCondition &start_condition() const { return *start_; }
	BAPCondition *stop_condition() const { return stop_.get(); }
	BAPCondition *abort_condition() const { return abort_.get(); }
	double end_time() const { return end_time_; }
	bool started = false;

private:
	PlayerInputMap input_ = PlayerInputMap::Fire;
	std::unique_ptr<BAPCondition> start_;
	std::unique_ptr<BAPCondition> stop_;
	std::unique_ptr<BAPCondition> abort_;
	double end_time_ = 0.0;
};

class BAPAUpdateVehicle final : public BAPAction {
public:
	explicit BAPAUpdateVehicle(int p_pattern_id) : BAPAction(p_pattern_id) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::UpdateVehicle; }
};

class BAPAUseFlareOnMissileLock final : public BAPAction {
public:
	BAPAUseFlareOnMissileLock(uint64_t p_controls, int p_pattern_id) : BAPAction(p_pattern_id, p_controls) {}
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::UseFlareOnMissileLock; }

private:
	double lock_time_ = -1.0;
	bool locked_ = false;
};

class BAPAComponentSoldierPose {
public:
	BAPAComponentSoldierPose(SoldierPose p_normal, SoldierPose p_incoming_fire, float p_fire_objects_threshold,
			SoldierPose p_danger, float p_control_threshold, uint32_t p_object, float p_time_duration,
			AIRandom &r_random);
	virtual ~BAPAComponentSoldierPose() = default;

	void set_normal_pose(SoldierPose p_pose) { normal_pose_ = p_pose; }
	void set_incoming_fire_pose(SoldierPose p_pose) { incoming_fire_pose_ = p_pose; }
	void set_fire_objects_threshold(float p_threshold) { fire_objects_threshold_ = p_threshold; }
	void set_danger_pose(SoldierPose p_pose) { danger_pose_ = p_pose; }
	void set_control_threshold(float p_threshold) { control_threshold_ = p_threshold; }
	void set_time_duration(float p_duration) { time_duration_ = p_duration; }
	SoldierPose normal_pose(const PlanBot &p_bot) const;
	SoldierPose incoming_fire_pose() const { return incoming_fire_pose_; }
	float fire_objects_threshold() const { return fire_objects_threshold_; }
	SoldierPose danger_pose() const { return danger_pose_; }
	float control_threshold() const { return control_threshold_; }
	float time_duration() const { return time_duration_; }
	SoldierPose current_pose() const { return current_pose_; }
	SoldierPose compute_current_pose(
			float p_incoming_fire, float p_control, double p_time, PlanBot &r_bot, const Vec3 &p_position);

private:
	bool object_forces_crouch(const PlanBot &p_bot) const;

	SoldierPose normal_pose_ = SoldierPose::Standing;
	SoldierPose incoming_fire_pose_ = SoldierPose::Standing;
	float fire_objects_threshold_ = 0.0f;
	SoldierPose danger_pose_ = SoldierPose::Standing;
	SoldierPose current_pose_ = SoldierPose::Standing;
	float control_threshold_ = 0.0f;
	float time_duration_ = 0.0f;
	double last_change_time_ = 0.0;
	uint32_t object_ = kNoHandle;
};

}
