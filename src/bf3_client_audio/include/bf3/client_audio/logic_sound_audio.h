#pragma once

#include "bf3/audio/audio_config.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/sound_wave.h"
#include "bf3/core/audio/wave_bank.h"
#include "bf3/core/level/level.h"
#include "bf3/host/sound_entity_logic.h"
#include "bf3/host/voice_over_logic.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace bf3::audio {

struct LogicSoundStats {
	uint64_t entity_backends_created = 0;
	uint64_t entity_backend_failures = 0;
	uint64_t entity_events_posted = 0;
	uint64_t vo_lines_started = 0;
	uint64_t vo_lines_finished = 0;
	uint64_t vo_bank_builds = 0;
	uint64_t compiled_patches = 0;
	uint64_t compile_failures = 0;
	uint64_t waves = 0;
};

class LogicSoundAudio final : public host::SoundEntityAudioSystem, public host::VoiceOverPlayback {
public:
	LogicSoundAudio();
	~LogicSoundAudio() override;
	LogicSoundAudio(const LogicSoundAudio &) = delete;
	LogicSoundAudio &operator=(const LogicSoundAudio &) = delete;

	void prepare(const core::Install &p_install, const core::level::LoadedLevel &p_level, MixerCore &r_mixer, const AudioTuning &p_tuning,
			unsigned p_threads, std::vector<std::string> &r_report);
	void shutdown();
	void set_listener(const ListenerState &p_listener) { listener_ = p_listener; }
	void on_cut(const MixerCutEvent &p_event);

	bool available() const override;
	host::SoundEntityBackendResult make_backend(const core::audio::SoundEntityAsset &p_asset, const host::SoundEntityUpdate &p_initial) override;
	uint64_t start(const host::VoPlaybackRequest &p_request) override;
	host::VoPlaybackState poll(uint64_t p_handle) override;
	void release(uint64_t p_handle) override;

	const LogicSoundStats &stats() const { return stats_; }
	const std::vector<std::string> &errors() const { return errors_; }
	bool vo_bank_ready() const { return vo_bank_ != nullptr; }
	uint64_t mixer_handle(uint64_t p_playback_id) const;
	bool cut_seen(uint64_t p_playback_id) const;

private:
	struct EntityBackend;
	struct VoLine {
		uint64_t id = 0;
		InstanceHandle mixer = kNoInstance;
		bool alive = false;
		bool cut = false;
		std::shared_ptr<const core::audio::SoundWaveInfo> wave;
	};
	void ensure_vo_bank();
	void mark_cut(InstanceHandle p_handle);

	const core::Install *install_ = nullptr;
	const core::level::LoadedLevel *level_ = nullptr;
	MixerCore *mixer_ = nullptr;
	AudioTuning tuning_;
	ListenerState listener_;
	unsigned threads_ = 0;
	std::shared_ptr<const core::audio::WaveBank> entity_bank_;
	std::shared_ptr<const core::audio::WaveBank> vo_bank_;
	std::map<std::string, std::shared_ptr<const core::audio::SoundProgram>, std::less<>> entity_programs_;
	std::unordered_map<InstanceHandle, EntityBackend *> backends_;
	std::unordered_map<InstanceHandle, uint64_t> line_of_mixer_;
	std::unordered_map<uint64_t, VoLine> lines_;
	uint64_t next_line_ = 0;
	LogicSoundStats stats_;
	std::vector<std::string> errors_;
};

}
