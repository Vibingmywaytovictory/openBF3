#pragma once

#include "bf3/ai/bot/bot_main.h"
#include "bf3/ai/main/ai_random.h"
#include "bf3/ai/main/ai_settings.h"
#include "bf3/ai/main/event_courier.h"
#include "bf3/ai/squad/bot_squad.h"
#include "bf3/ai/squad/squad_manager.h"
#include "bf3/ai/strategic/bot_spawner.h"
#include "bf3/ai/strategic/sai.h"
#include "bf3/ai/strategic/squad_commander.h"
#include "bf3/ai/strategic/strategy.h"
#include "bf3/core/result.h"
#include "bf3/host/ai_world.h"
#include "bf3/sim/logic/conquest_natives.h"
#include "bf3/sim/sim_types.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bf3::host {

class GameServer;
class TdmRules;
struct TdmShared;

struct ControlPointState {
	int owner = 0;
	float take_over = 1.0f;
};

ControlPointState control_point_state(const sim::logic::ConquestPointView &p_point);
std::vector<int> match_control_points(
		std::span<const BotStrategicArea> p_areas, std::span<const sim::logic::ConquestPointView> p_points);

class TdmStrategy final : public ai::AiTimer,
						  public ai::StrategyHeat,
						  public ai::SquadOrderSink,
						  public ai::SaiGame,
						  public ai::SquadStrategy {
public:
	static core::Result<std::unique_ptr<TdmStrategy>> create(GameServer &r_server, TdmShared &r_shared);
	~TdmStrategy() override;
	TdmStrategy(const TdmStrategy &) = delete;
	TdmStrategy &operator=(const TdmStrategy &) = delete;

	void add_bot(uint8_t p_slot, ai::BotMain &r_bot, const sim::bots::Perception *p_perception = nullptr);
	void remove_bot(uint8_t p_slot);
	void set_spot_game(ai::AiGame *p_game) { world_->set_spot_game(p_game); }
	void step(sim::Tick p_tick);
	std::optional<sim::Vec3> mission(uint8_t p_slot) const;
	const ai::SquadMember *squad_member(uint8_t p_slot) const;
	uint64_t squad_mates(uint8_t p_slot) const;
	void shots_fired(uint8_t p_slot, int p_side, uint32_t p_target);

	sim::Tick game_tick() const override { return tick_; }
	double tick_seconds() const override { return double(sim::kTickSeconds); }
	// WHY: the SAI runs on game time, which stands still inside one update, so its 0.95 budget check never cuts a cycle
	// short and replays are exact.
	double update_time() const override { return double(tick_) * double(sim::kTickSeconds); }

	float area_heat(const ai::AIStrategicArea &p_area) const override;
	void squad_order(int p_side, int p_squad, ai::SquadOrder p_order, int p_area, const ai::Vec3 &p_position) override;
	int tickets(int p_side) const override;
	int number_of_control_points(int p_side) const override;
	int spawn_kit(int p_player_id) const override;
	bool is_player_commander(int p_side) const override;
	bool own_all_takeable_control_points(int p_side) const override;
	bool have_any_owned_and_takeable_control_points(int p_side) const override;
	int bot_current_area(int p_player_id, int p_side) const override;
	const ai::SquadArea *closest_area(const ai::Vec3 &p_position, int p_side) const override;

	const ai::StrategyManager &manager() const { return manager_; }
	const ai::StrategyDecisions &decisions() const { return *decisions_; }
	const ai::SquadOrders &orders() const { return *orders_; }
	const ai::SquadManager &squads() const { return *squads_; }
	const ai::SquadCommanderGame *commander() const { return command_.get(); }
	const HostAiWorld *world() const { return world_.get(); }
	const ai::Sai *sai(int p_side) const {
		return p_side == 1 || p_side == 2 ? sai_[size_t(p_side - 1)].get() : nullptr;
	}

private:
	TdmStrategy(GameServer &r_server, TdmShared &r_shared);
	void sync_squads();
	void sync_units();
	void sync_control_points();
	void draw_spawn(uint8_t p_slot);
	std::string order_text(
			int p_side, int p_squad, ai::SquadOrder p_order, int p_area, const ai::Vec3 &p_position) const;
	void choose_spawns();
	void reset_on_restart(sim::Tick p_tick);
	void take_focus_orders();
	void notify_deaths();

	GameServer &server_;
	TdmShared &shared_;
	TdmRules *rules_ = nullptr;
	std::unique_ptr<HostAiWorld> world_;
	std::unique_ptr<RulesSquadService> service_;
	ai::AiSettings settings_;
	ai::StrategyTuning tuning_;
	ai::StrategyManager manager_;
	std::unique_ptr<ai::SquadManager> squads_;
	std::array<std::unique_ptr<ai::Sai>, 2> sai_;
	std::unique_ptr<ai::StrategyDecisions> decisions_;
	std::unique_ptr<ai::SquadOrders> orders_;
	std::unique_ptr<ai::AIRandom> random_;
	std::unique_ptr<ai::AIRandom> squad_random_;
	std::unique_ptr<ai::StrategicWaypointAreas> waypoint_areas_;
	ai::SquadPatrolCounts patrol_counts_;
	std::unique_ptr<ai::BotSpawner> spawner_;
	std::unique_ptr<ai::SquadCommanderGame> command_;
	std::unique_ptr<ai::BFCommander> commander_;
	std::vector<int> control_points_;
	size_t matched_points_ = 0;
	std::array<std::unique_ptr<ai::BotSquad>, 64> bots_;
	std::array<uint32_t, 64> spawn_life_{};
	std::array<sim::Tick, 2> next_cycle_{};
	std::vector<float> heat_;
	sim::Tick heat_tick_ = UINT32_MAX;
	sim::Tick tick_ = 0;
	sim::Tick stepped_ = UINT32_MAX;
	uint64_t revision_ = UINT64_MAX;
	ai::AIEventCourier courier_;
	uint64_t focus_serial_ = 0;
	uint64_t restarts_seen_ = 0;
	std::array<uint8_t, 64> lives_{};
};

}
