#pragma once

#include "bf3/core/result.h"
#include "bf3/host/bot_fill_stats.h"
#include "bf3/host/gunplay.h"
#include "bf3/host/level_load.h"
#include "bf3/host/net_stats.h"
#include "bf3/host/server_tree_stats.h"
#include "bf3/host/server_view.h"
#include "bf3/host/tdm_rules.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/command.h"
#include "bf3/sim/soldier_state.h"
#include "bf3/sim/vehicle_types.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace bf3::host {

struct BotFillConfig;

inline constexpr size_t kKickReasonCount = size_t(net::KickReason::LoadStalled) + 1;
using KickCounts = std::array<uint64_t, kKickReasonCount>;
const char *kick_reason_name(net::KickReason p_code);
std::string kick_counts_text(const KickCounts &p_kicks);
std::string install_difference_text(uint8_t p_components);

struct GameServerTickTimes {
	sim::Tick tick = 0;
	double tick_ms = 0, commands_ms = 0, sources_ms = 0, step_ms = 0, rules_ms = 0, encode_ms = 0;
	double paths_ms = 0;
	uint32_t motor_steps = 0;
	uint32_t spawns = 0;
	uint32_t snapshots = 0;
	uint64_t collision_queries = 0;
};

class CommandSource {
public:
	virtual ~CommandSource() = default;
	virtual sim::Command command(sim::Tick p_tick, const sim::SoldierState &p_state) = 0;
	virtual void admitted(uint8_t) {}
};

struct LoadDeadlines {
	float stall_s = 30.0f;
	float warm_s = 120.0f;
	float cold_s = 300.0f;
};

inline constexpr LoadDeadlines kOwnClientLoadDeadlines{ 86400.0f, 86400.0f, 86400.0f };

struct SeatLoad {
	bool loading = false;
	bool reported = false;
	bool cold = false;
	sim::Tick since = 0;
	sim::Tick last_progress = 0;
	uint8_t stage = 0;
	uint16_t permille = 0;
	uint32_t reports = 0;
	net::PrepareState prepare = net::PrepareState::None;
	uint16_t prepare_permille = 0;
	uint32_t prepare_reports = 0;
};

struct CarriedSeat {
	uint8_t slot = 0;
	uint32_t peer = 0;
	std::string name;
	uint8_t team = 0;
	uint8_t squad = 0;
	uint8_t kit = 0;
	LoadoutChoices loadouts{};
};

struct GameServerConfig {
	std::shared_ptr<const SharedLevel> level;
	// STAND-IN: a snapshot every 2nd 60 Hz tick (30 Hz). Settle: notes R2-H 1e (by default the lower of
	// ServerSettings.OutgoingFrequency 15 Hz and ClientSettings.IncomingFrequency 10 Hz).
	uint8_t snapshot_divisor = 2;
	uint32_t snapshot_budget_bytes = uint32_t(net::kMaxDatagramBytes);
	bool ghost_scope = true;

	uint32_t max_slots = 64;
	uint32_t jitter_buffer_ticks = 32;
	uint32_t respawn_ticks = 60;
	uint32_t walkers = 0;
	bool dev_commands = false;
	uint64_t seed = 1;
	std::optional<uint64_t> game_build;
	LoadDeadlines load;
	uint32_t round_id = 0;
	std::vector<CarriedSeat> carried_seats;

	std::shared_ptr<const BotFillConfig> bots;

	GunplayConfig gunplay;

	std::shared_ptr<const struct FirefightConfig> firefight;

	MatchRulesConfig rules;
	std::shared_ptr<const struct TdmBotConfig> tdm_bots;
	float vehicle_spawn_delay_modifier = 1.0f;
};

struct OutDatagram {
	uint32_t peer = 0;
	uint8_t channel = 0;
	bool reliable = false;
	std::vector<uint8_t> bytes;
};

struct SlotStats {
	bool used = false;
	bool remote = false;
	uint32_t peer = 0;
	uint32_t life = 0;
	bool alive = false;
	uint64_t commands_applied = 0;
	uint64_t commands_repeated = 0;
	uint64_t commands_late = 0;
	uint64_t commands_replaced = 0;

	int32_t buffer_ticks = 0;

	SeatLoad load;

	sim::SoldierState state;
};

struct SpottingStats {
	uint64_t spot_requests = 0;
	uint64_t spots_applied = 0;
	uint64_t unhandled_spot_types = 0;
	uint64_t spot_targets_refused = 0;
	uint64_t order_requests = 0;
	uint64_t orders_stored = 0;
	uint64_t orders_refused = 0;
	uint64_t state_messages = 0;
	uint64_t radar_spots = 0;
	uint64_t presses = 0;
	uint64_t blast_unspots = 0;
	uint64_t blast_spots = 0;
	uint64_t vehicle_radar_spots = 0;
	uint64_t vehicle_blast_unspots = 0;
};

struct GameServerStats {
	sim::Tick tick = 0;
	uint32_t clients = 0;
	uint32_t soldiers = 0;
	uint64_t snapshots_sent = 0;
	uint64_t snapshot_bytes = 0;
	size_t max_snapshot_bytes = 0;
	uint64_t bad_datagrams = 0;
	uint64_t spawn_failures = 0;
	KickCounts kicks{};
	uint64_t rules_step_failures = 0;
	bool rules_active = false;
	net::MatchState match;
	RulesStats rules;
	bool conquest_active = false;
	net::ConquestState conquest;
	uint64_t conquest_captures = 0;
	uint64_t conquest_messages = 0;

	uint64_t step_precondition_failures = 0;
	double last_step_ms = 0;
	double last_encode_ms = 0;
	std::vector<SlotStats> slots;

	double last_tick_ms = 0;
	double last_commands_ms = 0;
	double last_sources_ms = 0;
	double last_rules_ms = 0;
	uint64_t motor_steps = 0;
	uint64_t collision_queries = 0;
	BotFillStats bots;

	bool gunplay_active = false;
	GunplayStats gunplay;
	uint64_t match_seed = 0;
	uint64_t weapon_hash = 0;
	uint64_t kit_hash = 0;
	uint8_t weapon_flags = 0;

	uint32_t round_id = 0;
	uint32_t carried_seats = 0;
	bool level_changing = false;
	uint64_t held_joins = 0;
	uint64_t held_readies = 0;
	uint64_t stale_loading = 0;
	std::vector<SlotTraffic> traffic;
	SpottingStats spotting;
	uint64_t vehicle_shots = 0;
	uint64_t vehicle_overheats = 0;
	uint64_t vehicle_hits = 0;
	uint64_t vehicle_repairs = 0;
	uint64_t vehicles_destroyed = 0;
	uint64_t vehicle_crew_kills = 0;
	uint64_t vehicle_wreck_blasts = 0;
	uint64_t vehicle_wreck_blast_soldier_hits = 0;
	uint64_t vehicle_wreck_blast_vehicle_hits = 0;
	uint64_t vehicle_unlocated_hits = 0;
	uint64_t vehicle_pushes = 0;
	ServerTreeStats trees;
};

class GameServer {
public:
	GameServer();
	~GameServer();
	GameServer(const GameServer &) = delete;
	GameServer &operator=(const GameServer &) = delete;

	core::Status init(const GameServerConfig &p_config);
	void on_connect(uint32_t p_peer);
	void on_disconnect(uint32_t p_peer);
	void on_receive(uint32_t p_peer, uint8_t p_channel, std::span<const uint8_t> p_datagram);
	void set_peer_rtts(std::span<const uint32_t> p_rtt_ms);

	void tick(std::vector<OutDatagram> &r_out);
	sim::Tick current_tick() const;

	int add_local_soldier(std::unique_ptr<CommandSource> p_source, int p_team);

	int add_local_bot(std::unique_ptr<CommandSource> p_source, int p_team);
	GameServerStats stats() const;

	const GameServerTickTimes &last_tick_times() const;

	const sim::SoldierState *soldier(uint32_t p_slot) const;

	core::Status place_soldier(uint32_t p_slot, const sim::Vec3 &p_position, uint16_t p_yaw, sim::Pose p_pose);

	const ServerView &view() const;

	const Gunplay *gunplay() const;

	const TdmRules *rules() const;
	TdmRules *rules();
	std::optional<float> vehicle_health(uint16_t p_spawner) const;
	std::optional<sim::VehicleState> vehicle_state(uint16_t p_spawner) const;
	const sim::weapons::WeaponTable *vehicle_weapon_table() const;
	bool vehicle_jammed(uint16_t p_spawner) const;
	std::optional<net::OwnSeatWeapon> own_seat_weapon(uint8_t p_slot) const;

	bool set_squad_order(uint8_t p_team, uint8_t p_squad, const SquadOrderState &p_order);

	void request_spot(uint8_t p_slot, const net::SpotRequest &p_request);
	void request_order(uint8_t p_slot, const net::OrderRequest &p_request);
	bool request_focus_order(uint8_t p_slot, uint32_t p_marker);
	void request_loadout(uint8_t p_slot, const net::LoadoutRequest &p_request);
	net::SpotRow spot_row(uint8_t p_slot) const;
	net::VehicleSpotRow vehicle_spot_row(uint16_t p_vehicle) const;

	bool level_ended() const;
	void restart_round();
	void announce_round_over(const net::RoundOverInfo &p_info);
	void begin_level_change(const net::LevelChange &p_change, const net::NextLevel &p_next);
	bool level_changing() const;
	std::vector<CarriedSeat> seats_to_carry() const;
	std::vector<CarriedSeat> release_seats();

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
};

}
