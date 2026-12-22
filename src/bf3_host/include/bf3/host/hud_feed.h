#pragma once

#include "bf3/core/gameplay/death_timeline.h"
#include "bf3/core/gameplay/eor_timeline.h"
#include "bf3/core/gameplay/weapon_def.h"
#include "bf3/core/level/spawn_points.h"
#include "bf3/core/result.h"
#include "bf3/core/ui/hud_icons.h"
#include "bf3/core/ui/hud_model.h"
#include "bf3/core/ui/squad_order_marks.h"
#include "bf3/core/ui/swf_layout.h"
#include "bf3/host/loadout.h"
#include "bf3/host/presentation_events.h"
#include "bf3/host/presentation_weapon.h"
#include "bf3/host/presented_vehicle.h"
#include "bf3/host/round_stats.h"
#include "bf3/net/protocol.h"
#include "bf3/net/weapons_wire.h"
#include "bf3/present/presented.h"
#include "bf3/sim/logic/conquest_data.h"
#include "bf3/sim/sim_types.h"
#include "bf3/sim/weapons/weapon_sim_def.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace bf3::host {

// STAND-IN: every hit shows the indicator 0.3 s at level 1. Settle: notes R2-H 5b (the level from the damage against
// UIWeaponCompData's Min, Normal and MaxHitIndicatorLimit) and the movie's own timeline for its length.
inline constexpr double kHitIndicatorSeconds = 0.3;
inline constexpr float kHitIndicatorLevel = 1.0f;

// STAND-IN: the ammo reads critical under a quarter of the magazine; hand-picked. Settle: the HUD movie's own threshold.
inline constexpr float kCriticalAmmoFraction = 0.25f;

enum class HudCrosshairKind : uint8_t { None = 0, Rifle = 1, Pistol = 2, Shotgun = 3, Launcher = 4, Grenade = 5, Knife = 6 };

enum class HudFireMode : int8_t { None = -1, Single = 0, SingleBolt = 1, Auto = 2, Burst = 3, HoldAndRelease = 4, Detonated = 5 };
HudFireMode hud_fire_mode(core::gameplay::FireLogic p_logic);

// INFERRED: the HUD's weapon class number is the class's place in this list plus 1. Settle: the HUD movie's class table.
inline constexpr std::array<std::string_view, 16> kHudWeaponClassNames{ "wc556x45mmNATO", "wc545x45mmWP", "wc762x51mmNATO", "wc762x54mmR",
	"wc762x39mmWP", "wc9x19mm", "wc45cal", "wc44mag", "wc12gauge", "wc338Magnum", "wc50cal", "wcHgr", "wcKnife", "wcUgl", "wcRocket",
	"wcPowerTool" };
int32_t hud_weapon_class(std::string_view p_weapon_class);

struct HudStaticRow {
	uint32_t name_sid_hash = 0;

	uint32_t item_id = 0;
	int32_t weapon_class = 0;
	int32_t clip_capacity = 0;
	uint32_t fire_modes = 0;
	HudCrosshairKind crosshair = HudCrosshairKind::None;
	bool show_ammo = true;

	std::array<HudFireMode, 4> mode_kinds{ HudFireMode::None, HudFireMode::None, HudFireMode::None, HudFireMode::None };
	int32_t magazines = 0;
	bool unlimited_ammo = false;
};
static_assert(std::is_trivially_copyable_v<HudStaticRow>);

struct HudStaticItem {
	uint32_t item_id = 0;
	uint32_t name_sid_hash = 0;
	core::ui::HudText image_path{};
	core::ui::HudText texture_path{};
};
static_assert(std::is_trivially_copyable_v<HudStaticItem>);

struct HudStatic {
	std::vector<HudStaticRow> rows;
	std::vector<HudStaticItem> items;
	const HudStaticRow *row(uint16_t p_def) const { return p_def < rows.size() ? &rows[p_def] : nullptr; }
	const HudStaticItem *item(uint32_t p_item_id) const;
};

core::Result<HudStatic> make_hud_static(const sim::weapons::WeaponTable &p_table, std::span<const core::gameplay::WeaponDef> p_defs);

size_t apply_item_names(HudStatic &r_static, const core::ui::ItemIconIndex &p_items);

size_t apply_item_table(HudStatic &r_static, const core::ui::ItemIconIndex &p_items);

core::ui::HudItem hud_item(const HudStatic &p_static, uint32_t p_item_id);

void hud_text(core::ui::HudText &r_out, std::string_view p_text);

struct KitTable;
struct LevelVehicles;
class MessageEntityFeed;

struct HudKillCardSource {
	bool killer_seen = false;
	float distance_m = -1.0f;
};

struct HudFeedInput {
	PresentedWeapon weapon;
	const net::WeaponsWire *weapons = nullptr;
	bool alive = false;
	float health = 0;
	float view_yaw_rad = 0;
	sim::Pose pose = sim::Pose::Stand;
	double now_s = 0;
	uint8_t damage_own_slot = 0xFF;
	sim::Vec3 own_position{};
	std::span<const present::PresentedSoldier> others;

	bool tdm = false;
	bool match_valid = false;
	net::MatchState match;
	uint8_t rules_flags = 0;
	std::span<const net::PlayerRow> players;
	uint8_t own_slot = 0xFF;
	uint8_t own_team = 0;
	sim::Tick server_tick = 0;
	sim::Tick own_respawn_tick = 0;
	sim::Tick own_revive_until = 0;
	bool own_unspawned = false;
	bool spawned_this_round = false;
	uint8_t spawn_kit = 0;
	bool scoreboard_held = false;
	const KitTable *kits = nullptr;
	HudKillCardSource kill_card_source;
	std::optional<bool> kill_screen_up;
	int32_t score_kill = 0;
	int32_t score_headshot = 0;
	const core::gameplay::EorTimeline *eor = nullptr;
	const core::gameplay::DeathTimeline *death = nullptr;
	const LoadoutCatalog *loadouts = nullptr;
	std::array<LoadoutChoice, kKitCount> loadout_choices{};
	bool in_menu = false;
	std::string_view game_mode;
	uint32_t level_name_sid_hash = 0;
	std::span<const core::level::CharacterSpawnerDef> spawners;
	bool conquest_valid = false;
	net::ConquestState conquest;
	const sim::logic::ConquestParams *conquest_params = nullptr;
	std::span<const PresentedVehicle> vehicles;
	const LevelVehicles *level_vehicles = nullptr;
	uint32_t vehicle_camera = 0;
	std::optional<net::OwnSeatWeapon> seat_weapon;
	const MessageEntityFeed *logic_messages = nullptr;
};

struct HudFeedState {
	double hit_indicator_until_s = 0;
	uint64_t hits_shown = 0;
	uint64_t damage_shown = 0;
	uint64_t damage_unplaced = 0;

	uint64_t hits_ignored = 0;
	uint64_t frames = 0;
};

void fill_hud(const HudFeedInput &p_input, std::span<const PresentEvent> p_drained, const HudStatic &p_static, HudFeedState &r_state,
		core::ui::HudModel &r_model);

inline constexpr float kHudStageWidth = 1280.0f;
inline constexpr float kHudStageHeight = 720.0f;

float hud_scale(float p_width, float p_height);

struct HudPoint {
	float x = 0;
	float y = 0;
};

HudPoint hud_stage_to_window(core::ui::HudAnchor p_anchor, float p_stage_x, float p_stage_y, float p_width, float p_height);

float hud_compass_heading_deg(float p_view_yaw_rad);

float hud_bearing_deg(const sim::Vec3 &p_from, const sim::Vec3 &p_to);

int32_t hud_grenade_count(const net::WeaponsWire &p_weapons, const HudStatic &p_static);

}

namespace bf3::host {

// STAND-IN: every killer shows the default dog tags, as openBF3 has no persistence. Settle: per-player dog tags.
inline constexpr std::string_view kDefaultBasicDogtag = "ui/art/persistence/dogtag/defaulttag_left";
inline constexpr std::string_view kDefaultAdvancedDogtag = "ui/art/persistence/dogtag/defaulttag_right";

// INFERRED: the deploy screen's five kit items are slots 0, 1, 2, 6 and 7 in that order. Settle: retail footage.
inline constexpr std::array<uint8_t, core::ui::kHudSpawnKitItems> kHudSpawnSlots{ 0, 1, 2, 6, 7 };

inline constexpr const auto &kHudMenuSids = core::ui::kHudMenuActionSids;
// STAND-IN: the retail footage shows text 0x5e4fd483 "Team Deathmatch" here, whose SID no data names; this SID
// reads TEAM DEATHMATCH. Settle: a field or note naming the SID of text 0x5e4fd483.
inline constexpr std::string_view kHudTdmModeSid = "ID_M_GAMEMODE_TEAMDEATHMATCH";

struct HudTdmFeedState {
	uint32_t kill_serial = 0;
	uint32_t local_kill_serial = 0;
	uint32_t score_serial = 0;
	uint32_t kill_card_serial = 0;
	double kill_card_until_s = 0;
	double kill_card_from_s = 0;
	sim::Tick own_death_respawn_tick = 0;
	sim::Tick own_death_tick = 0;

	uint64_t deaths_fed = 0;
	uint64_t own_deaths = 0;
	uint64_t unknown_defs = 0;
	uint64_t bad_inputs = 0;
	uint64_t rows_dropped = 0;
	uint64_t frames = 0;

	RoundStats stats;
	net::MatchPhase stats_phase = net::MatchPhase::Loading;
	uint64_t logic_message_cursor = 0;
	core::ui::HudLogicMessageFeed logic_messages{};
};
static_assert(std::is_trivially_copyable_v<HudTdmFeedState>);

std::vector<size_t> conquest_flag_order(const sim::logic::ConquestParams &p_params);
uint8_t conquest_spawn_choice(const core::ui::HudSpawnPoint &p_point, const sim::logic::ConquestParams &p_params);

std::optional<net::SquadRequest> squad_flow_request(std::span<const std::string> p_params,
		std::span<const net::PlayerRow> p_players, uint8_t p_own_slot, std::optional<std::string_view> p_selected_squad,
		std::optional<std::string_view> p_selected_player);

core::ui::HudSquadOrder hud_squad_order(net::SquadOrderKind p_kind);

std::optional<net::SquadOrder> own_squad_order(std::span<const std::array<net::SquadOrder, net::kMaxSquads>> p_orders,
		std::span<const net::PlayerRow> p_players, uint8_t p_own_slot);

core::ui::HudVehicle hud_vehicle(const HudFeedInput &p_input);
float forward_yaw_deg(const core::Vec3 &p_forward);

void fill_hud_tdm(const HudFeedInput &p_input, std::span<const PresentEvent> p_drained, const HudStatic &p_static, HudTdmFeedState &r_state,
		core::ui::HudModel &r_model);

}
