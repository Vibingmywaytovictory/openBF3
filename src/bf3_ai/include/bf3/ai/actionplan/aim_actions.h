// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ the BAPAAimAt and BAPAAimAt3d families and the BAPALook
// family (BAPALookAhead, BAPALookAtObject, BAPALookAtPoint, BAPALookInDir) .h and .cpp @c47317b
#pragma once

#include "bf3/ai/actionplan/aimer.h"
#include "bf3/ai/actionplan/statement.h"
#include "bf3/ai/actionplan/variables.h"

#include <array>
#include <cstdint>
#include <memory>

namespace bf3::ai {

enum class AimAtType : int { Point = 0, Object = 1 };

struct AimShot {
	Transform origin;
	Vec3 own_speed{};
	float accuracy = kSoldierAimAccuracy;
	float drag = 0.0f;
	float speed = 0.0f;
	float gravity_modifier = 1.0f;
	bool high_arc = false;
};

class BAPAAimAt : public BAPAction {
public:
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::AimAt; }
	virtual AimAtType aim_at_type() const = 0;
	virtual bool aim_vec(const AimShot &p_shot, Vec3 &r_direction, PlanBot &r_bot) = 0;
	virtual bool vector_to_target(const Vec3 &p_from, Vec3 &r_out) const = 0;

	const Transform &aimer_transform() const { return aimer_transform_; }
	bool is_aiming_valid() const { return valid_; }
	bool last_aim_vec(Vec3 &r_out) const;
	bool predicted_position(Vec3 &r_out) const;
	bool impact_time(double &r_out) const;
	bool impact_position(Vec3 &r_out, double p_time) const;
	float average_pitch_angle() const;
	BAPCondition &end_condition() const { return *end_condition_; }
	const Vec3 &offset() const { return offset_; }

	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryMouseTurretAimAt.cpp @c47317b (the yaw error and the
	// ten-sample pitch-error ring the aim entries write).
	float last_yaw_error = 0.0f;
	std::array<float, 10> pitch_errors{};
	int pitch_index = 0;

protected:
	BAPAAimAt(std::unique_ptr<BAPCondition> p_end_condition, const Vec3 &p_offset, uint64_t p_controls,
			int p_pattern_id, const BAPVariable<bool> *p_override_valid, const BAPVariable<Vec3> *p_override_aim);

	bool solve(const AimShot &p_shot, const Vec3 &p_relative, const Vec3 &p_target_velocity, const Vec3 &p_correction,
			double p_now, PlanBot &r_bot);
	static Vec3 correct_aim(PlanBot &r_bot);

	std::unique_ptr<BAPCondition> end_condition_;
	Vec3 offset_{};
	Aimer aimer_;
	Transform aimer_transform_;
	Vec3 last_aim_{};
	Vec3 predicted_{};
	double impact_time_ = 0.0;
	bool valid_ = false;
	const BAPVariable<bool> *override_valid_ = nullptr;
	const BAPVariable<Vec3> *override_aim_ = nullptr;
};

class BAPAAimAtObject final : public BAPAAimAt {
public:
	BAPAAimAtObject(PlanBot &r_bot, uint32_t p_target, const Vec3 &p_offset,
			std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id, bool p_use_center,
			const BAPVariable<bool> *p_override_valid = nullptr, const BAPVariable<Vec3> *p_override_aim = nullptr);

	AimAtType aim_at_type() const override { return AimAtType::Object; }
	bool aim_vec(const AimShot &p_shot, Vec3 &r_direction, PlanBot &r_bot) override;
	bool vector_to_target(const Vec3 &p_from, Vec3 &r_out) const override;
	uint32_t target() const { return target_; }

private:
	PlanBot &bot_;
	uint32_t target_ = kNoHandle;
	bool use_center_ = false;
};

class BAPAAimAtPoint final : public BAPAAimAt {
public:
	BAPAAimAtPoint(PlanBot &r_bot, const BAPVariable<Vec3> &p_point, const Vec3 &p_offset,
			std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id,
			const BAPVariable<bool> *p_override_valid = nullptr, const BAPVariable<Vec3> *p_override_aim = nullptr);

	AimAtType aim_at_type() const override { return AimAtType::Point; }
	bool aim_vec(const AimShot &p_shot, Vec3 &r_direction, PlanBot &r_bot) override;
	bool vector_to_target(const Vec3 &p_from, Vec3 &r_out) const override;

private:
	PlanBot &bot_;
	const BAPVariable<Vec3> &point_;
};

class BAPAAimAt3d : public BAPAction {
public:
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::AimAt; }
	virtual AimAtType aim_at_type() const = 0;
	virtual bool vector_to_target(const Vec3 &p_from, Vec3 &r_out) const = 0;
	virtual bool aim_vec(const AimShot &p_shot, Vec3 &r_direction) = 0;

	const Transform &aimer_transform() const { return aimer_transform_; }
	bool is_aim_vec_valid() const { return valid_; }
	bool last_aim_vec(Vec3 &r_out) const;
	bool predicted_position(Vec3 &r_out) const;
	bool impact_time(double &r_out) const;
	bool impact_position(Vec3 &r_out, double p_time) const;
	bool nearest_impact_position(Vec3 &r_out, double &r_time) const;
	void predicted_position(double p_time, double p_now, Vec3 &r_out) const;
	BAPCondition &condition() const { return *condition_; }
	float first_limit() const { return first_limit_; }
	float second_limit() const { return second_limit_; }

	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryHeliAimAt.cpp @c47317b (the equipment frame, the
	// previous velocity and steering and the yaw, pitch and height errors the helicopter aim entry keeps here).
	Vec3 facing{ 1.0f, 0.0f, 0.0f };
	Vec3 right{ 0.0f, 0.0f, 1.0f };
	Vec3 up{ 0.0f, 1.0f, 0.0f };
	Vec3 previous_velocity{};
	std::array<float, 4> errors{};
	Vec3 previous_steer{ 0.0f, 0.0f, 1.0f };

protected:
	BAPAAimAt3d(std::unique_ptr<BAPCondition> p_condition, const Vec3 &p_offset, uint64_t p_controls, int p_pattern_id,
			float p_first_limit, float p_second_limit);

	std::unique_ptr<BAPCondition> condition_;
	Vec3 offset_{};
	Vec3 last_aim_{};
	Vec3 predicted_{};
	Transform aimer_transform_;
	double impact_time_ = 0.0;
	bool valid_ = false;
	Aimer aimer_;
	float first_limit_ = 0.0f;
	float second_limit_ = 0.0f;
};

class BAPAAimAtObject3d final : public BAPAAimAt3d {
public:
	BAPAAimAtObject3d(PlanBot &r_bot, uint32_t p_target, const Vec3 &p_offset,
			std::unique_ptr<BAPCondition> p_condition, uint64_t p_controls, int p_pattern_id, float p_first_limit,
			float p_second_limit);

	AimAtType aim_at_type() const override { return AimAtType::Object; }
	bool vector_to_target(const Vec3 &p_from, Vec3 &r_out) const override;
	bool aim_vec(const AimShot &p_shot, Vec3 &r_direction) override;
	uint32_t target() const { return target_; }

private:
	PlanBot &bot_;
	uint32_t target_ = kNoHandle;
};

class BAPAAimAtPoint3d final : public BAPAAimAt3d {
public:
	BAPAAimAtPoint3d(PlanBot &r_bot, const Vec3 &p_point, const Vec3 &p_offset,
			std::unique_ptr<BAPCondition> p_condition, uint64_t p_controls, int p_pattern_id, float p_first_limit,
			float p_second_limit);

	AimAtType aim_at_type() const override { return AimAtType::Point; }
	bool vector_to_target(const Vec3 &p_from, Vec3 &r_out) const override;
	bool aim_vec(const AimShot &p_shot, Vec3 &r_direction) override;
	const Vec3 &point() const { return point_; }

private:
	PlanBot &bot_;
	Vec3 point_{};
};

class BAPALook : public BAPAction {
public:
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::LookAt; }
	virtual Vec3 look_direction(bool &r_ok) = 0;

	BAPCondition &end_condition() const { return *end_condition_; }
	float look_speed() const { return look_speed_; }

	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryMouseTurretLookAt.cpp @c47317b (the regulator's
	// deviation and last control and the camera forward the look entries keep here).
	float deviation = 0.0f;
	float last_control = 0.0f;
	Vec3 camera_forward{};

protected:
	BAPALook(float p_look_speed, std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id) :
			BAPAction(p_pattern_id, p_controls), end_condition_(std::move(p_end_condition)), look_speed_(p_look_speed) {
	}

	std::unique_ptr<BAPCondition> end_condition_;
	float look_speed_ = 0.0f;
};

class BAPALookAhead final : public BAPALook {
public:
	BAPALookAhead(PlanBot &r_bot, float p_look_speed, std::unique_ptr<BAPCondition> p_end_condition,
			uint64_t p_controls, int p_pattern_id) :
			BAPALook(p_look_speed, std::move(p_end_condition), p_controls, p_pattern_id), bot_(r_bot),
			equipment_(r_bot.current_equipment()) {}

	Vec3 look_direction(bool &r_ok) override;

private:
	PlanBot &bot_;
	uint32_t equipment_ = kNoHandle;
};

class BAPALookAtObject final : public BAPALook {
public:
	BAPALookAtObject(PlanBot &r_bot, uint32_t p_target, float p_look_speed,
			std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id,
			const BAPVariable<Vec3> *p_target_position, float p_height_offset) :
			BAPALook(p_look_speed, std::move(p_end_condition), p_controls, p_pattern_id), bot_(r_bot),
			target_(p_target), target_position_(p_target_position), height_offset_(p_height_offset) {}

	Vec3 look_direction(bool &r_ok) override;

private:
	PlanBot &bot_;
	uint32_t target_ = kNoHandle;
	const BAPVariable<Vec3> *target_position_ = nullptr;
	float height_offset_ = 0.0f;
};

class BAPALookAtPoint final : public BAPALook {
public:
	BAPALookAtPoint(const Vec3 &p_point, PlanBot &r_bot, float p_look_speed,
			std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id) :
			BAPALook(p_look_speed, std::move(p_end_condition), p_controls, p_pattern_id), point_(p_point), bot_(r_bot) {
	}

	Vec3 look_direction(bool &r_ok) override;

private:
	Vec3 point_{};
	PlanBot &bot_;
};

class BAPALookInDir final : public BAPALook {
public:
	BAPALookInDir(const Vec3 &p_direction, float p_look_speed, std::unique_ptr<BAPCondition> p_end_condition,
			uint64_t p_controls, int p_pattern_id) :
			BAPALook(p_look_speed, std::move(p_end_condition), p_controls, p_pattern_id), direction_(p_direction) {}

	Vec3 look_direction(bool &r_ok) override {
		r_ok = true;
		return direction_;
	}

private:
	Vec3 direction_{};
};

}
