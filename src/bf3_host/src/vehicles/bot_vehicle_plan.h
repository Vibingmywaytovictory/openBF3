#pragma once

#include "bf3/ai/actionplan/statement.h"
#include "bf3/ai/interpreter/bap_interpreter.h"
#include "bf3/ai/knowledge/information_factory.h"
#include "bf3/ai/knowledge/knowledge_context.h"
#include "bf3/ai/main/ai_random.h"
#include "bf3/sim/command.h"
#include "bf3/sim/sim_types.h"

#include <cstdint>
#include <memory>

namespace bf3::host {

class HullObject;

// WHY: a seated bot's plan statements run on its vehicle, BF2's current equipment; the host's vehicles carry no AI
// object of their own, so each seat keeps one for its hull and reads the plan's drive inputs back into its command.
class VehiclePlanBot final : public ai::PlanBot, public ai::AiTimer {
public:
	VehiclePlanBot();
	~VehiclePlanBot() override;
	VehiclePlanBot(const VehiclePlanBot &) = delete;
	VehiclePlanBot &operator=(const VehiclePlanBot &) = delete;

	struct Hull {
		core::Transform transform;
		sim::Vec3 velocity{};
		sim::Vec3 angular_velocity{};
		float radius = 0.0f;
		float smallest_radius = 0.0f;
		float max_speed = 0.0f;
		int side = 0;
	};

	void place(ai::PlanVehicle p_vehicle, sim::Tick p_tick, const Hull &p_hull);
	bool run(ai::BAPStatement &r_statement, bool &r_ok, bool &r_finished);
	void drive(sim::Command &r_cmd) const;
	ai::PlanInput &controls() { return input_; }
	ai::PlanVehicle vehicle() const { return vehicle_; }

	const ai::PlanInterpreter &plan_interpreter() const override { return *interpreter_; }
	bool is_just_spawned() override { return false; }
	ai::BotLodLevel lod_level() const override { return ai::BotLodLevel::Full; }
	double game_time() const override;
	ai::InfantryBody *infantry() override { return nullptr; }
	uint32_t current_equipment() const override { return equipment_; }
	const ai::InformationManager *information() const override { return &information_; }
	ai::PlanInput *input() override { return &input_; }
	int side() const override;
	double time_increase() const override { return sim::kTickSeconds; }
	ai::AIRandom *random() override { return &random_; }
	double last_check_move_to_finished_time() const override { return last_finish_check_; }
	void set_last_check_move_to_finished_time(double p_time) override { last_finish_check_ = p_time; }
	ai::VehicleMoveContext *vehicle_move() override { return move_; }
	void set_vehicle_move(ai::VehicleMoveContext *p_move) { move_ = p_move; }

	sim::Tick game_tick() const override { return tick_; }
	double tick_seconds() const override { return sim::kTickSeconds; }
	double update_time() const override { return game_time(); }

private:
	std::unique_ptr<HullObject> hull_;
	ai::InformationManager information_;
	std::unique_ptr<ai::InformationFactory> factory_;
	ai::PlanInput input_;
	ai::PlanVehicle vehicle_ = ai::PlanVehicle::Car;
	const ai::BAPInterpreter *interpreter_ = nullptr;
	uint32_t equipment_ = ai::kNoHandle;
	sim::Tick tick_ = 0;
	// WHY: the generator feeds only the move statements' pose component, which no vehicle entry reads.
	ai::AIRandom random_{ 0 };
	// STAND-IN: the move-finish clock starts 1000 s back, so a hull's first move asks at once. Settle: BotMain's start
	// value of its last move-finish check.
	double last_finish_check_ = -1000.0;
	ai::VehicleMoveContext *move_ = nullptr;
};

}
