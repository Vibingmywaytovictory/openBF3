#pragma once

#include "bf3/audio/audio_config.h"
#include "bf3/audio/footstep_driver.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/wave_bank.h"

#include <cstdint>
#include <memory>
#include <type_traits>

namespace bf3::audio {

// SOURCE: notes R5-AU2 D6 and its checker (the BreathControl patch's two samplers: 2194807823 starts breathe_in,
// 3709192166 starts breathe_out, each releasing the other).
inline constexpr uint32_t kBreatheInEvent = 2194807823u;
inline constexpr uint32_t kBreatheOutEvent = 3709192166u;

struct BreathFoleyStats {
	uint64_t starts = 0;
	uint64_t ins = 0;
	uint64_t outs = 0;
	uint64_t stops = 0;
	uint64_t ended = 0;
	uint64_t push_failures = 0;
	uint64_t create_failures = 0;
};
static_assert(std::is_trivially_copyable_v<BreathFoleyStats>);

struct BreathEdges {
	bool hold_started = false;
	bool hold_stopped = false;
};

class BreathFoley {
public:
	BreathFoley(std::shared_ptr<const core::audio::SoundProgram> p_program,
			std::shared_ptr<const core::audio::WaveBank> p_bank, const AudioTuning &p_tuning);

	void step(MixerCore &r_mixer, const FootstepSoldier *p_own, const ListenerState &p_listener,
			const BreathEdges &p_edges);
	void on_cut(const MixerCutEvent &p_event);
	void stop(MixerCore &r_mixer);
	InstanceHandle handle() const { return handle_; }
	const BreathFoleyStats &stats() const { return stats_; }

private:
	bool start(MixerCore &r_mixer, const FootstepSoldier &p_own, const ListenerState &p_listener);
	bool post(MixerCore &r_mixer, uint32_t p_hash);

	std::shared_ptr<const core::audio::SoundProgram> program_;
	std::shared_ptr<const core::audio::WaveBank> bank_;
	AudioTuning tuning_;
	BreathFoleyStats stats_;
	InstanceHandle handle_ = kNoInstance;
	uint16_t key_ = 0;
};

}
