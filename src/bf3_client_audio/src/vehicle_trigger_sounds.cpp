#include "bf3/client_audio/vehicle_trigger_sounds.h"

#include "bf3/core/math.h"
#include "bf3/core/util/finite.h"
#include "bf3/core/util/splitmix64.h"
#include "bf3/sim/vehicles/vehicle_damage.h"

#include <algorithm>
#include <cmath>

namespace bf3::audio {

void WarningRequests::request(uint8_t p_type, uint32_t p_key, float p_value) {
	for (WarningRequest &r : list_) {
		if (r.key == p_key) {
			r.type = p_type;
			r.value = p_value;
			r.remaining = kWarningRequestSeconds;
			return;
		}
	}
	list_.push_back(WarningRequest{ p_type, p_key, p_value, kWarningRequestSeconds });
}

void WarningRequests::expire(float p_dt) {
	if (p_dt > 0.0f) {
		for (WarningRequest &r : list_) {
			r.remaining -= p_dt;
		}
	}
	std::erase_if(list_, [](const WarningRequest &r) { return r.remaining <= 0.0f; });
}

size_t WarningRequests::choose() const {
	for (size_t i = 0; i < list_.size(); ++i) {
		if (list_[i].type == kWarningMissile) {
			return i;
		}
	}
	for (size_t i = 0; i < list_.size(); ++i) {
		if (list_[i].type == 5) {
			return i;
		}
	}
	size_t best = SIZE_MAX;
	for (size_t i = 0; i < list_.size(); ++i) {
		if (best == SIZE_MAX || list_[i].value >= list_[best].value) {
			best = i;
		}
	}
	return best;
}

VehicleTriggerSounds::VehicleTriggerSounds(std::vector<std::shared_ptr<const core::audio::SoundProgram>> p_programs,
		std::shared_ptr<const core::audio::WaveBank> p_bank, const AudioTuning &p_tuning, OneShotPool &r_pool) :
		programs_(std::move(p_programs)), bank_(std::move(p_bank)), tuning_(p_tuning), pool_(r_pool) {}

// WHY: a BulletImpact for under 10 HP triggers no sampler, and only the pool's ageing ends such a one-shot in our
// mixer.
InstanceHandle VehicleTriggerSounds::play(MixerCore &r_mixer, uint16_t p_program, const EmitterState &p_emitter,
		const ListenerState &p_listener, uint32_t p_param, float p_value, uint64_t p_frame) {
	if (p_program >= programs_.size() || !programs_[p_program]) {
		return kNoInstance;
	}
	OneShotOptions options;
	if (p_param != 0) {
		options.before_start = [p_param, p_value](PatchInstance &r_instance, InstanceHandle) {
			r_instance.set_parameter(p_param, p_value);
		};
	}
	const uint64_t seed = core::splitmix64(0x7A16E7u ^ (uint64_t(p_program) << 32) ^ seeds_++);
	if (!pool_.start(r_mixer, programs_[p_program], bank_, tuning_, seed, p_emitter, p_listener, p_frame, options)) {
		++stats_.create_failures;
		return kNoInstance;
	}
	last_handle_ = pool_.last_handle();
	return last_handle_;
}

void VehicleTriggerSounds::step(MixerCore &r_mixer, std::span<const host::PresentedVehicle> p_vehicles,
		const host::LevelVehicles &p_level, const VehicleAudioAssets &p_assets, const VehicleTriggerView &p_view,
		uint64_t p_frame) {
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
				EmitterState e;
				e.position = hull.trans;
				e.forward = hull.forward;
				e.velocity = v.linear_velocity;
				stats_.push_failures += pool_.set_emitter(r_mixer, p.handle, e) ? 0 : 1;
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
		const InstanceHandle handle =
				play(r_mixer, program, e, p_view.listener, kHashBulletImpactAmount, lost, p_frame);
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
				view_handle_ = play(r_mixer, program, e, p_view.listener, 0, 0.0f, p_frame);
				stats_.view_switches += view_handle_ != kNoInstance ? 1 : 0;
			}
		}
	}
	view_camera_ = own ? p_view.own_camera : core::gameplay::kNoVehicleCamera;
	view_alternate_ = alternate;
	step_warnings(r_mixer, p_vehicles, p_level, p_assets, p_view, p_frame);
	std::erase_if(impacts_, [](const Placed &p) { return p.handle == kNoInstance; });
	stats_.live = uint32_t(impacts_.size()) + (view_handle_ != kNoInstance ? 1u : 0u);
}

// SOURCE: notes R22-SS-drivers2 Rule 4a-b (requests live 0.5 s; selector: any Missile first, then type 5, else the
// largest value; Start(chosen, 0.5 s) spawns the slot asset with a local occupant in any seat at the component).
// INFERRED: the presented lock state and missile warning are the request sources and Locking uses the lock threshold
// value. Settle: R22-SS-drivers2 Rule 4a's request amounts on the wire.
void VehicleTriggerSounds::step_warnings(MixerCore &r_mixer, std::span<const host::PresentedVehicle> p_vehicles,
		const host::LevelVehicles &p_level, const VehicleAudioAssets &p_assets, const VehicleTriggerView &p_view,
		uint64_t p_frame) {
	const std::optional<host::PresentedSeat> own = host::vehicle_seat_of(p_vehicles, p_view.own_slot);
	const host::PresentedVehicle *vehicle = nullptr;
	for (const host::PresentedVehicle &v : p_vehicles) {
		vehicle = own && v.spawner == own->spawner ? &v : vehicle;
	}
	const uint32_t key =
			vehicle != nullptr ? (uint32_t(vehicle->spawner) << 8) | vehicle->generation : uint32_t(UINT32_MAX);
	const auto stop = [&](WarningSlot &r_slot) {
		if (r_slot.handle != kNoInstance) {
			stats_.push_failures += pool_.stop(r_mixer, r_slot.handle) ? 0 : 1;
			r_slot.handle = kNoInstance;
			++stats_.warnings_stopped;
		}
		r_slot.timer = 0.0f;
	};
	if (key != warning_vehicle_) {
		for (WarningSlot &s : warnings_) {
			stop(s);
		}
		warning_requests_.clear();
		warning_vehicle_ = key;
	}
	stats_.warning_playing = 0;
	if (vehicle == nullptr || vehicle->spawner >= p_level.spawners.size()) {
		return;
	}
	const uint16_t kind = p_level.spawners[vehicle->spawner].kind;
	if (kind >= p_assets.warning_programs.size() || kind >= p_assets.defs.size()) {
		return;
	}
	const float dt = std::isfinite(p_view.dt) ? std::max(p_view.dt, 0.0f) : 0.0f;
	warning_requests_.expire(dt);
	if (vehicle->lock_warning == 1) {
		warning_requests_.request(kWarningLocking, 0, kWarningLockingValue);
	} else if (vehicle->lock_warning == 2) {
		warning_requests_.request(kWarningLocked, 0, kWarningLockedValue);
	}
	if (vehicle->missile_warning > 0.0f) {
		warning_requests_.request(kWarningMissile, 1, vehicle->missile_warning);
	}
	const sim::VehicleModel *model = p_level.kinds[kind].model.get();
	core::Transform hull = core::Transform::from_rotation_translation(vehicle->rotation, core::Vec3{});
	if (model != nullptr) {
		hull.trans = core::vec::sub(vehicle->com_position, hull.transform_vector(model->center_of_mass));
	}
	const core::gameplay::VehicleSoundDef &def = p_assets.defs[kind];
	const core::Transform at = def.warning_present ? hull.then_inner(def.warning_transform) : hull;
	EmitterState e;
	e.position = at.trans;
	e.forward = at.forward;
	e.velocity = vehicle->linear_velocity;
	const size_t chosen = warning_requests_.choose();
	if (chosen != SIZE_MAX) {
		const uint8_t type = warning_requests_.all()[chosen].type;
		if (type < kWarningSlots) {
			WarningSlot &s = warnings_[type];
			s.timer = kWarningSlotSeconds;
			const uint16_t program =
					type < kWarningAssets ? p_assets.warning_programs[kind][type] : kNoVehicleProgram;
			if (s.handle == kNoInstance && program != kNoVehicleProgram) {
				s.handle = play(r_mixer, program, e, p_view.listener, 0, 0.0f, p_frame);
				stats_.warnings_started[type] += s.handle != kNoInstance ? 1u : 0u;
			}
		}
	}
	for (size_t i = 0; i < warnings_.size(); ++i) {
		WarningSlot &s = warnings_[i];
		if (s.handle != kNoInstance) {
			stats_.push_failures += pool_.set_emitter(r_mixer, s.handle, e) ? 0 : 1;
		}
		if (s.timer > 0.0f) {
			s.timer -= dt;
			if (s.timer <= 0.0f) {
				if (s.handle != kNoInstance) {
					stop(s);
				}
				s.timer = 0.0f;
			}
		}
		if (s.handle != kNoInstance) {
			stats_.warning_playing = uint8_t(i);
		}
	}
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
	for (WarningSlot &s : warnings_) {
		if (s.handle == p_event.handle && s.handle != kNoInstance) {
			s.handle = kNoInstance;
			++stats_.releases;
		}
	}
}

void VehicleTriggerSounds::stop_all(MixerCore &r_mixer) {
	for (Placed &p : impacts_) {
		stats_.push_failures += pool_.stop(r_mixer, p.handle) ? 0 : 1;
	}
	impacts_.clear();
	health_.clear();
	view_handle_ = kNoInstance;
	for (WarningSlot &s : warnings_) {
		stats_.push_failures += s.handle != kNoInstance && !pool_.stop(r_mixer, s.handle) ? 1 : 0;
		s = WarningSlot{};
	}
	warning_requests_.clear();
	warning_vehicle_ = UINT32_MAX;
}

}
