#include "game_audio.h"

#include "audio_stream.h"
#include "godot_util.h"

#include "bf3/audio/audio_load.h"
#include "bf3/audio/breath_foley.h"
#include "bf3/audio/movement_foley.h"
#include "bf3/audio/vehicle_audio.h"
#include "bf3/audio/voice_cull.h"
#if OPENBF3_BUILD_CHECKS
#include "bf3/client_audio/area_wave_observer.h"
#endif
#include "bf3/client_audio/game_audio_frame.h"
#include "bf3/client_audio/kit_audio.h"
#include "bf3/client_audio/logic_sound_audio.h"
#include "bf3/client_audio/local_sound_states.h"
#include "bf3/client_audio/soldier_audio.h"
#include "bf3/client_audio/sound_state_audio.h"
#include "bf3/client_audio/vehicle_sounds.h"
#include "bf3/client_audio/vehicle_trigger_sounds.h"
#include "bf3/core/audio/wave_bank.h"
#include "bf3/core/level/level.h"
#include "bf3/core/util/elapsed.h"
#include "bf3/host/client_wiring.h"
#include "bf3/host/gunplay.h"
#include "bf3/host/level_load.h"
#include "bf3/host/ui_flow_session.h"
#include "bf3/sim/weapons/weapon_sim.h"

#include <godot_cpp/classes/audio_server.hpp>
#include <godot_cpp/classes/audio_stream_playback.hpp>
#include <godot_cpp/classes/audio_stream_player.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/node.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <map>
#include <mutex>
#include <chrono>
#include "bf3/audio/wav_io.h"
#include "bf3/core/install.h"
#include <godot_cpp/variant/utility_functions.hpp>
#include <filesystem>
#include <fstream>

using namespace godot;
namespace ba = bf3::audio;
namespace ca = bf3::core::audio;
namespace sw = bf3::sim::weapons;

namespace bf3::godot_side {

namespace {

// WHY: 2 blocks for Godot's mix chunks running ahead between two display frames, and one 60 Hz display frame
// (800 frames) for an event a frame old.
constexpr int64_t kBiasMarginFrames = 2 * int64_t(ba::kBlockFrames) + 800;
constexpr uint32_t kCommandCapacity = 8192;

class TapForwarder final : public ba::MixTap {
public:
	void on_block(const float *p_interleaved_stereo, uint32_t p_frames, uint64_t p_first_frame) override {
		if (ba::MixTap *t = target_.load(std::memory_order_acquire)) {
			t->on_block(p_interleaved_stereo, p_frames, p_first_frame);
		}
		if (ba::MixTap *t = capture_.load(std::memory_order_acquire)) {
			t->on_block(p_interleaved_stereo, p_frames, p_first_frame);
		}
	}
	void set(ba::MixTap *p_tap) {
		target_.store(p_tap, std::memory_order_release);
	}
	void set_capture(ba::MixTap *p_tap) {
		capture_.store(p_tap, std::memory_order_release);
	}

private:
	std::atomic<ba::MixTap *> target_{ nullptr };
	std::atomic<ba::MixTap *> capture_{ nullptr };
};
}

template <class Impl>
ba::MixerA3Assets load_a3(const core::EbxResolver &p_db, Impl &r_m);
template <class Impl>
std::shared_ptr<const ba::ImpulseBank> load_impulses(const core::level::LoadedLevel &p_level, Impl &r_m);
struct AudioCapture;
void delete_capture(AudioCapture *p_capture);
template <class Impl>
void capture_begin(Impl &r_m);
template <class Impl>
void capture_step(Impl &r_m);
template <class Impl>
void capture_end(Impl &r_m);
template <class Impl> void drain_mixer_events(Impl &r_m, const Bf3GameAudio &p_audio);
template <class Impl> void print_sound_fates(Impl &r_m, bool p_always);
template <class Impl>
void step_sound_states(Impl &r_m, const ba::ListenerState &p_listener, const GameFrame &p_frame);

namespace {

constexpr size_t kOwnWeaponTraces = 64;
constexpr size_t kOwnWeaponTraceEntries = 4096;

struct OwnWeaponTrace {
	const ca::SoundProgram *program = nullptr;
	ba::SamplerTrace samplers;
	ba::GraphTrace graph;
};

struct OwnWeaponTraces final : ba::WeaponAudioObserver {
	uint8_t own_slot = 0xFF;
	std::vector<std::unique_ptr<OwnWeaponTrace>> traced;
	void on_driver_instance(uint8_t p_slot, uint64_t, uint64_t, ba::PatchInstance &r_instance) override {
		if (p_slot != own_slot || traced.size() >= kOwnWeaponTraces) {
			return;
		}
		OwnWeaponTrace &t = *traced.emplace_back(std::make_unique<OwnWeaponTrace>());
		t.program = &r_instance.program();
		t.samplers.entries.resize(kOwnWeaponTraceEntries);
		t.graph.entries.resize(kOwnWeaponTraceEntries);
		r_instance.set_sampler_trace(&t.samplers);
		r_instance.set_graph_trace(&t.graph);
	}
	void on_trigger_up(uint8_t, uint64_t, uint64_t) override {}
};

}

struct Bf3GameAudio::Impl {

	const host::LevelDatabase *db = nullptr;
	std::shared_ptr<const ba::WeaponAudioTable> table;
	ba::KitAudioSources kits;
	std::shared_ptr<const ba::ImpactSoundCache> impacts_cache;
	std::map<std::string, ba::GameAuditionAsset, std::less<>> auditions;
	ba::GameAudioLoadOptions load_options;
	std::shared_ptr<const ca::WaveBank> bank;
	std::vector<std::string> report;
	uint32_t programs = 0, program_failures = 0;
	ba::MixerA3Assets a3;
	std::atomic<bool> loaded{ false };

	ba::AudioTuning tuning;
	ba::GameMixerSizes sizes;
	std::unique_ptr<OwnWeaponTraces> own_traces;
	std::shared_ptr<ba::MixerCore> mixer;
	std::unique_ptr<ba::OneShotPool> pool;
	std::unique_ptr<ba::SimMixerClock> clock;
	std::unique_ptr<ba::WeaponAudioRouter> router;
	std::unique_ptr<ba::ImpactAudio> impacts;
	std::vector<ba::FlyBySound> flyby_sounds;
	std::unique_ptr<ba::FlyByAudio> flybys;
	std::optional<ba::SoldierAudioAssets> soldier;
	std::shared_ptr<ba::FootstepGroundProbe> ground;
	std::unique_ptr<ba::FootstepDriver> footsteps;
	std::unique_ptr<ba::OwnHitAudio> own_hit;
	std::unique_ptr<ba::MovementFoley> movement;
	std::unique_ptr<ba::RemoteVaultAudio> remote_vault;
	std::unique_ptr<ba::BreathFoley> breath;
	std::unique_ptr<ba::DeathScreamAudio> deaths;
	std::optional<ba::VehicleAudioAssets> vehicle_assets;
	std::shared_ptr<const host::LevelVehicles> level_vehicles;
	std::unique_ptr<ba::VehicleAudio> vehicles;
	std::unique_ptr<ba::VehicleTriggerSounds> vehicle_triggers;
	std::shared_ptr<const ba::SoundStateAudioAssets> state_assets;
	ba::SoundStateAudio states;
	const host::SoundStateFeed *state_feed = nullptr;
	const host::SoundStateFeed *state_feed_bound = nullptr;
	uint64_t state_cursor = 0;
	ba::LocalSoundStates local_states;
	ba::LocalSuppressionState local_suppression;
	ba::LogicSoundAudio logic_sound;
	ba::MixerCore *state_follower = nullptr;
	float lowest_cutoff_hz = ba::kSoundStateOpenHz;
	float lowest_game_gain_db = 0.0f;
	float lowest_music_gain_db = 0.0f;
	std::vector<ba::VehicleSoundSource> vehicle_sources;
	ba::VehicleSoundMemory vehicle_memory;
	std::vector<ba::FootstepSoldier> step_soldiers;
	TapForwarder tap;
	Ref<Bf3AudioStream> stream;
	AudioStreamPlayer *player = nullptr;
	bool built = false;
	ba::GameAudioCheck *check = nullptr;

	std::vector<ba::MuzzlePoint> muzzles;
	std::vector<ba::ImpactSoundRequest> impact_requests;
	ba::GameAudioDriver driver;
	ba::ListenerState listener;
	float peak_occlusion = 0.0f;
	uint64_t auditions_started = 0;
	int64_t lead_frames = 2 * int64_t(ba::kBlockFrames);
	std::unique_ptr<AudioCapture, void (*)(AudioCapture *)> capture{ nullptr, &delete_capture };
	core::PathGuard capture_guard;

	ba::SoundCategoryTable categories;
	ba::SoundFateLedger ledger;
	std::array<ba::MixerCutEvent, 256> cut_batch;
	bool forwarding = false;
	std::vector<ba::MixerCutEvent> forwarded;
	std::chrono::steady_clock::time_point fate_line_at{};
	ba::AreaFeed area_feed;
	ba::AreaBeds beds;
	std::shared_ptr<const ba::AreaBedAssets> bed_assets;
	const sim::logic::SoundAreaNatives *areas = nullptr;
	std::shared_ptr<const ba::ImpulseBank> impulses;
	ba::IrReverbFeed ir_feed;
	const sim::logic::IrReverbNatives *reverbs = nullptr;
	uint64_t fate_line_drops = 0;
};

Bf3GameAudio::Bf3GameAudio() :
		impl_(std::make_unique<Impl>()) {}

Bf3GameAudio::~Bf3GameAudio() {
	shutdown();
}

core::Status Bf3GameAudio::load(const GameLoadInputs &p_in, std::span<const std::string> p_impact_sounds) {
	Impl &m = *impl_;
	if (p_in.db == nullptr || !p_in.db->level || !p_in.db->install) {
		return core::make_error("Bf3GameAudio::load: no level database");
	}
	if (!p_in.shared || !p_in.shared->gunplay) {
		return core::make_error("Bf3GameAudio::load: the shared level has no gunplay tables (SharedLoadOptions::gunplay)");
	}
	m.db = p_in.db;
	m.capture_guard = p_in.db->install->reader().write_guard();
	ba::GameAudioLoadOptions options = m.load_options;
	options.vehicles = p_in.shared->vehicles;
	core::Result<ba::GameAudioAssets> a = ba::load_game_audio_assets(p_in.db->install, *p_in.db->level,
			*p_in.shared->gunplay, p_impact_sounds, p_in.threads, p_in.stop, options);
	if (!a) {
		return a.error();
	}
	m.kits = std::move(a->kits);
	m.table = std::move(a->table);
	m.impacts_cache = std::move(a->impacts);
	m.flyby_sounds = std::move(a->flybys);
	m.soldier = std::move(a->soldier);
	m.vehicle_assets = std::move(a->vehicles);
	m.level_vehicles = p_in.shared->vehicles;
	m.ground.reset();
	if (m.soldier) {
		core::Result<std::shared_ptr<ba::FootstepGroundProbe>> ground = ba::FootstepGroundProbe::create(
				p_in.shared->static_world, p_in.shared->gunplay->materials, m.soldier->materials);
		if (ground) {
			m.ground = *ground;
		} else {
			a->report.push_back("footsteps: no ground probe (" + ground.error().message + ")");
		}
	}
	m.auditions = std::move(a->auditions);
	m.bank = std::move(a->bank);
	m.report = std::move(a->report);
	m.programs = a->programs;
	m.program_failures = a->program_failures;
	m.categories = ba::SoundCategoryTable{};
	if (m.table) {
		m.categories.add_weapons(*m.table);
	}
	m.bed_assets.reset();
	core::Result<host::ClientLogicWorld> logic = host::build_client_logic(*p_in.db->level);
	core::Result<core::gameplay::SoundAreaData> areas = logic
			? core::gameplay::read_sound_areas(logic->world, *logic->graph)
			: core::Result<core::gameplay::SoundAreaData>(logic.error());
	core::Result<std::shared_ptr<const ba::AreaBedAssets>> beds = areas
			? ba::load_area_beds(*p_in.db->install, *p_in.db->level, *areas, p_in.threads)
			: core::Result<std::shared_ptr<const ba::AreaBedAssets>>(areas.error());
	if (beds) {
		m.bed_assets = *beds;
		m.report.push_back("area beds: " + std::to_string((*beds)->areas_with_sound) + " of " +
				std::to_string((*beds)->areas) + " areas, " + std::to_string((*beds)->sounds.size()) + " sounds, " +
				std::to_string((*beds)->failures) + " failures, " +
				std::to_string((*beds)->bank->stats().resident_waves) + " resident waves");
		for (const std::string &e : (*beds)->errors) {
			m.report.push_back("area bed " + e);
		}
	} else {
		m.report.push_back("area beds: NOT LOADED (" + beds.error().message + ")");
	}
	m.state_assets.reset();
	if (core::Result<std::shared_ptr<const ba::SoundStateAudioAssets>> states =
					ba::load_sound_state_audio(*p_in.db->install, *p_in.db->level, p_in.threads)) {
		m.state_assets = *states;
		m.report.push_back("sound states: " + std::to_string((*states)->settings.states.size()) + " states, " +
				std::to_string((*states)->failures) + " bypass sound failures");
	} else {
		m.report.push_back("sound states: NOT LOADED (" + states.error().message + ")");
	}
	m.local_states.configure(p_in.shared->gunplay->soldier);
	m.a3 = load_a3(p_in.db->level->db(), m);
	m.impulses = load_impulses(*p_in.db->level, m);
	m.loaded.store(true, std::memory_order_release);
	return core::Status::success();
}

void Bf3GameAudio::set_load_options(const audio::GameAudioLoadOptions &p_options) {
	impl_->load_options = p_options;
}

bool Bf3GameAudio::loaded() const {
	return impl_->loaded.load(std::memory_order_acquire);
}

bool Bf3GameAudio::build(godot::Node *p_parent, std::string *r_error) {
	Impl &m = *impl_;
	const auto fail = [&](const std::string &p_why) {
		if (r_error != nullptr) {
			*r_error = p_why;
		}
		return false;
	};
	if (m.built) {
		return true;
	}
	if (!loaded() || p_parent == nullptr) {
		return fail("Bf3GameAudio::build: not loaded or no parent");
	}
	const String cfg = FileAccess::get_file_as_string("res://config/audio_tuning.cfg");
	core::Result<ba::AudioTuning> tuning = ba::parse_audio_tuning(to_std(cfg));
	if (!tuning) {
		return fail("res://config/audio_tuning.cfg: " + tuning.error().message);
	}
	m.tuning = *tuning;
	const auto count_arg = [](const char *p_name) {
		const std::string v = user_arg_value(p_name);
		return v.empty() ? 0u : uint32_t(std::clamp(std::atoi(v.c_str()), 1, 4096));
	};
	m.sizes = ba::game_mixer_sizes(m.tuning, count_arg("audio-max-voices"), count_arg("audio-max-instances"));
	ba::MixerConfig mc = ba::game_mixer_config(m.tuning, m.sizes, kCommandCapacity);
	ba::apply_mixer_a3(m.a3, mc);
	mc.impulses = m.impulses;
	if (const std::string fade = user_arg_value("audio-cut-fade"); !fade.empty()) {
		mc.cut_fade_frames = uint32_t(std::clamp(std::atoi(fade.c_str()), 0, 4800));
	}
	if (user_arg_value("audio-cap-hold") == "0") {
		mc.cap_hold_db = 0.0f;
		mc.voice_hold_blocks = 0;
		mc.resume_margin = 0;
	}
	mc.mix_groups = m.state_assets ? m.state_assets->groups : nullptr;
	if (user_arg_value("audio-limit") == "0") {
		mc.limit_ceiling = 0.0f;
	}
	m.lead_frames = int64_t(mc.schedule_lead_blocks) * int64_t(ba::kBlockFrames);
	m.mixer = std::make_shared<ba::MixerCore>(mc);
	m.mixer->set_tap(&m.tap);
	m.ledger = ba::SoundFateLedger{};
	m.ledger.set_categories(&m.categories);
	m.mixer->record_cuts(true);
	m.fate_line_at = std::chrono::steady_clock::now();
	m.fate_line_drops = 0;
	m.pool = std::make_unique<ba::OneShotPool>(m.sizes.one_shots);
	ba::SimMixerClockConfig cc;
	cc.bias_frames = m.lead_frames + kBiasMarginFrames;
	m.clock = std::make_unique<ba::SimMixerClock>(*m.mixer, cc);
	ba::WeaponAudioConfig wc;
	wc.max_weapon_voices = m.sizes.weapon_voices;
	m.router = std::make_unique<ba::WeaponAudioRouter>(*m.mixer, m.table, m.bank, m.tuning, *m.pool, wc);
	m.impacts = std::make_unique<ba::ImpactAudio>(*m.mixer, m.impacts_cache, m.bank, m.tuning, *m.pool);
	m.flybys = std::make_unique<ba::FlyByAudio>(*m.mixer, m.flyby_sounds, m.bank, m.tuning, *m.pool);
	if (m.soldier && m.ground) {
		m.footsteps = std::make_unique<ba::FootstepDriver>(*m.mixer, m.soldier->footsteps, m.bank, m.tuning, *m.pool,
				m.soldier->params, [ground = m.ground](const ba::Vec3 &p_feet) { return ground->sound_id(p_feet); });
	}
	if (m.soldier) {
		m.own_hit = std::make_unique<ba::OwnHitAudio>(*m.mixer, m.soldier->own_hit, m.bank, m.tuning, *m.pool);
		m.movement = std::make_unique<ba::MovementFoley>(m.soldier->movement, m.bank, m.tuning);
		if (m.soldier->movement) {
			m.remote_vault = std::make_unique<ba::RemoteVaultAudio>(
					*m.mixer, m.soldier->movement, m.bank, m.tuning, *m.pool);
		}
		m.breath = std::make_unique<ba::BreathFoley>(m.soldier->breath, m.bank, m.tuning);
		m.deaths = std::make_unique<ba::DeathScreamAudio>(*m.mixer, m.soldier->death, m.bank, m.tuning, *m.pool);
	}
	if (m.vehicle_assets && m.level_vehicles && !m.vehicle_assets->programs.empty()) {
		m.vehicles = std::make_unique<ba::VehicleAudio>(m.vehicle_assets->programs, m.bank, m.tuning);
	}
	m.beds.set_assets(m.bed_assets);
	m.states.set_assets(m.state_assets);
	if (m.db != nullptr && m.db->install && m.db->level) {
		m.logic_sound.prepare(*m.db->install, *m.db->level, *m.mixer, m.tuning, 0, m.report);
	}
	m.state_feed_bound = nullptr;
	m.local_states.reset();
	m.local_suppression.reset();
	m.lowest_cutoff_hz = ba::kSoundStateOpenHz;
	m.lowest_game_gain_db = m.lowest_music_gain_db = 0.0f;
	if (has_user_arg("audio-meter")) {
		m.mixer->meter(true);
	}
	if (m.vehicles) {
		m.vehicle_triggers =
				std::make_unique<ba::VehicleTriggerSounds>(m.vehicle_assets->programs, m.bank, m.tuning, *m.pool);
	}
	m.stream.instantiate();
	m.stream->set_mixer(m.mixer);
	m.player = memnew(AudioStreamPlayer);
	m.player->set_name("Bf3GameMixer");
	m.player->set_bus("Master");
	m.player->set_stream(m.stream);
	p_parent->add_child(m.player);
	capture_begin(m);
	m.player->play();
	m.built = true;
	return true;
}

bool Bf3GameAudio::built() const {
	return impl_->built;
}

void Bf3GameAudio::step(const GameFrame &p_frame, std::span<const fx::ImpactSoundCue> p_impact_cues) {
	step(p_frame, p_impact_cues, {});
}

void Bf3GameAudio::step(const GameFrame &p_frame, std::span<const fx::ImpactSoundCue> p_impact_cues, std::span<const audio::EffectSoundRequest> p_effect_sounds) {
	Impl &m = *impl_;
	if (!m.built) {
		return;
	}

	const double latency_s = AudioServer::get_singleton()->get_output_latency();
	const uint64_t latency = std::isfinite(latency_s) && latency_s > 0.0 && latency_s < 2.0 ? uint64_t(latency_s * double(ba::kMixRate)) : 0;
	m.clock->set_output_latency_frames(latency);
	m.clock->set_bias_frames(int64_t(latency) + m.lead_frames + kBiasMarginFrames);
	m.clock->set_now(p_frame.clock);

	ba::GameAudioInputs in;
	in.frame = p_frame.frame;
	in.now_ns = p_frame.now_ns;
	in.events = p_frame.events;
	in.others = p_frame.others;
	in.other_weapons = p_frame.other_weapons;
	in.listener.position = p_frame.camera.trans;
	in.listener.forward = p_frame.camera.forward;
	in.listener.up = p_frame.camera.up;
	in.listener.velocity = p_frame.camera_velocity;
	in.own_slot = p_frame.own_slot;
	in.own_first_person = p_frame.own_alive && !p_frame.free_camera &&
			(p_frame.frame == nullptr ||
					ba::own_view_first_person(
							std::span<const host::PresentedVehicle>(p_frame.frame->vehicles.data(),
									std::min<size_t>(p_frame.frame->vehicle_count, p_frame.frame->vehicles.size())),
							m.level_vehicles.get(), p_frame.own_slot, p_frame.own_vehicle_camera));
	if (p_frame.frame != nullptr) {
		in.listener.occlusion = ba::own_camera_occlusion(
				std::span<const host::PresentedVehicle>(p_frame.frame->vehicles.data(),
						std::min<size_t>(p_frame.frame->vehicle_count, p_frame.frame->vehicles.size())),
				m.level_vehicles.get(), p_frame.own_slot, p_frame.own_vehicle_camera);
	}
	m.peak_occlusion = std::max(m.peak_occlusion, in.listener.occlusion);
	in.sound_variants = m.kits.variants;
	in.vehicles = m.level_vehicles.get();
	in.vehicle_weapon_base = m.kits.vehicle_base;
	m.listener = in.listener;
	m.logic_sound.set_listener(in.listener);

	m.muzzles.assign(p_frame.others.size(), ba::MuzzlePoint{});
	for (size_t i = 0; i < p_frame.others.size(); ++i) {
		for (const fx::MuzzleSample &s : p_frame.muzzles) {
			if (s.valid && !s.first_person && s.slot == p_frame.others[i].slot) {
				m.muzzles[i].valid = true;
				m.muzzles[i].position = s.transform.trans;
				m.muzzles[i].forward = s.transform.up;
				break;
			}
		}
	}
	in.muzzles = m.muzzles;
	m.impact_requests.clear();
	for (const fx::ImpactSoundCue &c : p_impact_cues) {
		ba::ImpactSoundRequest r;
		r.patch = c.patch;
		r.position = c.position;
		r.normal = c.normal;
		r.seed = c.seed;
		r.time = c.time;
		r.timeline = c.timeline;
		m.impact_requests.push_back(r);
	}
	m.area_feed.step(*m.mixer, m.areas);
	m.beds.step(*m.mixer, m.areas, m.tuning, in.listener);
	step_sound_states(m, in.listener, p_frame);
	m.areas = nullptr;
	m.ir_feed.step(*m.mixer, m.reverbs, m.impulses.get());
	m.reverbs = nullptr;
	m.driver.step(*m.router, m.impacts.get(), *m.clock, in, m.impact_requests, p_effect_sounds, m.flybys.get());
	ba::footstep_soldiers(p_frame.frame, p_frame.others, p_frame.own_slot, in.own_first_person,
			ba::OwnStepTags{ p_frame.own_step_tags, p_frame.own_steps_animated }, p_frame.other_plants,
			m.step_soldiers);
	if (m.footsteps) {
		m.footsteps->step(m.step_soldiers, in.listener, p_frame.dt, m.clock->earliest_frame());
	}
	if (m.movement) {
		const auto own = std::find_if(m.step_soldiers.begin(), m.step_soldiers.end(),
				[](const ba::FootstepSoldier &s) { return s.local_player; });
		m.movement->step(*m.mixer, own != m.step_soldiers.end() ? &*own : nullptr, in.listener);
		if (m.breath) {
			m.breath->step(*m.mixer, own != m.step_soldiers.end() ? &*own : nullptr, in.listener,
					ba::BreathEdges{ p_frame.own_breath_started, p_frame.own_breath_stopped });
		}
	}
	if (m.remote_vault) {
		m.remote_vault->step(p_frame.others, p_frame.own_slot, in.listener, m.clock->earliest_frame());
	}
	if (m.vehicles && p_frame.frame != nullptr) {
		ba::VehicleListenerView view;
		view.listener = in.listener;
		view.own_slot = p_frame.own_slot;
		view.own_camera = p_frame.own_vehicle_camera;
		const std::span<const host::PresentedVehicle> presented(p_frame.frame->vehicles.data(),
				std::min<size_t>(p_frame.frame->vehicle_count, p_frame.frame->vehicles.size()));
		ba::vehicle_sound_sources(
				presented, *m.level_vehicles, *m.vehicle_assets, view, m.vehicle_memory, m.vehicle_sources);
		m.vehicles->step(*m.mixer, m.vehicle_sources, in.listener, float(p_frame.dt));
		if (m.vehicle_triggers) {
			ba::VehicleTriggerView trigger_view;
			trigger_view.listener = in.listener;
			trigger_view.own_slot = p_frame.own_slot;
			trigger_view.own_camera = p_frame.own_vehicle_camera;
			trigger_view.own_alternate_view = p_frame.own_vehicle_alternate_view;
			trigger_view.dt = float(p_frame.dt);
			m.vehicle_triggers->step(
					*m.mixer, presented, *m.level_vehicles, *m.vehicle_assets, trigger_view, m.clock->earliest_frame());
		}
	}
	if (m.own_hit) {
		m.own_hit->on_events(p_frame.events, p_frame.others, in.listener, m.clock->earliest_frame());
	}
	if (m.deaths) {
		m.deaths->on_events(p_frame.events, p_frame.others, p_frame.own_slot, in.listener, m.clock->earliest_frame());
	}
	capture_step(m);
	drain_mixer_events(m, *this);
	print_sound_fates(m, false);
}

bool Bf3GameAudio::audition(std::string_view p_patch, const fx::Vec3 &p_position, std::string *r_error) {
	Impl &m = *impl_;
	const auto fail = [&](const std::string &p_why) {
		if (r_error != nullptr) {
			*r_error = p_why;
		}

		if (m.check != nullptr && m.check->current_step() >= 0) {
			m.check->skip_step(uint32_t(m.check->current_step()), p_why);
		}
		return false;
	};
	if (!m.built) {
		return fail("Bf3GameAudio::audition: not built");
	}
	std::shared_ptr<const ca::SoundProgram> program;
	std::shared_ptr<const ca::WaveBank> bank = m.bank;
	if (auto it = m.auditions.find(p_patch); it != m.auditions.end()) {
		program = it->second.program;
		bank = it->second.bank ? it->second.bank : m.bank;
	} else if (m.impacts_cache && (program = m.impacts_cache->find(p_patch))) {
	} else {
		if (m.db == nullptr || !m.db->level) {
			return fail("Bf3GameAudio::audition: no level database");
		}
		core::Result<std::shared_ptr<const ca::SoundProgram>> p = ba::compile_patch_lenient(m.db->level->db(), p_patch);
		if (!p) {
			++m.program_failures;
			return fail(std::string(p_patch) + ": " + p.error().message);
		}
		program = *p;

		m.auditions.emplace(std::string(p_patch), ba::GameAuditionAsset{ program, m.bank, "level (lazy)" });
	}
	const uint64_t seed = ba::sound_seed(0xA0D1u, uint32_t(m.auditions_started));
	if (!ba::start_audition(*m.pool, *m.mixer, program, bank, m.tuning, m.listener, p_position, seed,
				m.clock->earliest_frame(), m.check)) {
		return fail("Bf3GameAudio::audition: the one-shot pool refused");
	}
	++m.auditions_started;
	return true;
}

void Bf3GameAudio::set_check(audio::GameAudioCheck *p_check) {
	Impl &m = *impl_;
	m.check = p_check;
	if (m.router) {
		m.router->set_observer(p_check);
	}
	set_mix_tap(p_check);
}

void Bf3GameAudio::set_mix_tap(audio::MixTap *p_tap) {
	Impl &m = *impl_;
	if (m.built) {
		AudioServer::get_singleton()->lock();
		m.tap.set(p_tap);
		AudioServer::get_singleton()->unlock();
	} else {
		m.tap.set(p_tap);
	}
}

void Bf3GameAudio::forward_cuts(bool p_on) {
	impl_->forwarding = p_on;
	impl_->forwarded.clear();
}

void Bf3GameAudio::take_cuts(std::vector<audio::MixerCutEvent> &r_out) {
	r_out.insert(r_out.end(), impl_->forwarded.begin(), impl_->forwarded.end());
	impl_->forwarded.clear();
}

void Bf3GameAudio::drain_events() {
	drain_mixer_events(*impl_, *this);
}

void Bf3GameAudio::trace_weapon_starts(bool p_on) {
	if (impl_->router) {
		impl_->router->set_trace(p_on);
	}
}

void Bf3GameAudio::trace_own_weapon(uint8_t p_own_slot) {
	Impl &m = *impl_;
	if (!m.router) {
		return;
	}
	if (!m.own_traces) {
		m.own_traces = std::make_unique<OwnWeaponTraces>();
	}
	m.own_traces->own_slot = p_own_slot;
	m.router->set_observer(m.own_traces.get());
}

std::vector<audio::ReleaseOverrun> Bf3GameAudio::own_weapon_overruns(
		std::string_view p_patch, uint64_t &r_instances, uint64_t &r_releases) const {
	const Impl &m = *impl_;
	std::vector<audio::ReleaseOverrun> out;
	r_instances = r_releases = 0;
	if (!m.own_traces || !m.table) {
		return out;
	}
	const ca::SoundProgram *program = nullptr;
	for (const ba::WeaponAudioDef &d : m.table->defs) {
		if (d.patch == p_patch && d.program) {
			program = d.program.get();
		}
	}
	const uint64_t cut = ba::release_cut_frames(m.tuning, ba::kMixRate);
	AudioServer::get_singleton()->lock();
	for (const std::unique_ptr<OwnWeaponTrace> &t : m.own_traces->traced) {
		if (program == nullptr || t->program != program) {
			continue;
		}
		++r_instances;
		ba::ReleaseCounts counts;
		const std::vector<ba::ReleaseOverrun> o =
				ba::release_overruns(*t->program, t->samplers, t->graph, cut, &counts);
		r_releases += counts.checked;
		out.insert(out.end(), o.begin(), o.end());
	}
	AudioServer::get_singleton()->unlock();
	return out;
}

void Bf3GameAudio::take_weapon_starts(std::vector<audio::WeaponSoundStart> &r_out) {
	if (impl_->router) {
		impl_->router->take_starts(r_out);
	}
}

const audio::SoundCategoryTable &Bf3GameAudio::sound_categories() const {
	return impl_->categories;
}

audio::SoundFateTotals Bf3GameAudio::sound_fates() const {
	return impl_->ledger.totals();
}

bool Bf3GameAudio::one_shot_tracked(audio::InstanceHandle p_handle) const {
	return impl_->pool != nullptr && impl_->pool->contains(p_handle);
}

uint64_t Bf3GameAudio::one_shot_join_requests() const {
	return impl_->pool != nullptr ? impl_->pool->join_requests() : 0;
}

uint64_t Bf3GameAudio::movement_vaults() const {
	return impl_->movement != nullptr ? impl_->movement->stats().vaults : 0;
}

uint64_t Bf3GameAudio::remote_vaults() const {
	return impl_->remote_vault != nullptr ? impl_->remote_vault->stats().starts : 0;
}

std::vector<std::string> Bf3GameAudio::weapon_patches(bool p_explosive, uint32_t p_one_shot_event) const {
	std::vector<std::string> out;
	if (!impl_->table) {
		return out;
	}
	for (const ba::WeaponAudioDef &d : impl_->table->defs) {
		if (d.program && d.explosive == p_explosive &&
				(p_one_shot_event == 0 || d.one_shot_event == p_one_shot_event) &&
				std::find(out.begin(), out.end(), d.program->name) == out.end()) {
			out.push_back(d.program->name);
		}
	}
	return out;
}

void Bf3GameAudio::set_sum_tap(audio::MixTap *p_tap) {
	if (!impl_->mixer) {
		return;
	}
	AudioServer::get_singleton()->lock();
	impl_->mixer->set_sum_tap(p_tap);
	AudioServer::get_singleton()->unlock();
}

std::string_view Bf3GameAudio::scope_name(uint16_t p_scope) const {
	const Impl &m = *impl_;
	return m.a3.scopes && p_scope < m.a3.scopes->scopes.size() ? std::string_view(m.a3.scopes->scopes[p_scope].name)
															   : std::string_view();
}

const core::PathGuard &Bf3GameAudio::write_guard() const {
	return impl_->capture_guard;
}

void Bf3GameAudio::set_sound_areas(const sim::logic::SoundAreaNatives *p_areas) {
	impl_->areas = p_areas;
}

void Bf3GameAudio::set_ir_reverbs(const sim::logic::IrReverbNatives *p_reverbs) {
	impl_->reverbs = p_reverbs;
}

void Bf3GameAudio::set_sound_states(const host::SoundStateFeed *p_feed) {
	impl_->state_feed = p_feed;
}

const audio::SoundStateAudio &Bf3GameAudio::sound_states() const {
	return impl_->states;
}

const audio::IrReverbFeedStats &Bf3GameAudio::ir_feed() const {
	return impl_->ir_feed.stats();
}

const audio::AreaFeedStats &Bf3GameAudio::area_feed() const {
	return impl_->area_feed.stats();
}

const audio::AreaBeds &Bf3GameAudio::area_beds() const {
	return impl_->beds;
}

void Bf3GameAudio::set_state_follower(audio::MixerCore *p_follower) {
	impl_->state_follower = p_follower;
}

std::optional<float> Bf3GameAudio::mixer_value(uint32_t p_name_hash) const {
	return impl_->mixer != nullptr ? impl_->mixer->mixer_value(p_name_hash) : std::nullopt;
}

#if OPENBF3_BUILD_CHECKS
std::span<const ba::FootstepPost> Bf3GameAudio::footstep_posts() const {
	return impl_->footsteps ? impl_->footsteps->last_posts() : std::span<const ba::FootstepPost>();
}

std::string Bf3GameAudio::footstep_program() const {
	return impl_->soldier && impl_->soldier->footsteps ? impl_->soldier->footsteps->name : std::string();
}

std::optional<ba::FootstepParams> Bf3GameAudio::footstep_params() const {
	return impl_->soldier ? std::optional<ba::FootstepParams>(impl_->soldier->params) : std::nullopt;
}

std::vector<ba::FlyBySound> Bf3GameAudio::flyby_sounds() const {
	return impl_->flyby_sounds;
}

std::string Bf3GameAudio::own_hit_program() const {
	const Impl &m = *impl_;
	return m.soldier && m.soldier->own_hit ? m.soldier->own_hit->name : std::string();
}

std::vector<audio::ShakeEntry> Bf3GameAudio::shake_entries() const {
	const Impl &m = *impl_;
	if (!m.router) {
		return {};
	}
	const std::span<const audio::ShakeEntry> e = m.router->haptics().entries();
	return { e.begin(), e.end() };
}

ba::MovementFoley *Bf3GameAudio::movement_foley() {
	return impl_->movement.get();
}

std::shared_ptr<const core::audio::SoundProgram> Bf3GameAudio::movement_program() const {
	return impl_->soldier ? impl_->soldier->movement : nullptr;
}

core::Result<std::vector<std::string>> Bf3GameAudio::observe_area_waves(
		std::string_view p_patch, float p_area_type) const {
	const Impl &m = *impl_;
	if (m.table == nullptr) {
		return core::make_error("observe area waves: no weapon audio table");
	}
	for (const ba::WeaponAudioDef &d : m.table->defs) {
		if (d.patch == p_patch && d.program != nullptr) {
			const uint32_t event = d.binding.start_event != 0 ? d.binding.start_event : ba::kHashFire;
			return ba::observe_area_waves(d.program, m.bank, m.tuning, p_area_type, event);
		}
	}
	return core::make_error("observe area waves: no weapon patch " + std::string(p_patch));
}
#endif

audio::MixerCore *Bf3GameAudio::mixer() const {
	return impl_->mixer.get();
}

audio::LogicSoundAudio &Bf3GameAudio::logic_sound() {
	return impl_->logic_sound;
}

std::span<const audio::KitAudioVariant> Bf3GameAudio::sound_variants() const {
	return impl_->kits.variants;
}

bool Bf3GameAudio::weapon_bound(uint16_t p_def) const {
	const Impl &m = *impl_;
	return m.table != nullptr && p_def < m.table->defs.size() && m.table->defs[p_def].form != ba::WeaponAudioForm::None;
}

audio::CameraShake Bf3GameAudio::camera_shake(float p_dt, float p_shake_factor) {
	Impl &m = *impl_;
	return m.router ? m.router->haptics().step(p_dt, p_shake_factor) : audio::CameraShake{};
}

GameAudioStats Bf3GameAudio::stats() const {
	const Impl &m = *impl_;
	GameAudioStats s;
	s.programs = m.programs;
	s.program_failures = m.program_failures;
	if (!m.built) {
		return s;
	}
	s.router = m.router->stats();
	s.impacts = m.impacts->stats();
	s.flybys = m.flybys->stats();
	if (m.footsteps) {
		s.footsteps = m.footsteps->stats();
	}
	if (m.own_hit) {
		s.own_hits = m.own_hit->stats();
	}
	if (m.breath) {
		s.breath = m.breath->stats();
	}
	const ba::MixerStats &ms = m.mixer->stats();
	s.mixer_frames = ms.frames.load(std::memory_order_relaxed);
	s.short_blocks = ms.short_blocks.load(std::memory_order_relaxed);
	s.late_blocks = ms.late_blocks.load(std::memory_order_relaxed);
	s.late_commands = ms.late_commands.load(std::memory_order_relaxed);
	s.ring_overflows = ms.ring_overflows.load(std::memory_order_relaxed);
	s.peak_instances = ms.peak_instances.load(std::memory_order_relaxed);
	s.starved_voices = ms.starved_voices.load(std::memory_order_relaxed);
	s.feedback_drops = ms.feedback_drops.load(std::memory_order_relaxed);
	s.max_block_ns = ms.max_block_ns.load(std::memory_order_relaxed);
	s.clock_late = m.clock->late();
	s.output_latency_frames = m.clock->output_latency_frames();
	s.bias_frames = m.clock->bias_frames();
	s.one_shots_live = m.pool->live();
	s.one_shots_peak = m.pool->peak();
	s.one_shots_stolen = m.pool->stolen();
	s.one_shots_failed = m.pool->failed();
	s.one_shots_forgotten = m.pool->forgotten();
	s.auditions = m.auditions_started;
	return s;
}

std::vector<std::string> Bf3GameAudio::load_report() const {
	return impl_->report;
}

void Bf3GameAudio::shutdown() {
	Impl &m = *impl_;
	m.logic_sound.shutdown();
	if (m.player != nullptr) {
		Ref<AudioStreamPlayback> playback = m.player->get_stream_playback();
		m.player->stop();

		AudioServer::get_singleton()->lock();
		if (Bf3AudioPlayback *ours = Object::cast_to<Bf3AudioPlayback>(playback.ptr())) {
			ours->set_mixer(nullptr);
		}
		m.tap.set(nullptr);
		m.tap.set_capture(nullptr);
		AudioServer::get_singleton()->unlock();
		drain_mixer_events(m, *this);
		capture_end(m);
		if (Node *parent = m.player->get_parent()) {
			parent->remove_child(m.player);
		}
		m.player->queue_free();
		m.player = nullptr;
	}
	if (m.stream.is_valid()) {
		m.stream->set_mixer(nullptr);
		m.stream.unref();
	}
	m.router.reset();
	m.impacts.reset();
	m.flybys.reset();
	m.footsteps.reset();
	m.own_hit.reset();
	m.movement.reset();
	m.remote_vault.reset();
	m.breath.reset();
	m.deaths.reset();
	m.vehicles.reset();
	m.vehicle_triggers.reset();
	m.states.set_follower(nullptr);
	m.state_follower = nullptr;
	m.states.set_assets(m.state_assets);
	m.state_feed = nullptr;
	m.state_feed_bound = nullptr;
	m.clock.reset();
	m.mixer.reset();
	m.pool.reset();
	m.check = nullptr;
	m.forwarding = false;
	m.forwarded.clear();
	m.built = false;
}

template <class Impl>
ba::MixerA3Assets load_a3(const core::EbxResolver &p_db, Impl &r_m) {
	std::vector<std::shared_ptr<const ca::SoundProgram>> programs;
	if (r_m.table) {
		for (const ba::WeaponAudioDef &d : r_m.table->defs) {
			programs.push_back(d.program);
			programs.push_back(d.explosion);
		}
	}
	if (r_m.impacts_cache) {
		const std::vector<std::shared_ptr<const ca::SoundProgram>> more = r_m.impacts_cache->programs();
		programs.insert(programs.end(), more.begin(), more.end());
	}
	for (const auto &a : r_m.auditions) {
		programs.push_back(a.second.program);
	}
	for (const ba::FlyBySound &s : r_m.flyby_sounds) {
		if (s.program && std::find(programs.begin(), programs.end(), s.program) == programs.end()) {
			programs.push_back(s.program);
		}
	}
	if (r_m.bed_assets) {
		for (const ba::AreaBedSound &b : r_m.bed_assets->sounds) {
			programs.push_back(b.program);
		}
	}
	if (r_m.soldier) {
		programs.push_back(r_m.soldier->footsteps);
		programs.push_back(r_m.soldier->own_hit);
		programs.push_back(r_m.soldier->movement);
		programs.push_back(r_m.soldier->death);
		programs.push_back(r_m.soldier->breath);
	}
	if (r_m.vehicle_assets) {
		programs.insert(programs.end(), r_m.vehicle_assets->programs.begin(), r_m.vehicle_assets->programs.end());
	}
	ba::MixerA3Assets a3 = ba::load_mixer_a3(p_db, programs);
	char line[200];
	std::snprintf(line, sizeof(line), "audio A3: HDR window %s, %zu scopes, %zu of %zu programs scoped", a3.hdr ? "from the data" : "absent (fixed window)",
			a3.scopes ? a3.scopes->scopes.size() : size_t(0), a3.scoped_patches, programs.size());
	r_m.report.push_back(line);
	if (!a3.notes.empty()) {
		r_m.report.push_back(a3.notes);
	}
	return a3;
}

template <class Impl>
std::shared_ptr<const ba::ImpulseBank> load_impulses(const core::level::LoadedLevel &p_level, Impl &r_m) {
	if (!r_m.a3.master || !(r_m.a3.master->max_reverb_seconds > 0.0f)) {
		r_m.report.push_back("audio IR reverb: off (no master IrReverb length)");
		return nullptr;
	}
	const auto t0 = std::chrono::steady_clock::now();
	ba::ImpulseBankLoad load;
	core::Result<ba::ImpulseBank> bank = ba::load_impulse_bank(
			p_level.db(), p_level.mount(), r_m.a3.master->max_reverb_seconds, ba::kMixRate, &load);
	if (!bank) {
		r_m.report.push_back("audio IR reverb: off (" + bank.error().message + ")");
		return nullptr;
	}
	char line[200];
	std::snprintf(line, sizeof(line), "audio IR reverb: %zu of %zu impulse responses, %u partitions at most, %.1f ms",
			bank->impulses.size(), load.assets, bank->max_partitions, core::ms_since(t0));
	r_m.report.push_back(line);
	if (!load.notes.empty()) {
		r_m.report.push_back(load.notes);
	}
	return std::make_shared<const ba::ImpulseBank>(std::move(*bank));
}

audio::MixerProfile game_audio_profile(const Bf3GameAudio &p_audio) {
	const audio::MixerCore *mixer = p_audio.mixer();
	return mixer != nullptr ? audio::read_mixer_profile(mixer->stats()) : audio::MixerProfile{};
}

std::string game_audio_profile_text(const Bf3GameAudio &p_audio) {
	return p_audio.mixer() != nullptr ? audio::format_mixer_profile(game_audio_profile(p_audio)) : std::string("audio A3: not built");
}

struct AudioCapture {
	std::filesystem::path dir;
	core::PathGuard guard;
	std::unique_ptr<ba::WavRecorder> wav;
	std::vector<ba::MixerCutEvent> events;
	std::vector<std::pair<uint64_t, double>> hitches;
	std::chrono::steady_clock::time_point last_step{};
	bool have_step = false;
	uint64_t hitch_count = 0, events_lost = 0;
	double hitch_max_ms = 0.0;
};

void delete_capture(AudioCapture *p_capture) {
	delete p_capture;
}

namespace {

constexpr double kHitchMs = 50.0;
constexpr int kAudioThreadPriority = 2;
constexpr size_t kMaxCaptureEvents = size_t(1) << 20;

constexpr double kSoundFateLineSeconds = 10.0;

}

template <class Impl> void drain_mixer_events(Impl &r_m, const Bf3GameAudio &p_audio) {
	if (r_m.mixer == nullptr) {
		return;
	}
	AudioCapture *c = r_m.capture.get();
	const bool keep = c != nullptr && !c->dir.empty();
	for (;;) {
		const size_t n = r_m.mixer->poll_cuts(r_m.cut_batch);
		for (size_t i = 0; i < n; ++i) {
			const ba::MixerCutEvent &e = r_m.cut_batch[i];
			r_m.ledger.note(e, p_audio.scope_name(e.scope));
			r_m.beds.on_cut(e);
			r_m.states.on_cut(e);
			r_m.logic_sound.on_cut(e);
			if (r_m.vehicle_triggers) {
				r_m.vehicle_triggers->on_cut(e);
			}
			if (r_m.movement) {
				r_m.movement->on_cut(e);
			}
			if (r_m.breath) {
				r_m.breath->on_cut(e);
			}
			if (r_m.vehicles) {
				r_m.vehicles->on_cut(e);
			}
			if (keep) {
				if (c->events.size() < kMaxCaptureEvents) {
					c->events.push_back(e);
				} else {
					++c->events_lost;
				}
			}
			if (r_m.forwarding && r_m.forwarded.size() < kMaxCaptureEvents) {
				r_m.forwarded.push_back(e);
			}
		}
		if (n < r_m.cut_batch.size()) {
			return;
		}
	}
}

template <class Impl>
void step_sound_states(Impl &r_m, const ba::ListenerState &p_listener, const GameFrame &p_frame) {
	r_m.states.set_follower(r_m.state_follower);
	if (r_m.state_feed != r_m.state_feed_bound) {
		r_m.states.stop_all(*r_m.mixer);
		r_m.local_suppression.reset();
		r_m.state_feed_bound = r_m.state_feed;
		r_m.state_cursor = 0;
	}
	if (r_m.state_feed != nullptr) {
		for (const host::SoundStateEvent &e : r_m.state_feed->since(r_m.state_cursor)) {
			const std::string_view name = r_m.state_feed->state_of(e.node);
			if (e.enter) {
				r_m.states.enable(*r_m.mixer, name, r_m.tuning, p_listener);
			} else {
				r_m.states.disable(*r_m.mixer, name);
			}
		}
		r_m.state_cursor = r_m.state_feed->end();
	}
	ba::LocalSoldierInput soldier;
	soldier.own_alive = p_frame.own_alive;
	soldier.health = p_frame.own_health;
	soldier.in_vehicle = p_frame.own_in_vehicle;
	soldier.dt = float(p_frame.dt);
	r_m.local_states.step(r_m.states, *r_m.mixer, soldier, r_m.tuning, p_listener);
	r_m.local_suppression.step(r_m.states, *r_m.mixer, p_frame.own_suppression_level, r_m.tuning, p_listener);
	r_m.states.step(*r_m.mixer, float(p_frame.dt));
	r_m.lowest_cutoff_hz = std::min(r_m.lowest_cutoff_hz, r_m.states.global_cutoff_hz());
	if (const core::audio::MixGroupSystem *groups = r_m.state_assets ? r_m.state_assets->groups.get() : nullptr) {
		const std::optional<uint16_t> game = groups->index_named("Game"), music = groups->index_named("Music");
		r_m.lowest_game_gain_db = std::min(r_m.lowest_game_gain_db, game ? r_m.mixer->mix_group_gain_db(*game) : 0.0f);
		r_m.lowest_music_gain_db =
				std::min(r_m.lowest_music_gain_db, music ? r_m.mixer->mix_group_gain_db(*music) : 0.0f);
	}
}

template <class Impl> void print_sound_fates(Impl &r_m, bool p_always) {
	const auto now = std::chrono::steady_clock::now();
	if (!p_always && std::chrono::duration<double>(now - r_m.fate_line_at).count() < kSoundFateLineSeconds) {
		return;
	}
	r_m.fate_line_at = now;
	const ba::SoundFateTotals t = p_always || r_m.mixer == nullptr
			? r_m.ledger.totals()
			: r_m.ledger.totals(r_m.mixer->clock(), ba::kMixRate);
	const uint64_t drops = t.other_drops() + t.data_drops();
	if (!p_always && drops == r_m.fate_line_drops) {
		return;
	}
	r_m.fate_line_drops = drops;
	UtilityFunctions::print(String::utf8(("[audio] " + r_m.ledger.format(t)).c_str()));
}

template <class Impl>
void capture_begin(Impl &r_m) {
	r_m.capture.reset(new AudioCapture());

	const std::string prio = user_arg_value("audio-thread-priority");
	if (prio != "keep") {
		request_audio_thread_priority(prio.empty() ? kAudioThreadPriority : std::atoi(prio.c_str()));
	}
	const std::string dir = user_arg_value("audio-capture");
	if (dir.empty() || r_m.mixer == nullptr) {
		return;
	}
	double seconds = 150.0;
	if (const std::string s = user_arg_value("audio-capture-seconds"); !s.empty()) {
		const double v = std::atof(s.c_str());
		seconds = std::isfinite(v) ? std::clamp(v, 1.0, 1800.0) : seconds;
	}
	r_m.capture->dir = std::filesystem::path(dir);
	r_m.capture->guard = r_m.capture_guard;
	r_m.capture->wav = std::make_unique<ba::WavRecorder>(ba::kMixRate, seconds);
	r_m.capture->events.reserve(size_t(1) << 16);
	r_m.tap.set_capture(r_m.capture->wav.get());
}

template <class Impl>
void capture_step(Impl &r_m) {
	AudioCapture *c = r_m.capture.get();
	if (c == nullptr || r_m.mixer == nullptr) {
		return;
	}
	const auto now = std::chrono::steady_clock::now();
	if (c->have_step) {
		const double ms = std::chrono::duration<double, std::milli>(now - c->last_step).count();
		if (ms > kHitchMs) {
			++c->hitch_count;
			c->hitch_max_ms = std::max(c->hitch_max_ms, ms);
			if (!c->dir.empty() && c->hitches.size() < kMaxCaptureEvents) {
				c->hitches.emplace_back(r_m.mixer->clock(), ms);
			}
		}
	}
	c->last_step = now;
	c->have_step = true;
}

template <class Impl>
void capture_end(Impl &r_m) {
	AudioCapture *c = r_m.capture.get();
	if (c == nullptr || r_m.mixer == nullptr) {
		return;
	}
	const ba::MixerStats &ms = r_m.mixer->stats();
	char line[600];
	const int prio = audio_thread_priority();
	const int prio_set = audio_thread_priority_set();
	std::snprintf(line, sizeof(line),
			"; mixer: %llu blocks, %llu late, %llu late commands, %llu starved, %llu decode errors, %llu ring overflows, max block %.3f ms, max call gap %.1f ms, output latency %llu frames, audio thread priority %s%d -> %s%d; main "
			"thread hitches > %.0f ms: %llu (max %.0f ms)",
			(unsigned long long)ms.blocks.load(), (unsigned long long)ms.late_blocks.load(), (unsigned long long)ms.late_commands.load(), (unsigned long long)ms.starved_voices.load(), (unsigned long long)ms.decode_errors.load(),
			(unsigned long long)ms.ring_overflows.load(), double(ms.max_block_ns.load()) / 1e6,
			double(ms.max_call_gap_ns.load()) / 1e6, (unsigned long long)(r_m.clock ? r_m.clock->output_latency_frames() : 0),
			prio == kNoThreadPriority ? "unknown " : "", prio == kNoThreadPriority ? 0 : prio, prio_set == kNoThreadPriority ? "unchanged " : "",
			prio_set == kNoThreadPriority ? 0 : prio_set, kHitchMs, (unsigned long long)c->hitch_count, c->hitch_max_ms);
	UtilityFunctions::print(String::utf8(("[audio] audio health: " + ba::format_mixer_cuts(r_m.mixer->cut_stats()) +
			line + "; " + r_m.ledger.format(r_m.ledger.totals()))
					.c_str()));
	const ba::SoundStateAudioStats &ss = r_m.states.stats();
	UtilityFunctions::print(String::utf8(("[audio] sound states: " + std::to_string(ss.enables) + " enabled, " +
			std::to_string(ss.disables) + " disabled, " + std::to_string(ss.bypass_starts) +
			" bypass sounds started, " + std::to_string(ss.unknown_names) + " unknown names")
					.c_str()));
	char mix_line[640];
	const ba::MixerLevels levels = r_m.mixer->levels();
	const auto bus_db = [&](core::audio::MasterBus p_bus, bool p_rms) {
		const size_t b = size_t(p_bus);
		const double frames = double(levels.blocks) * double(ba::kBlockFrames) * 2.0;
		const double v =
				p_rms ? (frames > 0.0 ? std::sqrt(levels.bus_energy[b] / frames) : 0.0) : double(levels.bus_peak[b]);
		return v > 0.0 ? 20.0 * std::log10(v) : -999.0;
	};
	std::snprintf(mix_line, sizeof(mix_line),
			"[audio] sound state mix: %llu finished, %llu mixer pushes, %llu pops, %u pushed now, %llu refused; "
			"lowest cutoff %.0f Hz, now %.0f Hz; lowest Game group gain %.1f dB, lowest Music group gain %.1f dB; "
			"%llu deaths, %llu respawns, %llu man-downs, Dead %s, ManDown %s; metered %llu blocks: Music bus rms "
			"%.1f dBFS peak %.1f dBFS, LoadingMusic bus rms %.1f dBFS",
			(unsigned long long)ss.finishes, (unsigned long long)ss.mixer_pushes, (unsigned long long)ss.mixer_pops,
			unsigned(r_m.mixer->stats().pushed_mixers.load()),
			(unsigned long long)r_m.mixer->stats().mixer_push_refusals.load(), double(r_m.lowest_cutoff_hz),
			double(r_m.states.global_cutoff_hz()), double(r_m.lowest_game_gain_db), double(r_m.lowest_music_gain_db),
			(unsigned long long)r_m.local_states.stats().deaths, (unsigned long long)r_m.local_states.stats().respawns,
			(unsigned long long)r_m.local_states.stats().man_downs, r_m.states.active(ba::kDeadSoundState) ? "on" : "off",
			r_m.states.active(ba::kManDownSoundState) ? "on" : "off", (unsigned long long)levels.blocks,
			bus_db(core::audio::MasterBus::Music, true), bus_db(core::audio::MasterBus::Music, false),
			bus_db(core::audio::MasterBus::LoadingMusic, true));
	UtilityFunctions::print(mix_line);
	if (r_m.router) {
		const ba::WeaponAudioStats &rs = r_m.router->stats();
		UtilityFunctions::print(String::utf8(("[audio] weapon foley: " + std::to_string(rs.reloads) + " reloads, " + std::to_string(rs.foley) + " foley one-shots, " +
				std::to_string(rs.foley_releases) + " releases, " + std::to_string(rs.foley_out_of_reach) + " out of reach, " + std::to_string(rs.one_shots) + " pool one-shots").c_str()));
		UtilityFunctions::print(String::utf8(("[audio] vehicle weapons: " + std::to_string(rs.vehicle_shots) +
				" shots, " + std::to_string(rs.vehicle_instances) + " instances, " + std::to_string(rs.vehicle_fires) +
				" Fire, " + std::to_string(rs.vehicle_shot_posts) + " ShotFired, " + std::to_string(rs.vehicle_events) +
				" events, " + std::to_string(rs.vehicle_releases) + " releases, " +
				std::to_string(rs.vehicle_detached) + " detached")
						.c_str()));
	}
	if (r_m.impacts) {
		const ba::ImpactAudioStats &is = r_m.impacts->stats();
		UtilityFunctions::print(String::utf8(("[audio] impact and effect sounds: " + std::to_string(is.impacts) +
				" impacts, " + std::to_string(is.effect_sounds) + " effect sounds started, " +
				std::to_string(is.effect_stops) + " stopped, " + std::to_string(is.unknown_patches) +
				" unknown patches, " + std::to_string(is.refused) + " refused")
						.c_str()));
	}
	if (r_m.flybys) {
		const ba::FlyByAudioStats &fs = r_m.flybys->stats();
		UtilityFunctions::print(String::utf8(("[audio] fly-bys: " + std::to_string(fs.bullets) + " bullets, " +
				std::to_string(fs.starts) + " started, " + std::to_string(fs.receding) + " receding, " +
				std::to_string(fs.slow) + " too slow, " + std::to_string(fs.refused) + " refused, " +
				std::to_string(fs.untracked) + " untracked")
						.c_str()));
	}
	if (r_m.footsteps) {
		const ba::FootstepStats &st = r_m.footsteps->stats();
		std::string ids;
		for (size_t i = 0; i < st.by_material.size(); ++i) {
			if (st.by_material[i] != 0) {
				ids += " " + std::to_string(i) + ":" + std::to_string(st.by_material[i]);
			}
		}
		UtilityFunctions::print(String::utf8(("[audio] footsteps: " +
				std::to_string(st.posts[size_t(ba::FootstepEvent::Left)] + st.posts[size_t(ba::FootstepEvent::Right)]) +
				" steps, " + std::to_string(st.posts[size_t(ba::FootstepEvent::Start)]) + " starts, " +
				std::to_string(st.posts[size_t(ba::FootstepEvent::Stop)]) + " stops, " +
				std::to_string(st.posts[size_t(ba::FootstepEvent::Jump)]) + " jumps, " +
				std::to_string(st.posts[size_t(ba::FootstepEvent::Land)]) + " lands, " +
				std::to_string(st.posts[size_t(ba::FootstepEvent::Animated)]) + " from the 1p animation, " +
				std::to_string(st.local_period) + " own on the period, " + std::to_string(st.animated_plants) +
				" on the 3p animation, " + std::to_string(st.refused) + " refused, " + std::to_string(st.no_ground) +
				" without ground, farthest " + std::to_string(st.farthest_m) + " m, by SoundMaterialId" + ids)
						.c_str()));
	}
	if (r_m.movement) {
		const ba::MovementFoleyStats &foley = r_m.movement->stats();
		UtilityFunctions::print(String::utf8(("[audio] movement foley: " + std::to_string(foley.starts) + " starts, " +
				std::to_string(foley.stops) + " stops, " + std::to_string(foley.ended) + " ended, " +
				std::to_string(foley.jumps) + " jumps, peak " + std::to_string(foley.peak_speed) + " m/s")
						.c_str()));
	}
	if (r_m.remote_vault) {
		const ba::RemoteVaultStats &rv = r_m.remote_vault->stats();
		UtilityFunctions::print(String::utf8(("[audio] remote vaults: " + std::to_string(rv.vaults) + " vaults, " +
				std::to_string(rv.starts) + " started, " + std::to_string(rv.refused) + " refused")
						.c_str()));
	}
	if (r_m.vehicles) {
		const ba::VehicleAudioStats &vs = r_m.vehicles->stats();
		UtilityFunctions::print(String::utf8(("[audio] vehicle engines: " + std::to_string(r_m.vehicles->programs()) +
				" patches, " + std::to_string(vs.starts) + " starts, " + std::to_string(vs.stops) + " stops, " +
				std::to_string(vs.ended) + " ended, " + std::to_string(vs.updates) + " updates, peak " +
				std::to_string(vs.peak_live) + " live, " + std::to_string(vs.interior_frames) + " interior frames, " +
				std::to_string(vs.push_failures) + " push failures, " + std::to_string(vs.create_failures) +
				" create failures, peak " + std::to_string(vs.peak_velocity) + " m/s, throttle " +
				std::to_string(vs.peak_throttle) + ", " + std::to_string(vs.audio_updates) + " audio updates")
						.c_str()));
		std::string by_patch;
		for (size_t p = 0; p < r_m.vehicles->programs(); ++p) {
			const ca::SoundProgram *prog = r_m.vehicles->program(p);
			if (prog != nullptr && r_m.vehicles->starts_of(p) > 0) {
				by_patch +=
						(by_patch.empty() ? "" : ", ") + prog->name + " " + std::to_string(r_m.vehicles->starts_of(p));
			}
		}
		UtilityFunctions::print(String::utf8(("[audio] vehicle sound starts by patch: " + by_patch).c_str()));
	}
	if (r_m.vehicle_triggers) {
		const ba::VehicleTriggerStats &ts = r_m.vehicle_triggers->stats();
		UtilityFunctions::print(String::utf8(("[audio] vehicle triggers: " + std::to_string(ts.bullet_impacts) +
				" bullet impacts, " + std::to_string(ts.view_switches) + " view switches, " +
				std::to_string(ts.view_cuts) + " view cuts, " + std::to_string(ts.releases) + " releases, " +
				std::to_string(ts.push_failures) + " push failures, " + std::to_string(ts.create_failures) +
				" create failures")
						.c_str()));
	}
	if (r_m.a3.hdr) {
		const ba::MixerStats &ms = r_m.mixer->stats();
		char hdr[300];
		std::snprintf(hdr, sizeof(hdr),
				"[audio] HDR window at the end: level %.2f dB, top %.2f dB, %.2f dB over WindowMinTop, bottom %.2f dB, "
				"energy %.2f, listener occlusion %.2f, peak occlusion %.2f",
				double(ms.window_level_db.load()), double(ms.window_top_db.load()),
				double(ms.window_top_db.load() - r_m.a3.hdr->window_min_top_db), double(ms.window_bottom_db.load()),
				double(ms.window_energy.load()), double(ms.listener_occlusion.load()), double(r_m.peak_occlusion));
		UtilityFunctions::print(hdr);
	}
	if (r_m.own_hit) {
		const ba::OwnHitStats &hs = r_m.own_hit->stats();
		UtilityFunctions::print(String::utf8(("[audio] own hits: " + std::to_string(hs.hits) + " hits, " +
				std::to_string(hs.starts) + " started, " + std::to_string(hs.refused) + " refused")
						.c_str()));
	}
	if (r_m.deaths) {
		const ba::DeathScreamStats &ds = r_m.deaths->stats();
		UtilityFunctions::print(String::utf8(("[audio] death screams: " + std::to_string(ds.deaths) + " deaths, " +
				std::to_string(ds.starts) + " started, " + std::to_string(ds.refused) + " refused, " +
				std::to_string(ds.unplaced) + " not presented")
						.c_str()));
	}
	if (c->dir.empty()) {
		return;
	}
	const core::PathGuard &guard = c->guard;
	std::error_code ec;
	std::filesystem::create_directories(c->dir, ec);
	std::string result = "[audio] audio capture " + c->dir.string() + ":";
	if (const core::Status st = c->wav->save(guard, c->dir / "mix.wav"); st.ok()) {
		char part[96];
		std::snprintf(part, sizeof(part), " mix.wav %.1f s (%llu frames past the end dropped)", double(c->wav->samples().size()) / 2.0 / double(ba::kMixRate),
				(unsigned long long)c->wav->dropped_frames());
		result += part;
	} else {
		result += " mix.wav ERROR " + st.error().message;
	}
	const auto write_text = [&](const char *p_name, const std::string &p_text) {
		const std::filesystem::path path = c->dir / p_name;
		if (!guard.allows_write(path)) {
			result += std::string(" ") + p_name + " refused by the path guard";
			return;
		}
		std::ofstream f(path, std::ios::binary | std::ios::trunc);
		f << p_text;
		result += std::string(" ") + p_name + (f.good() ? "" : " (write failed)");
	};
	std::string csv = "frame,time_s,kind,handle,step,loudness_db,distance_m,program\n";
	const uint64_t delay = r_m.mixer->output_delay_frames();
	for (const ba::MixerCutEvent &e : c->events) {
		char row[160];
		std::snprintf(row, sizeof(row), "%llu,%.5f,%s,%u,%.6g,%.2f,%.2f,", (unsigned long long)(e.frame + delay),
				double(e.frame + delay) / double(ba::kMixRate), ba::mixer_cut_kind_name(e.kind), unsigned(e.handle),
				double(e.step), double(e.loudness_db), double(e.distance_m));
		csv += row;
		csv += e.program;
		csv += '\n';
	}
	write_text("cuts.csv", csv);
	std::string hitches = "frame,time_s,gap_ms\n";
	for (const auto &h : c->hitches) {
		char row[96];
		std::snprintf(row, sizeof(row), "%llu,%.5f,%.2f\n", (unsigned long long)h.first, double(h.first) / double(ba::kMixRate), h.second);
		hitches += row;
	}
	write_text("hitches.csv", hitches);
	char tail[96];
	std::snprintf(tail, sizeof(tail), "; %zu cuts (%llu lost), %zu hitches", c->events.size(), (unsigned long long)c->events_lost, c->hitches.size());
	result += tail;
	UtilityFunctions::print(String::utf8(result.c_str()));
}

}
