#include "level_session_game.h"
#include "level_session_tdm.h"
#include "native_flow.h"

#include "bf3_localisation.h"
#include "fx_renderer.h"
#include "fx_trace.h"
#include "game_audio.h"
#include "bf3/client_audio/logic_sound_audio.h"
#include "game_crowd.h"
#include "game_fx.h"
#include "godot_cache.h"
#include "godot_util.h"
#include "hud_items.h"
#include "match_host.h"
#include "minimap_hud.h"
#include "native_hud.h"
#include "ui_assets.h"
#include "ui_pages.h"
#include "ui_stage.h"
#include "video_memory.h"
#include "viewmodel.h"
#include "viewmodel_muzzle.h"

#if OPENBF3_BUILD_CHECKS
#include "m1_check.h"
#endif

#include "bf3/core/gameplay/soldier_camera.h"
#include "bf3/core/install.h"
#include "bf3/core/util/elapsed.h"
#include "bf3/core/util/text.h"
#include "bf3/host/bot_fill.h"
#include "bf3/host/kits.h"
#include "bf3/host/loadout.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/weapons/sim_time.h"
#include "bf3/sim/weapons/weapon_sim.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/input.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_map.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/node2d.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/standard_material3d.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/world3d.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

namespace bf3::godot_side {

using namespace godot;
namespace host = bf3::host;
namespace render = bf3::render;
namespace sim = bf3::sim;
namespace sw = bf3::sim::weapons;

namespace {

constexpr uint32_t kMaxPlayableBots = 32;
constexpr uint32_t kPlayableDefaultBots = 24;
constexpr uint32_t kPlayCaseBots = 16;
constexpr uint32_t kFirefightBots = 64;
constexpr size_t kMaxPredictedKept = 1u << 16;
// WHY: a move this long in one frame is a respawn or a teleport, never a step, so each place the soldier appears logs
// its probe slot once.
constexpr float kOwnProbeLogMove = 50.0f;

double steady_s() {
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

using bf3::core::to_lower_ascii;

const char *team_name(uint8_t p_team) {
	return p_team == 1 ? "US" : (p_team == 2 ? "RU" : "?");
}

Label *make_label(int p_size, HorizontalAlignment p_align) {
	Label *l = memnew(Label);
	l->add_theme_color_override("font_color", Color(1, 1, 1));
	l->add_theme_color_override("font_shadow_color", Color(0, 0, 0, 0.9f));
	l->add_theme_constant_override("shadow_offset_x", 1);
	l->add_theme_constant_override("shadow_offset_y", 1);
	l->add_theme_font_size_override("font_size", p_size);
	l->set_horizontal_alignment(p_align);
	l->set_mouse_filter(Control::MOUSE_FILTER_IGNORE);
	return l;
}

Ref<StandardMaterial3D> tint_material(const Color &p_color) {
	Ref<StandardMaterial3D> m;
	m.instantiate();
	m->set_albedo(p_color);
	m->set_roughness(0.8f);
	return m;
}

fx::Vec3 to_fx(const Vector3 &p_v) {
	return fx::Vec3{ p_v.x, p_v.y, p_v.z };
}

fx::Transform fx_frame_of(const Vector3 &p_origin, const Vector3 &p_forward, const Vector3 &p_up_hint) {
	const Vector3 f = p_forward.normalized();
	Vector3 r = p_up_hint.cross(f);
	if (r.length() < 1e-4f) {
		r = Vector3(0, 0, 1).cross(f);
	}
	r = r.normalized();
	fx::Transform t;
	t.right = to_fx(r);
	t.up = to_fx(f.cross(r).normalized());
	t.forward = to_fx(f);
	t.trans = to_fx(p_origin);
	return t;
}

}

void ServerShotRecorder::weapon_tick(uint8_t p_slot, const sim::Command &p_command, const sw::SoldierWeaponsState &p_after, const sw::WeaponTickOutput &p_out) {
	(void)p_after;
	if (int(p_slot) != slot_.load(std::memory_order_acquire) || (p_out.shot_count == 0 && p_out.timed_count == 0)) {
		return;
	}
	std::lock_guard lock(mutex_);
	for (uint8_t i = 0; i < p_out.shot_count && i < p_out.shots.size(); ++i) {
		if (shots_.size() >= kMaxRecords) {
			dropped_.fetch_add(1, std::memory_order_relaxed);
			continue;
		}
		shots_.push_back({ p_command.tick, p_out.shots[i] });
	}
	for (uint8_t i = 0; i < p_out.timed_count && i < p_out.timed.size(); ++i) {
		if (timed_.size() >= kMaxRecords) {
			dropped_.fetch_add(1, std::memory_order_relaxed);
			continue;
		}
		timed_.push_back({ p_command.tick, p_out.timed[i] });
	}
}

void ServerShotRecorder::damage(uint32_t p_tick, const sw::DamageEvent &p_event, bool p_applied, float p_health_after) {
	std::lock_guard lock(mutex_);
	if (damage_.size() >= kMaxRecords) {
		dropped_.fetch_add(1, std::memory_order_relaxed);
		return;
	}
	damage_.push_back({ p_tick, p_event, p_applied, p_health_after });
}

void ServerShotRecorder::projectiles(uint32_t p_tick, const sw::ProjectileStepOutput &p_out, std::span<const sw::Projectile> p_live) {
	(void)p_live;
	const int slot = slot_.load(std::memory_order_acquire);
	if (p_out.detonations.empty() || slot < 0) {
		return;
	}
	std::lock_guard lock(mutex_);
	for (const sw::DetonationEvent &d : p_out.detonations) {
		if (int(d.player_slot) != slot) {
			continue;
		}
		if (detonations_.size() >= kMaxRecords) {
			dropped_.fetch_add(1, std::memory_order_relaxed);
			continue;
		}
		detonations_.push_back({ p_tick, d });
	}
}

void ServerShotRecorder::take_detonations(std::vector<Detonation> &r_detonations) {
	std::lock_guard lock(mutex_);
	r_detonations.insert(r_detonations.end(), detonations_.begin(), detonations_.end());
	detonations_.clear();
}

void ServerShotRecorder::take(std::vector<Shot> &r_shots, std::vector<Timed> &r_timed, std::vector<Damage> &r_damage) {
	std::lock_guard lock(mutex_);
	r_shots.insert(r_shots.end(), shots_.begin(), shots_.end());
	r_timed.insert(r_timed.end(), timed_.begin(), timed_.end());
	r_damage.insert(r_damage.end(), damage_.begin(), damage_.end());
	shots_.clear();
	timed_.clear();
	damage_.clear();
}

bool GameState::wants_case(M2aCase p_case) const {
	return std::find(cases.begin(), cases.end(), p_case) != cases.end();
}

static_assert(std::tuple_size_v<CatalogPicks> == host::kLoadoutAccessories);

int GameState::own_item(uint16_t p_def) const {
	if (p_def != sw::kNoWeapon && p_def == own_gear.def && own_picks != CatalogPicks{} &&
			(own_team == 1 || own_team == 2)) {
		const auto it = gear_items[size_t(own_team - 1)].find({ p_def, own_picks });
		if (it != gear_items[size_t(own_team - 1)].end()) {
			return it->second;
		}
	}
	return item_of(own_team, p_def);
}

void GameState::want_own_gear(const net::SoldierGear &p_gear) {
	own_gear = p_gear;
	own_gear_team = own_team;
	own_picks = {};
	const host::LoadoutItem *item =
			loadouts != nullptr ? host::loadout_primary_item(*loadouts, own_team, p_gear.def) : nullptr;
	if (item == nullptr) {
		return;
	}
	const host::LoadoutAccessorySet set = host::loadout_accessory_set(*item, p_gear.accessories);
	own_picks = set.picked;
	if (own_picks == CatalogPicks{} || catalog == nullptr) {
		return;
	}
	catalog->request_viewmodel(
			own_team, p_gear.def, item->unlock, render::WeaponAccessories{ set.active, set.listed }, own_picks);
}

int GameState::item_of(uint8_t p_team, uint16_t p_def) const {
	if (p_team < 1 || p_team > 2) {
		return -1;
	}
	const auto it = def_items[size_t(p_team - 1)].find(p_def);
	return it != def_items[size_t(p_team - 1)].end() ? it->second : -1;
}

bool GameState::slot_selectable(const bf3::net::WeaponSlotWire &p_slot) const {
	if (p_slot.def == sw::kNoWeapon) {
		return false;
	}
	if (p_slot.magazine > 0 || p_slot.reserve > 0 || p_slot.def >= def_switch_when_empty.size() ||
			def_switch_when_empty[p_slot.def]) {
		return true;
	}
	return gunplay != nullptr && gunplay->table != nullptr && p_slot.def < gunplay->table->defs.size() &&
			gunplay->table->defs[p_slot.def].unlimited_ammo;
}

bool GameState::hud_ready() const {
	return (hud_items == nullptr || hud_items->is_loaded()) && (native_hud == nullptr || native_hud->is_ready());
}

void Bf3LevelSession::GameDeleter::operator()(Game *p_session) const {
	delete p_session;
}

void Bf3LevelSession::game_parse_args() {
	const bool scene_game = has_meta("openbf3_game") && bool(get_meta("openbf3_game"));
	const bool check_case = has_check_arg("m2a-check");
	const bool check_firefight = has_check_arg("m2a-firefight");
	const bool check = check_case || check_firefight;
	if (!scene_game && !check) {
		return;
	}
	game_.reset(new Game());
	Game &g = *game_;
	g.enabled = true;
	g.playable = !check;
	std::string error;
	if (check_case) {
		bf3::core::Result<std::vector<M2aCase>> cases = parse_m2a_cases(user_arg_value("m2a-check"));
		if (!cases) {
			error = cases.error().message;
		} else {
			g.cases = std::move(*cases);
		}
	}
	if (check_firefight && !g.wants_case(M2aCase::Firefight)) {
		g.cases.push_back(M2aCase::Firefight);
	}
	if (has_user_arg("kit")) {
		const int kit = std::atoi(user_arg_value("kit").c_str());
		if (kit < 0 || kit >= int(host::kKitCount)) {
			error = "--kit=" + user_arg_value("kit") + ": not 0..3 (assault, engineer, support, recon)";
		}
		g.kit = uint8_t(std::clamp(kit, 0, int(host::kKitCount) - 1));
	}
	if (has_user_arg("team")) {
		const int team = std::atoi(user_arg_value("team").c_str());
		if (team != 1 && team != 2) {
			error = "--team=" + user_arg_value("team") + ": not 1 or 2";
		}
		g.team = team == 2 ? 2 : 1;
	}
	// STAND-IN: the listen game's respawn delay (firefight and TDM rules), 5 s, 1 s in checks. Settle: the mode's
	// respawn time in the data.
	g.respawn_s = g.checks() ? 1.0 : 5.0;
	if (has_user_arg("respawn")) {
		const double s = std::atof(user_arg_value("respawn").c_str());
		if (!(s >= 0.1 && s <= 120.0)) {
			error = "--respawn=" + user_arg_value("respawn") + ": not 0.1..120 seconds";
		}
		g.respawn_s = std::clamp(std::isfinite(s) ? s : 5.0, 0.1, 120.0);
	}
	g.next_kit = g.kit;
	g.next_team = g.team;
	g.record_predicted = g.wants_case(M2aCase::Range) || g.wants_case(M2aCase::Reload) || g.wants_case(M2aCase::Kits) ||
			g.wants_case(M2aCase::Takedown);
	g.check_options.shots_dir = utf8_path(user_arg_value("m2a-shots"));
#if OPENBF3_BUILD_CHECKS
	if (has_check_arg("native-hud-moments")) {
		g.hud_moments = std::make_unique<NativeHudMomentRun>(user_arg_value("native-hud-moments"), user_arg_value("native-hud-ids"));
	}
	if (has_check_arg("crosshair-walk")) {
		g.crosshair_walk = std::make_unique<CrosshairWalkRun>();
	}
	if (has_check_arg("tree-hits")) {
		g.tree_hits = std::make_unique<TreeHitsRun>(user_arg_value("tree-hits"));
		if (!g.tree_hits->ok()) {
			UtilityFunctions::push_error(to_godot(g.tree_hits->error()));
			g.tree_hits.reset();
		}
	}
	if (has_check_arg("tree-ram")) {
		g.tree_ram = std::make_unique<TreeRamRun>(user_arg_value("tree-ram"));
	}
	if (has_check_arg("gadgets-draw")) {
		g.gadgets_draw = std::make_unique<GadgetsDrawRun>();
	}
	if (has_check_arg("smoke-sight")) {
		g.smoke_sight = std::make_unique<SmokeSightRun>(user_arg_value("smoke-sight-shot"));
	}
	if (has_check_arg("minimap-vehicle")) {
		g.minimap_vehicle = std::make_unique<MinimapVehicleRun>(user_arg_value("minimap-vehicle-shot"));
	}
	if (has_check_arg("vehicle-drive")) {
		g.vehicle_drive = std::make_unique<VehicleDriveRun>(user_arg_value("vehicle-shots"),
				has_user_arg("vehicle-zoom"), has_user_arg("vehicle-ifv"), has_user_arg("vehicle-boost"),
				user_arg_value("vehicle-jeep"), has_user_arg("vehicle-commander"));
	}
	if (has_check_arg("vault-run")) {
		g.vault_run = std::make_unique<VaultRunCheck>(user_arg_value("vault-shots"));
	}
	if (has_check_arg("water-run")) {
		g.water_run = std::make_unique<WaterRunCheck>(user_arg_value("water-shots"));
	}
	if (has_check_arg("ladder-run")) {
		g.ladder_run = std::make_unique<LadderRunCheck>(user_arg_value("ladder-shots"));
	}
	if (has_check_arg("bot-vehicles")) {
		g.bot_vehicles = std::make_unique<BotVehiclesCheck>(user_arg_value("bot-vehicles-shots"));
	}
	if (has_check_arg("bot-arrival")) {
		g.bot_arrival = std::make_unique<BotArrivalCheck>(user_arg_value("bot-arrival-shots"));
	}
	if (has_check_arg("ai-debug-check")) {
		g.ai_debug_check = std::make_unique<AiDebugCheck>(user_arg_value("ai-debug-shots"));
	}
	if (has_check_arg("net-overlay-check")) {
		g.net_overlay_check = std::make_unique<NetOverlayCheck>(user_arg_value("net-overlay-shots"));
	}
	if (has_check_arg("minimap-modes")) {
		g.minimap_modes = std::make_unique<MinimapModesCheck>(user_arg_value("level"), user_arg_value("minimap-mode"));
	}
	if (has_check_arg("conquest-hud")) {
		g.conquest_hud = std::make_unique<ConquestHudCheck>(user_arg_value("conquest-hud-shot"));
	}
	if (has_check_arg("icons3d-check")) {
		g.icons3d = std::make_unique<Icons3dCheck>();
		mapper_.set_scripted(true);
	}
	if (has_check_arg("commo-rose-check")) {
		g.commo_rose = std::make_unique<CommoRoseCheck>();
		mapper_.set_scripted(true);
	}
	if (has_check_arg("fire-guard-check")) {
		g.fire_guard = std::make_unique<FireGuardCheck>(user_arg_value("fire-guard-shots"));
	}
	if (has_check_arg("audio-areas-check")) {
		std::vector<AudioAreasPoint> points;
		std::string why;
		if (parse_audio_areas_points(user_arg_value("audio-areas-points"), points, why)) {
			g.audio_areas = std::make_unique<AudioAreasCheck>(std::move(points));
		} else {
			error = why;
		}
	}
#endif
	if (has_user_arg("m2a-play-seconds")) {
		g.check_options.play_seconds = std::clamp(std::atof(user_arg_value("m2a-play-seconds").c_str()), 5.0, 3600.0);
	}
	if (has_user_arg("fx-trace") || has_user_arg("audio-trace")) {
		g.traces = std::make_shared<FxTraces>();
		g.traces->fx_path = user_arg_value("fx-trace");
		g.traces->audio_path = user_arg_value("audio-trace");
	}

	const bool firefight_case = g.wants_case(M2aCase::Firefight);
	if (!has_user_arg("bots")) {
		bots_ = g.playable ? kPlayableDefaultBots : (firefight_case ? kFirefightBots : (g.wants_case(M2aCase::Play) ? kPlayCaseBots : 0u));
	}
	g.firefight_pairs = firefight_case;
	if (firefight_case && bots_ > kFirefightBots) {
		bots_ = kFirefightBots;
	} else if (!firefight_case && bots_ > kMaxPlayableBots) {
		UtilityFunctions::print(to_godot("[game] --bots=" + std::to_string(bots_) + " lowered to " + std::to_string(kMaxPlayableBots) +
				" (the player must stay inside the lag-compensation slots)"));
		bots_ = kMaxPlayableBots;
	}
	nav_overlay_ = bots_ > 0 && has_user_arg("nav-overlay");
	tdm_parse_args(error);
	if (!has_user_arg("walkers")) {
		walkers_ = 0;
	}
	if (g.checks() && quit_after_ <= 0.0) {

		quit_after_ = 1.0e9;
	}
	mapper_.enable_weapons(true);
	mapper_.enable_vehicles();

	g.vm_tuning_source = "res://config/viewmodel_tuning.cfg";
	if (FileAccess::file_exists(to_godot(g.vm_tuning_source))) {
		bf3::core::Result<bf3::anim::ViewmodelTuning> t = bf3::anim::parse_viewmodel_tuning(to_std(FileAccess::get_file_as_string(to_godot(g.vm_tuning_source))));
		if (t) {
			g.vm_tuning = *t;
		} else {
			error = g.vm_tuning_source + ": " + t.error().message;
		}
	} else {
		g.vm_tuning_source = "(missing: built-in defaults)";
	}

	const bool windowed = DisplayServer::get_singleton()->get_name() != String("headless");
	if (windowed) {
		if (Bf3Localisation::current() == nullptr) {
			g.localisation = memnew(Bf3Localisation);
			g.localisation->set_name("GameLocalisation");
			add_child(g.localisation);
		}
		if (Bf3UiAssets::current() == nullptr) {
			g.ui_assets = memnew(Bf3UiAssets);
			g.ui_assets->set_name("GameUiAssets");
			add_child(g.ui_assets);
		}
	}
	std::string cases_text;
	for (M2aCase c : g.cases) {
		cases_text += (cases_text.empty() ? "" : ",") + std::string(m2a_case_name(c));
	}
	char line[512];
	if (has_user_arg("connect")) {
		std::snprintf(line, sizeof(line), "[game] %s: kit %s, team %s, respawn and bots from the server%s%s",
				g.playable ? "playable scene" : "check run", host::kit_role_name(host::KitRole(g.kit)),
				team_name(g.team), cases_text.empty() ? "" : ", cases ", cases_text.c_str());
	} else {
		std::snprintf(line, sizeof(line), "[game] %s: kit %s, team %s, respawn %.1f s, bots %u, walkers %u%s%s",
				g.playable ? "playable scene" : "check run", host::kit_role_name(host::KitRole(g.kit)),
				team_name(g.team), g.respawn_s, bots_, walkers_, cases_text.empty() ? "" : ", cases ",
				cases_text.c_str());
	}
	UtilityFunctions::print(line);
	if (!error.empty()) {
		UtilityFunctions::print(to_godot("[game] bad arguments: " + error));
		std::lock_guard lock(loader_mutex_);
		load_error_ = error;
		load_failed_.store(true, std::memory_order_release);
	}
}

void Bf3LevelSession::game_load_options(host::SharedLoadOptions &r_options) {
	if (!game_) {
		return;
	}
	r_options.gunplay = true;
	tdm_load_options(r_options);
	if (!scene_) {
		return;
	}

	Game *g = game_.get();

	g->crowd = std::unique_ptr<Bf3GameCrowd, void (*)(Bf3GameCrowd *)>(new Bf3GameCrowd(), &delete_part<Bf3GameCrowd>);
	g->crowd_loader = std::thread([this, g]() {
		const double t0 = steady_s();
		std::shared_ptr<bf3::core::Cache> cache;
		if (!no_cache_) {
			AcquiredCache acquired = acquire_cache(cache_root_, guard_);
			if (acquired.status == bf3::core::CacheStatus::Ok) {
				cache = acquired.cache;
			}
		}
		if (const bf3::core::Status s = g->crowd->load_body(install_, cache.get(), &stop_); !s.ok()) {
			g->crowd_body_error = s.error().message;
		}
		cache.reset();
		g->crowd_body_seconds = steady_s() - t0;
	});
	g->vm_loader = std::thread([this, g]() {
		const double t0 = steady_s();
		std::shared_ptr<bf3::core::Cache> cache;
		if (!no_cache_) {
			AcquiredCache acquired = acquire_cache(cache_root_, guard_);
			if (acquired.status == bf3::core::CacheStatus::Ok) {
				cache = acquired.cache;
			}
		}
		const std::string superbundle = "Win32/Levels/" + level_ + "/" + level_;
		const auto fail = [&](const std::string &p_error) {
			g->vm_error = p_error;
			g->vm_seconds = steady_s() - t0;
			g->vm_done.store(true, std::memory_order_release);
		};
		bf3::core::Result<std::unique_ptr<render::ViewmodelSources>> sources = render::open_viewmodel_sources(install_, superbundle, &g->vm_progress);
		if (!sources) {
			fail("viewmodel sources: " + sources.error().message);
			return;
		}
		(*sources)->weapon_detail = user_arg_value("weapon-detail") != "0";
		if (stop_.load(std::memory_order_acquire)) {
			fail("stopped");
			return;
		}
		bf3::core::Result<std::vector<render::ViewmodelKit>> kits = render::read_viewmodel_kits(*(*sources)->ebx, render::viewmodel_level_id(superbundle), mode_);
		if (!kits) {
			fail("viewmodel kits: " + kits.error().message);
			return;
		}
		g->vm_kits = std::move(*kits);
		if (g->tdm) {
			render::add_assault_gadget(g->vm_kits, host::kTdmAssaultGadget);
		}
		for (const int team : { 1, 2 }) {
			if (stop_.load(std::memory_order_acquire)) {
				fail("stopped");
				return;
			}
			render::ViewmodelSetSpec spec = render::team_viewmodel_set(g->vm_kits, team);
			spec.superbundle = superbundle;
			spec.vault = false;
			bf3::core::Result<std::unique_ptr<render::ViewmodelSet>> set = render::load_viewmodel_set(**sources, spec, &g->vm_progress, cache.get());
			if (!set) {
				fail(std::string(team == 1 ? "US" : "RU") + " viewmodel set: " + set.error().message);
				return;
			}
			g->vm_sets[size_t(team - 1)] = std::move(*set);
		}
		g->vm_sources = std::move(*sources);
		g->vm_seconds = steady_s() - t0;
		cache.reset();
		g->vm_done.store(true, std::memory_order_release);
	});
}

bool Bf3LevelSession::game_load_assets(const host::LevelDatabase &p_db, bf3::core::Cache *p_cache, unsigned p_threads, std::string *r_error) {
	if (!game_) {
		return true;
	}
	Game &g = *game_;
	if (g.vm_loader.joinable()) {
		g.vm_loader.join();
	}
	const std::shared_ptr<const host::SharedLevel> shared = shared_level();
	if (shared == nullptr || shared->gunplay == nullptr) {
		*r_error = "the level loaded without gunplay tables";
		return false;
	}
	bf3::core::Result<std::shared_ptr<const host::ClientGunplayInputs>> inputs = host::make_client_gunplay_inputs(*shared);
	if (!inputs) {
		*r_error = inputs.error().message;
		return false;
	}
	g.gunplay = *inputs;
	g.def_switch_when_empty.clear();
	g.def_aiming.clear();
	for (const bf3::core::gameplay::WeaponDef &d : shared->gunplay->defs) {
		g.def_switch_when_empty.push_back(d.allow_switching_out_of_ammo);
		g.def_aiming.push_back(d.aiming);
	}
	g.breath_params = sw::make_breath_params(shared->gunplay->soldier);
	const bf3::core::gameplay::WeaponSwitching &switching = shared->gunplay->switching;
	const bf3::core::gameplay::DirectWeaponSwitch *grenade =
			switching.direct_of(bf3::core::gameplay::kThrowGrenadeAction);
	uint16_t switch_back_from = 0;
	for (uint8_t s = 0; s < sw::kMaxWeaponSlots; ++s) {
		if (grenade != nullptr && switching.switches_back(bf3::core::gameplay::kThrowGrenadeAction, s)) {
			switch_back_from = uint16_t(switch_back_from | (1u << s));
		}
	}
	mapper_.set_quick_throw(
			grenade != nullptr ? grenade->to_slot : bf3::core::gameplay::kNoSwitchSlot, switch_back_from);
	bf3::core::Result<host::HudStatic> hud_static = host::make_hud_static(*g.gunplay->table, shared->gunplay->defs);
	if (hud_static) {
		g.hud_static = std::move(*hud_static);
	} else {
		g.hud_static_error = hud_static.error().message;
	}
	if (g.checks()) {

		bf3::core::Result<std::unique_ptr<sim::CollisionWorld>> world = sim::CollisionWorld::create(shared->static_world);
		if (world) {
			g.world = std::move(*world);
		}
		g.recorder = std::make_shared<ServerShotRecorder>();
	}

	GameLoadInputs li;
	li.db = &p_db;
	li.shared = shared;
	li.cache = p_cache;
	li.threads = p_threads;
	li.stop = &stop_;
	li.progress = &progress_;
	li.own_team = g.team;
	(void)li;
	if (scene_) {
		const auto note = [&g](const std::string &p_line) {
			if (g.part_notes.size() < 64) {
				g.part_notes.push_back(p_line);
			}
		};
		{
			const double t0 = steady_s();
			g.fx = std::unique_ptr<Bf3GameFx, void (*)(Bf3GameFx *)>(new Bf3GameFx(), &delete_part<Bf3GameFx>);
			if (const bf3::core::Status s = g.fx->load(li); !s.ok()) {
				note("[game] ERROR fx load: " + s.error().message);
				g.fx.reset();
			} else {
				const GameFxStats fs = g.fx->stats();
				char line[256];
				std::snprintf(line, sizeof(line), "[game] fx loaded in %.2f s: %u blueprints preloaded, %u failures, %u decal templates", steady_s() - t0, fs.preloaded,
						fs.preload_failures, fs.decal_templates);
				note(line);
			}
		}
		{
			const double t0 = steady_s();
			g.audio = std::unique_ptr<Bf3GameAudio, void (*)(Bf3GameAudio *)>(new Bf3GameAudio(), &delete_part<Bf3GameAudio>);
			if (!g.wants_case(M2aCase::Audio)) {

				audio::GameAudioLoadOptions ao;
				ao.audition_superbundles.clear();
				g.audio->set_load_options(ao);
			}
			const std::vector<std::string> names = g.fx != nullptr ? g.fx->impact_sound_names() : std::vector<std::string>();
			if (const bf3::core::Status s = g.audio->load(li, names); !s.ok()) {
				note("[game] ERROR audio load: " + s.error().message);
				g.audio.reset();
			} else {
				const GameAudioStats as = g.audio->stats();
				char line[256];
				std::snprintf(line, sizeof(line), "[game] audio loaded in %.2f s: %u programs, %u failures, %zu impact sounds", steady_s() - t0, as.programs, as.program_failures,
						names.size());
				note(line);
			}
		}
		{
			const double t0 = steady_s();

			if (g.crowd_loader.joinable()) {
				g.crowd_loader.join();
			}
			const double t_join = steady_s();
			if (g.crowd == nullptr) {
				g.crowd = std::unique_ptr<Bf3GameCrowd, void (*)(Bf3GameCrowd *)>(new Bf3GameCrowd(), &delete_part<Bf3GameCrowd>);
			}
			if (!g.crowd_body_error.empty()) {
				note("[game] ERROR crowd load: " + g.crowd_body_error);
				g.crowd.reset();
			} else if (const bf3::core::Status s = g.crowd->load(li); !s.ok()) {
				note("[game] ERROR crowd load: " + s.error().message);
				g.crowd.reset();
			} else {
				char line[192];
				std::snprintf(line, sizeof(line), "[game] crowd loaded in %.2f s after the SharedLevel (waited %.2f s for its body thread, %.2f s there)", steady_s() - t0,
						t_join - t0, g.crowd_body_seconds);
				note(line);
			}
		}
		{
			const double t0 = steady_s();
			g.deployables = std::make_unique<GameDeployables>();
			if (const bf3::core::Status s = g.deployables->load(li); !s.ok()) {
				note("[game] ERROR deployables load: " + s.error().message);
				g.deployables.reset();
			} else {
				char line[128];
				std::snprintf(line, sizeof(line), "[game] deployables loaded in %.2f s: %u gadget meshes",
						steady_s() - t0, g.deployables->stats().parts);
				note(line);
			}
		}
		if (li.shared != nullptr && li.shared->vehicles != nullptr) {
			const double t0 = steady_s();
			g.vehicles = std::make_unique<GameVehicles>();
			if (const bf3::core::Status s = g.vehicles->load(li); !s.ok()) {
				note("[game] ERROR vehicles load: " + s.error().message);
				g.vehicles.reset();
			} else {
				char line[160];
				std::snprintf(line, sizeof(line), "[game] vehicles loaded in %.2f s: %u kinds, tuning %016llx",
						steady_s() - t0, g.vehicles->stats().kinds,
						(unsigned long long)sim::vehicle_tuning_hash(li.shared->vehicles->tuning));
				note(line);
			}
		}
		if (const std::shared_ptr<GameSettings> kept = match_ != nullptr ? match_->settings() : nullptr) {
			g.settings = kept;
		} else if (!g.checks()) {
			bf3::core::Result<std::unique_ptr<GameSettings>> settings = GameSettings::load(p_db.level->db());
			if (!settings) {
				note("[game] ERROR settings: " + settings.error().message);
			} else {
				g.settings = std::move(*settings);
			}
		}
	}
	return true;
}

void Bf3LevelSession::game_server_config(host::GameServerConfig &r_game) {
	if (!game_) {
		return;
	}
	Game &g = *game_;
	r_game.respawn_ticks = uint32_t(std::clamp(std::lround(g.respawn_s * double(sim::kSimHz)), 1L, 120L * long(sim::kSimHz)));
	r_game.gunplay.player_kit = g.kit;
	r_game.gunplay.player_team = g.team;
	if (g.checks()) {
		r_game.gunplay.observer = g.recorder;
		if (g.wants_case(M2aCase::Range) || g.wants_case(M2aCase::Kits) || g.wants_case(M2aCase::Fx) ||
				g.wants_case(M2aCase::Takedown)) {
			r_game.gunplay.exact_aim = true;
			r_game.gunplay.target_bots = 1;
			r_game.gunplay.target_team = g.team == 1 ? 2 : 1;
		}
	}

	if (bots_ > 0 && r_game.bots != nullptr && r_game.rules.mode != host::MatchRulesConfig::Mode::Tdm) {
		auto fill = std::make_shared<host::BotFillConfig>(*r_game.bots);
		fill->count = 0;
		r_game.bots = fill;
		auto ff = std::make_shared<host::FirefightConfig>();
		ff->mode = g.firefight_pairs ? host::FirefightMode::Pairs : host::FirefightMode::Free;
		ff->count = bots_;
		ff->walk = !g.firefight_pairs;
		g.firefight_stats = std::make_shared<host::FirefightStats>();
		ff->stats = g.firefight_stats;
		r_game.firefight = ff;
		g.firefight_bots = bots_;
		r_game.max_slots = std::max<uint32_t>(64u, bots_ + 1u + r_game.walkers + r_game.gunplay.target_bots);
		char line[256];
		std::snprintf(line, sizeof(line), "[game] firefight bots: %u (%s), max slots %u", bots_, g.firefight_pairs ? "pairs" : "free", r_game.max_slots);
		g.part_notes.push_back(line);
	}
	tdm_server_config(r_game);
}

void Bf3LevelSession::game_client_config(host::ClientSessionConfig &r_config) const {
	if (!game_) {
		return;
	}
	const Game &g = *game_;
	r_config.gunplay = g.gunplay;
	r_config.send_kit_select = true;
	r_config.kit_select = bf3::net::KitSelect{ g.kit, g.team };
	r_config.record_predicted = g.record_predicted;
}

void Bf3LevelSession::game_presented(double p_delta, uint64_t p_now_ns) {
	(void)p_delta;
	if (!game_ || client_ == nullptr) {
		return;
	}
	Game &g = *game_;
	if (g.audio != nullptr) {
		g.audio->set_state_follower(loading_music_.mixer());
	}

	g.events.clear();
	{
		std::array<host::PresentEvent, 256> chunk{};
		size_t n = 0;
		while ((n = client_->events().drain(chunk)) > 0) {
			g.events.insert(g.events.end(), chunk.begin(), chunk.begin() + n);
			if (n < chunk.size()) {
				break;
			}
		}
	}
	g.events.insert(g.events.end(), g.scripted_events.begin(), g.scripted_events.end());
	g.scripted_events.clear();
	g.events_drained += g.events.size();
	if (g.record_predicted) {
		client_->take_predicted(g.predicted_shots, g.predicted_timed);
		if (g.predicted_shots.size() > kMaxPredictedKept || g.predicted_timed.size() > kMaxPredictedKept) {
			g.predicted_shots.clear();
			g.predicted_timed.clear();
		}
	} else if (g.checks()) {
		std::vector<host::PredictedShot> s;
		std::vector<host::PredictedTimed> t;
		client_->take_predicted(s, t);
	}
	if (g.recorder != nullptr) {
		g.recorder->take(g.server_shots, g.server_timed, g.server_damage);
		g.recorder->take_detonations(g.server_detonations);
		if (g.server_detonations.size() > kMaxPredictedKept) {
			g.server_detonations.clear();
		}
		if (!g.record_predicted) {
			g.server_shots.clear();
			g.server_timed.clear();
			if (g.server_damage.size() > kMaxPredictedKept) {
				g.server_damage.clear();
			}
		}
	}

	const host::PresentationFrame &f = *frame_;
	g.spawned = f.valid && f.stats.spawned;
	g.own_slot = g.spawned ? f.stats.slot : uint8_t(0xFF);
	g.own_team = f.own_team == 1 || f.own_team == 2 ? f.own_team : g.team;
	const bool state_dead = g.spawned && (f.own_curr.mode == sim::MoveMode::Dead || (f.own_curr.flags & sim::soldier_flags::kAlive) == 0);
	g.alive = host::present_own_alive(f);
	if (g.recorder != nullptr && g.spawned) {
		g.recorder->watch_slot(int(f.stats.slot));
	}
	g.weapon = host::PresentedWeapon();
	const std::shared_ptr<const host::SharedLevel> level = shared_level();
	if (g.alive && f.own_weapons_valid && g.gunplay != nullptr && g.gunplay->table != nullptr && level != nullptr) {
		sw::SwayContext sway = sw::weapon_sway_context(level->motor, f.own_curr, f.own_command);
		sway.suppression = f.own_suppression;
		sway.supported = f.own_supported;
		g.weapon = host::present_weapon(f.own_weapons_prev, f.own_weapons_curr, f.tick,
				host::present_own_fraction(f, p_now_ns), *g.gunplay->table, sway, f.own_variants);
	}
	if (level != nullptr && level->gunplay != nullptr) {
		std::vector<bf3::render::TreeInfluence> blasts;
		tree_detonation_sources(g.events, level->gunplay->defs,
				level->vehicles != nullptr ? std::span<const bf3::core::gameplay::WeaponDef>(level->vehicles->weapons)
										   : std::span<const bf3::core::gameplay::WeaponDef>(),
				blasts);
		trees_.add_one_frame_sources(blasts);
		trees_.bend(g.events, level->gunplay->defs,
				level->vehicles != nullptr ? std::span<const bf3::core::gameplay::WeaponDef>(level->vehicles->weapons)
										   : std::span<const bf3::core::gameplay::WeaponDef>());
	}

	for (const host::PresentEvent &e : g.events) {
		switch (e.kind) {
			case host::PresentKind::Spawn:
				g.slot_team[e.slot] = uint8_t(e.extra == 1 || e.extra == 2 ? e.extra : 0);
				break;
			case host::PresentKind::OwnShot:
				++g.own_shots_seen;
				break;
			case host::PresentKind::RemoteShot:
				++g.remote_shots_seen;
				break;
			case host::PresentKind::Hit:
				++g.hits_seen;
				break;
			case host::PresentKind::Death: {
				++g.deaths_seen;
				const bool own_victim = (e.flags & host::present_flags::kOwnVictim) != 0;
				const bool own_shooter = (e.flags & host::present_flags::kOwnShooter) != 0;
				const bool suicide = e.slot == e.aux;
				if (own_victim) {
					++g.deaths;
					if (!g.dead || g.death_ns == 0) {
						g.death_ns = p_now_ns;
					}
					g.dead = true;
					g.killed_by = e.slot;
					g.killed_by_self = suicide;
					g.deaths_by_enemy += suicide || e.slot == bf3::net::kNoKiller ? 0u : 1u;
				}
				if (own_shooter && !own_victim) {
					++g.kills;
				}
				if (!suicide) {
					const uint8_t killer_team = own_shooter ? g.own_team : g.slot_team[e.slot];
					++g.team_kills[killer_team <= 2 ? killer_team : 0];
				}
				break;
			}
			default:
				break;
		}
	}
	if (state_dead && !g.dead) {
		g.dead = true;
		g.killed_by = 0xFF;
		g.killed_by_self = false;
		g.death_ns = p_now_ns;
	}
	if (g.alive && f.own_curr.life != g.own_life) {
		if (g.own_life != 0) {
			++g.respawns;
		}
		g.own_life = f.own_curr.life;
		g.dead = false;
		g.death_ns = 0;
		g.killed_by = 0xFF;
	}

	uint16_t selectable = 0;
	if (f.own_weapons_valid) {
		for (size_t s = 0; s < sw::kMaxWeaponSlots; ++s) {
			if (g.slot_selectable(f.own_weapons_curr.slots[s])) {
				selectable = uint16_t(selectable | (1u << s));
			}
		}
	}
	mapper_.set_weapon_slots(g.weapon.valid ? g.weapon.active_slot : uint8_t(0),
			g.weapon.valid ? g.weapon.pending_slot : uint8_t(0xFF), selectable);
	mapper_.set_active_weapon(
			g.weapon.valid ? g.weapon.phase : sw::WeaponPhase::None, g.weapon.magazine, g.weapon.reserve);
	mapper_.set_weapons_allowed(done_ && g.alive && g.weapon.valid && !mapper_.seated());
	tdm_presented(p_now_ns);

	if (const uint32_t k = mapper_.take_kit_presses(); k > 0) {
		g.next_kit = uint8_t((g.next_kit + k) % host::kKitCount);
		g.kit_pending = true;
	}
	if (const uint32_t t = mapper_.take_team_presses(); t > 0) {
		if (t % 2 == 1) {
			g.next_team = g.next_team == 1 ? 2 : 1;
		}
		g.kit_pending = true;
	}
	if (g.kit_pending && g.spawned) {
		client_->send_kit_select(bf3::net::KitSelect{ g.next_kit, g.next_team });
		g.kit_pending = false;
		++g.kit_selects_sent;
		UtilityFunctions::print(to_godot(std::string("[game] next spawn: ") + host::kit_role_name(host::KitRole(g.next_kit)) + " " + team_name(g.next_team)));
	}
}

void GameState::want_catalog_weapons(std::span<const uint16_t> p_defs) {
	const uint8_t team = own_team;
	if (team != 1 && team != 2) {
		return;
	}
	for (const uint16_t def : p_defs) {
		if (def == sw::kNoWeapon) {
			continue;
		}
		if (crowd != nullptr && crowd->built()) {
			crowd->want_weapon(team, def);
		}
		if (catalog == nullptr || item_of(team, def) >= 0) {
			continue;
		}
		const auto it = vm_catalog[size_t(team - 1)].find(def);
		if (it != vm_catalog[size_t(team - 1)].end()) {
			catalog->request_viewmodel(team, def, it->second);
		}
	}
}

namespace {

void build_game_ui(
		Node *p_parent, GameState &r_game, bool p_windowed, const std::string &p_level, const std::string &p_mode) {
	r_game.layer = memnew(CanvasLayer);
	r_game.layer->set_name("GameUi");
	p_parent->add_child(r_game.layer);
	if (p_windowed) {
		Bf3UiPages *pages = memnew(Bf3UiPages);
		pages->set_name("UiPages");
		r_game.layer->add_child(pages);
		r_game.native_hud = memnew(Bf3NativeHud);
		r_game.native_hud->set_name("NativeHud");
		r_game.native_hud->set_level(p_level);
		r_game.native_hud->set_mode(p_mode);
		r_game.layer->add_child(r_game.native_hud);
		r_game.hud_items = memnew(Bf3HudItems);
		r_game.hud_items->set_name("HudItems");
		r_game.layer->add_child(r_game.hud_items);
		Node2D *frame = memnew(Node2D);
		frame->set_name("UiFrame");
		r_game.layer->add_child(frame);
		pages->attach_present(frame);
	}
	// STAND-IN: Godot labels for the score, the next spawn and the death screen, and grey, blue and red tints for the
	// capsule soldiers. Settle: the native SWF screens and the crowd's soldier meshes.
	r_game.score_label = make_label(16, HORIZONTAL_ALIGNMENT_RIGHT);
	r_game.score_label->set_name("Score");
	r_game.layer->add_child(r_game.score_label);
	r_game.kit_label = make_label(14, HORIZONTAL_ALIGNMENT_RIGHT);
	r_game.kit_label->set_name("NextSpawn");
	r_game.layer->add_child(r_game.kit_label);
	r_game.death_label = make_label(30, HORIZONTAL_ALIGNMENT_CENTER);
	r_game.death_label->set_name("DeathScreen");
	r_game.death_label->set_vertical_alignment(VERTICAL_ALIGNMENT_CENTER);
	r_game.death_label->set_visible(false);
	r_game.layer->add_child(r_game.death_label);
	r_game.tints[0] = tint_material(Color(0.62f, 0.62f, 0.62f));
	r_game.tints[1] = tint_material(Color(0.25f, 0.55f, 1.0f));
	r_game.tints[2] = tint_material(Color(1.0f, 0.28f, 0.2f));
	r_game.built = true;
}

void map_viewmodel_items(GameState &r_game) {
	if (r_game.gunplay == nullptr) {
		return;
	}
	for (uint8_t team = 1; team <= 2; ++team) {
		const render::ViewmodelSet *set = r_game.vm_sets[size_t(team - 1)].get();
		if (set == nullptr) {
			continue;
		}
		std::unordered_map<uint16_t, int> &map = r_game.def_items[size_t(team - 1)];
		for (uint8_t kit = 0; kit < host::kKitCount; ++kit) {
			const host::KitLoadout &l = r_game.gunplay->kits.loadout(team, kit);
			for (size_t s = 0; s < sw::kMaxWeaponSlots; ++s) {
				if (l.defs[s] == sw::kNoWeapon || l.unlocks[s].empty()) {
					continue;
				}
				const std::string want = to_lower_ascii(l.unlocks[s]);
				for (size_t i = 0; i < set->items.size(); ++i) {
					if (to_lower_ascii(set->items[i].unlock) == want) {
						map[l.defs[s]] = int(i);
						break;
					}
				}
			}
		}
	}
}

void start_viewmodel_catalog(GameState &r_game, const host::GunplayLevel *p_gunplay) {
	if (r_game.vm_sources == nullptr || p_gunplay == nullptr) {
		return;
	}
	r_game.loadouts = &p_gunplay->loadouts;
	for (uint8_t team = 1; team <= 2; ++team) {
		for (const host::LoadoutWeapon &w : host::loadout_weapons(p_gunplay->loadouts, team)) {
			r_game.vm_catalog[size_t(team - 1)].emplace(w.def, w.unlock);
		}
	}
	r_game.catalog = std::make_unique<CatalogWeapons>(std::move(r_game.vm_sources), r_game.catalog_cache);
}

void step_viewmodel_catalog(GameState &r_game, const host::PresentationFrame &p_frame) {
	if (r_game.catalog == nullptr) {
		return;
	}
	for (CatalogVaults &v : r_game.catalog->take_vaults()) {
		render::ViewmodelSet &set = *r_game.vm_sets[size_t(v.team - 1)];
		size_t loaded = 0;
		for (size_t i = 0; i < v.clips.size() && i < set.items.size(); ++i) {
			loaded += v.clips[i] != nullptr ? 1u : 0u;
			set.items[i].vault = std::move(v.clips[i]);
		}
		if (Bf3Viewmodel *vm = r_game.vm[size_t(v.team - 1)]) {
			vm->refresh_vault();
		}
		char line[160];
		std::snprintf(line, sizeof(line),
				"[game] viewmodel vault clips (team %u): %zu of %zu items in %.2f s on the catalog queue",
				unsigned(v.team), loaded, set.items.size(), v.seconds);
		UtilityFunctions::print(line);
	}
	for (CatalogViewmodel &c : r_game.catalog->take_viewmodels()) {
		Bf3Viewmodel *vm = r_game.vm[size_t(c.team - 1)];
		const int index = c.set != nullptr && vm != nullptr ? vm->add_items(*c.set) : -1;
		if (index < 0) {
			UtilityFunctions::print(to_godot("[game] ERROR catalog viewmodel " + c.unlock + ": " +
					(c.error.empty() ? std::string("the set does not fit the team's viewmodel") : c.error)));
			continue;
		}
		const bool picked = c.picks != CatalogPicks{};
		if (picked) {
			r_game.gear_items[size_t(c.team - 1)][{ c.def, c.picks }] = index;
		} else {
			r_game.def_items[size_t(c.team - 1)][c.def] = index;
		}
		char line[256];
		std::snprintf(line, sizeof(line), "[game] catalog viewmodel %s (team %u, def %u%s): item %d in %.2f s",
				c.unlock.c_str(), unsigned(c.team), unsigned(c.def), picked ? ", picked accessories" : "", index,
				c.seconds);
		UtilityFunctions::print(line);
		r_game.vm_catalog_sets.push_back(std::move(c.set));
	}
	std::array<uint16_t, sw::kMaxWeaponSlots + 1> defs;
	defs.fill(sw::kNoWeapon);
	if (p_frame.own_weapons_valid) {
		for (size_t s = 0; s < p_frame.own_weapons_curr.slots.size() && s < sw::kMaxWeaponSlots; ++s) {
			defs[s] = p_frame.own_weapons_curr.slots[s].def;
		}
	}
	if (r_game.weapon.valid) {
		defs[sw::kMaxWeaponSlots] = r_game.weapon.def;
	}
	r_game.want_catalog_weapons(defs);
	if (r_game.own_slot < p_frame.gear.size() &&
			(p_frame.gear[r_game.own_slot] != r_game.own_gear || r_game.own_team != r_game.own_gear_team)) {
		r_game.want_own_gear(p_frame.gear[r_game.own_slot]);
		if (r_game.crowd != nullptr && r_game.crowd->built()) {
			r_game.crowd->want_gear(r_game.own_team, r_game.own_gear);
		}
	}
}

void step_game_parts(Node3D &r_parent, GameState &r_game, const host::PresentationFrame &p_frame, uint64_t p_now_ns, double p_delta, Camera3D *p_camera,
		Bf3Viewmodel *p_own_vm, bool p_free_camera, const std::array<host::PresentedOtherWeapon, bf3::net::kMaxSlots> &p_others, size_t p_other_count,
		DynamicProbes *p_probes) {
	r_game.ms_crowd = r_game.ms_fx = r_game.ms_audio = 0;
	if (r_game.fx != nullptr) {
		r_game.fx->set_probes(p_probes);
	}
	std::string error;
	if (r_game.fx != nullptr && r_game.fx->loaded() && !r_game.fx->built()) {
		if (!r_game.fx->build(&r_parent, &error)) {
			UtilityFunctions::print(to_godot("[game] ERROR fx build: " + error));
			r_game.fx.reset();
		} else {
			const GameFxStats fs = r_game.fx->stats();
			UtilityFunctions::print(to_godot("[game] fx built: atlas " + std::to_string(fs.atlas_entries) + " entries, " + std::to_string(fs.atlas_fallbacks) +
					" fallbacks, " + std::to_string(fs.decal_textures) + " decal textures"));
			for (const std::string &n : r_game.fx->notes()) {
				UtilityFunctions::print(to_godot("[game] fx: " + n));
			}
		}
	}
	if (r_game.audio != nullptr && r_game.audio->loaded() && !r_game.audio->built()) {
		if (!r_game.audio->build(&r_parent, &error)) {
			UtilityFunctions::print(to_godot("[game] ERROR audio build: " + error));
			r_game.audio.reset();
		} else {
			for (const std::string &n : r_game.audio->load_report()) {
				UtilityFunctions::print(to_godot("[game] audio: " + n));
			}
		}
	}
	if (r_game.crowd != nullptr && r_game.crowd->loaded() && !r_game.crowd->built()) {
		if (!r_game.crowd->build(&r_parent, &error)) {
			UtilityFunctions::print(to_godot("[game] ERROR crowd build: " + error));
			r_game.crowd.reset();
		} else {
			UtilityFunctions::print(to_godot("[game] crowd built: " + std::to_string(r_game.crowd->stats().lanes) + " pose lanes"));
			r_game.crowd->enable_catalog(r_game.catalog_cache);
		}
	}
	r_game.crowd_built = r_game.crowd != nullptr && r_game.crowd->built();
	if (r_game.deployables != nullptr && r_game.deployables->loaded() && !r_game.deployables->built() &&
			!r_game.deployables->build(&r_parent, &error)) {
		UtilityFunctions::print(to_godot("[game] ERROR deployables build: " + error));
		r_game.deployables.reset();
	}
	if (r_game.deployables != nullptr && r_game.deployables->built()) {
		r_game.deployables->step(p_frame);
	}
	GameFrame mf;
	mf.frame = &p_frame;
	mf.clock = host::present_clock(p_frame, p_now_ns);
	mf.now_ns = p_now_ns;
	mf.dt = p_delta;
	mf.events = r_game.events;
	mf.world = r_game.world.get();
	std::array<host::PresentedSoldier, bf3::net::kMaxSlots> soldiers{};
	const size_t n = p_frame.valid ? host::present_others(p_frame, p_now_ns, soldiers) : 0;
	std::array<host::PresentedOtherWeapon, bf3::net::kMaxSlots> weapons{};
	size_t walking = 0;
	const std::span<const host::PresentedVehicle> vehicles(p_frame.vehicles.data(), p_frame.vehicle_count);
	std::array<SeatedOther, bf3::net::kMaxSlots> seated{};
	size_t seated_count = 0;
	const std::span<const SeatedSoldierRoot> seat_roots =
			r_game.vehicles != nullptr ? r_game.vehicles->seated_roots() : std::span<const SeatedSoldierRoot>{};
	for (size_t i = 0; i < n; ++i) {
		// WHY: a seated soldier is drawn apart from the walking others, so no footstep, foley or muzzle reads him.
		if (host::vehicle_seat_of(vehicles, soldiers[i].slot)) {
			for (const SeatedSoldierRoot &r : seat_roots) {
				if (r.slot != soldiers[i].slot || seated_count >= seated.size()) {
					continue;
				}
				SeatedOther &o = seated[seated_count++];
				o.soldier = soldiers[i];
				o.weapon = i < p_other_count ? p_others[i] : host::PresentedOtherWeapon{};
				o.position = { r.root.origin.x, r.root.origin.y, r.root.origin.z };
				const Quaternion q = r.root.basis.get_rotation_quaternion();
				o.rotation = { q.x, q.y, q.z, q.w };
			}
			continue;
		}
		if (i < p_other_count) {
			weapons[walking] = p_others[i];
		}
		soldiers[walking++] = soldiers[i];
	}
	mf.others = std::span<const host::PresentedSoldier>(soldiers.data(), walking);
	mf.other_weapons = std::span<const host::PresentedOtherWeapon>(weapons.data(), std::min(walking, p_other_count));
	mf.seated = std::span<const SeatedOther>(seated.data(), seated_count);
	mf.free_camera = p_free_camera;
	mf.own_alive = r_game.alive;
	mf.own_health = p_frame.own_curr.health;
	mf.own_suppression_level = p_frame.own_suppression_level;
	mf.own_in_vehicle = p_frame.valid && p_frame.stats.spawned &&
			host::vehicle_seat_of(
					std::span<const host::PresentedVehicle>(p_frame.vehicles.data(),
							std::min<size_t>(p_frame.vehicle_count, p_frame.vehicles.size())),
					p_frame.stats.slot)
					.has_value();
	mf.own_slot = r_game.own_slot;
	mf.own_team = r_game.own_team;
	mf.own_vehicle_camera = r_game.vehicle_view_camera;
	mf.own_vehicle_alternate_view = r_game.vehicle_alternate_view;
	if (p_own_vm != nullptr && p_own_vm->is_visible() && r_game.alive && !p_free_camera) {
		const bf3::anim::ViewmodelOutput &vo = p_own_vm->output();
		mf.own_step_tags = std::span<const int32_t>(
				vo.event_tags.data(), std::min<size_t>(vo.event_tag_count, vo.event_tags.size()));
		mf.own_steps_animated = vo.loco_tagged;
	}
	{
		std::array<host::PresentedSoldier, bf3::net::kMaxSlots + 1> everyone{};
		r_game.hit_reactions.begin_frame();
		r_game.hit_reactions.on_events(
				mf.events, std::span<const host::PresentedSoldier>(everyone.data(), soldiers_with_own(mf, everyone)));
	}
	mf.own_breath_started = r_game.breath_started;
	mf.own_breath_stopped = r_game.breath_stopped;
	r_game.breath_started = false;
	r_game.breath_stopped = false;

	Camera3D *active = p_camera;
	if (Viewport *vp = r_parent.get_viewport()) {
		active = vp->get_camera_3d() != nullptr ? vp->get_camera_3d() : p_camera;
	}
	if (r_game.listener_override) {
		mf.camera = fx_frame_of(r_game.listener_position, r_game.listener_forward, Vector3(0, 1, 0));
		mf.free_camera = true;
		r_game.camera_valid = false;
	} else if (active != nullptr) {
		const Transform3D t = active->get_global_transform();
		mf.camera = fx_frame_of(t.origin, -t.basis.get_column(2), t.basis.get_column(1));
		const double dt = std::clamp(p_delta, 1e-4, 0.25);
		if (r_game.camera_valid) {
			const Vector3 v = (t.origin - r_game.camera_prev) / float(dt);
			mf.camera_velocity = v.length() < 200.0f ? to_fx(v) : fx::Vec3{};
		}
		r_game.camera_prev = t.origin;
		r_game.camera_valid = true;
	}

	using bf3::core::ms_since;
	auto t0 = std::chrono::steady_clock::now();
	if (r_game.crowd_built) {
		r_game.crowd->step(mf);
		mf.other_plants = r_game.crowd->foot_plants();
	}
	r_game.ms_crowd = ms_since(t0);
	std::vector<fx::MuzzleSample> muzzles;
	if (p_own_vm != nullptr && p_own_vm->is_visible() && r_game.alive && !p_free_camera && r_game.weapon.valid) {
		const fx::Vec3 vel{ p_frame.own_curr.velocity[0], p_frame.own_curr.velocity[1], p_frame.own_curr.velocity[2] };
		fx::MuzzleSample s;
		if (r_game.fx != nullptr) {
			s = r_game.fx->own_muzzle(*p_own_vm, r_game.weapon.def, r_game.own_slot, vel);
		}
		if (s.valid) {
			++r_game.own_muzzles_fx;
		} else {
			// STAND-IN: without a first-person fire effect entry, the viewmodel's own muzzle transform.
			// Settle: a first-person fire effect offset for every weapon.
			s = muzzle_sample(viewmodel_muzzle_transform(*p_own_vm), r_game.own_slot, vel);
			r_game.own_muzzles_standin += s.valid ? 1 : 0;
		}
		if (s.valid) {
			muzzles.push_back(s);
		}
	}
	if (r_game.crowd_built) {
		const std::span<const fx::MuzzleSample> crowd = r_game.crowd->muzzles();
		muzzles.insert(muzzles.end(), crowd.begin(), crowd.end());
	}
	mf.muzzles = muzzles;

	t0 = std::chrono::steady_clock::now();
	std::span<const fx::ImpactSoundCue> cues;
	std::vector<audio::EffectSoundRequest> effect_sounds;
	if (r_game.fx != nullptr && r_game.fx->built()) {
		if (p_own_vm != nullptr) {
			const float fov = p_own_vm->applied_weapon_fov();
			if (fov > 0.0f && fov != r_game.fp_fov_applied) {
				r_game.fx->set_first_person_projection(fov, 1.0f);
				r_game.fp_fov_applied = fov;
			}
		}
		if (!r_game.fx_off) {
			r_game.fx->step(mf);
			cues = r_game.fx->sound_cues();
			for (const fx::EffectSoundCue &c : r_game.fx->effect_sound_cues()) {
				audio::EffectSoundRequest r;
				r.patch = c.patch;
				r.effect = c.effect;
				r.component = c.component;
				r.position = audio::Vec3{ c.position.x, c.position.y, c.position.z };
				r.start = c.start;
				effect_sounds.push_back(r);
			}
		} else if (Bf3FxRenderer *renderer = Object::cast_to<Bf3FxRenderer>(r_parent.get_node_or_null(NodePath("GameFx")))) {
			renderer->hide_all();
		}
	}
	r_game.ms_fx = ms_since(t0);
	t0 = std::chrono::steady_clock::now();
	host::UiFlowSession *areas_flow =
			r_game.tdm != nullptr && r_game.tdm->native_flow != nullptr ? r_game.tdm->native_flow->session() : nullptr;
	if (areas_flow != nullptr) {
		areas_flow->set_listener(mf.camera.trans);
	}
	if (r_game.audio != nullptr && r_game.audio->built()) {
		r_game.audio->set_sound_areas(areas_flow != nullptr ? areas_flow->sound_areas() : nullptr);
		r_game.audio->set_ir_reverbs(areas_flow != nullptr ? areas_flow->ir_reverbs() : nullptr);
		r_game.audio->set_sound_states(areas_flow != nullptr ? &areas_flow->sound_state_feed() : nullptr);
		if (areas_flow != nullptr) {
			areas_flow->set_sound_audio(&r_game.audio->logic_sound());
			areas_flow->set_voice_playback(&r_game.audio->logic_sound());
		}
		r_game.audio->step(mf, cues, effect_sounds);
	}
	r_game.ms_audio = ms_since(t0);
}

}

void Bf3LevelSession::toggle_net_overlay() {
	if (game_) {
		game_->net_overlay.toggle();
	}
}

void Bf3LevelSession::ai_debug_key(const InputEvent *p_event) {
	const InputEventKey *key = Object::cast_to<InputEventKey>(p_event);
	if (game_ && key != nullptr) {
		game_->ai_debug.handle_key(*key, get_viewport()->get_camera_3d());
	}
}

std::string Bf3LevelSession::ai_debug_log_path() const {
	if (has_user_arg("ai-debug-log")) {
		return to_std(ProjectSettings::get_singleton()->globalize_path(to_godot(user_arg_value("ai-debug-log"))));
	}
	const std::string stamp = to_std(Time::get_singleton()->get_datetime_string_from_system().replace(":", "-"));
	return to_std(ProjectSettings::get_singleton()->globalize_path("user://ai_debug")) + "/ai-debug-" + stamp + ".log";
}

void step_own_scope_sway(GameState &r_game, const host::PresentationFrame &p_frame, InputMapper &r_mapper, bool p_armed,
		double p_delta) {
	const uint16_t def = r_game.weapon.def;
	const uint8_t slot = r_game.weapon.active_slot;
	const uint8_t variant = slot < p_frame.own_variants.size() ? p_frame.own_variants[slot] : 0;
	const sw::WeaponTable *table = r_game.gunplay != nullptr ? r_game.gunplay->table.get() : nullptr;
	const sw::WeaponSimDef *d = p_armed && table != nullptr && def != sw::kNoWeapon && def < table->defs.size()
			? &table->def(def, variant)
			: nullptr;
	if (d == nullptr) {
		r_game.breath = {};
	}
	const float dt = float(std::clamp(p_delta, 0.0, 0.25));
	const bool aimed = d != nullptr && r_game.weapon.zoomed;
	sw::BreathInput breath;
	breath.button = r_mapper.held(InputAction::BreathControl);
	breath.hold_mode = r_mapper.hold_for_breath;
	breath.aimed = aimed;
	breath.allowed = d != nullptr && d->breath_control;
	breath.speed = bf3::core::vec::length(p_frame.own_curr.velocity);
	breath.dt = dt;
	const sw::BreathEvents edges = sw::step_breath(r_game.breath, r_game.breath_params, breath);
	r_game.breath_started = r_game.breath_started || edges.started;
	r_game.breath_stopped = r_game.breath_stopped || edges.stopped;
	r_game.breath_holds += edges.started ? 1u : 0u;
	sw::ScopeSwayInput sway;
	sway.dt = dt;
	sway.steadiness = d != nullptr ? d->aim_steadiness[std::min<size_t>(size_t(p_frame.own_curr.pose), 2)] : 1.0f;
	sway.supported = p_frame.own_supported;
	sway.breath = sw::breath_factor(r_game.breath, r_game.breath_params);
	sway.suppression = p_frame.own_suppression;
	sway.level = aimed && d->has_scope_sway ? &d->scope_sway : nullptr;
	const sw::ScopeSwayDelta delta = sw::step_scope_sway(r_game.scope_sway, sway);
	// INFERRED: R-C4's offsets add to the view with the view's own signs (yaw to the left, pitch up). Settle: retail
	// footage of a scope's first sway frames.
	r_mapper.add_view(delta.yaw, delta.pitch);
}

float Bf3LevelSession::active_camera_shadow_scale() const {
	return game_ != nullptr ? game_->shadow_view_distance_scale : 1.0f;
}

bool Bf3LevelSession::game_frame(double p_delta, uint64_t p_now_ns) {
	if (!game_) {
		return false;
	}
	Game &g = *game_;
	++g.frames;
	const auto frame_t0 = std::chrono::steady_clock::now();
	using bf3::core::ms_since;
	const host::PresentationFrame &f = *frame_;
	if (!g.built) {
		for (const std::string &n : g.part_notes) {
			UtilityFunctions::print(to_godot(n));
		}
		g.part_notes.clear();
		build_game_ui(this, g, !headless_, level_, mode_);
		if (!g.hud_static_error.empty()) {
			UtilityFunctions::print(to_godot("[game] HUD feed without weapon rows: " + g.hud_static_error));
		}
		if (g.settings != nullptr) {
			g.settings->read_display();
			g.settings_path = settings_file_of_args();
			const std::string &path = g.settings_path;
			if (match_ == nullptr || match_->settings() != g.settings) {
				const bf3::core::Result<bool> read = g.settings->read_file(path);
				if (!read) {
					UtilityFunctions::print(to_godot("[game] ERROR settings: " + read.error().message));
				} else if (*read) {
					UtilityFunctions::print(to_godot("[game] settings: " + path + " loaded"));
				} else {
					UtilityFunctions::print(to_godot("[game] settings: no " + path + ", the install's defaults"));
				}
			}
			if (match_ != nullptr) {
				match_->keep_settings(g.settings);
			}
			g.settings->begin_level();
		}
	}
	if (g.settings != nullptr) {
		const bf3::core::Status s =
				g.settings->frame(mapper_, g.audio != nullptr ? g.audio->mixer() : nullptr, g.settings_path);
		if (!s) {
			UtilityFunctions::print(to_godot("[game] ERROR settings: " + s.error().message));
		}
		if (g.settings->missed_inputs() != 0 && !g.settings_missed_printed) {
			g.settings_missed_printed = true;
			UtilityFunctions::print(to_godot("[game] settings: " + std::to_string(g.settings->missed_inputs()) +
					" key binding inputs have no Godot key"));
		}
	}
	if (!g.net_overlay.attached()) {
		g.net_overlay.attach(this, has_user_arg("net-overlay"));
	}
	g.net_overlay.update(double(p_now_ns) * 1e-9, f.net, [&g]() {
		return g.audio != nullptr ? std::optional<bf3::audio::SoundFateTotals>(g.audio->sound_fates()) : std::nullopt;
	});
	if (ai_debug_ && !g.ai_debug.attached()) {
		const std::shared_ptr<const host::BotLevel> bots = bot_level_;
		g.ai_debug.attach(
				this, get_world_3d()->get_scenario(), ai_debug_channel_, ai_debug_log_path(), [bots](uint8_t p_hull) {
					return bots != nullptr && p_hull < bots->vehicle_navs.size()
							? bots->vehicle_navs[p_hull]
							: std::shared_ptr<const sim::NavWorld>();
				});
		g.ai_debug.set_shown(true);
	}
	g.ai_debug.update(get_viewport()->get_camera_3d());
#if OPENBF3_BUILD_CHECKS
	if (g.net_overlay_check != nullptr && !g.finished) {
		NetOverlayCheckIo io;
		io.alive = g.alive;
		io.deploy = [this] {
			scripted_ui_key(KEY_ENTER, true);
			scripted_ui_key(KEY_ENTER, false);
		};
		io.toggle_key = [this] {
			Ref<InputEventKey> e;
			e.instantiate();
			e->set_keycode(KEY_F9);
			e->set_physical_keycode(KEY_F9);
			e->set_pressed(true);
			_unhandled_input(e);
		};
		io.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		const std::optional<bf3::audio::SoundFateTotals> sounds =
				g.audio != nullptr ? std::optional<bf3::audio::SoundFateTotals>(g.audio->sound_fates()) : std::nullopt;
		if (g.net_overlay_check->step(double(p_now_ns) * 1e-9, g.net_overlay, f.net, sounds, io)) {
			g.finished = true;
			UtilityFunctions::print(to_godot(g.net_overlay_check->report()));
			finish(g.net_overlay_check->exit_code());
			return true;
		}
	}
#endif
	g.base_sensitivity = mapper_.base_sensitivity;
	if (!g.catalog_cache) {
		const std::filesystem::path cache_root = no_cache_ ? std::filesystem::path() : cache_root_;
		const bf3::core::PathGuard guard = guard_;
		g.catalog_cache = [cache_root, guard]() {
			return cache_root.empty() ? std::shared_ptr<bf3::core::Cache>() : acquire_cache(cache_root, guard).cache;
		};
	}

	if (!g.vm_built && g.vm_done.load(std::memory_order_acquire)) {
		g.vm_built = true;
		if (g.vm_loader.joinable()) {
			g.vm_loader.join();
		}
		if (!g.vm_error.empty()) {
			UtilityFunctions::print(to_godot("[game] no viewmodel: " + g.vm_error));
		} else {
			map_viewmodel_items(g);
			const std::shared_ptr<const host::SharedLevel> shared = shared_level();
			start_viewmodel_catalog(g, shared != nullptr ? shared->gunplay.get() : nullptr);
			const bf3::core::gameplay::SoldierCameraDef *fps =
					shared != nullptr && shared->cameras != nullptr ? shared->cameras->first_person() : nullptr;
			g.shake_factor = fps != nullptr ? fps->shake_factor : 0.0f;
			for (size_t t = 0; t < 2; ++t) {
				Bf3Viewmodel *vm = memnew(Bf3Viewmodel);
				vm->set_name(t == 0 ? "ViewmodelUS" : "ViewmodelRU");
				add_child(vm);
				if (!vm->build(*g.vm_sets[t], g.vm_tuning)) {
					UtilityFunctions::print(to_godot(std::string("[game] viewmodel ") + (t == 0 ? "US" : "RU") + ": the set has no items or no CameraJoint"));
					vm->queue_free();
					continue;
				}
				vm->set_visible(false);
				g.vm[t] = vm;
			}
			for (const std::unique_ptr<render::ViewmodelSet> &set : g.vm_sets) {
				render::release_texture_data(set->textures);
			}
			for (uint8_t team = 1; team <= 2 && g.catalog != nullptr; ++team) {
				g.catalog->request_vaults(team, *g.vm_sets[size_t(team - 1)]);
			}
			char line[256];
			std::snprintf(line, sizeof(line), "[game] viewmodel sets in %.2f s: US %zu items, RU %zu items; %zu + %zu defs mapped to items (tuning %s)", g.vm_seconds,
					g.vm_sets[0]->items.size(), g.vm_sets[1]->items.size(), g.def_items[0].size(), g.def_items[1].size(), g.vm_tuning_source.c_str());
			UtilityFunctions::print(line);
		}
	}

	if (g.frames == 1 || g.frames == 60) {
		RenderingServer *rs_info = RenderingServer::get_singleton();
		if (rs_info != nullptr) {
			const double to_mib = 1.0 / (1024.0 * 1024.0);
			char line[256];
			std::snprintf(line, sizeof(line), "[game] video memory at frame %llu after Done: used %.1f MiB (textures %.1f MiB, buffers %.1f MiB)",
					static_cast<unsigned long long>(g.frames), double(rs_info->get_rendering_info(RenderingServer::RENDERING_INFO_VIDEO_MEM_USED)) * to_mib,
					double(rs_info->get_rendering_info(RenderingServer::RENDERING_INFO_TEXTURE_MEM_USED)) * to_mib,
					double(rs_info->get_rendering_info(RenderingServer::RENDERING_INFO_BUFFER_MEM_USED)) * to_mib);
			UtilityFunctions::print(to_godot(std::string(line) + "; " + process_video_memory_text()));
		}
	}
	if (g.hud_items != nullptr && g.hud_items->is_loaded() && !g.hud_names_applied) {
		g.hud_names_applied = true;
		const size_t filled = g.hud_items->item_index() != nullptr ? host::apply_item_names(g.hud_static, *g.hud_items->item_index()) : 0;
		const size_t items = g.hud_items->item_index() != nullptr
				? host::apply_item_table(g.hud_static, *g.hud_items->item_index())
				: 0;
		UtilityFunctions::print(to_godot("[game] HUD items loaded" +
				(g.hud_items->load_error().empty() ? std::string() : " (" + g.hud_items->load_error() + ")") + ": " +
				std::to_string(g.hud_static.rows.size()) + " weapon rows, " + std::to_string(filled) +
				" names from the item index, " + std::to_string(items) + " items, " +
				std::to_string(g.hud_items->icon_count()) + " icons"));
	}
	const bool free_camera = mapper_.free_camera();

	step_viewmodel_catalog(g, f);
	if (g.vehicles != nullptr && g.vehicles->loaded() && !g.vehicles->built()) {
		std::string error;
		if (!g.vehicles->build(this, &error)) {
			UtilityFunctions::print(to_godot("[game] ERROR vehicles build: " + error));
			g.vehicles.reset();
		} else {
			const GameVehiclesStats &vs = g.vehicles->stats();
			UtilityFunctions::print(to_godot("[game] vehicles built: " + std::to_string(vs.kinds) + " kinds, " +
					std::to_string(vs.parts) + " mesh parts, " + std::to_string(vs.wheel_parts) + " of them wheels, " +
					std::to_string(vs.turret_parts) + " on turrets, " + std::to_string(vs.unheld_parts) +
					" of unheld unlocks not drawn; " + std::to_string(vs.program_materials) +
					" materials drawn through their shader's program, " + std::to_string(vs.look_materials) +
					" through the resolved look"));
		}
	}
	if (g.vehicles != nullptr && g.vehicles->built()) {
		g.vehicles->step(f, p_now_ns, g.alive ? g.own_slot : uint8_t(bf3::net::kNoVehicleOccupant),
				g.fx != nullptr && g.fx->built() ? g.fx.get() : nullptr);
		trees_.add_one_frame_sources(g.vehicles->wreck_sources());
	}
	const std::optional<OwnVehicleSeat> seat = g.vehicles != nullptr ? g.vehicles->own_seat() : std::nullopt;
	mapper_.set_seated(seat.has_value());
	g.vehicle_camera = seat ? g.vehicle_camera + mapper_.take_camera_presses() : 0u;
	Camera3D *camera = cameras_.first_person();
	Bf3Viewmodel *own_vm = g.own_viewmodel();
	if (g.shown_team != g.own_team) {
		for (size_t t = 0; t < 2; ++t) {
			if (g.vm[t] != nullptr && int(t + 1) != g.own_team) {
				g.vm[t]->select_item(-1);
				g.vm[t]->set_visible(false);
			}
		}
		g.shown_team = g.own_team;
	}
	g.cues.clear();
	const ViewAngles &view = mapper_.view();
	const float dt = float(std::clamp(p_delta, 1e-4, 0.25));
	bf3::audio::CameraShake shake;
	if (g.audio != nullptr && g.audio->built()) {
		// WHY: the shake table ages every frame, also while no soldier camera shows it, so no entry waits at full life.
		shake = g.audio->camera_shake(dt, g.shake_factor);
	}
	g.shake_presented = false;
	const float yaw_rate = g.prev_view_valid ? float((double(view.yaw) - g.prev_yaw) / double(dt)) : 0.0f;
	const float pitch_rate = g.prev_view_valid ? float((double(view.pitch) - g.prev_pitch) / double(dt)) : 0.0f;
	auto part_t0 = std::chrono::steady_clock::now();
	g.prev_yaw = view.yaw;
	g.prev_pitch = view.pitch;
	g.prev_view_valid = true;
	if (own_vm != nullptr && g.settings != nullptr) {
		own_vm->set_hip_fov(g.settings->hip_fov_deg());
	}
	float zoom_look = 1.0f;
	if (own_vm != nullptr) {
		own_vm->set_weapon_light(mapper_.weapon_light());
	}
	if (own_vm != nullptr && camera != nullptr) {
		const bool show = g.alive && g.weapon.valid && !free_camera && !seat;
		if (show) {
			const int item = g.own_item(g.weapon.def);
			if (item < 0) {
				++g.vm_unmapped;
			}
			if (item != own_vm->item()) {
				own_vm->select_item(item);
			}
			g.vm_item = item;
			viewmodel_cues_from(g.events, g.weapon.magazine, g.cues);
			for (const bf3::anim::VmCue &c : g.cues) {
				g.vm_shot_cues += c.kind == bf3::anim::VmCue::Kind::Shot ? 1 : 0;
			}
			const bool sprinting = (f.own_curr.flags & sim::soldier_flags::kSprinting) != 0;
			const float speed = std::hypot(f.own_curr.velocity[0], f.own_curr.velocity[2]);
			ViewmodelFrame vf = viewmodel_frame_from(g.weapon, cameras_.last_eye(), view.yaw, view.pitch, dt, sprinting, speed, yaw_rate, pitch_rate);
			vf.grounded = (f.own_curr.flags & sim::soldier_flags::kGrounded) != 0;
			vf.switch_back = mapper_.quick_switching_back();
			vf.supported = f.own_supported;
			if (f.own_curr.mode == sim::MoveMode::AnimationControlled) {
				vf.vault = f.own_curr.vault.kind;
				vf.vault_seconds = float(f.own_curr.vault.ticks) * sim::kTickSeconds;
			}
			vf.shake_pitch_rad = shake.pitch;
			vf.shake_yaw_rad = shake.yaw;
			vf.shake_roll_rad = shake.roll;
			own_vm->present(vf, g.cues, camera);
			g.shake_presented = true;
			g.shake_applied = shake;
			const bf3::anim::ViewmodelOutput &vo = own_vm->output();
			const bf3::anim::ViewAngles unshaken = bf3::anim::camera_view_angles(view.yaw, view.pitch,
					vf.recoil_pitch_deg, vf.recoil_yaw_deg, vo.camera_recoil_pitch_deg, vo.camera_recoil_yaw_deg);
			g.shake_seen = camera_shake_seen(camera, unshaken.yaw, unshaken.pitch);
			const bf3::render::ViewmodelItem *vm_item = own_vm->current_item();
			const bool by_flow = vm_item != nullptr && vm_item->throw_flow.valid() && vm_item->throw_flow.skip_undeploy;
			const double release_end = own_vm->output().release_end_s;
			mapper_.set_quick_release(by_flow, release_end > g.vm_release_end_seen);
			g.vm_release_end_seen = std::max(g.vm_release_end_seen, release_end);
			zoom_look = std::clamp(own_vm->look_scale(), 0.05f, 4.0f);
		}
		own_vm->set_visible(show && own_vm->item() >= 0);
	}
	const bool own_aims = g.alive && g.weapon.valid && g.weapon.def < g.def_aiming.size();
	mapper_.set_own_look(own_look_of(own_aims ? &g.def_aiming[g.weapon.def] : nullptr, f.own_curr.pose,
			(f.own_curr.flags & sim::soldier_flags::kSprinting) != 0, g.weapon.valid && g.weapon.zoomed, zoom_look));
	step_own_scope_sway(g, f, mapper_, own_aims && f.own_weapons_valid && !seat && !free_camera, p_delta);
	g.vehicle_black = 0.0f;
	g.vehicle_view_camera = bf3::core::gameplay::kNoVehicleCamera;
	g.vehicle_alternate_view = false;
	g.shadow_view_distance_scale = 1.0f;
	if (seat && camera != nullptr && !free_camera) {
		const VehicleSeatView sv = g.vehicles->seat_view(*seat, g.vehicle_camera, view.yaw, view.pitch,
				g.settings != nullptr ? g.settings->hip_fov_deg() : FpCamera::kFovDegrees,
				mapper_.held(InputMapper::WeaponAction::Ads), p_delta, g.world.get());
		mapper_.hold_view_on(seat->heading + sv.look_centre, sv.left_yaw, sv.right_yaw, sv.up_pitch, sv.down_pitch);
		camera->set_global_transform(sv.camera);
		camera->set_fov(sv.fov_deg);
		g.vehicle_black = sv.black;
		g.vehicle_view_camera = sv.camera_instance;
		g.vehicle_alternate_view = sv.zoomed;
		g.shadow_view_distance_scale =
				render::active_camera_shadow_scale(true, sv.shadow_view_distance_scale);
	} else if (!free_camera) {
		const std::shared_ptr<const host::SharedLevel> shared = shared_level();
		const bf3::core::gameplay::SoldierCameraDef *fps =
				shared != nullptr && shared->cameras != nullptr ? shared->cameras->first_person() : nullptr;
		g.shadow_view_distance_scale =
				render::active_camera_shadow_scale(fps != nullptr, fps != nullptr ? fps->shadow_view_distance_scale : 1.0f);
	}
	g.ms_vm = ms_since(part_t0);
	part_t0 = std::chrono::steady_clock::now();

	if (g.native_hud != nullptr) {
		host::HudFeedInput in;
		in.weapon = g.weapon;
		in.weapons = &f.own_weapons_curr;
		in.alive = g.alive;
		in.health = f.own_curr.health;
		in.view_yaw_rad = view.yaw;
		in.pose = f.own_curr.pose;
		in.now_s = double(p_now_ns) * 1e-9;
		in.damage_own_slot = g.own_slot;
		in.own_position = f.own_curr.position;
		std::array<host::PresentedSoldier, bf3::net::kMaxSlots> hud_others{};
		const size_t hud_other_count = f.valid ? host::present_others(f, p_now_ns, hud_others) : 0;
		in.others = std::span<const host::PresentedSoldier>(hud_others.data(), hud_other_count);
		host::fill_hud(in, g.events, g.hud_static, g.hud_state, g.hud_model);
		g.native_hud->set_model(g.hud_model);
		if (camera != nullptr) {
			g.native_hud->set_vfov_deg(camera->get_fov());
		}
		const Vector3 eye = cameras_.last_eye();
		NativeHudMinimapPose pose;
		pose.x = eye.x;
		pose.z = eye.z;
		pose.yaw = view.yaw;
		pose.valid = true;
		g.native_hud->set_minimap_pose(pose);
		if (f.valid && f.match_valid) {
			g.downed.on_phase(f.match.phase);
		}
		g.downed.on_events(g.events);
		for (size_t i = 0; i < hud_other_count; ++i) {
			g.downed.note_position(hud_others[i].slot, hud_others[i].position.x, hud_others[i].position.z);
		}
		std::vector<NativeHudDownedMate> mates;
		if (f.valid) {
			for (const uint8_t slot : g.downed.downed(f.newest_tick, f.own_team, g.own_slot,
						 std::span<const bf3::net::PlayerRow>(f.players.data(), f.player_count))) {
				float x = 0.0f;
				float z = 0.0f;
				if (g.downed.last_position(slot, x, z)) {
					mates.push_back(NativeHudDownedMate{ slot, x, z });
				}
			}
		}
		g.native_hud->set_downed_mates(std::move(mates));
		g.native_hud->set_world(this, free_camera ? nullptr : camera, !free_camera && g.alive);
		if (!g.native_hud->fixture()) {
			g.native_hud->set_visible(!free_camera && g.alive);
		}
	}
#if OPENBF3_BUILD_CHECKS
	if (g.hud_moments != nullptr && g.native_hud != nullptr && !g.finished && g.hud_moments->step(*this, *g.native_hud, p_delta)) {
		g.finished = true;
		UtilityFunctions::print(to_godot(std::string("NATIVE HUD MOMENTS: ") + (g.hud_moments->exit_code() == 0 ? "PASS" : "FAIL")));
		finish(g.hud_moments->exit_code());
		return true;
	}
	if (g.icons3d != nullptr && g.native_hud != nullptr && !g.finished) {
		Icons3dIo io;
		io.alive = g.alive;
		io.yaw = mapper_.view().yaw;
		io.view = [this](float p_yaw, float p_pitch) { mapper_.script_view(p_yaw, p_pitch); };
		io.throw_grenade = [this] { mapper_.script_press(InputMapper::WeaponAction::Grenade); };
		io.grenade_live = [this](uint8_t p_slot, uint32_t p_shot) {
			const host::PresentationFrame &pf = frame();
			for (size_t i = 0; i < std::min<size_t>(pf.grenade_count, pf.grenades.size()); ++i) {
				if (pf.grenades[i].slot == p_slot && pf.grenades[i].shot_index == p_shot) {
					return true;
				}
			}
			return false;
		};
		if (g.icons3d->step(*g.native_hud, io, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(to_godot(g.icons3d->report()));
			finish(g.icons3d->exit_code());
			return true;
		}
	}
	if (g.commo_rose != nullptr && g.native_hud != nullptr && !g.finished) {
		CommoRoseIo io;
		io.alive = g.alive;
		io.commo = g.tdm != nullptr ? &g.tdm->commo : nullptr;
		io.hold = [this](bool p_held) { mapper_.script_hold(InputMapper::TdmAction::Spot, p_held); };
		io.cursor = [this](float p_x, float p_y) { mapper_.script_rose_cursor(p_x, p_y); };
		if (g.commo_rose->step(*g.native_hud, io, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(to_godot(g.commo_rose->report()));
			finish(g.commo_rose->exit_code());
			return true;
		}
	}
	if (g.fire_guard != nullptr && !g.finished) {
		FireGuardIo io;
		io.alive = g.alive;
		io.game_input = mapper_.game_input();
		io.captured = mapper_.captured();
		io.rose_open = g.tdm != nullptr && g.tdm->commo.rose_open();
		io.spot_held = mapper_.spot_held();
		const TypedArray<InputEvent> mode_keys = InputMap::get_singleton()->action_get_events(
				InputMapper::weapon_action_name(InputMapper::WeaponAction::FireMode));
		for (int64_t i = 0; i < mode_keys.size() && io.fire_mode_key == 0; ++i) {
			const Ref<InputEventKey> k = mode_keys[i];
			io.fire_mode_key = k.is_valid() ? int64_t(k->get_physical_keycode()) : 0;
		}
		io.own_shots = g.own_shots_seen;
		io.fire_mode = g.weapon.valid && frame_->own_weapons_valid && g.weapon.active_slot < sw::kMaxWeaponSlots
				? int32_t(frame_->own_weapons_curr.slots[g.weapon.active_slot].mode)
				: -1;
		io.centre = get_viewport()->get_visible_rect().get_center();
		io.push = [](const Ref<InputEvent> &p_event) { Input::get_singleton()->parse_input_event(p_event); };
		io.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		if (g.fire_guard->step(io, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(to_godot(g.fire_guard->report()));
			finish(g.fire_guard->exit_code());
			return true;
		}
	}
	if (g.minimap_modes != nullptr && g.native_hud != nullptr && !g.finished) {
		MinimapModesIo io;
		io.alive = g.alive;
		io.spawn_screen = tdm_spawn_screen_shown();
		io.deploy = [this] {
			scripted_ui_key(KEY_ENTER, true);
			scripted_ui_key(KEY_ENTER, false);
		};
		io.concept_press = [this](int32_t p_concept) { return tdm_concept_key(p_concept); };
		if (g.minimap_modes->step(*g.native_hud, io, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(to_godot(g.minimap_modes->report()));
			finish(g.minimap_modes->exit_code());
			return true;
		}
	}
	if (g.conquest_hud != nullptr && g.native_hud != nullptr && !g.finished) {
		ConquestHudIo io;
		io.alive = g.alive;
		io.spawn_screen = tdm_spawn_screen_shown();
		io.spawn_ticket_counter = tdm_screen_visible(bf3::core::ui::kSpawnTicketCounterConquestPartition);
		const Bf3MinimapHud *minimap = Object::cast_to<Bf3MinimapHud>(get_node_or_null(NodePath("../MinimapHud")));
		io.minimap_drawn = minimap != nullptr && minimap->ready_to_draw();
		io.world_icon_stand_in = minimap != nullptr && minimap->world_icons() != nullptr;
		io.deploy = [this] {
			scripted_ui_key(KEY_ENTER, true);
			scripted_ui_key(KEY_ENTER, false);
		};
		io.screenshot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		if (g.conquest_hud->step(*g.native_hud, io, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(to_godot(g.conquest_hud->report()));
			finish(g.conquest_hud->exit_code());
			return true;
		}
	}
	if (g.tree_hits != nullptr) {
		const std::shared_ptr<const host::SharedLevel> hit_level = shared_level();
		if (hit_level != nullptr && hit_level->gunplay != nullptr) {
			g.tree_hits->step(client_.get(), *frame_, hit_level->gunplay->defs,
					hit_level->vehicles != nullptr
							? std::span<const bf3::core::gameplay::WeaponDef>(hit_level->vehicles->weapons)
							: std::span<const bf3::core::gameplay::WeaponDef>(),
					p_delta, [&](std::string_view p_view) {
						return shots_ != nullptr ? shots_->seconds_to_view(p_view, p_now_ns) : std::nullopt;
					});
		}
	}
	if (g.tree_ram != nullptr && !g.tree_ram->finished()) {
		TreeRamInputs in;
		in.alive = g.alive;
		in.own_slot = g.own_slot;
		in.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		g.tree_ram->step(*this, in, p_delta);
		if (g.tree_ram->finished()) {
			UtilityFunctions::print(
					to_godot(std::string("TREE RAM: ") + (g.tree_ram->exit_code() == 0 ? "PASS" : "FAIL")));
		}
	}
	if (g.crosshair_walk != nullptr && g.native_hud != nullptr && !g.finished) {
		CrosshairWalkInputs in;
		in.alive = g.alive;
		in.own_shots = g.own_shots_seen;
		in.weapon = &g.weapon;
		in.table = g.gunplay != nullptr ? g.gunplay->table.get() : nullptr;
		if (g.crosshair_walk->step(*this, *g.native_hud, in, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(to_godot(std::string("CROSSHAIR WALK: ") + (g.crosshair_walk->exit_code() == 0 ? "PASS" : "FAIL")));
			finish(g.crosshair_walk->exit_code());
			return true;
		}
	}
	if (g.vault_run != nullptr && !g.finished) {
		VaultRunInputs in;
		in.alive = g.alive;
		in.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		in.own_viewmodel = [&g] { return vault_run_viewmodel(g.own_viewmodel()); };
		in.crowd_vault = [&g](uint8_t p_slot, uint8_t &r_kind, float &r_seconds) {
			return g.crowd != nullptr && g.crowd->vault_of(p_slot, r_kind, r_seconds);
		};
		in.foley_vaults = [&g] { return g.audio != nullptr ? g.audio->movement_vaults() : uint64_t(0); };
		in.other_vault_sounds = [&g] { return g.audio != nullptr ? g.audio->remote_vaults() : uint64_t(0); };
		if (g.vault_run->step(*this, in, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(
					to_godot(std::string("VAULT RUN: ") + (g.vault_run->exit_code() == 0 ? "PASS" : "FAIL")));
			finish(g.vault_run->exit_code());
			return true;
		}
	}
	if (g.water_run != nullptr && !g.finished) {
		WaterRunInputs in;
		in.alive = g.alive;
		in.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		if (g.water_run->step(*this, in, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(
					to_godot(std::string("WATER RUN: ") + (g.water_run->exit_code() == 0 ? "PASS" : "FAIL")));
			finish(g.water_run->exit_code());
			return true;
		}
	}
	if (g.ladder_run != nullptr && !g.finished) {
		LadderRunInputs in;
		in.alive = g.alive;
		in.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		if (g.ladder_run->step(*this, in, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(
					to_godot(std::string("LADDER RUN: ") + (g.ladder_run->exit_code() == 0 ? "PASS" : "FAIL")));
			finish(g.ladder_run->exit_code());
			return true;
		}
	}
	if (g.bot_vehicles != nullptr && !g.finished) {
		BotVehiclesInputs in;
		in.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		in.drawn_seated = [&g](uint8_t p_slot, sim::Vec3 &r_at) {
			return g.crowd != nullptr && g.crowd->seated_hips_at(p_slot, r_at);
		};
		in.drawn_root = [&g](uint8_t p_slot, sim::Vec3 &r_root, bool &r_seated, bool &r_posed_seated) {
			return g.crowd != nullptr && g.crowd->drawn_root(p_slot, r_root, r_seated, r_posed_seated);
		};
		if (g.vehicles != nullptr) {
			in.seat_roots = g.vehicles->seated_roots();
		}
		in.vehicles = g.vehicles.get();
		in.own_slot = g.own_slot;
		in.alive = g.alive;
		if (g.bot_vehicles->step(*this, in, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(
					to_godot(std::string("BOT VEHICLES: ") + (g.bot_vehicles->exit_code() == 0 ? "PASS" : "FAIL")));
			finish(g.bot_vehicles->exit_code());
			return true;
		}
	}
	if (g.bot_arrival != nullptr && !g.finished) {
		const std::shared_ptr<const host::SharedLevel> level = shared_level();
		BotArrivalInputs in;
		in.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		in.conquest =
				level != nullptr && level->logic_natives != nullptr ? level->logic_natives->conquest.get() : nullptr;
		in.vehicles = level != nullptr ? level->vehicles.get() : nullptr;
		if (g.bot_arrival->step(*this, in, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(
					to_godot(std::string("BOT ARRIVAL: ") + (g.bot_arrival->exit_code() == 0 ? "PASS" : "FAIL")));
			finish(g.bot_arrival->exit_code());
			return true;
		}
	}
	if (g.ai_debug_check != nullptr && !g.finished) {
		AiDebugCheckInputs in;
		in.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		in.view = &g.ai_debug;
		in.key = [this](Key p_key, bool p_shift) {
			Ref<InputEventKey> e;
			e.instantiate();
			e->set_keycode(p_key);
			e->set_physical_keycode(p_key);
			e->set_shift_pressed(p_shift);
			e->set_pressed(true);
			_unhandled_input(e);
		};
		if (g.ai_debug_check->step(*this, in, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(
					to_godot(std::string("AI DEBUG: ") + (g.ai_debug_check->exit_code() == 0 ? "PASS" : "FAIL")));
			finish(g.ai_debug_check->exit_code());
			return true;
		}
	}
	if (g.gadgets_draw != nullptr && !g.finished) {
		const std::shared_ptr<const host::SharedLevel> level = shared_level();
		GadgetsDrawInputs in;
		in.alive = g.alive;
		in.spawn_screen = tdm_spawn_screen_shown();
		in.own_slot = g.own_slot;
		in.weapon = &g.weapon;
		in.deployables = g.deployables.get();
		in.probes = &probes_;
		in.own_vm = g.own_viewmodel();
		if (level != nullptr && level->gunplay != nullptr) {
			in.gadgets = level->gunplay->gadgets;
		}
		in.deploy = [this] {
			scripted_ui_key(KEY_ENTER, true);
			scripted_ui_key(KEY_ENTER, false);
		};
		in.suicide = [this] {
			if (host::ClientSession *c = client()) {
				c->send_suicide_request();
			}
		};
		if (g.gadgets_draw->step(*this, in, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(
					to_godot(std::string("GADGETS DRAW: ") + (g.gadgets_draw->exit_code() == 0 ? "PASS" : "FAIL")));
			finish(g.gadgets_draw->exit_code());
			return true;
		}
	}
	if (g.smoke_sight != nullptr && !g.finished) {
		SmokeSightInputs in;
		in.alive = g.alive;
		in.spawn_screen = tdm_spawn_screen_shown();
		in.own_slot = g.own_slot;
		in.weapon = &g.weapon;
		in.level = shared_level();
		in.deploy = [this] {
			scripted_ui_key(KEY_ENTER, true);
			scripted_ui_key(KEY_ENTER, false);
		};
		in.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		in.fx_detonations = [&g] { return g.fx != nullptr ? g.fx->stats().triggers.detonations : uint64_t(0); };
		in.fx_world = [&g]() -> const fx::FxWorld * { return g.fx != nullptr ? g.fx->world() : nullptr; };
		in.detonation_effect = [&g](uint16_t p_def) {
			const fx::FireEffectTable *t = g.fx != nullptr ? g.fx->fire_effects() : nullptr;
			return t != nullptr && p_def < t->defs.size() ? t->defs[p_def].detonation : std::string();
		};
		in.camera_eye = [this] {
			const Vector3 e = cameras().last_eye();
			return sim::Vec3{ float(e.x), float(e.y), float(e.z) };
		};
		in.world = g.world.get();
		if (g.smoke_sight->step(*this, in, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(
					to_godot(std::string("SMOKE SIGHT: ") + (g.smoke_sight->exit_code() == 0 ? "PASS" : "FAIL")));
			finish(g.smoke_sight->exit_code());
			return true;
		}
	}
	if (g.minimap_vehicle != nullptr && !g.finished) {
		MinimapVehicleInputs in;
		in.alive = g.alive;
		in.spawn_screen = tdm_spawn_screen_shown();
		in.own_slot = g.own_slot;
		in.level = shared_level();
		in.hud = g.native_hud;
		in.world = g.world.get();
		in.deploy = [this] {
			scripted_ui_key(KEY_ENTER, true);
			scripted_ui_key(KEY_ENTER, false);
		};
		in.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		if (g.minimap_vehicle->step(*this, in, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(to_godot(
					std::string("MINIMAP VEHICLE: ") + (g.minimap_vehicle->exit_code() == 0 ? "PASS" : "FAIL")));
			finish(g.minimap_vehicle->exit_code());
			return true;
		}
	}
	if (g.vehicle_drive != nullptr && !g.finished) {
		VehicleDriveInputs in;
		in.alive = g.alive;
		in.spawn_screen = tdm_spawn_screen_shown();
		in.own_slot = g.own_slot;
		in.vehicles = g.vehicles.get();
		in.own_vm = g.own_viewmodel();
		in.hud = g.native_hud;
		in.camera = cameras_.first_person();
		in.camera_counter = g.vehicle_camera;
		in.own_shots = g.own_shots_seen;
		if (g.audio != nullptr) {
			const audio::WeaponAudioStats router = g.audio->stats().router;
			in.audio = true;
			in.weapon_sounds = VehicleWeaponSounds{ router.vehicle_shots, router.vehicle_instances,
				router.vehicle_fires, router.vehicle_shot_posts };
		}
		in.flash = g.tdm != nullptr ? g.tdm->eor_flash.get() : nullptr;
		in.vehicle_black = g.vehicle_black;
		in.deploy = [this] {
			scripted_ui_key(KEY_ENTER, true);
			scripted_ui_key(KEY_ENTER, false);
		};
		in.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		in.screens = g.tdm != nullptr ? &g.tdm->screen_records : nullptr;
		in.commo = g.tdm != nullptr ? &g.tdm->commo.stats() : nullptr;
		if (g.vehicle_drive->step(*this, in, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(
					to_godot(std::string("VEHICLE DRIVE: ") + (g.vehicle_drive->exit_code() == 0 ? "PASS" : "FAIL")));
			finish(g.vehicle_drive->exit_code());
			return true;
		}
	}
	if (g.audio_areas != nullptr && !g.finished) {
		AudioAreasInputs in;
		in.alive = g.alive;
		in.audio = g.audio.get();
		in.flow = g.tdm != nullptr && g.tdm->native_flow != nullptr ? g.tdm->native_flow->session() : nullptr;
		if (g.audio_areas->step(*this, in, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(
					to_godot(std::string("AUDIO AREAS: ") + (g.audio_areas->exit_code() == 0 ? "PASS" : "FAIL")));
			finish(g.audio_areas->exit_code());
			return true;
		}
	}
#endif
	g.ms_hud = ms_since(part_t0);
	if (tdm_frame(p_now_ns, p_delta, camera, free_camera)) {
		return true;
	}

	const double render_ticks = host::present_render_ticks(f, p_now_ns);
	std::array<host::PresentedOtherWeapon, bf3::net::kMaxSlots> others{};
	const size_t n_others = f.valid ? host::present_other_weapons(f, render_ticks, others) : 0;
	for (size_t i = 0; i < n_others; ++i) {
		if (others[i].valid && (others[i].team == 1 || others[i].team == 2)) {
			g.slot_team[others[i].slot] = others[i].team;
		}
	}
	RenderingServer *rs = RenderingServer::get_singleton();
	if (scene_ && rs != nullptr) {
		for (size_t i = 0; i < other_instances_.size(); ++i) {
			if (g.crowd_built) {
				rs->instance_set_visible(other_instances_[i], false);
				continue;
			}
			const uint8_t team = i < n_others ? others[i].team : uint8_t(0);
			const size_t tint = team == 0 ? 0 : (team == g.own_team ? 1 : 2);
			if (g.tints[tint].is_valid()) {
				rs->instance_geometry_set_material_override(other_instances_[i], g.tints[tint]->get_rid());
			}
		}
	}
	if (g.crowd != nullptr) {
		g.crowd->set_probes(&probes_);
	}
	if (g.vehicles != nullptr) {
		g.vehicles->set_probes(&probes_);
	}
	if (g.deployables != nullptr) {
		g.deployables->set_probes(&probes_);
	}
	step_game_parts(*this, g, f, p_now_ns, p_delta, camera, own_vm, free_camera, others, n_others, &probes_);
	// SOURCE: notes R17-EN-dynprobe-owners O1 and O15: the local soldier owns one slot like any soldier.
	// STAND-IN: the 1p slot stays at the soldier origin: the 1p pose's key-1 bone (Hips inferred for the humanoid
	// rig) moves the slot off the spawn point and is unconfirmed. Settle: the 1p pose key table read (R21 B2, B5).
	// SOURCE: notes R21-EN-charaxes D1, D4, D6: the 1p-only null-probe record is the weapon mesh; the rest of the
	// 1p view keeps the soldier's record. Settle: the 1p record's mesh named (notes R21-EN-charaxes Not found).
	// INFERRED: the item weapon mesh is that record and draws zero radiance. Settle: the null-probe shader state.
	if (own_vm != nullptr && own_vm->is_visible() && probes_.on()) {
		const core::Vec3 own{ f.own_curr.position.x, f.own_curr.position.y, f.own_curr.position.z };
		if (g.own_probe == render::kNoProbeSlot) {
			g.own_probe = probes_.allocate(own, ProbeOwner::OwnSoldier);
		} else {
			probes_.set_position(g.own_probe, own);
		}
		probes_.bind_tree(g.own_probe, *own_vm, own_vm->current_weapon_instance());
	}
	// SOURCE: notes R17-EN-dynprobe-shading S2, S3 and R21-EN-charaxes C4: the blended VE's CharacterLighting and the
	// soldier def's CharacterLightingEnable gate the per-frame character light on 3p soldiers' probe records.
	const bool character_lighting_enable =
			shared_ != nullptr && shared_->gunplay != nullptr && shared_->gunplay->soldier.character_lighting_enable;
	probes_.set_character_light(character_lighting_enable,
			look_.frame() ? look_.frame()->character_lighting : render::CharacterLighting{});
	probes_.update(get_viewport() != nullptr ? get_viewport()->get_camera_3d() : camera);
	if (g.fx != nullptr && g.fx->built() && !g.fx_off) {
		g.fx->push_probe_rows();
	}
	if (probes_.slots().valid(g.own_probe)) {
		const core::Vec3 at = probes_.slots().position(g.own_probe);
		if (!g.own_probe_logged || core::vec::length(core::vec::sub(at, *g.own_probe_logged)) > kOwnProbeLogMove) {
			g.own_probe_logged = at;
			UtilityFunctions::print(to_godot(probes_.describe_slot(g.own_probe, "own soldier")));
		}
	}
	if (g.traces != nullptr) {
		write_fx_traces(
				*g.traces, guard_, g.fx != nullptr && g.fx->built() && !g.fx_off ? g.fx.get() : nullptr, g.audio.get());
	}
	g.ms_total = ms_since(frame_t0);

	if (hud_ != nullptr && done_ && hud_timer_ == 0.0 && g.firefight_bots > 0) {
		const uint32_t shown = std::min<uint32_t>(f.other_count, g.firefight_bots + uint32_t(walkers_));
		hud_->set_text(get_status_text() + to_godot(" | firefight bots " + std::to_string(g.firefight_bots) + (g.firefight_pairs ? " (bt, pairs)" : " (bt, free)") +
				", others in the snapshot " + std::to_string(shown)));
	}

	const Vector2 vp = ui_window_rect(this).size;
	if (g.score_label != nullptr) {
		char line[256];
		std::snprintf(line, sizeof(line), "kills %u   deaths %u      US %u : RU %u", g.kills, g.deaths, g.team_kills[1], g.team_kills[2]);
		g.score_label->set_text(line);
		g.score_label->set_position(Vector2(vp.x - 520.0f, 8.0f));
		g.score_label->set_size(Vector2(510.0f, 24.0f));
	}
	if (g.kit_label != nullptr) {
		char line[256];
		std::snprintf(line, sizeof(line), "%s %s   next spawn: %s %s (K kit, T team)%s", team_name(g.own_team),
				host::kit_role_name(host::KitRole(std::min<uint8_t>(f.own_kit, host::kKitCount - 1))), host::kit_role_name(host::KitRole(g.next_kit)),
				team_name(g.next_team), g.vm_done.load(std::memory_order_acquire) ? "" : "   (loading the viewmodel)");
		g.kit_label->set_text(line);
		g.kit_label->set_position(Vector2(vp.x - 620.0f, 30.0f));
		g.kit_label->set_size(Vector2(610.0f, 22.0f));
	}
	if (g.death_label != nullptr) {
		g.death_label->set_visible(g.dead && !free_camera);
		if (g.dead) {
			const double left = std::max(0.0, g.respawn_s - double(p_now_ns - std::min(p_now_ns, g.death_ns)) * 1e-9);
			std::string who;
			if (g.killed_by == 0xFF) {
				who = "YOU DIED";
			} else if (g.killed_by_self) {
				who = "YOU DIED (fall)";
			} else {
				who = "KILLED BY slot " + std::to_string(g.killed_by) + " (" + team_name(g.slot_team[g.killed_by]) + ")";
			}
			char line[256];
			std::snprintf(line, sizeof(line), "%s\nrespawn in %.1f s", who.c_str(), left);
			g.death_label->set_text(to_godot(line));
			g.death_label->set_position(Vector2(0, vp.y * 0.30f));
			g.death_label->set_size(Vector2(vp.x, 90.0f));
		}
	}

#if OPENBF3_BUILD_CHECKS
	if (g.checks() && g.check == nullptr && !g.finished && (g.vm_built || !scene_) && g.hud_ready()) {
		g.check = std::make_unique<M2aCheck>(*this, g, g.cases, g.check_options);
	}
	if (g.check != nullptr && !g.finished) {
		if (g.check->frame(p_now_ns, p_delta)) {
			g.finished = true;
			UtilityFunctions::print(to_godot(g.check->report()));
			finish(g.check->exit_code());
		}
		return true;
	}
#endif
	return g.checks();
}

void Bf3LevelSession::game_shutdown() {
	if (!game_) {
		return;
	}
	Game &g = *game_;
	if (g.vm_loader.joinable()) {
		g.vm_loader.join();
	}
	if (g.crowd_loader.joinable()) {
		g.crowd_loader.join();
	}
#if OPENBF3_BUILD_CHECKS
	g.check.reset();
#endif
	tdm_shutdown();
	if (g.crowd != nullptr) {
		g.crowd->shutdown();
	}
	if (g.fx != nullptr) {
		g.fx->shutdown();
	}
	if (g.audio != nullptr) {
		g.audio->shutdown();
	}
	if (g.recorder != nullptr) {
		g.recorder->watch_slot(-1);
	}
}

const sim::CollisionWorld *Bf3LevelSession::collision_world() const {
	return game_ ? game_->world.get() : nullptr;
}

Bf3UiAssets *Bf3LevelSession::ui_assets() const {
	return game_ ? Bf3UiAssets::current() : nullptr;
}

// SOURCE: notes R17-VG-effects E10, R18-VG-treerem effect-matrix checker: tree effects spawn last in first out with
// their matrices verbatim; r != 0 defers beyond r^2 + 10 m^2 from the viewer and r = 0 spawns, parameter1 1.0.
void Bf3LevelSession::game_tree_effects(const bf3::core::Vec3 &p_viewer) {
	Game &g = *game_;
	if (g.fx == nullptr || !g.fx->built() || g.fx_off) {
		trees_.clear_pending_effects();
		return;
	}
	bf3::fx::EmitterParams params;
	// STAND-IN: the fx simulator reads no emitter parameter, so EmitterParameter1 changes nothing yet (MP_007's
	// treefall_m emitters use none, bf3dump). Settle: the fx evaluators that take EmitterParameter1.
	params.param1 = 1.0f;
	trees_.drain_effects(
			[&](const TreeEffect &effect) {
				const float radius = g.fx->effect_radius(effect.blueprint);
				return bf3::fx::fx_effect_in_range(radius, p_viewer, effect.transform.trans);
			},
			[&](const TreeEffect &effect) {
				const bf3::core::Result<bf3::fx::EffectHandle> started =
						g.fx->start_effect(effect.blueprint, effect.transform, 0.0f, params);
				trees_.effect_started(effect, started.ok());
				if (!started.ok() && !g.tree_effect_failure_told) {
					g.tree_effect_failure_told = true;
					UtilityFunctions::print(to_godot("[trees] effect " + std::string(effect.blueprint) +
							" did not start: " + started.error().message));
				}
			});
}

bool Bf3LevelSession::tree_ram_pending() const {
#if OPENBF3_BUILD_CHECKS
	return game_ != nullptr && game_->tree_ram != nullptr && !game_->tree_ram->finished();
#else
	return false;
#endif
}

bool Bf3LevelSession::tree_ram_passed() const {
#if OPENBF3_BUILD_CHECKS
	return game_ == nullptr || game_->tree_ram == nullptr || game_->tree_ram->exit_code() == 0;
#else
	return true;
#endif
}
}
