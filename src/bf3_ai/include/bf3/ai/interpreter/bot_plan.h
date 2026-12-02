#pragma once

#include "bf3/ai/actionplan/flow_control.h"
#include "bf3/ai/actionplan/variables.h"
#include "bf3/ai/bot/infantry.h"
#include "bf3/ai/interpreter/bap_interpreter.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace bf3::ai {

struct PlanArgs {
	MoveGoal move = MoveGoal::Roam;
	Vec3 point{};
	ObjectGoal object = ObjectGoal::Target;
	PoseRequest pose = PoseRequest::Crouch;
	TriggerKind trigger = TriggerKind::Aimed;
	SenseFocus focus = SenseFocus::Target;
};

// WHY: a behaviour's steps run in one never-finishing parallel combiner, as BotScript is only the statement root.
class BotPlan final : public PlanBot {
public:
	explicit BotPlan(InfantryBody &r_body, const PlanInterpreter &p_interpreter = infantry_interpreter());

	void clear(InfantryActivity p_activity);
	bool add(BAPStatementType p_type, const PlanArgs &p_args);
	void fire_on(uint32_t p_target);
	bool execute(Bot *p_bot);

	InfantryBody &body() const { return body_; }
	InfantryActivity activity() const { return activity_; }
	const BAPCombinerParallel &root() const { return *root_; }
	BAPContext &context() { return context_; }

	const PlanInterpreter &plan_interpreter() const override { return interpreter_; }
	bool is_just_spawned() override;
	BotLodLevel lod_level() const override;
	double game_time() const override;
	InfantryBody *infantry() override { return &body_; }
	uint32_t current_equipment() const override;
	const InformationManager *information() const override { return information_; }
	PlanInput *input() override { return &input_; }
	int side() const override;
	double time_increase() const override;
	void set_information(const InformationManager *p_information) { information_ = p_information; }
	void bind(Bot *p_bot) { owner_ = bot_ = p_bot; }
	const Transform *camera() const override { return camera_; }
	void set_camera(const Transform *p_camera) { camera_ = p_camera; }
	void set_is_firing(bool p_firing) override;
	void set_firing_target(uint32_t p_handle) override;
	uint32_t firing_target() const override;
	sim::Tick firing_target_time() const override;
	void entry_dispatched(BAPStatementType p_type) override { ++entry_runs_[size_t(p_type)]; }
	uint64_t entry_runs(BAPStatementType p_type) const { return entry_runs_[size_t(p_type)]; }

private:
	std::array<uint64_t, kBAPStatementTypeCount> entry_runs_{};
	InfantryBody &body_;
	const PlanInterpreter &interpreter_;
	Bot *bot_ = nullptr;
	Bot *owner_ = nullptr;
	const Transform *camera_ = nullptr;
	const InformationManager *information_ = nullptr;
	PlanInput input_;
	BAPCombinerParallel *root_ = nullptr;
	std::unique_ptr<BAPStatement> top_;
	BAPContext context_;
	InfantryActivity activity_ = InfantryActivity::Idle;
	bool spawn_pending_ = false;
};

}
