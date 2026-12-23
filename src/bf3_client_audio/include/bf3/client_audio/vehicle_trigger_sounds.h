#pragma once

#include "bf3/audio/audio_config.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/patch_instance.h"
#include "bf3/audio/weapon_audio.h"
#include "bf3/client_audio/vehicle_sounds.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/wave_bank.h"
#include "bf3/host/level_vehicles.h"
#include "bf3/host/presented_vehicle.h"

#include <array>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace bf3::audio {

// SOURCE: notes R12-VS-triggers Rule 1d (the AudioGraphParameter NameHash the BulletImpact patch declares and the code
// sets to the health points lost).
inline constexpr uint32_t kHashBulletImpactAmount = 483057589u;

struct VehicleTriggerView {
	ListenerState listener;
	uint8_t own_slot = 0xFF;
	uint32_t own_camera = core::gameplay::kNoVehicleCamera;
	bool own_alternate_view = false;
	float dt = 0.0f;
};

// SOURCE: notes R22-SS-drivers2 Rule 4a (six warning slots: Aim 0, Missile 1, Locking 2, Locked 3, LowHealth 4, unused 5).
// SOURCE: notes R22-SS-drivers2 Rule 4b and checker 5 (LowHealthWarnSoundEffect is null on all 38 warning components
// and the soldier data has no WarningSystemComponentData, so no slot-4 sound starts).
inline constexpr size_t kWarningSlots = 6;
inline constexpr size_t kWarningAssets = 5;
inline constexpr uint8_t kWarningMissile = 1;
inline constexpr uint8_t kWarningLocking = 2;
inline constexpr uint8_t kWarningLocked = 3;
// SOURCE: notes R12-VS-triggers Rule 2c-d and R22-SS-drivers2 Rule 4a (a request lives 0.5 s; Start sets a 0.5 s timer).
inline constexpr float kWarningRequestSeconds = 0.5f;
inline constexpr float kWarningSlotSeconds = 0.5f;
// INFERRED: the wire carries the lock state, not the controller amount; Locking uses the lock threshold below the
// Locked amount 1.0, so a Locked request wins at once. Settle: carry the controller amount on the wire.
inline constexpr float kWarningLockingValue = 0.999999f;
inline constexpr float kWarningLockedValue = 1.0f;

struct WarningRequest {
	uint8_t type = 0;
	uint32_t key = 0;
	float value = 0.0f;
	float remaining = 0.0f;
};

// SOURCE: notes R22-SS-drivers2 Rule 4a (vehicle warning requests: a new request from the same type and key refreshes
// its value and 0.5 s life; expired requests drop; any Missile first, then type 5, else the largest value, later tie).
class WarningRequests {
public:
	void request(uint8_t p_type, uint32_t p_key, float p_value);
	void expire(float p_dt);
	size_t choose() const;
	const std::vector<WarningRequest> &all() const { return list_; }
	void clear() { list_.clear(); }

private:
	std::vector<WarningRequest> list_;
};

struct VehicleTriggerStats {
	uint64_t bullet_impacts = 0;
	float last_impact_hp = 0.0f;
	uint64_t view_switches = 0;
	uint64_t view_cuts = 0;
	std::array<uint64_t, kWarningSlots> warnings_started{};
	uint64_t warnings_stopped = 0;
	uint8_t warning_playing = 0;
	uint64_t releases = 0;
	uint64_t push_failures = 0;
	uint64_t create_failures = 0;
	uint32_t live = 0;
};

class VehicleTriggerSounds {
public:
	VehicleTriggerSounds(std::vector<std::shared_ptr<const core::audio::SoundProgram>> p_programs,
			std::shared_ptr<const core::audio::WaveBank> p_bank, const AudioTuning &p_tuning, OneShotPool &r_pool);

	void step(MixerCore &r_mixer, std::span<const host::PresentedVehicle> p_vehicles,
			const host::LevelVehicles &p_level, const VehicleAudioAssets &p_assets, const VehicleTriggerView &p_view,
			uint64_t p_frame);
	void on_cut(const MixerCutEvent &p_event);
	void stop_all(MixerCore &r_mixer);
	const VehicleTriggerStats &stats() const { return stats_; }
	InstanceHandle last_handle() const { return last_handle_; }

private:
	struct Health {
		uint16_t spawner = 0;
		uint8_t generation = 0;
		float health = 1.0f;
		bool seen = false;
	};
	struct Placed {
		InstanceHandle handle = kNoInstance;
		uint16_t spawner = 0;
		uint8_t generation = 0;
	};
	struct WarningSlot {
		InstanceHandle handle = kNoInstance;
		float timer = 0.0f;
	};
	InstanceHandle play(MixerCore &r_mixer, uint16_t p_program, const EmitterState &p_emitter,
			const ListenerState &p_listener, uint32_t p_param, float p_value, uint64_t p_frame);
	void step_warnings(MixerCore &r_mixer, std::span<const host::PresentedVehicle> p_vehicles,
			const host::LevelVehicles &p_level, const VehicleAudioAssets &p_assets, const VehicleTriggerView &p_view,
			uint64_t p_frame);

	std::vector<std::shared_ptr<const core::audio::SoundProgram>> programs_;
	std::shared_ptr<const core::audio::WaveBank> bank_;
	AudioTuning tuning_;
	OneShotPool &pool_;
	std::vector<Health> health_;
	std::vector<Placed> impacts_;
	uint32_t view_camera_ = core::gameplay::kNoVehicleCamera;
	bool view_alternate_ = false;
	InstanceHandle view_handle_ = kNoInstance;
	std::array<WarningSlot, kWarningSlots> warnings_{};
	WarningRequests warning_requests_;
	uint32_t warning_vehicle_ = UINT32_MAX;
	InstanceHandle last_handle_ = kNoInstance;
	uint64_t seeds_ = 0;
	VehicleTriggerStats stats_;
};

}
