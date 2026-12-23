#include "test_support.h"

#include "bf3/audio/audio_config.h"
#include "bf3/audio/audio_load.h"
#include "bf3/audio/master_mix.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/voice_cull.h"
#include "bf3/audio/weapon_audio.h"
#include "bf3/client_audio/game_audio_frame.h"
#include "bf3/client_audio/loading_music.h"
#include "bf3/client_audio/local_sound_states.h"
#include "bf3/client_audio/sound_fate_ledger.h"
#include "bf3/client_audio/sound_state_audio.h"
#include "bf3/core/audio/sound_states.h"
#include "bf3/core/audio/sound_stream.h"
#include "bf3/core/audio/wave_bank.h"
#include "bf3/core/gameplay/soldier_camera.h"
#include "bf3/core/gameplay/soldier_def.h"
#include "bf3/host/level_load.h"
#include "bf3/host/sound_state_feed.h"
#include "bf3/host/ui_flow_session.h"

#include <doctest/doctest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <vector>

using namespace bf3;
namespace ba = bf3::audio;
namespace ca = bf3::core::audio;

namespace {

constexpr uint32_t kTickFrames = ba::kMixRate / 60;
constexpr const char *kLoopPatch = "sound/vehicles/land/m1a2_abrams/m1a2_abrams";
constexpr const char *kOneShotPatch = "sound/bullet_craft/bullet_impacts/bullet_impact_concrete";

struct StatesFixture {
	test::Mounted mount;
	std::unique_ptr<host::LevelDatabase> db;
	std::shared_ptr<const ba::SoundStateAudioAssets> states;
	std::vector<std::shared_ptr<const ca::SoundProgram>> others;
	std::shared_ptr<const ca::WaveBank> bank;
	ba::AudioTuning tuning;
	ba::MixerA3Assets a3;
};

StatesFixture *states_fixture() {
	static std::unique_ptr<StatesFixture> fixture;
	static bool tried = false;
	if (tried) {
		return fixture.get();
	}
	tried = true;
	auto f = std::make_unique<StatesFixture>();
	if (!test::open_install(f->mount)) {
		test::skip_install_case("no BF3 install found");
		return nullptr;
	}
	core::Result<host::LevelDatabase> db =
			host::open_level_database(f->mount.install, "MP_007", "ConquestLarge0", 0, nullptr);
	REQUIRE_MESSAGE(db.ok(), (db.ok() ? std::string() : db.error().message));
	f->db = std::make_unique<host::LevelDatabase>(std::move(*db));
	core::Result<std::shared_ptr<const ba::SoundStateAudioAssets>> states =
			ba::load_sound_state_audio(*f->mount.install, *f->db->level, 0);
	REQUIRE_MESSAGE(states.ok(), (states.ok() ? std::string() : states.error().message));
	f->states = *states;
	for (const char *patch : { kLoopPatch, kOneShotPatch }) {
		core::Result<std::shared_ptr<const ca::SoundProgram>> p = ba::compile_patch_lenient(f->db->level->db(), patch);
		REQUIRE_MESSAGE(p.ok(), (p.ok() ? std::string() : p.error().message));
		f->others.push_back(*p);
	}
	core::Result<std::vector<ca::SoundWaveInfo>> waves = ba::read_program_waves(f->db->level->db(), f->others);
	REQUIRE(waves.ok());
	core::Result<std::shared_ptr<const ca::WaveBank>> bank =
			ca::WaveBank::load(*f->mount.install, f->db->level->mount(), std::move(*waves), ca::WaveBankOptions{});
	REQUIRE(bank.ok());
	f->bank = *bank;
	std::ifstream cfg(OPENBF3_AUDIO_TUNING_CFG, std::ios::binary);
	REQUIRE(cfg.good());
	std::stringstream text;
	text << cfg.rdbuf();
	core::Result<ba::AudioTuning> tuning = ba::parse_audio_tuning(text.str());
	REQUIRE(tuning.ok());
	f->tuning = *tuning;
	std::vector<std::shared_ptr<const ca::SoundProgram>> programs = f->others;
	for (const std::shared_ptr<const ca::SoundProgram> &p : f->states->bypass) {
		if (p) {
			programs.push_back(p);
		}
	}
	f->a3 = ba::load_mixer_a3(f->db->level->db(), programs);
	fixture = std::move(f);
	return fixture.get();
}

ba::InstanceHandle start_at(ba::MixerCore &r_mixer, const StatesFixture &p_f, size_t p_program, const core::Vec3 &p_at,
		const ba::ListenerState &p_listener) {
	core::Result<std::unique_ptr<ba::PatchInstance>> inst =
			ba::PatchInstance::create(p_f.others[p_program], p_f.bank, p_f.tuning, 7 + p_program, ba::kMixRate);
	REQUIRE(inst.ok());
	ba::EmitterState e;
	e.position = p_at;
	(*inst)->set_geometry(e, p_listener);
	ba::MixerCommand c;
	c.type = ba::MixerCommandType::Start;
	c.handle = r_mixer.next_handle();
	c.instance = inst->get();
	REQUIRE(r_mixer.push(c));
	(void)inst->release();
	if (p_f.others[p_program]->start_event != 0) {
		ba::MixerCommand ev;
		ev.type = ba::MixerCommandType::PostEvent;
		ev.handle = c.handle;
		ev.name_hash = p_f.others[p_program]->start_event;
		REQUIRE(r_mixer.push(ev));
	}
	return c.handle;
}

struct SumCapture final : ba::MixTap {
	std::vector<float> samples;
	void on_block(const float *p_interleaved_stereo, uint32_t p_frames, uint64_t) override {
		samples.insert(samples.end(), p_interleaved_stereo, p_interleaved_stereo + size_t(p_frames) * 2);
	}
};

double rms(std::span<const float> p_samples) {
	double sum = 0.0;
	for (const float v : p_samples) {
		sum += double(v) * double(v);
	}
	return p_samples.empty() ? 0.0 : std::sqrt(sum / double(p_samples.size()));
}

std::vector<float> decode_wave(const ca::WaveBank &p_bank, std::string_view p_name_part, float &r_seconds) {
	for (size_t w = 0; w < p_bank.waves().size(); ++w) {
		const ca::SoundWaveInfo &info = p_bank.waves()[w];
		if (info.name.find(p_name_part) == std::string::npos || info.variations.empty()) {
			continue;
		}
		const ca::WaveVariation &var = info.variations.front();
		REQUIRE_FALSE(var.segments.empty());
		r_seconds = var.segments.front().length_seconds;
		ca::StreamDecoder dec;
		REQUIRE(dec.open(p_bank.chunk(ca::WaveId(w), var.chunk_index), var.segments.front().samples_offset).ok());
		REQUIRE(dec.header().channels == 2);
		std::vector<float> out(size_t(dec.header().total_frames) * 2);
		core::Result<uint32_t> n = dec.read(out.data(), dec.header().total_frames);
		REQUIRE(n.ok());
		out.resize(size_t(*n) * 2);
		return out;
	}
	FAIL("no wave named like " << p_name_part);
	return {};
}

struct StateRig {
	const StatesFixture &f;
	ba::MixerCore mixer;
	ba::SoundStateAudio states;
	ba::LocalSoundStates local;
	ba::ListenerState listener;
	std::vector<float> buffer;
	std::vector<ba::MixerCutEvent> cuts;
	int updates = 0;
	bool own_alive = true;
	float own_health = 100.0f;
	bool own_in_vehicle = false;

	static ba::MixerConfig config(const StatesFixture &p_f) {
		const ba::GameMixerSizes sizes = ba::game_mixer_sizes(p_f.tuning);
		ba::MixerConfig mc = ba::game_mixer_config(p_f.tuning, sizes, 8192);
		ba::apply_mixer_a3(p_f.a3, mc);
		mc.mix_groups = p_f.states->groups;
		return mc;
	}
	explicit StateRig(const StatesFixture &p_f) : f(p_f), mixer(config(p_f)), buffer(size_t(ba::kMixRate / 30) * 2) {
		mixer.record_cuts(true);
		states.set_assets(p_f.states);
		const core::Result<core::gameplay::SoldierDef> soldier = core::gameplay::read_soldier_def(f.db->level->db());
		REQUIRE_MESSAGE(soldier.ok(), (soldier.ok() ? std::string() : soldier.error().message));
		local.configure(*soldier);
	}
	void update() {
		ba::LocalSoldierInput in;
		in.own_alive = own_alive;
		in.health = own_health;
		in.in_vehicle = own_in_vehicle;
		in.dt = 1.0f / 30.0f;
		local.step(states, mixer, in, f.tuning, listener);
		states.step(mixer, 1.0f / 30.0f);
		mixer.mix(buffer.data(), ba::kMixRate / 30);
		std::array<ba::MixerCutEvent, 256> batch;
		for (size_t n = mixer.poll_cuts(batch); n > 0; n = mixer.poll_cuts(batch)) {
			for (size_t i = 0; i < n; ++i) {
				states.on_cut(batch[i]);
				cuts.push_back(batch[i]);
			}
		}
		++updates;
	}
	float group(std::string_view p_name) const {
		const std::optional<uint16_t> g = f.states->groups->index_named(p_name);
		REQUIRE(g.has_value());
		return mixer.mix_group_gain_db(*g);
	}
	float pitch(std::string_view p_name) const {
		const std::optional<uint16_t> g = f.states->groups->index_named(p_name);
		REQUIRE(g.has_value());
		return mixer.mix_group_pitch(*g);
	}
	bool cut(ba::InstanceHandle p_handle, ba::MixerCutKind p_kind) const {
		return std::any_of(cuts.begin(), cuts.end(),
				[&](const ba::MixerCutEvent &e) { return e.handle == p_handle && e.kind == p_kind; });
	}
};
}

TEST_SUITE("audio-states") {
	TEST_CASE("Caspian's spawn screen through the client audio path: the data's Menu state, its drone, a held loop and "
			  "a dropped one-shot (R12-VS-drops)") {
		StatesFixture *f = states_fixture();
		if (f == nullptr) {
			return;
		}
		REQUIRE(f->others[0]->is_looping);
		REQUIRE_FALSE(f->others[0]->is_persistent);
		REQUIRE_FALSE(f->others[1]->is_looping);
		REQUIRE_FALSE(f->others[1]->is_persistent);
		const ca::SoundStateDef *menu = f->states->settings.find("Menu");
		REQUIRE(menu != nullptr);
		CHECK(menu->lp_cutoff_hz == doctest::Approx(600.0f));
		CHECK(menu->fade_in_s == doctest::Approx(0.27f));
		CHECK(menu->fade_out_s == doctest::Approx(1.0f));
		CHECK(menu->bypass_sound == "sound/ui/spawnmenu_soundstate_bypasssound");
		CHECK(f->states->settings.impaired_hearing_impulse_threshold == doctest::Approx(300.0f));
		CHECK(f->states->failures == 0);

		host::UiFlowSessionOptions options;
		options.initialize_screens = false;
		core::Result<std::unique_ptr<host::UiFlowSession>> session =
				host::UiFlowSession::create(*f->db->level, options);
		REQUIRE_MESSAGE(session.ok(), (session.ok() ? std::string() : session.error().message));
		host::UiFlowSession &flow = **session;
		const host::SoundStateFeed &feed = flow.sound_state_feed();
		CHECK(feed.stats().state_nodes >= 2);
		CHECK(feed.stats().unnamed_nodes == 0);

		const ba::GameMixerSizes sizes = ba::game_mixer_sizes(f->tuning);
		ba::MixerConfig mc = ba::game_mixer_config(f->tuning, sizes, 8192);
		ba::apply_mixer_a3(f->a3, mc);
		REQUIRE(mc.hdr.has_value());
		REQUIRE(mc.master != nullptr);
		ba::MixerCore mixer(mc);
		mixer.record_cuts(true);
		ba::SoundFateLedger ledger;
		ba::SoundStateAudio states;
		states.set_assets(f->states);
		std::vector<float> buffer(size_t(kTickFrames) * 2);
		std::vector<ba::MixerCutEvent> cuts;
		ba::ListenerState listener;
		listener.position = { 0.0f, 150.0f, 0.0f };
		const core::Vec3 far{ 3000.0f, 150.0f, 0.0f };
		const core::Vec3 farther{ 3000.0f, 150.0f, 100.0f };
		uint64_t cursor = feed.end();
		std::vector<std::pair<std::string, bool>> seen;
		host::UiGameState game;
		game.joined = true;
		game.phase = net::MatchPhase::InRound;
		double menu_on_s = -1.0, menu_600_s = -1.0, menu_off_s = -1.0, open_again_s = -1.0, exit_s = -1.0;
		float drone_rms_peak = 0.0f;
		ba::InstanceHandle loop = ba::kNoInstance, shot = ba::kNoInstance;
		const auto tick = [&](int p_tick) {
			REQUIRE(flow.update(game).ok());
			for (const host::SoundStateEvent &e : feed.since(cursor)) {
				const std::string name(feed.state_of(e.node));
				seen.emplace_back(name, e.enter);
				if (e.enter) {
					states.enable(mixer, name, f->tuning, listener);
				} else {
					exit_s = exit_s < 0.0 && name == "Menu" ? double(p_tick) / 60.0 : exit_s;
					states.disable(mixer, name);
				}
			}
			cursor = feed.end();
			for (const auto &[h, at] : { std::pair{ loop, far }, std::pair{ shot, farther } }) {
				if (h != ba::kNoInstance) {
					ba::MixerCommand em;
					em.type = ba::MixerCommandType::SetEmitter;
					em.handle = h;
					em.emitter.position = at;
					REQUIRE(mixer.push(em));
				}
			}
			states.step(mixer, 1.0f / 60.0f);
			ba::MixerCommand listen;
			listen.type = ba::MixerCommandType::SetListener;
			listen.listener = listener;
			REQUIRE(mixer.push(listen));
			mixer.mix(buffer.data(), kTickFrames);
			std::array<ba::MixerCutEvent, 256> batch;
			for (size_t n = mixer.poll_cuts(batch); n > 0; n = mixer.poll_cuts(batch)) {
				for (size_t i = 0; i < n; ++i) {
					ledger.note(batch[i], {});
					states.on_cut(batch[i]);
					cuts.push_back(batch[i]);
				}
			}
			const double s = double(p_tick + 1) / 60.0;
			if (menu_on_s < 0.0 && states.active("Menu")) {
				menu_on_s = s;
			}
			if (menu_600_s < 0.0 && states.cutoff_hz("Menu") <= 600.0f) {
				menu_600_s = s;
			}
			if (menu_on_s >= 0.0 && menu_off_s < 0.0 && game.own_spawns > 0 && !states.active("Menu")) {
				menu_off_s = s;
			}
			if (p_tick < 180 && states.active("Menu") && states.cutoff_hz("Menu") <= 600.0f) {
				float peak = 0.0f;
				for (const float v : buffer) {
					peak = std::max(peak, std::fabs(v));
				}
				drone_rms_peak = std::max(drone_rms_peak, peak);
			}
			if (exit_s >= 0.0 && open_again_s < 0.0 && states.cutoff_hz("Menu") >= ba::kSoundStateOpenHz) {
				open_again_s = s;
			}
		};
		int t = 0;
		for (; t < 60; ++t) {
			tick(t);
		}
		loop = start_at(mixer, *f, 0, far, listener);
		shot = start_at(mixer, *f, 1, farther, listener);
		for (; t < 180; ++t) {
			tick(t);
		}
		const ba::SoundFateTotals on_screen = ledger.totals();
		const std::string on_screen_line = ledger.format(on_screen);
		listener.position = far;
		for (; t < 240; ++t) {
			tick(t);
		}
		game.own_spawns = 1;
		for (; t < 420; ++t) {
			tick(t);
		}
		std::string sequence;
		for (const auto &[name, enter] : seen) {
			sequence += (sequence.empty() ? "" : ", ") + name + (enter ? " Enter" : " Exit");
		}
		const auto first = [&](ba::InstanceHandle p_h, ba::MixerCutKind p_kind) {
			for (const ba::MixerCutEvent &e : cuts) {
				if (e.handle == p_h && e.kind == p_kind) {
					return double(e.frame) / double(ba::kMixRate);
				}
			}
			return -1.0;
		};
		const ba::InstanceHandle drone = [&] {
			for (const ba::MixerCutEvent &e : cuts) {
				if (e.kind == ba::MixerCutKind::Request &&
						std::string_view(e.program).find("spawnmenu_soundstate_bypasssound") !=
								std::string_view::npos) {
					return e.handle;
				}
			}
			return ba::kNoInstance;
		}();
		size_t drone_suspends = 0;
		for (const ba::MixerCutEvent &e : cuts) {
			drone_suspends += e.handle == drone && e.kind == ba::MixerCutKind::Suspend ? 1 : 0;
		}
		std::printf(
				"audio.states.spawn_screen: sound states %s; Menu on at %.3f s, 600 Hz at %.3f s, off at %.3f s, the "
				"Menu cutoff open again at %.3f s; drone peak %.4f before the loop resumes, %zu suspends; the far "
				"loop resumed at %.3f s; "
				"the far one-shot culled at %.3f s\n  spawn screen: %s\n  after deploy: %s\n",
				sequence.c_str(), menu_on_s, menu_600_s, menu_off_s, open_again_s, double(drone_rms_peak),
				drone_suspends, first(loop, ba::MixerCutKind::Resume), first(shot, ba::MixerCutKind::Cull),
				on_screen_line.c_str(), ledger.format(ledger.totals()).c_str());

		CHECK(sequence == "Menu Enter, Menu Enter, Menu Exit");
		CHECK(menu_on_s > 0.0);
		CHECK(menu_on_s < 0.5);
		CHECK(menu_600_s - menu_on_s == doctest::Approx(0.27).epsilon(0.08));
		REQUIRE(drone != ba::kNoInstance);
		CHECK(first(drone, ba::MixerCutKind::Start) >= 0.0);
		CHECK(drone_suspends == 0);
		CHECK(first(shot, ba::MixerCutKind::Cull) >= 0.0);
		CHECK(first(shot, ba::MixerCutKind::Start) < 0.0);
		CHECK(first(loop, ba::MixerCutKind::Resume) > 3.0);
		CHECK(on_screen.data_drops() == 1);
		CHECK(on_screen.other_drops() == 0);
		CHECK(on_screen.held() == 1);
		CHECK(menu_off_s > 4.0);
		CHECK(open_again_s - exit_s == doctest::Approx(1.0).epsilon(0.05));
		CHECK(first(drone, ba::MixerCutKind::Finish) > 4.0);
		CHECK(states.stats().unknown_names == 0);
		const core::SnapshotDiff diff = core::diff_snapshots(f->mount.before, f->mount.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}
	TEST_CASE("the Menu state's drone is audible on the spawn screen at its data level, -28 dB, from about 1 s after "
			  "Enter (R13-SS-drone, R13-SS-vectors V4)") {
		StatesFixture *f = states_fixture();
		if (f == nullptr) {
			return;
		}
		const ba::GameMixerSizes sizes = ba::game_mixer_sizes(f->tuning);
		ba::MixerConfig mc = ba::game_mixer_config(f->tuning, sizes, 8192);
		ba::apply_mixer_a3(f->a3, mc);
		ba::MixerCore mixer(mc);
		SumCapture sum;
		mixer.set_sum_tap(&sum);
		ba::SoundStateAudio states;
		states.set_assets(f->states);
		ba::ListenerState listener;
		constexpr uint32_t kUpdate = ba::kMixRate / 30;
		std::vector<float> buffer(size_t(kUpdate) * 2);
		REQUIRE(states.enable(mixer, "Menu", f->tuning, listener));
		for (int u = 0; u < 150; ++u) {
			states.step(mixer, 1.0f / 30.0f);
			ba::MixerCommand listen;
			listen.type = ba::MixerCommandType::SetListener;
			listen.listener = listener;
			REQUIRE(mixer.push(listen));
			mixer.mix(buffer.data(), kUpdate);
		}
		float loop_s = 0.0f;
		const std::vector<float> wave = decode_wave(*f->states->bank, "spawnmenu_drone_wave", loop_s);
		REQUIRE(loop_s > 2.0f);
		const size_t from = size_t(1.2 * ba::kMixRate) * 2, count = size_t(double(loop_s) * ba::kMixRate) * 2;
		REQUIRE(sum.samples.size() >= from + count);
		const double wave_rms = rms(wave);
		const double out_rms = rms(std::span<const float>(sum.samples).subspan(from, count));
		const double first_rms = rms(std::span<const float>(sum.samples).subspan(0, size_t(0.1 * ba::kMixRate) * 2));
		const double level_db = 20.0 * std::log10(std::max(out_rms, 1.0e-12) / std::max(wave_rms, 1.0e-12));
		std::printf(
				"audio.states.spawn_screen: Menu drone, one %.3f s loop from 1.2 s after Enter: %.2f dB against its "
				"wave (rms %.6f of %.6f); first 0.1 s rms %.6f\n",
				double(loop_s), level_db, out_rms, wave_rms, first_rms);
		// SOURCE: notes R13-SS-drone Rule 3 and 4 and R13-SS-vectors V4 (a = clamp(play time, 0, 1); -28 dB from about
		// tM + 1.04 s, before the unidentified X, D and Dir terms).
		CHECK(std::fabs(level_db + 28.0) <= 1.0);
		CHECK(first_rms < out_rms * 0.1);
	}
	TEST_CASE("Caspian's first deploy screen: the Menu state's cutoff, mixer groups, drone gain and release on the "
			  "client mixer (R13-SS-states Rules 1, 2, 4 and 5, R13-SS-vectors V4)") {
		StatesFixture *f = states_fixture();
		if (f == nullptr) {
			return;
		}
		REQUIRE(f->states->groups != nullptr);
		REQUIRE_MESSAGE(
				f->states->failures == 0, (f->states->errors.empty() ? std::string() : f->states->errors.front()));
		StateRig rig(*f);
		REQUIRE(rig.states.enable(rig.mixer, "Menu", f->tuning, rig.listener));
		const ba::InstanceHandle drone = rig.states.bypass_of("Menu");
		REQUIRE(drone != ba::kNoInstance);
		// SOURCE: notes R13-SS-vectors V4 (cutoff 21111, 18222, 12444, 888.9 Hz after 1, 2, 4, 8 updates of 1/30 s and
		// 600 Hz from the 9th; mixer groups at their targets after 3 updates).
		const std::array<std::pair<int, float>, 5> steps{ { { 1, 21111.1f }, { 2, 18222.2f }, { 4, 12444.4f },
				{ 8, 888.9f }, { 9, 600.0f } } };
		for (const auto &[at, hz] : steps) {
			while (rig.updates < at) {
				rig.update();
			}
			CAPTURE(at);
			CHECK(rig.states.cutoff_hz("Menu") == doctest::Approx(hz).epsilon(1.0e-3));
			CHECK(rig.states.global_cutoff_hz() == doctest::Approx(hz).epsilon(1.0e-3));
			if (at == 1) {
				CHECK(rig.states.weight("Menu") == doctest::Approx(1.0f / 30.0f / 0.27f).epsilon(1.0e-3));
			}
		}
		CHECK(rig.mixer.stats().state_low_pass_hz.load() == doctest::Approx(600.0f));
		CHECK(rig.states.weight("Menu") == doctest::Approx(1.0f));
		const std::array<std::pair<std::string_view, float>, 13> want{ { { "Bullet_FlyBys", -60.0f },
				{ "Bullet_Impacts", -60.0f }, { "HUD", -60.0f }, { "Game", -10.0f }, { "Weapons", -10.0f },
				{ "Vehicles", -10.0f }, { "World", -15.0f }, { "Ambients", -15.0f }, { "Music", -6.0f },
				{ "CinematicMusic", -6.0f }, { "RadioVO", -6.0f }, { "Cutscenes", 0.0f }, { "MenuSounds", 0.0f } } };
		for (const auto &[group, db] : want) {
			CAPTURE(group);
			CHECK(rig.group(group) == doctest::Approx(db).epsilon(1.0e-4));
		}
		CHECK(rig.pitch("Bullet_FlyBys") == doctest::Approx(0.85f));
		CHECK(rig.pitch("Bullet_Impacts") == doctest::Approx(0.85f));
		CHECK(rig.pitch("Weapons") == doctest::Approx(1.0f));
		CHECK(rig.mixer.stats().pushed_mixers.load() == 1);
		while (rig.updates < 60) {
			rig.update();
		}
		REQUIRE(rig.states.disable(rig.mixer, "Menu"));
		for (int u = 0; u < 15; ++u) {
			rig.update();
		}
		// SOURCE: notes R13-SS-vectors V4 (after Exit the cutoff rises at 23400 Hz/s, the groups are back at 0 dB in
		// 0.2 s and the drone is stopped on the first update after 1.0 s).
		CHECK(rig.states.cutoff_hz("Menu") == doctest::Approx(600.0f + 23400.0f * 0.5f).epsilon(1.0e-3));
		CHECK(rig.group("Game") == doctest::Approx(0.0f));
		CHECK(rig.group("Bullet_FlyBys") == doctest::Approx(0.0f));
		CHECK(rig.pitch("Bullet_FlyBys") == doctest::Approx(1.0f));
		CHECK(rig.states.active("Menu"));
		CHECK(rig.states.weight("Menu") == doctest::Approx(0.5f).epsilon(1.0e-3));
		while (rig.updates < 60 + 29) {
			rig.update();
		}
		CHECK(rig.states.active("Menu"));
		rig.update();
		CHECK(rig.states.global_cutoff_hz() == doctest::Approx(24000.0f));
		rig.update();
		CHECK_FALSE(rig.states.active("Menu"));
		for (int u = 0; u < 30; ++u) {
			rig.update();
		}
		CHECK(rig.cut(drone, ba::MixerCutKind::Finish));
		CHECK(rig.mixer.stats().pushed_mixers.load() == 0);
		CHECK(rig.states.stats().finishes == 1);
		CHECK(rig.states.stats().push_failures == 0);
	}

	TEST_CASE("on-foot MP death: Dying (one update), ManDown (950 Hz over 1 s, bypass, ScriptedVO -100 dB), Dead after "
			  "the 13 s ManDown window with the checked cutoff ramps, then respawn (R22-SS-drivers2 Rule 1, Checker)") {
		StatesFixture *f = states_fixture();
		if (f == nullptr) {
			return;
		}
		const ca::SoundStateDef *man = f->states->settings.find("ManDown");
		REQUIRE(man != nullptr);
		CHECK(man->lp_cutoff_hz == doctest::Approx(950.0f));
		CHECK(man->fade_in_s == doctest::Approx(1.0f));
		CHECK(man->fade_out_s == doctest::Approx(2.0f));
		CHECK_FALSE(man->fade_sound);
		CHECK(man->bypass_sound == "sound/character/fx/man_down_state");
		CHECK(man->mixer == "sound/mixers/mandown_soundstate_mixer");
		const ca::SoundStateDef *dead = f->states->settings.find("Dead");
		REQUIRE(dead != nullptr);
		CHECK(dead->lp_cutoff_hz == doctest::Approx(950.0f));
		CHECK(dead->fade_in_s == doctest::Approx(0.3f));
		CHECK(dead->fade_out_s == doctest::Approx(1.0f));
		CHECK_FALSE(dead->fade_sound);
		CHECK(dead->bypass_sound.empty());
		CHECK(dead->mixer == "sound/mixers/mandown_soundstate_mixer");
		CHECK(f->states->settings.supression_threshold == doctest::Approx(0.1f));
		const core::Result<core::gameplay::SoldierDef> soldier =
				core::gameplay::read_soldier_def(f->db->level->db());
		REQUIRE_MESSAGE(soldier.ok(), (soldier.ok() ? std::string() : soldier.error().message));
		CHECK(soldier->low_health_threshold == doctest::Approx(30.0f));
		CHECK(soldier->man_down_time == doctest::Approx(13.0f));
		CHECK(soldier->man_down_health_points == doctest::Approx(9999.0f));
		CHECK(soldier->post_revive_health == doctest::Approx(20.0f));
		CHECK_FALSE(soldier->interactive_man_down);
		CHECK(f->states->settings.find("Revive") == nullptr);

		StateRig rig(*f);
		rig.update();
		rig.update();
		CHECK(rig.local.state() == ba::SoldierSoundState::Alive);
		rig.own_health = 29.0f;
		rig.update();
		CHECK(rig.local.state() == ba::SoldierSoundState::LowHealth);
		rig.own_health = 30.0f;
		rig.update();
		CHECK(rig.local.state() == ba::SoldierSoundState::Alive);
		rig.own_alive = false;
		rig.own_health = 0.0f;
		rig.update();
		CHECK(rig.local.state() == ba::SoldierSoundState::DyingA);
		CHECK_FALSE(rig.states.active("ManDown"));
		CHECK_FALSE(rig.states.active("Dead"));
		CHECK(rig.states.global_cutoff_hz() == doctest::Approx(24000.0f));
		rig.update();
		CHECK(rig.local.state() == ba::SoldierSoundState::ManDown);
		CHECK(rig.states.active("ManDown"));
		CHECK_FALSE(rig.states.active("Dead"));
		CHECK(rig.states.bypass_of("ManDown") != ba::kNoInstance);
		CHECK(rig.states.cutoff_hz("ManDown") == doctest::Approx(24000.0f - 23050.0f / 30.0f));
		for (int u = 0; u < 29; ++u) {
			rig.update();
		}
		// SOURCE: notes R22-SS-drivers2 Rule 1 and test vectors (ManDown 950 Hz over 1.0 s at -23050 Hz/s).
		CHECK(rig.states.cutoff_hz("ManDown") == doctest::Approx(950.0f));
		CHECK(rig.states.global_cutoff_hz() == doctest::Approx(950.0f));
		CHECK(rig.group("ScriptedVO") == doctest::Approx(-100.0f).epsilon(1.0e-4));
		CHECK(rig.states.bypass_of("ManDown") != ba::kNoInstance);
		CHECK(rig.mixer.stats().pushed_mixers.load() == 1);
		CHECK(rig.local.stats().man_downs == 1);
		CHECK(rig.local.stats().deaths == 0);
		while (rig.local.state() == ba::SoldierSoundState::ManDown) {
			rig.update();
			REQUIRE(rig.updates < 460);
		}
		CHECK(rig.local.state() == ba::SoldierSoundState::Dead);
		CHECK(rig.states.active("Dead"));
		CHECK(rig.states.active("ManDown"));
		CHECK(rig.local.stats().deaths == 1);
		CHECK(rig.local.stats().dying == 1);
		const float dead_rate = (24000.0f - 950.0f) / 0.3f;
		const float man_rate = (24000.0f - 950.0f) / 2.0f;
		// SOURCE: notes R22-SS-drivers2 Checker correction 2 (at 8/30 s ManDown is 4023 Hz and Dead is 3511 Hz, so
		// the global minimum is 3511 Hz; sample peak 3639 Hz at 7/30 s; crossing 3957 Hz at 0.261 s).
		CHECK(rig.states.cutoff_hz("ManDown") == doctest::Approx(950.0f + man_rate / 30.0f).epsilon(1.0e-3));
		CHECK(rig.states.cutoff_hz("Dead") == doctest::Approx(24000.0f - dead_rate / 30.0f).epsilon(1.0e-3));
		CHECK(rig.states.global_cutoff_hz() == doctest::Approx(950.0f + man_rate / 30.0f).epsilon(1.0e-3));
		float peak = rig.states.global_cutoff_hz();
		for (int step = 2; step <= 9; ++step) {
			rig.update();
			const float man_hz = std::min(24000.0f, 950.0f + man_rate * float(step) / 30.0f);
			const float dead_hz = std::max(950.0f, 24000.0f - dead_rate * float(step) / 30.0f);
			CAPTURE(step);
			CHECK(rig.states.cutoff_hz("ManDown") == doctest::Approx(man_hz).epsilon(1.0e-3));
			CHECK(rig.states.cutoff_hz("Dead") == doctest::Approx(dead_hz).epsilon(1.0e-3));
			CHECK(rig.states.global_cutoff_hz() == doctest::Approx(std::min(man_hz, dead_hz)).epsilon(1.0e-3));
			peak = std::max(peak, rig.states.global_cutoff_hz());
			if (step == 2) {
				CHECK(rig.states.global_cutoff_hz() == doctest::Approx(1718.33f).epsilon(1.0e-3));
			}
			if (step == 7) {
				CHECK(rig.states.global_cutoff_hz() == doctest::Approx(3639.17f).epsilon(1.0e-3));
			}
			if (step == 8) {
				CHECK(rig.states.cutoff_hz("ManDown") == doctest::Approx(4023.33f).epsilon(1.0e-3));
				CHECK(rig.states.cutoff_hz("Dead") == doctest::Approx(3511.11f).epsilon(1.0e-3));
				CHECK(rig.states.global_cutoff_hz() == doctest::Approx(3511.11f).epsilon(1.0e-3));
			}
			if (step == 9) {
				CHECK(rig.states.global_cutoff_hz() == doctest::Approx(950.0f));
			}
		}
		CHECK(peak == doctest::Approx(3639.17f).epsilon(1.0e-3));
		const float cross_t = (24000.0f - 950.0f) / (man_rate + dead_rate);
		CHECK(cross_t == doctest::Approx(0.26087f).epsilon(1.0e-3));
		CHECK(950.0f + man_rate * cross_t == doctest::Approx(3956.5f).epsilon(1.0e-3));
		for (int u = 0; u < 60; ++u) {
			rig.update();
		}
		CHECK(rig.states.global_cutoff_hz() == doctest::Approx(950.0f));
		CHECK_FALSE(rig.states.active("ManDown"));
		CHECK(rig.states.stats().bypass_stops == 1);
		rig.own_alive = true;
		rig.own_health = 100.0f;
		rig.update();
		CHECK(rig.local.state() == ba::SoldierSoundState::Alive);
		CHECK(rig.local.stats().respawns == 1);
		CHECK_FALSE(rig.local.dead_on());
		for (int u = 0; u < 30; ++u) {
			rig.update();
		}
		CHECK(rig.states.global_cutoff_hz() == doctest::Approx(24000.0f));
		CHECK(rig.group("ScriptedVO") == doctest::Approx(0.0f));
		rig.update();
		CHECK_FALSE(rig.states.active("Dead"));
		CHECK(rig.mixer.stats().pushed_mixers.load() == 0);
		CHECK(rig.states.stats().unknown_names == 0);
	}

	TEST_CASE("vehicle death or a hit at or below -ManDownStateHealthPoints skips ManDown and enters Dead one update "
			  "after the hit (R22-SS-drivers2 Rule 1 and Checker correction 1)") {
		StatesFixture *f = states_fixture();
		if (f == nullptr) {
			return;
		}
		StateRig rig(*f);
		rig.update();
		rig.update();
		rig.own_in_vehicle = true;
		rig.own_alive = false;
		rig.own_health = 0.0f;
		rig.update();
		CHECK(rig.local.state() == ba::SoldierSoundState::DyingB);
		CHECK_FALSE(rig.states.active("ManDown"));
		CHECK_FALSE(rig.states.active("Dead"));
		CHECK(rig.states.global_cutoff_hz() == doctest::Approx(24000.0f));
		rig.update();
		CHECK(rig.local.state() == ba::SoldierSoundState::Dead);
		CHECK(rig.states.active("Dead"));
		CHECK_FALSE(rig.states.active("ManDown"));
		CHECK(rig.local.stats().man_downs == 0);
		CHECK(rig.local.stats().deaths == 1);
		CHECK(rig.states.cutoff_hz("Dead") == doctest::Approx(24000.0f - (23050.0f / 0.3f) / 30.0f));

		StateRig lethal(*f);
		lethal.update();
		lethal.update();
		lethal.own_alive = false;
		lethal.own_health = -9999.0f;
		lethal.update();
		CHECK(lethal.local.state() == ba::SoldierSoundState::DyingB);
		CHECK_FALSE(lethal.states.active("ManDown"));
		lethal.update();
		CHECK(lethal.local.state() == ba::SoldierSoundState::Dead);
		CHECK_FALSE(lethal.states.active("ManDown"));
		CHECK(lethal.local.stats().man_downs == 0);
		CHECK(lethal.local.stats().deaths == 1);

		StateRig left_seat(*f);
		left_seat.update();
		left_seat.own_in_vehicle = true;
		left_seat.update();
		left_seat.own_in_vehicle = false;
		left_seat.own_alive = false;
		left_seat.own_health = 0.0f;
		left_seat.update();
		CHECK(left_seat.local.state() == ba::SoldierSoundState::DyingB);
		left_seat.update();
		CHECK(left_seat.local.state() == ba::SoldierSoundState::Dead);
		CHECK(left_seat.local.stats().man_downs == 0);
	}

	TEST_CASE("a revive while ManDown enters Revive without a sound, restores Alive only above PostReviveHealth and never "
			  "reaches Dead (R22-SS-drivers2 Rule 1 and Checker correction 3)") {
		StatesFixture *f = states_fixture();
		if (f == nullptr) {
			return;
		}
		StateRig rig(*f);
		rig.update();
		rig.update();
		rig.own_alive = false;
		rig.own_health = 0.0f;
		rig.update();
		rig.update();
		CHECK(rig.local.state() == ba::SoldierSoundState::ManDown);
		for (int u = 0; u < 150; ++u) {
			rig.update();
		}
		CHECK(rig.states.cutoff_hz("ManDown") == doctest::Approx(950.0f));
		rig.own_alive = true;
		rig.own_health = 20.0f;
		rig.update();
		CHECK(rig.local.state() == ba::SoldierSoundState::Revive);
		CHECK_FALSE(rig.local.man_down_on());
		CHECK_FALSE(rig.local.dead_on());
		CHECK(rig.local.stats().revives == 1);
		CHECK(rig.local.stats().deaths == 0);
		CHECK(rig.states.stats().unknown_names == 1);
		CHECK(rig.states.cutoff_hz("ManDown") == doctest::Approx(950.0f + 11525.0f / 30.0f).epsilon(1.0e-3));
		for (int u = 0; u < 60; ++u) {
			rig.update();
		}
		CHECK(rig.states.cutoff_hz("ManDown") == doctest::Approx(24000.0f));
		CHECK(rig.states.stats().bypass_stops == 1);
		CHECK(rig.states.global_cutoff_hz() == doctest::Approx(24000.0f));
		CHECK(rig.local.state() == ba::SoldierSoundState::Revive);
		rig.own_health = 20.5f;
		rig.update();
		CHECK(rig.local.state() == ba::SoldierSoundState::Alive);
		CHECK_FALSE(rig.states.active("Dead"));
		CHECK(rig.local.stats().deaths == 0);

		StateRig again(*f);
		again.update();
		again.update();
		again.own_alive = false;
		again.own_health = 0.0f;
		again.update();
		again.update();
		again.own_alive = true;
		again.own_health = 20.0f;
		again.update();
		CHECK(again.local.state() == ba::SoldierSoundState::Revive);
		again.own_alive = false;
		again.own_health = 0.0f;
		again.update();
		CHECK(again.local.state() == ba::SoldierSoundState::DyingB);
		again.update();
		CHECK(again.local.state() == ba::SoldierSoundState::Dead);
		CHECK(again.states.active("Dead"));
		CHECK(again.local.stats().man_downs == 1);
		CHECK(again.local.stats().deaths == 1);
	}

	TEST_CASE("Suppression state follows the rescaled level around SupressionThreshold 0.1 with no hysteresis, and its "
			  "cleanup disables only for a non-null local player with the owner present (R22-SS-drivers2 Rule 5)") {
		StatesFixture *f = states_fixture();
		if (f == nullptr) {
			return;
		}
		const ca::SoundStateDef *sup = f->states->settings.find("Supression");
		REQUIRE(sup != nullptr);
		CHECK(sup->lp_cutoff_hz == doctest::Approx(24000.0f));
		CHECK(sup->fade_in_s == doctest::Approx(0.0f));
		CHECK(sup->fade_out_s == doctest::Approx(1.0f));
		CHECK_FALSE(sup->fade_sound);
		CHECK(sup->mixer == "sound/supression_soundstate_mixer");
		CHECK(f->states->settings.supression_threshold == doctest::Approx(0.1f));
		StateRig rig(*f);
		ba::LocalSuppressionState suppression;
		const auto feed = [&](float p_level) {
			suppression.step(rig.states, rig.mixer, p_level, f->tuning, rig.listener);
			rig.update();
		};
		feed(0.0999f);
		CHECK_FALSE(suppression.on());
		CHECK_FALSE(rig.states.active("Supression"));
		feed(0.1f);
		CHECK_FALSE(suppression.on());
		feed(0.1001f);
		CHECK(suppression.on());
		CHECK(rig.states.active("Supression"));
		CHECK(rig.states.stats().enables == 1);
		CHECK(rig.mixer.stats().pushed_mixers.load() == 1);
		feed(0.1f);
		CHECK(suppression.on());
		CHECK(suppression.stats().enables == 1);
		CHECK(suppression.stats().disables == 0);
		feed(0.0999f);
		CHECK_FALSE(suppression.on());
		CHECK(suppression.stats().disables == 1);
		CHECK(rig.states.active("Supression"));
		feed(0.0999f);
		CHECK(suppression.stats().disables == 1);
		for (int u = 0; u < 31; ++u) {
			rig.update();
		}
		CHECK_FALSE(rig.states.active("Supression"));
		CHECK(rig.mixer.stats().pushed_mixers.load() == 0);
		feed(0.5f);
		CHECK(suppression.on());
		CHECK_FALSE(suppression.cleanup(rig.states, rig.mixer, ba::SuppressionPlayer::Null, true));
		CHECK(suppression.on());
		CHECK_FALSE(suppression.cleanup(rig.states, rig.mixer, ba::SuppressionPlayer::NonLocal, true));
		CHECK(suppression.on());
		CHECK_FALSE(suppression.cleanup(rig.states, rig.mixer, ba::SuppressionPlayer::Local, false));
		CHECK(suppression.on());
		CHECK(suppression.cleanup(rig.states, rig.mixer, ba::SuppressionPlayer::Local, true));
		CHECK_FALSE(suppression.on());
		CHECK_FALSE(rig.local.man_down_on());
		CHECK(suppression.stats().cleanup_disables == 1);
		CHECK_FALSE(suppression.cleanup(rig.states, rig.mixer, ba::SuppressionPlayer::Local, true));
		CHECK(suppression.stats().cleanup_disables == 1);
		for (int u = 0; u < 31; ++u) {
			rig.update();
		}
		CHECK_FALSE(rig.states.active("Supression"));
		CHECK(rig.mixer.stats().pushed_mixers.load() == 0);
	}

	TEST_CASE("COOP_Menu's read preset is pushed with its gain offsets (Music mute at -1000 dB, VO and bullet groups -24 "
			  "dB) and its 0.27 s cutoff (R22-SS-drivers2 Rule 2d)") {
		StatesFixture *f = states_fixture();
		if (f == nullptr) {
			return;
		}
		const ca::SoundStateDef *coop = f->states->settings.find("COOP_Menu");
		REQUIRE(coop != nullptr);
		CHECK(coop->lp_cutoff_hz == doctest::Approx(600.0f));
		CHECK(coop->fade_in_s == doctest::Approx(0.27f));
		CHECK(coop->fade_out_s == doctest::Approx(1.0f));
		CHECK(coop->fade_sound);
		CHECK(coop->mixer == "sound/mixers/coop_menu_mixer");
		StateRig rig(*f);
		REQUIRE(rig.states.enable(rig.mixer, "COOP_Menu", f->tuning, rig.listener));
		CHECK(rig.states.active("COOP_Menu"));
		for (int u = 0; u < 9; ++u) {
			rig.update();
		}
		CHECK(rig.mixer.stats().pushed_mixers.load() == 1);
		CHECK(rig.states.cutoff_hz("COOP_Menu") == doctest::Approx(600.0f));
		CHECK(rig.states.global_cutoff_hz() == doctest::Approx(600.0f));
		CHECK(rig.group("Music") == doctest::Approx(-1000.0f).epsilon(1.0e-4));
		CHECK(rig.group("VO") == doctest::Approx(-24.0f).epsilon(1.0e-4));
		CHECK(rig.group("Bullet_FlyBys") == doctest::Approx(-24.0f).epsilon(1.0e-4));
		CHECK(rig.group("Bullet_Impacts") == doctest::Approx(-24.0f).epsilon(1.0e-4));
		CHECK(rig.group("Game") == doctest::Approx(0.0f).epsilon(1.0e-4));
		REQUIRE(rig.states.disable(rig.mixer, "COOP_Menu"));
		for (int u = 0; u < 30; ++u) {
			rig.update();
		}
		CHECK(rig.mixer.stats().pushed_mixers.load() == 0);
		CHECK(rig.states.global_cutoff_hz() == doctest::Approx(24000.0f));
		CHECK(rig.group("Music") == doctest::Approx(0.0f).epsilon(1.0e-4));
		CHECK(rig.group("VO") == doctest::Approx(0.0f).epsilon(1.0e-4));
		rig.update();
		CHECK_FALSE(rig.states.active("COOP_Menu"));
	}

	TEST_CASE("deploy-screen listener: PlayerKillerCamera is current until the selected PlayerSpawnCamera ties its "
			  "Priority and wins as the newer activation, and the listener takes the spawn camera's fallback Transform "
			  "(R22-SS-drivers2 Rule 3)") {
		StatesFixture *f = states_fixture();
		if (f == nullptr) {
			return;
		}
		core::level::WorkBudget killer_budget;
		const core::Result<core::gameplay::PlayerCameraDef> killer = core::gameplay::read_player_camera(
				f->db->level->db(), killer_budget, core::gameplay::kPlayerKillerCamera);
		REQUIRE_MESSAGE(killer.ok(), (killer.ok() ? std::string() : killer.error().message));
		core::level::WorkBudget spawn_budget;
		const core::Result<core::gameplay::PlayerCameraDef> spawn = core::gameplay::read_player_camera(
				f->db->level->db(), spawn_budget, core::gameplay::kPlayerSpawnCamera);
		REQUIRE_MESSAGE(spawn.ok(), (spawn.ok() ? std::string() : spawn.error().message));
		CHECK(killer->priority == 1);
		CHECK(spawn->priority == 1);
		core::gameplay::PlayerCameraStack stack;
		stack.activate(core::gameplay::kPlayerKillerCamera, *killer);
		CHECK(stack.current() == stack.find(core::gameplay::kPlayerKillerCamera));
		stack.activate(core::gameplay::kPlayerSpawnCamera, *spawn);
		CHECK(stack.current() == stack.find(core::gameplay::kPlayerSpawnCamera));
		ba::ListenerState listener;
		listener.position = { spawn->fallback.trans.x, spawn->fallback.trans.y, spawn->fallback.trans.z };
		listener.forward = { spawn->fallback.forward.x, spawn->fallback.forward.y, spawn->fallback.forward.z };
		listener.up = { spawn->fallback.up.x, spawn->fallback.up.y, spawn->fallback.up.z };
		CHECK(listener.position.x == doctest::Approx(0.0f));
		CHECK(listener.position.y == doctest::Approx(20.0f));
		CHECK(listener.position.z == doctest::Approx(0.0f));
		CHECK(listener.forward.x == doctest::Approx(-0.9878535f).epsilon(1.0e-5));
		CHECK(listener.forward.y == doctest::Approx(-0.1550919f).epsilon(1.0e-5));
		CHECK(listener.forward.z == doctest::Approx(0.00959412f).epsilon(1.0e-5));
		CHECK(listener.up.y == doctest::Approx(0.986724f).epsilon(1.0e-5));
		stack.deactivate(core::gameplay::kPlayerSpawnCamera);
		CHECK(stack.current() == stack.find(core::gameplay::kPlayerKillerCamera));
	}

	TEST_CASE("Duration states end themselves: ImpairedHearing's 90 Hz held 1.4 s and open at 1.9 s; no Flashbang in "
			  "MP (R13-SS-states Rule 6, R13-SS-drivers Rule 3, R13-SS-vectors V6)") {
		StatesFixture *f = states_fixture();
		if (f == nullptr) {
			return;
		}
		StateRig rig(*f);
		REQUIRE(rig.states.enable(rig.mixer, "ImpairedHearing", f->tuning, rig.listener));
		const ba::InstanceHandle bypass = rig.states.bypass_of("ImpairedHearing");
		CHECK(bypass != ba::kNoInstance);
		rig.update();
		CHECK(rig.states.global_cutoff_hz() == doctest::Approx(90.0f));
		while (rig.updates < 30) {
			rig.update();
		}
		REQUIRE(rig.states.enable(rig.mixer, "ImpairedHearing", f->tuning, rig.listener));
		while (rig.updates < 42) {
			rig.update();
		}
		CHECK(rig.states.global_cutoff_hz() == doctest::Approx(90.0f));
		while (rig.updates < 57) {
			rig.update();
		}
		CHECK(rig.states.global_cutoff_hz() == doctest::Approx(24000.0f).epsilon(2.0e-3));
		rig.update();
		rig.update();
		CHECK_FALSE(rig.states.active("ImpairedHearing"));
		CHECK(rig.states.stats().bypass_starts == 1);
		for (int u = 0; u < 30; ++u) {
			rig.update();
		}
		CHECK(rig.cut(bypass, ba::MixerCutKind::Finish));

		const ca::SoundStateDef *flash = f->states->settings.find("Flashbang");
		REQUIRE(flash != nullptr);
		CHECK(flash->lp_cutoff_hz == doctest::Approx(50.0f));
		CHECK(flash->duration_s == doctest::Approx(5.0f));
		host::UiFlowSessionOptions options;
		options.initialize_screens = false;
		core::Result<std::unique_ptr<host::UiFlowSession>> session =
				host::UiFlowSession::create(*f->db->level, options);
		REQUIRE(session.ok());
		std::vector<std::string> named;
		const host::SoundStateFeed &feed = (*session)->sound_state_feed();
		for (const auto &[node, port] : feed.watch_ports()) {
			(void)port;
			named.emplace_back(feed.state_of(node));
		}
		std::sort(named.begin(), named.end());
		named.erase(std::unique(named.begin(), named.end()), named.end());
		std::string list;
		for (const std::string &n : named) {
			list += (list.empty() ? "" : ", ") + n;
		}
		std::printf("audio.states.spawn_screen: MP_007 ConquestLarge0 client logic SoundStateEntity states: %s\n",
				list.c_str());
		CHECK(std::find(named.begin(), named.end(), "Flashbang") == named.end());
		CHECK(std::find(named.begin(), named.end(), "Menu") != named.end());
		CHECK(std::string(ba::kDeadSoundState) != "Flashbang");
	}
	TEST_CASE("every MP mode's deploy screen enters Menu and its deploy exits it, so the 600 Hz cutoff is lifted "
			  "(R12-VS-drops Rule 3b, R13-SS-drivers Checker Rule 3)") {
		test::Mounted mount;
		if (!test::open_install(mount)) {
			test::skip_install_case("no BF3 install found");
			return;
		}
		const std::array<std::pair<const char *, const char *>, 8> modes{ { { "MP_Subway", "ConquestLarge0" },
				{ "MP_Subway", "ConquestSmall0" }, { "MP_Subway", "RushLarge0" }, { "MP_Subway", "SquadDeathMatch0" },
				{ "MP_Subway", "SquadRush0" }, { "MP_Subway", "TeamDeathMatch0" }, { "MP_Subway", "TeamDeathMatchC0" },
				{ "XP5_001", "CaptureTheFlag0" } } };
		int flows = 0;
		for (const auto &[level, mode] : modes) {
			CAPTURE(std::string(level));
			CAPTURE(std::string(mode));
			core::Result<host::LevelDatabase> db = host::open_level_database(mount.install, level, mode, 0, nullptr);
			REQUIRE_MESSAGE(db.ok(), (db.ok() ? std::string() : db.error().message));
			host::UiFlowSessionOptions options;
			options.initialize_screens = false;
			core::Result<std::unique_ptr<host::UiFlowSession>> session =
					host::UiFlowSession::create(*db->level, options);
			if (!session.ok()) {
				std::printf("audio.states.spawn_screen: %s %s: no client UI flow, the game does not run it (%s)\n",
						level, mode, session.error().message.c_str());
				CHECK(session.error().message.find("no scope ui/flow/logic/uigamelogic") != std::string::npos);
				continue;
			}
			++flows;
			host::UiFlowSession &flow = **session;
			const host::SoundStateFeed &feed = flow.sound_state_feed();
			host::UiGameState game;
			game.joined = true;
			game.phase = net::MatchPhase::InRound;
			uint64_t cursor = feed.end();
			int depth = 0, enters = 0, exits = 0;
			for (int t = 0; t < 360; ++t) {
				if (t == 180) {
					game.own_spawns = 1;
				}
				REQUIRE(flow.update(game).ok());
				for (const host::SoundStateEvent &e : feed.since(cursor)) {
					if (feed.state_of(e.node) != "Menu") {
						continue;
					}
					enters += e.enter ? 1 : 0;
					exits += e.enter ? 0 : 1;
					depth = e.enter ? 1 : 0;
				}
				cursor = feed.end();
				if (t == 179) {
					CHECK(depth == 1);
				}
			}
			std::printf("audio.states.spawn_screen: %s %s: Menu %d Enter, %d Exit, %s after the deploy\n", level, mode,
					enters, exits, depth == 0 ? "off" : "ON");
			CHECK(enters >= 1);
			CHECK(exits >= 1);
			CHECK(depth == 0);
		}
		CHECK(flows >= 4);
	}
	TEST_CASE(
			"the state cutoff low-passes GameMixMain at the master and leaves GameMixAlt, Music and LoadingMusic open "
			"(R13-SS-states Rule 3 and its Checker)") {
		StatesFixture *f = states_fixture();
		if (f == nullptr) {
			return;
		}
		REQUIRE(f->a3.master != nullptr);
		const auto level_db = [&](ca::MasterBus p_bus, float p_cutoff_hz) {
			ba::MasterMixer master;
			master.configure(f->a3.master, ba::kMixRate, 0.70710678f);
			master.set_state_low_pass(p_cutoff_hz);
			std::vector<float> storage(size_t(ca::MasterBus::Unknown) * 2 * ba::kBlockFrames, 0.0f);
			ba::BusBuffers buses;
			for (size_t b = 0; b < size_t(ca::MasterBus::Unknown); ++b) {
				for (size_t c = 0; c < 2; ++c) {
					buses.channels[b][c] = storage.data() + (b * 2 + c) * ba::kBlockFrames;
				}
			}
			buses.frames = ba::kBlockFrames;
			std::array<float, size_t(ca::MasterBus::Unknown)> gains;
			gains.fill(1.0f);
			std::vector<float> out(size_t(ba::kBlockFrames) * 2);
			double energy = 0.0;
			for (uint32_t block = 0; block < 40; ++block) {
				std::fill(storage.begin(), storage.end(), 0.0f);
				for (uint32_t i = 0; i < ba::kBlockFrames; ++i) {
					const double t = double(block * ba::kBlockFrames + i) / double(ba::kMixRate);
					const float v = 0.1f * float(std::sin(2.0 * 3.14159265358979 * 4000.0 * t));
					buses.channels[size_t(p_bus)][0][i] = v;
					buses.channels[size_t(p_bus)][1][i] = v;
				}
				master.process(buses, gains.data(), out.data(), ba::kBlockFrames);
				if (block >= 20) {
					for (const float x : out) {
						energy += double(x) * double(x);
					}
				}
			}
			return 10.0 * std::log10(std::max(energy, 1.0e-30));
		};
		for (const ca::MasterBus bus : { ca::MasterBus::GameMixMain, ca::MasterBus::GameMixAlt, ca::MasterBus::Music,
					 ca::MasterBus::LoadingMusic }) {
			const double open = level_db(bus, 24000.0f), menu = level_db(bus, 600.0f);
			std::printf("audio.states.spawn_screen: a 4 kHz tone on %s through the master: %.1f dB at a 600 Hz state "
						"cutoff against 24000 Hz\n",
					std::string(ca::kMasterBusNames[size_t(bus)]).c_str(), menu - open);
			CAPTURE(std::string(ca::kMasterBusNames[size_t(bus)]));
			if (bus == ca::MasterBus::GameMixMain) {
				CHECK(menu - open < -20.0);
			} else {
				CHECK(std::fabs(menu - open) < 0.1);
			}
		}
	}
	TEST_CASE("the deploy screen's Menu preset reaches the loading music's own mixer: CinematicMusic -6 dB under it "
			  "(R13-SS-loading Rule 3, R13-SS-states Rule 5)") {
		StatesFixture *f = states_fixture();
		if (f == nullptr) {
			return;
		}
		core::Result<std::shared_ptr<const ba::LoadingMusicAssets>> music =
				ba::load_loading_music(*f->mount.install, "MP_007", 0, true);
		REQUIRE_MESSAGE(music.ok(), (music.ok() ? std::string() : music.error().message));
		REQUIRE(*music != nullptr);
		const ba::GameMixerSizes sizes = ba::game_mixer_sizes(f->tuning, 0, 8);
		ba::MixerConfig mc = ba::game_mixer_config(f->tuning, sizes, 256);
		ba::apply_mixer_a3((*music)->a3, mc);
		mc.mix_groups = (*music)->groups;
		ba::MixerCore loading(mc);
		SumCapture sum;
		loading.set_sum_tap(&sum);
		ba::LoadingMusic player;
		REQUIRE(player.start(loading, *music, f->tuning));
		StateRig rig(*f);
		rig.states.set_follower(&loading);
		std::vector<float> buffer(size_t(ba::kMixRate / 30) * 2);
		const auto run = [&](int p_updates) {
			for (int u = 0; u < p_updates; ++u) {
				rig.update();
				loading.mix(buffer.data(), ba::kMixRate / 30);
			}
		};
		float loop_s = 0.0f;
		const std::vector<float> wave = decode_wave(*(*music)->bank, "mp07_music_loading_01", loop_s);
		const auto level_db = [&](double p_from, double p_to) {
			const size_t a = size_t(p_from * ba::kMixRate) * 2, n = size_t((p_to - p_from) * ba::kMixRate) * 2;
			REQUIRE(a + n <= sum.samples.size());
			REQUIRE(a + n <= wave.size());
			const double out = rms(std::span<const float>(sum.samples).subspan(a, n));
			const double in = rms(std::span<const float>(wave).subspan(a, n));
			return 20.0 * std::log10(std::max(out, 1.0e-12) / std::max(in, 1.0e-12));
		};
		run(60);
		const double before = level_db(1.0, 2.0);
		REQUIRE(rig.states.enable(rig.mixer, "Menu", f->tuning, rig.listener));
		run(30);
		const std::optional<uint16_t> cinematic = f->states->groups->index_named("CinematicMusic");
		REQUIRE(cinematic.has_value());
		const double under = level_db(2.3, 3.0);
		std::printf("audio.states.spawn_screen: MP_007's loading music %.2f dB before Menu, %.2f dB under it; "
					"CinematicMusic %.1f dB on the loading mixer\n",
				before, under, double(loading.mix_group_gain_db(*cinematic)));
		// SOURCE: notes R13-SS-vectors V1 (under the Menu state CinematicMusic is -6 dB after 0.1 s, so the loading
		// music reads -13 dB + 20 log10(amplitude)).
		CHECK(loading.mix_group_gain_db(*cinematic) == doctest::Approx(-6.0f));
		CHECK(before == doctest::Approx(-7.0).epsilon(0.02));
		CHECK(under - before == doctest::Approx(-6.0).epsilon(0.05));
		rig.states.set_follower(nullptr);
	}
}
