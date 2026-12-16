#pragma once

#include "bf3/core/gameplay/weapon_def.h"
#include "bf3/host/loadout.h"
#include "bf3/net/protocol.h"
#include "viewmodel.h"

#include <godot_cpp/classes/global_constants.hpp>
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/variant/vector2.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace godot {
class Camera3D;
}

namespace bf3::host {
class ClientSession;
struct PresentationFrame;
struct SharedLevel;
}

namespace bf3::godot_side {

class Bf3UiScreens;
struct GameState;

inline constexpr double kDeployCheckSeconds = 420.0;
inline constexpr double kDeployCheckStepSeconds = 40.0;
inline constexpr double kDeployCheckSettleSeconds = 1.0;
inline constexpr double kDeployCheckInputSeconds = 0.3;
inline constexpr double kDeployCheckRefuseSeconds = 1.5;
inline constexpr double kDeployCheckSpawnEndSeconds = 2.5;
inline constexpr std::array<double, 6> kDeployCheckSpawnShots{ 0.0, 0.1, 0.25, 0.5, 1.0, 2.0 };
inline constexpr uint8_t kDeployCheckClickKit = 2;
inline constexpr uint8_t kDeployCheckNoKit = 0xFF;
inline constexpr uint8_t kDeployCheckKeyKit = 3;
inline constexpr std::string_view kDeployCheckKitBar = "instance1.KitBar_01.kitButton_";
inline constexpr std::string_view kDeployCheckDeployButton = "instance1.SpawnTimer_01.btnDeploy";
inline constexpr std::string_view kDeployCheckPrimarySlot = "instance1.KitBar_01.slotButton_0";
inline constexpr std::string_view kDeployCheckGridCell = "instance1.Grid_01.gridItems.cell-";
inline constexpr double kDeployCheckGridSeconds = 0.8;
inline constexpr double kDeployCheckKillCardShotSeconds = 2.5;
inline constexpr double kDeployCheckCleanSeconds = 0.5;
inline constexpr std::string_view kDeployCheckOverviewMap = "instance1.OverviewMap_01";
inline constexpr std::string_view kDeployCheckLightBars = "instance1.SpawnTimer_01.lightbars";
inline constexpr std::string_view kDeployCheckDeployStatus = "instance1.SpawnTimer_01.deployStatus";
inline constexpr std::string_view kDeployCheckTeamColourFrame = "blue";

struct DeployCheckTab {
	std::string_view name;
	std::string_view button;
};

inline constexpr std::array<DeployCheckTab, 2> kDeployCheckTabs{ {
		{ "customize", "instance1.TabBar_01.tabBarHolder.button_2" },
		{ "squad", "instance1.TabBar_01.tabBarHolder.button_1" },
} };
inline constexpr double kDeployCheckTabSeconds = 1.5;
inline constexpr uint32_t kCustomizeFirstStep = 10;
inline constexpr size_t kDeployCheckCustomizeTab = 0;
inline constexpr size_t kDeployCheckSquadTab = 1;
inline constexpr uint32_t kDeployCheckBaseSpawns = 3;

enum class DeployCheckPhase : uint8_t { Loadout, Gadget, Squad, Scope, Optic };
inline constexpr std::array<std::string_view, 5> kDeployCheckPhaseNames{ "loadout", "gadget", "squad", "scope",
	"optic" };

bool parse_deploy_check_phase(std::string_view p_text, DeployCheckPhase &r_phase);

enum class DeployFireClass : uint8_t { Assault, Lmg, Shotgun, Sniper, Pdw, Other };
inline constexpr std::array<std::string_view, 5> kDeployFireClassNames{ "ar", "lmg", "shotgun", "sniper", "pdw" };
inline constexpr std::array<uint8_t, 5> kDeployFireKits{ 0, 2, 1, 3, 1 };
inline constexpr double kDeployFireViewmodelSeconds = 20.0;
inline constexpr double kDeployFireHoldSeconds = 1.2;
inline constexpr double kDeployFireShotSeconds = 1.0 / 30.0;
inline constexpr double kDeployFireAfterSeconds = 0.8;
inline constexpr float kDeployFireKickShare = 0.1f;
inline constexpr std::array<bool, 5> kDeployFireAccessories{ true, false, false, true, false };
inline constexpr std::string_view kDeployCheckOpticSelector = "instance1.KitSelector_02";
inline constexpr std::string_view kDeployCheckBarrelSelector = "instance1.KitSelector_04";
inline constexpr std::string_view kDeployCheckSoldierKitButton = "instance1.KitView_01.mcContainer.Slot_";
inline constexpr std::string_view kDeployCheckAccessoriesButton = "instance1.KitSelector_01.mcContainer.Slot_0.button1";
inline constexpr double kDeployFireAdsSeconds = 4.0;
inline constexpr float kDeployFireFovTolerance = 1.0f;
inline constexpr float kDeployFireSightPx = 16.0f;
inline constexpr double kDeployFireExtraSpawnSeconds = 1.0;
inline constexpr size_t kDeployFireReticlePixels = 3;
inline constexpr float kDeployFireTintFloor = 0.25f;
inline constexpr float kDeployFireTintDominance = 1.5f;
inline constexpr float kDeployFireDarkMax = 0.1f;
// WHY: the Metro look leaves dark spawn views; compare the lens interior against the same spawn's idle frame, with a
// 0.25 share-point margin, so a clear dark lens passes while a blacked-out lens (share above idle + margin) fails.
inline constexpr float kDeployFireInsideDarkMargin = 0.25f;
inline constexpr float kDeployFireBlackMax = 1.5f / 255.0f;
inline constexpr float kDeployFireHousingBlackShare = 0.5f;
inline constexpr size_t kDeployFireShadeBins = 50;
inline constexpr float kDeployFireShadeInsidePx = 90.0f;
inline constexpr float kDeployFireShadeOutsidePx = 10.0f;
inline constexpr float kDeployFireShadeBinPx = 2.0f;
inline constexpr float kDeployFireShadeClearFrom = 0.3f;
inline constexpr float kDeployFireShadeClearTo = 0.6f;
inline constexpr float kDeployFireDarkShare = 0.95f;
inline constexpr float kDeployFireEdgePx = 2.0f;
inline constexpr float kDeployFireRingPx = 60.0f;
inline constexpr float kDeployFireSteadyPx = 0.5f;

struct SightPixels {
	std::string reticle_mesh;
	float reticle_px = 0.0f;
	size_t disc = 0, tinted = 0;
	bool surround = false;
	float inner_px = 0.0f, outer_px = 0.0f;
	size_t band = 0, band_dark = 0;
	size_t ring = 0, ring_dark = 0, ring_black = 0;
	size_t inside = 0, inside_dark = 0;
	size_t base_inside = 0, base_inside_dark = 0;
	bool surround_vertex_colour = false;
	float surround_colour_inner = 1.0f, surround_colour_outer = 1.0f;
	std::array<float, kDeployFireShadeBins> shade_profile{};
	float shade_fade_px = 0.0f;
	float shade_r90 = -1.0f, shade_r10 = -1.0f;
};

struct DeployCheckList {
	uint32_t count = 0;
	int32_t selected = -1;
	std::array<uint32_t, 32> items{};
	uint32_t chosen = 0;
};

inline constexpr size_t kDeployCheckGadget2List = 0;
inline constexpr size_t kDeployCheckOpticList = 1;
inline constexpr size_t kDeployCheckBarrelList = 2;
inline constexpr std::string_view kDeployCheckSelectorRight = ".mcContainer.Slot_0.buttonRight";

struct DeployCheckState {
	bool alive = false;
	uint32_t own_spawns = 0;
	uint32_t own_deaths = 0;
	uint8_t spawn_kit = 0;
	uint8_t own_kit = 0;
	float time_to_respawn = 0.0f;
	uint64_t spawn_actions = 0;
	uint64_t kits_from_flow = 0;
	uint64_t glitches = 0;
	uint64_t dim_outs = 0;
	uint32_t glitch_triggers = 0;
	float glitch_power = 0.0f;
	uint64_t picks_from_flow = 0;
	uint32_t loadout_requests = 0;
	uint32_t primary_count = 0;
	int32_t primary_selected = -1;
	std::array<uint32_t, 32> primary_items{};
	uint32_t chosen_primary = 0;
	uint32_t spawned_primary = 0;
	std::array<uint32_t, bf3::sim::weapons::kMaxWeaponSlots> spawned_items{};
	std::array<uint16_t, bf3::sim::weapons::kMaxWeaponSlots> spawned_defs{};
	uint16_t chosen_gadget2_def = bf3::sim::weapons::kNoWeapon;
	std::string chosen_gadget2_unlock;
	bool spawned_primary_fire_fx = false;
	bool spawned_primary_audio = false;
	uint64_t concepts_found = 0;
	std::array<DeployCheckList, 3> lists{};
	std::array<DeployFireClass, 32> primary_classes{};
	uint16_t primary_def = 0xFFFF;
	std::string primary_unlock;
	std::string vm_unlock;
	std::string vm_mesh;
	int32_t vm_item = -1;
	int32_t vm_preloaded = 0;
	uint32_t vm_shots = 0;
	bool vm_fire_action = false;
	bool vm_fire_procedural = false;
	float vm_kick_back = 0.0f;
	float vm_kick_tuning = 0.0f;
	std::string vm_fire_source;
	bool vm_bolt_action = false;
	std::string vm_bolt_source;
	uint64_t audio_own_bursts = 0;
	uint64_t audio_one_shots = 0;
	uint64_t audio_unbound = 0;
	uint64_t fx_own_shots = 0;
	uint64_t fx_muzzle_starts = 0;
	bool extra_valid = false;
	uint16_t extra_def = 0xFFFF;
	bool extra_firing = false;
	uint8_t extra_burst_seq = 0;
	bool crowd_mesh = false;
	std::string extra_fact;
	uint32_t suppressor_item = 0;
	std::array<uint32_t, bf3::host::kLoadoutAccessories> own_picks{};
	std::vector<std::string> picked_unlocks;
	std::vector<std::string> vm_attached;
	float camera_fov = 0.0f;
	float vm_zoom_fov = 0.0f;
	float vm_fov_progress = 0.0f;
	std::string vm_zoom_controller;
	uint64_t audio_accessory_sounds = 0;
	uint64_t fx_accessory_effects = 0;
	bool extra_gear_match = false;
	size_t crowd_gear_meshes = 0;
	bool vm_sight = false;
	godot::Vector2 vm_sight_px;
	SightSurfaces vm_sight_surfaces;
	std::vector<SightMark> vm_sight_marks;
	std::vector<std::string> optic_unlocks;
	std::string chosen_optic_unlock;
	bool vm_weapon_drawn = false;
	bool vm_scope_only = false;
	bool vm_optic_hides_weapon = false;
	float vm_ads_blend = 0.0f;
	std::string vm_pose;
	bool extra_pick_valid = false;
	bf3::net::LoadoutRequest extra_pick;
	std::string extra_pick_unlock;
	uint8_t extra_slot = 0xFF;
	bool extra_gear_named = false;
	size_t crowd_extra_meshes = 0;
};

struct DeployCheckIo {
	std::function<void(godot::Key, bool)> press;
	std::function<void(godot::Vector2)> move;
	std::function<void(godot::Vector2, bool)> click;
	std::function<void()> suicide;
	std::function<void(bool)> hold_scoreboard;
	std::function<void(uint8_t)> kit_key;
	std::function<bool(const std::string &)> shot;
	std::function<DeployCheckState()> state;
	std::function<void(bool)> hold_fire;
	std::function<bool(std::string *)> join;
	std::function<void(bool)> hold_zoom;
	std::function<void(const bf3::net::LoadoutRequest &)> extra_loadout;
	std::function<void(uint8_t)> extra_spawn;
	std::function<godot::Ref<godot::Image>()> frame;
};

class DeployCheck {
public:
	DeployCheck(std::string p_shots_dir, DeployCheckPhase p_phase, std::string p_optic = {});

	bool frame(Bf3UiScreens &r_screens, double p_now_s, const DeployCheckIo &p_io);
	std::string report() const;
	int exit_code() const { return passed_ && failures_ == 0 ? 0 : 1; }

private:
	enum class Phase : uint8_t {
		Join,
		JoinDeploy,
		SpawnEnd,
		Suicide,
		Counter,
		Counting,
		KitKey,
		KitClick,
		GridOpen,
		GridPick,
		TabProbe,
		Ready,
		TabHeld,
		ClickDeploy,
		EnterBlocked,
		EnterDeploy,
		Fire,
		Done,
	};
	void step(Bf3UiScreens &r_screens, double p_now_s, const DeployCheckIo &p_io, const DeployCheckState &p_st);
	void row(const std::string &p_name, bool p_pass, const std::string &p_detail);
	void enter(Phase p_phase, double p_now_s, const DeployCheckState &p_st);
	void spawned(const std::string &p_row, std::string p_how, uint8_t p_kit, Phase p_next, double p_now_s);
	bool click_clip(
			Bf3UiScreens &r_screens, std::string_view p_partition, std::string_view p_path, const DeployCheckIo &p_io);
	void tap(const DeployCheckIo &p_io, godot::Key p_key);
	void shot(const DeployCheckIo &p_io, const std::string &p_name, double p_now_s);
	static bool up(const Bf3UiScreens &p_screens, std::string_view p_partition);
	static bool shown(const Bf3UiScreens &p_screens, std::string_view p_partition);
	static std::string node_fact(Bf3UiScreens &r_screens, std::string_view p_partition, std::string_view p_path);
	static bool spawn_row_drawn(Bf3UiScreens &r_screens, std::string &r_fact);

	bool fires() const { return kind_ == DeployCheckPhase::Scope || kind_ == DeployCheckPhase::Optic; }
	size_t fire_classes() const { return kind_ == DeployCheckPhase::Optic ? 1u : kDeployFireClassNames.size(); }
	bool pick_named_optic(
			Bf3UiScreens &r_screens, double p_now_s, const DeployCheckIo &p_io, const DeployCheckState &p_st);
	uint32_t tab_spawns() const;
	uint32_t expected_spawn_ends() const;

	std::string shots_dir_;
	DeployCheckPhase kind_ = DeployCheckPhase::Loadout;
	std::string optic_;
	uint32_t spawn_gadget_ = 0;
	uint16_t spawn_gadget_def_ = bf3::sim::weapons::kNoWeapon;
	std::string spawn_gadget_unlock_;
	Phase phase_ = Phase::Join;
	Phase after_ = Phase::Done;
	double start_s_ = -1.0;
	double phase_s_ = 0.0;
	double ready_s_ = -1.0;
	int32_t sub_ = 0;
	size_t spawn_shot_ = 0;
	size_t log_seen_ = 0;
	uint32_t spawn_ends_ = 0;
	DeployCheckState mark_;
	std::vector<std::string> lines_;
	uint32_t rows_ = 0;
	uint32_t failures_ = 0;
	bool done_ = false;
	bool passed_ = false;
	bool alive_while_counting_ = false;
	godot::Vector2 click_at_;
	std::string spawn_row_;
	std::string spawn_how_;
	uint8_t spawn_kit_ = kDeployCheckNoKit;
	uint32_t spawn_primary_ = 0;
	uint32_t picked_ = 0;
	int32_t pick_index_ = -1;
	size_t tab_ = 0;
	uint32_t probe_step_ = 0;
	double probe_s_ = 0.0;
	std::string tab_opened_;
	DeployCheckState cust_mark_;
	uint32_t cust_expected_ = 0;
	void customize(Bf3UiScreens &r_screens, double p_now_s, const DeployCheckIo &p_io, const DeployCheckState &p_st);

	size_t fire_class_ = 0;
	uint32_t fire_step_ = 0;
	double fire_s_ = 0.0;
	bool fire_joined_ = false;
	bool fire_shot_taken_ = false;
	double fire_first_shot_s_ = -1.0;
	bool fire_bolt_seen_ = false;
	uint32_t fire_item_ = 0;
	int32_t fire_cell_ = -1;
	double fire_vm_wait_s_ = 0.0;
	bool fire_action_seen_ = false;
	bool fire_procedural_seen_ = false;
	float fire_kick_peak_ = 0.0f;
	std::string fire_extra_fact_;
	bool fire_extra_seen_ = false;
	uint16_t fire_extra_def_ = 0xFFFF;
	DeployCheckState fire_mark_;
	uint32_t fire_clicks_ = 0;
	uint32_t fire_optic_expected_ = 0;
	DeployCheckState fire_ads_;
	DeployCheckState fire_hip_;
	godot::Ref<godot::Image> fire_idle_frame_;
	SightPixels fire_sight_pixels_;
	bool fire_steady_ = false;
	bool fire_extra_requested_ = false;
	double fire_extra_spawn_s_ = 0.0;
	void fire_accessories(
			Bf3UiScreens &r_screens, double p_now_s, const DeployCheckIo &p_io, const DeployCheckState &p_st);
	void fire_accessory_rows(const DeployCheckState &p_st);
	void fire(Bf3UiScreens &r_screens, double p_now_s, const DeployCheckIo &p_io, const DeployCheckState &p_st);
	void fire_next(uint32_t p_step, double p_now_s);
	void fire_rows(const DeployCheckState &p_st);
};

void fill_deploy_fire_state(DeployCheckState &r_state, GameState &r_game, const bf3::host::PresentationFrame &p_frame,
		const bf3::host::SharedLevel *p_level, const bf3::host::ClientSession *p_extra, const godot::Camera3D *p_eye);

SightPixels sight_pixels(
		const godot::Image &p_frame, std::span<const SightMark> p_marks, const godot::Image *p_idle = nullptr);

void fill_deploy_optic_state(DeployCheckState &r_state, const bf3::host::LoadoutCatalog *p_catalog, uint8_t p_team);

DeployFireClass deploy_fire_class(const bf3::host::LoadoutCatalog &p_catalog,
		std::span<const bf3::core::gameplay::WeaponDef> p_defs, uint8_t p_team, uint32_t p_item);
}
