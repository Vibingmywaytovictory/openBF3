#include "bf3/client_audio/local_sound_states.h"

#include "bf3/core/gameplay/soldier_def.h"

#include <algorithm>
#include <cmath>

namespace bf3::audio {

namespace {

constexpr float kHealthEps = 1.0e-6f;

bool next_state(SoldierSoundState p_state, uint8_t p_action, SoldierSoundState &r_next) {
	switch (p_action) {
		case 0:
			if (p_state == SoldierSoundState::LowHealth) {
				r_next = SoldierSoundState::Alive;
				return true;
			}
			break;
		case 1:
			if (p_state == SoldierSoundState::Alive) {
				r_next = SoldierSoundState::LowHealth;
				return true;
			}
			break;
		case 3:
			if (p_state == SoldierSoundState::Alive || p_state == SoldierSoundState::LowHealth) {
				r_next = SoldierSoundState::DyingA;
				return true;
			}
			break;
		case 4:
			if (p_state == SoldierSoundState::Alive || p_state == SoldierSoundState::LowHealth ||
					p_state == SoldierSoundState::Revive) {
				r_next = SoldierSoundState::DyingB;
				return true;
			}
			break;
		case 5:
			if (p_state == SoldierSoundState::ManDown || p_state == SoldierSoundState::Killed) {
				r_next = SoldierSoundState::Dead;
				return true;
			}
			break;
		case 6:
			if (p_state == SoldierSoundState::DyingA) {
				r_next = SoldierSoundState::ManDown;
				return true;
			}
			if (p_state == SoldierSoundState::DyingB) {
				r_next = SoldierSoundState::Killed;
				return true;
			}
			break;
		case 7:
			if (p_state == SoldierSoundState::ManDown) {
				r_next = SoldierSoundState::Revive;
				return true;
			}
			break;
		case 8:
			if (p_state == SoldierSoundState::Revive) {
				r_next = SoldierSoundState::Alive;
				return true;
			}
			break;
		case 9:
			if (p_state == SoldierSoundState::Revive) {
				r_next = SoldierSoundState::DyingB;
				return true;
			}
			break;
		default:
			break;
	}
	return false;
}

}

void LocalSoundStates::configure(const core::gameplay::SoldierDef &p_soldier) {
	low_health_threshold_ = p_soldier.low_health_threshold;
	man_down_time_s_ = p_soldier.man_down_time;
	man_down_health_points_ = p_soldier.man_down_health_points;
	post_revive_health_ = p_soldier.post_revive_health;
	interactive_man_down_ = p_soldier.interactive_man_down;
	reset();
}

void LocalSoundStates::reset() {
	const float low = low_health_threshold_;
	const float time = man_down_time_s_;
	const float points = man_down_health_points_;
	const float post = post_revive_health_;
	const bool interactive = interactive_man_down_;
	*this = LocalSoundStates{};
	low_health_threshold_ = low;
	man_down_time_s_ = time;
	man_down_health_points_ = points;
	post_revive_health_ = post;
	interactive_man_down_ = interactive;
}

void LocalSoundStates::exit_state(SoundStateAudio &r_states, MixerCore &r_mixer) {
	if (state_ == SoldierSoundState::ManDown) {
		(void)r_states.disable(r_mixer, kManDownSoundState);
	} else if (state_ == SoldierSoundState::Dead) {
		(void)r_states.disable(r_mixer, kDeadSoundState);
	}
}

void LocalSoundStates::enter_state(SoundStateAudio &r_states, MixerCore &r_mixer, const AudioTuning &p_tuning,
		const ListenerState &p_listener) {
	switch (state_) {
		case SoldierSoundState::DyingA:
		case SoldierSoundState::DyingB:
			++stats_.dying;
			break;
		case SoldierSoundState::ManDown:
			man_down_elapsed_s_ = 0.0;
			(void)r_states.enable(r_mixer, kManDownSoundState, p_tuning, p_listener);
			++stats_.man_downs;
			break;
		case SoldierSoundState::Revive:
			// SOURCE: notes R22-SS-drivers2 Rule 1 (Revive's enter enables "Revive", which has no SoundState in MP data).
			(void)r_states.enable(r_mixer, kReviveSoundState, p_tuning, p_listener);
			++stats_.revives;
			break;
		case SoldierSoundState::Dead:
			(void)r_states.enable(r_mixer, kDeadSoundState, p_tuning, p_listener);
			++stats_.deaths;
			break;
		default:
			break;
	}
}

void LocalSoundStates::apply(SoundStateAudio &r_states, MixerCore &r_mixer, Action p_action,
		const AudioTuning &p_tuning, const ListenerState &p_listener) {
	SoldierSoundState next = state_;
	if (!next_state(state_, uint8_t(p_action), next)) {
		return;
	}
	exit_state(r_states, r_mixer);
	state_ = next;
	enter_state(r_states, r_mixer, p_tuning, p_listener);
	if (state_ == SoldierSoundState::Killed) {
		// SOURCE: notes R22-SS-drivers2 Rule 1 and Checker (Killed's enter requests action 5 at once, nested).
		apply(r_states, r_mixer, Action::ToDead, p_tuning, p_listener);
	}
}

void LocalSoundStates::health_hook(SoundStateAudio &r_states, MixerCore &r_mixer, float p_health,
		const AudioTuning &p_tuning, const ListenerState &p_listener) {
	switch (state_) {
		case SoldierSoundState::Alive:
		case SoldierSoundState::LowHealth:
			// SOURCE: notes R22-SS-drivers2 Rule 1 (InteractiveManDown is false in mpsoldier and soldierextra, so the
			// interactive branch and state are unreachable in MP and are not driven).
			if (p_health <= -man_down_health_points_ + kHealthEps) {
				apply(r_states, r_mixer, Action::ToDyingB, p_tuning, p_listener);
			} else if (p_health > kHealthEps) {
				if (state_ == SoldierSoundState::Alive && p_health < low_health_threshold_) {
					apply(r_states, r_mixer, Action::ToLowHealth, p_tuning, p_listener);
				} else if (state_ == SoldierSoundState::LowHealth && p_health >= low_health_threshold_) {
					apply(r_states, r_mixer, Action::ToAlive, p_tuning, p_listener);
				}
			} else {
				apply(r_states, r_mixer, Action::ToDyingA, p_tuning, p_listener);
			}
			break;
		case SoldierSoundState::ManDown:
			if (p_health > kHealthEps) {
				apply(r_states, r_mixer, Action::ToRevive, p_tuning, p_listener);
			} else if (p_health <= -man_down_health_points_ + kHealthEps) {
				apply(r_states, r_mixer, Action::ToDead, p_tuning, p_listener);
			}
			break;
		case SoldierSoundState::Revive:
			if (p_health > post_revive_health_ + kHealthEps) {
				apply(r_states, r_mixer, Action::ReviveToAlive, p_tuning, p_listener);
			} else if (p_health <= kHealthEps) {
				apply(r_states, r_mixer, Action::ReviveToDyingB, p_tuning, p_listener);
			}
			break;
		default:
			break;
	}
}

void LocalSoundStates::tick(SoundStateAudio &r_states, MixerCore &r_mixer, const LocalSoldierInput &p_in,
		const AudioTuning &p_tuning, const ListenerState &p_listener) {
	if (state_ == SoldierSoundState::DyingA || state_ == SoldierSoundState::DyingB) {
		apply(r_states, r_mixer, Action::TickDying, p_tuning, p_listener);
	} else if (state_ == SoldierSoundState::Dead && p_in.own_alive) {
		// SOURCE: notes R22-SS-drivers2 Rule 1 (the Dead tick checks the local player owns a new soldier and disables
		// Dead).
		exit_state(r_states, r_mixer);
		state_ = SoldierSoundState::Alive;
		was_alive_ = true;
		++stats_.respawns;
	}
}

void LocalSoundStates::step(SoundStateAudio &r_states, MixerCore &r_mixer, const LocalSoldierInput &p_in,
		const AudioTuning &p_tuning, const ListenerState &p_listener) {
	const float dt = std::isfinite(p_in.dt) && p_in.dt > 0.0f ? p_in.dt : kSoundStateDefaultDt;
	if (state_ == SoldierSoundState::ManDown) {
		man_down_elapsed_s_ += double(dt);
		// INFERRED: openBF3 does not drain health in the ManDown state, so the driver advances the read 13 s
		// ManDownStateTime window itself. Settle: the health module's drain feeding the health hook.
		if (man_down_elapsed_s_ + 1.0e-6 >= double(man_down_time_s_)) {
			apply(r_states, r_mixer, Action::ToDead, p_tuning, p_listener);
		}
	}
	tick(r_states, r_mixer, p_in, p_tuning, p_listener);
	switch (state_) {
		case SoldierSoundState::Alive:
		case SoldierSoundState::LowHealth:
			if (p_in.own_alive) {
				if (!was_alive_ || p_in.health != last_health_) {
					health_hook(r_states, r_mixer, p_in.health, p_tuning, p_listener);
				}
				was_alive_ = true;
				was_in_vehicle_ = p_in.in_vehicle;
			} else if (was_alive_) {
				const bool vehicle = p_in.in_vehicle || was_in_vehicle_;
				// SOURCE: notes R22-SS-drivers2 Rule 1 (in a vehicle the health module sets the health to
				// -ManDownStateHealthPoints, so the hook takes action 4 and never ManDown).
				const float health = vehicle ? -man_down_health_points_ : std::min(p_in.health, 0.0f);
				health_hook(r_states, r_mixer, health, p_tuning, p_listener);
			}
			break;
		case SoldierSoundState::ManDown:
			if (p_in.own_alive || p_in.health <= -man_down_health_points_ + kHealthEps) {
				health_hook(r_states, r_mixer, p_in.health, p_tuning, p_listener);
			}
			break;
		case SoldierSoundState::Revive:
			health_hook(r_states, r_mixer, p_in.own_alive ? p_in.health : std::min(p_in.health, 0.0f),
					p_tuning, p_listener);
			break;
		default:
			break;
	}
	if (!p_in.own_alive) {
		was_in_vehicle_ = false;
	}
	last_health_ = p_in.health;
}

void LocalSoundStates::step(SoundStateAudio &r_states, MixerCore &r_mixer, bool p_own_alive,
		const AudioTuning &p_tuning, const ListenerState &p_listener) {
	LocalSoldierInput in;
	in.own_alive = p_own_alive;
	in.health = p_own_alive ? 100.0f : 0.0f;
	step(r_states, r_mixer, in, p_tuning, p_listener);
}

void LocalSuppressionState::step(SoundStateAudio &r_states, MixerCore &r_mixer, float p_level,
		const AudioTuning &p_tuning, const ListenerState &p_listener) {
	const SoundStateAudioAssets *assets = r_states.assets();
	if (assets == nullptr) {
		return;
	}
	const float threshold = assets->settings.supression_threshold;
	if (!std::isfinite(p_level)) {
		return;
	}
	if (!on_ && p_level > threshold) {
		on_ = r_states.enable(r_mixer, kSupressionSoundState, p_tuning, p_listener);
		if (on_) {
			++stats_.enables;
		}
	} else if (on_ && p_level < threshold) {
		(void)r_states.disable(r_mixer, kSupressionSoundState);
		on_ = false;
		++stats_.disables;
	}
}

bool LocalSuppressionState::cleanup(SoundStateAudio &r_states, MixerCore &r_mixer, SuppressionPlayer p_player,
		bool p_owner_present) {
	if (!on_ || p_player != SuppressionPlayer::Local || !p_owner_present) {
		return false;
	}
	(void)r_states.disable(r_mixer, kSupressionSoundState);
	on_ = false;
	++stats_.cleanup_disables;
	return true;
}

}
