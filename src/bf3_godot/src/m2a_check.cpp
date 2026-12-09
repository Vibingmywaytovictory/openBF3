#include "m2a_check.h"

#include "fp_camera.h"
#include "fx_renderer.h"
#include "game_audio.h"
#include "game_crowd.h"
#include "game_fx.h"
#include "godot_util.h"
#include "hud_items.h"
#include "native_hud.h"
#include "level_session_game.h"
#include "viewmodel.h"

#include "bf3/audio/audio_config.h"
#include "bf3/audio/game_audio_check.h"
#include "bf3/core/ui/hud_widgets.h"
#include "bf3/core/util/format.h"
#include "bf3/core/util/percentile.h"
#include "bf3/core/util/text.h"
#include "bf3/fx/simulator.h"
#include "bf3/fx/triggers.h"

#include "bf3/host/firefight_run.h"
#include "bf3/host/kits.h"
#include "bf3/host/level_load.h"
#include "bf3/host/loadout.h"
#include "bf3/net/protocol.h"
#include "bf3/sim/command.h"
#include "bf3/sim/weapons/hit_target.h"
#include "bf3/sim/weapons/sim_time.h"
#include "bf3/sim/weapons/weapon_sim.h"
#include "bf3/sim_harness/shooting_range.h"

#include <godot_cpp/classes/camera3d.hpp>
#include <godot_cpp/classes/display_server.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/classes/viewport.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include <algorithm>
#include <cinttypes>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <set>
#include <tuple>

namespace bf3::godot_side {

using namespace godot;
namespace host = bf3::host;
namespace net = bf3::net;
namespace sim = bf3::sim;
namespace sw = bf3::sim::weapons;
namespace fx = bf3::fx;
namespace ba = bf3::audio;

namespace {

constexpr double kPi = 3.14159265358979323846;

constexpr double kAudioPitchDeg = 60.0;

constexpr uint64_t kFxShots = 1000;
constexpr double kFxOilfireSeconds = 15.0;
constexpr int64_t kFxOilfireParticles = 80;
constexpr const char *kFxOilfire = "fx/ambient/levelspecific/mp_12/emitters_oilfire/em_amb_mp12_oilfire_l_fire_01";

struct FxNamedCell {
	uint8_t material;
	const char *name;
	const char *effect;
	const char *decal;
};
constexpr std::array<FxNamedCell, 5> kFxNamedCells{ { { 8, "concrete", "fx_impact_concrete_01_s_xp2", "decal_concrete_s_01" },
		{ 2, "brick", "fx_impact_concrete_01_s", "decal_brick_s_01" }, { 10, "glass", "fx_impact_glass_01_s", "decal_glass_s_01" },
		{ 3, "metal", "fx_impact_metal_01_s", "decal_metalarmor_s_01" }, { 18, "water", "fx_impact_water_s", "" } } };
constexpr uint8_t kFxWater = 18;
constexpr uint64_t kFxWaterShots = 30;
constexpr const char *kFxSoldierEffect = "fx_impact_soldier_body_s";

constexpr double kFfWarmupSeconds = 10.0;
constexpr double kFfWindowSeconds = 5.0;
constexpr uint32_t kFfWindows = 12;
constexpr int32_t kFfWidth = 2560, kFfHeight = 1440;

const FxNamedCell *fx_named_cell(uint8_t p_material) {
	for (const FxNamedCell &c : kFxNamedCells) {
		if (c.material == p_material) {
			return &c;
		}
	}
	return nullptr;
}

std::string leaf(std::string_view p_name) {
	const size_t slash = p_name.rfind('/');
	return std::string(slash == std::string_view::npos ? p_name : p_name.substr(slash + 1));
}

bool env_is_one(const char *p_name) {
	char *v = nullptr;
	size_t n = 0;
	if (_dupenv_s(&v, &n, p_name) != 0 || v == nullptr) {
		return false;
	}
	const bool one = std::string(v) == "1";
	std::free(v);
	return one;
}

using bf3::core::nearest_rank;
using Action = InputMapper::WeaponAction;

using bf3::core::fmt;
using bf3::core::to_lower_ascii;

std::string short_unlock(const std::string &p_unlock) {
	return p_unlock.substr(p_unlock.rfind('/') + 1);
}

float vdist(const sim::Vec3 &p_a, const sim::Vec3 &p_b) {
	const float dx = p_a[0] - p_b[0], dy = p_a[1] - p_b[1], dz = p_a[2] - p_b[2];
	return std::sqrt(dx * dx + dy * dy + dz * dz);
}

}

struct M2aCheck::State {
	using StepFn = std::function<bool(State &, double, bool)>;
	State(Bf3LevelSession &r_session, GameState &r_game) :
			s(r_session), g(r_game) {}
	Bf3LevelSession &s;
	GameState &g;
	std::vector<M2aCase> cases;
	M2aCheckOptions options;
	std::vector<M2aCaseResult> results;
	size_t next_case = 0;
	bool running = false;
	M2aCaseResult current;
	struct Step {
		std::string name;
		double timeout = 10.0;
		StepFn fn;
	};
	std::vector<Step> steps;
	size_t step = 0;
	double step_t = 0;
	bool step_first = true;
	double case_t = 0;
	double case_timeout = 180.0;
	uint64_t now_ns = 0;
	double dt = 0;
	bool done = false;
	uint32_t shots_saved = 0;

	uint32_t next_id = 9000;
	uint32_t pending_id = 0;
	bool request_sent = false;
	net::DebugReport report;

	std::optional<sw::RangeLane> lane;
	sim::Vec3 point{};
	sim::Vec3 origin{};
	uint32_t life_before = 0;
	size_t mark_predicted = 0, mark_server = 0, mark_timed = 0, mark_ptimed = 0, mark_damage = 0;
	uint64_t mark_hits_shown = 0, mark_kills = 0, mark_cues = 0, mark_own_shots = 0;
	int hits = 0, shots_fired = 0, misses = 0, taps = 0;
	bool killed = false;
	double first_damage = -1;
	double t_mark = 0;
	uint32_t counter = 0;
	std::vector<std::pair<double, float>> fov_samples;
	uint64_t frames_checked = 0, mismatches = 0;
	std::string first_mismatch;
	uint32_t vm_reload_frames = 0, hud_reload_frames = 0, reload_frames = 0;
	size_t kit_index = 0;
	uint8_t slot_cursor = 0;
	uint64_t deaths_mark = 0;
	std::vector<std::string> notes;

	double play_next_event = 0;
	uint32_t play_deaths_target = 0;
	bool play_engaging = false;
	double play_engage_until = 0;
	std::array<bool, 5> play_shot_taken{};
	std::array<float, 5> play_shot_distance{};
	std::array<uint32_t, 5> play_shot_retakes{};
	uint32_t play_fall_deaths = 0;
	uint32_t play_fall_drops = 0;
	uint32_t play_fall_retries_left = 0;
	uint8_t play_team_at_start = 0;
	bool play_team_switched = false;
	double play_last_fall = -1000;
	double play_dead_since = -1;
	double play_zoomed_since = -1;
	sw::SimTime detonation_time = -1;

	std::unique_ptr<ba::GameAudioCheck> acheck;
	ba::GameCheckScript ascript;
	ba::AudioTuning atuning;
	int64_t astep = -1;
	double astep_t0 = 0, anext_burst = 0;
	uint32_t abursts_left = 0, aburst_shots = 0;
	bool aburst_firing = false, aaudition_started = false, aorigin_valid = false;
	Vector3 aorigin, adir;

	struct FxSurface {
		uint8_t material = 0;
		bool found = false;
		uint32_t spawn = 0;
		sim::Vec3 point{};
		float distance = 0;
	};
	std::array<FxSurface, 3> fx_surfaces{ { { 8 }, { 2 }, { kFxWater } } };
	int32_t fx_flash_component = -1;
	std::string fx_m16_1p;
	uint64_t fx_shots_1p = 0, fx_flash = 0, fx_seg_shots = 0, fx_frames = 0, fx_mismatch_frames = 0;
	uint64_t fx_tracer_flags = 0, fx_own_shot_events = 0, fx_impact_events = 0;
	std::map<uint8_t, std::array<uint64_t, 4>> fx_mat;
	uint64_t fx_soldier_starts = 0, fx_soldier_ok = 0, fx_soldier_decals = 0;
	std::string fx_first_bad, fx_last_muzzle;
	uint64_t fx_muzzle_starts = 0, fx_expected_sounds = 0, fx_dup_events = 0;
	std::set<std::tuple<uint8_t, uint8_t, uint32_t, uint8_t, uint32_t>> fx_seen;
	std::string fx_first_dup;
	std::multimap<std::pair<uint8_t, uint32_t>, std::pair<sim::Vec3, uint8_t>> fx_impact_mem;
	std::deque<std::pair<uint8_t, uint32_t>> fx_impact_order;
	double fx_next_note = 0, fx_mode_t = 0;
	int fx_phase = 0;
	double fx_dry_t = 0;
	bool fx_accounting = false;
	uint64_t fx_soldier_sounds = 0, fx_sound_cues = 0;
	uint32_t fx_lives = 0;
	fx::FxTriggerStats fx_trig0{};
	fx::EffectHandle fx_oil{};
	bool fx_oil_started = false;
	double fx_oil_t0 = -1;
	int64_t fx_oil_particles = -1;

	std::vector<double> ff_frame_on, ff_m2a_on, ff_crowd, ff_fx_main, ff_gpu_on, ff_gpu_off;
	uint32_t ff_max_lights = 0, ff_max_particles = 0, ff_lights_over = 0, ff_min_drawn = 0xFFFFFFFFu;
	uint64_t ff_late0 = 0, ff_short0 = 0, ff_remote0 = 0, ff_hits0 = 0;

	struct Sample {
		double t = 0;
		double dt = 0;
		double sim_s = 0;
		sw::WeaponPhase phase = sw::WeaponPhase::None;
		bool zoomed = false;
		bool ready = false;
		int32_t magazine = 0;
		int32_t hud_ammo = 0;
		uint32_t clip = 0;
		float fov = 0;
		bool ads_allowed = true;
		bool at_rest = true;
		uint64_t shot_cues = 0;
	};
	static constexpr size_t kMaxSamples = 1u << 15;
	std::vector<Sample> samples;

	uint64_t muzzle_1p_starts = 0, muzzle_3p_starts = 0;
	std::set<uint32_t> muzzle_1p_ids;

	uint32_t clips_seen = 0;

	sw::SimTime window_from = 0;
	std::set<uint16_t> gap_defs_done;

	struct HudExpect {
		uint64_t serial = 0;
		int32_t magazine = 0;
		double spread = 0, vfov = 0, zoom_age = 0;
		bool widget = false, zoomed = false, ammo = false;
	};
	std::deque<HudExpect> hud_expect;
	uint64_t gap_frames = 0, gap_bad = 0, fade_frames = 0, ammo_frames = 0, ammo_bad = 0, hud_stale = 0;
	double gap_err_max = 0, hud_zoom_t = 0;
	bool hud_zoomed = false;
	std::string hud_first_bad;

	uint64_t water_tags = 0, water_tag_tiles = 0, tags_searched = 0, water_rays = 0;

	~State() {
		if (acheck != nullptr && g.audio != nullptr) {
			g.audio->set_check(nullptr);
		}
		g.listener_override = false;
		g.fx_off = false;
	}

	const host::PresentationFrame &f() const { return s.frame(); }
	InputMapper &mapper() { return s.mapper(); }
	host::ClientSession *client() { return s.client(); }
	void row(const std::string &p_name, double p_value, const std::string &p_rule, bool p_pass) {
		M2aRow r;
		r.name = p_name;
		r.value = p_value;
		r.rule = p_rule;
		r.pass = p_pass;
		current.rows.push_back(r);
		UtilityFunctions::print(to_godot(fmt("[m2a] %s %s.%s %.6g (%s)", p_pass ? "PASS" : "FAIL", std::string(m2a_case_name(current.which)).c_str(), p_name.c_str(),
				p_value, p_rule.c_str())));
	}
	void note(const std::string &p_text) {
		UtilityFunctions::print(to_godot("[m2a] " + std::string(m2a_case_name(current.which)) + ": " + p_text));
	}
	bool ready() const {
		return g.alive && g.weapon.valid && g.weapon.phase == sw::WeaponPhase::Ready && g.weapon.pending_slot == 0xFF;
	}
	const sw::WeaponSimDef *def(uint16_t p_def) const {
		return g.gunplay != nullptr && g.gunplay->table != nullptr && p_def < g.gunplay->table->defs.size() ? &g.gunplay->table->defs[p_def] : nullptr;
	}
	const host::KitLoadout &loadout(uint8_t p_team, uint8_t p_kit) const { return g.gunplay->kits.loadout(p_team, p_kit); }
	void send(net::DebugRequest p_request) {
		p_request.id = ++next_id;
		pending_id = p_request.id;
		report = net::DebugReport();
		if (client() != nullptr) {
			client()->send_debug(p_request);
		}
	}
	bool poll_report() {
		net::DebugReport r;
		while (client() != nullptr && client()->take_debug_report(r)) {
			if (r.id == pending_id) {
				report = std::move(r);
				return true;
			}
		}
		return false;
	}
	sim::Vec3 eye() const {
		const sim::SoldierState &o = f().own_curr;
		return { o.position[0] + f().visual_offset[0], o.position[1] + f().eye_height_curr, o.position[2] + f().visual_offset[2] };
	}
	void aim_at(const sim::Vec3 &p_from, const sim::Vec3 &p_to) {
		const double dx = double(p_to[0]) - double(p_from[0]), dy = double(p_to[1]) - double(p_from[1]), dz = double(p_to[2]) - double(p_from[2]);
		mapper().script_view(float(std::atan2(dx, dz)), float(std::atan2(dy, std::sqrt(dx * dx + dz * dz))));
	}
	void mark() {
		mark_predicted = g.predicted_shots.size();
		mark_server = g.server_shots.size();
		mark_timed = g.server_timed.size();
		mark_ptimed = g.predicted_timed.size();
		mark_damage = g.server_damage.size();
		mark_hits_shown = g.hud_state.hits_shown;
		mark_kills = g.kills;
		mark_cues = g.vm_shot_cues;
		mark_own_shots = g.own_shots_seen;
		muzzle_1p_starts = muzzle_3p_starts = 0;
		muzzle_1p_ids.clear();
		clips_seen = 0;

		window_from = sw::tick_start(f().tick + 1);
	}

	void observe() {
		if (const Bf3Viewmodel *vm = g.own_viewmodel(); vm != nullptr && vm->is_visible() && vm->output().action_clip < 32) {
			clips_seen |= 1u << vm->output().action_clip;
		}
		if (g.fx == nullptr || !g.fx->built() || g.fx->triggers() == nullptr) {
			return;
		}
		for (const fx::TriggerStart &ts : g.fx->triggers()->starts()) {
			if (ts.kind != host::PresentKind::OwnShot || ts.purpose != fx::TriggerPurpose::Muzzle || ts.def == nullptr || !ts.started) {
				continue;
			}
			if (ts.first_person) {
				++muzzle_1p_starts;
				if (muzzle_1p_ids.size() < kMaxSamples) {
					muzzle_1p_ids.insert(ts.id);
				}
			} else {
				++muzzle_3p_starts;
			}
		}
	}

	void sample(double p_t) {
		if (samples.size() >= kMaxSamples) {
			return;
		}
		Sample x;
		x.t = p_t;
		x.dt = dt;
		x.sim_s = g.weapon.time_s;
		x.phase = g.weapon.phase;
		x.zoomed = g.weapon.zoomed;
		x.ready = ready();
		x.magazine = g.weapon.magazine;
		x.hud_ammo = g.hud_model.weapon.active_weapon_ammo;
		x.shot_cues = g.vm_shot_cues;
		if (const Bf3Viewmodel *vm = g.own_viewmodel()) {
			x.clip = vm->output().action_clip;
			x.ads_allowed = vm->ads_allowed();
			x.at_rest = vm->output().springs_at_rest;
		}
		if (Camera3D *cam = s.cameras().first_person()) {
			x.fov = float(cam->get_fov());
		}
		samples.push_back(x);
	}

	size_t sample_at_time(double p_seconds, size_t p_from = 0) const {
		for (size_t i = p_from; i < samples.size(); ++i) {
			if (samples[i].sim_s >= p_seconds - 1e-9) {
				return i;
			}
		}
		return samples.size();
	}

	void events_equal_row(const std::string &p_name) {
		const sw::SimTime to = sw::tick_start(f().tick > 15 ? f().tick - 15 : 0);
		auto in = [&](sw::SimTime p_t) { return p_t >= window_from && p_t < to; };
		std::vector<const host::PredictedShot *> pred;
		std::vector<const ServerShotRecorder::Shot *> serv;
		for (const host::PredictedShot &p : g.predicted_shots) {
			if (in(p.shot.time)) {
				pred.push_back(&p);
			}
		}
		for (const ServerShotRecorder::Shot &q : g.server_shots) {
			if (in(q.shot.time)) {
				serv.push_back(&q);
			}
		}
		size_t shots_equal = 0;
		for (const host::PredictedShot *p : pred) {
			for (const ServerShotRecorder::Shot *q : serv) {
				if (q->shot.shot_index != p->shot.shot_index) {
					continue;
				}
				double diff = 0;
				for (size_t k = 0; k < 3; ++k) {
					diff = std::max({ diff, double(std::fabs(p->shot.origin[k] - q->shot.origin[k])), double(std::fabs(p->shot.direction[k] - q->shot.direction[k])) });
				}
				shots_equal += p->tick == q->tick && p->shot.time == q->shot.time && p->shot.def == q->shot.def && p->shot.weapon_slot == q->shot.weapon_slot &&
								p->shot.seed == q->shot.seed && p->shot.spawn_time == q->shot.spawn_time && diff <= 1e-5
						? 1u
						: 0u;
				break;
			}
		}
		using Key = std::tuple<sw::SimTime, uint32_t, uint32_t>;
		std::vector<Key> pt, st_;
		for (const host::PredictedTimed &p : g.predicted_timed) {
			if (in(p.event.time)) {
				pt.push_back({ p.event.time, uint32_t(p.event.event), uint32_t(p.event.weapon_slot) });
			}
		}
		for (const ServerShotRecorder::Timed &q : g.server_timed) {
			if (in(q.event.time)) {
				st_.push_back({ q.event.time, uint32_t(q.event.event), uint32_t(q.event.weapon_slot) });
			}
		}
		std::sort(pt.begin(), pt.end());
		std::sort(st_.begin(), st_.end());
		const bool ok = serv.size() == pred.size() && shots_equal == pred.size() && pt == st_ && serv.size() + st_.size() > 0;
		row(p_name, double(serv.size() + st_.size()),
				fmt("server events == the first predictions: %zu / %zu shots equal field for field (%zu server), %zu predicted timed events == %zu server", shots_equal,
						pred.size(), serv.size(), pt.size(), st_.size()),
				ok);
	}
	void release_weapon_input() {
		for (size_t a = 0; a < InputMapper::kWeaponActionCount; ++a) {
			mapper().script_hold(Action(a), false);
		}
	}
	// WHY: a step function sees the time before this frame's dt is added, so the mark falls in exactly one frame's
	// [p_t, p_t + dt), even when the frame before was a long one.
	bool reaches(double p_t, double p_mark) const { return p_t <= p_mark && p_mark < p_t + dt; }

	bool save_shot(const std::string &p_name) {
		if (options.shots_dir.empty()) {
			return false;
		}
		const std::u8string dir = options.shots_dir.u8string();
		const std::string path = std::string(dir.begin(), dir.end()) + "/" + p_name + ".png";
		if (s.save_screenshot(path)) {
			++shots_saved;
			UtilityFunctions::print(to_godot("[m2a] screenshot " + path));
			return true;
		}
		return false;
	}

	void hud_draw_account(double p_t) {
		Bf3NativeHud *hud = g.native_hud;
		Camera3D *cam = s.cameras().first_person();
		if (hud == nullptr || !hud->is_ready() || hud->has_failed() || cam == nullptr) {
			return;
		}
		const NativeHudReadout r = hud->readout();
		const auto find = [&](uint64_t p_serial) -> const HudExpect * {
			for (const HudExpect &e : hud_expect) {
				if (e.serial == p_serial) {
					return &e;
				}
			}
			return nullptr;
		};
		if (const HudExpect *e = find(r.serial)) {
			++gap_frames;
			bool bad = r.crosshair_widget != e->widget;
			std::string why = bad ? "widget" : "";
			if (!bad && r.crosshair_widget) {
				const double want = bf3::core::ui::hud_crosshair_arm(float(e->spread), r.crosshair_base_offset);
				const double err = std::fabs(double(r.crosshair_arm) - want);
				if (!e->zoomed) {
					gap_err_max = std::max(gap_err_max, err);
					bad = err > 0.5;
					why = bad ? fmt("arm %.2f, want %.0f", r.crosshair_arm, want) : "";
				}
				const bool settled = e->zoom_age > 0.2 + 2.0 * dt;
				if (settled) {
					++fade_frames;
					const float alpha_want = e->zoomed ? 0.0f : 1.0f;
					if (std::fabs(r.crosshair_alpha - alpha_want) > 1e-3f) {
						bad = true;
						why = fmt("alpha %.3f, want %.0f", r.crosshair_alpha, alpha_want);
					}
				}
			}
			gap_bad += bad ? 1 : 0;
			if (bad && hud_first_bad.empty()) {
				hud_first_bad = fmt("%.2f s: crosshair %s (%s), spread %.3f, vfov %.2f, stage h %.1f, want %s%s", p_t, r.crosshair_widget ? "shown" : "hidden", why.c_str(), e->spread,
						e->vfov, r.stage_height, e->widget ? "shown" : "hidden", e->zoomed ? " zoomed" : "");
			}
			if (r.ammo_visible && e->ammo) {
				++ammo_frames;
				ammo_bad += r.clip_text != std::to_string(e->magazine) ? 1 : 0;
			}
		} else {
			++hud_stale;
		}
		const bool zoomed = g.hud_model.weapon.zoomed;
		if (zoomed != hud_zoomed) {
			hud_zoomed = zoomed;
			hud_zoom_t = p_t;
		}
		HudExpect x;
		x.serial = g.hud_model.serial;
		x.magazine = g.hud_model.weapon.active_weapon_ammo;
		x.spread = g.weapon.valid ? std::max(0.0, double(g.weapon.spread_deg)) : 0.0;
		x.vfov = double(cam->get_fov());
		x.widget = g.hud_model.soldier.is_alive && g.hud_model.weapon.active_weapon_crosshair != 0;
		x.zoomed = zoomed;
		x.zoom_age = p_t - hud_zoom_t;
		x.ammo = g.hud_model.weapon.active_weapon_show_ammo;
		hud_expect.push_back(x);
		while (hud_expect.size() > 8) {
			hud_expect.pop_front();
		}
	}

	void water_search(const sw::SurfaceMaterialTable &p_materials, const host::SharedLevel &p_level, float p_eye_h) {
		water_tags = water_tag_tiles = tags_searched = water_rays = 0;
		FxSurface &water = fx_surfaces[2];
		if (g.world == nullptr || g.world->shapes() == nullptr) {
			return;
		}
		const sim::StaticWorldShapes &shapes = *g.world->shapes();
		std::vector<size_t> tiles;
		for (size_t t = 0; t < shapes.tile_count(); ++t) {
			const sim::StaticTileInfo &info = shapes.tile(t);
			bool has = false;
			for (uint32_t j = 0; j < info.tags; ++j) {
				++tags_searched;
				const sw::SurfacePair pair = p_materials.static_pair(shapes.tag(t, j).material);
				if (pair.resolved && pair.physics_material == kFxWater) {
					++water_tags;
					has = true;
				}
			}
			if (has) {
				tiles.push_back(t);
			}
		}
		water_tag_tiles = tiles.size();
		for (const size_t t : tiles) {
			const sim::StaticTileInfo &info = shapes.tile(t);
			for (size_t i = 0; i < p_level.spawns.size() && !water.found; ++i) {
				const sim::Vec3 &feet = p_level.spawns[i].position;
				const float cx = std::clamp(feet[0], info.min[0], info.max[0]), cz = std::clamp(feet[2], info.min[2], info.max[2]);
				if (std::hypot(cx - feet[0], cz - feet[2]) > 150.0f) {
					continue;
				}
				const sim::Vec3 eye = { feet[0], feet[1] + p_eye_h, feet[2] };
				for (int a = 0; a < 8 && !water.found; ++a) {
					for (int b = 0; b < 8 && !water.found; ++b) {
						for (int c = 0; c < 3 && !water.found; ++c) {
							const sim::Vec3 to = { info.min[0] + (info.max[0] - info.min[0]) * (float(a) + 0.5f) / 8.0f,
								info.min[1] + (info.max[1] - info.min[1]) * float(c) / 2.0f, info.min[2] + (info.max[2] - info.min[2]) * (float(b) + 0.5f) / 8.0f };
							const sim::Vec3 delta = { to[0] - eye[0], to[1] - eye[1], to[2] - eye[2] };
							const float len = std::sqrt(delta[0] * delta[0] + delta[1] * delta[1] + delta[2] * delta[2]);
							if (len < 6.0f || len > 160.0f) {
								continue;
							}
							++water_rays;
							sim::StaticHit hit;
							if (!g.world->ray(eye, delta, sim::query_mask::kProjectile, &hit)) {
								continue;
							}
							const sw::SurfacePair pair = p_materials.static_pair(hit.tag.material);
							const float facing = -(hit.normal[0] * delta[0] + hit.normal[1] * delta[1] + hit.normal[2] * delta[2]) / len;
							if (pair.resolved && pair.physics_material == kFxWater && facing > 0.2f && len * hit.fraction >= 6.0f) {
								water.found = true;
								water.spawn = uint32_t(i);
								water.point = hit.position;
								water.distance = len * hit.fraction;
							}
						}
					}
				}
			}
		}
	}

	bool centred(const Vector3 &p_point, float p_frac) const {
		Camera3D *cam = s.cameras().first_person();
		Viewport *vp = s.get_viewport();
		if (cam == nullptr || vp == nullptr || cam->is_position_behind(p_point)) {
			return false;
		}
		const Vector2 size = vp->get_visible_rect().size;
		const Vector2 px = cam->unproject_position(p_point);
		return std::fabs(px.x - 0.5f * size.x) <= p_frac * size.x && std::fabs(px.y - 0.5f * size.y) <= p_frac * size.y;
	}

	void add(const std::string &p_name, double p_timeout, StepFn p_fn) { steps.push_back({ p_name, p_timeout, std::move(p_fn) }); }
	void wait(double p_seconds) {
		add(fmt("wait %.2f s", p_seconds), p_seconds + 5.0, [p_seconds](State &, double p_t, bool) { return p_t >= p_seconds; });
	}
	void wait_ready(const std::string &p_name, double p_timeout = 8.0) {
		add(p_name, p_timeout, [](State &st, double, bool) { return st.ready(); });
	}

	void request(const std::string &p_name, std::function<net::DebugRequest(State &)> p_make) {
		add(p_name, 10.0, [p_make](State &st, double, bool p_first) {
			if (p_first) {
				st.send(p_make(st));
			}
			return st.poll_report();
		});
	}
	void select_slot(uint8_t p_slot, double p_timeout = 6.0) {
		add(fmt("select slot %u", unsigned(p_slot)), p_timeout, [p_slot](State &st, double, bool p_first) {
			if (p_first) {
				st.mapper().script_select(p_slot);
			}
			return st.ready() && st.g.weapon.active_slot == p_slot;
		});
	}

	void full_magazine() {
		add("full magazine", 12.0, [](State &st, double, bool p_first) {
			if (p_first && st.g.weapon.valid && st.g.weapon.magazine < st.g.weapon.magazine_capacity) {
				st.mapper().script_press(Action::Reload);
			}
			return st.ready() && st.g.weapon.magazine == st.g.weapon.magazine_capacity;
		});
	}

	void respawn_at(std::function<uint32_t(State &)> p_index, std::function<bool(State &)> p_when = nullptr) {
		add("SpawnAt", 10.0, [p_index, p_when](State &st, double, bool p_first) {
			if (p_first && p_when && !p_when(st)) {
				st.life_before = 0xFFFFFFFFu;
				return true;
			}
			if (p_first) {
				st.life_before = st.f().own_curr.life;
				net::DebugRequest q;
				q.kind = net::DebugKind::SpawnAt;
				q.index = p_index(st);
				st.send(q);
			}
			st.poll_report();
			return st.g.alive && st.f().own_curr.life != st.life_before && st.mapper().adopted_life() == st.f().own_curr.life;
		});
		wait_ready("ready after spawn", 10.0);
	}
	void teleport_lane() {
		add("teleport to the range lane", 10.0, [](State &st, double, bool p_first) {
			if (p_first) {
				net::DebugRequest q;
				q.kind = net::DebugKind::Teleport;
				if (st.lane) {
					q.position = st.lane->feet;
					q.yaw = st.lane->yaw;
				} else {
					q.position = st.f().own_curr.position;
					q.yaw = sim::quantize_yaw(st.mapper().view().yaw);
				}
				st.mapper().set_requested_pose(sim::Pose::Stand);
				st.mapper().script_view(sim::yaw_radians(q.yaw), 0.0f);
				st.send(q);
			}
			return st.poll_report();
		});
		wait(0.4);
	}

	void play_drop(double p_t) {
		net::DebugRequest q;
		q.kind = net::DebugKind::Teleport;
		q.position = f().own_curr.position;
		q.position[1] += 60.0f;
		q.yaw = sim::quantize_yaw(mapper().view().yaw);
		send(q);
		play_last_fall = p_t;
		++play_fall_drops;
		const sim::Vec3 &from = f().own_curr.position;
		note(fmt("fall %u (drop %u) at %.1f s: from (%.1f, %.1f, %.1f)", play_fall_deaths, play_fall_drops, p_t, double(from[0]), double(from[1]), double(from[2])));
	}

	void place_target(float p_distance) {
		add(fmt("SpawnTarget %.0f m", double(p_distance)), 10.0, [p_distance](State &st, double, bool p_first) {
			if (p_first) {
				const sim::SoldierState &o = st.f().own_curr;
				const float yaw = st.mapper().view().yaw;
				sim::Vec3 at = { o.position[0] + std::sin(yaw) * p_distance, o.position[1], o.position[2] + std::cos(yaw) * p_distance };
				if (st.g.world != nullptr) {
					sim::StaticHit floor;
					if (st.g.world->ray({ at[0], at[1] + 1.5f, at[2] }, { 0.0f, -4.0f, 0.0f }, sim::query_mask::kMovement, &floor)) {
						at[1] = at[1] + 1.5f - 4.0f * floor.fraction;
					}
				}
				net::DebugRequest q;
				q.kind = net::DebugKind::SpawnTarget;
				q.slot = 0;
				q.position = at;
				q.yaw = uint16_t(sim::quantize_yaw(yaw) + 32768u);
				q.pose = sim::Pose::Stand;
				st.send(q);
			}
			return st.poll_report();
		});
		wait(0.3);
		request("TargetInfo", [](State &) {
			net::DebugRequest q;
			q.kind = net::DebugKind::TargetInfo;
			q.slot = 0;
			return q;
		});
	}

	void build_case(M2aCase p_case);
	void build_range();
	void build_reload();
	void reload_cycle(uint8_t p_slot, const std::string &p_weapon);
	void build_kits();
	void kit_deploy(const std::string &p_tag, uint8_t p_team, uint8_t p_kit, uint8_t p_slot);
	void kit_gaps(const std::string &p_tag, uint8_t p_slot);
	void kit_fire_reload(const std::string &p_tag, uint8_t p_slot);
	void kit_knife(const std::string &p_tag);
	void kit_m67(const std::string &p_tag, bool p_shots);
	void kit_quick_throw(const std::string &p_tag);
	void kit_quick_return(const std::string &p_tag);
	void build_hud();
	void build_ads();
	void build_play();
	void build_audio();
	void build_fx();
	void build_firefight();
	void build_handling();
	void build_handling_lane();
	void handling_bipod();
	void handling_breath();
	void handling_takedown();
	std::optional<net::LoadoutRequest> handling_loadout(
			uint8_t p_kit, const std::function<bool(const sw::WeaponSimDef &)> &p_want) const;
	void handling_kit(
			const std::string &p_tag, uint8_t p_kit, const std::function<bool(const sw::WeaponSimDef &)> &p_want);
	float hd_yaw = 0, hd_pitch = 0, hd_moved = 0, hd_t = 0;
	uint32_t hd_holds = 0;
	uint64_t hd_ins = 0;
	bool hd_found = false;
	std::vector<std::pair<sim::Vec3, float>> hd_spots;
	size_t hd_spot = 0;
	void automatic_mode();
	void fx_account();
	void kill_row(const char *p_name, sw::HitZone p_zone, float p_distance, int p_kill_in, double p_per_hit);
	void finish_case();
};

void M2aCheck::State::build_case(M2aCase p_case) {
	steps.clear();
	step = 0;
	step_t = 0;
	step_first = true;
	case_t = 0;
	case_timeout = options.case_timeout_s;
	current = M2aCaseResult();
	current.which = p_case;
	current.outcome = M2aOutcome::Pass;
	release_weapon_input();
	mapper().release_all();
	mapper().script_select(0xFF);
	switch (p_case) {
		case M2aCase::Range:
			build_range();
			break;
		case M2aCase::Reload:
			build_reload();
			break;
		case M2aCase::Kits:
			case_timeout = std::max(case_timeout, 420.0);
			build_kits();
			break;
		case M2aCase::Hud:
			build_hud();
			break;
		case M2aCase::Ads:
			build_ads();
			break;
		case M2aCase::Play:
			case_timeout = options.play_seconds + 120.0;
			build_play();
			break;
		case M2aCase::Audio:
			case_timeout = std::max(case_timeout, 300.0);
			build_audio();
			break;
		case M2aCase::Fx:
			case_timeout = std::max(case_timeout, 420.0);
			build_fx();
			break;
		case M2aCase::Handling:
			case_timeout = std::max(case_timeout, 240.0);
			build_handling();
			break;
		case M2aCase::Takedown:
			build_handling_lane();
			handling_takedown();
			break;
		case M2aCase::Firefight: {

			DisplayServer *ds = DisplayServer::get_singleton();
			const int32_t primary = ds->get_primary_screen();
			const Vector2i size = ds->screen_get_size(primary);
			if (size.x != kFfWidth || size.y != kFfHeight) {
				current.outcome = M2aOutcome::Skip;
				current.reason = fmt("the primary screen is %dx%d, the gate is defined at %dx%d", size.x, size.y, kFfWidth, kFfHeight);
				break;
			}
			case_timeout = std::max(case_timeout, 240.0);
			build_firefight();
			break;
		}
	}
	if (current.outcome == M2aOutcome::Skip) {
		return;
	}

	steps.insert(steps.begin(), Step{ "spawned and ready", 20.0, [](State &st, double, bool p_first) {
		if (p_first) {
			st.mapper().set_scripted(true);
		}
		return st.ready() && st.f().stats.gunplay;
	} });
}

void M2aCheck::State::build_range() {
	add("range lane", 5.0, [](State &st, double, bool) {
		if (st.g.world != nullptr && st.s.shared_level() != nullptr) {
			const float eye = st.f().eye_height_curr;
			st.lane = sw::find_range_lane(*st.g.world, st.s.shared_level()->spawns, eye, 65.0f);
		}
		st.note(st.lane ? fmt("range lane: spawn %u, %.1f m clear, yaw %u", st.lane->spawn_index, double(st.lane->length), unsigned(st.lane->yaw))
						: std::string("no 65 m range lane: the 60 m rows are not run"));
		return true;
	});
	teleport_lane();
	select_slot(0);
	full_magazine();
	automatic_mode();

	add("E1 hold fire", 8.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mark();
			st.t_mark = 0;
			st.mapper().script_hold(Action::Fire, true);
			return false;
		}
		if (st.g.weapon.valid && st.g.weapon.magazine == 0 && st.t_mark == 0) {
			st.t_mark = p_t;
		}
		if (st.t_mark > 0 && p_t > st.t_mark + 0.1) {
			st.mapper().script_hold(Action::Fire, false);
			return true;
		}
		return false;
	});
	wait(0.8);
	add("E1 rows", 1.0, [](State &st, double, bool) {
		const std::vector<host::PredictedShot> pred(st.g.predicted_shots.begin() + std::ptrdiff_t(st.mark_predicted), st.g.predicted_shots.end());
		const std::vector<ServerShotRecorder::Shot> serv(st.g.server_shots.begin() + std::ptrdiff_t(st.mark_server), st.g.server_shots.end());
		const sw::WeaponSimDef *d = pred.empty() ? nullptr : st.def(pred.front().shot.def);
		const int32_t capacity = d != nullptr ? d->magazine_capacity : 0;
		st.row("e1.predicted_shots", double(pred.size()), fmt("== magazine capacity %d", capacity), capacity > 0 && int32_t(pred.size()) == capacity);
		st.row("e1.server_shots", double(serv.size()), "== predicted", serv.size() == pred.size());
		size_t equal = 0;
		double worst = 0;
		for (const host::PredictedShot &p : pred) {
			for (const ServerShotRecorder::Shot &q : serv) {
				if (q.shot.shot_index != p.shot.shot_index) {
					continue;
				}
				double diff = 0;
				for (int k = 0; k < 3; ++k) {
					diff = std::max(diff, double(std::fabs(p.shot.origin[size_t(k)] - q.shot.origin[size_t(k)])));
					diff = std::max(diff, double(std::fabs(p.shot.direction[size_t(k)] - q.shot.direction[size_t(k)])));
					diff = std::max(diff, double(std::fabs(p.shot.aim[size_t(k)] - q.shot.aim[size_t(k)])));
				}
				worst = std::max(worst, diff);
				if (p.tick == q.tick && p.shot.time == q.shot.time && p.shot.def == q.shot.def && p.shot.weapon_slot == q.shot.weapon_slot && p.shot.seed == q.shot.seed &&
						diff <= 1e-5) {
					++equal;
				}
				break;
			}
		}
		st.row("e1.fields_equal", double(equal), fmt("every predicted shot equals the server's (tick, time, def, slot, seed; vectors within 1e-5, worst %.2g)", worst),
				!pred.empty() && equal == pred.size());
		size_t gaps_ok = 0;
		const sw::SimTime interval = d != nullptr ? d->modes[0].interval : 0;
		sw::SimTime min_gap = 0, max_gap = 0;
		for (size_t i = 1; i < pred.size(); ++i) {
			const sw::SimTime gap = pred[i].shot.time - pred[i - 1].shot.time;
			min_gap = i == 1 ? gap : std::min(min_gap, gap);
			max_gap = i == 1 ? gap : std::max(max_gap, gap);
			gaps_ok += gap == interval ? 1 : 0;
		}
		st.row("e1.gaps", double(max_gap), fmt("every gap == the automatic interval %" PRId64 " units (min %" PRId64 ")", int64_t(interval), int64_t(min_gap)),
				pred.size() > 1 && gaps_ok + 1 == pred.size());
		const bool first_at_start = !pred.empty() && pred.front().shot.time == sw::tick_start(pred.front().tick);
		st.row("e1.first_shot_at_tick_start", first_at_start ? 1.0 : 0.0, "the first shot of a trigger pull at its tick's start", first_at_start);
		st.row("e1.own_shot_events", double(st.g.own_shots_seen - st.mark_own_shots), "one OwnShot event per predicted shot",
				st.g.own_shots_seen - st.mark_own_shots == pred.size());
		st.row("e1.viewmodel_shot_cues", double(st.g.vm_shot_cues - st.mark_cues), "one viewmodel Shot cue per predicted shot",
				st.g.vm_shot_cues - st.mark_cues == pred.size());
		st.row("e1.hud_ammo", double(st.g.hud_model.weapon.active_weapon_ammo), "the HUD's ammo == the presented magazine after the burst",
				st.g.hud_model.weapon.active_weapon_ammo == st.g.weapon.magazine);

		size_t muzzled = 0;
		for (const host::PredictedShot &p : pred) {
			muzzled += st.muzzle_1p_ids.count(p.shot.shot_index);
		}
		const bool fx_on = st.g.fx != nullptr && st.g.fx->built();
		st.row("e1.muzzle_1p", double(muzzled),
				fx_on ? fmt("one started 1p muzzle per predicted shot (%zu shots; %" PRIu64 " 1p starts of their blueprints, %" PRIu64 " 3p starts)", pred.size(),
								st.muzzle_1p_starts, st.muzzle_3p_starts)
					  : std::string("fx3's Bf3GameFx is not built"),
				fx_on && !pred.empty() && muzzled == pred.size() && st.muzzle_1p_ids.size() == pred.size() && st.muzzle_3p_starts == 0);
		return true;
	});

	select_slot(1);
	full_magazine();
	add("M9 taps", 6.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mark();
			st.taps = 0;
			st.t_mark = 0;
		}
		if (st.taps < 5 && p_t >= st.t_mark) {
			st.mapper().script_press(Action::Fire);
			++st.taps;
			st.t_mark = p_t + 0.45;
		}
		return st.taps >= 5 && p_t >= st.t_mark + 0.3;
	});
	add("M9 tap rows", 1.0, [](State &st, double, bool) {
		const size_t pred = st.g.predicted_shots.size() - st.mark_predicted;
		const size_t serv = st.g.server_shots.size() - st.mark_server;
		st.row("e1.m9_taps", double(pred), "5 taps fire 5 shots (predicted)", pred == 5);
		st.row("e1.m9_taps_server", double(serv), "== predicted", serv == pred);
		st.mark();
		return true;
	});
	add("M9 held", 3.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mark();
			st.mapper().script_hold(Action::Fire, true);
		}
		if (p_t >= 0.6) {
			st.mapper().script_hold(Action::Fire, false);
		}
		return p_t >= 1.2;
	});
	add("M9 held row", 1.0, [](State &st, double, bool) {
		const size_t pred = st.g.predicted_shots.size() - st.mark_predicted;
		st.row("e1.m9_held", double(pred), "a held semi trigger fires once", pred == 1);
		return true;
	});

	select_slot(0);
	kill_row("e3.chest_5m", sw::HitZone::Chest, 5.0f, 4, 25.0);
	kill_row("e3.head_5m", sw::HitZone::Head, 5.0f, 2, 50.0);
	kill_row("e3.legs_5m", sw::HitZone::Legs, 5.0f, 5, 22.75);
	kill_row("e3.chest_60m", sw::HitZone::Chest, 60.0f, 6, -1.0);
	kill_row("e3.head_60m", sw::HitZone::Head, 60.0f, 3, -1.0);

	add("E4 recon kit", 2.0, [](State &st, double p_t, bool p_first) {
		if (p_first && st.client() != nullptr) {
			st.client()->send_kit_select(net::KitSelect{ uint8_t(host::KitRole::Recon), 1 });
		}
		return p_t >= 0.3;
	});
	respawn_at([](State &st) { return st.lane ? st.lane->spawn_index : 0u; });
	select_slot(0);
	add("E4 MK11 in hand", 1.0, [](State &st, double, bool) {
		const host::KitLoadout &l = st.loadout(1, uint8_t(host::KitRole::Recon));
		const bool mk11 =
				st.g.weapon.def == l.defs[0] && to_lower_ascii(l.unlocks[0]).find("u_mk11") != std::string::npos;
		st.row("e4.mk11_in_hand", double(st.g.weapon.def), "the recon kit's primary in hand is the MK11 (" + short_unlock(l.unlocks[0]) + ")", mk11);
		return true;
	});
	kill_row("e4.mk11_head_5m", sw::HitZone::Head, 5.0f, 1, 117.5);
	kill_row("e4.mk11_head_60m", sw::HitZone::Head, 60.0f, 2, -1.0);
	full_magazine();
	add("MK11 taps", 6.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mark();
			st.taps = 0;
			st.t_mark = 0;
		}
		if (st.taps < 5 && p_t >= st.t_mark) {
			st.mapper().script_press(Action::Fire);
			++st.taps;
			st.t_mark = p_t + 0.5;
		}
		return st.taps >= 5 && p_t >= st.t_mark + 0.3;
	});
	add("MK11 tap rows", 1.0, [](State &st, double, bool) {
		const size_t pred = st.g.predicted_shots.size() - st.mark_predicted;
		const size_t serv = st.g.server_shots.size() - st.mark_server;
		st.row("e1.mk11_taps", double(pred), "5 one-frame taps fire 5 shots (predicted)", pred == 5);
		st.row("e1.mk11_taps_server", double(serv), "== predicted", serv == pred);
		return true;
	});
	add("MK11 held", 3.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mark();
			st.mapper().script_hold(Action::Fire, true);
		}
		if (p_t >= 0.6) {
			st.mapper().script_hold(Action::Fire, false);
		}
		return p_t >= 1.2;
	});
	add("MK11 held row", 1.0, [](State &st, double, bool) {
		const size_t pred = st.g.predicted_shots.size() - st.mark_predicted;
		st.row("e1.mk11_held", double(pred), "a held semi trigger fires once", pred == 1);
		return true;
	});
	add("range: restore kit", 2.0, [](State &st, double p_t, bool p_first) {
		if (p_first && st.client() != nullptr) {
			st.client()->send_kit_select(net::KitSelect{ st.g.kit, st.g.team });
		}
		return p_t >= 0.3;
	});
	respawn_at([](State &st) { return st.lane ? st.lane->spawn_index : 0u; });
	add("range shot", 2.0, [](State &st, double p_t, bool) {
		if (p_t < 0.3) {
			return false;
		}
		st.save_shot("gx_range");
		return true;
	});
}

void M2aCheck::State::kill_row(const char *p_name, sw::HitZone p_zone, float p_distance, int p_kill_in, double p_per_hit) {
	const std::string name = p_name;
	const bool far = p_distance > 30.0f;
	add(name + " setup", 2.0, [far](State &st, double, bool) {
		st.counter = far && (!st.lane || st.lane->length < 62.0f) ? 1u : 0u;
		return true;
	});
	teleport_lane();
	full_magazine();
	place_target(p_distance);
	add(name + " aim", 3.0, [p_zone](State &st, double, bool) {
		if (st.counter == 1) {
			return true;
		}
		if (st.report.targets.empty() || !sw::zone_aim_point(st.report.targets[0].target, p_zone, st.point)) {
			st.counter = 2;
			return true;
		}
		st.origin = st.eye();
		st.mark();
		st.hits = st.shots_fired = st.misses = 0;
		st.killed = false;
		st.first_damage = -1;
		st.t_mark = 0;
		return true;
	});
	add(name + " fire", 20.0, [](State &st, double p_t, bool) {
		if (st.counter != 0) {
			return true;
		}

		int hits = 0;
		bool killed = false;
		double first = -1;
		for (size_t i = st.mark_damage; i < st.g.server_damage.size(); ++i) {
			const ServerShotRecorder::Damage &d = st.g.server_damage[i];
			if (d.event.attacker_slot == st.g.own_slot && d.event.target == 0 && d.applied) {
				++hits;
				first = first < 0 ? double(d.event.amount) : first;
				killed = killed || d.health_after <= 0.0f;
			}
		}
		st.hits = hits;
		st.killed = killed;
		st.first_damage = first;
		if (killed || st.shots_fired >= 12) {
			return p_t >= st.t_mark + 0.6;
		}
		if (p_t >= st.t_mark && st.ready()) {
			const sw::WeaponSimDef *d = st.def(st.g.weapon.def);
			const double speed = d != nullptr ? std::max(double(d->projectile.muzzle_speed), 1.0) : 400.0;
			const double flight = vdist(st.point, st.origin) / speed;
			const double drop = d != nullptr ? 0.5 * std::fabs(double(d->projectile.gravity)) * flight * flight : 0.0;
			st.aim_at(st.eye(), { st.point[0], float(double(st.point[1]) + drop), st.point[2] });
			if (p_t >= st.t_mark + 0.1) {
				st.mapper().script_press(Action::Fire);
				++st.shots_fired;
				st.t_mark = p_t + 0.4;
			}
		}
		return false;
	});
	add(name + " rows", 1.0, [name, p_kill_in, p_per_hit](State &st, double, bool) {
		if (st.counter == 1) {
			st.row(name, st.lane ? double(st.lane->length) : 0.0, "a range lane of >= 62 m for the 60 m rows (m2a.md E3 / E4)", false);
			return true;
		}
		if (st.counter == 2) {
			st.row(name, 0, "TargetInfo answered with the target's capsules", false);
			return true;
		}
		const bool count_ok = p_kill_in < 0 ? st.killed : (st.killed && st.hits == p_kill_in);
		const bool damage_ok = p_per_hit < 0 || std::fabs(st.first_damage - p_per_hit) <= 1e-3;
		st.row(name + ".hits_to_kill", double(st.hits),
				p_kill_in < 0 ? fmt("killed within 12 shots (%d fired; reported)", st.shots_fired) : fmt("== %d, killed (%d fired)", p_kill_in, st.shots_fired),
				count_ok);
		if (p_per_hit >= 0) {
			st.row(name + ".damage", st.first_damage, fmt("%.3f +- 1e-3 per hit", p_per_hit), damage_ok);
		}
		const uint64_t shown = st.g.hud_state.hits_shown - st.mark_hits_shown;
		st.row(name + ".hit_indicator", double(shown), "the HUD's hit indicator rose once per server hit", shown == uint64_t(st.hits));
		const uint64_t kills = st.g.kills - st.mark_kills;
		st.row(name + ".kill_counter", double(kills), "the kill counter (Death with kOwnShooter) counted the kill", kills == (st.killed ? 1u : 0u));
		return true;
	});
}

void M2aCheck::State::build_reload() {
	reload_cycle(0, "m16a3");
	reload_cycle(1, "m9");
	add("reload: clip lengths", 1.0, [](State &st, double, bool) {

		for (size_t t = 0; t < 2; ++t) {
			const bf3::render::ViewmodelSet *set = st.g.vm_sets[t].get();
			if (set == nullptr) {
				st.row(fmt("e5.clips_%s", t == 0 ? "us" : "ru"), 0, "the team's viewmodel set loaded", false);
				continue;
			}
			for (const bf3::render::ViewmodelItem &item : set->items) {
				if (item.kind != bf3::render::ViewmodelItemKind::Gun) {
					continue;
				}
				const bf3::render::ViewmodelClip &r = item.clips[size_t(bf3::render::ViewmodelClipRole::Reload)];
				const bf3::render::ViewmodelClip &e = item.clips[size_t(bf3::render::ViewmodelClipRole::ReloadEmpty)];
				st.row(fmt("e5.clip.%s", short_unlock(item.unlock).c_str()), double(r.seconds),
						fmt("printed: reload clip %.3f s (%s), empty clip %.3f s (%s); ReloadTime %.3f s, ReloadTimeBulletsLeft %.3f s, ReloadThreshold %.3f",
								double(r.seconds), bf3::render::viewmodel_clip_source_name(r.source), double(e.seconds),
								bf3::render::viewmodel_clip_source_name(e.source), double(item.reload_time), double(item.reload_time_bullets_left),
								double(item.reload_threshold)),
						true);
			}
		}
		return true;
	});
	select_slot(0);
	full_magazine();

	add("cancel: fire 3", 4.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.taps = 0;
			st.t_mark = 0;
		}
		if (st.taps < 3 && p_t >= st.t_mark && st.ready()) {
			st.mapper().script_press(Action::Fire);
			++st.taps;
			st.t_mark = p_t + 0.15;
		}
		return st.taps >= 3 && p_t > st.t_mark + 0.3 && st.ready();
	});
	add("cancel: reload then switch", 6.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mark();
			st.counter = uint32_t(st.g.weapon.magazine);
			st.mapper().script_press(Action::Reload);
			st.t_mark = 0;
		}
		if (st.t_mark == 0 && st.g.weapon.phase == sw::WeaponPhase::Reloading) {
			st.t_mark = p_t;
		}
		if (st.t_mark > 0 && p_t >= st.t_mark + 0.25) {
			st.mapper().script_select(1);
			return true;
		}
		return false;
	});
	wait_ready("cancel: sidearm ready", 6.0);
	select_slot(0);
	add("cancel rows", 1.0, [](State &st, double, bool) {
		bool cancelled = false, finished = false;
		for (size_t i = st.mark_timed; i < st.g.server_timed.size(); ++i) {
			cancelled = cancelled || st.g.server_timed[i].event.event == sw::weapon_events::kReloadCancelled;
			finished = finished || (st.g.server_timed[i].event.event == sw::weapon_events::kReloadFinished && st.g.server_timed[i].event.weapon_slot == 0);
		}
		st.row("e5.switch_cancels", cancelled && !finished ? 1.0 : 0.0, "a switch 0.25 s into the reload cancels it (server)", cancelled && !finished);
		st.row("e5.magazine_kept", double(st.g.weapon.magazine), fmt("== %u (the rounds before the cancelled reload)", st.counter), uint32_t(st.g.weapon.magazine) == st.counter);
		return true;
	});
}

void M2aCheck::State::reload_cycle(uint8_t p_slot, const std::string &p_weapon) {
	select_slot(p_slot);
	if (p_slot == 0) {
		automatic_mode();
	}
	full_magazine();
	for (const bool empty : { false, true }) {
		const std::string tag = "e5." + p_weapon + "." + (empty ? "empty" : "tactical");

		add(tag + " fire", 12.0, [empty](State &st, double p_t, bool p_first) {
			if (p_first) {
				st.taps = 0;
				st.t_mark = 0;
			}
			const sw::WeaponSimDef *d = st.def(st.g.weapon.def);
			const bool automatic = d != nullptr && d->modes[std::min<size_t>(st.g.weapon.mode, 3)].logic == core::gameplay::FireLogic::Automatic;
			if (empty) {
				if (st.g.weapon.valid && st.g.weapon.magazine == 0) {
					st.mapper().script_hold(Action::Fire, false);
					return true;
				}
				if (automatic) {
					st.mapper().script_hold(Action::Fire, true);
				} else if (st.ready() && p_t >= st.t_mark) {
					st.mapper().script_press(Action::Fire);
					st.t_mark = p_t + 0.05;
				}
				return false;
			}
			if (st.taps < 5 && p_t >= st.t_mark && st.ready()) {
				st.mapper().script_press(Action::Fire);
				++st.taps;
				st.t_mark = p_t + 0.2;
			}
			return st.taps >= 5 && p_t > st.t_mark + 0.3 && st.ready();
		});
		add(tag, 10.0, [](State &st, double p_t, bool p_first) {
			const sw::WeaponSimDef *d = st.def(st.g.weapon.def);
			const bool automatic = d != nullptr && d->modes[std::min<size_t>(st.g.weapon.mode, 3)].logic == core::gameplay::FireLogic::Automatic;
			if (p_first) {
				st.mark();
				st.samples.clear();
				st.counter = 0;
				st.reload_frames = 0;
				st.mapper().script_press(Action::Reload);
			}
			st.sample(p_t);
			const bool reloading = st.g.weapon.valid && st.g.weapon.phase == sw::WeaponPhase::Reloading;
			st.reload_frames += reloading ? 1 : 0;

			if (automatic && st.counter == 0 && reloading && st.g.weapon.phase_end_s > 0 &&
					st.g.weapon.time_s > 0.5 * (st.g.weapon.phase_start_s + st.g.weapon.phase_end_s)) {
				st.mapper().script_hold(Action::Fire, true);
				st.counter = 1;
			}
			if (st.counter == 1 && st.g.predicted_shots.size() > st.mark_predicted) {
				st.mapper().script_hold(Action::Fire, false);
				st.counter = 2;
			}
			if (!(p_t > 0.5 && st.reload_frames > 0 && st.ready() && (!automatic || st.counter == 2))) {
				return false;
			}

			const uint8_t slot_index = st.g.weapon.active_slot;
			const double tick_s = 1.0 / double(sim::kSimHz);
			const double presented = st.samples.empty() ? -1.0 : st.samples.back().sim_s;
			sw::SimTime finished = -1;
			for (size_t i = st.mark_ptimed; i < st.g.predicted_timed.size(); ++i) {
				const host::PredictedTimed &e = st.g.predicted_timed[i];
				if (e.event.event == sw::weapon_events::kReloadFinished && e.event.weapon_slot == slot_index) {
					finished = e.event.time;
					break;
				}
			}
			if (finished < 0 || presented < sw::units_to_seconds(finished) + tick_s) {
				return false;
			}
			if (automatic) {
				sw::SimTime first = -1;
				for (size_t i = st.mark_predicted; i < st.g.predicted_shots.size(); ++i) {
					if (st.g.predicted_shots[i].shot.weapon_slot == slot_index) {
						first = st.g.predicted_shots[i].shot.time;
						break;
					}
				}
				if (first < 0 || presented < sw::units_to_seconds(first) + tick_s || st.samples.back().shot_cues <= st.samples.front().shot_cues) {
					return false;
				}
			}
			return true;
		});
		wait(0.5);
		add(tag + " rows", 1.0, [empty, tag](State &st, double, bool) {
			const sw::WeaponSimDef *d = st.def(st.g.weapon.def);
			const uint8_t slot_index = st.g.weapon.active_slot;
			auto find = [&](const auto &p_list, size_t p_from, uint32_t p_event) -> sw::SimTime {
				for (size_t i = p_from; i < p_list.size(); ++i) {
					if (p_list[i].event.event == p_event && p_list[i].event.weapon_slot == slot_index) {
						return p_list[i].event.time;
					}
				}
				return -1;
			};
			const sw::SimTime s0 = find(st.g.server_timed, st.mark_timed, sw::weapon_events::kReloadStarted);
			const sw::SimTime s1 = find(st.g.server_timed, st.mark_timed, sw::weapon_events::kReloadCommitted);
			const sw::SimTime s2 = find(st.g.server_timed, st.mark_timed, sw::weapon_events::kReloadFinished);
			const sw::SimTime p0 = find(st.g.predicted_timed, st.mark_ptimed, sw::weapon_events::kReloadStarted);
			const sw::SimTime p1 = find(st.g.predicted_timed, st.mark_ptimed, sw::weapon_events::kReloadCommitted);
			const sw::SimTime p2 = find(st.g.predicted_timed, st.mark_ptimed, sw::weapon_events::kReloadFinished);
			const sw::SimTime want = d == nullptr ? 0 : (empty ? d->reload_empty : d->reload_tactical);
			const sw::SimTime want_commit = d == nullptr ? 0 : (empty ? d->reload_commit_empty : d->reload_commit_tactical);
			const bool timed = s0 >= 0 && s2 >= 0;
			st.row(tag + ".duration_s", timed ? sw::units_to_seconds(s2 - s0) : -1.0,
					fmt("== the def's %" PRId64 " units (%.4f s; server)", int64_t(want), sw::units_to_seconds(want)), timed && s2 - s0 == want);
			st.row(tag + ".commit_s", s1 >= 0 && s0 >= 0 ? sw::units_to_seconds(s1 - s0) : -1.0,
					fmt("== the def's commit %" PRId64 " units (%.4f s, ReloadThreshold)", int64_t(want_commit), sw::units_to_seconds(want_commit)),
					s0 >= 0 && s1 >= 0 && s1 - s0 == want_commit);
			st.row(tag + ".predicted_equal", p0 >= 0 && p2 >= 0 ? sw::units_to_seconds(p2 - p0) : -1.0,
					"the first prediction's start, commit and end == the server's", p0 == s0 && p1 == s1 && p2 == s2 && s0 >= 0);

			const double tick_s = 1.0 / double(sim::kSimHz);
			const auto frame_row = [&](const std::string &p_name, sw::SimTime p_event, const std::function<bool(const Sample &)> &p_shown, const char *p_what) {
				const double te = p_event >= 0 ? sw::units_to_seconds(p_event) : 1e30;
				const size_t ie = st.sample_at_time(te);
				size_t is = st.samples.size();
				for (size_t i = 0; i < st.samples.size(); ++i) {
					if (p_shown(st.samples[i])) {
						is = i;
						break;
					}
				}
				const bool found = p_event >= 0 && ie < st.samples.size() && is < st.samples.size();
				const double late = found ? double(int64_t(is) - int64_t(ie)) : 1e9;
				const double early_s = found ? std::max(0.0, te - st.samples[is].sim_s) : 1e9;
				st.row(tag + "." + p_name, late,
						fmt("%s within 1 display frame of the predicted event (frames late; %.4f s early, <= 1 tick %.4f s; %zu frames)", p_what, found ? early_s : -1.0,
								tick_s, st.samples.size()),
						found && late <= 1.0 && early_s <= tick_s + 1e-9);
			};
			const int32_t before = st.samples.empty() ? 0 : st.samples.front().hud_ammo;
			frame_row(
					"clip_start_frames", p0,
					[](const Sample &x) { return x.clip == uint32_t(bf3::anim::VmClip::Reload) || x.clip == uint32_t(bf3::anim::VmClip::ReloadEmpty); },
					"the viewmodel's reload clip starts");
			frame_row("hud_ammo_frames", p1, [before](const Sample &x) { return x.hud_ammo != before; }, "the HUD's ammo changes at the commit");
			bool was_reloading = false;
			frame_row(
					"ready_frames", p2,
					[&was_reloading](const Sample &x) {
						was_reloading = was_reloading || x.phase == sw::WeaponPhase::Reloading;
						return was_reloading && x.phase == sw::WeaponPhase::Ready;
					},
					"the weapon is ready to fire again");
			if (d != nullptr && d->modes[std::min<size_t>(st.g.weapon.mode, 3)].logic == core::gameplay::FireLogic::Automatic) {

				sw::SimTime first = -1;
				for (size_t i = st.mark_predicted; i < st.g.predicted_shots.size(); ++i) {
					if (st.g.predicted_shots[i].shot.weapon_slot == slot_index) {
						first = st.g.predicted_shots[i].shot.time;
						break;
					}
				}
				st.row(tag + ".fires_at_finish", first >= 0 && p2 >= 0 ? sw::units_to_seconds(first - p2) : -1.0,
						"with the trigger held through the reload, the first predicted shot is at kReloadFinished exactly (seconds after it)", first >= 0 && first == p2);
				const double sf = first >= 0 ? sw::units_to_seconds(first) : 1e30;
				const size_t ie = st.sample_at_time(sf);
				size_t is = st.samples.size();
				for (size_t i = 0; i < st.samples.size(); ++i) {
					if (st.samples[i].shot_cues > st.samples.front().shot_cues) {
						is = i;
						break;
					}
				}
				const bool found = first >= 0 && ie < st.samples.size() && is < st.samples.size();
				const double late = found ? double(int64_t(is) - int64_t(ie)) : 1e9;
				st.row(tag + ".fire_cue_frames", late,
						"the viewmodel's Shot cue of that shot within 1 display frame of its time (frames late; the cue drains with its predicted tick)",
						found && late <= 1.0);
			}
			return true;
		});
	}
}

void M2aCheck::State::build_kits() {
	add("kits: range lane", 5.0, [](State &st, double, bool) {
		if (st.g.world != nullptr && st.s.shared_level() != nullptr) {
			st.lane = sw::find_range_lane(*st.g.world, st.s.shared_level()->spawns, st.f().eye_height_curr, 20.0f);
		}
		st.gap_defs_done.clear();
		return true;
	});
	for (uint8_t team = 1; team <= 2; ++team) {
		for (uint8_t kit = 0; kit < host::kKitCount; ++kit) {
			const std::string tag = fmt("e11.%s_%s", team == 1 ? "us" : "ru", host::kit_role_name(host::KitRole(kit)));
			add(tag + " select", 2.0, [team, kit](State &st, double p_t, bool p_first) {
				if (p_first && st.client() != nullptr) {
					st.client()->send_kit_select(net::KitSelect{ kit, team });
				}
				return p_t >= 0.3;
			});
			respawn_at([](State &st) { return st.lane ? st.lane->spawn_index : 0u; });
			teleport_lane();
			add(tag + " loadout", 1.0, [team, kit, tag](State &st, double, bool) {
				const host::KitLoadout &l = st.loadout(team, kit);
				bool defs_ok = st.f().own_weapons_valid;
				for (const uint8_t s : host::kKitSlots) {
					defs_ok = defs_ok && st.f().own_weapons_curr.slots[s].def == l.defs[s];
				}
				st.row(tag + ".spawned_as", double(st.f().own_kit) + 10.0 * double(st.f().own_team), fmt("kit %u team %u (value kit + 10 x team)", kit, team),
						st.f().own_kit == kit && st.f().own_team == team);
				st.row(tag + ".slot_defs", defs_ok ? 1.0 : 0.0, "slots 0, 1, 6, 7 hold the kit table's defs", defs_ok);
				return true;
			});
			if (team == 1 && kit == 1) {
				kit_quick_return(tag);
			}
			for (const uint8_t slot : { uint8_t(1), uint8_t(7), uint8_t(6), uint8_t(0) }) {
				kit_deploy(tag, team, kit, slot);
				if (slot == 1 || slot == 0) {
					kit_gaps(tag, slot);
					kit_fire_reload(tag, slot);
				} else if (slot == 7) {
					kit_knife(tag);
				} else {
					kit_m67(tag, team == 1 && kit == 0);
				}
			}
			if (team == 1 && kit == 0) {
				kit_quick_throw(tag);
			}
		}
	}

	add("kits: restore", 2.0, [](State &st, double p_t, bool p_first) {
		if (p_first && st.client() != nullptr) {
			st.client()->send_kit_select(net::KitSelect{ st.g.kit, st.g.team });
		}
		return p_t >= 0.3;
	});
	respawn_at([](State &st) { return st.lane ? st.lane->spawn_index : 0u; });
}

void M2aCheck::State::kit_deploy(const std::string &p_tag, uint8_t p_team, uint8_t p_kit, uint8_t p_slot) {
	add(fmt("%s deploy %u", p_tag.c_str(), unsigned(p_slot)), 6.0, [p_slot](State &st, double, bool p_first) {
		if (p_first) {
			st.mark();
			if (p_slot == st.mapper().quick_throw_slot()) {
				st.mapper().script_select(p_slot);
			} else {
				st.mapper().script_press(
						p_slot == 1 ? Action::Sidearm : (p_slot == 7 ? Action::Knife : Action::Primary));
			}
		}
		return st.ready() && st.g.weapon.active_slot == p_slot;
	});
	add(fmt("%s item %u", p_tag.c_str(), unsigned(p_slot)), 1.0, [p_slot, p_team, p_kit, p_tag](State &st, double p_t, bool) {
		if (p_t < 0.1) {
			return false;
		}
		const host::KitLoadout &l = st.loadout(p_team, p_kit);
		const Bf3Viewmodel *vm = st.g.own_viewmodel();
		const bf3::render::ViewmodelItem *item = vm != nullptr ? vm->current_item() : nullptr;
		const bool ok = item != nullptr && to_lower_ascii(item->unlock) == to_lower_ascii(l.unlocks[p_slot]) &&
				st.g.vm_item == st.g.item_of(p_team, l.defs[p_slot]);
		const std::string leaf = short_unlock(l.unlocks[p_slot]);
		st.row(fmt("%s.item_%u", p_tag.c_str(), unsigned(p_slot)), double(st.g.vm_item), fmt("the viewmodel holds %s (PresentedWeapon::def -> kit unlock)", leaf.c_str()), ok);
		const bool deployed = (st.clips_seen & (1u << uint32_t(bf3::anim::VmClip::Deploy))) != 0;
		st.row(fmt("%s.deploy_clip_%u", p_tag.c_str(), unsigned(p_slot)), deployed ? 1.0 : 0.0, "the viewmodel's action layer drew its Deploy clip (or stand-in) on the switch",
				deployed);
		if (item != nullptr) {
			const bf3::render::ViewmodelCoverage cov = bf3::render::viewmodel_coverage(*item);
			std::string list;
			for (const bf3::render::ViewmodelCoverageEntry &e : cov.entries) {
				list += fmt(" %s: %s", e.what, e.applicable ? bf3::render::viewmodel_clip_source_name(e.source) : "n/a");
				if (e.applicable && e.source != bf3::render::ViewmodelClipSource::Missing) {
					list += fmt(" '%s' %.3f s;", e.name.c_str(), double(e.seconds));
				} else {
					list += ";";
				}
			}
			st.row(fmt("%s.vm_clips_%u", p_tag.c_str(), unsigned(p_slot)), double(cov.stand_ins),
					fmt("%s: a deploy, fire and (firearms) reload clip or a counted stand-in (value: stand-ins; %u clips, %u n/a):%s", leaf.c_str(), cov.clips,
							cov.not_applicable, list.c_str()),
					cov.covered);
		} else {
			st.row(fmt("%s.vm_clips_%u", p_tag.c_str(), unsigned(p_slot)), 0.0, "the viewmodel has an item in hand", false);
		}
		return true;
	});
}

void M2aCheck::State::kit_gaps(const std::string &p_tag, uint8_t p_slot) {
	(void)p_tag;
	add(fmt("gaps %u", unsigned(p_slot)), 8.0, [](State &st, double p_t, bool p_first) {
		const sw::WeaponSimDef *d = st.def(st.g.weapon.def);
		if (p_first) {
			st.counter = d == nullptr || st.gap_defs_done.count(st.g.weapon.def) != 0 ? 9u : 0u;
			st.t_mark = 0;
			st.taps = 0;
		}
		if (st.counter == 9u) {
			return true;
		}
		bool has_auto = false;
		for (uint8_t m = 0; m < std::min<uint8_t>(d->mode_count, 4); ++m) {
			has_auto = has_auto || d->modes[m].logic == core::gameplay::FireLogic::Automatic;
		}
		const bool automatic = d->modes[std::min<size_t>(st.g.weapon.mode, 3)].logic == core::gameplay::FireLogic::Automatic;
		if (st.counter == 0) {
			if (has_auto && !automatic) {
				if (p_t - st.t_mark > 0.3) {
					st.t_mark = p_t;
					st.mapper().script_press(Action::FireMode);
				}
				return false;
			}
			if (!st.ready()) {
				return false;
			}
			st.mark();
			st.counter = 1;
			st.t_mark = p_t;
		}
		const size_t shots = st.g.predicted_shots.size() - st.mark_predicted;
		if (st.counter == 1) {
			if (shots >= 6 || st.g.weapon.magazine == 0) {
				st.mapper().script_hold(Action::Fire, false);
				st.counter = 2;
				st.t_mark = p_t;
				return false;
			}
			if (automatic) {
				st.mapper().script_hold(Action::Fire, true);
			} else if (p_t - st.t_mark >= 2.0 / double(sim::kSimHz) - 1e-4) {
				st.mapper().script_press(Action::Fire);
				st.t_mark = p_t;
			}
			return false;
		}
		return p_t >= st.t_mark + 0.5;
	});
	add(fmt("gap rows %u", unsigned(p_slot)), 1.0, [](State &st, double, bool) {
		if (st.counter == 9u) {
			return true;
		}
		const uint16_t def_id = st.g.weapon.def;
		const sw::WeaponSimDef *d = st.def(def_id);
		st.gap_defs_done.insert(def_id);
		const std::vector<host::PredictedShot> pred(st.g.predicted_shots.begin() + std::ptrdiff_t(st.mark_predicted), st.g.predicted_shots.end());
		const sw::FireModeDef &mode = d->modes[std::min<size_t>(st.g.weapon.mode, 3)];
		const bool automatic = mode.logic == core::gameplay::FireLogic::Automatic;
		sw::SimTime min_gap = 0, max_gap = 0;
		size_t equal = 0, at_least = 0;
		for (size_t i = 1; i < pred.size(); ++i) {
			const sw::SimTime gap = pred[i].shot.time - pred[i - 1].shot.time;
			min_gap = i == 1 ? gap : std::min(min_gap, gap);
			max_gap = i == 1 ? gap : std::max(max_gap, gap);
			equal += gap == mode.interval ? 1 : 0;
			at_least += gap >= mode.interval ? 1 : 0;
		}
		const size_t gaps = pred.empty() ? 0 : pred.size() - 1;
		const sw::SimTime tap_period = 2 * sw::kTimeUnitsPerTick;
		const bool ok = gaps >= 4 && (automatic ? equal == gaps : (at_least == gaps && min_gap <= mode.interval + tap_period));
		const std::string leaf = d->variant.empty() ? fmt("def%u", unsigned(def_id)) : short_unlock(d->variant);
		st.row("e1.gaps." + leaf, double(min_gap),
				fmt("%s: %zu gaps, %s the mode's interval %" PRId64 " units (min %" PRId64 ", max %" PRId64 ")", automatic ? "held automatic" : "tapped single", gaps,
						automatic ? "every one ==" : "every one >= and the smallest within the 2-tick tap period of", int64_t(mode.interval), int64_t(min_gap), int64_t(max_gap)),
				ok);
		const size_t serv = st.g.server_shots.size() - st.mark_server;
		st.row("e1.gaps." + leaf + ".server", double(serv), "the server fired the same shots", serv == pred.size());
		return true;
	});
}

void M2aCheck::State::kit_fire_reload(const std::string &p_tag, uint8_t p_slot) {
	const std::string tag = fmt("%s.slot%u", p_tag.c_str(), unsigned(p_slot));
	add(tag + " fire", 4.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mark();
			st.mapper().script_press(Action::Fire);
		}
		return p_t > 0.4 && st.ready();
	});
	add(tag + " fire clip", 1.0, [tag](State &st, double, bool) {
		const size_t serv = st.g.server_shots.size() - st.mark_server, pred = st.g.predicted_shots.size() - st.mark_predicted;
		st.row(tag + ".fires", double(serv), "one shot (server and predicted)", serv == 1 && pred == 1);

		const Bf3Viewmodel *vm = st.g.own_viewmodel();
		const bf3::render::ViewmodelItem *item = vm != nullptr ? vm->current_item() : nullptr;
		const bool kick = item != nullptr && bf3::render::viewmodel_coverage(*item).entries[1].source == bf3::render::ViewmodelClipSource::ProceduralStandIn;
		const uint32_t fire = (1u << uint32_t(bf3::anim::VmClip::Fire)) | (1u << uint32_t(bf3::anim::VmClip::FireSingle));
		const bool drawn = kick ? st.g.vm_shot_cues > st.mark_cues : (st.clips_seen & fire) != 0;
		st.row(tag + ".fire_clip", drawn ? 1.0 : 0.0,
				kick ? "the viewmodel took the shot cue on its procedural kick stand-in (no fire clip)" : "the viewmodel drew its Fire / FireSingle clip", drawn);
		return true;
	});
	add(tag + " reload", 8.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mapper().script_press(Action::Reload);
		}
		return p_t > 0.5 && st.ready() && st.g.weapon.magazine >= st.g.weapon.magazine_capacity;
	});
	wait(0.4);
	add(tag + " rows", 1.0, [tag, p_slot](State &st, double, bool) {
		bool started = false, committed = false;
		std::string seen;
		for (size_t i = st.mark_timed; i < st.g.server_timed.size(); ++i) {
			const sw::TimedWeaponEvent &e = st.g.server_timed[i].event;
			started = started || (e.event == sw::weapon_events::kReloadStarted && e.weapon_slot == p_slot);
			committed = committed || (e.event == sw::weapon_events::kReloadCommitted && e.weapon_slot == p_slot);
			if (seen.size() < 160) {
				seen += fmt(" %x@%u", e.event, unsigned(e.weapon_slot));
			}
		}
		st.row(tag + ".reloads", committed ? 1.0 : 0.0, fmt("server ReloadStarted .. Committed, the magazine full (%d); timed events:%s", st.g.weapon.magazine, seen.c_str()),
				started && committed && st.g.weapon.magazine >= st.g.weapon.magazine_capacity);
		const uint32_t reload = (1u << uint32_t(bf3::anim::VmClip::Reload)) | (1u << uint32_t(bf3::anim::VmClip::ReloadEmpty));
		st.row(tag + ".reload_clip", (st.clips_seen & reload) != 0 ? 1.0 : 0.0, "the viewmodel drew a Reload clip (or stand-in)", (st.clips_seen & reload) != 0);
		st.events_equal_row(tag + ".events_equal");
		return true;
	});
}

void M2aCheck::State::kit_knife(const std::string &p_tag) {
	const std::string tag = p_tag + ".slot7";
	place_target(1.3f);
	add(tag + " knife", 4.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mark();
			if (!st.report.targets.empty()) {
				sw::zone_aim_point(st.report.targets[0].target, sw::HitZone::Chest, st.point);
				st.aim_at(st.eye(), st.point);
			}
		}
		if (p_t >= 0.2 && p_t - st.dt < 0.2) {
			st.mapper().script_press(Action::Fire);
		}
		return p_t >= 1.5 && st.ready();
	});
	add(tag + " knife rows", 1.0, [tag](State &st, double, bool) {

		uint32_t hits = 0, applied = 0;
		for (size_t i = st.mark_damage; i < st.g.server_damage.size(); ++i) {
			const ServerShotRecorder::Damage &d = st.g.server_damage[i];
			if (d.event.attacker_slot == st.g.own_slot && d.event.target == 0) {
				++hits;
				applied += d.applied ? 1 : 0;
			}
		}
		const bool mate = st.g.own_team != st.g.team;
		st.row(tag + ".knife_hit", double(hits), fmt("the knife hit the target bot (server DamageEvents; %u applied: the bot is %s)", applied, mate ? "a teammate" : "an enemy"),
				hits >= 1 && (mate || applied >= 1));
		const uint32_t clip = 1u << uint32_t(bf3::anim::VmClip::Knife);
		st.row(tag + ".fire_clip", (st.clips_seen & clip) != 0 ? 1.0 : 0.0, "the viewmodel drew its Knife clip (or stand-in)", (st.clips_seen & clip) != 0);
		st.events_equal_row(tag + ".events_equal");
		return true;
	});
}

void M2aCheck::State::kit_quick_throw(const std::string &p_tag) {
	const std::string tag = p_tag + ".quick";
	add(tag + " throw", 8.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mark();
			st.mapper().script_view(st.mapper().view().yaw, float(25.0 * bf3::core::kDegToRad));
			st.mapper().script_press(Action::Grenade);
			st.mapper().script_hold(Action::Grenade, true);
		}
		if (p_t >= 0.1) {
			st.mapper().script_hold(Action::Grenade, false);
		}
		return p_t >= 0.5 && !st.mapper().quick_throwing() && st.ready() && st.g.weapon.active_slot == 0;
	});
	add(tag + " rows", 1.0, [tag](State &st, double, bool) {
		bool thrown = false;
		for (size_t i = st.mark_server; i < st.g.server_shots.size(); ++i) {
			thrown = thrown || st.g.server_shots[i].shot.weapon_slot == st.mapper().quick_throw_slot();
		}
		st.row(tag + ".thrown", thrown ? 1.0 : 0.0,
				"a G tap from the primary threw an M67 (EIAThrowGrenade: slot 6, FireAndSwitchBackToPrev)", thrown);
		st.row(tag + ".switched_back", double(st.g.weapon.active_slot),
				"the primary is back in hand after the quick throw",
				thrown && st.g.weapon.active_slot == 0 && !st.mapper().quick_throwing());
		const uint32_t want =
				(1u << uint32_t(bf3::anim::VmClip::ThrowStart)) | (1u << uint32_t(bf3::anim::VmClip::Throw));
		st.row(tag + ".throw_clips", double(st.clips_seen & want),
				"the viewmodel drew the grenade's ThrowStart and Throw clips", (st.clips_seen & want) == want);
		return true;
	});
	auto fire_frames = std::make_shared<uint32_t>(0);
	auto off_weapon_frames = std::make_shared<uint32_t>(0);
	add(tag + " empty", 2.0, [fire_frames, off_weapon_frames](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mark();
			*fire_frames = 0;
			*off_weapon_frames = 0;
			st.mapper().script_press(Action::Grenade);
			st.mapper().script_hold(Action::Grenade, true);
		}
		if (p_t >= 0.1) {
			st.mapper().script_hold(Action::Grenade, false);
		}
		*fire_frames += (st.mapper().sample().held_buttons & sw::weapon_buttons::kFire) != 0 ? 1u : 0u;
		*off_weapon_frames += st.g.weapon.active_slot != 0 || st.g.weapon.pending_slot != 0xFF ? 1u : 0u;
		return p_t >= 1.5;
	});
	add(tag + " empty rows", 1.0, [tag, fire_frames, off_weapon_frames](State &st, double, bool) {
		const net::WeaponSlotWire &g6 =
				st.f().own_weapons_curr.slots[st.mapper().quick_throw_slot() % sw::kMaxWeaponSlots];
		st.row(tag + ".empty.no_grenade", double(g6.magazine + g6.reserve),
				"every grenade is used before G is pressed again (magazine + reserve of slot 6)",
				st.f().own_weapons_valid && g6.magazine == 0 && g6.reserve == 0);
		uint32_t switches = 0;
		for (size_t i = st.mark_timed; i < st.g.server_timed.size(); ++i) {
			const sw::TimedWeaponEvent &e = st.g.server_timed[i].event;
			switches += (e.event & sw::weapon_events::kDeployStarted) != 0 ? 1u : 0u;
		}
		st.row(tag + ".empty.no_switch", double(switches) + 10.0 * double(*off_weapon_frames),
				"G with no grenade left switches nothing (AllowSwitchingToWeaponOutOfAmmo false): no DeployStarted on "
				"the server, the primary stays in hand (value deploys + 10 x frames off slot 0)",
				switches == 0 && *off_weapon_frames == 0 && st.g.weapon.active_slot == 0 &&
						st.mapper().wanted_slot() == 0xFF);
		st.row(tag + ".empty.no_fire", double(*fire_frames), "no fire input is held for the missing grenade",
				*fire_frames == 0);
		st.row(tag + ".empty.not_quick", st.mapper().quick_throwing() ? 1.0 : 0.0, "no quick throw is left pending",
				!st.mapper().quick_throwing());
		return true;
	});
}

void M2aCheck::State::kit_quick_return(const std::string &p_tag) {
	const std::string tag = p_tag + ".quick";
	struct Seen {
		bool thrown_clip = false;
		uint32_t next_deploy_frames = 0;
		double release_end = -1;
		float release_in = 0, release_end_flow = 0;
		bool skip_undeploy = false;
		double frame_dt = 0;
	};
	auto seen = std::make_shared<Seen>();
	add(tag + " return", 8.0, [seen](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mark();
			*seen = Seen{};
			st.mapper().script_view(st.mapper().view().yaw, float(25.0 * bf3::core::kDegToRad));
			st.mapper().script_press(Action::Grenade);
			st.mapper().script_hold(Action::Grenade, true);
		}
		if (p_t >= 0.1) {
			st.mapper().script_hold(Action::Grenade, false);
		}
		const Bf3Viewmodel *vm = st.g.own_viewmodel();
		const bf3::render::ViewmodelItem *item = vm != nullptr ? vm->current_item() : nullptr;
		if (vm != nullptr && item != nullptr && st.g.weapon.active_slot == st.mapper().quick_throw_slot()) {
			const uint32_t clip = vm->output().action_clip;
			seen->thrown_clip = seen->thrown_clip || clip == uint32_t(bf3::anim::VmClip::Throw);
			seen->next_deploy_frames += seen->thrown_clip && clip == uint32_t(bf3::anim::VmClip::Deploy) ? 1u : 0u;
			seen->release_in = item->throw_flow.release_in_s;
			seen->release_end_flow = item->throw_flow.release_end_s;
			seen->skip_undeploy = item->throw_flow.skip_undeploy;
		}
		if (vm != nullptr && vm->output().release_end_s > seen->release_end && seen->thrown_clip) {
			seen->release_end = vm->output().release_end_s;
		}
		seen->frame_dt = std::max(seen->frame_dt, st.dt);
		return p_t >= 0.5 && !st.mapper().quick_throwing() && st.ready() && st.g.weapon.active_slot == 0;
	});
	add(tag + " return rows", 1.0, [tag, seen](State &st, double, bool) {
		const uint8_t slot = st.mapper().quick_throw_slot();
		sw::SimTime thrown = -1, back = -1;
		for (size_t i = st.mark_timed; i < st.g.server_timed.size(); ++i) {
			const sw::TimedWeaponEvent &e = st.g.server_timed[i].event;
			if (thrown < 0 && (e.event & sw::weapon_events::kThrown) != 0 && e.weapon_slot == slot) {
				thrown = e.time;
			}
			if (thrown >= 0 && back < 0 && (e.event & sw::weapon_events::kDeployStarted) != 0 && e.weapon_slot == 0) {
				back = e.time;
			}
		}
		const net::WeaponSlotWire &g = st.f().own_weapons_curr.slots[slot % sw::kMaxWeaponSlots];
		st.row(tag + ".next_left", double(g.magazine + g.reserve),
				"a grenade is left after the quick throw (magazine + reserve of the grenade slot)",
				st.f().own_weapons_valid && g.magazine + g.reserve > 0);
		const double flow_s = double(seen->release_end_flow) - double(seen->release_in);
		const double release_s =
				thrown >= 0 && seen->release_end >= 0 ? seen->release_end - sw::units_to_seconds(thrown) : -1.0;
		st.row(tag + ".release_end_s", release_s,
				fmt("the 1P release ends on its end branch: release end - server Thrown == the flow's release end "
					"- its branch-in (%.4f s); 1P_SkipUndeploy %s",
						flow_s, seen->skip_undeploy ? "set" : "not set"),
				seen->skip_undeploy && release_s >= 0 && std::abs(release_s - flow_s) < 1e-4);
		const double bound = seen->frame_dt + 1.0 / double(sim::kSimHz);
		const double lag = back >= 0 && seen->release_end >= 0 ? sw::units_to_seconds(back) - seen->release_end : -1.0;
		st.row(tag + ".switch_back_s", lag,
				fmt("FireAndSwitchBackToPrev: the primary's server DeployStarted follows the release end within "
					"one frame and one tick (%.4f s; Thrown to DeployStarted %.4f s)",
						bound, back >= 0 && thrown >= 0 ? sw::units_to_seconds(back - thrown) : -1.0),
				lag >= 0.0 && lag <= bound);
		st.row(tag + ".no_next_deploy", double(seen->next_deploy_frames),
				"no next-grenade Deploy is drawn after a quick throw (frames of the grenade's Deploy clip after Throw)",
				seen->thrown_clip && seen->next_deploy_frames == 0);
		st.events_equal_row(tag + ".return.events_equal");
		return true;
	});
}

void M2aCheck::State::kit_m67(const std::string &p_tag, bool p_shots) {
	const std::string tag = p_tag + ".slot6";
	teleport_lane();
	place_target(18.0f);
	auto shots_taken = std::make_shared<uint32_t>(0);
	add(tag + " throw", 8.0, [p_shots, shots_taken](State &st, double p_t, bool p_first) {
		if (p_shots) {
			const double at[] = { 0.3, 0.75, 1.9 };
			const char *names[] = { "m67_1p_throw_start", "m67_1p_release", "m67_1p_redeploy" };
			if (*shots_taken < 3 && p_t >= at[*shots_taken]) {
				st.save_shot(names[*shots_taken]);
				++*shots_taken;
			}
		}
		if (p_first) {
			st.mark();
			st.counter = uint32_t(st.g.server_detonations.size());
			st.detonation_time = -1;
			st.mapper().script_view(st.mapper().view().yaw, float(25.0 * bf3::core::kDegToRad));
			st.mapper().script_hold(Action::Fire, true);
		}
		if (p_t >= 0.5) {
			st.mapper().script_hold(Action::Fire, false);
		}
		for (const host::PresentEvent &e : st.g.events) {
			if (e.kind == host::PresentKind::Detonation && e.slot == st.g.own_slot && st.detonation_time < 0) {
				st.detonation_time = e.time;
			}
		}
		return p_t >= 5.5;
	});
	add(tag + " rows", 1.0, [tag](State &st, double, bool) {
		sw::SimTime thrown = -1, spawned = -1;
		uint16_t def_id = sw::kNoWeapon;
		for (size_t i = st.mark_server; i < st.g.server_shots.size(); ++i) {
			if (st.g.server_shots[i].shot.weapon_slot == 6) {
				thrown = st.g.server_shots[i].shot.time;
				spawned = st.g.server_shots[i].shot.spawn_time;
				def_id = st.g.server_shots[i].shot.def;
				break;
			}
		}
		const sw::WeaponSimDef *d = st.def(def_id);
		st.row(tag + ".m67_thrown", thrown >= 0 ? 1.0 : 0.0, "the M67 left the hand (server shot on slot 6)", thrown >= 0);

		sw::SimTime detonated = -1;
		for (size_t i = st.counter; i < st.g.server_detonations.size(); ++i) {
			if (thrown >= 0 && st.g.server_detonations[i].event.def == def_id) {
				detonated = st.g.server_detonations[i].event.time;
				break;
			}
		}
		st.row(tag + ".m67_presented", st.detonation_time >= 0 && detonated >= 0 ? double(st.detonation_time - detonated) : -1e9,
				"the client presented the Detonation (units off the server time: the wire quantizes to 1/65536 tick, <= 16)",
				st.detonation_time >= 0 && detonated >= 0 && std::llabs(int64_t(st.detonation_time - detonated)) <= 16);
		const sw::SimTime fuse = thrown >= 0 && detonated >= 0 ? detonated - spawned : -1;
		const sw::SimTime want = sw::SimTime(std::llround(3.6 * double(sw::kTimeUnitsPerSecond)));
		st.row(tag + ".m67_fuse_s", fuse >= 0 ? sw::units_to_seconds(fuse) : -1.0,
				fmt("DetonationEvent - ShotEvent::spawn_time == 3.6 s exactly (%" PRId64 " units; the def's TimeToLive %" PRId64 "); release to detonation %.4f s",
						int64_t(fuse), d != nullptr ? int64_t(d->projectile.time_to_live) : int64_t(-1),
						thrown >= 0 && detonated >= 0 ? sw::units_to_seconds(detonated - thrown) : -1.0),
				fuse == want && d != nullptr && fuse == d->projectile.time_to_live);
		const uint32_t clip = 1u << uint32_t(bf3::anim::VmClip::Throw);
		st.row(tag + ".fire_clip", (st.clips_seen & clip) != 0 ? 1.0 : 0.0, "the viewmodel drew its Throw clip (or stand-in)", (st.clips_seen & clip) != 0);
		const uint8_t slot = st.mapper().quick_throw_slot() % sw::kMaxWeaponSlots;
		const net::WeaponSlotWire &g = st.f().own_weapons_curr.slots[slot];
		const bool left = st.f().own_weapons_valid && g.magazine + g.reserve > 0;
		const bool deployed = (st.clips_seen & (1u << uint32_t(bf3::anim::VmClip::Deploy))) != 0;
		st.row(tag + ".next_deploy", deployed ? 1.0 : 0.0,
				fmt("a throw from the grenade slot deploys the next grenade when one is left (%s left)",
						left ? "one" : "none"),
				deployed == left && st.g.weapon.active_slot == slot);
		st.events_equal_row(tag + ".events_equal");
		return true;
	});
}

void M2aCheck::State::build_hud() {
	select_slot(0);
	add("hud: names and icons", 1.0, [](State &st, double, bool) {
		Bf3HudItems *hud = st.g.hud_items;
		uint32_t items = 0, names = 0, icons = 0;
		std::string missing;
		std::vector<uint16_t> seen;
		for (uint8_t team = 1; team <= 2; ++team) {
			for (uint8_t kit = 0; kit < host::kKitCount; ++kit) {
				const host::KitLoadout &l = st.loadout(team, kit);
				for (const uint8_t s : host::kKitSlots) {
					const uint16_t def = l.defs[s];
					if (def == sw::kNoWeapon || std::find(seen.begin(), seen.end(), def) != seen.end()) {
						continue;
					}
					seen.push_back(def);
					++items;
					const host::HudStaticRow *row = st.g.hud_static.row(def);
					const bool named = hud != nullptr && row != nullptr && !hud->localised(row->name_sid_hash).empty();
					const bool icon = hud != nullptr && row != nullptr && hud->icon(row->item_id).is_valid();
					names += named ? 1 : 0;
					icons += icon ? 1 : 0;
					if (!named || !icon) {
						missing += " " + short_unlock(l.unlocks[s]) + (named ? "" : "(name)") + (icon ? "" : "(icon)");
					}
				}
			}
		}
		st.row("e10.names", double(names), fmt("every kit item's localised name, %u / %u%s", names, items, missing.c_str()), items == 12 && names == items);
		st.row("e10.icons", double(icons), fmt("every kit item's _small icon, %u / %u", icons, items), items == 12 && icons == items);
		st.frames_checked = st.mismatches = 0;
		st.first_mismatch.clear();
		return true;
	});

	add("hud: frames", 10.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.hud_expect.clear();
			st.gap_frames = st.gap_bad = st.fade_frames = st.ammo_frames = st.ammo_bad = st.hud_stale = 0;
			st.gap_err_max = 0;
			st.hud_zoomed = false;
			st.hud_zoom_t = p_t;
			st.hud_first_bad.clear();
		}
		st.hud_draw_account(p_t);
		if (p_t >= 1.0 && p_t - st.dt < 1.0) {
			st.save_shot("hud_hip");
		} else if (p_t >= 2.9 && p_t - st.dt < 2.9) {
			st.save_shot("hud_reload");
		} else if (p_t >= 4.7 && p_t - st.dt < 4.7) {
			st.save_shot("hud_ads");
		}
		const host::PresentedWeapon &w = st.g.weapon;
		const bf3::core::ui::HudWeapon &m = st.g.hud_model.weapon;
		if (w.valid && st.g.alive) {
			++st.frames_checked;
			std::string bad;
			if (m.active_weapon_ammo != w.magazine) {
				bad = fmt("ammo %d vs magazine %d", m.active_weapon_ammo, w.magazine);
			} else if (m.active_weapon_ammo_in_bag != w.reserve) {
				bad = fmt("in bag %d vs reserve %d", m.active_weapon_ammo_in_bag, w.reserve);
			} else if (m.active_weapon_is_reloading != (w.phase == sw::WeaponPhase::Reloading || w.phase == sw::WeaponPhase::ReloadShell)) {
				bad = "is_reloading";
			} else if (m.zoomed != w.zoomed) {
				bad = "zoomed";
			} else if (m.show_crosshair && w.zoomed) {
				bad = "crosshair while zoomed";
			} else if (m.active_weapon_index != int32_t(w.active_slot)) {
				bad = fmt("index %d vs slot %u", m.active_weapon_index, unsigned(w.active_slot));
			}
			if (!bad.empty()) {
				++st.mismatches;
				if (st.first_mismatch.empty()) {
					st.first_mismatch = fmt("%.2f s: ", p_t) + bad;
				}
			}
		}
		InputMapper &mp = st.mapper();
		const int phase = int(p_t * 4.0);
		if (phase < 8 && phase % 2 == 0 && std::fmod(p_t, 0.5) < st.dt + 1e-6) {
			mp.script_press(Action::Fire);
		} else if (phase == 9 && std::fmod(p_t, 0.25) < st.dt + 1e-6) {
			mp.script_press(Action::Reload);
		}
		mp.script_hold(Action::Ads, p_t >= 4.0 && p_t < 5.0);
		if (p_t >= 5.2 && p_t < 5.2 + st.dt + 1e-6) {
			mp.script_select(1);
		}
		return p_t >= 7.0;
	});
	add("hud rows", 1.0, [](State &st, double, bool) {
		st.row("e10.frames", double(st.frames_checked), ">= 240 frames with a weapon compared", st.frames_checked >= 240);
		st.row("e10.crosshair_gap", st.gap_err_max,
				fmt("crosshairdefault's arms at round(100 (0.2 x presented spread deg + DispersionBaseOffset)) stage px +- 0.5, faded to alpha 0 in ADS and 1 at the hip "
					"after the 0.2 s / 0.1 s HideOnZoom tweens (%" PRIu64 " frames, %" PRIu64 " settled fades, %" PRIu64 " bad%s)",
						st.gap_frames, st.fade_frames, st.gap_bad, st.hud_first_bad.empty() ? "" : (", first: " + st.hud_first_bad).c_str()),
				st.gap_frames >= 120 && st.fade_frames >= 60 && st.gap_bad == 0);
		st.row("e10.ammo_text", double(st.ammo_bad),
				fmt("hudmpscreen Ammo_01 clip text == the presented magazine (%" PRIu64 " frames, %" PRIu64 " wrong)", st.ammo_frames, st.ammo_bad),
				st.ammo_frames >= 120 && st.ammo_bad == 0);
		st.row("e10.draws_matched", double(st.hud_stale), "frames whose native HUD step named no recent model serial (<= 10, a step that lagged)", st.hud_stale <= 10);
		st.row("e10.model_mismatches", double(st.mismatches), "the HUD model equals the presented weapon every frame" + (st.first_mismatch.empty() ? std::string() : " (first: " + st.first_mismatch + ")"),
				st.mismatches == 0);
		const bool loaded = st.g.native_hud != nullptr && st.g.native_hud->is_ready() && !st.g.native_hud->has_failed();
		st.row("e10.hud_loaded", loaded ? 1.0 : 0.0, "the native HUD built hudmpscreen, hudtdmscreen and crosshairdefault", loaded);
		return true;
	});
	select_slot(0);
}

std::optional<net::LoadoutRequest> M2aCheck::State::handling_loadout(
		uint8_t p_kit, const std::function<bool(const sw::WeaponSimDef &)> &p_want) const {
	const std::shared_ptr<const host::SharedLevel> level = s.shared_level();
	if (!level || !level->gunplay || g.gunplay == nullptr || g.gunplay->table == nullptr) {
		return std::nullopt;
	}
	const host::LoadoutKit *kit = level->gunplay->loadouts.kit(g.team, p_kit);
	const sw::WeaponTable &t = *g.gunplay->table;
	for (size_t i = 0; kit != nullptr && i < kit->slots[0].size(); ++i) {
		const host::LoadoutItem &item = kit->slots[0][i];
		if (item.def >= t.defs.size()) {
			continue;
		}
		for (size_t k = 0; k <= host::kLoadoutAccessories; ++k) {
			const size_t options = k < host::kLoadoutAccessories ? item.accessories[k].size() : 1;
			for (size_t o = 0; o < options; ++o) {
				std::array<uint32_t, host::kLoadoutAccessories> pick = item.default_accessories;
				if (k < host::kLoadoutAccessories) {
					pick[k] = item.accessories[k][o];
				}
				if (p_want(t.def(item.def, host::loadout_variant(item, pick)))) {
					net::LoadoutRequest q;
					q.kit = p_kit;
					q.items[0] = item.identifier;
					q.accessories = pick;
					return q;
				}
			}
		}
	}
	return std::nullopt;
}

void M2aCheck::State::handling_kit(
		const std::string &p_tag, uint8_t p_kit, const std::function<bool(const sw::WeaponSimDef &)> &p_want) {
	add(p_tag + " loadout", 2.0, [p_tag, p_kit, p_want](State &st, double p_t, bool p_first) {
		if (p_first && st.client() != nullptr) {
			const std::optional<net::LoadoutRequest> q = st.handling_loadout(p_kit, p_want);
			st.hd_found = q.has_value();
			const std::shared_ptr<const host::SharedLevel> level = st.s.shared_level();
			const host::LoadoutKit *kit =
					level && level->gunplay ? level->gunplay->loadouts.kit(st.g.team, p_kit) : nullptr;
			st.note(fmt("%s: catalog %zu items, kit %s with %zu primaries, request %s", p_tag.c_str(),
					level && level->gunplay ? level->gunplay->loadouts.items : size_t(0), kit ? "found" : "missing",
					kit ? kit->slots[0].size() : size_t(0), q ? "sent" : "none"));
			st.client()->send_kit_select(net::KitSelect{ p_kit, st.g.team });
			if (q) {
				st.client()->send_loadout_request(*q);
			}
		}
		return p_t >= 0.3;
	});
	respawn_at([](State &st) { return st.lane ? st.lane->spawn_index : 0u; });
	teleport_lane();
	add(p_tag + " primary", 3.0, [p_tag, p_want](State &st, double, bool p_first) {
		if (p_first) {
			st.mapper().script_select(0);
		}
		if (!st.ready() || st.g.weapon.active_slot != 0) {
			return false;
		}
		const net::WeaponSlotWire &w = st.f().own_weapons_curr.slots[0];
		const sw::WeaponSimDef *d = w.def < st.g.gunplay->table->defs.size()
				? &st.g.gunplay->table->def(w.def, st.f().own_variants[0])
				: nullptr;
		const bool ok = st.hd_found && d != nullptr && p_want(*d);
		st.note(fmt("%s: primary def %u variant %u, kit %u team %u", p_tag.c_str(), unsigned(w.def),
				unsigned(st.f().own_variants[0]), unsigned(st.f().own_kit), unsigned(st.f().own_team)));
		st.row(p_tag + ".loadout", ok ? 1.0 : 0.0, "the kit's loadout picks a primary variant with the mechanic", ok);
		return true;
	});
}

void M2aCheck::State::handling_bipod() {
	const std::string tag = "bipod";
	handling_kit(
			tag, uint8_t(host::KitRole::Support), [](const sw::WeaponSimDef &p_d) { return p_d.supported_shooting; });
	add(tag + " prone spots", 4.0, [](State &st, double, bool) {
		st.hd_spots.clear();
		st.hd_spot = 0;
		const std::shared_ptr<const host::SharedLevel> level = st.s.shared_level();
		if (!level || st.g.world == nullptr || !st.g.gunplay->table->supported_shooting.present) {
			return true;
		}
		const float eye = level->motor.poses[size_t(sim::Pose::Prone)].eye_height;
		std::vector<sim::Vec3> feet;
		if (st.lane) {
			feet.push_back(st.lane->feet);
		}
		for (const sim::SpawnPoint &p : level->spawns) {
			feet.push_back(p.position);
		}
		for (size_t i = 0; i < feet.size() && st.hd_spots.size() < 12; ++i) {
			sim::StaticHit floor;
			if (!st.g.world->ground_below(sim::Vec3{ feet[i][0], feet[i][1] + 1.0f, feet[i][2] }, 3.0f,
						sim::query_mask::kMovement, &floor) ||
					floor.normal[1] < 0.95f) {
				continue;
			}
			for (int a = 0; a < 12; ++a) {
				sw::SupportFrame frame;
				frame.feet = floor.position;
				frame.yaw = (i == 0 && st.lane ? sim::yaw_radians(st.lane->yaw) : 0.0f) +
						float(a) * 30.0f * float(bf3::core::kDegToRad);
				frame.reference_height = eye;
				frame.pose = sim::Pose::Prone;
				if (sw::probe_support(
							*st.g.world, sim::query_mask::kMovement, st.g.gunplay->table->supported_shooting, frame)
								.found) {
					st.hd_spots.emplace_back(floor.position, frame.yaw);
					break;
				}
			}
		}
		return true;
	});
	add(tag + " prone", 50.0, [tag](State &st, double p_t, bool p_first) {
		if (st.hd_spot >= st.hd_spots.size()) {
			st.row(tag + ".spot", double(st.hd_spots.size()),
					"a spot where the bipod probe finds support and the soldier can lie prone", false);
			return true;
		}
		if (p_first) {
			st.hd_t = -10.0f;
		}
		const std::pair<sim::Vec3, float> &spot = st.hd_spots[st.hd_spot];
		if (st.hd_t < 0.0f) {
			st.hd_t = float(p_t);
			st.mapper().set_requested_pose(sim::Pose::Stand);
			net::DebugRequest q;
			q.kind = net::DebugKind::Teleport;
			q.position = sim::Vec3{ spot.first[0], spot.first[1] + 0.05f, spot.first[2] };
			q.yaw = sim::quantize_yaw(spot.second);
			st.mapper().script_view(spot.second, 0.0f);
			st.send(q);
			return false;
		}
		const double since = p_t - double(st.hd_t);
		if (since >= 0.5) {
			st.mapper().set_requested_pose(sim::Pose::Prone);
		}
		if (since >= 2.0 && st.ready() && st.f().own_curr.pose == sim::Pose::Prone) {
			return true;
		}
		if (since >= 4.0) {
			++st.hd_spot;
			st.hd_t = -10.0f;
		}
		return false;
	});
	add(tag + " deploy", 4.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mapper().script_hold(Action::Ads, true);
		}
		st.hd_t = float(p_t);
		return st.f().own_supported || p_t >= 3.0;
	});
	add(tag + " rows", 2.0, [tag](State &st, double p_t, bool) {
		if (p_t < 1.0) {
			return false;
		}
		const bool supported = st.f().own_supported;
		st.row(tag + ".supported", supported ? double(st.hd_t) : -1.0,
				"prone with the aim key held, the predicted supported-shooting record is supported within 3 s "
				"(SupportDelayProne 0.3 s; value: seconds)",
				supported);
		st.save_shot("handling_bipod");
		st.mapper().script_hold(Action::Ads, false);
		st.mapper().set_requested_pose(sim::Pose::Stand);
		return true;
	});
	add(tag + " stand", 4.0, [](State &st, double p_t, bool) {
		return p_t >= 0.5 && !st.f().own_supported && st.f().own_curr.pose == sim::Pose::Stand && st.ready();
	});
}

void M2aCheck::State::handling_breath() {
	const std::string tag = "breath";
	handling_kit(tag, uint8_t(host::KitRole::Recon), [](const sw::WeaponSimDef &p_d) { return p_d.breath_control; });
	add(tag + " aim", 4.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mapper().script_hold(Action::Ads, true);
		}
		return p_t >= 1.5 && st.g.weapon.zoomed;
	});
	const auto sway = [](State &st, double p_t, bool p_first) {
		const ViewAngles v = st.mapper().view();
		if (p_first) {
			st.hd_yaw = v.yaw;
			st.hd_pitch = v.pitch;
			st.hd_moved = 0.0f;
		}
		st.hd_moved = std::max(st.hd_moved, std::max(std::fabs(v.yaw - st.hd_yaw), std::fabs(v.pitch - st.hd_pitch)));
		return p_t >= 1.5;
	};
	add(tag + " sway", 3.0, sway);
	add(tag + " sway row", 1.0, [tag](State &st, double, bool) {
		st.row(tag + ".sway_moves", double(st.hd_moved),
				"zoomed and still, the scope sway moves the view over 1.5 s (rad; notes R-C4 B)", st.hd_moved > 1e-4f);
		st.hd_holds = st.g.breath_holds;
		st.hd_ins = st.g.audio != nullptr ? st.g.audio->stats().breath.ins : 0;
		st.mapper().script_hold(InputAction::BreathControl, true);
		return true;
	});
	add(tag + " hold", 2.0, [](State &, double p_t, bool) { return p_t >= 0.8; });
	add(tag + " held sway", 3.0, sway);
	add(tag + " rows", 2.0, [tag](State &st, double p_t, bool) {
		if (p_t < 0.2) {
			return false;
		}
		st.row(tag + ".hold_started", double(st.g.breath_holds - st.hd_holds),
				"the breath key held while zoomed and still starts one hold (notes R-C4 A2)",
				st.g.breath_holds == st.hd_holds + 1u);
		st.row(tag + ".held_freezes", double(st.hd_moved),
				"0.8 s into the hold the scope sway stands still over 1.5 s (rad; R-C4 A6 and B2)",
				st.hd_moved < 1e-5f);
		const uint64_t ins = st.g.audio != nullptr ? st.g.audio->stats().breath.ins : 0;
		st.row(tag + ".breathe_in", double(ins - st.hd_ins),
				"the hold posted the BreathControl patch's breathe-in event once (notes R5-AU2 D6)",
				ins == st.hd_ins + 1u);
		st.save_shot("handling_breath");
		st.mapper().script_hold(InputAction::BreathControl, false);
		st.mapper().script_hold(Action::Ads, false);
		return true;
	});
}

void M2aCheck::State::handling_takedown() {
	const std::string tag = "takedown";
	add(tag + " kit", 2.0, [](State &st, double p_t, bool p_first) {
		if (p_first && st.client() != nullptr) {
			st.client()->send_kit_select(net::KitSelect{ uint8_t(host::KitRole::Assault), st.g.team });
		}
		return p_t >= 0.3;
	});
	respawn_at([](State &st) { return st.lane ? st.lane->spawn_index : 0u; });
	teleport_lane();
	select_slot(7);
	add(tag + " target", 10.0, [](State &st, double, bool p_first) {
		if (p_first) {
			const sim::SoldierState &o = st.f().own_curr;
			const float yaw = st.mapper().view().yaw;
			sim::Vec3 at = { o.position[0] + std::sin(yaw) * 1.5f, o.position[1],
				o.position[2] + std::cos(yaw) * 1.5f };
			sim::StaticHit floor;
			if (st.g.world != nullptr &&
					st.g.world->ray({ at[0], at[1] + 1.5f, at[2] }, { 0.0f, -4.0f, 0.0f }, sim::query_mask::kMovement,
							&floor)) {
				at[1] = at[1] + 1.5f - 4.0f * floor.fraction;
			}
			net::DebugRequest q;
			q.kind = net::DebugKind::SpawnTarget;
			q.slot = 0;
			q.position = at;
			q.yaw = sim::quantize_yaw(yaw);
			q.pose = sim::Pose::Stand;
			st.send(q);
		}
		if (!st.poll_report()) {
			return false;
		}
		st.note("takedown: SpawnTarget " + std::string(st.report.ok ? "ok: " : "refused: ") + st.report.text);
		return true;
	});
	wait(0.5);
	add(tag + " knife", 3.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mark();
			const sim::SoldierState &o = st.f().own_curr;
			const float yaw = st.mapper().view().yaw;
			st.aim_at(st.eye(),
					{ o.position[0] + std::sin(yaw) * 1.5f, o.position[1] + 1.2f,
							o.position[2] + std::cos(yaw) * 1.5f });
		}
		if (st.reaches(p_t, 0.2)) {
			st.mapper().script_press(Action::Fire);
		}
		if (st.reaches(p_t, 0.7)) {
			st.save_shot("handling_takedown");
		}
		return p_t >= 2.2;
	});
	add(tag + " rows", 1.0, [tag](State &st, double, bool) {
		uint32_t shot_tick = 0;
		for (size_t i = st.mark_server; i < st.g.server_shots.size() && shot_tick == 0; ++i) {
			if (st.g.server_shots[i].shot.weapon_slot == 7) {
				shot_tick = st.g.server_shots[i].tick;
			}
		}
		const ServerShotRecorder::Damage *kill = nullptr;
		uint32_t other_hits = 0;
		for (size_t i = st.mark_damage; i < st.g.server_damage.size(); ++i) {
			const ServerShotRecorder::Damage &d = st.g.server_damage[i];
			if (d.event.attacker_slot != st.g.own_slot || d.event.target != 0) {
				continue;
			}
			if (d.event.kind == sw::DamageKind::Direct && kill == nullptr) {
				kill = &d;
			} else {
				++other_hits;
			}
		}
		const double delay = kill != nullptr && shot_tick != 0 ? double(kill->tick - shot_tick) / 60.0 : -1.0;
		st.note(fmt("takedown: active slot %u, own shots %llu since the mark, %zu server shots since the mark",
				unsigned(st.g.weapon.active_slot), (unsigned long long)(st.g.own_shots_seen - st.mark_own_shots),
				st.g.server_shots.size() - st.mark_server));
		st.note(fmt("takedown: knife round at tick %u, %s, %u other hits on the target, %zu server damage events",
				shot_tick, kill != nullptr ? "a Direct kill event" : "no Direct event", other_hits,
				st.g.server_damage.size() - st.mark_damage));
		st.row(tag + ".killed_after_delay", delay,
				"a knife round 1.5 m behind the enemy target kills it with one Direct DamageEvent KillDelay (1 s) "
				"after the round, nothing before (s; notes R3-A8 D)",
				kill != nullptr && kill->applied && kill->health_after <= 0.0f && delay >= 0.99 && delay <= 1.04 &&
						other_hits == 0);
		return true;
	});
}

void M2aCheck::State::build_handling_lane() {
	add("handling: range lane", 5.0, [](State &st, double, bool) {
		if (st.g.world != nullptr && st.s.shared_level() != nullptr) {
			st.lane = sw::find_range_lane(*st.g.world, st.s.shared_level()->spawns, st.f().eye_height_curr, 20.0f);
		}
		return true;
	});
}

void M2aCheck::State::build_handling() {
	build_handling_lane();
	handling_bipod();
	handling_breath();
	add("handling: restore", 2.0, [](State &st, double p_t, bool p_first) {
		if (p_first && st.client() != nullptr) {
			st.client()->send_kit_select(net::KitSelect{ st.g.kit, st.g.team });
		}
		return p_t >= 0.3;
	});
}

void M2aCheck::State::build_ads() {
	add("ads: lane", 5.0, [](State &st, double, bool) {
		if (st.g.world != nullptr && st.s.shared_level() != nullptr) {
			st.lane = sw::find_range_lane(*st.g.world, st.s.shared_level()->spawns, st.f().eye_height_curr, 30.0f);
		}
		return true;
	});
	teleport_lane();
	select_slot(0);
	full_magazine();
	add("ads: hip viewmodel fov", 2.0, [](State &st, double p_t, bool) {
		if (p_t < 0.2) {
			return false;
		}
		const Bf3Viewmodel *vm = st.g.own_viewmodel();
		const bf3::render::ViewmodelItem *item = vm != nullptr ? vm->current_item() : nullptr;
		const double want = item != nullptr ? double(item->render_fov) : -1.0;
		const double weapon = vm != nullptr ? double(vm->applied_weapon_fov()) : -1.0, arms = vm != nullptr ? double(vm->applied_arms_fov()) : -1.0;
		st.row("e19.viewmodel_fov_hip", weapon, fmt("the viewmodel's FOV (weapon %.2f, arms %.2f) == the item's RenderFov %.1f at hip", weapon, arms, want),
				item != nullptr && std::fabs(weapon - want) <= 0.05 && std::fabs(arms - want) <= 0.05 && std::fabs(want - 55.0) <= 1e-3);
		return true;
	});
	for (const bool in : { true, false }) {
		const std::string tag = in ? "in" : "out";
		add("ads " + tag, 3.0, [in](State &st, double p_t, bool p_first) {
			if (p_first) {
				st.samples.clear();
				st.mapper().script_hold(Action::Ads, in);
			}
			st.sample(p_t);
			return p_t >= 1.0;
		});
		add("ads " + tag + " rows", 1.0, [in, tag](State &st, double, bool) {
			const Bf3Viewmodel *vm = st.g.own_viewmodel();
			const bf3::anim::AdsParams p = vm != nullptr ? vm->ads_params() : bf3::anim::AdsParams();
			const double target = in ? double(p.zoom_fov) : double(p.hip_fov);
			const double fov_time = in ? double(p.fov_in_seconds) : double(p.fov_out_seconds);

			size_t i0 = st.samples.size(), ir = st.samples.size();
			for (size_t i = 0; i < st.samples.size(); ++i) {
				if (i0 == st.samples.size() && st.samples[i].zoomed == in) {
					i0 = i;
				}
				if (i0 < st.samples.size() && ir == st.samples.size() && std::fabs(double(st.samples[i].fov) - target) <= 0.05) {
					ir = i;
				}
			}
			const double end = st.samples.empty() ? 0.0 : double(st.samples.back().fov);
			st.row(std::string("e19.fov_") + (in ? "aimed" : "hip"), end, fmt("== the %s FOV %.1f +- 0.05", in ? "zoom" : "hip", target), std::fabs(end - target) <= 0.05);
			const bool found = i0 < st.samples.size() && ir < st.samples.size();

			std::vector<double> dts;
			for (size_t i = i0; found && i <= ir; ++i) {
				dts.push_back(st.samples[i].dt);
			}
			std::sort(dts.begin(), dts.end());
			const double frame = dts.empty() ? 0.0 : dts[dts.size() / 2];

			const double elapsed = found ? st.samples[ir].t - st.samples[i0].t + st.samples[ir].dt : -1.0;
			st.row("e19.fov_" + tag + "_s", elapsed,
					fmt("reached the FOV time %.3f s +- 1 display frame (%.4f s) after the presented ADS level changed", fov_time, frame),
					found && std::fabs(elapsed - fov_time) <= frame + 1e-6);
			const double latency = i0 < st.samples.size() ? st.samples[i0].t : -1.0;
			st.row("e19.ads_" + tag + "_latency_s", latency, "the press reached the presented ADS level (input -> command tick -> prediction -> frame; <= 0.1 s)",
					latency >= 0.0 && latency <= 0.1);
			if (in) {
				const float scale = vm != nullptr ? vm->look_scale() : 0.0f;
				st.row("e19.look_scale", double(scale), fmt("== LookSpeedMultiplier aimed %.3f", double(p.look_speed_zoom)), std::fabs(scale - p.look_speed_zoom) <= 1e-4f);
				const double sens = double(st.mapper().mouse_sensitivity) / std::max(1e-9, double(st.g.base_sensitivity));
				st.row("e19.mouse_scaled", sens, "the mapper's mouse sensitivity follows the look scale", std::fabs(sens - double(scale)) <= 1e-4);
			}
			return true;
		});
	}

	automatic_mode();
	add("ads: recoil", 6.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.frames_checked = st.mismatches = 0;
			st.first_damage = 0;
			st.t_mark = 0;
			st.samples.clear();
		}
		st.mapper().script_hold(Action::Ads, p_t >= 1.2);
		st.mapper().script_hold(Action::Fire, (p_t >= 0.2 && p_t < 0.8) || (p_t >= 1.6 && p_t < 2.2));
		Camera3D *cam = st.s.cameras().first_person();
		const Bf3Viewmodel *vm = st.g.own_viewmodel();
		if (cam != nullptr && vm != nullptr && st.g.weapon.valid && vm->is_visible()) {
			double yaw = 0, pitch = 0;
			camera_view_angles_of(cam, yaw, pitch);
			const ViewAngles &v = st.mapper().view();
			double dy = yaw - double(v.yaw);
			dy = std::remainder(dy, 2.0 * kPi);
			const double rp = (pitch - double(v.pitch)) / bf3::core::kDegToRad - double(vm->output().camera_recoil_pitch_deg);
			const double ry = dy / bf3::core::kDegToRad - double(vm->output().camera_recoil_yaw_deg);
			const double err = std::max(std::fabs(rp - double(st.g.weapon.recoil.pitch)), std::fabs(ry - double(st.g.weapon.recoil.yaw)));
			++st.frames_checked;
			st.first_damage = std::max(st.first_damage, err);
			st.t_mark = std::max(st.t_mark, double(std::fabs(st.g.weapon.recoil.pitch)));
			st.mismatches += err > 1e-4 ? 1 : 0;
		}
		st.sample(p_t);
		return p_t >= 2.2;
	});

	add("ads: springs", 4.0, [](State &st, double p_t, bool) {
		st.mapper().script_hold(Action::Ads, false);
		st.sample(2.2 + p_t);
		return p_t >= 3.0;
	});
	add("ads: recoil rows", 1.0, [](State &st, double, bool) {
		st.row("e19.recoil_offset", st.first_damage,
				fmt("|camera - view - kick - presented recoil| <= 1e-4 deg every frame (%" PRIu64 " frames, %" PRIu64 " over; largest presented recoil pitch %.3f deg)",
						st.frames_checked, st.mismatches, st.t_mark),
				st.frames_checked >= 30 && st.mismatches == 0 && st.t_mark > 0.2);
		const bf3::anim::ViewmodelTuning &t = st.g.vm_tuning;
		const double settle = std::max({ double(t.bob.settle_seconds), double(t.kick.settle_seconds),
				double(t.camera_recoil.settle_seconds) });

		size_t last = st.samples.size();
		for (size_t i = 1; i < st.samples.size(); ++i) {
			if (st.samples[i].shot_cues != st.samples[i - 1].shot_cues) {
				last = i;
			}
		}
		size_t rest = st.samples.size();
		for (size_t i = last; i < st.samples.size(); ++i) {
			if (st.samples[i].at_rest) {
				rest = i;
				break;
			}
		}
		double frame = 0;
		for (size_t i = last; i < st.samples.size() && i <= rest; ++i) {
			frame = std::max(frame, st.samples[i].dt);
		}
		const bool found = last < st.samples.size() && rest < st.samples.size();
		const double took = found ? st.samples[rest].t - st.samples[last].t : -1.0;
		st.row("e19.springs_settle_s", took, fmt("the springs at rest within the longest configured settle time %.2f s (+ 1 frame) of the last shot", settle),
				found && took <= settle + frame + 1e-6);
		return true;
	});
	wait_ready("ads: ready", 6.0);

	add("ads while deploying", 4.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.samples.clear();
			st.mapper().script_select(1);
			st.mapper().script_hold(Action::Ads, true);
		}
		st.sample(p_t);
		if (p_t >= 2.5) {
			st.mapper().script_hold(Action::Ads, false);
			return true;
		}
		return false;
	});
	add("ads deploy rows", 1.0, [](State &st, double, bool) {
		const Bf3Viewmodel *vm = st.g.own_viewmodel();
		const bf3::anim::AdsParams p = vm != nullptr ? vm->ads_params() : bf3::anim::AdsParams();
		uint32_t deploying = 0, zoomed = 0, allowed = 0, zoomed_after = 0;
		float lowest = 1000.0f;
		for (const Sample &x : st.samples) {
			if (x.phase == sw::WeaponPhase::Deploying) {
				++deploying;
				zoomed += x.zoomed ? 1 : 0;
				allowed += x.ads_allowed ? 1 : 0;
				lowest = std::min(lowest, x.fov);
			} else if (x.phase == sw::WeaponPhase::Ready && x.zoomed) {
				++zoomed_after;
			}
		}
		st.row("e19.deploy_frames", double(deploying), "frames presented while deploying with ADS held (> 5)", deploying > 5);
		st.row("e19.ads_refused_deploying", double(zoomed + allowed),
				fmt("no presented zoom (%u) and ads_allowed false (%u allowed) while deploying; the FOV stayed at the hip %.1f (lowest %.2f)", zoomed, allowed, double(p.hip_fov),
						double(lowest)),
				deploying > 5 && zoomed == 0 && allowed == 0 && std::fabs(double(lowest) - double(p.hip_fov)) <= 0.05);
		st.row("e19.zoom_after_deploy", double(zoomed_after), "the held ADS zooms once the deploy has ended (frames)", zoomed_after > 0);
		return true;
	});
	select_slot(0);

	add("ads while sprinting", 4.0, [](State &st, double p_t, bool p_first) {
		Camera3D *cam = st.s.cameras().first_person();
		if (p_first) {
			st.fov_samples.clear();
			st.counter = 0;
			st.mapper().script_hold(InputAction::Forward, true);
			st.mapper().script_hold(InputAction::Sprint, true);
		}
		if (p_t >= 1.0) {
			st.mapper().script_hold(Action::Ads, true);
			st.fov_samples.push_back({ p_t, cam != nullptr ? float(cam->get_fov()) : 0.0f });
			const bool sprinting = (st.f().own_curr.flags & sim::soldier_flags::kSprinting) != 0;
			st.counter += sprinting ? 1u : 0u;
		}
		if (p_t >= 1.8) {
			st.mapper().script_hold(Action::Ads, false);
			st.mapper().script_hold(InputAction::Forward, false);
			st.mapper().script_hold(InputAction::Sprint, false);
			return true;
		}
		return false;
	});
	add("ads sprint rows", 1.0, [](State &st, double, bool) {
		const Bf3Viewmodel *vm = st.g.own_viewmodel();
		const bf3::anim::AdsParams p = vm != nullptr ? vm->ads_params() : bf3::anim::AdsParams();
		float lowest = 1000.0f;
		for (const auto &[t, fov] : st.fov_samples) {
			(void)t;
			lowest = std::min(lowest, fov);
		}
		st.row("e19.sprint_frames", double(st.counter), "the soldier sprinted while ADS was asked (frames)", st.counter > 10);
		st.row("e19.ads_refused_sprinting", double(lowest), fmt("the FOV stayed at the hip %.1f while sprinting", double(p.hip_fov)),
				st.counter > 10 && std::fabs(double(lowest) - double(p.hip_fov)) <= 0.05);
		return true;
	});
	wait_ready("ads: ready", 6.0);
}

void M2aCheck::State::build_play() {
	add("play", options.play_seconds + 60.0, [](State &st, double p_t, bool p_first) {
		InputMapper &mp = st.mapper();
		if (p_first) {
			st.play_team_at_start = st.g.own_team;
			st.deaths_mark = st.g.deaths;
			st.play_shot_taken.fill(false);
			st.play_shot_distance.fill(1e9f);
			st.play_shot_retakes.fill(0);
			st.play_fall_deaths = 0;
			st.play_last_fall = -1000;
			st.play_fall_drops = 0;
			st.play_fall_retries_left = 0;
			st.play_dead_since = -1;
			st.mark();
		}
		const double T = st.options.play_seconds;
		if (p_t >= T) {
			st.release_weapon_input();
			mp.release_all();
			return true;
		}
		const double seg = std::fmod(p_t, 30.0);
		const int slice = int(p_t / 5.0) % 6;

		if (!st.g.alive) {
			st.release_weapon_input();
			mp.release_all();
			st.play_fall_retries_left = 0;
			if (st.play_dead_since < 0) {
				st.play_dead_since = p_t;
			}
			if (!st.play_shot_taken[4] && st.g.dead && p_t - st.play_dead_since >= 1.5) {
				st.play_shot_taken[4] = st.save_shot("gx_death");
			}
			return false;
		}
		st.play_dead_since = -1;

		if (p_t - st.play_last_fall < 8.0) {
			st.release_weapon_input();
			mp.release_all();
			st.poll_report();
			return false;
		}
		if (st.play_fall_retries_left > 0) {
			--st.play_fall_retries_left;
			st.note(fmt("alive after fall %u: health %.1f, dropping again", st.play_fall_deaths, double(st.f().own_curr.health)));
			st.play_drop(p_t);
			st.poll_report();
			return false;
		}
		if (st.play_team_at_start != 0 && st.g.own_team != st.play_team_at_start) {
			st.play_team_switched = true;
		}

		mp.script_hold(InputAction::Forward, slice == 0 || slice == 1 || slice == 4);
		mp.script_hold(InputAction::Sprint, slice == 1);
		mp.script_hold(InputAction::Right, slice == 2);
		mp.script_hold(InputAction::Back, slice == 3);
		mp.script_hold(InputAction::Left, slice == 4);
		if (std::fmod(p_t, 13.0) < st.dt) {
			mp.script_press(InputAction::Jump);
		}
		if (std::fmod(p_t, 47.0) < st.dt || std::fmod(p_t + 3.0, 47.0) < st.dt) {
			mp.script_press(InputAction::Crouch);
		}

		std::array<host::PresentedSoldier, net::kMaxSlots> others{};
		const size_t n = host::present_others(st.f(), st.now_ns, others);
		const sim::Vec3 eye = st.eye();
		int nearest = -1;
		float best = 80.0f;
		for (size_t i = 0; i < n; ++i) {
			const float d = vdist(others[i].position, eye);
			const uint8_t team = st.g.slot_team[others[i].slot];
			if (team != 0 && team == st.g.own_team) {
				continue;
			}
			if (others[i].mode != sim::MoveMode::Dead && d < best) {
				best = d;
				nearest = int(i);
			}
		}
		const double cyc = std::fmod(p_t, 8.0);
		const bool engage = cyc >= 5.5 && nearest >= 0 && st.g.weapon.valid && st.g.weapon.active_slot <= 1;
		if (engage) {
			const host::PresentedSoldier &o = others[size_t(nearest)];
			st.aim_at(eye, { o.position[0], o.position[1] + std::max(0.5f, o.eye_height - 0.35f), o.position[2] });
			mp.script_hold(InputAction::Forward, false);
			mp.script_hold(InputAction::Sprint, false);
			mp.script_hold(Action::Fire, std::fmod(cyc, 0.7) < 0.4);
			mp.script_hold(Action::Ads, int(p_t / 8.0) % 2 == 1);

			bool seen = st.g.world == nullptr;
			const sim::Vec3 aim = { o.position[0], o.position[1] + std::max(0.5f, o.eye_height - 0.35f), o.position[2] };
			if (!seen) {

				const float dx = o.position[0] - eye[0], dz = o.position[2] - eye[2];
				const float dl = std::max(1e-3f, std::sqrt(dx * dx + dz * dz));
				const float px = -dz / dl * 0.3f, pz = dx / dl * 0.3f;
				const float chest = std::max(0.4f, o.eye_height - 0.35f);
				const std::array<sim::Vec3, 5> points{ { { 0.0f, std::max(0.5f, o.eye_height - 0.1f), 0.0f }, { 0.0f, chest, 0.0f },
						{ 0.0f, 0.45f * std::max(0.9f, o.eye_height), 0.0f }, { px, chest, pz }, { -px, chest, -pz } } };
				seen = true;
				for (const sim::Vec3 &q : points) {
					const sim::Vec3 to = { o.position[0] + q[0], o.position[1] + q[1], o.position[2] + q[2] };
					seen = seen && !st.g.world->ray(eye, { to[0] - eye[0], to[1] - eye[1], to[2] - eye[2] }, sim::query_mask::kAll);
				}
			}
			const bool framed = seen && best < 45.0f && st.g.crowd_built && st.centred(Vector3(aim[0], aim[1], aim[2]), 0.1f);
			const auto nearer = [&](size_t p_k) { return best < st.play_shot_distance[p_k] - 4.0f && st.play_shot_retakes[p_k] < 8; };

			const bool firefight_fallback = !st.play_shot_taken[3] && p_t >= T - 60.0;
			if (cyc >= 6.5 && ((framed && nearer(3)) || firefight_fallback) && st.save_shot("gx_firefight")) {
				st.play_shot_taken[3] = true;
				st.play_shot_distance[3] = best;
				if (framed) {
					++st.play_shot_retakes[3];
				}
			}
			if (!st.g.weapon.zoomed) {
				st.play_zoomed_since = -1;
			} else if (st.play_zoomed_since < 0) {
				st.play_zoomed_since = p_t;
			}

			const bool between_bursts = std::fmod(cyc, 0.7) >= 0.55;

			const bool ads_fallback = !st.play_shot_taken[1] && p_t >= T - 60.0;
			if (int(p_t / 8.0) % 2 == 1 && st.play_zoomed_since >= 0 && p_t - st.play_zoomed_since >= 0.4 && between_bursts &&
					((framed && nearer(1)) || ads_fallback) && st.save_shot("gx_ads")) {
				st.play_shot_taken[1] = true;
				st.play_shot_distance[1] = best;
				if (framed) {
					++st.play_shot_retakes[1];
				}
			}
		} else {
			mp.script_hold(Action::Fire, false);
			mp.script_hold(Action::Ads, false);
			const float yaw = float(std::fmod(p_t * 0.35, 2.0 * kPi));
			mp.script_view(yaw, float(0.08 * std::sin(p_t * 0.7)));
		}

		if (!st.play_shot_taken[0] && p_t >= 6.0 && st.ready() && !st.g.weapon.zoomed) {
			st.play_shot_taken[0] = st.save_shot("gx_hip");
		}
		if (seg >= 20.0 && seg < 20.0 + st.dt) {
			mp.script_press(Action::Reload);
		}
		if (!st.play_shot_taken[2] && seg >= 20.5 && seg < 22.0 && st.g.weapon.phase == sw::WeaponPhase::Reloading) {
			st.play_shot_taken[2] = st.save_shot("gx_reload");
		}
		const double cyc40 = std::fmod(p_t, 40.0);
		if (cyc40 >= 10.0 && cyc40 < 10.0 + st.dt) {
			mp.script_select(1);
		} else if (cyc40 >= 14.0 && cyc40 < 14.0 + st.dt) {
			mp.script_select(0);
		}
		const double cyc60 = std::fmod(p_t, 60.0);
		if (cyc60 >= 33.0 && cyc60 < 33.0 + st.dt) {
			mp.script_select(6);
		} else if (cyc60 >= 35.0 && cyc60 < 35.4 && st.g.weapon.active_slot == 6) {
			mp.script_hold(Action::Fire, true);
		} else if (cyc60 >= 35.4 && cyc60 < 35.4 + st.dt) {
			mp.script_hold(Action::Fire, false);
		} else if (cyc60 >= 38.0 && cyc60 < 38.0 + st.dt) {
			mp.script_select(7);
		} else if (cyc60 >= 39.0 && cyc60 < 39.0 + st.dt) {
			mp.script_press(Action::Fire);
		} else if (cyc60 >= 40.0 && cyc60 < 40.0 + st.dt) {
			mp.script_select(0);
		}

		if (p_t >= 120.0 && p_t < 120.0 + st.dt) {
			mp.script_press(Action::Kit);
			mp.script_press(Action::Team);
		}

		if (p_t - st.play_last_fall >= 70.0 && p_t >= 50.0 && p_t < T - 40.0) {
			++st.play_fall_deaths;
			st.play_fall_retries_left = 3;
			st.play_drop(p_t);
		}
		st.poll_report();
		return false;
	});
	add("play rows", 1.0, [](State &st, double, bool) {
		const host::ClientStats &cs = st.f().stats;
		const uint64_t deaths = st.g.deaths - st.deaths_mark;
		st.row("play.seconds", st.options.play_seconds, "the scripted run ran its length", true);
		st.row("play.fall_deaths_asked", double(st.play_fall_deaths), fmt(">= 3 falls (%u drops of 60 m)", st.play_fall_drops), st.play_fall_deaths >= 3);
		st.row("play.deaths", double(deaths), ">= the falls (Death events with kOwnVictim)", deaths >= st.play_fall_deaths && deaths >= 3);
		st.row("play.respawns", double(st.g.respawns), ">= 3 lives after the first", st.g.respawns >= 3);
		st.row("play.own_shots", double(st.g.own_shots_seen - st.mark_own_shots), ">= 50 OwnShot events", st.g.own_shots_seen - st.mark_own_shots >= 50);
		st.row("play.kills", double(st.g.kills), "kills by the player (reported)", true);
		st.row("play.team_kills", double(st.g.team_kills[1] + st.g.team_kills[2]), fmt("US %u : RU %u (reported)", st.g.team_kills[1], st.g.team_kills[2]), true);
		st.row("play.team_switch", st.play_team_switched ? 1.0 : 0.0, "K / T at 120 s: the next life spawned on the other team", st.play_team_switched);
		st.row("play.viewmodel_built", st.g.vm[0] != nullptr && st.g.vm[1] != nullptr ? 1.0 : 0.0, "both team viewmodels built", st.g.vm[0] != nullptr && st.g.vm[1] != nullptr);
		st.row("play.vm_unmapped_frames", double(st.g.vm_unmapped), "every presented def had a viewmodel item", st.g.vm_unmapped == 0);
		const bool hud_loaded = st.g.native_hud != nullptr && st.g.native_hud->is_ready() && !st.g.native_hud->has_failed();
		st.row("play.hud_loaded", hud_loaded ? 1.0 : 0.0, "the native HUD built", hud_loaded);
		st.row("play.events_overflow", double(cs.events_overflow), "== 0 (E14's gate)", cs.events_overflow == 0);
		st.row("play.bad_gunplay_events", double(cs.bad_gunplay_events), "== 0", cs.bad_gunplay_events == 0);
		st.row("play.events_drained", double(st.g.events_drained), "> 0 events flowed", st.g.events_drained > 0);
		st.row("play.remote_shots", double(st.g.remote_shots_seen), "> 0 RemoteShot events (bt's bots fire)", st.g.remote_shots_seen > 0);
		st.row("play.killed_by_enemy", double(st.g.deaths_by_enemy), "own deaths by another soldier (>= 1 with bt's bots: they fight back)",
				st.g.deaths_by_enemy >= 1);
		st.row("play.firefight_bots", double(st.g.firefight_bots), "bt's firefight bots in the match (reported)", true);
		const bool crowd_ok = st.g.crowd != nullptr && st.g.crowd_built;
		st.row("play.crowd_built", crowd_ok ? 1.0 : 0.0, "tp's 3p soldiers drawn (Bf3GameCrowd built; the capsules hidden)", crowd_ok);
		if (crowd_ok) {
			const GameCrowdStats cr = st.g.crowd->stats();
			st.row("play.crowd_frames", double(cr.frames), fmt("crowd steps (%" PRIu64 " frozen, %u unknown weapons; reported)", cr.frozen_frames, cr.unknown_weapons), cr.frames > 0);
		}
		const bool fx_ok = st.g.fx != nullptr && st.g.fx->built();
		st.row("play.fx_built", fx_ok ? 1.0 : 0.0, "fx3's effects built (Bf3GameFx)", fx_ok);
		if (fx_ok) {
			const GameFxStats fs = st.g.fx->stats();
			st.row("play.fx_muzzles", double(fs.triggers.muzzle_starts),
					fmt("muzzle starts (%" PRIu64 " remote shots without a crowd muzzle; %" PRIu64 " own 1p muzzles from fx3, %" PRIu64 " from the stand-in)", fs.triggers.muzzle_fallbacks,
							st.g.own_muzzles_fx, st.g.own_muzzles_standin),
					fs.triggers.muzzle_starts > 0);

			st.row("play.fx_impacts", double(fs.triggers.impacts), fmt("impact cells started (%" PRIu64 " decals; %" PRIu64 " double starts reported: shot ids reused across a respawn)",
																		   fs.triggers.decals, fs.triggers.double_starts),
					fs.triggers.impacts > 0);
		}
		const bool audio_ok = st.g.audio != nullptr && st.g.audio->built();
		st.row("play.audio_built", audio_ok ? 1.0 : 0.0, "au3's game audio built (Bf3GameAudio)", audio_ok);
		if (audio_ok) {
			const GameAudioStats as = st.g.audio->stats();
			st.row("play.audio_mixed_s", double(as.mixer_frames) / double(ba::kMixRate), fmt("seconds mixed (peak %u voices, %" PRIu64 " impacts, %" PRIu64 " reloads)", as.peak_instances,
																							  as.impacts.impacts, as.router.reloads),
					as.mixer_frames > 0);

			const bool gate_late = env_is_one("OPENBF3_AU3_GATE_LATE");
			st.row("play.audio_late_commands", double(as.late_commands),
					gate_late ? "== 0 (game-thread stalls over the 21.3 ms lead)" : "game-thread stalls over the 21.3 ms lead (wall clock: reported; OPENBF3_AU3_GATE_LATE=1 gates it)",
					!gate_late || as.late_commands == 0);
		}
		st.row("play.weapon_reconciliations", double(cs.weapon_reconciliations), "reported", true);
		st.row("play.kit_selects", double(st.g.kit_selects_sent), ">= 1 KitSelect sent after Spawned", st.g.kit_selects_sent >= 1);
		const uint32_t taken = uint32_t(std::count(st.play_shot_taken.begin(), st.play_shot_taken.end(), true));
		st.row("play.screenshots", double(taken),
				st.options.shots_dir.empty() ? "no --m2a-shots dir (reported)"
											 : fmt("5 (hip, ADS, reload, firefight, death; the firefight bot at %.1f m, the ADS one at %.1f m, the nearest of %u / %u framed%s)",
													   double(st.play_shot_distance[3]), double(st.play_shot_distance[1]), st.play_shot_retakes[3], st.play_shot_retakes[1],
													   std::string(st.play_shot_taken[3] && st.play_shot_retakes[3] == 0 ? "; the firefight shot is the unframed fallback" : "")
															   .append(st.play_shot_taken[1] && st.play_shot_retakes[1] == 0 ? "; the ADS shot is the unframed fallback" : "")
															   .c_str()),
				st.options.shots_dir.empty() || taken >= 5);
		return true;
	});
}

void M2aCheck::State::build_audio() {
	add("audio: built", 20.0, [](State &st, double, bool) { return st.g.audio != nullptr && st.g.audio->built(); });

	respawn_at([](State &) { return 0u; });
	add("audio: range lane", 5.0, [](State &st, double, bool) {
		if (st.g.world != nullptr && st.s.shared_level() != nullptr) {
			st.lane = sw::find_range_lane(*st.g.world, st.s.shared_level()->spawns, st.f().eye_height_curr, 30.0f);
		}
		return true;
	});
	teleport_lane();
	select_slot(0);
	automatic_mode();
	full_magazine();
	add("audio: aim up", 1.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.mapper().script_view(st.mapper().view().yaw, float(kAudioPitchDeg * bf3::core::kDegToRad));
		}
		return p_t >= 0.5;
	});

	add("audio: probe round", 4.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.aorigin_valid = false;
			st.mapper().script_press(Action::Fire);
		}
		for (const host::PresentEvent &e : st.g.events) {
			if (e.kind == host::PresentKind::OwnShot && !st.aorigin_valid) {
				st.aorigin = Vector3(e.pos[0], e.pos[1], e.pos[2]);
				const double yaw = st.mapper().view().yaw, pitch = st.mapper().view().pitch;
				st.adir = Vector3(float(std::sin(yaw) * std::cos(pitch)), float(std::sin(pitch)), float(std::cos(yaw) * std::cos(pitch))).normalized();
				st.aorigin_valid = true;
			}
		}
		return st.aorigin_valid && p_t > 0.3 && st.ready();
	});
	full_magazine();
	add("audio: recorder", 2.0, [](State &st, double, bool) {
		st.ascript = ba::game_check_script();

		st.ascript.timeout_s = std::max(st.ascript.timeout_s, 200.0);
		const sw::WeaponSimDef *d = st.def(st.g.weapon.def);
		if (d != nullptr) {
			const double interval = sw::units_to_seconds(d->modes[std::min<size_t>(st.g.weapon.mode, 3)].interval);
			st.ascript.analysis.shot_interval_s = interval;
			st.ascript.analysis.expected_spacing_frames = interval * double(ba::kMixRate);
		}
		const String path = "res://config/audio_tuning.cfg";
		if (FileAccess::file_exists(path)) {
			bf3::core::Result<ba::AudioTuning> t = ba::parse_audio_tuning(to_std(FileAccess::get_file_as_string(path)));
			if (t) {
				st.atuning = *t;
			} else {
				st.note("audio_tuning.cfg: " + t.error().message + " (defaults)");
			}
		}
		st.acheck = std::make_unique<ba::GameAudioCheck>(st.ascript, ba::kMixRate, st.g.audio->stats().mixer_frames);
		st.acheck->set_guard(st.s.install().write_guard());
		st.acheck->set_shooter(st.g.own_slot);
		st.g.audio->set_check(st.acheck.get());
		st.astep = -1;
		st.abursts_left = 0;
		st.aburst_firing = false;
		st.note(fmt("shooter slot %u at (%.1f, %.1f, %.1f), aim pitch %.0f deg; %zu steps, %u rounds per burst", unsigned(st.g.own_slot), double(st.aorigin.x),
				double(st.aorigin.y), double(st.aorigin.z), kAudioPitchDeg, st.ascript.steps.size(), st.ascript.rounds));
		return true;
	});
	add("audio: run", 400.0, [](State &st, double p_t, bool) {
		const ba::GameCheckScript &sc = st.ascript;
		ba::GameAudioCheck &ck = *st.acheck;
		if (st.aburst_firing) {
			for (const host::PresentEvent &e : st.g.events) {
				st.aburst_shots += e.kind == host::PresentKind::OwnShot ? 1u : 0u;
			}
			if (st.aburst_shots >= sc.rounds || !st.g.alive) {
				st.mapper().script_hold(Action::Fire, false);
				st.aburst_firing = false;
			}
		}
		const bool current_done = st.astep >= 0 && !st.aburst_firing && st.abursts_left == 0 && st.aaudition_started && ck.step_done(uint32_t(st.astep));
		if (st.astep < 0 || current_done) {
			if (st.astep + 1 >= int64_t(sc.steps.size())) {
				return true;
			}
			const ba::GameCheckStep &next = sc.steps[size_t(st.astep + 1)];
			const int32_t need = next.audition ? 0 : int32_t(next.bursts * sc.rounds);
			if (st.g.weapon.valid && st.g.weapon.magazine < need) {
				if (st.ready()) {
					st.mapper().script_press(Action::Reload);
				}
				return false;
			}
			if (!st.ready()) {
				return false;
			}
			++st.astep;
			st.g.listener_position = st.aorigin + st.adir * next.distance_m;
			st.g.listener_forward = -st.adir;
			st.g.listener_override = true;
			ck.begin_step(uint32_t(st.astep), (st.g.listener_position - st.aorigin).length());
			st.astep_t0 = p_t;
			st.anext_burst = p_t + sc.settle_s + sc.analysis.start_s;
			st.abursts_left = next.audition ? 0u : next.bursts;
			st.aaudition_started = !next.audition;
			st.note(fmt("step %s: listener %.1f m on the aim axis at %.1f s", next.name.c_str(), double(next.distance_m), p_t));
			return false;
		}
		const ba::GameCheckStep &cur = sc.steps[size_t(st.astep)];
		if (cur.audition) {
			if (!st.aaudition_started && p_t >= st.astep_t0 + sc.settle_s) {
				std::string err;
				const fx::Vec3 at{ st.aorigin.x, st.aorigin.y, st.aorigin.z };
				if (!st.g.audio->audition(cur.patch, at, &err)) {
					st.note("audition " + cur.name + " refused: " + err);
				}
				st.aaudition_started = true;
			}
			return false;
		}
		if (st.abursts_left > 0 && !st.aburst_firing && p_t >= st.anext_burst && st.ready()) {
			st.aburst_shots = 0;
			st.aburst_firing = true;
			st.mapper().script_hold(Action::Fire, true);
			--st.abursts_left;
			st.anext_burst = std::max(st.anext_burst + sc.burst_period_s, p_t + 0.5);
		}
		return false;
	});
	add("audio: rows", 2.0, [](State &st, double, bool) {
		st.mapper().script_hold(Action::Fire, false);
		st.g.audio->set_check(nullptr);
		st.g.listener_override = false;
		const GameAudioStats as = st.g.audio->stats();
		ba::GameCheckCounters c;
		c.short_blocks = as.short_blocks;
		c.late_blocks = as.late_blocks;
		c.late_commands = as.late_commands;
		c.mixer_refusals = as.router.mixer_refusals;
		const ba::CheckReport rep = ba::analyse_game_check(st.ascript, *st.acheck, c, st.atuning, ba::kMixRate);
		const bool gate_late = env_is_one("OPENBF3_AU3_GATE_LATE");
		for (const ba::CheckRow &r : rep.rows) {
			const bool timing = r.name == "mixer.late_blocks";
			st.row("e7." + r.name, r.value, r.rule + (timing && !gate_late ? " (wall clock: reported on a branch; OPENBF3_AU3_GATE_LATE=1 gates it)" : ""),
					r.pass || (timing && !gate_late));
		}

		uint32_t items = 0, drivers = 0, one_shots = 0;
		for (const std::string &l : st.g.audio->load_report()) {
			if (l.rfind("weapons/", 0) != 0) {
				continue;
			}
			++items;
			drivers += l.find("]: driver") != std::string::npos ? 1u : 0u;
			one_shots += l.find("]: one-shot") != std::string::npos ? 1u : 0u;
		}
		st.row("e7.item1.kit_items", double(items), "12 kit items in the load report", items == 12);
		st.row("e7.item1.forms", double(drivers + one_shots), fmt("every kit item bound: %u drivers (10 firearms), %u one-shots (knife, M67)", drivers, one_shots),
				drivers == 10 && one_shots == 2);
		st.row("e7.item1.program_failures", double(as.program_failures), fmt("== 0 (%u programs)", as.programs), as.program_failures == 0 && as.programs > 0);
		st.row("e7.steps_skipped", double(st.acheck->skipped().size()), "== 0 (every audition item loaded and started)", st.acheck->skipped().empty());
		st.row("e7.dropped_frames", double(st.acheck->dropped_frames()), "== 0 (the recording held the run)", st.acheck->dropped_frames() == 0);
		st.row("e7.ring_overflows", double(as.ring_overflows), "== 0", as.ring_overflows == 0);
		if (!st.options.shots_dir.empty()) {
			const bf3::core::Status w = st.acheck->write_wav(st.options.shots_dir / "gx_e7.wav");
			st.note(w.ok() ? std::string("recording: gx_e7.wav") : "recording not written: " + w.error().message);
		}
		return true;
	});
}

void M2aCheck::State::fx_account() {
	if (g.fx == nullptr || !g.fx->built() || g.fx->triggers() == nullptr) {
		return;
	}
	++fx_frames;
	const GameFxStats fs = g.fx->stats();
	const Bf3FxRenderer *r = g.fx->renderer();
	if (r != nullptr && r->stats().drawn_instances != fs.particles) {
		++fx_mismatch_frames;
	}

	std::multimap<std::pair<uint8_t, uint32_t>, std::pair<sim::Vec3, uint8_t>> &impact_material = fx_impact_mem;
	const fx::ImpactTable *table = g.fx->impacts();
	const fx::FireEffectTable *fire = g.fx->fire_effects();
	for (const host::PresentEvent &e : g.events) {
		if (e.kind != host::PresentKind::OwnShot && e.kind != host::PresentKind::Impact) {
			continue;
		}
		if (!fx_seen.insert({ uint8_t(e.kind), e.slot, e.id, e.pellet, e.extra }).second) {
			++fx_dup_events;
			if (fx_first_dup.empty()) {
				fx_first_dup = fmt("kind %u slot %u id %u pellet %u extra %u timeline %u at %.2f s ('%s')", unsigned(e.kind), unsigned(e.slot), e.id, unsigned(e.pellet),
						e.extra, unsigned(e.timeline), case_t, (step < steps.size() ? steps[step].name : std::string()).c_str());
			}
			continue;
		}
		if (e.kind == host::PresentKind::OwnShot) {
			++fx_own_shot_events;
			fx_tracer_flags += (e.flags & host::present_flags::kTracer) != 0 ? 1u : 0u;
		} else {
			++fx_impact_events;
			impact_material.insert({ { e.slot, e.id }, { sim::Vec3{ e.pos[0], e.pos[1], e.pos[2] }, uint8_t(e.material) } });
			fx_impact_order.push_back({ e.slot, e.id });
			while (fx_impact_order.size() > 4096) {
				const auto old = impact_material.find(fx_impact_order.front());
				if (old != impact_material.end()) {
					impact_material.erase(old);
				}
				fx_impact_order.pop_front();
			}

			if (table != nullptr && fire != nullptr && e.def < fire->defs.size()) {
				const fx::ImpactCell *cell = table->select(fire->defs[e.def].bullet_material, uint8_t(e.material & 0xFF));
				fx_expected_sounds += cell != nullptr && !cell->impact_sound.empty() ? 1u : 0u;
			}
		}
	}
	const fx::FxTriggers &t = *g.fx->triggers();
	int frame_material = -1;
	for (const fx::TriggerStart &ts : t.starts()) {
		if (ts.def == nullptr) {
			continue;
		}
		if (ts.purpose == fx::TriggerPurpose::Muzzle) {
			++fx_muzzle_starts;
			fx_last_muzzle = fmt("kind %u 1p %d ", unsigned(ts.kind), int(ts.first_person)) + ts.def->name;
		}
		if (ts.kind == host::PresentKind::OwnShot && ts.purpose == fx::TriggerPurpose::Muzzle && ts.first_person) {
			if (fx_m16_1p.empty() || ts.def->name != fx_m16_1p) {
				continue;
			}
			if (fx_flash_component < 0) {
				for (size_t c = 0; c < ts.def->components.size(); ++c) {
					const fx::EffectComponentDef &cd = ts.def->components[c];
					if (cd.kind == fx::ComponentKind::Emitter && cd.emitter < ts.def->emitters.size() &&
							ts.def->emitters[cd.emitter].name.find("_1p_flash") != std::string::npos) {
						fx_flash_component = int32_t(c);
					}
				}
			}
			++fx_shots_1p;
			++fx_seg_shots;
			fx_flash += fx_flash_component >= 0 && fx::fx_component_selected(*ts.def, uint32_t(fx_flash_component), ts.seed, fx::kTierHigh  ) ? 1u : 0u;
		} else if (ts.kind == host::PresentKind::Impact && ts.purpose == fx::TriggerPurpose::ImpactEffect) {
			const auto [lo, hi] = impact_material.equal_range({ ts.slot, ts.id });
			if (lo == hi) {
				continue;
			}
			float best = std::numeric_limits<float>::max();
			uint8_t m = 0;
			for (auto it = lo; it != hi; ++it) {
				const sim::Vec3 &q = it->second.first;
				const float dx = q[0] - ts.transform.trans.x, dy = q[1] - ts.transform.trans.y, dz = q[2] - ts.transform.trans.z;
				const float d2 = dx * dx + dy * dy + dz * dz;
				if (d2 < best) {
					best = d2;
					m = it->second.second;
				}
			}
			frame_material = frame_material == -1 || frame_material == int(m) ? int(m) : -2;
			std::array<uint64_t, 4> &row = fx_mat[m];
			++row[0];
			const FxNamedCell *named = fx_named_cell(m);
			if (named != nullptr) {
				const bool ok = leaf(ts.def->name) == named->effect;
				row[1] += ok ? 1u : 0u;
				if (!ok && fx_first_bad.empty()) {
					fx_first_bad = fmt("material %u started %s, not %s", unsigned(m), leaf(ts.def->name).c_str(), named->effect);
				}
			}
		} else if (ts.kind == host::PresentKind::SoldierContact && ts.purpose == fx::TriggerPurpose::ImpactEffect) {
			++fx_soldier_starts;
			fx_soldier_ok += leaf(ts.def->name) == kFxSoldierEffect ? 1u : 0u;
		}
	}
	std::vector<fx::Vec3> soldier_at;
	for (const fx::TriggerStart &ts : t.starts()) {
		if (ts.kind == host::PresentKind::SoldierContact && ts.purpose == fx::TriggerPurpose::ImpactEffect) {
			soldier_at.push_back(ts.transform.trans);
		}
	}
	for (const fx::ImpactSoundCue &c : t.sounds()) {
		++fx_sound_cues;
		for (const fx::Vec3 &q : soldier_at) {
			const float dx = q.x - c.position.x, dy = q.y - c.position.y, dz = q.z - c.position.z;
			if (dx * dx + dy * dy + dz * dz < 1e-4f) {
				++fx_soldier_sounds;
				break;
			}
		}
	}
	for (const fx::DecalCue &d : t.decals()) {
		if (frame_material >= 0) {
			std::array<uint64_t, 4> &row = fx_mat[uint8_t(frame_material)];
			++row[2];
			const FxNamedCell *named = fx_named_cell(uint8_t(frame_material));
			row[3] += named != nullptr && leaf(d.decal) == named->decal ? 1u : 0u;
		} else if (frame_material == -1) {
			++fx_soldier_decals;
		}
	}
}

void M2aCheck::State::build_fx() {
	add("fx: built", 20.0, [](State &st, double, bool) { return st.g.fx != nullptr && st.g.fx->built() && st.g.fx->fire_effects() != nullptr; });
	add("fx: tables", 2.0, [](State &st, double, bool) {
		const GameFxStats fs = st.g.fx->stats();
		st.row("e8.1.preload", double(fs.preload_failures), fmt("every kit and impact blueprint compiles: %u preloaded, 0 failures", fs.preloaded),
				fs.preloaded > 0 && fs.preload_failures == 0);
		st.row("e8.6.atlas", double(fs.atlas_entries), fmt("52 / 52 entries uploaded, %u default-texture fallbacks (0)", fs.atlas_fallbacks),
				fs.atlas_entries == 52 && fs.atlas_fallbacks == 0);
		const uint16_t m16 = st.loadout(1, 0).defs[0];
		const fx::FireEffectTable *fire = st.g.fx->fire_effects();
		st.fx_m16_1p = m16 < fire->defs.size() && !fire->defs[m16].first_person.empty() ? fire->defs[m16].first_person.front().blueprint : std::string();
		st.row("e8.m16_1p_muzzle", st.fx_m16_1p.empty() ? 0.0 : 1.0, "the M16A3 has a FireEffects1p blueprint (" + leaf(st.fx_m16_1p) + ")", !st.fx_m16_1p.empty());
		return true;
	});

	add("fx: surfaces", 5.0, [](State &st, double, bool) {
		const std::shared_ptr<const host::SharedLevel> shared = st.s.shared_level();
		if (st.g.world == nullptr || shared == nullptr || shared->gunplay == nullptr || shared->gunplay->materials == nullptr) {
			return true;
		}
		const sw::SurfaceMaterialTable &materials = *shared->gunplay->materials;
		const float eye_h = st.f().eye_height_curr > 0.5f ? st.f().eye_height_curr : 1.6f;
		st.water_search(materials, *shared, eye_h);
		for (FxSurface &surface : st.fx_surfaces) {
			if (surface.material == kFxWater) {
				continue;
			}
			for (size_t i = 0; i < shared->spawns.size() && !surface.found; ++i) {
				const sim::Vec3 &feet = shared->spawns[i].position;
				const sim::Vec3 eye = { feet[0], feet[1] + eye_h, feet[2] };
				for (int h = 0; h < 72 && !surface.found; ++h) {
					for (const float pitch_deg : { -12.0f, -6.0f, -2.0f, 3.0f, 8.0f }) {
						const double yaw = double(h) * 5.0 * bf3::core::kDegToRad, pitch = double(pitch_deg) * bf3::core::kDegToRad;
						const sim::Vec3 dir = { float(std::sin(yaw) * std::cos(pitch)), float(std::sin(pitch)), float(std::cos(yaw) * std::cos(pitch)) };
						sim::StaticHit hit;
						if (!st.g.world->ray(eye, { dir[0] * 30.0f, dir[1] * 30.0f, dir[2] * 30.0f }, sim::query_mask::kMovement, &hit)) {
							continue;
						}
						const float dist = 30.0f * hit.fraction;
						const float facing = -(hit.normal[0] * dir[0] + hit.normal[1] * dir[1] + hit.normal[2] * dir[2]);
						const sw::SurfacePair pair = materials.static_pair(hit.tag.material);
						if (pair.resolved && pair.physics_material == surface.material && dist >= 6.0f && facing > 0.5f) {
							surface.found = true;
							surface.spawn = uint32_t(i);
							surface.point = hit.position;
							surface.distance = dist;
							break;
						}
					}
				}
			}
			const FxNamedCell *named = fx_named_cell(surface.material);
			if (surface.material == kFxWater && !surface.found) {
				st.note(fmt("water (18): %" PRIu64 " water tags in %" PRIu64 " tiles of %" PRIu64 " tags searched, %" PRIu64 " rays from the spawns: none reachable (Metro: no water)",
						st.water_tags, st.water_tag_tiles, st.tags_searched, st.water_rays));
				continue;
			}
			st.note(surface.found ? fmt("%s (%u): spawn %u, %.1f m to (%.1f, %.1f, %.1f)", named->name, unsigned(surface.material), surface.spawn,
											double(surface.distance), double(surface.point[0]), double(surface.point[1]), double(surface.point[2]))
								  : fmt("%s (%u): no triangle within 30 m of a spawn", named->name, unsigned(surface.material)));
		}
		st.fx_trig0 = st.g.fx->stats().triggers;
		st.fx_accounting = true;
		return true;
	});
	for (size_t k = 0; k < 3; ++k) {

		respawn_at([k](State &st) { return st.fx_surfaces[k].found ? st.fx_surfaces[k].spawn : 0u; },
				[k](State &st) { return k < 2 || st.fx_surfaces[k].found; });
		select_slot(0);
		automatic_mode();
		add(fmt("fx: segment %zu aim", k), 2.0, [k](State &st, double, bool p_first) {
			if (p_first) {
				st.fx_seg_shots = 0;
				if (st.fx_surfaces[k].found) {
					st.aim_at(st.eye(), st.fx_surfaces[k].point);
				}
			}
			return true;
		});
		if (k == 0) {

			add("fx: oilfire start", 30.0, [](State &st, double, bool) {
				const double yaw = st.mapper().view().yaw;
				const sim::Vec3 e = st.eye();
				const Vector3 at(float(double(e[0]) + std::sin(yaw) * 20.0), e[1] - st.f().eye_height_curr, float(double(e[2]) + std::cos(yaw) * 20.0));
				fx::Transform t;
				t.right = fx::Vec3{ 1, 0, 0 };
				t.up = fx::Vec3{ 0, 1, 0 };
				t.forward = fx::Vec3{ 0, 0, 1 };
				t.trans = fx::Vec3{ at.x, at.y, at.z };
				bf3::core::Result<fx::EffectHandle> h = st.g.fx->start_effect(kFxOilfire, t);
				st.fx_oil_started = h.ok();
				if (h) {
					st.fx_oil = *h;
				} else {
					st.note("oilfire: " + h.error().message);
				}
				st.fx_oil_t0 = st.case_t;
				return true;
			});
		}
		add(fmt("fx: segment %zu fire", k), 200.0, [k](State &st, double, bool p_first) {
			if (p_first) {
				st.mapper().script_hold(Action::Fire, true);
				st.fx_next_note = st.case_t + 10.0;
				st.fx_phase = 0;
			}
			if (st.case_t >= st.fx_next_note) {
				st.fx_next_note = st.case_t + 10.0;
				st.note(fmt("segment %zu: %" PRIu64 " 1p M16A3 starts, %" PRIu64 " own shots, %" PRIu64 " muzzle starts (last: %s), magazine %d", k,
						st.fx_seg_shots, st.fx_own_shot_events, st.fx_muzzle_starts, st.fx_last_muzzle.c_str(), int(st.g.weapon.magazine)));
			}

			if (st.fx_oil_started && st.fx_oil_particles < 0 && st.case_t - st.fx_oil_t0 >= kFxOilfireSeconds && st.g.fx->world() != nullptr) {
				int64_t n = 0;
				for (const fx::EmitterOutput &o : st.g.fx->world()->outputs()) {
					n += o.effect == st.fx_oil ? int64_t(o.particle_count) : 0;
				}
				st.fx_oil_particles = n;
			}
			if (!st.fx_surfaces[k].found || st.fx_seg_shots >= (st.fx_surfaces[k].material == kFxWater ? kFxWaterShots : kFxShots / 2)) {
				st.mapper().script_hold(Action::Fire, false);
				return st.fx_oil_particles >= 0 || !st.fx_oil_started || k > 0;
			}
			const sw::WeaponSimDef *d = st.def(st.g.weapon.def);
			if (st.fx_phase == 0 && st.g.weapon.valid && st.g.weapon.magazine == 0 && st.g.weapon.reserve == 0) {
				st.mapper().script_hold(Action::Fire, false);
				st.fx_phase = 3;
				st.fx_dry_t = st.case_t;
				return false;
			}
			if (st.fx_phase == 3) {

				if (st.case_t - st.fx_dry_t < 1.0) {
					return false;
				}
				st.life_before = st.f().own_curr.life;
				net::DebugRequest q;
				q.kind = net::DebugKind::SpawnAt;
				q.index = st.fx_surfaces[k].spawn;
				st.send(q);
				st.fx_phase = 1;
				++st.fx_lives;
				return false;
			}
			if (st.fx_phase == 1) {
				st.poll_report();
				if (st.g.alive && st.f().own_curr.life != st.life_before && st.mapper().adopted_life() == st.f().own_curr.life && st.ready()) {
					st.fx_phase = 2;
					st.fx_mode_t = st.case_t;
				}
				return false;
			}
			if (st.fx_phase == 2) {
				st.aim_at(st.eye(), st.fx_surfaces[k].point);
				if (st.g.weapon.active_slot != 0) {
					st.mapper().script_select(0);
					return false;
				}
				if (d != nullptr && d->modes[std::min<size_t>(st.g.weapon.mode, 3)].logic != core::gameplay::FireLogic::Automatic) {
					if (st.case_t - st.fx_mode_t > 0.3) {
						st.fx_mode_t = st.case_t;
						st.mapper().script_press(Action::FireMode);
					}
					return false;
				}
				if (!st.ready()) {
					return false;
				}
				st.mapper().script_hold(Action::Fire, true);
				st.fx_phase = 0;
			}

			if (st.g.weapon.valid && st.g.weapon.magazine == 0 && st.ready()) {
				st.mapper().script_press(Action::Reload);
			}
			st.aim_at(st.eye(), st.fx_surfaces[k].point);
			return false;
		});
		wait(0.5);
		wait(0.5);
	}

	add("fx: lane", 5.0, [](State &st, double, bool) {
		if (st.g.world != nullptr && st.s.shared_level() != nullptr) {
			st.lane = sw::find_range_lane(*st.g.world, st.s.shared_level()->spawns, st.f().eye_height_curr, 20.0f);
		}
		return true;
	});
	teleport_lane();
	full_magazine();
	place_target(8.0f);
	add("fx: soldier hits", 6.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.fx_soldier_starts = st.fx_soldier_ok = st.fx_soldier_decals = 0;
			st.taps = 0;
			st.t_mark = 0;
			if (!st.report.targets.empty()) {
				sw::zone_aim_point(st.report.targets[0].target, sw::HitZone::Chest, st.point);
			}
		}
		if (!st.report.targets.empty()) {
			st.aim_at(st.eye(), st.point);
		}
		if (st.taps < 3 && p_t >= st.t_mark && st.ready()) {
			st.mapper().script_press(Action::Fire);
			++st.taps;
			st.t_mark = p_t + 0.4;
		}
		return st.taps >= 3 && p_t >= st.t_mark + 0.5;
	});
	add("fx: rows", 1.0, [](State &st, double, bool) {
		st.fx_accounting = false;
		const fx::FxTriggerStats now = st.g.fx->stats().triggers;
		const fx::FxTriggerStats &a = st.fx_trig0;
		const double flash = st.fx_shots_1p > 0 ? double(st.fx_flash) / double(st.fx_shots_1p) : 0.0;
		st.row("e8.3.shots", double(st.fx_shots_1p), fmt(">= %" PRIu64 " predicted M16A3 shots with a 1p muzzle start", kFxShots), st.fx_shots_1p >= kFxShots);
		st.row("e8.3.flash_fraction", flash, fmt("the _1p_flash component present in [0.71, 0.79] of them (%" PRIu64 " of %" PRIu64 ")", st.fx_flash, st.fx_shots_1p),
				st.fx_shots_1p >= kFxShots && flash >= 0.71 && flash <= 0.79);
		st.row("e8.3.drawn_equals_particles", double(st.fx_mismatch_frames), fmt("frames whose drawn instances != FxWorld::particles() (0 of %" PRIu64 ")", st.fx_frames),
				st.fx_frames > 0 && st.fx_mismatch_frames == 0);
		st.row("e8.4.oilfire_particles", double(st.fx_oil_particles), fmt("the client-local oilfire draws %" PRId64 " +- 1 live particles after %.0f s", kFxOilfireParticles, kFxOilfireSeconds),
				st.fx_oil_started && std::llabs(st.fx_oil_particles - kFxOilfireParticles) <= 1);
		for (const FxSurface &surface : st.fx_surfaces) {
			const FxNamedCell *named = fx_named_cell(surface.material);
			const std::array<uint64_t, 4> row = st.fx_mat.count(surface.material) ? st.fx_mat[surface.material] : std::array<uint64_t, 4>{};
			const std::string tag = std::string("e8.5.") + named->name;
			if (surface.material == kFxWater) {

				if (!surface.found) {
					st.row(tag, double(st.water_tags),
							fmt("Metro: no water (%" PRIu64 " Water tags in %" PRIu64 " tiles of %" PRIu64 " tags searched, none reachable from a spawn over %" PRIu64
								" rays): the water cell is fx.install.cells' Caspian row",
									st.water_tags, st.water_tag_tiles, st.tags_searched, st.water_rays),
							st.tags_searched > 0);
					continue;
				}
				st.row(tag + ".effect", double(row[1]), fmt("every impact on it started %s (%" PRIu64 " of %" PRIu64 ")", named->effect, row[1], row[0]), row[0] > 0 && row[1] == row[0]);
				st.row(tag + ".no_decal", double(row[2]), "water leaves no decal", row[2] == 0);
				continue;
			}
			st.row(tag + ".effect", double(row[1]), fmt("every impact on it started %s (%" PRIu64 " of %" PRIu64 ")%s", named->effect, row[1], row[0],
															 st.fx_first_bad.empty() ? "" : (", first other: " + st.fx_first_bad).c_str()),
					surface.found && row[0] > 0 && row[1] == row[0]);
			st.row(tag + ".decal", double(row[3]), fmt("its decals are %s (%" PRIu64 " of %" PRIu64 ")", named->decal, row[3], row[2]), surface.found && row[2] > 0 && row[3] == row[2]);
		}
		std::string others;
		for (const auto &[m, row] : st.fx_mat) {
			if (m != 8 && m != 2 && m != kFxWater) {
				others += fmt(" %u: %" PRIu64 " impacts (%" PRIu64 " as named)", unsigned(m), row[0], row[1]);
			}
		}
		if (!others.empty()) {
			st.note("other materials hit:" + others);
		}
		st.row("e8.5.soldier", double(st.fx_soldier_ok), fmt("soldier contacts started %s (%" PRIu64 " of %" PRIu64 "), no decal (%" PRIu64 ")", kFxSoldierEffect, st.fx_soldier_ok,
														 st.fx_soldier_starts, st.fx_soldier_decals),
				st.fx_soldier_starts > 0 && st.fx_soldier_ok == st.fx_soldier_starts && st.fx_soldier_decals == 0);
		const uint64_t tracers = now.tracers - a.tracers, tracer_shots = now.tracer_shots - a.tracer_shots;
		st.row("e8.7.tracers", double(tracers), fmt("tracer starts == shots flagged kTracer with a tracer effect (%" PRIu64 "; %" PRIu64 " OwnShot events flagged)", tracer_shots, st.fx_tracer_flags),
				tracers == tracer_shots && tracer_shots == st.fx_tracer_flags && tracers > 0);
		const uint64_t shells = now.shells - a.shells, firearm = now.firearm_shots - a.firearm_shots;
		st.row("e8.7.shells", double(shells), fmt("one shell eject per firearm shot (%" PRIu64 ")", firearm), shells == firearm && shells > 0);
		const uint64_t sounds = now.sounds - a.sounds, impacts = now.impacts - a.impacts;
		const uint64_t culled = now.impacts_culled - a.impacts_culled;
		const uint64_t static_sounds = sounds >= st.fx_soldier_sounds ? sounds - st.fx_soldier_sounds : 0;
		st.row("e8.7.impact_sounds", double(static_sounds),
				fmt("one impact sound per static Impact event whose cell names one, within its cull distance (%" PRIu64 " expected of %" PRIu64 " Impact events, %" PRIu64
					" culled; %" PRIu64 " cells started, %" PRIu64 " soldier-cell sounds, %" PRIu64 " cues seen)",
						st.fx_expected_sounds, st.fx_impact_events, culled, impacts, st.fx_soldier_sounds, st.fx_sound_cues),
				static_sounds > 0 && static_sounds + culled >= st.fx_expected_sounds && static_sounds <= st.fx_expected_sounds && st.fx_sound_cues == sounds);
		st.row("e8.7.double_starts", double(now.double_starts - a.double_starts),
				fmt("== 0 after the replays (%" PRIu64 " repeated events seen by the check%s)", st.fx_dup_events, st.fx_first_dup.empty() ? "" : (", first: " + st.fx_first_dup).c_str()),
				now.double_starts == a.double_starts);
		return true;
	});
}

void M2aCheck::State::build_firefight() {
	add("firefight: window", 3.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			DisplayServer *ds = DisplayServer::get_singleton();
			const int32_t primary = ds->get_primary_screen();
			ds->window_set_mode(DisplayServer::WINDOW_MODE_WINDOWED);
			ds->window_set_flag(DisplayServer::WINDOW_FLAG_BORDERLESS, true);
			ds->window_set_current_screen(primary);
			ds->window_set_position(ds->screen_get_position(primary));
			ds->window_set_size(Vector2i(kFfWidth, kFfHeight));
			ds->window_set_vsync_mode(DisplayServer::VSYNC_DISABLED);
			if (Viewport *vp = st.s.get_viewport()) {
				RenderingServer::get_singleton()->viewport_set_measure_render_time(vp->get_viewport_rid(), true);
			}
		}
		return p_t >= 1.0;
	});
	add("firefight: lane", 5.0, [](State &st, double, bool) {
		if (st.g.world != nullptr && st.s.shared_level() != nullptr) {
			st.lane = sw::find_range_lane(*st.g.world, st.s.shared_level()->spawns, st.f().eye_height_curr, 60.0f);
		}
		return true;
	});
	teleport_lane();
	add("firefight: warm-up", kFfWarmupSeconds + 5.0, [](State &st, double p_t, bool) {
		if (st.lane) {
			st.mapper().script_view(sim::yaw_radians(st.lane->yaw), 0.0f);
		}
		return p_t >= kFfWarmupSeconds;
	});
	add("firefight: measure", kFfWindowSeconds * kFfWindows + 10.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			const GameAudioStats as = st.g.audio != nullptr ? st.g.audio->stats() : GameAudioStats();
			st.ff_late0 = as.late_blocks;
			st.ff_short0 = as.short_blocks;
			st.ff_remote0 = st.g.remote_shots_seen;
			st.ff_hits0 = st.g.hits_seen;
		}
		const uint32_t window = uint32_t(p_t / kFfWindowSeconds);
		if (window >= kFfWindows) {
			st.g.fx_off = false;
			return true;
		}
		const bool on = window % 2 == 0;
		const bool window_start = p_t - double(window) * kFfWindowSeconds < 0.5;
		RenderingServer *rs = RenderingServer::get_singleton();
		const double gpu = st.s.get_viewport() != nullptr ? rs->viewport_get_measured_render_time_gpu(st.s.get_viewport()->get_viewport_rid()) : 0.0;
		if (!window_start) {
			if (on) {
				st.ff_frame_on.push_back(st.dt * 1000.0);
				st.ff_m2a_on.push_back(st.g.ms_total);
				st.ff_gpu_on.push_back(gpu);
				if (const Bf3FxRenderer *r = st.g.fx != nullptr ? st.g.fx->renderer() : nullptr) {
					st.ff_fx_main.push_back(r->stats().step_ms + r->stats().prepare_ms + r->stats().upload_ms);
				}
			} else {
				st.ff_gpu_off.push_back(gpu);
			}
			st.ff_crowd.push_back(st.g.ms_crowd);
		}
		if (on && st.g.fx != nullptr) {
			const GameFxStats fs = st.g.fx->stats();
			st.ff_max_lights = std::max(st.ff_max_lights, fs.lights);
			st.ff_lights_over += fs.lights > fx::kMaxFxLights ? 1u : 0u;
			st.ff_max_particles = std::max(st.ff_max_particles, fs.particles);
		}
		if (st.g.crowd != nullptr && st.g.crowd_built) {
			st.ff_min_drawn = std::min(st.ff_min_drawn, st.g.crowd->stats().soldiers);
		}

		const uint32_t next = uint32_t((p_t + st.dt) / kFfWindowSeconds);
		st.g.fx_off = next < kFfWindows && next % 2 == 1;
		return false;
	});
	add("firefight: rows", 1.0, [](State &st, double, bool) {
		const host::ClientStats &cs = st.f().stats;
		const host::FirefightCounters ff = st.g.firefight_stats != nullptr ? host::firefight_counters(*st.g.firefight_stats) : host::FirefightCounters();
		st.row("ff.bots", double(ff.bots), "64 firefight bots in pairs", ff.bots == 64);
		st.row("ff.bursts", double(ff.bursts), "the bots fired (bursts)", ff.bursts > 0);
		st.row("ff.remote_shots", double(st.g.remote_shots_seen - st.ff_remote0), "RemoteShot events presented during the window", st.g.remote_shots_seen > st.ff_remote0);
		st.row("ff.crowd_drawn_min", st.ff_min_drawn == 0xFFFFFFFFu ? 0.0 : double(st.ff_min_drawn), "3p soldiers drawn every frame (minimum; reported)", true);
		st.row("e9.lights_max", double(st.ff_max_lights), fmt("effect lights <= %u in every frame (%u frames over)", fx::kMaxFxLights, st.ff_lights_over), st.ff_lights_over == 0);
		st.row("e9.particles_max", double(st.ff_max_particles), "live particles (reported; <= 16k expected)", true);
		const double fx_main_p99 = nearest_rank(st.ff_fx_main, 0.99);
		st.row("e9.fx_main_p99_ms", fx_main_p99, fmt("FX main thread (world step + RenderPrep + upload + lights) p99 <= 1.0 ms (%zu frames)", st.ff_fx_main.size()),
				!st.ff_fx_main.empty() && fx_main_p99 <= 1.0);
		const double gpu_on = nearest_rank(st.ff_gpu_on, 0.5), gpu_off = nearest_rank(st.ff_gpu_off, 0.5);
		st.row("e9.fx_gpu_ms", gpu_on - gpu_off, fmt("FX GPU time: p50 FX on %.3f - FX off %.3f ms <= 2.0 ms (alternating 5 s windows)", gpu_on, gpu_off),
				!st.ff_gpu_on.empty() && !st.ff_gpu_off.empty() && gpu_on - gpu_off <= 2.0);
		const double frame_p99 = nearest_rank(st.ff_frame_on, 0.99);
		st.row("e14.frame_p99_ms", frame_p99, fmt("frame p99 <= 16.7 ms at %dx%d, vsync off (FX-on frames, %zu)", kFfWidth, kFfHeight, st.ff_frame_on.size()),
				!st.ff_frame_on.empty() && frame_p99 <= 16.7);
		const double m2a_p99 = nearest_rank(st.ff_m2a_on, 0.99);
		st.row("e14.m2a_main_p99_ms", m2a_p99, "M2a main-thread additions (viewmodel, HUD, crowd, triggers + FX, audio router) p99 <= 3.0 ms", !st.ff_m2a_on.empty() && m2a_p99 <= 3.0);
		const double crowd_p99 = nearest_rank(st.ff_crowd, 0.99);
		st.row("e14.crowd_step_p99_ms", crowd_p99, "Bf3GameCrowd::step p99 <= 2.0 ms (S3 G1a)", !st.ff_crowd.empty() && crowd_p99 <= 2.0);
		const GameAudioStats as = st.g.audio != nullptr ? st.g.audio->stats() : GameAudioStats();
		st.row("e14.audio_underruns", double(as.late_blocks - st.ff_late0 + as.short_blocks - st.ff_short0), "0 audio underruns (late + short blocks)",
				st.g.audio != nullptr && as.late_blocks == st.ff_late0 && as.short_blocks == st.ff_short0);
		st.row("e14.event_overflows", double(cs.events_overflow), "0 presentation-event overflows", cs.events_overflow == 0);
		return true;
	});
}

void M2aCheck::State::automatic_mode() {
	add("automatic fire mode", 4.0, [](State &st, double p_t, bool p_first) {
		if (p_first) {
			st.t_mark = 0;
		}
		const sw::WeaponSimDef *d = st.def(st.g.weapon.def);
		if (d == nullptr) {
			return false;
		}
		if (d->modes[std::min<size_t>(st.g.weapon.mode, 3)].logic == core::gameplay::FireLogic::Automatic) {
			return st.ready();
		}
		if (p_t - st.t_mark > 0.3 || st.t_mark > p_t) {
			st.t_mark = p_t;
			st.mapper().script_press(Action::FireMode);
		}
		return false;
	});
}

void M2aCheck::State::finish_case() {
	if (acheck != nullptr && g.audio != nullptr) {
		g.audio->set_check(nullptr);
	}
	g.listener_override = false;
	g.fx_off = false;
	fx_accounting = false;
	if (current.outcome != M2aOutcome::Skip) {
		for (const M2aRow &r : current.rows) {
			if (!r.pass) {
				current.outcome = M2aOutcome::Fail;
				if (current.reason.empty()) {
					current.reason = r.name;
				}
			}
		}
	}
	UtilityFunctions::print(to_godot(fmt("[m2a] case %s: %s%s%s (%.1f s)", std::string(m2a_case_name(current.which)).c_str(),
			current.outcome == M2aOutcome::Pass ? "PASS" : (current.outcome == M2aOutcome::Fail ? "FAIL" : "SKIP"), current.reason.empty() ? "" : ": ",
			current.reason.c_str(), case_t)));
	results.push_back(std::move(current));
	current = M2aCaseResult();
	release_weapon_input();
	mapper().release_all();
	running = false;
}

M2aCheck::M2aCheck(Bf3LevelSession &r_session, GameState &r_game, std::vector<M2aCase> p_cases, const M2aCheckOptions &p_options) :
		state_(std::make_unique<State>(r_session, r_game)) {
	state_->cases = std::move(p_cases);
	state_->options = p_options;
	UtilityFunctions::print(to_godot(fmt("[m2a] check: %zu case(s)", state_->cases.size())));
}

M2aCheck::~M2aCheck() = default;

bool M2aCheck::frame(uint64_t p_now_ns, double p_dt) {
	State &st = *state_;
	if (st.done) {
		return true;
	}
	st.now_ns = p_now_ns;
	st.dt = p_dt;
	if (!st.running) {
		if (st.next_case >= st.cases.size()) {
			st.done = true;
			st.mapper().set_scripted(false);
			return true;
		}
		st.build_case(st.cases[st.next_case++]);
		st.running = true;
		if (st.current.outcome == M2aOutcome::Skip) {
			st.finish_case();
			return false;
		}
	}
	st.case_t += p_dt;
	st.observe();
	if (st.fx_accounting) {
		st.fx_account();
	}
	if (st.step >= st.steps.size()) {
		st.finish_case();
		return false;
	}
	State::Step &s = st.steps[st.step];
	const bool first = st.step_first;
	st.step_first = false;
	const bool step_done = s.fn(st, st.step_t, first);
	st.step_t += p_dt;
	if (step_done) {
		++st.step;
		st.step_t = 0;
		st.step_first = true;
	} else if (st.step_t > s.timeout || st.case_t > st.case_timeout) {
		st.row(fmt("step.%s", s.name.c_str()), st.step_t, fmt("timed out after %.1f s", s.timeout), false);
		st.current.reason = "step '" + s.name + "' timed out";
		st.step = st.steps.size();
	}
	return false;
}

int M2aCheck::exit_code() const {
	for (const M2aCaseResult &r : state_->results) {
		if (r.outcome == M2aOutcome::Fail) {
			return 1;
		}
	}
	return state_->results.size() == state_->cases.size() ? 0 : 1;
}

std::vector<M2aCaseResult> M2aCheck::results() const {
	return state_->results;
}

std::string M2aCheck::report() const {
	std::string out;
	uint32_t pass = 0, fail = 0, skip = 0;
	for (const M2aCaseResult &r : state_->results) {
		const std::string c(m2a_case_name(r.which));
		if (r.outcome == M2aOutcome::Skip) {
			out += "SKIP " + c + " " + r.reason + "\n";
			++skip;
			continue;
		}
		for (const M2aRow &row : r.rows) {
			out += fmt("%s %s.%s %.6g %s\n", row.pass ? "PASS" : "FAIL", c.c_str(), row.name.c_str(), row.value, row.rule.c_str());
		}
		(r.outcome == M2aOutcome::Pass ? pass : fail) += 1;
	}
	out += fmt("M2A CHECK: %s (%u pass, %u fail, %u skip of %zu cases)", fail == 0 && pass + skip == state_->cases.size() ? "PASS" : "FAIL", pass, fail, skip,
			state_->cases.size());
	return out;
}

}
