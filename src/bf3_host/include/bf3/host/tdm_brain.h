#pragma once

#include "bf3/ai/behaviour/behaviours.h"
#include "bf3/ai/bot/infantry.h"
#include "bf3/ai/main/ai_script.h"
#include "bf3/ai/main/ai_settings.h"
#include "bf3/ai/squad/bot_squad.h"
#include "bf3/ai/strategic/strategy.h"
#include "bf3/core/result.h"
#include "bf3/host/game_server.h"
#include "bf3/sim/bots/perception.h"
#include "bf3/sim/bots/walker_brain.h"
#include "bf3/sim/sim_types.h"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

namespace bf3::ai {
class BotMain;
}

namespace bf3::host {

struct BotLevel;
struct LevelVehicles;
class Gunplay;
class ServerView;
class AiDebugChannel;

enum class TdmBotActivity : uint8_t {
	Dead = 0,
	Restricted = 1,
	Roam = 2,
	Hunt = 3,
	Fight = 4,
	Retreat = 5,
	RegenWait = 6,
	Revive = 7,
	Grenade = 8,
	Support = 9,
	CallMedic = 10
};
inline constexpr size_t kTdmBotActivityCount = 11;
inline constexpr float kSquadNearMetres = 30.0f;
const char *tdm_bot_activity_name(TdmBotActivity p_activity);

class TdmBotObserver {
public:
	virtual ~TdmBotObserver() = default;

	virtual void detected(const ServerView &p_view, sim::Tick p_tick, uint8_t p_bot, uint8_t p_target, const sim::Vec3 &p_eye) {
		(void)p_view, (void)p_tick, (void)p_bot, (void)p_target, (void)p_eye;
	}

	virtual void fired(const ServerView &p_view, sim::Tick p_tick, uint8_t p_bot, int p_target, sim::Tick p_last_visible, bool p_blind) {
		(void)p_view, (void)p_tick, (void)p_bot, (void)p_target, (void)p_last_visible, (void)p_blind;
	}
	virtual void activity(sim::Tick p_tick, uint8_t p_bot, TdmBotActivity p_activity) {
		(void)p_tick, (void)p_bot, (void)p_activity;
	}
	virtual void commanded(sim::Tick p_tick, uint8_t p_bot, TdmBotActivity p_activity, const sim::Command &p_command) {
		(void)p_tick, (void)p_bot, (void)p_activity, (void)p_command;
	}
	virtual void drove(sim::Tick p_tick, uint8_t p_bot, bool p_wants_move, int8_t p_mode) {
		(void)p_tick, (void)p_bot, (void)p_wants_move, (void)p_mode;
	}
	virtual void decided(
			sim::Tick p_tick, uint8_t p_bot, ai::InfantryBehaviour p_winner, ai::InfantryActivity p_activity) {
		(void)p_tick, (void)p_bot, (void)p_winner, (void)p_activity;
	}
	virtual void urgencies(sim::Tick p_tick, uint8_t p_bot, const ai::BotMain &p_bot_main) {
		(void)p_tick, (void)p_bot, (void)p_bot_main;
	}
};

// WHY: a config's pattern behaviours take the behaviour ids after the eleven infantry ones; from 32 on they go
// uncounted.
inline constexpr size_t kTdmPatternBehaviourCount = 32;

struct TdmBotStats {
	std::atomic<uint32_t> bots{ 0 };
	std::atomic<uint32_t> bf2_bots{ 0 };
	std::atomic<uint64_t> decisions{ 0 };
	std::atomic<uint64_t> pattern_refreshed[kTdmPatternBehaviourCount]{};
	std::atomic<uint64_t> pattern_chosen[kTdmPatternBehaviourCount]{};
	std::atomic<uint64_t> pattern_plan_runs{ 0 };
	std::atomic<uint64_t> unplanned_decisions{ 0 };
	std::atomic<uint64_t> perception_updates{ 0 };
	std::atomic<uint64_t> rays{ 0 };
	std::atomic<uint64_t> detections{ 0 };
	std::atomic<uint64_t> heard{ 0 };
	std::atomic<uint64_t> retargets{ 0 };
	std::atomic<uint64_t> bursts{ 0 };
	std::atomic<uint64_t> blind_fire{ 0 };
	std::atomic<uint64_t> grenades{ 0 };
	std::atomic<uint64_t> revive_attempts{ 0 };
	std::atomic<uint64_t> revive_shots{ 0 };
	std::atomic<uint64_t> retreats{ 0 };
	std::atomic<uint64_t> repaths{ 0 };

	std::atomic<uint64_t> reloads{ 0 };
	std::atomic<uint64_t> sidearm_switches{ 0 };
	std::atomic<uint64_t> squad_weapon_presses{ 0 };
	std::atomic<uint64_t> squad_resets{ 0 };
	std::atomic<uint64_t> squad_focus_orders{ 0 };
	std::atomic<uint64_t> squad_focus_serial{ 0 };
	std::atomic<uint64_t> knife_attacks{ 0 };
	std::atomic<uint64_t> revive_aborts{ 0 };
	std::atomic<uint64_t> walker_resets{ 0 };
	std::atomic<uint64_t> heat_goals{ 0 };
	std::atomic<uint32_t> walk_unavailable{ 0 };
	std::atomic<uint64_t> off_main_ticks{ 0 };
	std::atomic<uint64_t> wedge_exits{ 0 };
	std::atomic<uint64_t> hunts_given_up{ 0 };
	std::atomic<uint64_t> medkit_throws{ 0 };
	std::atomic<uint64_t> ammo_throws{ 0 };
	std::atomic<uint64_t> medic_calls{ 0 };
	std::atomic<uint64_t> medic_orders{ 0 };
	std::atomic<uint64_t> calls_answered{ 0 };
	std::atomic<uint64_t> assists_given_up{ 0 };
	std::atomic<uint64_t> activity_ticks[kTdmBotActivityCount]{};

	std::atomic<uint64_t> squad_orders{ 0 };
	std::atomic<uint64_t> squad_samples{ 0 };
	std::atomic<uint64_t> squad_near{ 0 };
	std::atomic<uint64_t> squad_patrol_spots{ 0 };
	std::atomic<uint64_t> squad_patrol_redraws{ 0 };
	std::atomic<uint64_t> squad_routed_orders{ 0 };
	std::atomic<uint64_t> squad_defend_windows{ 0 };
	std::atomic<uint64_t> squad_window_orders{ 0 };
	std::atomic<uint64_t> squad_window_spots{ 0 };
	std::atomic<uint64_t> squad_window_drops{ 0 };
	std::atomic<uint64_t> squad_outside_spots{ 0 };
	std::atomic<uint64_t> squad_slot_paths{ 0 };
	std::atomic<uint64_t> squad_alternate_fire{ 0 };
	std::atomic<uint64_t> squad_static_flank{ 0 };
	std::atomic<uint64_t> squad_fire_holds{ 0 };
	std::atomic<uint64_t> squad_flank_draws{ 0 };
	std::atomic<uint64_t> squad_flanks{ 0 };
	std::atomic<uint64_t> fire_target_ticks{ 0 };
	std::atomic<uint64_t> squad_target_shots{ 0 };
	std::atomic<uint64_t> squad_target_shots_seen{ 0 };
	std::atomic<uint64_t> squad_metres[ai::kCohesionBins]{};
	std::atomic<uint64_t> vehicle_choices{ 0 };
	std::atomic<uint64_t> vehicle_change_milli{ 0 };
	std::atomic<uint64_t> vehicle_winner_milli{ 0 };
	std::atomic<uint64_t> vehicle_foot_decisions{ 0 };
	std::atomic<uint64_t> vehicle_foot_stay_milli{ 0 };
	std::atomic<uint64_t> vehicle_change_won{ 0 };
	std::atomic<uint64_t> vehicle_class_switches{ 0 };
	std::atomic<uint64_t> vehicle_drive_ticks{ 0 };
	std::atomic<uint64_t> vehicle_stuck_marks{ 0 };
	std::atomic<uint64_t> vehicle_get_outs{ 0 };
	std::atomic<uint64_t> vehicle_avoid_get_outs{ 0 };
	std::atomic<uint64_t> vehicle_armed_driver_checks{ 0 };
	std::atomic<uint64_t> vehicle_side_owns_checks{ 0 };
	std::atomic<uint64_t> vehicle_side_owns_keeps{ 0 };
	std::atomic<uint64_t> vehicle_change_checks{ 0 };
	std::atomic<uint64_t> vehicle_enemy_known_checks{ 0 };
	std::atomic<uint64_t> vehicle_enemy_armour_checks{ 0 };
	std::atomic<uint64_t> vehicle_fire_ticks{ 0 };
	std::atomic<uint64_t> vehicle_tank_reset_entries{ 0 };
	std::atomic<uint64_t> vehicle_car_reset_entries{ 0 };
	std::atomic<uint64_t> vehicle_trigger_entries{ 0 };
	std::atomic<uint64_t> vehicle_tank_move_entries{ 0 };
	std::atomic<uint64_t> vehicle_car_move_entries{ 0 };
	std::atomic<uint64_t> infantry_move_entries{ 0 };
	std::atomic<uint64_t> infantry_move_object_entries{ 0 };
	std::atomic<uint64_t> infantry_pose_entries{ 0 };
	std::atomic<uint64_t> infantry_trigger_entries{ 0 };
	std::atomic<uint64_t> infantry_sense_entries{ 0 };

	std::atomic<uint64_t> last_perception_ns{ 0 };
	std::atomic<uint64_t> last_brains_ns{ 0 };
};

struct TdmBotConfig {
	// STAND-IN: 31 bots fill a 32-player listen game. Settle: the owner's server defaults.
	uint32_t count = 31;
	sim::bots::PerceptionParams perception;

	// STAND-IN: every default from here to regen_until_hp is hand-picked, as BF3 has no bots (bot_tuning.cfg repeats
	// them). Settle: a playtest of the bots against human play.
	float switch_margin = 0.25f;
	uint32_t burst_min_rounds = 3, burst_max_rounds = 6;

	float strafe_min_m = 2.0f, strafe_max_m = 6.0f;
	float crouch_beyond_m = 40.0f;
	float retreat_below_hp = 30.0f;
	float grenade_min_m = 15.0f, grenade_max_m = 35.0f, grenade_every_s = 20.0f;
	float knife_within_m = 2.0f;
	float heat_cell_m = 16.0f, heat_decay_s = 30.0f;

	float revive_radius_m = 30.0f;
	float revive_idle_s = 2.0f;
	float revive_margin_s = 1.0f;

	float w_distance = 10.0f, w_aim = 0.5f, w_damage = 1.0f, w_current = 0.3f;
	float damage_memory_s = 3.0f;
	float aims_at_me_deg = 10.0f;
	float engage_strafe_m = 25.0f;
	float hunt_share = 0.85f;
	float blind_fire_share = 0.5f;
	float regen_wait_s = 15.0f;
	float regen_until_hp = 90.0f;

	ai::BehaviourTuning behaviours;
	ai::StrategyTuning strategy;
	ai::AiSettings ai;
	std::vector<ai::StrategicAreaDef> strategic_areas;
	ai::WeaponTemplateMap weapon_templates;
	std::vector<ai::PatternBinding> pattern_behaviours;
	bool squads = true;

	std::string tuning_cfg;
	std::shared_ptr<TdmBotStats> stats;
	std::shared_ptr<TdmBotObserver> observer;
	std::shared_ptr<AiDebugChannel> ai_debug;
};

inline constexpr size_t kMaxBotTuningBytes = 64 * 1024;
inline constexpr size_t kMaxBotTuningLines = 1024;
core::Status parse_bot_tuning(std::string_view p_text, TdmBotConfig &r_config);
core::Status load_bot_tuning(const std::string &p_path, TdmBotConfig &r_config);
std::filesystem::path bot_ai_root(const std::string &p_tuning_cfg);
core::Status load_bot_ai(const std::filesystem::path &p_root, std::string_view p_level, std::string_view p_areas,
		TdmBotConfig &r_config, const ai::WeaponTemplateMap &p_weapons = {});

struct TdmShared;

core::Status add_tdm_bots(GameServer &r_server, const GameServerConfig &p_config);

struct TdmBrainHost {
	const ServerView *view = nullptr;
	const Gunplay *gunplay = nullptr;
	std::shared_ptr<const LevelVehicles> vehicles;
	std::shared_ptr<const BotLevel> nav;
	sim::bots::WalkerParams walker;
	// SOURCE: bf3dump soldier (stand, crouch and prone eye 1.6, 1.0 and 0.3 m), kept until add_tdm_bots reads the motor.
	float eye_heights[3] = { 1.6f, 1.0f, 0.3f };
	float soldier_radius = 0.0f;
	float pose_heights[3] = {};
	float soldier_max_speed = 0.0f;
	uint64_t match_seed = 0;
	bool rules = false;
	// STAND-IN: the bots' heat grid centred on the world origin, then on the mean spawn point (add_tdm_bots). Settle: a
	// playtest of the bots' heat goals.
	sim::Vec3 heat_origin{ -512.0f, 0.0f, -512.0f };
};
core::Result<std::shared_ptr<TdmShared>> make_tdm_shared(const TdmBrainHost &p_host, std::shared_ptr<const TdmBotConfig> p_config);

}
