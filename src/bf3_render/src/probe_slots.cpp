#include "bf3/render/probe_slots.h"

#include <cstring>

namespace bf3::render {

ProbeSlots::ProbeSlots(const ProbeField *p_field, const ProbeSlotSettings &p_settings) :
		field_(p_field), settings_(p_settings) {}

// SOURCE: notes R15-EN-object-probe P1 and checker C1: a new slot's record is all zeros and freed slots are reused.
// SOURCE: notes R17-EN-dynprobe-update U2 and its checker K1: creation sets the position, which marks the slot dirty.
ProbeSlotHandle ProbeSlots::allocate(
		const core::Vec3 &p_position, float p_radius, ProbeSlotKind p_kind, ProbeSlotBirth p_birth) {
	ProbeSlotHandle h;
	if (!free_.empty()) {
		h = free_.back();
		free_.pop_back();
	} else {
		h = ProbeSlotHandle(slots_.size());
		slots_.emplace_back();
	}
	Slot &s = slots_[h];
	s = Slot{};
	s.radius = p_radius;
	s.kind = p_kind;
	s.live = true;
	s.undrawn = p_birth == ProbeSlotBirth::FirstDraw;
	set_position(h, p_position);
	return h;
}

void ProbeSlots::release(ProbeSlotHandle p_slot) {
	if (!valid(p_slot)) {
		return;
	}
	slots_[p_slot].live = false;
	free_.push_back(p_slot);
}

// SOURCE: notes R17-EN-dynprobe-update U1 and its checker K1: the position is replaced and the slot marked dirty with
// no comparison to the old position; the radius and the cached nearest choice are kept.
void ProbeSlots::set_position(ProbeSlotHandle p_slot, const core::Vec3 &p_position) {
	if (!valid(p_slot)) {
		return;
	}
	slots_[p_slot].position = p_position;
	slots_[p_slot].dirty = true;
}

bool ProbeSlots::visible(const Slot &p_slot, std::span<const ProbeCullPlane> p_frustum) const {
	for (const ProbeCullPlane &plane : p_frustum) {
		if (core::vec::dot(plane.normal, p_slot.position) - plane.d > p_slot.radius) {
			return false;
		}
	}
	return true;
}

// SOURCE: notes R17-EN-dynprobe-update U4, U5 and its checker K2-K4: a dirty or forced slot whose sphere passes the
// frustum is re-sampled in full and cleared; a culled one stays dirty; the nearest choice is cached, not redone.
// SOURCE: notes R15-EN-object-probe P4 and checker C6: without jobs the walk resumes where it stopped and ends at 128
// queued interpolated slots; nearest copies do not count.
// SOURCE: notes R17-EN-dynprobe-update U7 and its checker K5: a projectile-family slot is made inside its first draw,
// after that frame's pass, so that draw copies the zero record, jobs or forcing alike; the next pass samples it.
// INFERRED: the first frame its sphere passes the frustum stands for its first draw. Settle: whether a culled
// projectile is drawn (notes R17-EN-dynprobe-owners Not found 2).
ProbeSlotFrame ProbeSlots::update(std::span<const ProbeCullPlane> p_frustum) {
	ProbeSlotFrame out;
	if (field_ == nullptr || !field_->on || slots_.empty()) {
		return out;
	}
	const size_t n = slots_.size();
	const size_t start = settings_.jobs ? 0 : resume_ % n;
	uint32_t queued = 0;
	for (size_t k = 0; k < n; ++k) {
		const size_t i = (start + k) % n;
		Slot &s = slots_[i];
		if (s.live && s.undrawn) {
			if (visible(s, p_frustum)) {
				s.undrawn = false;
				++out.first_drawn;
			}
			continue;
		}
		if (!s.live || (!s.dirty && !settings_.force_update)) {
			continue;
		}
		// STAND-IN: a dirty slot whose position equals its last sampled position skips re-interpolation; the probe
		// field is fixed for the level so the rows would be identical. Settle: a BF3 profile of an unmoved dirty emitter.
		if (!settings_.force_update && s.has_sampled && s.sampled_position == s.position) {
			s.dirty = false;
			++out.unchanged;
			continue;
		}
		if (!visible(s, p_frustum)) {
			++out.culled_dirty;
			continue;
		}
		ProbeRows next;
		if (s.kind == ProbeSlotKind::Nearest) {
			if (!s.cached) {
				s.nearest = nearest_authored_probe(*field_, s.position);
				s.cached = true;
			}
			next = s.nearest;
			++out.copied;
		} else {
			if (!settings_.jobs && queued == kProbeSlotsPerFrameWithoutJobs) {
				resume_ = i;
				for (size_t rest = k; rest < n; ++rest) {
					const Slot &r = slots_[(start + rest) % n];
					out.deferred += r.live && r.dirty && r.kind == ProbeSlotKind::Interpolated ? 1u : 0u;
				}
				break;
			}
			++queued;
			next = sample_probe_field(*field_, s.position).rows;
			++out.sampled;
		}
		s.sampled_position = s.position;
		s.has_sampled = true;
		if (std::memcmp(&next, &s.rows, sizeof(ProbeRows)) != 0) {
			s.rows = next;
			++s.revision;
		}
		s.dirty = false;
	}
	return out;
}

bool ProbeSlots::valid(ProbeSlotHandle p_slot) const {
	return p_slot < slots_.size() && slots_[p_slot].live;
}

const ProbeRows &ProbeSlots::rows(ProbeSlotHandle p_slot) const {
	static const ProbeRows zero{};
	return valid(p_slot) ? slots_[p_slot].rows : zero;
}

uint64_t ProbeSlots::revision(ProbeSlotHandle p_slot) const {
	return valid(p_slot) ? slots_[p_slot].revision : 0;
}

bool ProbeSlots::dirty(ProbeSlotHandle p_slot) const {
	return valid(p_slot) && slots_[p_slot].dirty;
}

bool ProbeSlots::undrawn(ProbeSlotHandle p_slot) const {
	return valid(p_slot) && slots_[p_slot].undrawn;
}

core::Vec3 ProbeSlots::position(ProbeSlotHandle p_slot) const {
	return valid(p_slot) ? slots_[p_slot].position : core::Vec3{};
}

uint32_t ProbeSlots::live() const {
	return uint32_t(slots_.size() - free_.size());
}

}
