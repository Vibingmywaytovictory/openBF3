#include "bf3/sim/weapons/weapon_sim.h"

#include "bf3/sim/collision_world.h"
#include "bf3/sim/soldier_motor.h"
#include "bf3/sim/weapons/weapon_rng.h"
#include "weapons_internal.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace bf3::sim::weapons {

namespace {

constexpr int kMaxLoopEvents = 64;
constexpr SimTime kNever = std::numeric_limits<SimTime>::max();

struct Tick_ {
	const WeaponTable &table;
	const Mechanics &mech;
	SoldierWeaponsState &st;
	const Command &cmd;
	const WeaponContext &ctx;
	uint64_t match_seed;
	WeaponTickOutput &out;
	SimTime t0;
	SimTime t1;
	WeaponInput in;
	SwayContext sway;
	uint32_t events = 0;
	bool shot = false;
};

void timed(Tick_ &r_io, SimTime p_time, uint32_t p_event, uint8_t p_slot) {
	r_io.events |= p_event;
	if (r_io.out.timed_count < kMaxTimedEventsPerTick) {
		r_io.out.timed[r_io.out.timed_count++] = TimedWeaponEvent{ p_time, p_event, p_slot };
	} else {
		++r_io.out.timed_dropped;
	}
}

bool has_ammo(const Tick_ &p_io, const WeaponSlotState &p_s, const WeaponSimDef &p_d) {
	return p_io.table.infinite_magazine || p_d.unlimited_ammo || p_s.magazine > 0;
}

bool reserve_unlimited(const WeaponSimDef &p_d) {
	return p_d.unlimited_ammo || p_d.infinite_reserve;
}

bool can_reload(const WeaponSlotState &p_s, const WeaponSimDef &p_d) {
	return p_d.reload_type != ReloadType::Unknown && p_d.magazine_capacity > 0 &&
			p_s.magazine < p_d.magazine_capacity && (p_s.reserve > 0 || reserve_unlimited(p_d));
}

const FireModeDef &mode_of(const WeaponSlotState &p_s, const WeaponSimDef &p_d) {
	return p_d.modes[p_s.mode < p_d.mode_count ? p_s.mode : 0];
}

bool is_tactical(const WeaponSlotState &p_s, const WeaponSimDef &p_d) {
	return p_d.reload_type == ReloadType::MagazineWithPossibleShorterReload && p_s.magazine > 0;
}

SimTime commit_time(const WeaponSlotState &p_s, const WeaponSimDef &p_d) {
	return p_s.phase_start + (is_tactical(p_s, p_d) ? p_d.reload_commit_tactical : p_d.reload_commit_empty);
}

void start_reload(Tick_ &r_io, uint8_t p_slot, WeaponSlotState &r_s, const WeaponSimDef &p_d, SimTime p_time) {
	r_s.phase = WeaponPhase::Reloading;
	r_s.phase_start = p_time;
	// STAND-IN: a shell reload waits ReloadDelay, then ReloadTime a shell with the round at its end, where notes R-A3 F
	// wait ReloadDelay only when empty and add each round at ReloadThreshold. Settle: R-A3 F for rtSingleBullet.
	if (p_d.reload_type == ReloadType::SingleBullet) {
		r_s.phase_end = p_time + p_d.reload_delay;
	} else {
		r_s.phase_end = p_time + (is_tactical(r_s, p_d) ? p_d.reload_tactical : p_d.reload_empty);
	}
	r_s.flags = uint8_t(r_s.flags & ~slot_flags::kReloadCommitted);
	r_s.burst_left = 0;
	sway_fire_stop(r_s.sway);
	timed(r_io, p_time, weapon_events::kReloadStarted, p_slot);
}

void commit_reload(Tick_ &r_io, uint8_t p_slot, WeaponSlotState &r_s, const WeaponSimDef &p_d, SimTime p_time) {
	int32_t target = p_d.magazine_capacity;
	if (r_io.mech.empty_reload_unchambered && p_d.reload_type == ReloadType::MagazineWithPossibleShorterReload && r_s.magazine == 0 && target > 1) {
		target -= 1;
	}
	const int32_t need = std::max(0, target - r_s.magazine);
	const int32_t take = reserve_unlimited(p_d) ? need : std::min(need, r_s.reserve);
	r_s.magazine += take;
	if (!reserve_unlimited(p_d)) {
		r_s.reserve -= take;
	}
	r_s.flags = uint8_t(r_s.flags | slot_flags::kReloadCommitted);
	timed(r_io, p_time, weapon_events::kReloadCommitted, p_slot);
}

void finish_phase(WeaponSlotState &r_s) {
	r_s.phase = WeaponPhase::Ready;
	r_s.phase_start = 0;
	r_s.phase_end = 0;
	r_s.flags = uint8_t(r_s.flags & ~(slot_flags::kReloadCommitted | slot_flags::kBoltWaitsRelease));
}

bool fire_shot(Tick_ &r_io, uint8_t p_slot, WeaponSlotState &r_s, const WeaponSimDef &p_d, SimTime p_time, float p_power) {
	if (r_io.out.shot_count >= kMaxShotsPerTick) {
		++r_io.out.refused_shots;
		return false;
	}
	if ((r_s.sway.flags & sway_flags::kTriggerHeld) == 0) {
		sway_fire_start(r_s.sway);
	}
	const float spread = r_s.sway.dispersion;
	// SOURCE: notes R-A0 (the sway reseeds with BF3's 30 Hz tick number).
	sway_shot(r_s.sway, sway_tick(p_time));

	const uint32_t index = r_io.st.next_shot_index++;
	const uint64_t seed = shot_seed(r_io.match_seed, r_io.st.player_slot, index);
	const Zoom zoom = r_io.sway.zoom;
	const Vec3 aim = shoot_direction(r_io.cmd.yaw, r_io.cmd.pitch, p_d, r_s.sway, zoom, false);
	const Vec3 dir = shoot_direction(r_io.cmd.yaw, r_io.cmd.pitch, p_d, r_s.sway, zoom, true);
	const double frac = tick_fraction(p_time);
	const DVec3 e0 = detail::to_d(r_io.ctx.eye_start);
	const DVec3 e1 = detail::to_d(r_io.ctx.eye_end);
	// INFERRED: a sub-tick shot leaves from the eye lerped across the tick, where notes R-A3 A find no sub-tick offset on
	// BF3's bullet. Settle: a note on the shot origin.
	const DVec3 eye = detail::add(e0, detail::scale(detail::sub(e1, e0), frac));
	const DVec3 origin = detail::add(eye, detail::frame_apply(detail::frame_of(detail::to_d(aim)), p_d.projectile.launch_offset));

	ShotEvent &e = r_io.out.shots[r_io.out.shot_count++];
	e = ShotEvent{};
	e.time = p_time;
	e.spawn_time = p_time + p_d.spawn_delay;
	e.seed = seed;
	e.player_slot = r_io.st.player_slot;
	e.shot_index = index;
	e.def = r_s.def;
	e.variant = r_s.variant;
	e.weapon_slot = p_slot;
	e.pellets = uint8_t(std::clamp(p_d.pellets, 1, int32_t(kMaxPellets)));
	e.origin = detail::to_f(origin);
	e.aim = aim;
	e.direction = dir;
	e.spread = spread;
	const size_t stance = std::min<size_t>(size_t(r_io.sway.stance), 2);
	e.pellet_cone = p_d.pellets > 1 ? p_d.pellet_cone[stance].min_angle : 0.0f;
	e.recoil = gameplay_recoil(p_d, r_s.sway, zoom);
	// STAND-IN: every TraceFrequency-th shot by the player's running shot index, where notes R-A3 I count
	// (MagazineCapacity - rounds in the magazine). Settle: R-A3 I.
	e.tracer = p_d.trace_frequency > 0 && (index % uint32_t(p_d.trace_frequency)) == 0;
	e.power = p_power;
	if (r_io.table.exact_aim) {

		e.direction = aim_direction(r_io.cmd.yaw, r_io.cmd.pitch, RecoilOffset{});
		e.pellet_cone = 0;
	}

	if (!r_io.table.infinite_magazine && !p_d.unlimited_ammo && r_s.magazine > 0) {
		--r_s.magazine;
	}
	r_io.events |= weapon_events::kShot;
	r_io.shot = true;
	return true;
}

enum class Action : uint8_t {
	None,
	DeployEnd,
	BoltEnd,
	Commit,
	ReloadEnd,
	ShellStart,
	ShellLoaded,
	InterruptReload,
	ReloadStart,
	Shot,
	HoldStart,
	Throw,
	FireStop
};

void process_active(Tick_ &r_io, uint8_t p_slot, WeaponSlotState &r_s, const WeaponSimDef &p_d, SimTime p_block_until, bool p_blocked) {
	const bool trigger_was = (r_s.flags & slot_flags::kTriggerDown) != 0;
	const bool press = r_io.in.fire && !trigger_was;
	const bool release = !r_io.in.fire && trigger_was;
	if (press) {
		r_s.flags = uint8_t(r_s.flags | slot_flags::kPressPending);
	}
	if (!r_io.in.fire) {
		r_s.flags = uint8_t(r_s.flags & ~slot_flags::kPressPending);
	}

	if (r_s.phase == WeaponPhase::Bolt && (r_s.flags & slot_flags::kBoltWaitsRelease) != 0 && !r_io.in.fire) {
		r_s.flags = uint8_t(r_s.flags & ~slot_flags::kBoltWaitsRelease);
		r_s.phase_start = r_io.t0;
		r_s.phase_end = r_io.t0 + p_d.bolt_cycle;
		timed(r_io, r_io.t0, weapon_events::kBoltStarted, p_slot);
	}
	if (r_s.phase == WeaponPhase::Holding && release) {
		r_s.flags = uint8_t(r_s.flags | slot_flags::kReleasePending);
	}
	if (r_io.in.fire && (p_blocked || p_block_until > r_io.t0 || r_s.phase == WeaponPhase::Deploying)) {
		r_io.events |= weapon_events::kFireBlocked;
	}
	if (press && !has_ammo(r_io, r_s, p_d) && !can_reload(r_s, p_d)) {
		r_io.events |= weapon_events::kDryFire;
	}
	const FireModeDef &mode = mode_of(r_s, p_d);
	// STAND-IN: a press starts the fire cycle on its own 60 Hz tick, where notes R-A3 A run the fire logic once per 30 Hz
	// tick. Settle: R-A3 A at 30 Hz.
	const SimTime press_ready = press ? r_io.t0 + p_d.pre_fire_delay : r_io.t0;

	SimTime now = r_io.t0;
	for (int iter = 0; iter < kMaxLoopEvents; ++iter) {
		SimTime when = kNever;
		Action act = Action::None;
		auto offer = [&](SimTime p_time, Action p_action) {
			if (p_time < when) {
				when = p_time;
				act = p_action;
			}
		};
		const bool pending = (r_s.flags & slot_flags::kPressPending) != 0;
		switch (r_s.phase) {
			case WeaponPhase::Deploying:
				offer(std::max(now, r_s.phase_end), Action::DeployEnd);
				break;
			case WeaponPhase::Bolt:
				if ((r_s.flags & slot_flags::kBoltWaitsRelease) == 0) {
					offer(std::max(now, r_s.phase_end), Action::BoltEnd);
				}
				break;
			case WeaponPhase::Reloading:
			case WeaponPhase::ReloadShell:
				if (p_d.reload_type == ReloadType::SingleBullet) {

					if (pending && r_s.magazine > 0 && !p_blocked && !r_io.in.reload) {
						offer(now, Action::InterruptReload);
					}
					offer(std::max(now, r_s.phase_end), r_s.phase == WeaponPhase::Reloading ? Action::ShellStart : Action::ShellLoaded);
				} else if ((r_s.flags & slot_flags::kReloadCommitted) == 0) {
					offer(std::max(now, commit_time(r_s, p_d)), Action::Commit);
				} else {
					offer(std::max(now, r_s.phase_end), Action::ReloadEnd);
				}
				break;
			case WeaponPhase::Holding:
				if ((r_s.flags & slot_flags::kReleasePending) != 0) {
					offer(std::max(now, r_s.hold_start + p_d.hold_delay), Action::Throw);
				} else if (p_d.hold_max_time > 0 && p_d.hold_max_time < kMaxDefTime) {
					offer(std::max({ now, r_s.hold_start + p_d.hold_max_time, r_s.hold_start + p_d.hold_delay }), Action::Throw);
				}
				break;
			case WeaponPhase::Ready: {
				const bool ammo = has_ammo(r_io, r_s, p_d);
				if ((r_s.sway.flags & sway_flags::kTriggerHeld) != 0) {
					const SimTime cycle_end = std::max(now, r_s.next_shot_time);
					const bool goes_on = !p_blocked && ammo && p_block_until <= cycle_end &&
							((mode.logic == FireLogic::Automatic && r_io.in.fire) ||
									(mode.logic == FireLogic::Burst && r_s.burst_left > 0));
					if (!goes_on && r_io.in.reload && can_reload(r_s, p_d) && r_s.burst_left == 0) {
						offer(now, Action::ReloadStart);
						break;
					}
					// SOURCE: notes R-A3 C (the fire stop comes once the interval after the cycle's last shot has run).
					offer(cycle_end, goes_on ? Action::Shot : Action::FireStop);
					break;
				}
				if (r_io.in.reload && can_reload(r_s, p_d) && r_s.burst_left == 0) {
					offer(now, Action::ReloadStart);
					break;
				}
				if (!p_blocked && ammo) {
					const SimTime ready = std::max({ now, r_s.next_shot_time, p_block_until, press_ready });
					switch (mode.logic) {
						case FireLogic::Automatic:
							if (r_io.in.fire) {
								offer(ready, Action::Shot);
							}
							break;
						case FireLogic::Burst:
							if (r_s.burst_left > 0 || pending) {
								offer(ready, Action::Shot);
							}
							break;
						case FireLogic::HoldAndRelease:
							if (pending) {
								offer(ready, Action::HoldStart);
							}
							break;
						default:
							if (pending) {
								offer(ready, Action::Shot);
							}
							break;
					}
				}
				if (!ammo && p_d.always_auto_reload && can_reload(r_s, p_d) && r_s.burst_left == 0 &&
						!(p_d.hold_off_reload_until_fire_release && r_io.in.fire)) {
					offer(std::max(now, r_s.next_shot_time), Action::ReloadStart);
				}
				break;
			}
			default:
				break;
		}
		if (act == Action::None || when >= r_io.t1) {
			break;
		}
		now = when;
		switch (act) {
			case Action::DeployEnd:
				finish_phase(r_s);
				timed(r_io, now, weapon_events::kDeployFinished, p_slot);
				break;
			case Action::BoltEnd:
				finish_phase(r_s);
				timed(r_io, now, weapon_events::kBoltFinished, p_slot);
				break;
			case Action::Commit:
				commit_reload(r_io, p_slot, r_s, p_d, now);
				break;
			case Action::ReloadEnd:
				finish_phase(r_s);
				timed(r_io, now, weapon_events::kReloadFinished, p_slot);
				break;
			case Action::ShellStart:
				if (r_s.magazine >= p_d.magazine_capacity || (r_s.reserve <= 0 && !reserve_unlimited(p_d))) {
					finish_phase(r_s);
					timed(r_io, now, weapon_events::kReloadFinished, p_slot);
				} else {
					r_s.phase = WeaponPhase::ReloadShell;
					r_s.phase_start = now;
					r_s.phase_end = now + p_d.reload_empty;
				}
				break;
			case Action::ShellLoaded:
				++r_s.magazine;
				if (!reserve_unlimited(p_d)) {
					--r_s.reserve;
				}
				timed(r_io, now, weapon_events::kShellLoaded, p_slot);
				if (r_s.magazine >= p_d.magazine_capacity || (r_s.reserve <= 0 && !reserve_unlimited(p_d))) {
					finish_phase(r_s);
					timed(r_io, now, weapon_events::kReloadFinished, p_slot);
				} else {
					r_s.phase_start = now;
					r_s.phase_end = now + p_d.reload_empty;
				}
				break;
			case Action::InterruptReload:
				finish_phase(r_s);
				timed(r_io, now, weapon_events::kReloadFinished, p_slot);
				break;
			case Action::ReloadStart:
				start_reload(r_io, p_slot, r_s, p_d, now);
				break;
			case Action::HoldStart:
				r_s.phase = WeaponPhase::Holding;
				r_s.hold_start = now;
				r_s.flags = uint8_t(r_s.flags & ~(slot_flags::kPressPending | slot_flags::kReleasePending));
				timed(r_io, now, weapon_events::kHoldStarted, p_slot);
				break;
			case Action::Throw: {
				const double held = units_to_seconds(now - r_s.hold_start);
				const float power = std::clamp(float(double(p_d.hold_min_power) + double(p_d.hold_power_per_second) * held), p_d.hold_min_power,
						p_d.hold_max_power);
				if (!fire_shot(r_io, p_slot, r_s, p_d, now, power)) {
					iter = kMaxLoopEvents;
					break;
				}
				r_s.next_shot_time = now + mode.interval;
				r_s.next_shot_carry = 0.0f;
				r_s.phase = WeaponPhase::Ready;
				r_s.flags = uint8_t(r_s.flags & ~(slot_flags::kReleasePending | slot_flags::kPressPending));
				timed(r_io, now, weapon_events::kThrown, p_slot);
				break;
			}
			case Action::Shot: {
				const float carry = now == r_s.next_shot_time && r_s.next_shot_carry > 0.0f ? r_s.next_shot_carry
																							: sway_carry_at(now);
				if (!fire_shot(r_io, p_slot, r_s, p_d, now, 1.0f)) {
					iter = kMaxLoopEvents;
					break;
				}
				const auto wait = [&](float p_seconds) {
					const SwayWait w = sway_wait(now, carry, p_seconds);
					r_s.next_shot_time = w.time;
					r_s.next_shot_carry = w.carry;
				};
				switch (mode.logic) {
					case FireLogic::Automatic:
						wait(mode.interval_seconds);
						break;
					case FireLogic::Burst:
						if (r_s.burst_left == 0) {
							r_s.burst_left = uint8_t(std::clamp(mode.bullets_per_burst, 1, int32_t(kMaxBulletsPerBurst)));
							r_s.flags = uint8_t(r_s.flags & ~slot_flags::kPressPending);
						}
						--r_s.burst_left;
						if (!has_ammo(r_io, r_s, p_d)) {
							r_s.burst_left = 0;
						}
						wait(r_s.burst_left > 0 ? mode.burst_interval_seconds : mode.interval_seconds);
						break;
					// STAND-IN: the bolt runs from the shot alongside the interval and HoldBoltActionUntilZoomRelease is not applied,
					// where notes R-A3 E start it after the interval. Settle: R-A3 E.
					case FireLogic::SingleWithBoltAction:
						wait(mode.interval_seconds);
						r_s.flags = uint8_t(r_s.flags & ~slot_flags::kPressPending);
						if (has_ammo(r_io, r_s, p_d) && p_d.bolt_cycle > 0) {
							r_s.phase = WeaponPhase::Bolt;
							if (p_d.bolt_hold_until_fire_release) {
								r_s.flags = uint8_t(r_s.flags | slot_flags::kBoltWaitsRelease);
								r_s.phase_start = now;
								r_s.phase_end = 0;
							} else {
								r_s.phase_start = now;
								r_s.phase_end = now + p_d.bolt_cycle;
								timed(r_io, now, weapon_events::kBoltStarted, p_slot);
							}
						}
						break;
					default:
						wait(mode.interval_seconds);
						r_s.flags = uint8_t(r_s.flags & ~slot_flags::kPressPending);
						break;
				}
				break;
			}
			case Action::FireStop:
				sway_fire_stop(r_s.sway);
				break;
			case Action::None:
				break;
		}
	}
}

// STAND-IN: a switch away commits an unfinished reload at once unless the ReloadLogic cancels it, where notes R-A3 F
// keep it running on the inactive weapon. Settle: a note on the switch path of rlReloadUnaffectedByWeaponSwitch.
void leave_slot(Tick_ &r_io, uint8_t p_slot, WeaponSlotState &r_s, const WeaponSimDef &p_d, SimTime p_time) {
	if (r_s.phase == WeaponPhase::Reloading || r_s.phase == WeaponPhase::ReloadShell) {
		const bool committed = (r_s.flags & slot_flags::kReloadCommitted) != 0;
		if (p_d.reload_type == ReloadType::SingleBullet) {
			timed(r_io, p_time, weapon_events::kReloadCancelled, p_slot);
		} else if (!committed && p_d.switch_cancels_reload) {
			timed(r_io, p_time, weapon_events::kReloadCancelled, p_slot);
		} else if (!committed) {
			commit_reload(r_io, p_slot, r_s, p_d, p_time);
		}
	}
	finish_phase(r_s);
	r_s.burst_left = 0;
	r_s.flags = uint8_t(r_s.flags & ~(slot_flags::kPressPending | slot_flags::kReleasePending));
	sway_fire_stop(r_s.sway);
}

void sort_timed(WeaponTickOutput &r_out) {

	for (uint8_t i = 1; i < r_out.timed_count; ++i) {
		const TimedWeaponEvent e = r_out.timed[i];
		uint8_t j = i;
		while (j > 0 && r_out.timed[j - 1].time > e.time) {
			r_out.timed[j] = r_out.timed[j - 1];
			--j;
		}
		r_out.timed[j] = e;
	}
}

}

core::Status spawn_soldier_weapons(SoldierWeaponsState &r_state, const WeaponTable &p_table,
		std::span<const uint16_t> p_loadout, uint8_t p_active, Tick p_spawn_tick, std::span<const uint8_t> p_variants) {
	if (p_loadout.size() > kMaxWeaponSlots) {
		return core::make_error("spawn_soldier_weapons: " + std::to_string(p_loadout.size()) + " slots (limit " + std::to_string(kMaxWeaponSlots) + ")");
	}
	for (const uint16_t id : p_loadout) {
		if (id != kNoWeapon && id >= p_table.defs.size()) {
			return core::make_error("spawn_soldier_weapons: def " + std::to_string(id) + " is not in the table (" + std::to_string(p_table.defs.size()) + ")");
		}
	}
	if (p_variants.size() > p_loadout.size()) {
		return core::make_error("spawn_soldier_weapons: " + std::to_string(p_variants.size()) + " variants for " +
				std::to_string(p_loadout.size()) + " slots");
	}
	for (size_t i = 0; i < p_variants.size(); ++i) {
		const uint16_t id = p_loadout[i];
		if (p_variants[i] != 0 &&
				(id == kNoWeapon || id >= p_table.variants.size() || p_variants[i] > p_table.variants[id].size())) {
			return core::make_error("spawn_soldier_weapons: slot " + std::to_string(i) + " variant " +
					std::to_string(p_variants[i]) + " is not in the table");
		}
	}
	if (p_active >= p_loadout.size() || p_loadout[p_active] == kNoWeapon) {
		return core::make_error("spawn_soldier_weapons: active slot " + std::to_string(p_active) + " holds no weapon");
	}
	const uint32_t player = r_state.player_slot;
	const uint32_t next = r_state.next_shot_index;
	r_state = SoldierWeaponsState{};
	r_state.player_slot = player;
	r_state.next_shot_index = next;
	r_state.tick = p_spawn_tick;
	r_state.active = p_active;
	for (size_t i = 0; i < p_loadout.size(); ++i) {
		WeaponSlotState &s = r_state.slots[i];
		s = WeaponSlotState{};
		s.def = p_loadout[i];
		if (s.def == kNoWeapon) {
			continue;
		}
		s.variant = i < p_variants.size() ? p_variants[i] : uint8_t(0);
		const WeaponSimDef &d = p_table.def(s.def, s.variant);
		s.phase = WeaponPhase::Ready;
		s.magazine = d.magazine_capacity;
		// STAND-IN: NumberOfMagazines x MagazineCapacity in reserve, where notes R-A3 F give (NumberOfMagazines - 1) x
		// MagazineCapacity. Settle: R-A3 F's starting ammo.
		s.reserve = d.unlimited_ammo ? 0 : d.magazines * d.magazine_capacity;
	}
	WeaponSlotState &a = r_state.slots[p_active];
	a.phase = WeaponPhase::Deploying;
	a.phase_start = tick_end(p_spawn_tick);
	a.phase_end = a.phase_start + p_table.def(a.def, a.variant).deploy_time;
	return core::Status::success();
}

// INFERRED: a seated soldier's own weapons hold their state and only their tick moves; the data gives no seated
// weapon rule. Settle: a note on a seated soldier's infantry weapons.
void hold_soldier_weapons(SoldierWeaponsState &r_state, Tick p_tick) {
	r_state.tick = p_tick;
	r_state.events = 0;
}

namespace {

const WeaponSimDef *current_def(const WeaponTable &p_table, const SoldierWeaponsState &p_state) {
	const WeaponSlotState &s = p_state.current();
	return s.def != kNoWeapon && s.def < p_table.defs.size() ? &p_table.def(s.def, s.variant) : nullptr;
}

bool support_allowed(const WeaponTable &p_table, const SoldierWeaponsState &p_state, bool p_alive) {
	const WeaponSimDef *d = current_def(p_table, p_state);
	return p_alive && p_table.supported_shooting.present && d != nullptr && d->supported_shooting;
}

void step_support(const WeaponTable &p_table, SoldierWeaponsState &r_state, const Command &p_command,
		const WeaponContext &p_context, const WeaponInput &p_in) {
	const WeaponSimDef *d = current_def(p_table, r_state);
	SupportInput in;
	in.allowed = support_allowed(p_table, r_state, p_context.alive);
	in.on_ground = p_context.on_ground;
	in.deploy_down = p_in.supported_shooting;
	// SOURCE: notes R16-WH-bipod C3 (a move input above 1e-6 on either axis, or a jump press, ends the support).
	in.moving = p_command.move_forward != 0 || p_command.move_right != 0;
	// WHY: a command's kJump bit is the press, not the held key (ClientInput sets it once per counted press and a
	// repeated command drops it, buttons::kEdgeMask).
	in.jump_pressed = (p_command.buttons & buttons::kJump) != 0;
	in.weapon_changed = p_in.select_slot < kMaxWeaponSlots && p_in.select_slot != r_state.active;
	in.pose = p_command.pose;
	in.yaw = yaw_radians(p_command.yaw);
	in.delay_stand = d != nullptr ? d->support_delay_stand : 0.0f;
	in.delay_prone = d != nullptr ? d->support_delay_prone : 0.0f;
	in.dt = kTickSeconds;
	in.probe = p_context.support_probe;
	step_supported_shooting(r_state.support, in);
}

}

bool support_probe_needed(const WeaponTable &p_table, const SoldierWeaponsState &p_state, const Command &p_command) {
	const bool down = (p_command.buttons & weapon_buttons::kSupportedShooting) != 0;
	const bool was_down = (p_state.support.flags & support_flags::kDeployDown) != 0;
	return down && !was_down && !p_state.support.wanted() && !p_state.support.supported() &&
			support_allowed(p_table, p_state, true);
}

SupportProbe weapon_support_probe(const CollisionWorld &p_world, const WeaponTable &p_table, const MotorParams &p_motor,
		const SoldierWeaponsState &p_state, const SoldierState &p_after, const Command &p_command) {
	if (p_after.mode != MoveMode::OnGround || !support_probe_needed(p_table, p_state, p_command)) {
		return {};
	}
	SupportFrame frame;
	frame.feet = p_after.position;
	frame.yaw = yaw_radians(p_command.yaw);
	// INFERRED: the probe reference is the eye height of the soldier's pose (notes R16-WH-bipod: "the gun height",
	// reference transform not identified). Settle: R16-WH-bipod's probe reference.
	frame.reference_height = eye_height(p_motor, p_after);
	frame.pose = p_after.pose;
	// INFERRED: the probe rays see what a soldier collides with. Settle: a note on the support probe's query layers.
	return probe_support(p_world, query_mask::kMovement, p_table.supported_shooting, frame);
}

void step_soldier_weapons(const WeaponTable &p_table, SoldierWeaponsState &r_state, const Command &p_command, const WeaponContext &p_context,
		uint64_t p_match_seed, WeaponTickOutput &r_out) {
	r_out.shot_count = 0;
	r_out.events = 0;
	r_out.refused_shots = 0;
	r_out.timed_count = 0;
	r_out.timed_dropped = 0;
	if (p_command.tick != r_state.tick + 1) {
		return;
	}
	Tick_ io{ p_table, p_table.mechanics, r_state, p_command, p_context, p_match_seed, r_out, tick_start(p_command.tick), tick_end(p_command.tick),
		weapon_input(p_command), p_context.sway };
	r_state.events = 0;
	step_support(p_table, r_state, p_command, p_context, io.in);
	// SOURCE: notes R16-WH-bipod E1-E2 (the sway's supported input is the supported-shooting result's supported flag).
	io.sway.supported = r_state.support.supported();

	// SOURCE: notes R16-WH-bipod E6 and R4-A3 B2 3 (a bipod still deploying blocks firing only when
	// InputConfigurationData.DisableFiringWhileDeployingBipod is set).
	bool blocked = !p_context.alive ||
			(p_table.supported_shooting.disable_firing_while_deploying && r_state.support.wanted() &&
					!r_state.support.supported());
	SimTime block_until = io.t0;
	if (p_table.mechanics.sprint_blocks_fire) {
		if (p_context.sprinting) {
			blocked = true;
			r_state.sprint_recover_until = io.t1 + p_table.sprint_recover_time;
		} else {
			block_until = std::max(io.t0, r_state.sprint_recover_until);
		}
	}
	const size_t defs = p_table.defs.size();
	auto valid = [&](const WeaponSlotState &p_s) { return p_s.def != kNoWeapon && p_s.def < defs; };
	if (starts_sway_tick(p_command.tick)) {
		for (WeaponSlotState &s : r_state.slots) {
			if (valid(s)) {
				sway_update(s.sway, p_table.def(s.def, s.variant), io.sway);
			}
		}
	}

	if (p_context.alive && r_state.active < kMaxWeaponSlots) {

		if (io.in.select_slot < kMaxWeaponSlots && io.in.select_slot != r_state.active) {
			WeaponSlotState &to = r_state.slots[io.in.select_slot];
			if (valid(to)) {
				WeaponSlotState &from = r_state.slots[r_state.active];
				const uint8_t trigger = uint8_t(from.flags & slot_flags::kTriggerDown);
				int32_t from_alt_id = -1;
				if (valid(from)) {
					const WeaponSimDef &from_def = p_table.def(from.def, from.variant);
					from_alt_id = from_def.alt_deploy_id;
					leave_slot(io, r_state.active, from, from_def, io.t0);
				}
				r_state.active = io.in.select_slot;
				to.phase = WeaponPhase::Deploying;
				to.phase_start = io.t0;
				const WeaponSimDef &to_def = p_table.def(to.def, to.variant);
				// INFERRED: R16-WH-underslung C2's passed id (AltDeployTime when it is not -1 and equals the weapon's
				// own) is the previous weapon's AltDeployId. Settle: R16-WH-underslung C2.
				const bool alt = from_alt_id != -1 && from_alt_id == to_def.alt_deploy_id;
				to.phase_end = io.t0 + (alt ? to_def.alt_deploy_time : to_def.deploy_time);
				to.burst_left = 0;
				to.flags = uint8_t((to.flags & ~(slot_flags::kTriggerDown | slot_flags::kPressPending | slot_flags::kReleasePending)) | trigger);
				timed(io, io.t0, weapon_events::kDeployStarted, r_state.active);
			} else {
				io.events |= weapon_events::kSwitchRefused;
			}
		}
		WeaponSlotState &s = r_state.slots[r_state.active];
		if (valid(s)) {
			const WeaponSimDef &d = p_table.def(s.def, s.variant);
			const uint8_t steps = fire_mode_steps(s.mode_counter, io.in.fire_mode_counter);
			if (steps > 0 && d.mode_count > 1) {
				s.mode = uint8_t((s.mode + steps) % d.mode_count);
				s.burst_left = 0;
				timed(io, io.t0, weapon_events::kFireModeChanged, r_state.active);
			}
			process_active(io, r_state.active, s, d, block_until,
					blocked || (d.locking.fire_only_when_locked && !p_context.locked));
		}
	} else if (io.in.fire) {
		io.events |= weapon_events::kFireBlocked;
	}

	for (uint8_t i = 0; i < kMaxWeaponSlots; ++i) {
		WeaponSlotState &s = r_state.slots[i];
		s.mode_counter = io.in.fire_mode_counter;
		if (!valid(s)) {
			continue;
		}
		const bool active = i == r_state.active;
		if (active) {
			s.flags = uint8_t(io.in.fire ? (s.flags | slot_flags::kTriggerDown) : (s.flags & ~slot_flags::kTriggerDown));
			s.flags = uint8_t(io.in.zoom ? (s.flags | slot_flags::kZoomWasDown) : (s.flags & ~slot_flags::kZoomWasDown));
		}
	}
	sort_timed(r_out);
	r_state.tick = p_command.tick;
	r_state.events = io.events;
	r_out.events = io.events;
}

namespace {

void hash_sway(detail::Fnv64 &r_h, const GunSwayState &p_s) {
	r_h.add(p_s.dispersion);
	r_h.add(p_s.deviation_pitch);
	r_h.add(p_s.deviation_yaw);
	r_h.add(p_s.recoil_pitch);
	r_h.add(p_s.recoil_yaw);
	r_h.add(p_s.since_shot);
	r_h.add(p_s.since_air);
	r_h.add(p_s.spring_pitch);
	r_h.add(p_s.spring_yaw);
	r_h.add(p_s.spring_pitch_rate);
	r_h.add(p_s.spring_yaw_rate);
	r_h.add(p_s.rng);
	r_h.add(p_s.last_seed);
	r_h.add(p_s.shots);
	r_h.add(p_s.flags);
}

}

uint64_t soldier_weapons_hash(const SoldierWeaponsState &p_state) {
	detail::Fnv64 h;
	h.add(p_state.tick);
	h.add(p_state.player_slot);
	h.add(p_state.next_shot_index);
	h.add(p_state.active);
	h.add(p_state.pending);
	h.add(p_state.reserved0);
	h.add(p_state.reserved1);
	h.add(p_state.events);
	h.add(p_state.sprint_recover_until);
	h.add(p_state.support.progress);
	h.add(p_state.support.point);
	h.add(p_state.support.distance);
	h.add(p_state.support.yaw_left_deg);
	h.add(p_state.support.yaw_right_deg);
	h.add(p_state.support.deploy_yaw);
	h.add(p_state.support.flags);
	h.add(p_state.support.pose);
	for (const WeaponSlotState &s : p_state.slots) {
		h.add(s.def);
		h.add(s.phase);
		h.add(s.mode);
		h.add(s.mode_counter);
		h.add(s.burst_left);
		h.add(s.flags);
		h.add(s.variant);
		h.add(s.magazine);
		h.add(s.reserve);
		h.add(s.phase_start);
		h.add(s.phase_end);
		h.add(s.next_shot_time);
		h.add(s.next_shot_carry);
		hash_sway(h, s.sway);
		h.add(s.hold_start);
	}
	return h.value();
}

SwayContext weapon_sway_context(const MotorParams &p_motor, const SoldierState &p_after, const Command &p_command) {
	SwayContext sway;
	// INFERRED: the record's stance is the target pose during a transition. Settle: a note on the stance the sway reads.
	sway.stance = Stance(std::min<uint8_t>(uint8_t(p_after.target_pose), 2));
	sway.zoom = (p_command.buttons & weapon_buttons::kZoom) != 0 ? Zoom::Zoom : Zoom::NoZoom;
	const float hs2 = p_after.velocity[0] * p_after.velocity[0] + p_after.velocity[2] * p_after.velocity[2];
	// INFERRED: a soldier sliding down a steep slope sways as one in the air. Settle: a note on the sway while Sliding.
	const bool airborne = p_after.mode == MoveMode::Jumping || p_after.mode == MoveMode::InAir ||
			p_after.mode == MoveMode::Falling || p_after.mode == MoveMode::Sliding;
	if ((p_after.flags & soldier_flags::kSprinting) != 0) {
		sway.move = SwayMove::Sprinting;
	} else if (airborne) {
		sway.move = SwayMove::Jumping;
	} else if (hs2 > kSwayMovingSpeed * kSwayMovingSpeed) {
		sway.move = SwayMove::Moving;
		// SOURCE: notes Q2 B3 c (the Moving MinAngle lerps by clamp(speed / maxSpeed, 0, 1)).
		// INFERRED: maxSpeed is the pose's walk speed. Settle: a note on the speed that divides.
		const float walk = walk_speed(p_motor, p_after);
		sway.move_fraction = walk > 0.0f ? std::min(1.0f, std::sqrt(hs2) / walk) : 1.0f;
	} else {
		sway.move = SwayMove::Base;
	}
	return sway;
}

WeaponContext make_weapon_context(const MotorParams &p_motor, const SoldierState &p_before, const SoldierState &p_after,
		const Command &p_command, float p_suppression_scale) {
	WeaponContext c;
	c.eye_start = { p_before.position[0], p_before.position[1] + eye_height(p_motor, p_before), p_before.position[2] };
	c.eye_end = { p_after.position[0], p_after.position[1] + eye_height(p_motor, p_after), p_after.position[2] };
	c.yaw = p_command.yaw;
	c.pitch = p_command.pitch;
	c.sway = weapon_sway_context(p_motor, p_after, p_command);
	c.alive = (p_after.flags & soldier_flags::kAlive) != 0 && p_after.mode != MoveMode::Dead;
	c.on_ground = p_after.mode == MoveMode::OnGround;
	c.sprinting = (p_after.flags & soldier_flags::kSprinting) != 0;
	c.sway.suppression = std::isfinite(p_suppression_scale) ? std::clamp(p_suppression_scale, 0.0f, 1.0f) : 0.0f;
	return c;
}
}
