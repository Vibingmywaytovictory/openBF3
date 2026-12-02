// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.h and BotMain.cpp @c47317b
#pragma once

#include "bf3/ai/actionplan/variables.h"
#include "bf3/ai/behaviour/patterns.h"
#include "bf3/ai/main/ai_script.h"
#include "bf3/core/result.h"

#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace bf3::ai {

class BotBehaviourManager;
class BotMain;
class BotPlan;

// WHY: BF2's behaviours ask BotMain, their side's SAI and the squad manager about the world; the host answers here.
class PatternHooks {
public:
	virtual ~PatternHooks() = default;
	virtual bool hostile_takeover_in_progress(int, AIStrategicObject *&, Vec2 &) const { return false; }
	virtual bool inside_owned_control_point(int, AIStrategicObject *&, const Vec3 &, float) const { return false; }
	virtual bool friendlies_close_to(const Vec3 &, float, int) const { return false; }
};

struct PatternSlot {
	PatternBehaviour *behaviour = nullptr;
	float weight = 0.0f;
};

class BotPatterns final : public PatternBot {
public:
	BotPatterns(BotMain &r_bot, BotPlan &r_plan) : bot_(r_bot), plan_host_(r_plan) {}

	void add(PatternBehaviour &r_behaviour, float p_weight);
	const std::vector<PatternSlot> &slots() const { return slots_; }
	int slot_of(const UrgencyGenerator *p_generator) const;
	void set_hooks(const PatternHooks *p_hooks) { hooks_ = p_hooks; }
	bool run(bool &r_ok, bool &r_finished);
	void clear();

	const PlanInterpreter &plan_interpreter() const override;
	bool is_just_spawned() override;
	BotLodLevel lod_level() const override;
	double game_time() const override;
	InfantryBody *infantry() override;
	uint32_t current_equipment() const override;
	const InformationManager *information() const override;
	PlanInput *input() override;
	int side() const override;
	double time_increase() const override;
	int player_id() const override;
	void entry_dispatched(BAPStatementType p_type) override;
	bool c4_placed() const override { return c4_.placed; }
	void place_c4(int p_type, const Vec3 &p_position, const AIStrategicObject *p_object) override;
	void remove_c4() override { c4_ = {}; }
	void set_plan_lock(bool p_lock) override;
	const Transform *camera() const override;
	void set_is_firing(bool p_firing) override;
	void set_firing_target(uint32_t p_handle) override;
	uint32_t firing_target() const override;
	sim::Tick firing_target_time() const override;

	uint32_t bot_id() const override;
	BAPStatement *plan() const override { return plan_.get(); }
	bool has_plan() const override;
	void set_plan(std::unique_ptr<BAPStatement> p_plan) override { plan_ = std::move(p_plan); }
	BAPContext &script_context() override { return context_; }
	bool plan_lock() const override;
	void invalidate_plan() override;
	void reset_all_controls(bool, bool, bool) override;
	void set_sensed_new_object() override;
	bool is_alive() const override;
	bool man_down() const override;
	BotC4State c4() const override { return c4_; }
	bool hostile_takeover_in_progress(AIStrategicObject *&r_object, Vec2 &r_position) const override;
	bool inside_owned_control_point(
			AIStrategicObject *&r_object, const Vec3 &p_position, float p_radius) const override;
	bool friendlies_close_to(const Vec3 &p_position, float p_radius, int p_side) const override;
	bool is_ordered_behaviour(uint8_t p_index) const override;
	bool is_taking_orders() const override;

private:
	BotMain &bot_;
	BotPlan &plan_host_;
	const PatternHooks *hooks_ = nullptr;
	std::vector<PatternSlot> slots_;
	std::unique_ptr<BAPStatement> plan_;
	BAPContext context_;
	BotC4State c4_;
};

core::Status create_pattern_behaviours(
		BotBehaviourManager &r_manager, std::span<const PatternBinding> p_bindings, std::vector<PatternSlot> &r_slots);

}
