#include "bf3/client_audio/local_sound_states.h"

namespace bf3::audio {

// SOURCE: notes R13-SS-drivers Rule 1 and its Checker (Dead is enabled on the local soldier's entry into the dead
// state and disabled once the local player owns another soldier; only the local player's soldier counts).
// STAND-IN: ManDown is not driven; a kill goes straight to Dead. Settle: notes R13-SS-drivers Not found (whether an MP
// kill passes through the man-down state).
void LocalSoundStates::step(SoundStateAudio &r_states, MixerCore &r_mixer, bool p_own_alive,
		const AudioTuning &p_tuning, const ListenerState &p_listener) {
	if (alive_ && !p_own_alive && !dead_on_) {
		dead_on_ = r_states.enable(r_mixer, kDeadSoundState, p_tuning, p_listener);
		++stats_.deaths;
	} else if (!alive_ && p_own_alive && dead_on_) {
		(void)r_states.disable(r_mixer, kDeadSoundState);
		dead_on_ = false;
		++stats_.respawns;
	}
	alive_ = p_own_alive;
}

}
