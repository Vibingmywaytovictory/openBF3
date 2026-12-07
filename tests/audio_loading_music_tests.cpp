#include "test_support.h"

#include "bf3/audio/audio_config.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/weapon_audio.h"
#include "bf3/client_audio/loading_music.h"
#include "bf3/core/audio/sound_stream.h"
#include "bf3/core/level/level.h"
#include "bf3/core/util/text.h"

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
#include <string_view>
#include <vector>

using namespace bf3;
namespace ba = bf3::audio;
namespace ca = bf3::core::audio;

namespace {

struct LevelMusic {
	std::string_view level;
	std::string_view config;
	float wave_seconds;
	float amplitude;
};

// SOURCE: notes R13-SS-loading Rule 5 (the per-level list: LoadingMusicPath config under sound/levels/, wave length,
// Amplitude 1.0 except XP4_Parl's 1.2).
constexpr LevelMusic kLevelMusic[] = {
	{ "MP_001", "mp01/music/mp01_music_loading_01_patchconfig", 65.123f, 1.0f },
	{ "MP_003", "mp03/music/mp03_music_loading_01_patchconfig", 57.136f, 1.0f },
	{ "MP_007", "mp07/music/mp07_music_loading_01_patchconfig", 49.554f, 1.0f },
	{ "MP_011", "mp11/music/mp11_music_loading_01_patchconfig", 51.200f, 1.0f },
	{ "MP_012", "mp12/music/mp12_music_loading_01_patchconfig", 64.487f, 1.0f },
	{ "MP_013", "mp13/music/mp13_music_loading_01_patchconfig", 66.264f, 1.0f },
	{ "MP_017", "mp15/music/mp15_music_loading_01_patchconfig", 41.414f, 1.0f },
	{ "MP_018", "mp18/music/mp018_music_loading_01_patchconfig", 34.667f, 1.0f },
	{ "MP_Subway", "mp15/music/mp15_music_loading_01_patchconfig", 41.414f, 1.0f },
	{ "XP1_001", "mp03/music/mp03_music_loading_01_patchconfig", 57.136f, 1.0f },
	{ "XP1_002", "mp18/music/mp018_music_loading_01_patchconfig", 34.667f, 1.0f },
	{ "XP1_003", "mp01/music/mp01_music_loading_01_patchconfig", 65.123f, 1.0f },
	{ "XP1_004", "mp07/music/mp07_music_loading_01_patchconfig", 49.554f, 1.0f },
	{ "XP2_Factory", "xp2_factory/music/xp2_factory_music_loading_01", 27.680f, 1.0f },
	{ "XP2_Office", "xp2_office/music/xp2_office_music_loading_01", 39.713f, 1.0f },
	{ "XP2_Palace", "xp2_palace/music/xp2_palace_music_loading_01", 43.100f, 1.0f },
	{ "XP2_Skybar", "xp2_skybar/music/xp2_skybar_music_loading_01_patchconfig", 32.036f, 1.0f },
	{ "XP3_Alborz", "xp3_alborz/music/xp3_alborz_music_loading_01_patchconfig", 51.901f, 1.0f },
	{ "XP3_Desert", "xp3_bandardesert/music/xp3_bandar_music_loading_01_patchconfig", 71.163f, 1.0f },
	{ "XP3_Shield", "xp3_shield/music/xp3_shield_music_loading_01_patchconfig", 58.667f, 1.0f },
	{ "XP3_Valley", "xp3_valley/music/xp3_valley_music_loading_01_patchconfig", 32.000f, 1.0f },
	{ "XP4_FD", "xp4_fd/music/xp4_fd_music_loading_01_patchconfig", 36.021f, 1.0f },
	{ "XP4_Parl", "xp4_parl/music/xp4_parl_music_loading_01_patchconfig", 49.256f, 1.2f },
	{ "XP4_Quake", "xp4_earthquake/music/xp4_earthquake_music_loading_01_patchconfig", 33.085f, 1.0f },
	{ "XP4_Rubble", "xp4_rubble/music/xp4_rubble_music_loading_01_patchconfig", 24.613f, 1.0f },
	{ "XP5_001", "xp5_riverside/music/xp5_riverside_music_loading_patchconfig", 40.823f, 1.0f },
	{ "XP5_002", "xp5_nebandan/music/xp5_nebandan_music_loading_patchconfig", 36.560f, 1.0f },
	{ "XP5_003", "xp5_kiasarrail/music/xp5_03_kiasarrail_music_loading_patchconfig", 56.920f, 1.0f },
	{ "XP5_004", "xp5_sabalan/music/xp5_04_sabalan_music_loading_patchconfig", 51.179f, 1.0f },
};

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

ba::AudioTuning tuning() {
	std::ifstream cfg(OPENBF3_AUDIO_TUNING_CFG, std::ios::binary);
	REQUIRE(cfg.good());
	std::stringstream text;
	text << cfg.rdbuf();
	core::Result<ba::AudioTuning> t = ba::parse_audio_tuning(text.str());
	REQUIRE(t.ok());
	return *t;
}

std::vector<float> decode_loop(const ca::WaveBank &p_bank) {
	REQUIRE(p_bank.waves().size() == 1);
	const ca::SoundWaveInfo &info = p_bank.waves().front();
	REQUIRE_FALSE(info.variations.empty());
	const ca::WaveVariation &var = info.variations.front();
	REQUIRE(var.segments.size() == 1);
	ca::StreamDecoder dec;
	REQUIRE(dec.open(p_bank.chunk(0, var.chunk_index), var.segments.front().samples_offset).ok());
	REQUIRE(dec.header().channels == 2);
	std::vector<float> out(size_t(dec.header().total_frames) * 2);
	core::Result<uint32_t> n = dec.read(out.data(), dec.header().total_frames);
	REQUIRE(n.ok());
	out.resize(size_t(*n) * 2);
	return out;
}

}

TEST_SUITE("audio-loading-music") {
	TEST_CASE("every shipped MP level's loading music from its own data (R13-SS-loading Rules 1, 4 and 5)") {
		test::Mounted mount;
		if (!test::open_install(mount)) {
			test::skip_install_case("no BF3 install found");
			return;
		}
		size_t levels = 0;
		for (const LevelMusic &want : kLevelMusic) {
			CAPTURE(want.level);
			core::Result<std::shared_ptr<const ba::LoadingMusicAssets>> music =
					ba::load_loading_music(*mount.install, want.level, 0, false);
			REQUIRE_MESSAGE(music.ok(), (music.ok() ? std::string() : music.error().message));
			REQUIRE(*music != nullptr);
			const ba::LoadingMusicChoice &c = (*music)->choice;
			std::printf("audio.loading_music: %-11s %s, %s %.3f s, amplitude %.2f, %.1f dB %s on %s, mix group %u%s\n",
					std::string(want.level).c_str(), c.config.c_str(), c.wave.c_str(), double(c.wave_seconds),
					double(c.amplitude), double(c.output_gain_db), c.output_hdr ? "HDR" : "non-HDR",
					std::string(ca::kMasterBusNames[size_t(c.bus)]).c_str(), unsigned(c.mix_group),
					c.looping ? ", looped" : "");
			CHECK(c.config == "sound/levels/" + std::string(want.config));
			CHECK(c.wave_seconds == doctest::Approx(want.wave_seconds).epsilon(2.0e-5));
			CHECK(c.amplitude == doctest::Approx(want.amplitude));
			// SOURCE: notes R13-SS-loading Data fields and Rule 4 (sound/music/loading_music_player: looped, one
			// DirectOutput, Gain -7, EnableHdr false, MainSend LoadingMusic, MixGroup CinematicMusic 73).
			CHECK(c.patch == "sound/music/loading_music_player");
			CHECK(c.looping);
			CHECK(c.output_gain_db == doctest::Approx(-7.0f));
			CHECK_FALSE(c.output_hdr);
			CHECK(c.bus == ca::MasterBus::LoadingMusic);
			CHECK(c.mix_group == 73);
			++levels;
		}
		std::vector<std::string_view> shipped = core::level::shipped_level_ids();
		CHECK(levels == shipped.size());
		for (const std::string_view id : shipped) {
			CHECK(std::any_of(std::begin(kLevelMusic), std::end(kLevelMusic),
					[&](const LevelMusic &m) { return m.level == id; }));
		}
		const core::SnapshotDiff diff = core::diff_snapshots(mount.before, mount.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}

	TEST_CASE("Caspian Border's and Metro's loading music plays through the client mixer: 0.5 s attack, -7 dB sustain, "
			  "a 6 s fade after the stop (R13-SS-vectors V1 and V2)") {
		test::Mounted mount;
		if (!test::open_install(mount)) {
			test::skip_install_case("no BF3 install found");
			return;
		}
		const ba::AudioTuning t = tuning();
		for (const std::string_view level : { std::string_view("MP_007"), std::string_view("MP_Subway") }) {
			CAPTURE(level);
			core::Result<std::shared_ptr<const ba::LoadingMusicAssets>> music =
					ba::load_loading_music(*mount.install, level, 0, true);
			REQUIRE_MESSAGE(music.ok(), (music.ok() ? std::string() : music.error().message));
			REQUIRE(*music != nullptr);
			REQUIRE((*music)->bank != nullptr);
			const ba::GameMixerSizes sizes = ba::game_mixer_sizes(t, 0, 8);
			ba::MixerConfig mc = ba::game_mixer_config(t, sizes, 256);
			ba::apply_mixer_a3((*music)->a3, mc);
			mc.mix_groups = (*music)->groups;
			ba::MixerCore mixer(mc);
			mixer.record_cuts(true);
			SumCapture sum;
			mixer.set_sum_tap(&sum);
			ba::LoadingMusic player;
			REQUIRE(player.start(mixer, *music, t));
			constexpr uint32_t kUpdate = ba::kMixRate / 30;
			std::vector<float> buffer(size_t(kUpdate) * 2);
			double start_s = -1.0, finish_s = -1.0;
			const auto run = [&](double p_seconds) {
				for (int u = 0; u < int(p_seconds * 30.0); ++u) {
					mixer.mix(buffer.data(), kUpdate);
					std::array<ba::MixerCutEvent, 64> batch;
					for (size_t n = mixer.poll_cuts(batch); n > 0; n = mixer.poll_cuts(batch)) {
						for (size_t i = 0; i < n; ++i) {
							const double at = double(batch[i].frame) / double(ba::kMixRate);
							if (batch[i].handle == player.handle() && batch[i].kind == ba::MixerCutKind::Start) {
								start_s = at;
							}
							if (batch[i].handle == player.handle() && batch[i].kind == ba::MixerCutKind::Finish) {
								finish_s = at;
							}
							player.on_cut(batch[i]);
						}
					}
				}
			};
			run(4.0);
			const double stop_s = double(sum.samples.size() / 2) / double(ba::kMixRate);
			REQUIRE(player.stop(mixer));
			run(7.0);
			const std::vector<float> wave = decode_loop(*(*music)->bank);
			REQUIRE(start_s >= 0.0);
			const auto ratio_db = [&](double p_from, double p_to) {
				const size_t a = size_t(p_from * ba::kMixRate) * 2, b = size_t(p_to * ba::kMixRate) * 2;
				const size_t w = size_t((p_from - start_s) * ba::kMixRate) * 2;
				REQUIRE(b <= sum.samples.size());
				REQUIRE(w + (b - a) <= wave.size());
				const double out = rms(std::span<const float>(sum.samples).subspan(a, b - a));
				const double in = rms(std::span<const float>(wave).subspan(w, b - a));
				return 20.0 * std::log10(std::max(out, 1.0e-12) / std::max(in, 1.0e-12));
			};
			const double sustain = ratio_db(start_s + 1.0, start_s + 3.5);
			const double attack = ratio_db(start_s + 0.05, start_s + 0.2);
			const double faded = ratio_db(stop_s + 2.9, stop_s + 3.1);
			std::printf("audio.loading_music: %s: started at %.3f s, sustain %.2f dB, attack window %.2f dB, 3 s after "
						"the stop %.2f dB, finished %.3f s after the stop\n",
					std::string(level).c_str(), start_s, sustain, attack, faded, finish_s - stop_s);
			// SOURCE: notes R13-SS-vectors V1 and V2 (output -7 dB + 20 log10(amplitude); attack linear 0 -> 1 over
			// 0.5 s; after Stop 1 -> 0 linearly over 6 s, 0.5 at 3 s; silent and stopped at 6 s).
			const double want = -7.0 + 20.0 * std::log10(double((*music)->choice.amplitude));
			CHECK(std::fabs(sustain - want) <= 0.5);
			CHECK(attack < want - 6.0);
			CHECK(std::fabs(faded - (want - 6.02)) <= 1.0);
			CHECK(finish_s - stop_s >= 5.9);
			CHECK(finish_s - stop_s <= 6.3);
			CHECK_FALSE(player.playing());
		}
		const core::SnapshotDiff diff = core::diff_snapshots(mount.before, mount.reader.snapshot());
		CHECK_MESSAGE(diff.clean(), diff.summary());
	}
}
