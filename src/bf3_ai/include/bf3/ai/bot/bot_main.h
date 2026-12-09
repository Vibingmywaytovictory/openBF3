// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.h and BotOrder.h @c47317b
#pragma once

#include "bf3/ai/actionplan/plan_input.h"
#include "bf3/ai/behaviour/behaviours.h"
#include "bf3/ai/behaviour/curves.h"
#include "bf3/ai/behaviour/urgency_merger.h"
#include "bf3/ai/bot/bot_memory.h"
#include "bf3/ai/bot/bot_senses.h"
#include "bf3/ai/bot/communication_agent.h"
#include "bf3/ai/bot/infantry.h"
#include "bf3/ai/bot/sensing_agent.h"
#include "bf3/ai/bot/waypoints.h"
#include "bf3/ai/interpreter/bot_plan.h"
#include "bf3/ai/main/bot.h"
#include "bf3/ai/squad/squad_world.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace bf3::ai {

class BotPatterns;
class PatternBehaviour;
class PatternHooks;

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b (decisionMaking's hasChanged(bot, 0.87f, 1.15f)).
inline constexpr float kQuotientLow = 0.87f;
inline constexpr float kQuotientHigh = 1.15f;

class BotOrder {
public:
	BotOrder(const float *p_weights, uint8_t p_behaviour) : weights(p_weights), behaviour(p_behaviour) {}

	const float *weights = nullptr;
	uint8_t behaviour = 0;
};

// STAND-IN: the host fills what BotSenses asks of its bot each tick, where BF2's BotMain answers it from its player
// and plans. Settle: port those BotMain parts.
struct SenseState {
	Transform camera;
	bool camera_valid = false;
	float view_distance = 0.0f;
	double last_fire = -1000.0;
	int requested_pose = int(SoldierPose::Standing);
	bool going_for_flag = false;
	uint32_t equipment = kNoHandle;
};

struct BotMainStats {
	uint64_t decisions = 0;
	uint64_t planned = 0;
	uint64_t unplanned = 0;
	uint64_t refusals = 0;
	uint64_t plan_failures = 0;
	std::array<uint64_t, kBotBehaviourCount> chosen{};
	uint64_t seen_new_enemies = 0;
	uint64_t quads_seen = 0;
	uint64_t sensed_new_objects = 0;
	uint64_t incoming_projectiles = 0;
	uint64_t grenade_warnings = 0;
	std::vector<uint64_t> pattern_refreshed;
	std::vector<uint64_t> pattern_chosen;
	uint64_t pattern_plan_runs = 0;
};

class BotMain final : public Bot, public SquadBot, public SensesOwner, public SensingBot {
public:
	BotMain(uint32_t p_bot_id, int p_player_id, int p_side, InfantryBody &r_body, const BehaviourTuning &p_tuning,
			const float *p_personality = nullptr);
	~BotMain() override;
	BotMain(const BotMain &) = delete;
	BotMain &operator=(const BotMain &) = delete;

	uint32_t bot_id() const override { return bot_id_; }
	int side() const override { return side_; }
	void set_side(int p_side) override { side_ = p_side; }
	int player_id() const override { return player_id_; }
	void set_player(int p_player_id) override { player_id_ = p_player_id; }
	const std::string &name() const override { return name_; }
	void set_name(const std::string &p_name) override { name_ = p_name; }
	void set_personality(const float *p_weights) override;
	void receive_idle_order(int p_idle_behaviour) override;
	bool is_dead() const override { return deactivated_ || !alive_; }
	bool man_down() const override { return man_down_; }
	void set_man_down(bool p_down) override { man_down_ = p_down; }
	bool is_deactivated() const override { return deactivated_; }
	void set_deactivated(bool p_deactivated) override { deactivated_ = p_deactivated; }
	bool in_transition_phase() const override { return in_transition_phase_; }
	void set_in_transition_phase(bool p_in) override { in_transition_phase_ = p_in; }
	BotLodLevel lod_level() const override { return lod_level_; }
	uint32_t current_equipment() const override { return current_equipment_; }
	void set_current_equipment(uint32_t p_handle) override { current_equipment_ = p_handle; }
	// STAND-IN: a bot the host keeps out of squads counts as having its squad member, as every BF2 bot is in a squad.
	// Settle: a squads-off rule from BF2's BotManager, or always give a bot its member.
	bool has_squad_member() const override { return squad_member_ != nullptr || !takes_squads_; }
	int decision_making(double p_slice) override;
	void plan_execution(double p_slice) override;
	bool has_plan() const override { return !plan_invalid_; }
	bool has_default_plan() const override { return has_default_plan_; }
	void invalidate_plan() override { plan_invalid_ = true; }
	void update_player_action(bool p_stalled) override;
	void rearm(const Information &p_equipment, const WeaponInfoManager &p_weapons, double p_time_increase) override;
	void set_bot_stuck(bool p_stuck) override { bot_stuck_ = p_stuck; }
	void see(double p_slice) override;
	void update_sensing(double p_slice) override;
	void heard_object(uint32_t p_information) override;
	void event_projectile(std::unique_ptr<FireObject> p_fire, uint32_t p_handle) override;
	void update_communication() override;
	CommunicationAgent *communication() const override { return communication_.get(); }
	// STAND-IN: the path search and navigation calls below do nothing; the host's walker paths the bot's plan.
	// Settle: run BotNavigation through BotMain.
	bool path_search_pending() const override { return false; }
	void update_obstacles() override {}
	bool navigation_active() const override { return false; }
	void update_navigation_occasionally() override {}
	void reset_navigation(bool) override {}
	bool search_active() const override { return false; }
	bool search_new() const override { return false; }
	bool search_running() const override { return false; }
	void update_pathfinding(bool &r_first, bool *r_second) override;
	bool update_bot_vehicle() override;
	bool update_bot() override;
	void reset() override;
	void reset_assigned_areas() override;
	void set_last_change_time(double p_time) override { last_change_time_ = p_time; }
	void set_spawn_coord(const Vec3 &p_position) override { spawn_coord_ = p_position; }
	bool c4_placed() const override { return c4_placed_; }
	void remove_c4() override { c4_placed_ = false; }
	uint32_t mine_target() const override { return mine_target_; }
	void set_mine_target(uint32_t p_handle) override { mine_target_ = p_handle; }
	void set_is_repaired(bool p_repaired) override { is_repaired_ = p_repaired; }
	BotCallBack *death_call_back() const override { return death_call_back_.get(); }
	BotCallBack *spawn_call_back() const override { return spawn_call_back_.get(); }
	bool is_climbing_ladder() const override { return body_.climbing_ladder(); }
	void set_player_input(PlayerInputMap p_input, float p_value) override { set_input(int(p_input), p_value); }
	void set_death_call_back(std::unique_ptr<BotCallBack> p_call_back) { death_call_back_ = std::move(p_call_back); }
	void set_spawn_call_back(std::unique_ptr<BotCallBack> p_call_back) { spawn_call_back_ = std::move(p_call_back); }

	void set_squad_member(SquadMember *p_member) override;
	bool join_squad(int p_squad) override;
	void set_squad_goal(const SquadGoal &p_goal) override { squad_goal_ = p_goal; }
	void set_waypoints(WaypointList *p_waypoints) override { squad_waypoints_ = p_waypoints; }
	WaypointList *waypoints() const override;
	bool is_firing() const override;
	bool is_idle() const override;
	void set_allow_fire(bool p_allow) override { fire_allowed_ = p_allow; }
	bool is_fire_allowed() const override { return fire_allowed_; }
	void set_input(int p_input, float p_value) override;
	void seen_object(uint32_t p_handle, const Vec3 &p_position, uint32_t p_part, Information &r_information) override;

	uint32_t sense_equipment() const override { return sense_.equipment; }
	bool sense_camera(Transform &r_camera) const override;
	float sense_view_distance() const override { return sense_.view_distance; }
	double time_of_last_fire() const override { return sense_.last_fire; }
	int requested_soldier_pose() const override { return sense_.requested_pose; }
	uint32_t firing_target() const override { return firing_target_; }
	void set_firing_target(uint32_t p_handle) override;
	sim::Tick firing_target_time() const override { return firing_target_time_; }
	void set_is_firing(bool p_firing) override { is_firing_ = p_firing; }
	// STAND-IN: the squads read a copy the host sets each tick, where the pin's squads read the bot's one target.
	// Settle: one Information pool for the AI's plans and knowledge.
	uint32_t squad_firing_target() const override { return squad_firing_target_; }
	void set_squad_firing_target(uint32_t p_handle) { squad_firing_target_ = p_handle; }
	void set_pose_status(int p_pose, uint32_t p_handle, bool p_visible, bool p_hit) override;
	bool going_for_flag() const override { return sense_.going_for_flag; }
	void set_seen_new_enemy(const Information &p_enemy) override;
	void set_quad_seen() override;
	void set_sensed_new_object() override;

	float bound_input(PlayerInputMap p_input) const override { return bound_.input(p_input); }
	void report_input(PlayerInputMap p_input, float p_value) { bound_.set_input(p_input, p_value); }
	SensingAgentPatterns &sensing_patterns() const override { return sensing_patterns_; }
	PlanBot &sensing_plan_bot() override { return plan_; }
	SensingAgent *sensing() const { return sensing_.get(); }
	void set_move_direction(const Vec2 &p_direction);

	void attach_senses(const SenseServices &p_services);
	void detach_senses();
	BotSenses *senses() const { return senses_.get(); }
	void set_sense_state(const SenseState &p_state);
	const SenseState &sense_state() const { return sense_; }
	int pose_test_target() const { return pose_test_target_; }
	const std::array<bool, 4> &pose_test_results() const { return pose_test_results_; }
	void attach_communication(const RadioVoices &p_voices, RadioComm &r_hub);
	void call_for_medic();
	void update_bot(bool p_alive, bool p_new_life);
	void set_takes_squads(bool p_takes) { takes_squads_ = p_takes; }

	bool receive_order(const BotOrder &p_order);
	void set_taking_orders(bool p_taking) { taking_orders_ = p_taking; }
	bool is_taking_orders() const { return taking_orders_; }
	bool is_ordered_behaviour(uint8_t p_index) const { return int(int8_t(p_index)) == ordered_behaviour_; }
	SquadMember *squad_member() const { return squad_member_; }
	WaypointBot waypoint_bot() const;
	void add_to_move_inclination(float p_urgency) { move_inclination_delta_ += p_urgency; }
	float move_inclination() const { return move_inclination_; }
	void step_move_inclination();
	void insert_behaviour_information(float p_weight, const Vec3 &p_position, uint8_t p_index);
	void set_grenade_warning(const Vec3 &p_position, double p_time, bool p_flag) override;
	bool grenade_warning(Vec3 &r_position, double &r_time_left) const;
	bool grenade_flag() const { return grenade_flag_; }
	void calculate_mods();
	bool set_equipment(EquipmentClass p_class);
	EquipmentClass equipment() const { return equipment_; }
	bool plan_lock() const { return plan_lock_; }
	void set_plan_lock(bool p_lock) { plan_lock_ = p_lock; }
	void set_lod_level(BotLodLevel p_level) { lod_level_ = p_level; }

	InfantryBehaviour behaviour() const;
	InfantryActivity activity() const { return plan_.activity(); }
	const BotPlan &plan() const { return plan_; }
	void set_plan_information(const InformationManager *p_information) { plan_.set_information(p_information); }
	const BotMainStats &stats() const { return stats_; }
	size_t behaviour_count() const { return behaviour_count_; }
	float weighted_urgency(InfantryBehaviour p_behaviour) const;
	float behaviour_urgency(InfantryBehaviour p_behaviour) const { return behaviour_urgencies_[size_t(p_behaviour)]; }
	const BotBehaviour *behaviour_of(InfantryBehaviour p_behaviour) const {
		return size_t(p_behaviour) < behaviour_count_ ? behaviours_[size_t(p_behaviour)].get() : nullptr;
	}
	float chosen_urgency() const { return chosen_urgency_; }
	const SquadGoal &squad_goal() const { return squad_goal_; }
	const BotMemory &memory() const { return memory_; }
	int squad() const { return squad_; }
	bool bot_stuck() const { return bot_stuck_; }
	uint32_t stalled_plan_ticks() const { return stalled_plan_ticks_; }
	double last_change_time() const { return last_change_time_; }
	const Vec3 &spawn_coord() const { return spawn_coord_; }
	bool is_repaired() const { return is_repaired_; }
	bool is_engineer_target() const { return is_engineer_target_; }
	void set_is_engineer_target(bool p_target) { is_engineer_target_ = p_target; }
	bool should_wait_for_repairs() const { return should_wait_for_repairs_; }
	void set_should_wait_for_repairs(bool p_wait) { should_wait_for_repairs_ = p_wait; }
	// WHY: BBIdle asks the pin's player factory and BotManager about other players; the host's world answers.
	const SquadWorld *players() const { return players_; }
	void set_players(const SquadWorld *p_players) { players_ = p_players; }
	const std::array<int, 4> &assigned_areas() const { return assigned_areas_; }
	int ordered_behaviour() const { return ordered_behaviour_; }
	void add_pattern_behaviour(PatternBehaviour &r_behaviour, float p_weight);
	void set_pattern_hooks(const PatternHooks *p_hooks);
	const BotPatterns &patterns() const { return *patterns_; }
	int pattern_slot() const { return pattern_; }

private:
	uint32_t bot_id_ = 0;
	int player_id_ = -1;
	int side_ = 0;
	std::string name_;
	InfantryBody &body_;
	const BehaviourTuning &tuning_;
	size_t behaviour_count_ = kInfantryBehaviourCount;
	std::array<std::unique_ptr<UCLinear>, kBotBehaviourCount> curves_;
	std::array<std::unique_ptr<BotBehaviour>, kBotBehaviourCount> behaviours_;
	std::array<float, kBotBehaviourCount> basic_weights_{};
	EquipmentClass equipment_ = EquipmentClass::Infantry;
	std::array<float, kBotBehaviourCount> personality_{};
	const float *current_orders_ = nullptr;
	std::array<float, kBotBehaviourCount> behaviour_urgencies_{};
	std::unique_ptr<UrgencyMerger> merger_;
	BotMemory memory_;
	std::unique_ptr<CommunicationAgent> communication_;
	BotPlan plan_;
	BotBehaviour *current_ = nullptr;
	float chosen_urgency_ = 0.0f;
	InfantrySenses decided_senses_;
	bool plan_invalid_ = true;
	bool has_default_plan_ = false;
	bool in_transition_phase_ = false;
	bool bot_stuck_ = false;
	bool c4_placed_ = false;
	bool is_repaired_ = false;
	bool is_engineer_target_ = false;
	bool should_wait_for_repairs_ = false;
	const SquadWorld *players_ = nullptr;
	uint32_t mine_target_ = kNoHandle;
	uint32_t stalled_plan_ticks_ = 0;
	double rearm_timer_ = 0.0;
	double last_change_time_ = 0.0;
	Vec3 spawn_coord_{};
	std::array<int, 4> assigned_areas_{ -1, -1, -1, -1 };
	std::unique_ptr<BotCallBack> death_call_back_;
	std::unique_ptr<BotCallBack> spawn_call_back_;
	bool plan_lock_ = false;
	bool taking_orders_ = false;
	int ordered_behaviour_ = -1;
	bool alive_ = false;
	bool man_down_ = false;
	bool deactivated_ = false;
	BotLodLevel lod_level_ = BotLodLevel::Full;
	uint32_t current_equipment_ = UINT32_MAX;
	SquadMember *squad_member_ = nullptr;
	std::unique_ptr<WaypointList> empty_waypoints_;
	WaypointList *squad_waypoints_ = nullptr;
	float move_inclination_ = 0.0f;
	// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBot/BotMain.cpp @c47317b (the constructor starts the delta at 1.0).
	float move_inclination_delta_ = 1.0f;
	Vec3 grenade_position_{};
	double grenade_time_ = 0.0;
	bool grenade_flag_ = false;
	bool takes_squads_ = true;
	bool fire_allowed_ = true;
	uint32_t firing_target_ = kNoHandle;
	sim::Tick firing_target_time_ = 0;
	bool is_firing_ = false;
	uint32_t squad_firing_target_ = kNoHandle;
	SquadGoal squad_goal_;
	int squad_ = 0;
	BotMainStats stats_;
	SenseState sense_;
	std::unique_ptr<BotSenses> senses_;
	std::unique_ptr<SensingAgent> sensing_;
	mutable SensingAgentPatterns sensing_patterns_;
	PlanInput bound_;
	int pose_test_target_ = -1;
	std::array<bool, 4> pose_test_results_{};
	std::unique_ptr<BotPatterns> patterns_;
	int pattern_ = -1;

	void rebuild_merger();
	void choose_pattern(size_t p_slot, float p_urgency, double p_now);
};
}
