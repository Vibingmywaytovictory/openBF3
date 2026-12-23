#include "bf3/client_audio/soldier_audio.h"

#include "bf3/audio/audio_load.h"
#include "bf3/audio/movement_foley.h"
#include "bf3/core/util/finite.h"
#include "bf3/core/util/splitmix64.h"

#include <algorithm>
#include <cmath>

namespace bf3::audio {

namespace ca = core::audio;

namespace {

// STAND-IN: a down ray from 0.5 m above the feet to 1.5 m below them finds the surface, where notes R2-D2 3 read the
// character physics' ground material. Settle: the character's ground material.
constexpr float kGroundProbeUpM = 0.5f;
constexpr float kGroundProbeDropM = 1.5f;

uint64_t hit_key(const host::PresentEvent &p_e) {
	return (uint64_t(p_e.slot) << 32) | uint64_t(p_e.id);
}

}

core::Result<SoldierAudioAssets> load_soldier_audio(const core::EbxResolver &p_db,
		const sim::weapons::SurfaceMaterialTable &p_surfaces, std::vector<std::string> &r_report) {
	if (!p_surfaces.has_grid()) {
		return core::make_error("soldier audio: the surface table has no material grid");
	}
	core::Result<core::gameplay::SoldierSoundDef> def = core::gameplay::read_soldier_sounds(p_db);
	if (!def) {
		return def.error();
	}
	core::Result<core::gameplay::MaterialSounds> materials =
			core::gameplay::read_material_sounds(p_db, p_surfaces.grid().report().grid);
	if (!materials) {
		return materials.error();
	}
	SoldierAudioAssets a;
	a.def = std::move(*def);
	a.materials = std::move(*materials);
	core::Result<std::shared_ptr<const ca::SoundProgram>> steps = compile_patch(p_db, a.def.footsteps);
	if (!steps) {
		return steps.error();
	}
	a.footsteps = *steps;
	a.params = footstep_params(a.def, *a.footsteps);
	if (!(a.params.radius_m > 0.0f)) {
		return core::make_error(a.def.footsteps + ": no attenuation curve gives an audible radius");
	}
	core::Result<std::shared_ptr<const ca::SoundProgram>> hit = compile_patch(p_db, a.def.bullet_impact);
	if (!hit) {
		return hit.error();
	}
	a.own_hit = *hit;
	core::Result<std::shared_ptr<const ca::SoundProgram>> movement = compile_patch(p_db, a.def.movement);
	if (!movement) {
		return movement.error();
	}
	a.movement = *movement;
	core::Result<std::shared_ptr<const ca::SoundProgram>> death = compile_patch(p_db, a.def.death);
	if (!death) {
		return death.error();
	}
	a.death = *death;
	core::Result<std::shared_ptr<const ca::SoundProgram>> breath = compile_patch(p_db, a.def.breath_control);
	if (!breath) {
		return breath.error();
	}
	a.breath = *breath;
	r_report.push_back("footsteps [" + a.def.footsteps + "]: " + std::to_string(a.materials.rows_with_sound) + " of " +
			std::to_string(a.materials.rows) + " grid rows with a MaterialSoundId, audible to " +
			std::to_string(a.params.radius_m) + " m, " + std::to_string(a.params.ant_step_count) +
			" animation step events" +
			(a.params.local_player_closes_period ? ", the period closed for the local player" : "") + "; own hit [" +
			a.def.bullet_impact + "]; movement [" + a.def.movement + "]; death [" + a.def.death +
			"]; breath control [" + a.def.breath_control + "]");
	return a;
}

core::Result<std::shared_ptr<FootstepGroundProbe>> FootstepGroundProbe::create(
		std::shared_ptr<const sim::StaticWorldShapes> p_shapes,
		std::shared_ptr<const sim::weapons::SurfaceMaterialTable> p_surfaces,
		core::gameplay::MaterialSounds p_materials) {
	if (!p_shapes || !p_surfaces) {
		return core::make_error("FootstepGroundProbe: no static world or surface table");
	}
	core::Result<std::unique_ptr<sim::CollisionWorld>> world = sim::CollisionWorld::create(std::move(p_shapes));
	if (!world) {
		return world.error();
	}
	auto out = std::make_shared<FootstepGroundProbe>();
	out->world_ = std::move(*world);
	out->surfaces_ = std::move(p_surfaces);
	out->materials_ = std::move(p_materials);
	return out;
}

std::optional<float> FootstepGroundProbe::sound_id(const Vec3 &p_feet) const {
	if (!core::finite(p_feet)) {
		return std::nullopt;
	}
	sim::StaticHit hit;
	if (!world_->ground_below(sim::Vec3{ p_feet.x, p_feet.y + kGroundProbeUpM, p_feet.z },
				kGroundProbeUpM + kGroundProbeDropM, sim::query_mask::kProjectile, &hit)) {
		return std::nullopt;
	}
	const sim::weapons::SurfacePair pair = surfaces_->static_pair(hit.tag.material);
	if (!pair.resolved) {
		return std::nullopt;
	}
	return materials_.sound_id(pair.physics_material);
}

void footstep_soldiers(const host::PresentationFrame *p_frame, std::span<const host::PresentedSoldier> p_others,
		uint8_t p_own_slot, bool p_own_first_person, const OwnStepTags &p_own_tags,
		std::span<const uint8_t> p_other_plants, std::vector<FootstepSoldier> &r_out) {
	r_out.clear();
	if (p_frame != nullptr && p_frame->valid && p_own_slot != 0xFF &&
			(p_frame->own_curr.flags & sim::soldier_flags::kAlive) != 0) {
		const sim::SoldierState &o = p_frame->own_curr;
		FootstepSoldier s;
		s.slot = p_own_slot;
		s.generation = uint8_t(o.life);
		s.position = Vec3{ o.position[0], o.position[1], o.position[2] };
		s.velocity = Vec3{ o.velocity[0], o.velocity[1], o.velocity[2] };
		s.pose = uint8_t(o.pose);
		s.mode = o.mode;
		s.first_person = p_own_first_person;
		s.local_player = true;
		s.animated = p_own_first_person && p_own_tags.animated;
		for (const int32_t t : p_own_tags.tags) {
			if (s.animated && s.tag_count < s.tags.size()) {
				s.tags[s.tag_count++] = t;
			}
		}
		r_out.push_back(s);
	}
	for (const host::PresentedSoldier &p : p_others) {
		if (p.slot == p_own_slot) {
			continue;
		}
		FootstepSoldier s;
		s.slot = p.slot;
		s.generation = p.generation;
		s.position = Vec3{ p.position[0], p.position[1], p.position[2] };
		s.velocity = Vec3{ p.velocity[0], p.velocity[1], p.velocity[2] };
		s.pose = uint8_t(p.pose);
		s.mode = p.mode;
		if (p.slot < p_other_plants.size()) {
			s.plants = uint8_t(p_other_plants[p.slot] & (kFootPlantLeftBit | kFootPlantRightBit));
			s.animated = (p_other_plants[p.slot] & kFootPlantsAnimatedBit) != 0;
		}
		r_out.push_back(s);
	}
}

// INFERRED: the own-hit sound faces the bullet's travel, from the shooter's eye to the hit when the hit carries no
// direction, else the listener's forward. Settle: a note on the orientation BulletImpact is created with.
std::optional<Vec3> own_hit_forward(const host::PresentEvent &p_hit, std::span<const host::PresentedSoldier> p_others) {
	for (const host::PresentedSoldier &p : p_others) {
		if (p.slot != p_hit.slot) {
			continue;
		}
		const Vec3 d{ p_hit.pos[0] - p.position[0], p_hit.pos[1] - (p.position[1] + p.eye_height),
			p_hit.pos[2] - p.position[2] };
		const float len = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
		if (!std::isfinite(len) || !(len > 1e-3f)) {
			return std::nullopt;
		}
		return Vec3{ d.x / len, d.y / len, d.z / len };
	}
	return std::nullopt;
}

RemoteVaultAudio::RemoteVaultAudio(MixerCore &r_mixer, std::shared_ptr<const core::audio::SoundProgram> p_program,
		std::shared_ptr<const core::audio::WaveBank> p_bank, const AudioTuning &p_tuning, OneShotPool &r_pool) :
		mixer_(r_mixer), program_(std::move(p_program)), bank_(std::move(p_bank)), tuning_(p_tuning), pool_(r_pool) {}

void RemoteVaultAudio::step(std::span<const host::PresentedSoldier> p_others, uint8_t p_own_slot,
		const ListenerState &p_listener, uint64_t p_frame) {
	seen_.clear();
	for (const host::PresentedSoldier &p : p_others) {
		if (p.slot == p_own_slot || !core::finite(p.position)) {
			continue;
		}
		const bool active = p.vault != present::kNoPresentedVault;
		const auto it = std::find_if(tracks_.begin(), tracks_.end(), [&](const Track &t) { return t.slot == p.slot; });
		if (it == tracks_.end()) {
			seen_.push_back(Track{ p.slot, p.generation, p.vault, p.vault_seconds });
			continue;
		}
		Track &t = *it;
		const bool trigger = t.generation == p.generation && active &&
				(t.vault == present::kNoPresentedVault || p.vault_seconds + 1e-3f < t.seconds);
		t.generation = p.generation;
		t.vault = p.vault;
		t.seconds = p.vault_seconds;
		seen_.push_back(t);
		if (!trigger) {
			continue;
		}
		++stats_.vaults;
		OneShotOptions o;
		o.event = vault_event_hash();
		o.set_first_person = true;
		o.first_person = false;
		EmitterState em;
		em.position = Vec3{ p.position[0], p.position[1], p.position[2] };
		em.velocity = Vec3{ p.velocity[0], p.velocity[1], p.velocity[2] };
		const uint64_t seed = core::splitmix64((uint64_t(p.slot) << 56) ^ (uint64_t(p.generation) << 48) ^
				(uint64_t(stats_.vaults) << 16) ^ ++seed_counter_);
		if (pool_.start(mixer_, program_, bank_, tuning_, seed, em, p_listener, p_frame, o)) {
			++stats_.starts;
		} else {
			++stats_.refused;
		}
	}
	tracks_.swap(seen_);
}

OwnHitAudio::OwnHitAudio(MixerCore &r_mixer, std::shared_ptr<const ca::SoundProgram> p_program,
		std::shared_ptr<const ca::WaveBank> p_bank, const AudioTuning &p_tuning, OneShotPool &r_pool) :
		mixer_(r_mixer), program_(std::move(p_program)), bank_(std::move(p_bank)), tuning_(p_tuning), pool_(r_pool) {}

void OwnHitAudio::on_events(std::span<const host::PresentEvent> p_events,
		std::span<const host::PresentedSoldier> p_others, const ListenerState &p_listener, uint64_t p_frame) {
	heard_.clear();
	for (const host::PresentEvent &e : p_events) {
		if (e.kind != host::PresentKind::Hit || (e.flags & host::present_flags::kOwnVictim) == 0) {
			continue;
		}
		++stats_.hits;
		// SOURCE: notes R16-WH-shake B (only a bullet hit's impulse plays SoldierSoundData.BulletImpact, at the hit
		// point; an explosion's never does).
		const present::HitRecord record = present::hit_record_of(e);
		if (!record.valid || record.kind != sim::weapons::DamageKind::Bullet) {
			++stats_.not_bullets;
			continue;
		}
		const uint64_t key = hit_key(e);
		if (std::find(heard_.begin(), heard_.end(), key) != heard_.end() || !program_) {
			continue;
		}
		heard_.push_back(key);
		EmitterState em;
		em.position = Vec3{ e.pos[0], e.pos[1], e.pos[2] };
		stats_.undirected += present::has_direction(record) ? 0u : 1u;
		em.forward = present::has_direction(record) ? Vec3{ record.direction.x, record.direction.y, record.direction.z }
													: own_hit_forward(e, p_others).value_or(p_listener.forward);
		OneShotOptions o;
		o.set_first_person = true;
		o.first_person = true;
		if (!pool_.start(mixer_, program_, bank_, tuning_, e.seed ^ key, em, p_listener, p_frame, o)) {
			++stats_.refused;
			continue;
		}
		++stats_.starts;
	}
}

DeathScreamAudio::DeathScreamAudio(MixerCore &r_mixer, std::shared_ptr<const ca::SoundProgram> p_program,
		std::shared_ptr<const ca::WaveBank> p_bank, const AudioTuning &p_tuning, OneShotPool &r_pool) :
		mixer_(r_mixer), program_(std::move(p_program)), bank_(std::move(p_bank)), tuning_(p_tuning), pool_(r_pool) {}

void DeathScreamAudio::on_events(std::span<const host::PresentEvent> p_events,
		std::span<const host::PresentedSoldier> p_others, uint8_t p_own_slot, const ListenerState &p_listener,
		uint64_t p_frame) {
	heard_.clear();
	for (const host::PresentEvent &e : p_events) {
		if (e.kind != host::PresentKind::Death) {
			continue;
		}
		++stats_.deaths;
		const uint64_t key = (uint64_t(e.aux) << 56) ^ uint64_t(e.time);
		if (std::find(heard_.begin(), heard_.end(), key) != heard_.end() || !program_) {
			continue;
		}
		heard_.push_back(key);
		const bool own = e.aux == p_own_slot;
		// STAND-IN: the scream sounds at the victim's eye height, or at the listener for the own soldier. Settle: a note on
		// the Death sound's position (R-D2 gives only the one-shot per flag).
		EmitterState em;
		bool placed = own;
		em.position = p_listener.position;
		for (const host::PresentedSoldier &p : p_others) {
			if (!own && p.slot == e.aux) {
				em.position = Vec3{ p.position[0], p.position[1] + p.eye_height, p.position[2] };
				placed = core::finite(em.position);
				break;
			}
		}
		if (!placed) {
			++stats_.unplaced;
			continue;
		}
		OneShotOptions o;
		o.set_first_person = true;
		o.first_person = own;
		if (!pool_.start(mixer_, program_, bank_, tuning_, core::splitmix64(key), em, p_listener, p_frame, o)) {
			++stats_.refused;
			continue;
		}
		++stats_.starts;
	}
}
}
