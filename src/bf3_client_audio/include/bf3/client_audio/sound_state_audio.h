#pragma once

#include "bf3/audio/audio_config.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/patch_instance.h"
#include "bf3/core/audio/mix_groups.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/sound_states.h"
#include "bf3/core/audio/wave_bank.h"
#include "bf3/core/install.h"
#include "bf3/core/result.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace bf3::core::level {
class LoadedLevel;
}

namespace bf3::audio {

// SOURCE: notes R13-SS-states Constants (24000 Hz, the open cutoff, its upper clamp and start value; the initial
// minimum 25000; the 1e-6 s fade floor; the -60 dB FadeSound floor; dt 0 read as 1/30 s).
inline constexpr float kSoundStateOpenHz = 24000.0f;
inline constexpr float kSoundStateMinStart = 25000.0f;
inline constexpr float kSoundStateFadeFloor = 1.0e-6f;
inline constexpr float kSoundStateFadeSoundDb = -60.0f;
inline constexpr float kSoundStateDefaultDt = 1.0f / 30.0f;

struct SoundStateAudioAssets {
	core::audio::SoundStateSettings settings;
	std::vector<std::shared_ptr<const core::audio::SoundProgram>> bypass;
	std::vector<std::shared_ptr<const core::audio::MixPreset>> mixers;
	std::shared_ptr<const core::audio::MixGroupSystem> groups;
	std::shared_ptr<const core::audio::WaveBank> bank;
	size_t failures = 0;
	std::vector<std::string> errors;
};

core::Result<std::shared_ptr<const SoundStateAudioAssets>> load_sound_state_audio(
		const core::Install &p_install, const core::level::LoadedLevel &p_level, unsigned p_threads);

struct SoundStateAudioStats {
	uint64_t enables = 0;
	uint64_t disables = 0;
	uint64_t unknown_names = 0;
	uint64_t bypass_starts = 0;
	uint64_t bypass_stops = 0;
	uint64_t finishes = 0;
	uint64_t mixer_pushes = 0;
	uint64_t mixer_pops = 0;
	uint64_t unsupported_mixers = 0;
	uint64_t cutoff_posts = 0;
	uint64_t push_failures = 0;
	uint64_t create_failures = 0;
};

class SoundStateAudio {
public:
	void set_assets(std::shared_ptr<const SoundStateAudioAssets> p_assets);
	void set_follower(MixerCore *p_follower);
	bool enable(
			MixerCore &r_mixer, std::string_view p_name, const AudioTuning &p_tuning, const ListenerState &p_listener);
	bool disable(MixerCore &r_mixer, std::string_view p_name);
	void step(MixerCore &r_mixer, float p_dt);
	void on_cut(const MixerCutEvent &p_event);
	void stop_all(MixerCore &r_mixer);

	bool active(std::string_view p_name) const;
	float cutoff_hz(std::string_view p_name) const;
	float weight(std::string_view p_name) const;
	float global_cutoff_hz() const { return global_cutoff_hz_; }
	InstanceHandle bypass_of(std::string_view p_name) const;
	const SoundStateAudioStats &stats() const { return stats_; }
	const SoundStateAudioAssets *assets() const { return assets_.get(); }

private:
	struct State {
		bool active = false;
		bool disabling = false;
		bool mixer_held = false;
		float cutoff_hz = kSoundStateOpenHz;
		float rate_hz_per_s = 0.0f;
		float timer_s = 0.0f;
		float weight = 0.0f;
		float bypass_gain_db = 1.0f;
		InstanceHandle bypass = kNoInstance;
	};
	int find(std::string_view p_name) const;
	bool start_bypass(MixerCore &r_mixer, size_t p_state, const AudioTuning &p_tuning, const ListenerState &p_listener);
	void stop_bypass(MixerCore &r_mixer, State &r_state);
	void push_mixer(MixerCore &r_mixer, size_t p_state);
	void pop_mixer(MixerCore &r_mixer, size_t p_state);

	std::shared_ptr<const SoundStateAudioAssets> assets_;
	std::vector<State> states_;
	MixerCore *follower_ = nullptr;
	float global_cutoff_hz_ = kSoundStateOpenHz;
	float posted_cutoff_hz_ = 0.0f;
	SoundStateAudioStats stats_;
	uint64_t seeds_ = 0;
};

}
