// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/SensingAgent.h and SensingAgentPatterns.h @c47317b
#pragma once

#include "bf3/ai/bot/bot_senses.h"
#include "bf3/ai/knowledge/ai_object.h"

#include <array>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

namespace bf3::ai {

class Information;

class SensingPlan {
public:
	virtual ~SensingPlan() = default;
	virtual bool execute() = 0;
};

class SensingPattern {
public:
	virtual ~SensingPattern() = default;
	virtual void reset(int) {}
	virtual std::unique_ptr<SensingPlan> create_plan(const Vec3 &p_direction) = 0;
	virtual std::unique_ptr<SensingPlan> create_plan(uint32_t p_target) = 0;
};

// STAND-IN: the plan holds only its look direction or target, where the pin's four patterns build BAP look plans
// (BAPALookInDir, BAPALookAtObject, BAPAMergeSoldierInputs, BAPAResetControls). Settle: port the four patterns.
class LookPattern final : public SensingPattern {
public:
	struct Look {
		Vec3 direction{};
		uint32_t target = kNoHandle;
		uint64_t plans = 0;
	};
	std::unique_ptr<SensingPlan> create_plan(const Vec3 &p_direction) override;
	std::unique_ptr<SensingPlan> create_plan(uint32_t p_target) override;
	const Look &look() const { return look_; }

private:
	Look look_;
};

class SensingBot {
public:
	virtual ~SensingBot() = default;
	virtual bool man_down() const = 0;
	virtual bool is_fire_allowed() const = 0;
	virtual float bound_input(PlayerInputMap p_input) const = 0;
	virtual SensingPattern *sensing_pattern(int p_equipment_type) const = 0;
};

class SensingAgent {
public:
	struct FocusInformation {
		float weight = 0.0f;
		Vec3 position{};
	};
	struct QuadrantInformation {
		int quadrant = -1;
		float weight = 0.0f;
		Vec3 position{};
	};
	using QuadrantWeights = std::vector<std::pair<float, std::pair<Vec3, unsigned int>>>;

	SensingAgent(SensesOwner &r_owner, SensingBot &r_bot, BotSenses &r_senses, const SenseServices &p_services);

	void reset();
	void set_override(bool p_value);
	void delete_plan();
	void clear_plan_target_information();
	void update();
	void execute_plan();
	void disallow_override(bool p_disallow);
	void update_quad_time_urgencies(Vec2 &r_direction, bool p_turned_away);
	void calc_target_quad_from_objects(QuadrantInformation &r_info);
	void evaluate_sensed_objects();
	void evaluate_fire_objects();
	void get_quadrant_weights(QuadrantWeights &r_weights) const;
	void compute_target_quadrant(const QuadrantWeights &p_weights, QuadrantInformation &r_info);
	void check_for_plan_invalidation(const QuadrantInformation &p_info, bool p_force);
	bool target_feasible(int p_quadrant) const;
	bool is_forward(int p_quadrant, const Vec2 &p_direction) const;
	bool is_behind(int p_quadrant, const Vec2 &p_direction) const;
	bool within_cam_view(const Vec2 &p_direction) const;
	void clear_information();
	void calculate_current_period(
			const QuadrantInformation &p_info, const Information &p_equipment, const Vec2 &p_direction);
	void create_plan(SensingPattern &r_pattern, const QuadrantInformation &p_info);
	void create_dir_plan(const Vec3 &p_direction, SensingPattern &r_pattern);
	void insert_plan_direction_information(float p_weight, const Vec3 &p_direction, bool p_flag);
	void set_quad_seen();
	bool compute_quadrants_from_position(const Vec3 &p_position, int *r_quadrants) const;
	bool quad_in_focus(int p_quadrant) const;
	static bool quad_position(int p_quadrant, Vec2 &r_position);

	void set_sensed_new_object() { sensed_new_ = true; }
	void set_override_time(double p_time) { override_time_ = p_time; }
	const Vec2 &move_direction() const { return move_direction_; }
	void set_move_direction(const Vec2 &p_direction) { move_direction_ = p_direction; }

	SensingPlan *plan() const { return plan_.get(); }
	int focus_quadrant() const { return focus_quadrant_; }
	float focus_weight() const { return focus_weight_; }
	bool focus_seen() const { return focus_seen_; }
	bool quadrant_plan() const { return quadrant_plan_; }
	float current_period() const { return current_period_; }
	const std::vector<float> &quadrant_weights() const { return quadrant_weights_; }
	const std::vector<FocusInformation> &sensed_focus() const { return sensed_focus_; }
	const std::vector<FocusInformation> &fire_focus() const { return fire_focus_; }

private:
	double now() const;
	const Information *equipment() const;
	Vec3 camera_forward(const Information &p_equipment) const;
	float random_between(float p_lo, float p_hi);
	int random_quadrant();

	SensesOwner &owner_;
	SensingBot &bot_;
	BotSenses &senses_;
	SenseServices services_;
	std::vector<FocusInformation> sensed_focus_;
	std::vector<FocusInformation> fire_focus_;
	int focus_quadrant_ = -1;
	float focus_weight_ = 0.0f;
	Vec3 focus_position_{};
	bool focus_seen_ = false;
	std::vector<float> quadrant_weights_;
	uint32_t plan_target_ = 0;
	Vec3 plan_direction_{};
	float plan_weight_ = 0.0f;
	Vec2 move_direction_{};
	double last_update_ = 0.0;
	bool sensed_new_ = false;
	bool enemy_fire_booked_ = false;
	bool override_ = false;
	double override_time_ = 0.0;
	bool override_disallowed_ = false;
	bool focus_ahead_of_move_ = false;
	std::unique_ptr<SensingPlan> plan_;
	bool plan_invalid_ = true;
	bool quadrant_plan_ = true;
	float current_period_ = 0.0f;
};

}
