#include "level_session_tdm.h"

#include "level_session_game.h"

#include "bf3_localisation.h"
#include "eor_camera.h"
#include "eor_flash.h"
#include "fp_camera.h"
#include "game_audio.h"
#include "bf3/client_audio/logic_sound_audio.h"
#include "game_crowd.h"
#include "game_fx.h"
#include "godot_util.h"
#include "hud_items.h"
#include "input_mapper.h"
#include "level_session_menu.h"
#include "logic_placements.h"
#include "native_eor.h"
#include "native_flow.h"
#include "native_hud.h"
#include "native_options.h"
#include "native_screens.h"
#include "overlay_screens.h"
#include "ui_assets.h"
#include "ui_pages.h"
#include "ui_post_process.h"
#include "viewmodel_muzzle.h"
#if OPENBF3_BUILD_CHECKS
#include "audio_ingame_check.h"
#include "deploy_check.h"
#include "eor_check.h"
#include "fov_round_check.h"
#include "late_join_check.h"
#include "loading_screen_check.h"
#include "native_screens_check.h"
#include "overlay_check.h"
#include "squad_team_check.h"
#include "viewmodel.h"
#endif

#include "bf3/core/ui/hud_screen.h"
#include "bf3/core/ui/text_db.h"
#include "bf3/core/ui/ui_drawn_screens.h"
#include "bf3/core/util/elapsed.h"
#include "bf3/core/util/format.h"
#include "bf3/host/client_wiring.h"
#include "bf3/host/duel.h"
#include "bf3/host/game_server.h"
#include "bf3/host/kits.h"
#include "bf3/host/server_session.h"
#include "bf3/host/squad_join.h"
#include "bf3/host/tdm_brain.h"
#include "bf3/host/tdm_rules.h"
#include "bf3/net/protocol.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/canvas_layer.hpp>
#include <godot_cpp/classes/input_event_key.hpp>
#include <godot_cpp/classes/input_event_mouse_button.hpp>
#include <godot_cpp/classes/input_event_mouse_motion.hpp>
#include <godot_cpp/classes/label.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/classes/viewport_texture.hpp>
#include <godot_cpp/core/object.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>

namespace bf3::godot_side {

using namespace godot;
namespace host = bf3::host;
namespace net = bf3::net;
namespace sim = bf3::sim;

Bf3UiScreens *tdm_ui_screens(const TdmState &p_m) {
	return p_m.ui_screens_id != 0 ? Object::cast_to<Bf3UiScreens>(ObjectDB::get_instance(p_m.ui_screens_id)) : nullptr;
}

namespace {

constexpr double kSquadCheckTimeoutS = 1500.0;

void print_match(const net::MatchState &p_match) {
	char line[192];
	std::snprintf(line, sizeof(line), "[tdm] match: %s, US %d - RU %d of %d%s", host::match_phase_name(p_match.phase),
			p_match.kills[0], p_match.kills[1], p_match.kill_limit,
			p_match.winner == 1 ? ", US wins" : (p_match.winner == 2 ? ", RU wins" : ""));
	UtilityFunctions::print(line);
}

std::string limits_text(const TdmOptions &p_options) {
	return "kill limit " + (p_options.kill_limit > 0 ? std::to_string(p_options.kill_limit) : std::string("data (100)")) + ", pre-round " +
			(p_options.preround_s >= 0.0f ? std::to_string(p_options.preround_s) + " s" : std::string("data (10 s)")) + ", min players " +
			(p_options.min_players >= 0 ? std::to_string(p_options.min_players) : std::string("data"));
}

bool presented_position(const host::PresentationFrame &p_frame, uint64_t p_now_ns, uint8_t p_slot, sim::Vec3 &r_position) {
	if (!p_frame.valid || p_slot == 0xFF) {
		return false;
	}
	std::array<host::PresentedSoldier, net::kMaxSlots> others{};
	const size_t n = host::present_others(p_frame, p_now_ns, others);
	for (size_t i = 0; i < n; ++i) {
		if (others[i].slot == p_slot) {
			r_position = others[i].position;
			return true;
		}
	}
	return false;
}

bool presented_chase_target(
		const host::PresentationFrame &p_frame, uint64_t p_now_ns, uint8_t p_slot, ChaseTarget &r_target) {
	if (!p_frame.valid || p_slot == 0xFF) {
		return false;
	}
	std::array<host::PresentedSoldier, net::kMaxSlots> others{};
	const size_t n = host::present_others(p_frame, p_now_ns, others);
	for (size_t i = 0; i < n; ++i) {
		const host::PresentedSoldier &s = others[i];
		if (s.slot == p_slot) {
			r_target.eye = fx::Vec3{ s.position[0], s.position[1] + s.eye_height, s.position[2] };
			r_target.yaw_rad = s.yaw;
			r_target.pitch_rad = s.pitch;
			r_target.velocity = fx::Vec3{ s.velocity[0], s.velocity[1], s.velocity[2] };
			return true;
		}
	}
	return false;
}

const net::PlayerRow *player_row_of(const host::PresentationFrame &p_frame, uint8_t p_slot) {
	const size_t n = std::min<size_t>(p_frame.player_count, p_frame.players.size());
	for (size_t i = 0; i < n; ++i) {
		if (p_frame.players[i].slot == p_slot) {
			return &p_frame.players[i];
		}
	}
	return nullptr;
}

void free_label(Label *&r_label) {
	if (r_label != nullptr) {
		r_label->queue_free();
		r_label = nullptr;
	}
}

void keep_view(TdmState &r_m, const Transform3D &p_t, float p_vfov_deg) {
	r_m.view_vfov_deg = p_vfov_deg;
	for (int c = 0; c < 3; ++c) {
		const Vector3 col = p_t.basis.get_column(c);
		r_m.view_basis[c * 3 + 0] = col.x;
		r_m.view_basis[c * 3 + 1] = col.y;
		r_m.view_basis[c * 3 + 2] = col.z;
	}
	r_m.view_origin[0] = p_t.origin.x;
	r_m.view_origin[1] = p_t.origin.y;
	r_m.view_origin[2] = p_t.origin.z;
	r_m.view_valid = true;
}

Transform3D kept_view(const TdmState &p_m) {
	Basis b;
	for (int c = 0; c < 3; ++c) {
		b.set_column(c, Vector3(p_m.view_basis[c * 3 + 0], p_m.view_basis[c * 3 + 1], p_m.view_basis[c * 3 + 2]));
	}
	return Transform3D(b, Vector3(p_m.view_origin[0], p_m.view_origin[1], p_m.view_origin[2]));
}

void build_tdm_ui(GameState &r_game, TdmState &r_m, bool p_headless, const bf3::core::gameplay::DeathTimeline *p_death,
		const bf3::core::gameplay::SoldierCameras *p_cameras,
		const bf3::core::gameplay::PlayerCameraDef *p_killer_camera) {
	r_m.built = true;
	r_m.windowed = !p_headless;

	free_label(r_game.score_label);
	free_label(r_game.kit_label);
	if (r_m.options.deploy_screen) {
		free_label(r_game.death_label);
	}
	if (r_m.windowed && r_m.native_screens && r_game.layer != nullptr && r_game.native_hud != nullptr) {
		Bf3UiScreens *screens = memnew(Bf3UiScreens);
		screens->set_name("NativeScreens");
		screens->set_manual(true);
		screens->set_frame_band(true);
		screens->set_drawn(bf3::core::ui::kKillScreenPartition, true);
		DeployScreens::draw(*screens);
		OverlayScreens::draw(*screens);
		VehicleHudScreens::draw(*screens);
		r_game.layer->add_child(screens);
		if (const Bf3UiPages *pages = Bf3UiPages::current(); pages != nullptr && pages->present_node() != nullptr) {
			r_game.layer->move_child(pages->present_node(), -1);
		}
		screens->adopt(r_game.native_hud);
		r_m.screen_records.add(screens);
		r_m.ui_screens_id = screens->get_instance_id();
		r_m.native_flow =
				std::unique_ptr<NativeFlow, void (*)(NativeFlow *)>(new NativeFlow(), &delete_part<NativeFlow>);
		r_m.native_flow->set_keep_log(r_m.native_screens_check || r_m.loading_screen_check || r_m.eor_check_on ||
				r_m.options_check_on || r_m.late_join != nullptr);
		r_m.native_menu =
				std::unique_ptr<NativeMenu, void (*)(NativeMenu *)>(new NativeMenu(), &delete_part<NativeMenu>);
		r_m.native_menu->build(*screens);
		r_m.native_eor = std::unique_ptr<NativeEor, void (*)(NativeEor *)>(new NativeEor(), &delete_part<NativeEor>);
		r_m.native_eor->build(*screens);
		r_m.native_options = std::unique_ptr<NativeOptions, void (*)(NativeOptions *)>(
				new NativeOptions(), &delete_part<NativeOptions>);
		r_m.native_options->build(*screens);
	}
	r_m.death_camera = std::unique_ptr<Bf3DeathCamera, void (*)(Bf3DeathCamera *)>(
			new Bf3DeathCamera(p_death != nullptr ? death_camera_params(*p_death, p_cameras, p_killer_camera)
												  : DeathCameraParams{}),
			&delete_part<Bf3DeathCamera>);
	if (r_game.crowd != nullptr && !r_game.crowd->built()) {
		r_game.crowd->set_corpse_seconds(r_m.corpse_seconds > 0.0f ? r_m.corpse_seconds : bf3::anim::kCrowdCorpseSeconds);
	}
}

void tick_native_flow(GameState &r_game, TdmState &r_m, const host::PresentationFrame &p_f, const std::string &p_level,
		const std::string &p_mode, double p_now_s, const host::SharedLevel *p_level_data) {
	r_m.native_delta_s = r_m.native_clock_s >= 0.0 ? std::clamp(p_now_s - r_m.native_clock_s, 0.0, 1.0) : 0.0;
	r_m.native_clock_s = p_now_s;
	Bf3UiScreens *screens = tdm_ui_screens(r_m);
	if (screens == nullptr || r_m.native_flow == nullptr) {
		return;
	}
	NativeFlow &flow = *r_m.native_flow;
	if (!flow.started()) {
		Bf3Localisation *loc = r_game.localisation != nullptr ? r_game.localisation : Bf3Localisation::current();
		if (loc != nullptr && loc->install() != nullptr) {
			flow.start(loc->install(), p_level, p_mode);
		}
	}
	if (!r_m.native_client_set && r_game.native_hud != nullptr && r_game.native_hud->is_ready() &&
			!r_game.native_hud->has_failed()) {
		bf3::core::ui::HudClientState client = r_game.native_hud->client();
		client.items = r_game.hud_items != nullptr ? r_game.hud_items->item_index() : nullptr;
		r_game.native_hud->set_item_index(client.items);
		client.squad_names = &r_m.squad_names;
		screens->set_client(std::move(client));
		r_m.native_client_set = true;
	}
	if (!r_m.native_following && r_m.native_client_set && flow.poll()) {
		screens->set_resolver(flow.resolver());
		load_squad_names(r_m, flow.resolver());
		screens->follow(flow.session());
		r_m.native_following = true;
		if (r_game.settings != nullptr && r_m.native_options != nullptr) {
			r_m.native_options->connect(*flow.session(), r_game.settings->session());
		}
		UtilityFunctions::print(to_godot("[ui] native screens follow the client UI flow of " + p_level + " " + p_mode +
				" (loaded in " + std::to_string(flow.load_seconds()) + " s)"));
	}
	if (flow.failed() && !r_m.native_failure_printed) {
		r_m.native_failure_printed = true;
		UtilityFunctions::print(to_godot("[ui] ERROR native screens: " + flow.error()));
	}
	if (r_m.native_following && r_game.settings != nullptr) {
		flow.apply_key_bindings(r_game.settings->store().key_bindings(), r_game.settings->store().revision());
	}
	host::UiGameState st;
	st.joined = p_f.match_valid && p_f.stats.connected && !p_f.stats.refused;
	st.phase = p_f.match_valid ? p_f.match.phase : net::MatchPhase::Loading;
	st.counting_down = st.phase == net::MatchPhase::PreRound && p_f.match.countdown_end_tick > p_f.newest_tick;
	st.own_deaths = r_m.own_deaths;
	st.own_spawns = r_m.own_spawns;
	st.winner = p_f.match.winner;
	st.end_of_round = host::match_end_of_round_at(p_f.match_valid, p_f.match, p_f.newest_tick);
	const auto before_join = [&p_f](sim::Tick p_tick) {
		return p_tick != 0 && (p_f.first_snapshot_tick == 0 || p_tick < p_f.first_snapshot_tick);
	};
	st.round_over_before_join = st.phase == net::MatchPhase::RoundOver && before_join(p_f.match.round_end_tick);
	st.end_of_round_before_join = st.end_of_round && before_join(p_f.match.unspawn_tick);
	st.own_player = st.joined ? int32_t(p_f.stats.slot) : -1;
	// INFERRED: local actor fields map the own team and kit asset, weapon blueprint, magazine plus reserve ammo, own
	// position and health and the local squad row to the vo_system names. Settle: the runtime probes for each field.
	st.local_voice.slot = st.own_player;
	st.local_voice.team = r_m.own_team;
	st.local_voice.faction = r_m.own_team;
	if (r_m.own_team >= 1 && r_m.own_team <= host::kKitTeams && p_f.own_kit < host::kKitCount) {
		st.local_voice.kit_asset = std::string("gameplay/kits/") + (r_m.own_team == 1 ? "us" : "ru") +
				host::kit_role_name(host::KitRole(p_f.own_kit));
	}
	if (p_level_data != nullptr && p_level_data->gunplay != nullptr && r_game.weapon.valid &&
			r_game.weapon.def < p_level_data->gunplay->defs.size()) {
		st.local_voice.weapon_asset = p_level_data->gunplay->defs[size_t(r_game.weapon.def)].blueprint;
		st.local_voice.has_ammo = true;
		st.local_voice.ammo = r_game.weapon.magazine + r_game.weapon.reserve;
	}
	st.local_voice.has_position = true;
	st.local_voice.position = { p_f.own_curr.position[0], p_f.own_curr.position[1], p_f.own_curr.position[2] };
	st.local_voice.has_health = true;
	st.local_voice.health = p_f.own_curr.health;
	if (r_m.own_team != 0 && r_game.hud_model.local_player < r_game.hud_model.players.size()) {
		st.local_voice.has_squad = true;
		st.local_voice.squad = r_game.hud_model.players[r_game.hud_model.local_player].squad;
		st.local_voice.squad_leader = r_game.hud_model.squad.local_player_is_squad_leader;
	}
	if (r_m.native_following) {
		if (const std::optional<uint8_t> kit = r_m.deploy_screens.feed(
					*flow.session(), r_game.hud_model, r_m.scoreboard_held, r_m.spawn_kit)) {
			r_m.spawn_kit = *kit;
		}
		NativeOptions *options = r_game.settings != nullptr ? r_m.native_options.get() : nullptr;
		if (options != nullptr) {
			options->feed(*flow.session(), r_game.settings->session());
		}
		if (const bf3::core::Status s = flow.receive(r_m.logic_feed); !s && !r_m.native_failure_printed) {
			r_m.native_failure_printed = true;
			UtilityFunctions::print(to_godot("[ui] ERROR native screens: " + s.error().message));
		}
		if (r_game.audio != nullptr && r_game.audio->built()) {
			flow.session()->set_sound_audio(&r_game.audio->logic_sound());
			flow.session()->set_voice_playback(&r_game.audio->logic_sound());
		}
		const auto flow_tick_start = std::chrono::steady_clock::now();
		const bf3::core::Status flow_ticked = flow.tick(st, r_m.native_delta_s);
		r_m.ms_flow_tick = bf3::core::ms_since(flow_tick_start);
		if (!flow_ticked && !r_m.native_failure_printed) {
			r_m.native_failure_printed = true;
			UtilityFunctions::print(to_godot("[ui] ERROR native screens: " + flow_ticked.error().message));
		}
		if (const std::optional<std::string> overflow = flow.take_journal_overflow()) {
			UtilityFunctions::print(to_godot("[ui] ERROR " + *overflow));
		}
		for (const bf3::core::ui::UiFlowAction &a : flow.take_actions()) {
			if (options != nullptr && options->take(a, *flow.session(), r_game.settings->session())) {
				continue;
			}
			if (take_squad_action(r_m, a, p_f, *flow.session())) {
				continue;
			}
			if (r_m.deploy_screens.take_action(a)) {
				r_m.deploy_click = true;
			} else if (r_m.native_eor == nullptr || !r_m.native_eor->take(a)) {
				if (r_m.native_menu != nullptr) {
					r_m.native_menu->take(a);
				}
			}
		}
		if (options != nullptr) {
			options->step(r_m.native_delta_s, *flow.session(), r_game.settings->session());
			options->update_model(r_game.settings->session());
		}
		if (const std::optional<std::string> small =
						flow.session()->data(kUiMinimapCompPartition, kUiMinimapIsSmallKey);
				small && r_game.native_hud != nullptr) {
			const bool is_small = *small == "True";
			const std::optional<std::string> step = flow.session()->data(
					kUiMinimapCompPartition, is_small ? kUiMinimapSmallZoomKey : kUiMinimapLargeZoomKey);
			r_game.native_hud->set_minimap_flow(
					is_small, step ? std::optional<int32_t>(int32_t(std::atoi(step->c_str()))) : std::nullopt);
		}
	}
}

std::optional<bool> native_kill_screen_up(TdmState &r_m) {
	if (!r_m.native_following || r_m.native_flow == nullptr || r_m.native_flow->session() == nullptr) {
		return std::nullopt;
	}
	return r_m.native_flow->session()->flow().find_screen(bf3::core::ui::kKillScreenPartition) != nullptr;
}

void step_native_screens(GameState &r_game, TdmState &r_m, Node *p_parent, const std::string &p_level) {
	Bf3UiScreens *screens = tdm_ui_screens(r_m);
	if (screens == nullptr || r_m.native_flow == nullptr) {
		return;
	}
	r_m.deploy_screens.apply(r_game.hud_model);
	screens->set_model(r_game.hud_model);
	if (r_game.settings != nullptr) {
		screens->set_safe_area(r_game.settings->safe_area());
		if (r_game.native_hud != nullptr) {
			r_game.native_hud->set_safe_area(r_game.settings->safe_area());
		}
	}
	screens->step(r_m.native_delta_s);
	r_m.deploy_screens.frame(*screens, r_game.native_hud, p_parent, p_level, r_m.windowed);
	if (r_m.native_eor != nullptr) {
		r_m.native_eor->frame(*screens, r_game.hud_model, NativeEorIo{ r_game.layer, p_level });
	}
	if (!r_m.native_screens_check && !r_m.loading_screen_check && !r_m.deploy_check && !r_m.eor_check_on) {
		screens->clear_log();
	}
}
}

void Bf3LevelSession::tdm_ui_input(const Ref<InputEvent> &p_event) {
	if (!game_ || !game_->tdm) {
		return;
	}
	TdmState &m = *game_->tdm;
	Bf3UiScreens *screens = tdm_ui_screens(m);
	if (screens == nullptr || m.native_flow == nullptr || !m.native_following) {
		return;
	}
	const bf3::core::ui::UiInputRouter &router = m.native_flow->router();
	NativeOptions *options = game_->settings != nullptr ? m.native_options.get() : nullptr;
	const bool capturing = options != nullptr && options->capturing() && m.native_flow->session() != nullptr;
	if (const InputEventKey *k = Object::cast_to<InputEventKey>(p_event.ptr())) {
		if (k->is_echo()) {
			return;
		}
		const Key code = k->get_physical_keycode() != KEY_NONE ? k->get_physical_keycode() : k->get_keycode();
		const std::string idk = ui_idk_of_key(code, k->get_location());
		if (idk.empty()) {
			return;
		}
		if (capturing && k->is_pressed() && options->key(idk, *m.native_flow->session(), game_->settings->session())) {
			return;
		}
		screens->key(bf3::core::ui::ui_flash_key_code(idk), k->is_pressed());
		for (const bf3::core::ui::UiInputConcept c : router.concepts_of_key(idk)) {
			const uint64_t found = screens->stats().concepts_found;
			screens->input_concept(int32_t(c), k->is_pressed());
			// INFERRED: a press stops at the first concept the flow takes (Escape: Deactivate, else Menu).
			// Settle: a note on the UI manager's key routing.
			if (k->is_pressed() && screens->stats().concepts_found > found) {
				break;
			}
		}
	} else if (const InputEventMouseButton *mb = Object::cast_to<InputEventMouseButton>(p_event.ptr())) {
		const MouseButton b = mb->get_button_index();
		if (b == MOUSE_BUTTON_WHEEL_UP || b == MOUSE_BUTTON_WHEEL_DOWN) {
			if (mb->is_pressed()) {
				screens->mouse_wheel(mb->get_position(),
						b == MOUSE_BUTTON_WHEEL_UP ? kUiWheelLinesPerNotch : -kUiWheelLinesPerNotch);
			}
			return;
		}
		if (const std::string_view idb = ui_idb_of_button(b); capturing && mb->is_pressed() && !idb.empty() &&
				options->key(idb, *m.native_flow->session(), game_->settings->session())) {
			return;
		}
		screens->mouse_button(mb->get_position(), int32_t(b), mb->is_pressed());
		if (const std::string_view idb = ui_idb_of_button(b); !idb.empty()) {
			for (const bf3::core::ui::UiInputConcept c : router.concepts_of_mouse(idb)) {
				screens->input_concept(int32_t(c), mb->is_pressed());
			}
		}
	} else if (const InputEventMouseMotion *mm = Object::cast_to<InputEventMouseMotion>(p_event.ptr())) {
		screens->mouse_move(mm->get_position());
	}
}

void Bf3LevelSession::scripted_ui_key(Key p_key, bool p_pressed) {
	Ref<InputEventKey> k;
	k.instantiate();
	k->set_keycode(p_key);
	k->set_physical_keycode(p_key);
	k->set_pressed(p_pressed);
	tdm_ui_input(k);
}

void Bf3LevelSession::tdm_parse_args(std::string &r_error) {
	GameState &g = *game_;
	const bool scene_tdm = has_meta("openbf3_tdm") && bool(get_meta("openbf3_tdm"));
	const bool check = has_check_arg("m2b-check");
	const bool preview = !scene_tdm && !check && has_user_arg("tdm");
	g.tdm_preview = TdmPreview();
	if (!scene_tdm && !check && !preview) {
		return;
	}
	TdmArgText a = tdm_arg_text();
	std::string error;
	if (preview) {
		a.has_bots = false;
		a.has_deploy_screen = false;
		TdmPreview &p = g.tdm_preview;
		p.on = true;
		p.options.deploy_screen = false;
		if (const bf3::core::Status s = parse_tdm_options(a, p.options); !s.ok()) {
			error = s.error().message;
		}
		p.options.bot_tuning_cfg = config_path("res://config/bot_tuning.cfg");
		UtilityFunctions::print(
				to_godot("[tdm] --tdm preview: TDM rules on (no deploy screen, KitSelect kit), TDM bots, " +
						limits_text(p.options) + ", tuning " +
						(p.options.bot_tuning_cfg.empty() ? std::string("none, bots refuse to start")
														  : p.options.bot_tuning_cfg)));
	} else {
		g.tdm = std::unique_ptr<TdmState, void (*)(TdmState *)>(new TdmState(), &delete_part<TdmState>);
		TdmState &m = *g.tdm;
		m.enabled = true;
		m.playable = !check;
		if (check) {
			bf3::core::Result<std::vector<M2bCase>> cases = parse_m2b_cases(user_arg_value("m2b-check"));
			if (!cases) {
				error = cases.error().message;
			} else {
				m.cases = std::move(*cases);
			}
		}
		if (const bf3::core::Status s = parse_tdm_options(a, m.options); !s.ok() && error.empty()) {
			error = s.error().message;
		}
		bots_ = m.options.bots;
		m.native_screens_check = has_user_arg("native-screens-check");
		m.loading_screen_check = has_user_arg("loading-screen-check");
		m.menu_check_on = has_user_arg("menu-check");
		m.menu_frames_check_on = has_user_arg("menu-frames-check");
		m.eor_check_on = has_user_arg("eor-check");
		m.native_screens = m.native_screens_check || m.loading_screen_check || m.menu_check_on ||
				m.menu_frames_check_on || m.eor_check_on || user_arg_value("native-screens") != "0";
		m.deploy_check = has_user_arg("deploy-check");
		if ((m.native_screens_check || m.loading_screen_check || m.menu_check_on || m.menu_frames_check_on ||
					m.deploy_check || m.eor_check_on) &&
				quit_after_ <= 0.0) {
			quit_after_ = 1.0e9;
		}
		m.overlay_check = has_user_arg("overlay-check");
		if (m.overlay_check && quit_after_ <= 0.0) {
			quit_after_ = 1.0e9;
		}
		m.options_check_on = has_user_arg("options-check");
		m.ui_sizes_check_on = has_user_arg("ui-sizes-check");
		if ((m.options_check_on || m.ui_sizes_check_on) && quit_after_ <= 0.0) {
			quit_after_ = 1.0e9;
		}
		m.options.tdm_tuning_cfg = config_path("res://config/tdm_tuning.cfg");
		m.options.bot_tuning_cfg = config_path("res://config/bot_tuning.cfg");
		m.check_options.shots_dir = utf8_path(user_arg_value("m2b-shots"));
		if (has_user_arg("m2b-play-seconds")) {
			const double s = std::atof(user_arg_value("m2b-play-seconds").c_str());
			if (!(s >= 5.0 && s <= 3600.0)) {
				error = error.empty() ? "--m2b-play-seconds=" + user_arg_value("m2b-play-seconds") + ": not 5..3600" : error;
			}
			m.check_options.play_seconds = std::clamp(std::isfinite(s) ? s : 90.0, 5.0, 3600.0);
		}
		m.check_options.case_timeout_s = std::max(m.check_options.case_timeout_s, m.check_options.play_seconds + 90.0);
		if (m.checks() && quit_after_ <= 0.0) {
			quit_after_ = 1.0e9;
		}
		mapper_.enable_tdm(true);
		m.audio_ingame_on = has_user_arg("audio-ingame-check");
		if (m.audio_ingame_on && quit_after_ <= 0.0) {
			quit_after_ = 1.0e9;
		}
		if (has_user_arg("hitreg-check")) {
			m.hitreg_shots = uint32_t(std::clamp(std::atoi(user_arg_value("hitreg-check").c_str()), 1, 5000));
			if (has_user_arg("hitreg-target")) {
				m.hitreg_target = user_arg_value("hitreg-target");
			}
			if (quit_after_ <= 0.0) {
				quit_after_ = 1.0e9;
			}
		}
#if OPENBF3_BUILD_CHECKS
		m.auto_deploy = has_check_arg("auto-deploy");
		if (has_check_arg("logic-networked")) {
			const std::string arg = user_arg_value("logic-networked");
			const size_t at = arg.find('@');
			m.logic_networked_connection = std::strtoull(arg.c_str(), nullptr, 16);
			const double seconds = at == std::string::npos ? 0.0 : std::atof(arg.c_str() + at + 1);
			m.logic_networked_at_ns = uint64_t(std::clamp(seconds, 0.0, 3600.0) * 1.0e9);
			if (m.logic_networked_connection == 0 && error.empty()) {
				error = "--logic-networked=" + arg + ": not <connection hex>@<seconds>";
			}
		}
		if (has_check_arg("late-join-check")) {
			if (const std::optional<LateJoinMode> mode = LateJoinCheck::parse_mode(user_arg_value("late-join-check"))) {
				m.late_join = std::unique_ptr<LateJoinCheck, void (*)(LateJoinCheck *)>(
						new LateJoinCheck(*mode), &delete_part<LateJoinCheck>);
				if (quit_after_ <= 0.0) {
					quit_after_ = 1.0e9;
				}
			} else if (error.empty()) {
				error = "--late-join-check=" + user_arg_value("late-join-check") + ": not in-round or round-over";
			}
		}
		if (has_check_arg("squad-team-check")) {
			m.squad_team = std::unique_ptr<SquadTeamCheck, void (*)(SquadTeamCheck *)>(
					new SquadTeamCheck(user_arg_value("squad-team-shots")), &delete_part<SquadTeamCheck>);
			if (quit_after_ <= 0.0) {
				quit_after_ = 1.0e9;
			}
		}
#endif
		if (has_check_arg("squad-check")) {
			m.squad_join = std::unique_ptr<host::SquadJoin, void (*)(host::SquadJoin *)>(
					new host::SquadJoin(user_arg_value("squad-check"), kSquadCheckTimeoutS),
					&delete_part<host::SquadJoin>);
			if (quit_after_ <= 0.0) {
				quit_after_ = 1.0e9;
			}
		}
		if (m.deploy_check || m.audio_ingame_on || m.hitreg_shots > 0) {
			mapper_.set_scripted(true);
		}
		if (has_user_arg("connect")) {
			UtilityFunctions::print(to_godot(std::string("[tdm] ") + (m.playable ? "playable scene" : "check run") +
					": TDM rules, bots, limits and tuning from the server" + (m.checks() ? ", case play" : "")));
		} else {
			UtilityFunctions::print(to_godot(std::string("[tdm] ") + (m.playable ? "playable scene" : "check run") +
					": TDM rules on, " +
					(m.options.deploy_screen ? "spawn screen (Enter deploys, 1-4 kit, 3 defibrillator, Tab scoreboard)"
											 : "no spawn screen (automatic respawn, K kit)") +
					", " + std::to_string(m.options.bots) + " TDM bots, " + limits_text(m.options) + ", tuning " +
					(m.options.tdm_tuning_cfg.empty() ? "built-in" : "config/tdm_tuning.cfg") + " / " +
					(m.options.bot_tuning_cfg.empty() ? "none, bots refuse to start" : "config/bot_tuning.cfg") +
					(m.checks() ? ", case play" : "")));
		}
	}
	if (!error.empty()) {
		UtilityFunctions::print(to_godot("[tdm] bad arguments: " + error));
		if (r_error.empty()) {
			r_error = error;
		}
	}
}

void Bf3LevelSession::tdm_follow_server() {
	if (!game_ || !game_->tdm || !assigned_rules_) {
		return;
	}
	game_->tdm->options.deploy_screen = (*assigned_rules_ & bf3::net::rules_flags::kDeployScreen) != 0;
}

void Bf3LevelSession::tdm_load_options(host::SharedLoadOptions &r_options) {
	const GameState &g = *game_;
	if (g.tdm_preview.on) {
		r_options.tdm = true;
	}
	if (g.tdm) {
		r_options.tdm = true;
		r_options.tdm_tuning_cfg = g.tdm->options.tdm_tuning_cfg;
	}
}

bool Bf3LevelSession::tdm_rules(host::ServerRules &r_rules) const {
	if (!game_) {
		return false;
	}
	const GameState &g = *game_;
	const TdmOptions *options = g.tdm ? &g.tdm->options : (g.tdm_preview.on ? &g.tdm_preview.options : nullptr);
	if (options == nullptr) {
		return false;
	}
	r_rules.deploy_screen = options->deploy_screen;
	r_rules.kill_limit = options->kill_limit;
	r_rules.preround_s = options->preround_s;
	r_rules.min_players = options->min_players;
	r_rules.max_players = host::kListenMaxPlayers;
	r_rules.bots = std::min<uint32_t>(bots_, kTdmMaxBots);
	r_rules.bot_tuning_cfg = options->bot_tuning_cfg;
	r_rules.respawn_s = g.respawn_s;
	r_rules.dev_commands = true;
	r_rules.seed = seed_;
	// WHY: the scope phase's baseSpawn row picks a random spawn point and w61's sniper sight picture failed 2 of 4
	// runs; a fixed spawn seed pins the point so the row is repeatable while its gates stay scene-relative.
	if (const std::string pin = user_arg_value("deploy-spawn-seed"); !pin.empty()) {
		r_rules.spawn_seed = uint64_t(std::strtoull(pin.c_str(), nullptr, 10));
	}
	r_rules.ai_debug = ai_debug_channel_;
	return true;
}

void Bf3LevelSession::tdm_server_config(host::GameServerConfig &r_config) {
	GameState &g = *game_;
	if (r_config.rules.mode != host::MatchRulesConfig::Mode::Tdm) {
		return;
	}
	if (!g.tdm) {
		g.part_notes.push_back("[tdm] --tdm preview: " + std::to_string(r_config.tdm_bots != nullptr ? r_config.tdm_bots->count : 0u) +
				" TDM bots, teams by AutoTeam, the round flow from the Metro TDM logic graph");
		return;
	}
	TdmState &m = *g.tdm;
	g.firefight_stats = nullptr;
	g.firefight_bots = 0;
	if (g.world == nullptr && r_config.level != nullptr && r_config.level->static_world != nullptr) {
		bf3::core::Result<std::unique_ptr<sim::CollisionWorld>> world = sim::CollisionWorld::create(r_config.level->static_world);
		if (world) {
			g.world = std::move(*world);
		}
	}
	if (r_config.level != nullptr && r_config.level->gunplay != nullptr && r_config.level->gunplay->soldier.time_for_corpse > 0.0f) {
		m.corpse_seconds = r_config.level->gunplay->soldier.time_for_corpse;
	}
	if (g.part_notes.size() < 64) {
		g.part_notes.push_back("[tdm] " + std::to_string(r_config.tdm_bots != nullptr ? r_config.tdm_bots->count : 0u) +
				" TDM bots, teams by AutoTeam, the round from the Metro TDM logic graph, " +
				(m.options.deploy_screen ? "the spawn screen" : "automatic respawn") + ", max slots " + std::to_string(r_config.max_slots));
	}
}

void Bf3LevelSession::tdm_presented(uint64_t p_now_ns) {
	GameState &r_game = *game_;
	if (!r_game.tdm) {
		return;
	}
	TdmState &m = *r_game.tdm;
	const host::PresentationFrame &f = *frame_;
	InputMapper &r_mapper = mapper_;
	const double now_s = double(p_now_ns) * 1e-9;

	m.own_slot = f.stats.connected || f.match_valid ? f.stats.slot : uint8_t(0xFF);
	const size_t rows = std::min<size_t>(f.player_count, f.players.size());
	for (size_t i = 0; i < rows; ++i) {
		const net::PlayerRow &row = f.players[i];
		if (row.team == 1 || row.team == 2) {
			r_game.slot_team[row.slot] = row.team;
		}
	}
	const net::PlayerRow *own_row = m.own_slot != 0xFF ? player_row_of(f, m.own_slot) : nullptr;
	if (own_row != nullptr && !m.players_printed) {
		m.players_printed = true;
		UtilityFunctions::print(to_godot(
				"[tdm] " + host::players_text(std::span<const net::PlayerRow>(f.players.data(), rows), m.own_slot)));
	}
	const uint8_t roster_team =
			own_row != nullptr && (own_row->team == 1 || own_row->team == 2) ? own_row->team : uint8_t(0);
	m.own_team = roster_team != 0 ? roster_team : (f.own_team == 1 || f.own_team == 2 ? f.own_team : uint8_t(0));
	if (m.own_team != 0) {
		r_game.own_team = m.own_team;
	}

	bool own_revive = false;
	for (const host::PresentEvent &e : r_game.events) {
		if (e.kind == host::PresentKind::Death) {
			++m.deaths_received;
			if ((e.flags & host::present_flags::kOwnVictim) != 0) {
				++m.own_deaths;
				m.own_death_s = now_s;
				m.own_killer = e.slot == e.aux ? uint8_t(0xFF) : e.slot;
				m.kill_card_source = host::HudKillCardSource();
				sim::Vec3 killer{};
				if (m.own_killer != 0xFF && presented_position(f, p_now_ns, m.own_killer, killer)) {
					const sim::Vec3 &me = f.own_curr.position;
					m.kill_card_source.killer_seen = true;
					m.kill_card_source.distance_m = std::sqrt((killer[0] - me[0]) * (killer[0] - me[0]) + (killer[1] - me[1]) * (killer[1] - me[1]) +
							(killer[2] - me[2]) * (killer[2] - me[2]));
				}
				m.death_view_pending = true;
			}
		} else if (e.kind == host::PresentKind::Revive && e.aux == m.own_slot && m.own_slot != 0xFF) {
			own_revive = true;
		}
	}
	if (own_revive) {
		m.revive_seen_s = now_s;
	}

	if (r_game.alive && (f.own_curr.life != m.own_life_seen || !m.was_alive)) {
		m.own_life_seen = f.own_curr.life;
		m.spawned_this_round = true;
		++m.own_spawns;
		// STAND-IN: a new life within 2 s of the own Revive event is the revive. Settle: a note on when a revived life
		// reaches the client.
		m.life_revived = m.revive_seen_s >= 0.0 && now_s - m.revive_seen_s < 2.0;
		if (m.deploy.armed && !m.life_revived) {
			++m.deploys;
			m.kit_check_kit = m.deploy.kit;
			m.kit_check_until_s = now_s + 1.0;
		}
		tdm_deploy_spawned(m.deploy);
		m.own_death_s = -1.0;
		m.view_valid = false;
		m.death_view_pending = false;
		m.death_view_end = true;
	}
	m.was_alive = r_game.alive;
	if (m.kit_check_kit != 0xFF && r_game.alive) {
		if (f.own_kit == m.kit_check_kit) {
			m.kit_check_kit = 0xFF;
		} else if (now_s >= m.kit_check_until_s) {
			++m.deploy_kit_mismatch;
			UtilityFunctions::print(to_godot(std::string("[tdm] deployed kit ") + host::kit_role_name(host::KitRole(std::min<uint8_t>(f.own_kit, 3))) + ", requested " +
					host::kit_role_name(host::KitRole(std::min<uint8_t>(m.kit_check_kit, 3)))));
			m.kit_check_kit = 0xFF;
		}
	}

	if (f.match_valid) {
		const bool over = f.match.phase == net::MatchPhase::RoundOver || f.match.phase == net::MatchPhase::Restarting;
		if ((m.last_phase == net::MatchPhase::RoundOver || m.last_phase == net::MatchPhase::Restarting) && !over) {
			m.spawned_this_round = false;
			m.own_death_s = -1.0;
			if (r_game.settings != nullptr) {
				r_game.settings->begin_level();
			}
		}
		if (f.match.phase != m.last_phase) {
			print_match(f.match);
		}
		m.last_phase = f.match.phase;
		m.round_end = over;
	}
	if (!m.options.deploy_screen) {
		m.spawn_screen = false;
		m.can_deploy = false;
		r_mapper.set_spawn_screen(false);
		return;
	}

	TdmScreenInput si;
	si.match_valid = f.match_valid;
	si.phase = f.match.phase;
	si.own_alive = r_game.alive;
	si.own_unspawned = f.own_unspawned;
	const std::shared_ptr<const host::SharedLevel> death_level = shared_level();
	const double spawn_screens_s =
			death_level != nullptr && death_level->death != nullptr ? double(death_level->death->spawn_screens_s) : 0.0;
	si.kill_card_up = m.own_death_s >= 0.0 && now_s - m.own_death_s < spawn_screens_s;
	m.spawn_screen = tdm_spawn_screen_up(si);
	r_mapper.set_spawn_screen(m.spawn_screen);
	m.can_deploy = tdm_can_deploy(f.match_valid, f.match, f.newest_tick, f.own_respawn_tick);
	if (const int k = r_mapper.take_kit(); k >= 0 && k < int(host::kKitCount)) {
		m.spawn_kit = uint8_t(k);
	}
	if (const uint32_t k = r_mapper.take_kit_presses(); k > 0) {
		m.spawn_kit = uint8_t((m.spawn_kit + k) % host::kKitCount);
	}
	if (const std::optional<DeployPick> pick = m.deploy_screens.take_pick()) {
		const std::shared_ptr<const host::SharedLevel> level = shared_level();
		if (level != nullptr && level->gunplay != nullptr && r_game.gunplay != nullptr && pick->kit < host::kKitCount) {
			bf3::core::Result<net::LoadoutRequest> q = deploy_loadout_request(*pick, level->gunplay->loadouts,
					r_game.gunplay->kits, m.own_team, m.own_loadout_choices()[pick->kit]);
			if (q) {
				client_->send_loadout_request(*q);
				++m.loadout_requests_sent;
				if (const bf3::core::Result<host::Loadout> l = host::resolve_loadout(level->gunplay->loadouts,
							r_game.gunplay->kits, m.own_team, pick->kit, m.own_loadout_choices()[pick->kit])) {
					r_game.want_catalog_weapons(l->defs);
				}
			} else {
				UtilityFunctions::print(to_godot("[tdm] loadout pick refused: " + q.error().message));
			}
		}
	}
	send_squad_requests(m, *client_);
	if (r_mapper.take_team_presses() > 0) {
		UtilityFunctions::print("[tdm] T: the teams are AutoTeam's in TDM");
	}
	if (m.deploy_click) {
		if (m.spawn_screen && m.can_deploy) {
			m.deploy.armed = true;
		}
		m.deploy_click = false;
	}
	if (m.deploy.armed) {
		m.deploy.kit = m.spawn_kit;
	}
	if (tdm_deploy_step(m.deploy, m.spawn_screen, m.can_deploy, f.newest_tick)) {
		client_->send_spawn_request(
				m.deploy.kit, tdm_spawn_choice(r_game.hud_model, f, m.own_slot, shared_level().get()));
		++m.spawn_requests_sent;
		m.last_request_tick = f.newest_tick;
		if (m.deploy.resends == 0) {
			UtilityFunctions::print(to_godot(std::string("[tdm] deploy: ") + host::kit_role_name(host::KitRole(m.deploy.kit)) + " (server tick " +
					std::to_string(f.newest_tick) + ")"));
		}
	}
}

bool Bf3LevelSession::tdm_frame(uint64_t p_now_ns, [[maybe_unused]] double p_delta, Camera3D *p_camera, bool p_free_camera) {
	GameState &r_game = *game_;
	const host::PresentationFrame &f = *frame_;
	if (TdmPreview &p = r_game.tdm_preview; p.on && f.match_valid) {
		const net::MatchState &l = p.last;
		if (!p.have_match || f.match.phase != l.phase || f.match.kills != l.kills || f.match.kill_limit != l.kill_limit || f.match.winner != l.winner) {
			p.have_match = true;
			p.last = f.match;
			print_match(f.match);
		}
	}
	if (!r_game.tdm) {
		return false;
	}
	TdmState &m = *r_game.tdm;
	const double now_s = double(p_now_ns) * 1e-9;
	using bf3::core::ms_since;
	if (!m.built) {
		const std::shared_ptr<const host::SharedLevel> level = shared_level();
		build_tdm_ui(r_game, m, headless_, level != nullptr ? level->death.get() : nullptr,
				level != nullptr ? level->cameras.get() : nullptr,
				level != nullptr ? level->killer_camera.get() : nullptr);
	}
	InputMapper &mapper = mapper_;
	m.scoreboard_held = mapper.scoreboard_held();

	auto t0 = std::chrono::steady_clock::now();
	if (client_ != nullptr) {
		client_->take_logic(m.logic_feed);
	}
	const std::shared_ptr<const host::SharedLevel> voice_level = shared_level();
	tick_native_flow(r_game, m, f, level_id(), mode_id(), now_s, voice_level.get());
	m.logic_feed.events.clear();
	if (tdm_menu_frame(now_s)) {
		return true;
	}
	{
		host::HudFeedInput in;
		in.kill_screen_up = native_kill_screen_up(m);
		in.in_menu = m.native_menu != nullptr && m.native_menu->in_menu();
		in.weapon = r_game.weapon;
		in.alive = r_game.alive;
		in.health = f.own_curr.health;
		in.pose = f.own_curr.pose;
		in.now_s = now_s;
		in.tdm = true;
		in.match_valid = f.match_valid;
		in.match = f.match;
		in.rules_flags = assigned_rules_.value_or(uint8_t(0));
		in.players = std::span<const net::PlayerRow>(f.players.data(), std::min<size_t>(f.player_count, f.players.size()));
		in.own_slot = m.own_slot;
		in.own_team = m.own_team;
		in.own_position = f.own_curr.position;
		std::array<host::PresentedSoldier, net::kMaxSlots> tdm_others{};
		const size_t tdm_other_count = host::present_others(f, p_now_ns, tdm_others);
		in.others = std::span<const host::PresentedSoldier>(tdm_others.data(), tdm_other_count);
		in.server_tick = f.newest_tick;
		in.own_respawn_tick = f.own_respawn_tick;
		in.own_revive_until = f.own_revive_until;
		in.own_unspawned = f.own_unspawned;
		in.spawned_this_round = m.spawned_this_round;
		in.spawn_kit = m.spawn_kit;
		in.scoreboard_held = m.scoreboard_held;
		in.kits = r_game.gunplay != nullptr ? &r_game.gunplay->kits : nullptr;
		in.kill_card_source = m.kill_card_source;
		const std::shared_ptr<const host::SharedLevel> level = shared_level();
		if (level != nullptr && level->tdm_tuning != nullptr) {
			in.score_kill = level->tdm_tuning->score_kill;
			in.score_headshot = level->tdm_tuning->score_headshot;
		}
		in.eor = level != nullptr ? level->eor.get() : nullptr;
		in.death = level != nullptr ? level->death.get() : nullptr;
		in.loadouts = level != nullptr && level->gunplay != nullptr ? &level->gunplay->loadouts : nullptr;
		in.loadout_choices = m.own_loadout_choices();
		in.game_mode = level != nullptr ? std::string_view(level->mode) : std::string_view();
		in.level_name_sid_hash = level != nullptr && !level->level_name_sid.empty()
				? bf3::core::ui::text_hash(level->level_name_sid)
				: 0u;
		in.spawners = level != nullptr ? std::span<const bf3::core::level::CharacterSpawnerDef>(level->spawners)
									   : std::span<const bf3::core::level::CharacterSpawnerDef>();
		in.conquest_valid = f.conquest_valid;
		in.conquest = f.conquest;
		in.conquest_params =
				level != nullptr && level->logic_natives != nullptr ? level->logic_natives->conquest.get() : nullptr;
		in.logic_messages = m.native_flow != nullptr && m.native_flow->session() != nullptr
				? &m.native_flow->session()->message_entities()
				: nullptr;
		in.vehicles = std::span<const host::PresentedVehicle>(f.vehicles.data(), f.vehicle_count);
		in.level_vehicles = level != nullptr ? level->vehicles.get() : nullptr;
		in.vehicle_camera = r_game.vehicle_camera;
		in.seat_weapon = f.own_seat_weapon;
		host::fill_hud_tdm(in, r_game.events, r_game.hud_static, m.tdm_state, r_game.hud_model);
		VehicleHudStepInput vin;
		vin.vehicles = in.vehicles;
		vin.level = in.level_vehicles;
		vin.own_slot = m.own_slot;
		vin.alive = r_game.alive;
		vin.camera = r_game.vehicle_camera;
		vin.alternate_view = r_game.vehicle_alternate_view;
		m.vehicle_hud.step(m.native_flow != nullptr ? m.native_flow->session() : nullptr, tdm_ui_screens(m), vin);
		if (!m.options.deploy_screen) {
			r_game.hud_model.spawn_screen.visible = false;
		}
		if (r_game.native_hud != nullptr) {
			r_game.native_hud->set_logic_messages(&m.tdm_state.logic_messages);
			r_game.native_hud->set_model(r_game.hud_model);
		}
	}
	m.kill_card_source = host::HudKillCardSource();
	if (client_ != nullptr && p_camera != nullptr && !p_free_camera) {
		const std::shared_ptr<const host::SharedLevel> level = shared_level();
		const Transform3D eye = p_camera->get_global_transform();
		const Vector3 view = -eye.basis.get_column(2);
		CommoFrameInput ci;
		ci.frame = &f;
		ci.now_ns = p_now_ns;
		ci.now_s = now_s;
		ci.dt = float(p_delta);
		ci.held = mapper.spot_held();
		ci.own_slot = m.own_slot;
		ci.own_team = m.own_team;
		ci.alive = r_game.alive;
		ci.eye = { eye.origin.x, eye.origin.y, eye.origin.z };
		ci.view = { view.x, view.y, view.z };
		ci.gunplay = level != nullptr ? level->gunplay.get() : nullptr;
		ci.level = level != nullptr ? level->vehicles.get() : nullptr;
		ci.world = collision_world();
		const SeatSpotting seat_spotting =
				seat_spotting_of(f, level != nullptr ? level->vehicles.get() : nullptr, m.own_slot);
		ci.seat_spotting = seat_spotting.scalars;
		ci.seat_key = seat_spotting.key;
		std::vector<host::FocusCandidate> focus;
		if (level != nullptr && level->logic_natives != nullptr && level->logic_natives->conquest != nullptr) {
			for (const sim::logic::ConquestPointData &p : level->logic_natives->conquest->points) {
				// INFERRED: a flag marker's aim point is its capture point's position (notes R13-SO-a A4: the attached
				// entity's bounding-box centre). Settle: the capture point entity's bounds.
				focus.push_back({ p.params.position, sim::logic::pickable_focus_point(p.params.focus) });
			}
		}
		ci.focus_points = focus;
		const CommoFrameOutput co = m.commo.update(ci);
		if (co.spot) {
			client_->send_spot_request(*co.spot);
		}
		if (co.order) {
			client_->send_order_request(*co.order);
		}
		if (co.focus) {
			client_->send_focus_point_request(*co.focus);
		}
		mapper.set_rose_open(m.commo.rose_open());
		if (r_game.native_hud != nullptr) {
			NativeRoseState rs;
			rs.open = m.commo.rose_open();
			rs.cursor = Vector2(mapper.rose_x(), mapper.rose_y());
			rs.alive = r_game.alive;
			for (size_t i = 0; i < std::min<size_t>(f.player_count, f.players.size()); ++i) {
				rs.leader = rs.leader || (f.players[i].slot == m.own_slot && f.players[i].leader);
			}
			r_game.native_hud->set_commo_rose(rs);
			if (const NativeRose *rose = r_game.native_hud->rose(); rose != nullptr && rose->shown()) {
				m.commo.select(rose_command(rose->selected_entry(), rs.in_vehicle));
			}
		}
	}
	step_native_screens(r_game, m, this, level_id());
	m.ms_tdm_hud = ms_since(t0);
#if OPENBF3_BUILD_CHECKS
	Bf3UiScreens *screens = tdm_ui_screens(m);
	if (m.native_screens_check && screens != nullptr && m.native_flow != nullptr && !m.finished) {
		if (m.native_check == nullptr) {
			m.native_check = std::unique_ptr<NativeScreensCheck, void (*)(NativeScreensCheck *)>(
					new NativeScreensCheck(), &delete_part<NativeScreensCheck>);
		}
		NativeScreensCheckIo io;
		io.press = [this](Key p_key, bool p_pressed) { scripted_ui_key(p_key, p_pressed); };
		io.suicide = [this] {
			if (host::ClientSession *c = client()) {
				c->send_suicide_request();
			}
		};
		io.revive = [this] {
			if (host::ClientSession *c = client()) {
				net::DebugRequest q;
				q.kind = net::DebugKind::Revive;
				c->send_debug(q);
			}
		};
		const std::shared_ptr<const host::SharedLevel> check_level = shared_level();
		io.death = check_level != nullptr && check_level->death != nullptr ? *check_level->death
																		   : bf3::core::gameplay::DeathTimeline{};
		if (m.native_check->frame(*screens, *m.native_flow, now_s, io)) {
			m.finished = true;
			UtilityFunctions::print(to_godot(m.native_check->report()));
			finish(m.native_check->exit_code());
			return true;
		}
	}
	if (m.deploy_check && screens != nullptr && m.native_following && !m.finished) {
		if (m.deploy_run == nullptr) {
			DeployCheckPhase phase = DeployCheckPhase::Loadout;
			if (!parse_deploy_check_phase(user_arg_value("deploy-phase"), phase)) {
				UtilityFunctions::print(to_godot("[deploy] bad --deploy-phase=" + user_arg_value("deploy-phase") +
						": loadout, gadget, squad, scope or optic"));
				m.finished = true;
				finish(2);
				return true;
			}
			m.deploy_run = std::unique_ptr<DeployCheck, void (*)(DeployCheck *)>(
					new DeployCheck(user_arg_value("deploy-shots"), phase, user_arg_value("deploy-optic")),
					&delete_part<DeployCheck>);
		}
		DeployCheckIo io;
		io.press = [this](Key p_key, bool p_pressed) { scripted_ui_key(p_key, p_pressed); };
		io.move = [this](Vector2 p_at) {
			Ref<InputEventMouseMotion> e;
			e.instantiate();
			e->set_position(p_at);
			e->set_global_position(p_at);
			tdm_ui_input(e);
		};
		io.click = [this](Vector2 p_at, bool p_pressed) {
			Ref<InputEventMouseButton> e;
			e.instantiate();
			e->set_position(p_at);
			e->set_global_position(p_at);
			e->set_button_index(MOUSE_BUTTON_LEFT);
			e->set_pressed(p_pressed);
			tdm_ui_input(e);
		};
		io.suicide = [this] {
			if (host::ClientSession *c = client()) {
				c->send_suicide_request();
			}
		};
		io.hold_scoreboard = [this](bool p_held) { mapper_.script_hold(InputMapper::TdmAction::Scoreboard, p_held); };
		io.kit_key = [this](uint8_t p_kit) {
			mapper_.script_press(InputMapper::TdmAction(uint8_t(InputMapper::TdmAction::Kit1) + p_kit));
		};
		io.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		io.hold_fire = [this](bool p_held) { mapper_.script_hold(InputMapper::WeaponAction::Fire, p_held); };
		io.hold_zoom = [this](bool p_held) { mapper_.script_hold(InputMapper::WeaponAction::Ads, p_held); };
		io.extra_loadout = [this](const bf3::net::LoadoutRequest &p_request) {
			if (extra_client_ != nullptr) {
				extra_client_->send_loadout_request(p_request);
			}
		};
		io.extra_spawn = [this](uint8_t p_kit) {
			if (extra_client_ != nullptr) {
				extra_client_->send_spawn_request(p_kit);
			}
		};
		io.join = [this](std::string *r_error) { return join_extra_client(r_error); };
		io.frame = [this] { return get_viewport()->get_texture()->get_image(); };
		io.state = [this, &r_game, &m, &f, screens] {
			DeployCheckState s;
			s.concepts_found = screens->stats().concepts_found;
			s.alive = r_game.alive;
			s.own_spawns = m.own_spawns;
			s.own_deaths = m.own_deaths;
			s.spawn_kit = m.spawn_kit;
			s.own_kit = f.own_kit;
			s.time_to_respawn = r_game.hud_model.spawn_logic.time_to_respawn;
			s.spawn_actions = m.deploy_screens.stats().spawn_actions;
			s.kits_from_flow = m.deploy_screens.stats().kits_from_flow;
			s.glitches = m.deploy_screens.stats().glitches;
			s.dim_outs = m.deploy_screens.stats().dim_outs;
			s.picks_from_flow = m.deploy_screens.stats().picks_from_flow;
			s.loadout_requests = m.loadout_requests_sent;
			const bf3::core::ui::HudCustomization &c = r_game.hud_model.customization;
			const bf3::core::ui::HudItemList &primaries = c.kit_grid_data[0];
			s.primary_count = std::min<uint32_t>(primaries.count, uint32_t(s.primary_items.size()));
			s.primary_selected = c.kit_grid_selected[0];
			for (size_t i = 0; i < s.primary_count; ++i) {
				s.primary_items[i] = primaries.items[i].item_id;
			}
			s.chosen_primary = c.kit_primary_weapon.item_id;
			const std::array<std::pair<const bf3::core::ui::HudItemList *, int16_t>, 3> lists{
				{ { &c.kit_grid_data[3], c.kit_grid_selected[3] }, { &c.accessory_grid[0], c.accessory_selected[0] },
						{ &c.accessory_grid[2], c.accessory_selected[2] } }
			};
			const std::array<uint32_t, 3> chosen{ c.kit_gadget2.item_id, c.weapon_accessory1.item_id,
				c.weapon_accessory3.item_id };
			for (size_t l = 0; l < lists.size(); ++l) {
				DeployCheckList &out = s.lists[l];
				out.count = std::min<uint32_t>(lists[l].first->count, uint32_t(out.items.size()));
				out.selected = lists[l].second;
				for (size_t i = 0; i < out.count; ++i) {
					out.items[i] = lists[l].first->items[i].item_id;
				}
				out.chosen = chosen[l];
			}
			const size_t primary = size_t(bf3::core::gameplay::WeaponSlot::Primary);
			if (const host::HudStaticRow *row = f.own_weapons_valid
							? r_game.hud_static.row(f.own_weapons_curr.slots[primary].def)
							: nullptr) {
				s.spawned_primary = row->item_id;
				const uint16_t def = f.own_weapons_curr.slots[primary].def;
				const bf3::fx::FireEffectTable *fire = r_game.fx != nullptr ? r_game.fx->fire_effects() : nullptr;
				s.spawned_primary_fire_fx =
						fire != nullptr && def < fire->defs.size() && !fire->defs[def].first_person.empty();
				s.spawned_primary_audio = r_game.audio != nullptr && r_game.audio->weapon_bound(def);
			}
			for (size_t slot = 0; f.own_weapons_valid && slot < s.spawned_items.size(); ++slot) {
				s.spawned_defs[slot] = f.own_weapons_curr.slots[slot].def;
				if (const host::HudStaticRow *row = r_game.hud_static.row(f.own_weapons_curr.slots[slot].def)) {
					s.spawned_items[slot] = row->item_id;
				}
			}
			const std::shared_ptr<const host::SharedLevel> kit_level = shared_level();
			if (const host::LoadoutKit *kit = kit_level != nullptr && kit_level->gunplay != nullptr
							? kit_level->gunplay->loadouts.kit(m.own_team, m.spawn_kit)
							: nullptr) {
				for (const std::vector<host::LoadoutItem> &items : kit->slots) {
					for (const host::LoadoutItem &item : items) {
						if (item.identifier == c.kit_gadget2.item_id) {
							s.chosen_gadget2_def = item.def;
							s.chosen_gadget2_unlock = item.unlock;
						}
					}
				}
			}
			if (const Bf3UiPostProcess *post = Bf3UiPostProcess::current()) {
				s.glitch_triggers = post->stats().glitch_triggers;
				s.glitch_power = post->stats().last_trigger_power;
			}
			const std::shared_ptr<const host::SharedLevel> fire_level = shared_level();
			fill_deploy_fire_state(s, r_game, f, fire_level.get(), extra_client_.get(), cameras_.first_person());
			if (const Camera3D *eye = cameras_.first_person()) {
				s.camera_fov = float(eye->get_fov());
			}
			return s;
		};
		if (m.deploy_run->frame(*screens, now_s, io)) {
			m.finished = true;
			UtilityFunctions::print(to_godot(m.deploy_run->report()));
			finish(m.deploy_run->exit_code());
			return true;
		}
	}
	if (m.squad_team != nullptr && screens != nullptr && m.native_following && !m.finished) {
		SquadTeamCheckIo io;
		io.press = [this](Key p_key, bool p_pressed) { scripted_ui_key(p_key, p_pressed); };
		io.move = [this](Vector2 p_at) {
			Ref<InputEventMouseMotion> e;
			e.instantiate();
			e->set_position(p_at);
			e->set_global_position(p_at);
			tdm_ui_input(e);
		};
		io.click = [this](Vector2 p_at, bool p_pressed) {
			Ref<InputEventMouseButton> e;
			e.instantiate();
			e->set_position(p_at);
			e->set_global_position(p_at);
			e->set_button_index(MOUSE_BUTTON_LEFT);
			e->set_pressed(p_pressed);
			tdm_ui_input(e);
		};
		io.join_extra = [this](std::string *r_error) { return join_extra_client(r_error); };
		io.extra_request = [this](const net::SquadRequest &p_request) {
			if (extra_client_ != nullptr) {
				extra_client_->send_squad_request(p_request);
			}
		};
		io.own_request = [&m](const net::SquadRequest &p_request) { queue_squad_request(m, p_request); };
		io.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		io.players =
				std::span<const net::PlayerRow>(f.players.data(), std::min<size_t>(f.player_count, f.players.size()));
		io.own_slot = m.own_slot;
		io.names = &m.squad_names;
		io.squad_data = [&m](int32_t p_key) {
			const std::optional<std::string> v = m.native_flow != nullptr && m.native_flow->session() != nullptr
					? m.native_flow->session()->data(bf3::core::ui::kUiSquadCompPartition, p_key)
					: std::nullopt;
			return v.value_or(std::string("unset"));
		};
		if (m.squad_team->frame(*screens, now_s, io)) {
			m.finished = true;
			UtilityFunctions::print(to_godot(m.squad_team->report()));
			finish(m.squad_team->exit_code());
			return true;
		}
	}
	if (m.hitreg_shots > 0 && !m.finished) {
		const std::shared_ptr<const host::SharedLevel> duel_level = shared_level();
		if (m.hitreg == nullptr && duel_level != nullptr) {
			const bf3::core::Result<host::DuelSite> site = host::duel_site(*duel_level);
			if (!site) {
				UtilityFunctions::print(to_godot("[hitreg] failed: " + site.error().message));
				m.finished = true;
				finish(1);
				return true;
			}
			UtilityFunctions::print(
					to_godot(bf3::core::fmt("[hitreg] %u shots from (%.2f, %.2f, %.2f) yaw %u at %s on the lane "
											"%.0f m ahead",
							m.hitreg_shots, double(site->shooter[0]), double(site->shooter[1]),
							double(site->shooter[2]), unsigned(site->shooter_yaw),
							m.hitreg_target.empty() ? "the first other" : ("'" + m.hitreg_target + "'").c_str(),
							double(site->distance))));
			m.hitreg = std::unique_ptr<host::DuelShooter, void (*)(host::DuelShooter *)>(
					new host::DuelShooter(*site, m.hitreg_shots, m.hitreg_target), &delete_part<host::DuelShooter>);
		}
		if (m.hitreg != nullptr) {
			host::DuelShooterIo io;
			io.deploy = [&m] { m.deploy_click = true; };
			io.debug = [this](const net::DebugRequest &p_request) {
				if (host::ClientSession *c = client()) {
					c->send_debug(p_request);
				}
			};
			io.view = [this](float p_yaw, float p_pitch) { mapper_.script_view(p_yaw, p_pitch); };
			io.fire = [this] { mapper_.script_press(InputMapper::WeaponAction::Fire); };
			io.hold_zoom = [this](bool p_held) { mapper_.script_hold(InputMapper::WeaponAction::Ads, p_held); };
			const host::DuelPhase phase = m.hitreg->frame(now_s, p_now_ns, f, r_game.alive, io);
			if (phase == host::DuelPhase::Done || phase == host::DuelPhase::Failed) {
				m.finished = true;
				UtilityFunctions::print(to_godot("[hitreg] " + m.hitreg->report(f.stats)));
				finish(phase == host::DuelPhase::Done ? 0 : 1);
				return true;
			}
		}
	}
	if (m.squad_join != nullptr && !m.finished) {
		host::SquadJoinView view;
		view.players =
				std::span<const net::PlayerRow>(f.players.data(), std::min<size_t>(f.player_count, f.players.size()));
		view.own_slot = m.own_slot;
		view.own_alive = r_game.alive;
		view.own_life = f.own_curr.life;
		view.own_position = f.own_curr.position;
		sim::Vec3 mate{};
		const int mate_slot = m.squad_join->mate_slot();
		if (mate_slot >= 0 && presented_position(f, p_now_ns, uint8_t(mate_slot), mate)) {
			view.mate_position = mate;
		}
		view.can_deploy = m.spawn_screen && m.can_deploy;
		view.round_over = f.match_valid && f.match.phase == net::MatchPhase::RoundOver;
		host::SquadJoinIo io;
		io.request = [&m](const net::SquadRequest &p_request) { queue_squad_request(m, p_request); };
		io.deploy_on = [&m, &r_game](uint8_t p_slot) { return deploy_on_squad_mate(m, r_game.hud_model, p_slot); };
		const host::SquadJoinPhase phase = m.squad_join->frame(now_s, view, io);
		if (phase == host::SquadJoinPhase::Done || phase == host::SquadJoinPhase::Failed) {
			m.finished = true;
			UtilityFunctions::print(to_godot("[squads] " + m.squad_join->report()));
			finish(phase == host::SquadJoinPhase::Done ? 0 : 1);
			return true;
		}
	}
	// WHY: the check compares Godot's Master bus with the game mixer, so it starts once the loading music's own player
	// has faded out.
	if (m.audio_ingame_on && r_game.audio != nullptr && !m.finished && !loading_music_.playing()) {
		if (m.audio_ingame == nullptr) {
			AudioIngamePhase phase = AudioIngamePhase::Mix;
			if (!parse_audio_ingame_phase(user_arg_value("audio-ingame-phase"), phase)) {
				UtilityFunctions::print(to_godot("[audio-ingame] bad --audio-ingame-phase=" +
						user_arg_value("audio-ingame-phase") + ": mix, pool, steps, flyby, breath, casing or shake"));
				m.finished = true;
				finish(2);
				return true;
			}
			m.audio_ingame = std::unique_ptr<AudioIngameCheck, void (*)(AudioIngameCheck *)>(
					new AudioIngameCheck(user_arg_value("audio-ingame-check"),
							std::atof(user_arg_value("audio-ingame-seconds").c_str()), phase),
					&delete_part<AudioIngameCheck>);
			if (phase == AudioIngamePhase::Steps || phase == AudioIngamePhase::Breath) {
				mapper_.set_scripted(true);
			}
		}
		AudioIngameIo io;
		io.alive = r_game.alive;
		io.time_to_respawn = r_game.hud_model.spawn_logic.time_to_respawn;
		io.hold_fire = [this](bool p_held) { mapper_.script_hold(InputMapper::WeaponAction::Fire, p_held); };
		io.reload = [this] { mapper_.script_press(InputMapper::WeaponAction::Reload); };
		io.grenade = [this] { mapper_.script_press(InputMapper::WeaponAction::Grenade); };
		io.pick_primary = [this, &r_game, &m](std::span<const std::string> p_sounds) -> std::string {
			const std::shared_ptr<const host::SharedLevel> level = shared_level();
			const host::LoadoutKit *kit = level != nullptr && level->gunplay != nullptr
					? level->gunplay->loadouts.kit(m.own_team, m.spawn_kit)
					: nullptr;
			if (kit == nullptr || r_game.gunplay == nullptr) {
				return {};
			}
			const host::LoadoutItem *best = nullptr;
			double best_interval = 0.0;
			for (const host::LoadoutItem &item : kit->slots[size_t(core::gameplay::WeaponSlot::Primary)]) {
				if (item.def >= level->gunplay->defs.size() ||
						std::find(p_sounds.begin(), p_sounds.end(), level->gunplay->defs[item.def].sound) ==
								p_sounds.end()) {
					continue;
				}
				const double interval = core::gameplay::shot_interval(level->gunplay->defs[item.def].fire);
				if (best == nullptr || interval < best_interval) {
					best = &item;
					best_interval = interval;
				}
			}
			if (best == nullptr) {
				return {};
			}
			DeployPick pick;
			pick.kit = m.spawn_kit;
			pick.slot = uint8_t(host::LoadoutKitItem::Primary);
			pick.item = best->identifier;
			const bf3::core::Result<net::LoadoutRequest> q = deploy_loadout_request(pick, level->gunplay->loadouts,
					r_game.gunplay->kits, m.own_team, m.own_loadout_choices()[pick.kit]);
			if (!q) {
				return {};
			}
			client_->send_loadout_request(*q);
			if (const bf3::core::Result<host::Loadout> l = host::resolve_loadout(level->gunplay->loadouts,
						r_game.gunplay->kits, m.own_team, pick.kit, m.own_loadout_choices()[pick.kit])) {
				r_game.want_catalog_weapons(l->defs);
			}
			return best->unlock + core::fmt(" (%.3f s a shot)", best_interval);
		};
		io.deploy = [this] {
			scripted_ui_key(KEY_ENTER, true);
			scripted_ui_key(KEY_ENTER, false);
		};
		io.view = [this](float p_yaw, float p_pitch) { mapper_.script_view(p_yaw, p_pitch); };
		io.yaw = [this] { return mapper_.view().yaw; };
		io.move = [this](bool p_forward, bool p_sprint) {
			mapper_.script_hold(InputAction::Forward, p_forward);
			mapper_.script_hold(InputAction::Sprint, p_sprint);
		};
		io.clearance = [this](float p_yaw) {
			const sim::CollisionWorld *world = collision_world();
			const std::shared_ptr<const host::SharedLevel> level = shared_level();
			return world != nullptr && level != nullptr
					? audio_ingame_clearance(*world, level->motor, frame_->own_curr.position, p_yaw)
					: 0.0f;
		};
		io.open_spot = [this]() -> std::optional<AudioIngameSpot> {
			const sim::CollisionWorld *world = collision_world();
			const std::shared_ptr<const host::SharedLevel> level = shared_level();
			return world != nullptr && level != nullptr ? audio_ingame_open_spot(*world, level->motor, level->spawns)
														: std::nullopt;
		};
		io.locomotion = [&r_game]() -> std::optional<bf3::anim::VmLocomotion> {
			const Bf3Viewmodel *vm = r_game.own_viewmodel();
			const bf3::render::ViewmodelItem *item = vm != nullptr ? vm->current_item() : nullptr;
			return item != nullptr ? std::optional<bf3::anim::VmLocomotion>(bf3::render::viewmodel_locomotion(*item))
								   : std::nullopt;
		};
		io.teleport = [this](const AudioIngameSpot &p_spot) {
			if (client_ == nullptr) {
				return;
			}
			net::DebugRequest q;
			q.kind = net::DebugKind::Teleport;
			q.position = p_spot.feet;
			q.yaw = sim::quantize_yaw(p_spot.yaw);
			client_->send_debug(q);
		};
		io.revive = [this] {
			if (client_ != nullptr) {
				net::DebugRequest q;
				q.kind = net::DebugKind::Revive;
				client_->send_debug(q);
			}
		};
		io.fight_spot = [this, &r_game, &m, p_now_ns]() -> std::optional<AudioIngameSpot> {
			std::array<host::PresentedSoldier, net::kMaxSlots> others{};
			const size_t n = frame_->valid ? host::present_others(*frame_, p_now_ns, others) : 0;
			return audio_ingame_fight_spot(std::span<const host::PresentedSoldier>(others.data(), n), r_game.slot_team,
					m.own_team, frame_->own_curr.position);
		};
		io.jump = [this] { mapper_.script_press(InputAction::Jump); };
		io.suicide = [this] {
			if (host::ClientSession *c = client()) {
				c->send_suicide_request();
			}
		};
		io.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		io.inject = [&r_game](const host::PresentEvent &p_event) { r_game.scripted_events.push_back(p_event); };
		io.shake.presented = r_game.shake_presented;
		io.shake.applied = r_game.shake_applied;
		io.shake.camera = r_game.shake_seen;
		io.feet = frame_->own_curr.position;
		io.own_mode = frame_->own_curr.mode;
		io.own_slot = m.own_slot;
		if (m.audio_ingame->frame(now_s, *r_game.audio, io)) {
			m.finished = true;
			UtilityFunctions::print(to_godot(m.audio_ingame->report()));
			finish(m.audio_ingame->exit_code());
			return true;
		}
	}
	if (m.loading_screen_check && screens != nullptr && m.native_flow != nullptr && !m.finished) {
		if (m.loading_check == nullptr) {
			m.loading_check = std::unique_ptr<LoadingScreenCheck, void (*)(LoadingScreenCheck *)>(
					new LoadingScreenCheck(user_arg_value("loading-shots")), &delete_part<LoadingScreenCheck>);
		}
		LoadingScreenCheckIo io;
		io.press = [this](Key p_key, bool p_pressed) { scripted_ui_key(p_key, p_pressed); };
		io.reopen = [this] { loading_.attach(this, level_, mode_, seed_); };
		io.close = [this, now_s] { loading_.remove(now_s); };
		io.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		io.captured = [this] { return mapper_.captured(); };
		io.ready_s = double(timings_.ready_us) / 1e6;
		io.done_s = double(timings_.done_us) / 1e6;
		if (m.loading_check->frame(loading_, *screens, *m.native_flow, now_s, io)) {
			m.finished = true;
			UtilityFunctions::print(to_godot(m.loading_check->report()));
			finish(m.loading_check->exit_code());
			return true;
		}
	}
	if (m.overlay_check && screens != nullptr && m.native_following && !m.finished) {
		if (m.overlay_run == nullptr) {
			m.overlay_run = std::unique_ptr<OverlayCheck, void (*)(OverlayCheck *)>(
					new OverlayCheck(user_arg_value("overlay-shots")), &delete_part<OverlayCheck>);
		}
		OverlayCheckIo io;
		io.press = [this](Key p_key, bool p_pressed) { scripted_ui_key(p_key, p_pressed); };
		io.join = [this](std::string *r_error) { return join_extra_client(r_error); };
		io.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		if (m.overlay_run->frame(*screens, f, now_s, io)) {
			m.finished = true;
			UtilityFunctions::print(to_godot(m.overlay_run->report()));
			finish(m.overlay_run->exit_code());
			return true;
		}
	}
	if (m.eor_check_on && screens != nullptr && m.native_eor != nullptr && !m.finished) {
		if (m.eor_check == nullptr) {
			m.eor_check = std::unique_ptr<EorCheck, void (*)(EorCheck *)>(
					new EorCheck(user_arg_value("eor-shots")), &delete_part<EorCheck>);
		}
		EorCheckIo io;
		io.shot = [this](const std::string &p_path) { return save_screenshot(p_path); };
		io.capture = [this] { return get_viewport()->get_texture()->get_image(); };
		if (const Bf3UiPostProcess *post = Bf3UiPostProcess::current()) {
			io.ui_dim = post->dim_visibility();
			io.ui_glitch = post->glitch_power();
		}
		const std::shared_ptr<const host::SharedLevel> eor_level = shared_level();
		io.eor = eor_level != nullptr && eor_level->eor != nullptr ? *eor_level->eor
																   : bf3::core::gameplay::EorTimeline{};
		const Bf3Viewmodel *presented_vm = r_game.own_viewmodel();
		io.own_viewmodel_presented = presented_vm != nullptr && presented_vm->is_visible() && presented_vm->item() >= 0;
		io.press = [this](Key p_key, bool p_pressed) { scripted_ui_key(p_key, p_pressed); };
		io.camera_data = eor_level != nullptr ? eor_level->eor_camera : std::nullopt;
		io.eor_camera = m.eor_camera.get();
		io.flash = m.eor_flash.get();
		io.camera = p_camera;
		if (r_game.settings != nullptr) {
			FovRoundView view;
			const Camera3D *eye = cameras_.first_person();
			const Bf3Viewmodel *vm = r_game.own_viewmodel();
			const bool play_camera = eye != nullptr && eye->is_current() && !p_free_camera &&
					(m.eor_camera == nullptr || !m.eor_camera->active());
			view.hip = play_camera && r_game.alive && vm != nullptr && vm->is_visible() && vm->item() >= 0 &&
					vm->ads_params().can_zoom && vm->ads().fov_progress == 0.0f;
			view.round_over = m.round_end;
			view.camera_fov = eye != nullptr ? float(eye->get_fov()) : 0.0f;
			if (m.fov_round == nullptr) {
				m.fov_round = std::unique_ptr<FovRoundCheck, void (*)(FovRoundCheck *)>(
						new FovRoundCheck(), &delete_part<FovRoundCheck>);
			}
			m.fov_round->frame(*r_game.settings, view);
		}
		if (m.eor_check->frame(*screens, m.native_flow != nullptr ? m.native_flow->session() : nullptr, *m.native_eor,
					r_game.hud_model, now_s, io)) {
			m.finished = true;
			UtilityFunctions::print(to_godot(m.eor_check->report()));
			const bool fov_passed = m.fov_round != nullptr && m.fov_round->passed();
			UtilityFunctions::print(to_godot(
					m.fov_round != nullptr ? m.fov_round->report() : std::string("[fov] FOV ROUND: FAIL no settings")));
			finish(fov_passed ? m.eor_check->exit_code() : 1);
			return true;
		}
	}
	if (m.auto_deploy && m.spawn_screen && m.can_deploy && !r_game.alive) {
		m.deploy_click = true;
	}
	if (m.late_join != nullptr && !m.finished) {
		LateJoinFrame in;
		in.now_s = now_s;
		in.first_snapshot_tick = f.first_snapshot_tick;
		in.match_valid = f.match_valid;
		in.phase = f.match.phase;
		in.own_slot = m.own_slot;
		in.frame_valid = f.valid;
		in.events = r_game.events;
		std::array<host::PresentedOtherWeapon, net::kMaxSlots> others{};
		const size_t n_others = host::present_other_weapons(f, host::present_render_ticks(f, p_now_ns), others);
		in.others = std::span<const host::PresentedOtherWeapon>(others.data(), n_others);
		if (r_game.fx != nullptr && r_game.fx->built() && !r_game.fx_off && r_game.fx->triggers() != nullptr) {
			if (m.late_join->new_effect_frame(r_game.fx->stats().frames)) {
				in.effect_starts = r_game.fx->triggers()->starts();
			}
			in.effects = r_game.fx->triggers()->stats();
		}
		if (r_game.audio != nullptr && r_game.audio->built()) {
			r_game.audio->trace_weapon_starts(true);
			std::vector<bf3::audio::WeaponSoundStart> &sounds = m.late_join->sound_buffer();
			sounds.clear();
			r_game.audio->take_weapon_starts(sounds);
			in.sound_starts = sounds;
			const GameAudioStats st = r_game.audio->stats();
			in.router_stale_dropped = st.router.stale_dropped;
			in.impact_stale_dropped = st.impacts.stale_dropped;
			in.weapon_voices = st.router.weapon_voices;
		}
		const auto visible = [screens](std::string_view p_partition) {
			const std::optional<UiScreenRecord> r =
					screens != nullptr ? screens->screen_record(p_partition) : std::optional<UiScreenRecord>();
			return r && r->visible;
		};
		in.eor_visible = visible(bf3::core::ui::kEorWinningTeamScreenPartition) ||
				visible(bf3::core::ui::kEorHud64Partition) || visible(bf3::core::ui::kEorScoreboardPartition) ||
				visible(bf3::core::ui::kEorTabsPartition) || visible(bf3::core::ui::kScoreboardHud32ScreenPartition);
		host::UiFlowSession *late_flow = m.native_flow != nullptr ? m.native_flow->session() : nullptr;
		if (late_flow != nullptr) {
			in.flow_log = late_flow->log();
		}
		if (screens != nullptr) {
			in.screens_log = screens->log();
		}
		const bool late_done = m.late_join->frame(in);
		if (late_flow != nullptr) {
			late_flow->clear_log();
		}
		if (screens != nullptr) {
			screens->clear_log();
		}
		if (late_done) {
			m.finished = true;
			UtilityFunctions::print(to_godot(m.late_join->report()));
			finish(m.late_join->exit_code());
			return true;
		}
	}
#endif
	if (m.native_eor != nullptr && m.native_eor->quit_requested() && !m.finished) {
		m.finished = true;
		UtilityFunctions::print("[ui] QuitGame from the end-of-round QuitPopup");
		finish(0);
		return true;
	}

	t0 = std::chrono::steady_clock::now();
	const bool dead = !r_game.alive && m.spawned_this_round;
	if (m.death_camera != nullptr) {
		if (m.death_view_end) {
			m.death_camera->end();
		}
		if (m.death_view_pending) {
			if (p_camera != nullptr) {
				keep_view(m, p_camera->get_global_transform(), float(p_camera->get_fov()));
			}
			DeathCameraStart st;
			st.killer_slot = m.own_killer == m.own_slot ? uint8_t(0xFF) : m.own_killer;
			st.killer_camera = !f.match_valid || f.match.killer_camera;
			m.death_camera->begin(st, now_s);
		}
		if (m.death_camera->active() && f.own_respawn_tick != 0 && f.newest_tick >= f.own_respawn_tick) {
			m.death_camera->end();
		}
		m.killer_view_black = 0.0f;
		if (m.death_camera->active()) {
			ChaseTarget killer;
			const bool seen = presented_chase_target(f, p_now_ns, m.own_killer, killer);
			const DeathCameraView v = m.death_camera->step(now_s, seen ? &killer : nullptr, r_game.world.get());
			if (v.active && p_camera != nullptr) {
				keep_view(m, camera_transform(v.camera), m.view_vfov_deg);
				m.killer_view_black = v.black;
			}
		}
	}
	m.death_view_pending = false;
	m.death_view_end = false;
	if (p_camera != nullptr && !p_free_camera) {
		if (dead && m.view_valid) {
			p_camera->set_global_transform(kept_view(m));
			if (m.view_vfov_deg > 0.0f) {
				p_camera->set_fov(m.view_vfov_deg);
			}
		} else if (!m.spawned_this_round && !f.valid && !m.join_view_placed &&
				(m.eor_camera == nullptr || !m.eor_camera->active())) {
			const std::shared_ptr<const host::SharedLevel> shared = shared_level();
			if (shared != nullptr && !shared->spawns.empty()) {
				// STAND-IN: before the first spawn the camera looks over the first spawn point, 3 m up and 0.25 rad
				// down. Settle: retail footage of the join screen's background view.
				const sim::SpawnPoint &sp = shared->spawns.front();
				const float yaw = sim::yaw_radians(sp.yaw);
				const Basis b = Basis(Vector3(0, 1, 0), yaw + float(sim::kPi)) * Basis(Vector3(1, 0, 0), -0.25f);
				p_camera->set_global_transform(Transform3D(b, Vector3(sp.position[0], sp.position[1] + 3.0f, sp.position[2])));
				m.join_view_placed = true;
			}
		}
	}
	if (r_game.alive) {
		m.join_view_placed = false;
	}
	{
		// SOURCE: notes R22-SS-drivers2 Rule 3a-3d (contexts by Priority then newest activation; the killer camera
		// takes over at KillerCameraTimer and the selected spawn's PlayerSpawnCamera replaces it; release on spawn).
		const std::shared_ptr<const host::SharedLevel> shared = shared_level();
		const bool killer_on = m.death_camera != nullptr && m.death_camera->on_killer();
		if (killer_on && shared != nullptr && shared->killer_camera != nullptr) {
			if (!m.camera_stack.active(bf3::core::gameplay::kPlayerKillerCamera)) {
				m.camera_stack.activate(bf3::core::gameplay::kPlayerKillerCamera, *shared->killer_camera);
				++m.killer_camera_activations;
			}
		} else if (!killer_on) {
			m.camera_stack.deactivate(bf3::core::gameplay::kPlayerKillerCamera);
		}
		const bf3::core::ui::HudModel &hud = r_game.hud_model;
		const int32_t selected = hud.spawn_points.selected_point;
		const bf3::core::ui::HudSpawnPointList &points = hud.spawn_points.spawn_points;
		const bool selected_valid = m.spawn_screen && selected >= 0 &&
				selected < int32_t(std::min<size_t>(points.count, points.points.size()));
		if (selected_valid && shared != nullptr && shared->spawn_camera != nullptr) {
			if (!m.camera_stack.active(bf3::core::gameplay::kPlayerSpawnCamera)) {
				m.camera_stack.activate(bf3::core::gameplay::kPlayerSpawnCamera, *shared->spawn_camera);
			}
		} else {
			m.camera_stack.deactivate(bf3::core::gameplay::kPlayerSpawnCamera);
		}
		const bf3::core::gameplay::PlayerCameraDef *spawn_def =
				m.camera_stack.find(bf3::core::gameplay::kPlayerSpawnCamera);
		if (p_camera != nullptr && !p_free_camera && spawn_def != nullptr && shared != nullptr &&
				m.camera_stack.current() == spawn_def) {
			// INFERRED: openBF3's spawn rows carry no world pose for the selected spawn object, so the spawn camera
			// holds its own fallback Transform. Settle: the spawn selection handler's target transform.
			const fx::Transform view = spawn_camera_view(*spawn_def, shared->cameras.get(), nullptr);
			p_camera->set_global_transform(camera_transform(view));
			++m.spawn_camera_views;
		}
	}
	if (const std::shared_ptr<const host::SharedLevel> eor_level = shared_level()) {
		if (p_camera != nullptr && !p_free_camera) {
			if (m.eor_camera == nullptr) {
				m.eor_camera = std::unique_ptr<EorCameraView, void (*)(EorCameraView *)>(
						new EorCameraView(), &delete_part<EorCameraView>);
			}
			m.eor_camera->frame(p_camera, eor_level->eor_camera, r_game.hud_model.end_of_round);
		}
		const host::UiFlowSession *flow = m.native_flow != nullptr ? m.native_flow->session() : nullptr;
		host::LogicScreenEffectsFrame effects =
				flow != nullptr ? flow->screen_effects() : host::LogicScreenEffectsFrame{};
		effects.screen_faded = std::max({ effects.screen_faded, m.killer_view_black, r_game.vehicle_black });
		if (m.windowed && eor_level->eor_fading != nullptr && flow != nullptr) {
			if (m.eor_flash == nullptr) {
				m.eor_flash = std::unique_ptr<EorFlash, void (*)(EorFlash *)>(new EorFlash(), &delete_part<EorFlash>);
			}
			m.eor_flash->frame(this, r_game.layer, *eor_level->eor_fading, effects);
		}
		const std::optional<core::level::EorCamera> &eor = eor_level->eor_camera;
		// SOURCE: notes R17-VE-blend R1, R3 and its checker: every logic environment the logic created blends at its
		// visibility; a placed one takes logic's Visibility and its Enable / Disable events (excluded).
		for (const host::LogicEnvironmentState &e : effects.environments) {
			// WHY: EorFlash draws the end-of-round white flash from that environment's visibility already.
			if (eor_level->eor_fading != nullptr && e.visual_environment == eor_level->eor_fading->visual_environment) {
				continue;
			}
			if (!e.placed) {
				// STAND-IN: a logic environment whose Visibility source the runtime cannot evaluate stays out of the
				// blend. Settle: that source's output computed (LogicVisibilitySource::Unresolved).
				const bool known = e.source != host::LogicVisibilitySource::Unresolved;
				look_.set_logic_environment(e.node, e.visual_environment, e.enabled && known ? e.visibility : 0.0f);
				continue;
			}
			const bool driven = e.source == host::LogicVisibilitySource::Sequence ||
					e.source == host::LogicVisibilitySource::Runtime;
			look_.set_area_drive(
					e.visual_environment, driven ? std::optional<float>(e.visibility) : std::nullopt, !e.enabled);
		}
		if (plan_ != nullptr && upload_.begun()) {
			if (m.eor_showroom == nullptr) {
				m.eor_showroom = std::unique_ptr<EorShowroom, void (*)(EorShowroom *)>(
						new EorShowroom(), &delete_part<EorShowroom>);
			}
			bool light_on = m.eor_camera != nullptr && m.eor_camera->active();
			if (eor && eor->light && eor->light->switched_with_environment && eor->environment && flow != nullptr) {
				light_on = effects.environment(eor->environment->visual_environment) != nullptr;
			}
			m.eor_showroom->frame(this, *plan_, upload_, eor, light_on);
		}
#if OPENBF3_BUILD_CHECKS
		if (m.logic_networked_connection != 0 && m.native_flow != nullptr && m.native_flow->session() != nullptr) {
			if (m.logic_networked_at_ns <= p_now_ns) {
				sim::logic::LogicNetworkedEvent ev;
				ev.connection = m.logic_networked_connection;
				m.native_flow->session()->receive_networked(std::span<const sim::logic::LogicNetworkedEvent>(&ev, 1));
				UtilityFunctions::print(
						to_godot(bf3::core::fmt("[game] logic networked event %016llx delivered to the client logic",
								(unsigned long long)m.logic_networked_connection)));
				m.logic_networked_connection = 0;
			}
		}
#endif
		if (flow != nullptr && r_game.fx != nullptr) {
			r_game.fx->logic_effects(flow->runtime().graph(), flow->effect_feed());
		}
		if (r_game.fx != nullptr && p_camera != nullptr) {
			const Transform3D eye = p_camera->get_global_transform();
			const Vector3 forward = -eye.basis.get_column(2);
			bf3::fx::FxView view;
			view.camera_position = { float(eye.origin.x), float(eye.origin.y), float(eye.origin.z) };
			view.camera_forward = { float(forward.x), float(forward.y), float(forward.z) };
			active_effects_ = r_game.fx->active_effect_environments(view);
		} else {
			active_effects_.clear();
		}
		if (flow != nullptr) {
			lights_.logic(flow->runtime().graph(), flow->light_feed(), light_keys_);
		}
		if (plan_ != nullptr && upload_.begun() && flow != nullptr) {
			if (m.logic_placements == nullptr) {
				m.logic_placements = std::unique_ptr<LogicPlacements, void (*)(LogicPlacements *)>(
						new LogicPlacements(), &delete_part<LogicPlacements>);
			}
			if (m.logic_placements->frame(*plan_, flow->runtime(), upload_)) {
				UtilityFunctions::print(to_godot(m.logic_placements->describe()));
			}
		}
	}
	if (m.camera_cuts.step(bf3::core::level::CameraCutState{ m.join_view_placed, r_game.alive,
				m.death_camera != nullptr && m.death_camera->active(),
				m.eor_camera != nullptr && m.eor_camera->active() })) {
		look_.cut();
	}
	m.ms_death_camera = ms_since(t0);

	bool wants_mouse = m.spawn_screen || (m.native_menu != nullptr && m.native_menu->wants_mouse()) ||
			(m.native_eor != nullptr && m.native_eor->wants_mouse());
	if (!headless_ && !mapper.scripted()) {
		if (wants_mouse && !m.mouse_released) {
			mapper.set_capture(false);
			m.mouse_released = true;
		} else if (!wants_mouse && m.mouse_released) {
			m.mouse_released = false;
			if (r_game.alive) {
				mapper.set_capture(true);
			}
		}
	}
	m.frame.game = nullptr;
	m.frame.match_valid = f.match_valid;
	m.frame.match = f.match_valid ? &f.match : nullptr;
	m.frame.players = std::span<const net::PlayerRow>(f.players.data(), std::min<size_t>(f.player_count, f.players.size()));
	m.frame.server_tick = f.newest_tick;
	m.frame.now_s = now_s;
	m.frame.own_alive = r_game.alive;
	m.frame.own_unspawned = f.own_unspawned;
	m.frame.spawn_screen = m.spawn_screen;
	m.frame.death_view = m.view_valid && dead;

#if OPENBF3_BUILD_CHECKS
	if (m.checks() && m.check == nullptr && !m.finished && r_game.hud_ready()) {
		m.check = std::unique_ptr<M2bCheck, void (*)(M2bCheck *)>(new M2bCheck(*this, r_game, m, m.cases, m.check_options), &delete_part<M2bCheck>);
	}
	if (m.check != nullptr && !m.finished) {
		if (m.check->frame(p_now_ns, p_delta)) {
			m.finished = true;
			UtilityFunctions::print(to_godot(m.check->report()));
			finish(m.check->exit_code());
			return true;
		}
	}
#endif
	return false;
}

void Bf3LevelSession::tdm_shutdown() {
	if (!game_->tdm) {
		return;
	}
	TdmState &m = *game_->tdm;
	m.check.reset();
	if (Bf3UiScreens *screens = tdm_ui_screens(m)) {
		m.screen_records.remove(screens);
		screens->follow(nullptr);
		screens->set_resolver(nullptr);
		screens->adopt(nullptr);
		screens->set_options(nullptr);
	}
	m.ui_screens_id = 0;
	m.native_check.reset();
	m.loading_check.reset();
	m.native_eor.reset();
	m.options_check.reset();
	if (m.native_options != nullptr && m.native_flow != nullptr && m.native_flow->session() != nullptr) {
		m.native_options->disconnect(*m.native_flow->session());
	}
	m.native_options.reset();
	m.native_flow.reset();
	m.death_camera.reset();
	m.camera_stack.clear();
	m.eor_flash.reset();
}

Bf3UiScreens *Bf3LevelSession::screen_stack() {
	return game_ && game_->tdm ? tdm_ui_screens(*game_->tdm) : nullptr;
}

const Bf3UiScreens *Bf3LevelSession::screen_stack() const {
	return game_ && game_->tdm ? tdm_ui_screens(*game_->tdm) : nullptr;
}

const UiScreenRecords *Bf3LevelSession::screen_records() const {
	return game_ && game_->tdm ? &game_->tdm->screen_records : nullptr;
}

bool Bf3LevelSession::tdm_spawn_screen_shown() const {
	return game_ != nullptr && game_->tdm != nullptr && game_->tdm->spawn_screen;
}

bool Bf3LevelSession::tdm_screen_visible(std::string_view p_partition) const {
	const Bf3UiScreens *screens = game_ != nullptr && game_->tdm != nullptr ? tdm_ui_screens(*game_->tdm) : nullptr;
	const std::optional<UiScreenRecord> r = screens != nullptr ? screens->screen_record(p_partition) : std::nullopt;
	return r && r->visible;
}

std::string Bf3LevelSession::tdm_concept_key(int32_t p_concept) {
	if (game_ == nullptr || game_->tdm == nullptr || game_->tdm->native_flow == nullptr) {
		return {};
	}
	const bf3::core::ui::UiInputRouter &router = game_->tdm->native_flow->router();
	std::vector<Key> keys;
	for (int64_t k = KEY_SPACE; k <= KEY_ASCIITILDE; ++k) {
		keys.push_back(Key(k));
	}
	for (int64_t k = KEY_F1; k <= KEY_F12; ++k) {
		keys.push_back(Key(k));
	}
	for (const Key key : keys) {
		const std::string idk = ui_idk_of_key(key);
		if (idk.empty()) {
			continue;
		}
		for (const bf3::core::ui::UiInputConcept c : router.concepts_of_key(idk)) {
			if (int32_t(c) == p_concept) {
				scripted_ui_key(key, true);
				scripted_ui_key(key, false);
				return idk;
			}
		}
	}
	return {};
}

bool Bf3LevelSession::tdm_join_ready() const {
	if (!game_ || !game_->tdm || !game_->tdm->enabled || !game_->tdm->options.deploy_screen || frame_ == nullptr) {
		return false;
	}

	const host::PresentationFrame &f = *frame_;
	return f.match_valid && f.stats.connected && !f.stats.refused;
}

}
