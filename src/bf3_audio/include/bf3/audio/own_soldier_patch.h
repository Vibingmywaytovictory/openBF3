#pragma once

#include "bf3/audio/audio_config.h"
#include "bf3/audio/footstep_driver.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/patch_instance.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/wave_bank.h"

#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>

namespace bf3::audio {

bool ends_instance(MixerCutKind p_kind);

uint32_t vault_event_hash();

struct OwnPatchCounters {
	uint64_t starts = 0;
	uint64_t stops = 0;
	uint64_t ended = 0;
	uint64_t push_failures = 0;
	uint64_t create_failures = 0;
};
static_assert(std::is_trivially_copyable_v<OwnPatchCounters>);

struct PatchParameter {
	uint32_t port = 0;
	float value = 0.0f;
};

class OwnSoldierPatch {
public:
	OwnSoldierPatch(std::shared_ptr<const core::audio::SoundProgram> p_program,
			std::shared_ptr<const core::audio::WaveBank> p_bank, const AudioTuning &p_tuning);

	bool playable() const { return program_ != nullptr; }
	bool orphaned(const FootstepSoldier *p_alive_own) const;
	bool start(MixerCore &r_mixer, const FootstepSoldier &p_own, const ListenerState &p_listener,
			std::span<const PatchParameter> p_parameters, SamplerTrace *r_trace = nullptr);
	bool push(MixerCore &r_mixer, MixerCommandType p_type, uint32_t p_hash, float p_value);
	void place(MixerCore &r_mixer, const Vec3 &p_position);
	void on_cut(const MixerCutEvent &p_event);
	void stop(MixerCore &r_mixer);
	InstanceHandle handle() const { return handle_; }
	const OwnPatchCounters &counters() const { return counters_; }

private:
	std::shared_ptr<const core::audio::SoundProgram> program_;
	std::shared_ptr<const core::audio::WaveBank> bank_;
	AudioTuning tuning_;
	OwnPatchCounters counters_;
	InstanceHandle handle_ = kNoInstance;
	uint16_t key_ = 0;
};

}
