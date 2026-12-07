#pragma once

#include "bf3/audio/audio_config.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/voice_cull.h"
#include "bf3/core/audio/mix_groups.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/wave_bank.h"
#include "bf3/core/install.h"
#include "bf3/core/result.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace bf3::audio {

// SOURCE: notes R13-SS-loading Rule 1 (the bundle "<level>_loading_music" holds the level's loading music).
inline constexpr std::string_view kLoadingMusicBundleSuffix = "_loading_music";
// SOURCE: notes R13-SS-loading Data fields ("Wave" asset entry 2089277184, "Amplitude" parameter 698564572).
inline constexpr uint32_t kHashLoadingWave = 2089277184u;
inline constexpr uint32_t kHashLoadingAmplitude = 698564572u;

struct LoadingMusicChoice {
	std::string level;
	std::string config;
	std::string patch;
	std::string wave;
	float wave_seconds = 0.0f;
	float amplitude = 1.0f;
	float output_gain_db = 0.0f;
	bool output_hdr = false;
	core::audio::MasterBus bus = core::audio::MasterBus::Unknown;
	uint16_t mix_group = core::audio::kNoMixGroup;
	bool looping = false;
};

struct LoadingMusicAssets {
	LoadingMusicChoice choice;
	std::shared_ptr<const core::audio::SoundProgram> program;
	std::shared_ptr<const core::audio::WaveBank> bank;
	std::shared_ptr<const core::audio::MixGroupSystem> groups;
	MixerA3Assets a3;
};

core::Result<std::shared_ptr<const LoadingMusicAssets>> load_loading_music(
		const core::Install &p_install, std::string_view p_level_id, unsigned p_threads, bool p_load_waves = true);

struct LoadingMusicStats {
	uint64_t starts = 0;
	uint64_t stops = 0;
	uint64_t finishes = 0;
	uint64_t push_failures = 0;
	uint64_t create_failures = 0;
};

class LoadingMusic {
public:
	bool start(MixerCore &r_mixer, std::shared_ptr<const LoadingMusicAssets> p_assets, const AudioTuning &p_tuning);
	bool stop(MixerCore &r_mixer);
	void on_cut(const MixerCutEvent &p_event);

	bool playing() const { return handle_ != kNoInstance; }
	bool stopping() const { return stopped_ && handle_ != kNoInstance; }
	InstanceHandle handle() const { return handle_; }
	const LoadingMusicStats &stats() const { return stats_; }

private:
	std::shared_ptr<const LoadingMusicAssets> assets_;
	InstanceHandle handle_ = kNoInstance;
	bool stopped_ = false;
	LoadingMusicStats stats_;
};

}
