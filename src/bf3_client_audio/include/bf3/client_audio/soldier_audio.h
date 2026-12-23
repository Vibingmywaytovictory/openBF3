#pragma once

#include "bf3/audio/audio_config.h"
#include "bf3/audio/footstep_driver.h"
#include "bf3/audio/mixer_core.h"
#include "bf3/audio/patch_instance.h"
#include "bf3/audio/weapon_audio.h"
#include "bf3/core/audio/sound_program.h"
#include "bf3/core/audio/wave_bank.h"
#include "bf3/core/ebx_db.h"
#include "bf3/core/gameplay/material_sound.h"
#include "bf3/core/gameplay/soldier_sound.h"
#include "bf3/core/result.h"
#include "bf3/host/client_session.h"
#include "bf3/host/presentation_events.h"
#include "bf3/present/presented.h"
#include "bf3/sim/collision_world.h"
#include "bf3/sim/weapons/surface_materials.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace bf3::audio {

struct SoldierAudioAssets {
	core::gameplay::SoldierSoundDef def;
	core::gameplay::MaterialSounds materials;
	FootstepParams params;
	std::shared_ptr<const core::audio::SoundProgram> footsteps;
	std::shared_ptr<const core::audio::SoundProgram> own_hit;
	std::shared_ptr<const core::audio::SoundProgram> movement;
	std::shared_ptr<const core::audio::SoundProgram> death;
	std::shared_ptr<const core::audio::SoundProgram> breath;
};

core::Result<SoldierAudioAssets> load_soldier_audio(const core::EbxResolver &p_db,
		const sim::weapons::SurfaceMaterialTable &p_surfaces, std::vector<std::string> &r_report);

class FootstepGroundProbe {
public:
	static core::Result<std::shared_ptr<FootstepGroundProbe>> create(
			std::shared_ptr<const sim::StaticWorldShapes> p_shapes,
			std::shared_ptr<const sim::weapons::SurfaceMaterialTable> p_surfaces,
			core::gameplay::MaterialSounds p_materials);

	std::optional<float> sound_id(const Vec3 &p_feet) const;

private:
	std::unique_ptr<sim::CollisionWorld> world_;
	std::shared_ptr<const sim::weapons::SurfaceMaterialTable> surfaces_;
	core::gameplay::MaterialSounds materials_;
};

struct OwnStepTags {
	std::span<const int32_t> tags;
	bool animated = false;
};

void footstep_soldiers(const host::PresentationFrame *p_frame, std::span<const host::PresentedSoldier> p_others,
		uint8_t p_own_slot, bool p_own_first_person, const OwnStepTags &p_own_tags,
		std::span<const uint8_t> p_other_plants, std::vector<FootstepSoldier> &r_out);

std::optional<Vec3> own_hit_forward(const host::PresentEvent &p_hit, std::span<const host::PresentedSoldier> p_others);

struct RemoteVaultStats {
	uint64_t vaults = 0;
	uint64_t starts = 0;
	uint64_t refused = 0;
};
static_assert(std::is_trivially_copyable_v<RemoteVaultStats>);

// SOURCE: notes R5-AU2 Rule D4 (Vault is a Movement patch event with one sampler for every soldier, own or other).
// INFERRED: other soldiers' vaults use one one-shot Movement patch instance at the presented vault start. Settle: the
// retail remote movement patch lifecycle (R2-D2).
class RemoteVaultAudio {
public:
	RemoteVaultAudio(MixerCore &r_mixer, std::shared_ptr<const core::audio::SoundProgram> p_program,
			std::shared_ptr<const core::audio::WaveBank> p_bank, const AudioTuning &p_tuning, OneShotPool &r_pool);

	void step(std::span<const host::PresentedSoldier> p_others, uint8_t p_own_slot, const ListenerState &p_listener,
			uint64_t p_frame);
	const RemoteVaultStats &stats() const { return stats_; }

private:
	struct Track {
		uint8_t slot = 0;
		uint8_t generation = 0;
		uint8_t vault = present::kNoPresentedVault;
		float seconds = 0.0f;
	};
	MixerCore &mixer_;
	std::shared_ptr<const core::audio::SoundProgram> program_;
	std::shared_ptr<const core::audio::WaveBank> bank_;
	AudioTuning tuning_;
	OneShotPool &pool_;
	std::vector<Track> tracks_;
	std::vector<Track> seen_;
	RemoteVaultStats stats_;
	uint64_t seed_counter_ = 0;
};

struct OwnHitStats {
	uint64_t hits = 0;
	uint64_t not_bullets = 0;
	uint64_t starts = 0;
	uint64_t refused = 0;
	uint64_t undirected = 0;
};
static_assert(std::is_trivially_copyable_v<OwnHitStats>);

class OwnHitAudio {
public:
	OwnHitAudio(MixerCore &r_mixer, std::shared_ptr<const core::audio::SoundProgram> p_program,
			std::shared_ptr<const core::audio::WaveBank> p_bank, const AudioTuning &p_tuning, OneShotPool &r_pool);

	void on_events(std::span<const host::PresentEvent> p_events, std::span<const host::PresentedSoldier> p_others,
			const ListenerState &p_listener, uint64_t p_frame);
	const OwnHitStats &stats() const { return stats_; }

private:
	MixerCore &mixer_;
	std::shared_ptr<const core::audio::SoundProgram> program_;
	std::shared_ptr<const core::audio::WaveBank> bank_;
	AudioTuning tuning_;
	OneShotPool &pool_;
	OwnHitStats stats_;
	std::vector<uint64_t> heard_;
};

struct DeathScreamStats {
	uint64_t deaths = 0;
	uint64_t starts = 0;
	uint64_t refused = 0;
	uint64_t unplaced = 0;
};
static_assert(std::is_trivially_copyable_v<DeathScreamStats>);

class DeathScreamAudio {
public:
	DeathScreamAudio(MixerCore &r_mixer, std::shared_ptr<const core::audio::SoundProgram> p_program,
			std::shared_ptr<const core::audio::WaveBank> p_bank, const AudioTuning &p_tuning, OneShotPool &r_pool);

	void on_events(std::span<const host::PresentEvent> p_events, std::span<const host::PresentedSoldier> p_others,
			uint8_t p_own_slot, const ListenerState &p_listener, uint64_t p_frame);
	const DeathScreamStats &stats() const { return stats_; }

private:
	MixerCore &mixer_;
	std::shared_ptr<const core::audio::SoundProgram> program_;
	std::shared_ptr<const core::audio::WaveBank> bank_;
	AudioTuning tuning_;
	OneShotPool &pool_;
	DeathScreamStats stats_;
	std::vector<uint64_t> heard_;
};
}
