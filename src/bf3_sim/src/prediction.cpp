#include "bf3/sim/prediction.h"

#include "bf3/sim/soldier_motor.h"

#include <algorithm>

namespace bf3::sim {

namespace {

constexpr uint32_t kMaxCatchUpSteps = 60u * kSimHz;

}

PredictionRing::PredictionRing(uint32_t p_capacity) :
		slots_(std::max<uint32_t>(p_capacity, 1u)), used_(std::max<uint32_t>(p_capacity, 1u), 0) {}

uint32_t PredictionRing::capacity() const {
	return uint32_t(slots_.size());
}

const PredictionEntry *PredictionRing::find(Tick p_tick) const {
	const size_t at = size_t(p_tick % capacity());
	if (used_[at] == 0 || slots_[at].state.tick != p_tick) {
		return nullptr;
	}
	return &slots_[at];
}

const PredictionEntry *PredictionRing::newest_at_or_below(Tick p_tick) const {
	const uint32_t n = capacity();
	for (uint32_t back = 0; back < n; ++back) {
		if (back > p_tick) {
			break;
		}
		if (const PredictionEntry *e = find(p_tick - back)) {
			return e;
		}
	}
	return nullptr;
}

void PredictionRing::put(const PredictionEntry &p_entry) {
	const size_t at = size_t(p_entry.state.tick % capacity());
	slots_[at] = p_entry;
	used_[at] = 1;
}

void PredictionRing::discard_after(Tick p_tick) {
	for (size_t i = 0; i < slots_.size(); ++i) {
		if (used_[i] != 0 && slots_[i].state.tick > p_tick) {
			used_[i] = 0;
		}
	}
}

void PredictionRing::clear() {
	std::fill(used_.begin(), used_.end(), uint8_t(0));
}

CatchUpStats catch_up(const SoldierMotor &p_motor, const SoldierState &p_base, PredictionRing &r_ring, Tick p_until) {
	return catch_up(p_motor, motor_modifiers(p_motor.params()), p_base, r_ring, p_until);
}

void seat_step(SoldierState &r_state, const Command &p_command, const Vec3 &p_seat) {
	r_state.tick = p_command.tick;
	r_state.yaw = p_command.yaw;
	r_state.pitch = p_command.pitch;
	r_state.position = p_seat;
	r_state.velocity = {};
}

CatchUpStats catch_up(const SoldierMotor &p_motor, const MotorModifiers &p_modifiers, const SoldierState &p_base,
		PredictionRing &r_ring, Tick p_until, const SeatSource *p_seats) {
	CatchUpStats stats;
	SoldierState state = p_base;

	Command prev = hold_command(p_base);
	bool base_sent = false;
	if (const PredictionEntry *e = r_ring.find(p_base.tick)) {
		prev = e->command;
		prev.tick = p_base.tick;
		base_sent = e->sent;
	}
	if (p_until <= p_base.tick) {

		r_ring.put({ prev, state, base_sent });
		return stats;
	}
	if (p_until - 1u - p_base.tick > kMaxCatchUpSteps) {
		state.tick = p_until - 1u - kMaxCatchUpSteps;
		prev = repeated_command(prev, state.tick);
		base_sent = false;
	}

	const uint32_t capacity = r_ring.capacity();
	const auto survives = [&](Tick p_tick) { return p_until - p_tick <= capacity; };
	if (survives(state.tick)) {
		r_ring.put({ prev, state, base_sent });
	}
	WeaponReplay weapon_replay(r_ring.weapons(), state);
	for (Tick t = state.tick + 1u; t < p_until; ++t) {
		const PredictionEntry *e = r_ring.find(t);
		const bool sent = e != nullptr && e->sent && e->command.tick == t;
		const Command cmd = sent ? e->command : repeated_command(prev, t);
		const SoldierState weapon_before = state;
		if (const std::optional<Vec3> seat = p_seats != nullptr ? p_seats->seat_at(t) : std::nullopt) {
			seat_step(state, cmd, *seat);
			weapon_replay.hold(cmd);
		} else {
			p_motor.step(state, cmd, p_modifiers);
			weapon_replay.step(cmd, weapon_before, state);
		}
		if (survives(t)) {
			r_ring.put({ cmd, state, sent });
		}
		prev = cmd;
		++stats.steps;
		stats.synthesized += sent ? 0u : 1u;
	}
	return stats;
}

}

#include "bf3/sim/weapons/weapon_rules.h"

namespace bf3::sim {

void PredictionRing::attach_weapons(WeaponLane *p_lane) {
	weapons_ = p_lane;
}

WeaponLane *PredictionRing::weapons() const {
	return weapons_;
}

WeaponLane::WeaponLane(uint32_t p_capacity, std::shared_ptr<const weapons::WeaponTable> p_table, const MotorParams &p_motor, uint64_t p_match_seed) :
		table_(std::move(p_table)),
		motor_(p_motor),
		match_seed_(p_match_seed),
		slots_(std::max<uint32_t>(p_capacity, 1u)),
		used_(std::max<uint32_t>(p_capacity, 1u), 0) {}

uint32_t WeaponLane::capacity() const {
	return uint32_t(slots_.size());
}

const WeaponPredictionEntry *WeaponLane::find(Tick p_tick) const {
	const size_t at = size_t(p_tick % capacity());
	if (used_[at] == 0 || slots_[at].tick != p_tick) {
		return nullptr;
	}
	return &slots_[at];
}

const WeaponPredictionEntry *WeaponLane::newest_at_or_below(Tick p_tick) const {
	const uint32_t n = capacity();
	for (uint32_t back = 0; back < n && back <= p_tick; ++back) {
		if (const WeaponPredictionEntry *e = find(p_tick - back)) {
			return e;
		}
	}
	return nullptr;
}

void WeaponLane::put(const WeaponPredictionEntry &p_entry) {
	const size_t at = size_t(p_entry.tick % capacity());
	slots_[at] = p_entry;
	slots_[at].state.tick = p_entry.tick;
	used_[at] = 1;
}

void WeaponLane::clear() {
	std::fill(used_.begin(), used_.end(), uint8_t(0));
}

WeaponPredictionEntry WeaponLane::step(const WeaponPredictionEntry &p_from, const Command &p_command, const SoldierState &p_before,
		const SoldierState &p_after) {
	WeaponPredictionEntry out = p_from;
	out.tick = p_command.tick;
	if (p_from.tick + 1u != p_command.tick) {
		++stats_.gaps;
		out.state.tick = p_command.tick > 0 ? p_command.tick - 1u : 0u;
	}
	weapons::WeaponTickOutput output;
	if (p_before.life == 0 || p_before.mode == MoveMode::Dead || table_ == nullptr) {

		out.state.tick = p_command.tick;
		out.state.events = 0;
		++stats_.dead_ticks;
	} else {
		weapons::WeaponContext context = weapons::make_weapon_context(motor_, p_before, p_after, p_command,
				weapons::suppression_scale(suppression_def_, suppression_, p_command.tick));
		// WHY: the client strips the fire button while its server-sent lock is off, so the lane steps a lock-only weapon
		// as locked.
		context.locked = true;
		if (world_ != nullptr) {
			context.support_probe =
					weapons::weapon_support_probe(*world_, *table_, motor_, out.state, p_after, p_command);
		}
		weapons::step_weapons_with_rules(*table_, out.state, p_command, context, match_seed_, p_from.spawn_tick, output);
		++stats_.steps;
		out.state.tick = p_command.tick;
	}
	if (p_command.tick > emitted_through_) {
		emitted_through_ = p_command.tick;
		++stats_.emitted_ticks;
		if (sink_ != nullptr) {
			sink_->emitted(p_command, output, out);
		}
	} else {
		++stats_.replayed_ticks;
	}
	return out;
}

WeaponPredictionEntry WeaponLane::hold(const WeaponPredictionEntry &p_from, const Command &p_command) {
	WeaponPredictionEntry out = p_from;
	out.tick = p_command.tick;
	weapons::hold_soldier_weapons(out.state, p_command.tick);
	++stats_.held_ticks;
	if (p_command.tick > emitted_through_) {
		emitted_through_ = p_command.tick;
		++stats_.emitted_ticks;
		if (sink_ != nullptr) {
			sink_->emitted(p_command, weapons::WeaponTickOutput(), out);
		}
	} else {
		++stats_.replayed_ticks;
	}
	return out;
}

void WeaponLane::set_sink(WeaponEmitSink *p_sink) {
	sink_ = p_sink;
}

void WeaponLane::set_suppression(const weapons::SuppressionDef &p_def, const weapons::SuppressionState &p_state) {
	suppression_def_ = p_def;
	suppression_ = p_state;
}

// STAND-IN: the wire carries no supported-shooting record (notes R16-WH-bipod Side replicates it), so a server
// state keeps the lane's own predicted one for that tick. Settle: the record in WeaponsWire.
void WeaponLane::put_server(WeaponPredictionEntry p_entry) {
	if (const WeaponPredictionEntry *own = find(p_entry.tick)) {
		p_entry.state.support = own->state.support;
	}
	put(p_entry);
}

void WeaponLane::set_world(const CollisionWorld *p_world) {
	world_ = p_world;
}

Tick WeaponLane::emitted_through() const {
	return emitted_through_;
}

void WeaponLane::set_emitted_through(Tick p_tick) {
	emitted_through_ = p_tick;
}

const weapons::WeaponTable &WeaponLane::table() const {
	return *table_;
}

std::shared_ptr<const weapons::WeaponTable> WeaponLane::table_ptr() const {
	return table_;
}

uint64_t WeaponLane::match_seed() const {
	return match_seed_;
}

const WeaponLaneStats &WeaponLane::stats() const {
	return stats_;
}

WeaponReplay::WeaponReplay(WeaponLane *p_lane, const SoldierState &p_base) :
		lane_(p_lane) {
	if (lane_ == nullptr) {
		return;
	}
	const WeaponPredictionEntry *e = lane_->newest_at_or_below(p_base.tick);
	if (e == nullptr) {
		return;
	}
	current_ = *e;
	if (current_.tick != p_base.tick) {

		current_.tick = p_base.tick;
		current_.state.tick = p_base.tick;
		lane_->put(current_);
	}
	active_ = true;
}

void WeaponReplay::step(const Command &p_command, const SoldierState &p_before, const SoldierState &p_after) {
	if (!active_) {
		return;
	}
	current_ = lane_->step(current_, p_command, p_before, p_after);
	lane_->put(current_);
}

void WeaponReplay::hold(const Command &p_command) {
	if (!active_) {
		return;
	}
	current_ = lane_->hold(current_, p_command);
	lane_->put(current_);
}

}
