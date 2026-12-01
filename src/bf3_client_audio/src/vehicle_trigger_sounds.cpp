#include "bf3/client_audio/vehicle_trigger_sounds.h"

#include "bf3/core/math.h"
#include "bf3/core/util/finite.h"
#include "bf3/core/util/splitmix64.h"
#include "bf3/sim/vehicles/vehicle_damage.h"

#include <algorithm>
#include <cmath>

namespace bf3::audio {

VehicleTriggerSounds::VehicleTriggerSounds(std::vector<std::shared_ptr<const core::audio::SoundProgram>> p_programs,
		std::shared_ptr<const core::audio::WaveBank> p_bank, const AudioTuning &p_tuning) :
		programs_(std::move(p_programs)), bank_(std::move(p_bank)), tuning_(p_tuning) {}

InstanceHandle VehicleTriggerSounds::play(MixerCore &r_mixer, uint16_t p_program, const EmitterState &p_emitter,
		const ListenerState &p_listener, uint32_t p_param, float p_value) {
	if (p_program >= programs_.size() || !programs_[p_program]) {
		return kNoInstance;
	}
	const std::shared_ptr<const core::audio::SoundProgram> &program = programs_[p_program];
	core::Result<std::unique_ptr<PatchInstance>> inst = PatchInstance::create(
			program, bank_, tuning_, core::splitmix64(0x7A16E7u ^ (uint64_t(p_program) << 32) ^ seeds_++), kMixRate);
	if (!inst) {
		++stats_.create_failures;
		return kNoInstance;
	}
	(*inst)->set_geometry(p_emitter, p_listener);
	if (p_param != 0) {
		(*inst)->set_parameter(p_param, p_value);
	}
	const InstanceHandle handle = r_mixer.next_handle();
	MixerCommand start;
	start.type = MixerCommandType::Start;
	start.handle = handle;
	start.instance = inst->get();
	if (!r_mixer.push(start)) {
		++stats_.push_failures;
		return kNoInstance;
	}
	(void)inst->release();
	if (program->start_event != 0) {
		MixerCommand ev;
		ev.type = MixerCommandType::PostEvent;
		ev.handle = handle;
		ev.name_hash = program->start_event;
		stats_.push_failures += r_mixer.push(ev) ? 0 : 1;
	}
	last_handle_ = handle;
	return handle;
}

void VehicleTriggerSounds::step(MixerCore &r_mixer, std::span<const host::PresentedVehicle> p_vehicles,
		const host::LevelVehicles &p_level, const VehicleAudioAssets &p_assets, const VehicleTriggerView &p_view) {
	for (Health &h : health_) {
		h.seen = false;
	}
	const std::optional<host::PresentedSeat> own = host::vehicle_seat_of(p_vehicles, p_view.own_slot);
	for (const host::PresentedVehicle &v : p_vehicles) {
		if (v.spawner >= p_level.spawners.size()) {
			continue;
		}
		const uint16_t kind = p_level.spawners[v.spawner].kind;
		if (kind >= p_level.kinds.size() || kind >= p_assets.bullet_impact_program.size() ||
				!p_level.kinds[kind].model) {
			continue;
		}
		auto h = std::find_if(health_.begin(), health_.end(),
				[&](const Health &p_h) { return p_h.spawner == v.spawner && p_h.generation == v.generation; });
		if (h == health_.end()) {
			health_.push_back(Health{ v.spawner, v.generation, v.health, true });
			continue;
		}
		h->seen = true;
		const float before = h->health;
		h->health = v.health;
		const sim::VehicleModel &model = *p_level.kinds[kind].model;
		const core::Transform rot = core::Transform::from_rotation_translation(v.rotation, core::Vec3{});
		core::Transform hull = rot;
		hull.trans = core::vec::sub(v.com_position, rot.transform_vector(model.center_of_mass));
		if (!core::finite(hull.trans)) {
			continue;
		}
		for (Placed &p : impacts_) {
			if (p.handle != kNoInstance && p.spawner == v.spawner && p.generation == v.generation) {
				MixerCommand em;
				em.type = MixerCommandType::SetEmitter;
				em.handle = p.handle;
				em.emitter.position = hull.trans;
				em.emitter.forward = hull.forward;
				em.emitter.velocity = v.linear_velocity;
				stats_.push_failures += r_mixer.push(em) ? 0 : 1;
			}
		}
		// SOURCE: notes R12-VS-triggers Rule 1 (on a health drop, for the local player's own vehicle in any seat, the
		// next vehicle update plays BulletImpact with the health points lost, at the vehicle's position and velocity).
		// INFERRED: the health points lost are the drop of the presented ratio of full_vehicle_health, each presented
		// change one state apply. Settle: a replicated health in health points.
		// STAND-IN: the vehicle's forward orients the sound and no wreck flag gates it, where Rule 1b names an
		// unidentified record vector and vehicle flag. Settle: R12-VS-triggers' open vector and flag.
		const float full = sim::vehicles::full_vehicle_health(p_level.kinds[kind].damage);
		const float lost = (before - v.health) * full;
		const bool local = own && own->spawner == v.spawner;
		const uint16_t program = p_assets.bullet_impact_program[kind];
		if (!local || !(lost > 0.0f) || program == kNoVehicleProgram) {
			continue;
		}
		EmitterState e;
		e.position = hull.trans;
		e.forward = hull.forward;
		e.velocity = v.linear_velocity;
		const InstanceHandle handle = play(r_mixer, program, e, p_view.listener, kHashBulletImpactAmount, lost);
		if (handle != kNoInstance) {
			impacts_.push_back(Placed{ handle, v.spawner, v.generation });
			++stats_.bullet_impacts;
			stats_.last_impact_hp = lost;
		}
	}
	std::erase_if(health_, [](const Health &h) { return !h.seen; });

	const bool alternate = p_view.own_alternate_view;
	const bool same_camera = p_view.own_camera == view_camera_ && p_view.own_camera != core::gameplay::kNoVehicleCamera;
	// SOURCE: notes R9-VS-other Rule 3, R12-VS-triggers Rule 4 (the local player's vehicle camera cuts the previous
	// handle and plays SwitchToAlternateViewSound into the alternate view, else SwitchToNormalViewSound).
	// INFERRED: the handler runs on each alternate-view toggle of an unchanged camera, never on entry or a camera
	// change. Settle: R12-VS-triggers' untraced dispatch of the alternate-view handler.
	if (own && same_camera && alternate != view_alternate_ && own->spawner < p_level.spawners.size()) {
		const uint16_t kind = p_level.spawners[own->spawner].kind;
		const VehicleViewSounds *sounds = nullptr;
		if (kind < p_assets.view_sounds.size()) {
			for (const VehicleViewSounds &s : p_assets.view_sounds[kind]) {
				sounds = s.camera == p_view.own_camera ? &s : sounds;
			}
		}
		if (sounds != nullptr) {
			if (view_handle_ != kNoInstance) {
				MixerCommand cut;
				cut.type = MixerCommandType::Kill;
				cut.handle = view_handle_;
				stats_.push_failures += r_mixer.push(cut) ? 0 : 1;
				view_handle_ = kNoInstance;
				++stats_.view_cuts;
			}
			const uint16_t program = alternate ? sounds->alternate : sounds->normal;
			EmitterState e;
			e.position = p_view.listener.position;
			if (program != kNoVehicleProgram) {
				view_handle_ = play(r_mixer, program, e, p_view.listener, 0, 0.0f);
				stats_.view_switches += view_handle_ != kNoInstance ? 1 : 0;
			}
		}
	}
	view_camera_ = own ? p_view.own_camera : core::gameplay::kNoVehicleCamera;
	view_alternate_ = alternate;
	std::erase_if(impacts_, [](const Placed &p) { return p.handle == kNoInstance; });
	stats_.live = uint32_t(impacts_.size()) + (view_handle_ != kNoInstance ? 1u : 0u);
}

void VehicleTriggerSounds::on_cut(const MixerCutEvent &p_event) {
	const MixerCutKind k = p_event.kind;
	if (k != MixerCutKind::Finish && k != MixerCutKind::Refused && k != MixerCutKind::Cull && k != MixerCutKind::Kill &&
			k != MixerCutKind::Drop) {
		return;
	}
	for (Placed &p : impacts_) {
		if (p.handle == p_event.handle) {
			p.handle = kNoInstance;
			++stats_.releases;
		}
	}
	if (view_handle_ == p_event.handle && view_handle_ != kNoInstance) {
		view_handle_ = kNoInstance;
		++stats_.releases;
	}
}

void VehicleTriggerSounds::stop_all(MixerCore &r_mixer) {
	for (Placed &p : impacts_) {
		MixerCommand c;
		c.type = MixerCommandType::Stop;
		c.handle = p.handle;
		stats_.push_failures += r_mixer.push(c) ? 0 : 1;
	}
	impacts_.clear();
	health_.clear();
	view_handle_ = kNoInstance;
}

}
