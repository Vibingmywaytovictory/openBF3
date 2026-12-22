#include "bf3/host/sound_entity_logic.h"

#include <algorithm>

namespace bf3::host {

SoundEntityHandle::SoundEntityHandle(const core::audio::SoundEntityAsset &p_asset, std::unique_ptr<SoundEntityBackend> p_backend) :
		looping_(p_asset.patch.looping), start_event_(p_asset.patch.default_start_event), stop_event_(p_asset.patch.default_stop_event),
		backend_(std::move(p_backend)) {}

bool SoundEntityHandle::process_event(uint32_t p_hash) {
	if (p_hash == start_event_) {
		start_pending_ = true;
		if (backend_ == nullptr) {
			inactive_ = false;
		} else {
			backend_->set_play_state(true);
		}
		return true;
	}
	if (p_hash == stop_event_) {
		start_pending_ = false;
		if (backend_ == nullptr) {
			inactive_ = true;
		} else {
			backend_->set_play_state(false);
		}
		return true;
	}
	return backend_ != nullptr && backend_->process_event(p_hash);
}

bool SoundEntityHandle::is_active() const {
	if (inactive_) {
		return false;
	}
	if (backend_ == nullptr) {
		return true;
	}
	return backend_->is_active();
}

void SoundEntityHandle::set_default_event(uint32_t p_hash) {
	default_event_ = p_hash;
	if (backend_ != nullptr) {
		backend_->set_default_event(p_hash);
	}
}

void SoundEntityHandle::reset_play_state(bool p_suspended) {
	if (!p_suspended) {
		start_pending_ = true;
		inactive_ = false;
	} else {
		start_pending_ = false;
		inactive_ = true;
	}
	if (backend_ != nullptr) {
		backend_->reset_play_state(p_suspended);
	}
}

void SoundEntityHandle::update(const SoundEntityUpdate &p_update) {
	if (backend_ != nullptr) {
		backend_->update(p_update);
	}
}

std::vector<uint32_t> SoundEntityHandle::take_events() {
	std::vector<uint32_t> out;
	if (backend_ == nullptr) {
		return out;
	}
	out = backend_->take_events();
	element_events_.insert(element_events_.end(), out.begin(), out.end());
	return out;
}

void SoundEntityHandle::release() {
	if (backend_ != nullptr) {
		backend_->release();
	}
}

void SoundEntityRuntime::init(std::vector<Entry> p_entries, SoundEntityAudioSystem *p_audio) {
	entities_.clear();
	audio_ = p_audio;
	stats_ = SoundEntityStats{};
	stats_.entities = static_cast<uint32_t>(p_entries.size());
	entities_.reserve(p_entries.size());
	for (Entry &e : p_entries) {
		State s;
		s.entry = std::move(e);
		entities_.push_back(std::move(s));
	}
	std::sort(entities_.begin(), entities_.end(), [](const State &a, const State &b) { return a.entry.node < b.entry.node; });
}

void SoundEntityRuntime::reset() {
	for (State &s : entities_) {
		if (s.handle) {
			s.handle->release();
			s.handle.reset();
		}
		s = State{};
		s.entry = {};
	}
	entities_.clear();
	audio_ = nullptr;
	stats_ = SoundEntityStats{};
}

SoundEntityRuntime::State *SoundEntityRuntime::find(uint32_t p_node) {
	const auto it = std::lower_bound(entities_.begin(), entities_.end(), p_node,
			[](const State &a, uint32_t b) { return a.entry.node < b; });
	return it != entities_.end() && it->entry.node == p_node ? &*it : nullptr;
}

const SoundEntityRuntime::State *SoundEntityRuntime::find(uint32_t p_node) const {
	const auto it = std::lower_bound(entities_.begin(), entities_.end(), p_node,
			[](const State &a, uint32_t b) { return a.entry.node < b; });
	return it != entities_.end() && it->entry.node == p_node ? &*it : nullptr;
}

void SoundEntityRuntime::emit(uint32_t p_node, int32_t p_port) {
	++stats_.outputs;
	if (p_port == kSoundEntityEventBuffered) {
		++stats_.buffered_raised;
	} else if (p_port == kSoundEntityEventActive) {
		++stats_.active_raised;
	} else if (p_port == kSoundEntityEventAborted) {
		++stats_.aborted_raised;
	}
	if (raise) {
		raise(p_node, p_port);
	}
}

SoundEntityUpdate SoundEntityRuntime::update_for(const State &p_state, float p_dt) const {
	SoundEntityUpdate out;
	out.transform = p_state.entry.transform;
	out.position = core::Vec3{ out.transform[9], out.transform[10], out.transform[11] };
	out.dt = p_dt;
	if (p_dt > 0.0f && p_state.has_previous) {
		out.velocity = core::Vec3{ (out.position.x - p_state.previous_position.x) / p_dt,
			(out.position.y - p_state.previous_position.y) / p_dt, (out.position.z - p_state.previous_position.z) / p_dt };
	}
	return out;
}

bool SoundEntityRuntime::create_handle(State &r_state) {
	if (!r_state.entry.asset.valid || audio_ == nullptr || !audio_->available()) {
		return false;
	}
	const SoundEntityUpdate initial = update_for(r_state, 0.0f);
	SoundEntityBackendResult made = audio_->make_backend(r_state.entry.asset, initial);
	if (!made.created) {
		++stats_.creation_failures;
		return false;
	}
	r_state.handle.emplace(r_state.entry.asset, std::move(made.backend));
	if (r_state.handle->has_backend()) {
		r_state.handle->update(initial);
	}
	if (r_state.default_value != -1) {
		r_state.handle->set_default_event(static_cast<uint32_t>(r_state.default_value));
	}
	r_state.last_default = r_state.default_value;
	r_state.previous_position = initial.position;
	r_state.has_previous = true;
	if (audible && !audible(r_state.entry.node)) {
		r_state.pending = true;
	}
	++stats_.handles_created;
	return true;
}

void SoundEntityRuntime::start() {
	for (State &s : entities_) {
		if (!s.entry.play_on_creation || !s.entry.asset.valid) {
			continue;
		}
		if (!create_handle(s)) {
			if (audio_ != nullptr && audio_->available()) {
				emit(s.entry.node, kSoundEntityEventActive);
				emit(s.entry.node, kSoundEntityEventAborted);
			}
			continue;
		}
		s.handle->reset_play_state(false);
		if (s.handle->is_active()) {
			emit(s.entry.node, kSoundEntityEventActive);
		}
	}
}

void SoundEntityRuntime::event(uint32_t p_node, uint32_t p_event_hash) {
	State *s = find(p_node);
	if (s == nullptr) {
		return;
	}
	++stats_.events;
	bool attempted = false;
	const bool before = s->handle ? s->handle->is_active() : false;
	if (!s->handle && s->entry.asset.valid && audio_ != nullptr && audio_->available()) {
		attempted = true;
		(void)create_handle(*s);
	}
	if (s->handle) {
		s->handle->process_event(p_event_hash);
		if (s->handle->is_active() && !before) {
			emit(p_node, kSoundEntityEventActive);
		}
	} else if (attempted) {
		emit(p_node, kSoundEntityEventActive);
		emit(p_node, kSoundEntityEventAborted);
	}
	if (p_event_hash == static_cast<uint32_t>(kSoundEntityEventBuffer)) {
		s->timer = 5.0f;
		s->buffered_flag = false;
	}
}

void SoundEntityRuntime::set_transform(uint32_t p_node, const std::array<float, 12> &p_transform) {
	if (State *s = find(p_node)) {
		s->entry.transform = p_transform;
	}
}

void SoundEntityRuntime::set_default_event_value(uint32_t p_node, int64_t p_value) {
	if (State *s = find(p_node)) {
		s->default_value = p_value;
	}
}

void SoundEntityRuntime::tick(float p_dt) {
	const float dt = p_dt > 0.0f ? p_dt : 0.0f;
	for (State &s : entities_) {
		if (!s.handle) {
			continue;
		}
		const float old = s.timer;
		s.timer = std::max(s.timer - dt, -1.0f);
		if (old > 0.0f && s.timer <= 0.0f && !s.buffered_flag) {
			s.buffered_flag = true;
			emit(s.entry.node, kSoundEntityEventBuffered);
		}
		if (s.default_value != s.last_default && s.default_value != -1) {
			s.handle->set_default_event(static_cast<uint32_t>(s.default_value));
			s.last_default = s.default_value;
		}
		const SoundEntityUpdate upd = update_for(s, dt);
		s.handle->update(upd);
		s.previous_position = upd.position;
		s.has_previous = true;
		if (!s.handle->is_active()) {
			s.pending = false;
			s.handle->release();
			s.handle.reset();
			++stats_.releases;
			emit(s.entry.node, kSoundEntityEventAborted);
			continue;
		}
		for (const uint32_t ev : s.handle->take_events()) {
			emit(s.entry.node, static_cast<int32_t>(ev));
			if (ev == static_cast<uint32_t>(kSoundEntityEventBuffered)) {
				s.buffered_flag = true;
			}
		}
	}
}

bool SoundEntityRuntime::handle_exists(uint32_t p_node) const {
	const State *s = find(p_node);
	return s != nullptr && s->handle.has_value();
}

float SoundEntityRuntime::timer_of(uint32_t p_node) const {
	const State *s = find(p_node);
	return s != nullptr ? s->timer : -1.0f;
}

bool SoundEntityRuntime::buffered_flag_of(uint32_t p_node) const {
	const State *s = find(p_node);
	return s != nullptr && s->buffered_flag;
}

bool SoundEntityRuntime::pending_of(uint32_t p_node) const {
	const State *s = find(p_node);
	return s != nullptr && s->pending;
}

const SoundEntityHandle *SoundEntityRuntime::handle_of(uint32_t p_node) const {
	const State *s = find(p_node);
	return s != nullptr && s->handle ? &*s->handle : nullptr;
}

}
