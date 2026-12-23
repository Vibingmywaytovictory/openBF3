#pragma once

#include "bf3/client_audio/sound_state_audio.h"

#include <cstdint>
#include <string_view>

namespace bf3::core::gameplay {
struct SoldierDef;
}

namespace bf3::audio {

// SOURCE: notes R22-SS-drivers2 Data fields and Rule 1 (the sound states the local soldier's state machine drives).
inline constexpr std::string_view kManDownSoundState = "ManDown";
inline constexpr std::string_view kDeadSoundState = "Dead";
inline constexpr std::string_view kReviveSoundState = "Revive";
// SOURCE: notes R22-SS-drivers2 Rule 5 (the Suppression state's name is spelled "Supression" in the data).
inline constexpr std::string_view kSupressionSoundState = "Supression";

enum class SoldierSoundState : uint8_t {
	Alive,
	LowHealth,
	DyingA,
	ManDown,
	DyingB,
	Killed,
	Revive,
	Dead,
};

struct LocalSoldierInput {
	bool own_alive = true;
	float health = 100.0f;
	bool in_vehicle = false;
	float dt = kSoundStateDefaultDt;
};

struct LocalSoundStateStats {
	uint64_t deaths = 0;
	uint64_t respawns = 0;
	uint64_t man_downs = 0;
	uint64_t revives = 0;
	uint64_t dying = 0;
};

// SOURCE: notes R22-SS-drivers2 Rule 1 and its Checker (the soldier's 9-state health machine with the health hooks,
// one-update Dying states and the sound states enabled on ManDown, Dead and Revive).
class LocalSoundStates {
public:
	void configure(const core::gameplay::SoldierDef &p_soldier);
	void step(SoundStateAudio &r_states, MixerCore &r_mixer, const LocalSoldierInput &p_in,
			const AudioTuning &p_tuning, const ListenerState &p_listener);
	void step(SoundStateAudio &r_states, MixerCore &r_mixer, bool p_own_alive, const AudioTuning &p_tuning,
			const ListenerState &p_listener);
	void reset();
	SoldierSoundState state() const { return state_; }
	bool dead_on() const { return state_ == SoldierSoundState::Dead; }
	bool man_down_on() const { return state_ == SoldierSoundState::ManDown; }
	const LocalSoundStateStats &stats() const { return stats_; }

private:
	enum class Action : uint8_t {
		ToAlive = 0,
		ToLowHealth = 1,
		ToDyingA = 3,
		ToDyingB = 4,
		ToDead = 5,
		TickDying = 6,
		ToRevive = 7,
		ReviveToAlive = 8,
		ReviveToDyingB = 9,
	};
	void tick(SoundStateAudio &r_states, MixerCore &r_mixer, const LocalSoldierInput &p_in,
			const AudioTuning &p_tuning, const ListenerState &p_listener);
	void health_hook(SoundStateAudio &r_states, MixerCore &r_mixer, float p_health,
			const AudioTuning &p_tuning, const ListenerState &p_listener);
	void apply(SoundStateAudio &r_states, MixerCore &r_mixer, Action p_action, const AudioTuning &p_tuning,
			const ListenerState &p_listener);
	void exit_state(SoundStateAudio &r_states, MixerCore &r_mixer);
	void enter_state(SoundStateAudio &r_states, MixerCore &r_mixer, const AudioTuning &p_tuning,
			const ListenerState &p_listener);

	float low_health_threshold_ = 0.0f;
	float man_down_time_s_ = 0.0f;
	float man_down_health_points_ = 0.0f;
	float post_revive_health_ = 0.0f;
	bool interactive_man_down_ = false;
	SoldierSoundState state_ = SoldierSoundState::Alive;
	double man_down_elapsed_s_ = 0.0;
	float last_health_ = 100.0f;
	bool was_alive_ = false;
	bool was_in_vehicle_ = false;
	LocalSoundStateStats stats_;
};

enum class SuppressionPlayer : uint8_t { Null, NonLocal, Local };

struct LocalSuppressionStats {
	uint64_t enables = 0;
	uint64_t disables = 0;
	uint64_t cleanup_disables = 0;
};

// SOURCE: notes R22-SS-drivers2 Rule 5 and its Checker (the local player's component compares the rescaled
// suppression level s with SoundStateSettingsAsset.SupressionThreshold; equality leaves the state unchanged).
class LocalSuppressionState {
public:
	void step(SoundStateAudio &r_states, MixerCore &r_mixer, float p_level, const AudioTuning &p_tuning,
			const ListenerState &p_listener);
	// SOURCE: notes R22-SS-drivers2 Rule 5 and its Checker (the cleanup hook disables only for a non-null player
	// carrying the local flag with the state on and the sound-state owner present; its callers were not traced).
	bool cleanup(SoundStateAudio &r_states, MixerCore &r_mixer, SuppressionPlayer p_player, bool p_owner_present);
	void reset() { *this = LocalSuppressionState{}; }
	bool on() const { return on_; }
	const LocalSuppressionStats &stats() const { return stats_; }

private:
	bool on_ = false;
	LocalSuppressionStats stats_;
};

}
