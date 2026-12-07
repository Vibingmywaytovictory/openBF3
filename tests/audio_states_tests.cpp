#include "test_support.h"

#include "bf3/audio/audio_config.h"
#include "bf3/audio/audio_load.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/voice_cull.h"
#include "bf3/audio/weapon_audio.h"
#include "bf3/client_audio/game_audio_frame.h"
#include "bf3/client_audio/sound_fate_ledger.h"
#include "bf3/client_audio/sound_state_audio.h"
#include "bf3/core/audio/sound_states.h"
#include "bf3/core/audio/sound_stream.h"
#include "bf3/core/audio/wave_bank.h"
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
					states.disable(name);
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
}
