#pragma once

#include "bf3/client_audio/sound_state_audio.h"

#include <cstdint>
#include <string_view>

namespace bf3::audio {

// SOURCE: notes R13-SS-drivers Rule 1 (the local soldier's dead state enables "Dead"; the local player owning a new
// soldier disables it).
inline constexpr std::string_view kDeadSoundState = "Dead";

struct LocalSoundStateStats {
	uint64_t deaths = 0;
	uint64_t respawns = 0;
};

class LocalSoundStates {
public:
	void step(SoundStateAudio &r_states, MixerCore &r_mixer, bool p_own_alive, const AudioTuning &p_tuning,
			const ListenerState &p_listener);
	void reset() { *this = LocalSoundStates{}; }
	bool dead_on() const { return dead_on_; }
	const LocalSoundStateStats &stats() const { return stats_; }

private:
	bool alive_ = false;
	bool dead_on_ = false;
	LocalSoundStateStats stats_;
};

}
