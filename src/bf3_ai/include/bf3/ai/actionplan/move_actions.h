// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ the BAPAMoveTo*, BAPAMoveTo3d* and BAPAMoveAwayFrom3dObject
// .h @c47317b
#pragma once

#include "bf3/ai/actionplan/misc_actions.h"
#include "bf3/ai/actionplan/statement.h"

#include <cstdint>
#include <memory>

namespace bf3::ai {

class Information;

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPAMoveTo.cpp @c47317b (the 0.3 m and 0.5 m obstacle-pass
// distances, the 0.25 m drift and 0.8 m reach of getTargetDir).
inline constexpr float kMoveObstacleClear = 0.3f;
inline constexpr float kMoveObstacleSteer = 0.5f;

class BAPAMoveTo : public BAPAction, public BAPAComponentSoldierPose {
public:
	~BAPAMoveTo() override = default;
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::MoveTo; }
	virtual bool is_sprinting() const { return sprinting_; }
	virtual bool is_moving_away() const { return false; }
	virtual Vec2 &current_point() { return current_point_; }
	virtual int update(Vec2 &r_point, bool &r_reached, bool &r_done, float p_unused);
	virtual bool is_finished(PlanBot &r_bot);
	virtual bool second_point(Vec2 &r_point);
	virtual bool largest_angle_diff(float &r_angle);
	virtual float target_distance();
	virtual uint32_t object() const { return kNoHandle; }
	virtual float simple_target_distance(PlanBot &r_bot);
	virtual float simple_target_distance_sqr(PlanBot &r_bot);
	virtual bool uses_pathfinding() const = 0;
	virtual bool within_distance() = 0;
	virtual bool is_stuck();

	void set_is_sprinting(PlanBot &r_bot, bool p_sprinting, const Vec3 &p_point, uint32_t p_target);
	const Vec3 &coordinate() const { return coordinate_; }
	float max_speed() const { return max_speed_; }
	float max_arrive_speed() const { return max_arrive_speed_; }
	bool target_dir(PlanBot &r_bot, Vec2 p_target, Vec2 &r_dir, Information *p_target_info, bool p_flag);
	float previous_speed() const { return previous_speed_; }
	void set_previous_speed(float p_speed) { previous_speed_ = p_speed; }
	const Vec2 &previous_heading() const { return previous_heading_; }
	void set_previous_heading(const Vec2 &p_heading) { previous_heading_ = p_heading; }
	bool path_valid() const { return path_valid_; }

protected:
	explicit BAPAMoveTo(PlanBot &r_bot);
	void take_end_condition(std::unique_ptr<BAPCondition> p_condition) { end_condition_ = std::move(p_condition); }

	bool sprinting_ = false;
	Vec3 coordinate_{};
	float max_speed_ = 0.0f;
	float max_arrive_speed_ = 0.0f;
	std::unique_ptr<BAPCondition> end_condition_;
	bool path_valid_ = false;
	float previous_speed_ = 0.0f;
	Vec2 previous_heading_{ 1.0f, 0.0f };
	Vec2 current_point_{};

private:
	uint32_t obstacle_ = kNoHandle;
	Vec2 avoid_point_{};
	float obstacle_radius_ = 0.0f;
	float avoid_distance_ = 0.0f;
	Vec2 obstacle_position_{};
	bool avoiding_ = false;
	double next_dir_time_ = -1000.0;
	Vec2 cached_dir_{};
	bool cached_result_ = false;
};

class BAPAMoveToDirect final : public BAPAMoveTo {
public:
	BAPAMoveToDirect(PlanBot &r_bot, const Vec3 &p_coordinate, float p_max_speed, float p_max_arrive_speed,
			std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id);
	int update(Vec2 &r_point, bool &r_reached, bool &r_done, float p_unused) override;
	bool uses_pathfinding() const override { return false; }
	bool within_distance() override { return false; }

private:
	Vec2 goal_{};
};

class BAPAMoveToFinding final : public BAPAMoveTo {
public:
	BAPAMoveToFinding(PlanBot &r_bot, const Vec3 &p_coordinate, float p_max_speed, float p_max_arrive_speed,
			std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id, float p_max_distance,
			float p_min_distance);
	float max_distance() const { return max_distance_; }
	int update(Vec2 &r_point, bool &r_reached, bool &r_done, float p_unused) override;
	bool is_finished(PlanBot &r_bot) override;
	bool second_point(Vec2 &r_point) override;
	bool largest_angle_diff(float &r_angle) override;
	float target_distance() override;
	bool uses_pathfinding() const override { return true; }
	bool within_distance() override;
	bool is_stuck() override;

private:
	PlanBot &bot_;
	float max_distance_ = 0.0f;
	float min_distance_ = 0.0f;
	float max_distance_sqr_ = 0.0f;
	float min_distance_sqr_ = 0.0f;
	Vec2 alternative_{};
	bool path_done_ = false;
	bool path_started_ = false;
};

class BAPAMoveToObject : public BAPAMoveTo {
public:
	BAPAMoveToObject(PlanBot &r_bot, uint32_t p_object, float p_distance, float p_max_speed, float p_max_arrive_speed,
			std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id);
	BAPStatementType id() const override { return BAPStatementType::MoveToObject; }
	bool is_finished(PlanBot &r_bot) override;
	uint32_t object() const override { return object_; }
	float simple_target_distance(PlanBot &r_bot) override;
	float simple_target_distance_sqr(PlanBot &r_bot) override;
	float distance() const { return distance_; }

protected:
	uint32_t object_ = kNoHandle;
	float distance_ = 0.0f;
	float distance_sqr_ = 0.0f;
};

class BAPAMoveToObjectDirect final : public BAPAMoveToObject {
public:
	BAPAMoveToObjectDirect(PlanBot &r_bot, uint32_t p_object, float p_distance, float p_max_speed,
			float p_max_arrive_speed, std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls,
			int p_pattern_id);
	Vec2 &current_point() override;
	bool uses_pathfinding() const override { return false; }
	bool within_distance() override { return false; }

private:
	PlanBot &bot_;
	bool mobile_ = false;
};

class BAPAMoveToObjectFinding final : public BAPAMoveToObject {
public:
	BAPAMoveToObjectFinding(PlanBot &r_bot, uint32_t p_object, float p_distance, float p_max_speed,
			float p_max_arrive_speed, std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls,
			int p_pattern_id, std::unique_ptr<BAPCondition> p_replan_condition, float p_min_distance, int p_index);
	bool is_moving_away() const override { return moving_away_; }
	int update(Vec2 &r_point, bool &r_reached, bool &r_done, float p_unused) override;
	bool is_finished(PlanBot &r_bot) override;
	bool largest_angle_diff(float &r_angle) override;
	float target_distance() override;
	float simple_target_distance(PlanBot &r_bot) override;
	float simple_target_distance_sqr(PlanBot &r_bot) override;
	bool uses_pathfinding() const override { return true; }
	bool within_distance() override;
	bool is_at_coordinate();
	void init_object_finding(float p_distance, const Vec3 &p_from, const Vec3 &p_object_position, uint32_t p_object,
			uint32_t p_primary, const Vec3 &p_flank, bool p_flanking);

private:
	PlanBot &bot_;
	std::unique_ptr<BAPCondition> replan_condition_;
	float min_distance_ = 0.0f;
	float min_distance_sqr_ = 0.0f;
	bool path_done_ = false;
	bool moving_away_ = false;
	bool path_started_ = false;
	int index_ = -1;
	double last_init_time_ = -1.0;
};

class BAPAMoveToDirection : public BAPAction, public BAPAComponentSoldierPose {
public:
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::MoveToDirection; }
	virtual int update(Vec2 &r_point, bool &r_flag);
	virtual bool is_finished(PlanBot &r_bot);
	virtual Vec2 *first_point() = 0;
	virtual Vec2 *second_point(bool &r_flag) = 0;
	// STAND-IN: the pin leaves the two direction-move slots EntryBoatMoveToDirection calls pure and unrecovered; the
	// first answers 0 and the second keeps the value. Settle: BAPAMoveToDirection's slots 10 and 11 once recovered.
	virtual int direction_slot_10() const { return 0; }
	virtual void set_direction_slot_11(int p_value) { slot_11_ = p_value; }
	int direction_slot_11() const { return slot_11_; }

	const Vec3 &point() const { return point_; }
	float max_speed() const { return max_speed_; }
	float max_arrive_speed() const { return max_arrive_speed_; }
	const Vec3 &direction() const { return direction_; }
	BAPCondition *condition() const { return condition_.get(); }
	Vec3 &state() { return state_; }
	bool flag() const { return flag_; }

protected:
	BAPAMoveToDirection(PlanBot &r_bot, const Vec3 &p_point, const Vec3 &p_direction, float p_max_speed,
			float p_max_arrive_speed, std::unique_ptr<BAPCondition> p_condition,
			std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id);

	Vec3 point_{};
	float max_speed_ = 0.0f;
	float max_arrive_speed_ = 0.0f;
	Vec3 direction_{};
	std::unique_ptr<BAPCondition> end_condition_;
	std::unique_ptr<BAPCondition> condition_;
	Vec3 state_{};
	bool flag_ = true;
	int slot_11_ = 0;
};

class BAPAMoveToDirectionDirect final : public BAPAMoveToDirection {
public:
	BAPAMoveToDirectionDirect(PlanBot &r_bot, const Vec3 &p_point, const Vec3 &p_direction, float p_max_speed,
			float p_max_arrive_speed, std::unique_ptr<BAPCondition> p_condition,
			std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id);
	Vec2 *first_point() override { return &first_point_; }
	Vec2 *second_point(bool &r_flag) override;

private:
	Vec2 first_point_{};
};

class BAPAMoveToDirectionFinding final : public BAPAMoveToDirection {
public:
	BAPAMoveToDirectionFinding(PlanBot &r_bot, const Vec3 &p_point, const Vec3 &p_direction, float p_max_speed,
			float p_max_arrive_speed, std::unique_ptr<BAPCondition> p_condition,
			std::unique_ptr<BAPCondition> p_end_condition, uint64_t p_controls, int p_pattern_id);
	Vec2 *first_point() override { return &first_point_; }
	Vec2 *second_point(bool &r_flag) override;

private:
	Vec2 first_point_{};
	Vec2 second_point_{};
};

class BAPAMoveTo3d final : public BAPAction {
public:
	BAPAMoveTo3d(PlanBot &r_bot, const Vec3 &p_point, float p_max_speed, float p_max_arrive_speed,
			std::unique_ptr<BAPCondition> p_break_condition, uint64_t p_controls, float p_distance, int p_pattern_id);
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::MoveTo; }
	bool is_finished(PlanBot &r_bot);
	float max_speed() const { return max_speed_; }
	float max_arrive_speed() const { return max_arrive_speed_; }
	BAPCondition *break_condition() const { return break_condition_.get(); }
	Vec3 *first_point() { return &point_; }
	float distance() const { return distance_; }
	Vec3 &previous_velocity() { return previous_velocity_; }
	float &previous_height() { return previous_height_; }
	float altitude() const { return altitude_; }
	Vec3 &forward() { return forward_; }
	Vec3 &up() { return up_; }
	Vec3 &right() { return right_; }

private:
	float max_speed_ = 0.0f;
	float max_arrive_speed_ = 0.0f;
	std::unique_ptr<BAPCondition> break_condition_;
	Vec3 point_{};
	Vec3 previous_velocity_{};
	float distance_ = 0.0f;
	float previous_height_ = 0.0f;
	float altitude_ = 0.0f;
	Vec3 forward_{};
	Vec3 up_{};
	Vec3 right_{};
};

class BAPAMoveTo3dDirection final : public BAPAction {
public:
	BAPAMoveTo3dDirection(const Vec3 &p_target, float p_max_speed, float p_max_arrive_speed, const Vec3 &p_direction,
			std::unique_ptr<BAPCondition> p_condition, uint64_t p_controls, float p_altitude, int p_pattern_id);
	BAPAMoveTo3dDirection(float p_distance, float p_max_speed, float p_max_arrive_speed,
			std::unique_ptr<BAPCondition> p_condition, uint64_t p_controls, float p_altitude, int p_pattern_id);
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::MoveToDirection; }
	bool is_finished(PlanBot &r_bot);
	float max_speed() const { return max_speed_; }
	float max_arrive_speed() const { return max_arrive_speed_; }
	float altitude() const { return altitude_; }
	const Vec3 &target() const { return target_; }
	const Vec3 &direction() const { return direction_; }
	Vec3 &forward() { return forward_; }
	Vec3 &up() { return up_; }
	Vec3 &right() { return right_; }
	Vec3 &previous_velocity() { return previous_velocity_; }
	Vec3 &previous_point() { return previous_point_; }
	int &state() { return state_; }

	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryPlaneMoveToDirection.cpp @c47317b (the look-ahead
	// altitude the plane entry stores; both constructors leave it unset).
	float current_altitude = 0.0f;

private:
	float max_speed_ = 0.0f;
	float max_arrive_speed_ = 0.0f;
	float altitude_ = 0.0f;
	Vec3 target_{};
	Vec3 direction_{};
	Vec3 forward_{ 1.0f, 0.0f, 0.0f };
	Vec3 up_{ 0.0f, 1.0f, 0.0f };
	Vec3 right_{ 0.0f, 0.0f, 1.0f };
	std::unique_ptr<BAPCondition> end_condition_;
	Vec3 previous_velocity_{};
	Vec3 previous_point_{};
	int state_ = 0;
	float distance_ = 0.0f;
	bool initialize_ = false;
};

class BAPAMoveTo3dObject final : public BAPAction {
public:
	BAPAMoveTo3dObject(PlanBot &r_bot, uint32_t p_object, float p_lead, float p_max_speed, float p_max_arrive_speed,
			float p_distance, std::unique_ptr<BAPCondition> p_break_condition, uint64_t p_controls, int p_pattern_id);
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::MoveToObject; }
	bool is_finished(PlanBot &r_bot);
	Vec3 *first_point();
	uint32_t object() const { return object_; }
	float lead() const { return lead_; }
	float max_speed() const { return max_speed_; }
	float max_arrive_speed() const { return max_arrive_speed_; }
	float distance() const { return distance_; }
	Vec3 &previous_velocity() { return previous_velocity_; }
	Vec3 &forward() { return forward_; }
	Vec3 &up() { return up_; }
	Vec3 &right() { return right_; }

	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/EntryPlaneMoveToObject.cpp @c47317b (the previous speed
	// and the previous height the plane entry keeps).
	float previous_speed = 0.0f;
	float previous_height = 0.0f;

private:
	PlanBot &bot_;
	uint32_t object_ = kNoHandle;
	float lead_ = 0.0f;
	float max_speed_ = 0.0f;
	float max_arrive_speed_ = 0.0f;
	float distance_ = 0.0f;
	std::unique_ptr<BAPCondition> break_condition_;
	Vec3 point_{};
	Vec3 previous_velocity_{};
	Vec3 forward_{ 0.0f, 0.0f, 1.0f };
	Vec3 up_{ 0.0f, 1.0f, 0.0f };
	Vec3 right_{ 1.0f, 0.0f, 0.0f };
	bool object_mobile_ = false;
};

class BAPAMoveAwayFrom3dObject final : public BAPAction {
public:
	BAPAMoveAwayFrom3dObject(PlanBot &r_bot, uint32_t p_object, float p_distance,
			std::unique_ptr<BAPCondition> p_condition, uint64_t p_controls, int p_pattern_id);
	bool execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) override;
	BAPStatementType id() const override { return BAPStatementType::MoveAwayFromObject; }
	bool is_finished(PlanBot &r_bot);
	Vec3 *first_point();
	uint32_t object() const { return object_; }
	float distance() const { return distance_; }
	Vec3 &previous_point() { return previous_point_; }

private:
	PlanBot &bot_;
	std::unique_ptr<BAPCondition> condition_;
	Vec3 point_{};
	uint32_t object_ = kNoHandle;
	Vec3 previous_point_{};
	float distance_ = 0.0f;
	bool mobile_ = false;
};

}
