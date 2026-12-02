// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviourPattern/PlanGenerator.h, BBPPattern.h and
// AIBotBehaviour/BotBehaviour.h @c47317b
#pragma once

#include "bf3/ai/actionplan/statement.h"
#include "bf3/ai/actionplan/variables.h"
#include "bf3/ai/behaviour/urgency_merger.h"
#include "bf3/ai/bot/waypoints.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>

namespace bf3::ai {

class Information;
class UrgeCurve;
struct SensedObject;

struct BotC4State {
	bool placed = false;
	int placement_type = 0;
	AIStrategicObject *object = nullptr;
	Vec3 position{};
};

// WHY: BF2's behaviours and patterns call BotMain, their side's SAI and the squad manager themselves; a bot that runs
// them answers those calls here, and the rest default.
class PatternBot : public PlanBot {
public:
	virtual uint32_t bot_id() const = 0;
	virtual BAPStatement *plan() const = 0;
	virtual bool has_plan() const = 0;
	virtual void set_plan(std::unique_ptr<BAPStatement> p_plan) = 0;
	virtual BAPContext &script_context() = 0;
	virtual bool plan_lock() const { return false; }
	virtual void invalidate_plan() {}
	virtual void clear_request_action() {}
	virtual void reset_all_controls(bool, bool, bool) {}
	virtual void set_sensed_new_object() {}
	virtual bool is_alive() const { return false; }
	virtual bool man_down() const { return false; }
	virtual const std::map<uint32_t, SensedObject *> *sensed_objects() const { return nullptr; }
	virtual BotC4State c4() const { return {}; }
	virtual bool hostile_takeover_in_progress(AIStrategicObject *&, Vec2 &) const { return false; }
	virtual bool inside_owned_control_point(AIStrategicObject *&, const Vec3 &, float) const { return false; }
	virtual bool friendlies_close_to(const Vec3 &, float, int) const { return false; }
	// WHY: IAIPathfinding::trace is not ported (bf3_sim has no nav trace query), so the host answers it.
	virtual bool nav_trace(const Vec3 &, uint64_t, uint32_t, int, const Vec3 &, int) const { return false; }
	virtual WaypointList *waypoints() const { return nullptr; }
	virtual WaypointBot waypoint_bot() const { return {}; }
	virtual bool is_ordered_behaviour(uint8_t) const { return false; }
	virtual bool is_taking_orders() const { return false; }
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMemory.cpp @c47317b (the memory float BBMoveToFixed scales an
	// ordered urge by starts at 1; the pin leaves it unnamed).
	virtual float memory_order_weight() const { return 1.0f; }
	virtual void add_to_move_inclination(float) {}
	virtual void insert_behaviour_information(float, const Vec3 &, uint8_t) {}
};

template <class T> class PerBot {
public:
	explicit PerBot(const T &p_initial = T{}) : initial_(p_initial) {}
	T &operator[](uint32_t p_bot) {
		if (p_bot >= values_.size()) {
			values_.resize(size_t(p_bot) + 1, initial_);
		}
		return values_[p_bot];
	}
	T at(uint32_t p_bot) const { return p_bot < values_.size() ? values_[p_bot] : initial_; }

private:
	T initial_;
	// WHY: a deque, as std::vector<bool> hands out no bool reference.
	std::deque<T> values_;
};

// WHY: the bot owns its plan, so a pattern hands a new tree back and drops or keeps the bot's plan through set_plan.
class PlanGenerator {
public:
	virtual ~PlanGenerator() = default;
	virtual std::unique_ptr<BAPStatement> create_plan(PatternBot &r_bot) = 0;
	virtual bool is_initiated(uint32_t p_bot) const = 0;
	virtual void un_init(uint32_t p_bot) = 0;
	virtual void force_initiated(uint32_t p_bot) = 0;
};

class BBPPattern : public PlanGenerator {
public:
	bool is_initiated(uint32_t p_bot) const override { return initiated_.at(p_bot); }
	void un_init(uint32_t p_bot) override { initiated_[p_bot] = false; }
	void force_initiated(uint32_t p_bot) override { initiated_[p_bot] = true; }

protected:
	PerBot<bool> initiated_{ false };
};

void drop_plan(PatternBot &r_bot);
bool keeps_plan(const PatternBot &p_bot, int p_pattern_id);

class PatternBehaviour : public UrgencyGenerator {
public:
	PatternBehaviour(uint8_t p_index, uint8_t p_queue, std::unique_ptr<PlanGenerator> p_pattern,
			const UrgeCurve *p_curve, const float *p_modifiers, bool p_target_changed = true);

	float urgency(Bot *p_bot) override;
	float active_urgency(Bot *p_bot) override;
	float update_active_urgency(Bot *p_bot) override;
	bool has_changed_target(Bot *p_bot) override;
	bool quotient_changed(Bot *p_bot, float p_low, float p_high) override;
	bool has_changed(Bot *p_bot, float p_low, float p_high) override;
	UrgencyGenerator *chosen_generator() override { return this; }
	void reset(Bot *p_bot) override;
	virtual float calculate_urgency(PatternBot &r_bot, bool p_recalculate, float p_modifier) = 0;
	virtual BAPStatement *generate_plan(PatternBot &r_bot);
	virtual bool is_applicable(const Information *, const PatternBot &) const { return true; }

	uint8_t index() const { return index_; }
	uint8_t queue() const { return queue_; }
	const float *modifiers() const { return modifiers_; }
	const UrgeCurve *urge_curve() const { return curve_; }
	PlanGenerator *pattern() const { return pattern_.get(); }
	float urgency_of(uint32_t p_bot) const { return urgency_.at(p_bot); }
	bool target_changed_of(uint32_t p_bot) const { return target_changed_.at(p_bot); }
	uint32_t target_of(uint32_t p_bot) const { return targets_.at(p_bot); }

protected:
	uint8_t index_ = 0;
	uint8_t queue_ = 0;
	std::unique_ptr<PlanGenerator> pattern_;
	PerBot<float> urgency_{ 0.0f };
	const float *modifiers_ = nullptr;
	PerBot<bool> target_changed_{ true };
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotBehaviour/BotBehaviour.cpp @c47317b (the constructor's 1e-5f).
	PerBot<float> active_urgency_{ 1e-5f };
	const UrgeCurve *curve_ = nullptr;
	// STAND-IN: a target never written reads kNoHandle, where the pin's RunOverSoldier, C4 and Triggerable leave theirs
	// uninitialised. Settle: none possible, the pin's value there is indeterminate.
	PerBot<uint32_t> targets_{ kNoHandle };
};

}
