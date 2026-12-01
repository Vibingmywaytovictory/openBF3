// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ BAPATurn, BAPATurnTowardsDirection, BAPATurnTowardsObject,
// BAPARoll3d and BAPAResetControls .h and .cpp @c47317b
#pragma once

#include "bf3/ai/actionplan/statement.h"

#include <cstdint>
#include <memory>

namespace bf3::ai {

class BAPATurn : public BAPAction {
public:
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::Turn; }
	virtual Vec3 direction(bool &r_ok) = 0;

	BAPCondition &end_condition() const { return *end_condition_; }
	float turn_speed() const { return turn_speed_; }
	float speed_magnitude() const { return speed_magnitude_; }
	const Vec3 &last_forward() const { return last_forward_; }
	void set_turned(const Vec3 &p_forward, float p_speed_magnitude) {
		last_forward_ = p_forward;
		speed_magnitude_ = p_speed_magnitude;
	}

protected:
	BAPATurn(float p_turn_speed, std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id) :
			BAPAction(p_pattern_id, p_controls), end_condition_(std::move(p_end_condition)), turn_speed_(p_turn_speed) {
	}

	std::unique_ptr<BAPCondition> end_condition_;
	float turn_speed_ = 0.0f;
	float speed_magnitude_ = 0.0f;
	Vec3 last_forward_{};
};

class BAPATurnTowardsDirection final : public BAPATurn {
public:
	BAPATurnTowardsDirection(const Vec3 &p_direction, float p_turn_speed, std::unique_ptr<BAPCondition> p_end_condition,
			uint64_t p_controls, int p_pattern_id) :
			BAPATurn(p_turn_speed, std::move(p_end_condition), p_controls, p_pattern_id), direction_(p_direction) {}

	Vec3 direction(bool &r_ok) override {
		r_ok = true;
		return direction_;
	}

private:
	Vec3 direction_{};
};

class BAPATurnTowardsObject final : public BAPATurn {
public:
	BAPATurnTowardsObject(PlanBot &r_bot, uint32_t p_target, float p_turn_speed,
			std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id) :
			BAPATurn(p_turn_speed, std::move(p_end_condition), p_controls, p_pattern_id), bot_(r_bot),
			target_(p_target) {}

	Vec3 direction(bool &r_ok) override;
	uint32_t target() const { return target_; }

private:
	PlanBot &bot_;
	uint32_t target_ = kNoHandle;
};

class BAPARoll3d final : public BAPAction {
public:
	BAPARoll3d(PlanBot &r_bot, int p_direction, float p_roll, float p_max_speed,
			std::unique_ptr<BAPCondition> p_break_condition, uint64_t p_controls, int p_pattern_id);

	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::Roll3d; }
	float max_speed() const { return max_speed_; }
	float roll() const { return roll_; }
	int direction() const { return direction_; }
	float initial_altitude() const { return initial_altitude_; }
	const Vec3 &flat_facing() const { return flat_facing_; }
	const Vec3 &start_up() const { return start_up_; }
	BAPCondition &break_condition() const { return *break_condition_; }

	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryPlaneRoll.cpp @c47317b (the roll state the plane
	// entry reads and writes in place).
	Vec3 forward{};
	Vec3 up{};
	Vec3 right{};
	Vec3 last_up{};
	float previous_y = 0.0f;
	float rolled = 0.0f;

private:
	float max_speed_ = 0.0f;
	float roll_ = 0.0f;
	int direction_ = 0;
	float initial_altitude_ = 0.0f;
	Vec3 flat_facing_{};
	Vec3 start_up_{};
	std::unique_ptr<BAPCondition> break_condition_;
};

class BAPAResetControls final : public BAPAction {
public:
	BAPAResetControls(bool p_move, bool p_look, bool p_trigger, int p_pattern_id) :
			BAPAction(p_pattern_id, 0), move_(p_move), look_(p_look), trigger_(p_trigger) {}
	BAPAResetControls(PlayerInputMap p_input, int p_pattern_id);

	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::ResetControls; }
	bool has_single_input() const { return controls_ != 0; }
	PlayerInputMap input() const { return input_; }
	bool move() const { return move_; }
	bool look() const { return look_; }
	bool trigger() const { return trigger_; }

private:
	bool move_ = false;
	bool look_ = false;
	bool trigger_ = false;
	PlayerInputMap input_ = PlayerInputMap::Yaw;
};

}
