#include "server_melee.h"

#include <algorithm>
#include <cmath>

namespace bf3::host {

namespace sw = sim::weapons;

namespace {

bool soldier_alive(const sim::SoldierState &p_s) {
	return (p_s.flags & sim::soldier_flags::kAlive) != 0 && p_s.mode != sim::MoveMode::Dead && p_s.life != 0;
}

RewoundSoldier present_view(const sim::SoldierState &p_s) {
	return { p_s.position, sim::yaw_radians(p_s.yaw), p_s.pose };
}

sw::MeleeSoldier melee_soldier(const sim::SoldierState &p_s, const RewoundSoldier &p_view, uint8_t p_team) {
	sw::MeleeSoldier out;
	out.feet = p_view.feet;
	out.forward = { std::sin(p_view.yaw), 0.0f, std::cos(p_view.yaw) };
	out.team = p_team;
	out.alive = soldier_alive(p_s);
	// INFERRED: R3-A8 A1b's on-ground character physics state is the OnGround move mode (notes R-B numbering), so a
	// soldier climbing, sliding, under a canopy or in a vault is not on ground. Settle: R3-A8's "state 0 = on ground".
	out.on_ground = p_s.mode == sim::MoveMode::OnGround;
	out.prone = p_view.pose == sim::Pose::Prone;
	return out;
}

uint8_t team_of(std::span<const uint8_t> p_teams, uint32_t p_slot) {
	return p_slot < p_teams.size() ? p_teams[p_slot] : 0;
}

}

bool ServerMelee::handles(const sw::WeaponSimDef &p_def) {
	return p_def.melee_canned_animation || p_def.melee_sphere_damage;
}

void ServerMelee::queue(const sw::ShotEvent &p_shot) {
	queued_.push_back(p_shot);
}

// SOURCE: notes R3-A8 B3 and C3 (the victim's transform is the lag-compensated one when the rewind history has it,
// else the current one).
// INFERRED: the rewind time is the knife round's time. Settle: R3-A8 B3's rewind time (not re-checked).
RewoundSoldier ServerMelee::victim_view(
		const sw::ShotEvent &p_shot, uint32_t p_victim, const sim::SoldierState &p_present) const {
	if (rewind_ != nullptr && p_shot.player_slot < net::kMaxSlots && p_victim < net::kMaxSlots) {
		if (const std::optional<RewoundSoldier> r = rewind_->rewound_soldier(
					uint8_t(p_shot.player_slot), p_shot.shot_index, p_shot.time, uint8_t(p_victim))) {
			return *r;
		}
	}
	return present_view(p_present);
}

bool ServerMelee::in_melee(uint32_t p_slot) const {
	return std::any_of(actions_.begin(), actions_.end(),
			[&](const ServerMeleeAction &a) { return a.attacker == p_slot || a.victim == p_slot; });
}

// INFERRED: the server picks the takedown target itself by the client's rule (notes R3-A8 A) on the victim as the
// attacker saw it, since how the client's target reaches the server is not found. Settle: R16-WH-melee's hand-over.
bool ServerMelee::start_takedown(const sw::ShotEvent &p_shot, std::span<const sim::SoldierState> p_states,
		std::span<const uint8_t> p_teams, const sim::MotorParams &p_motor, const sim::CollisionWorld &p_world,
		const sw::Mechanics &p_mechanics) {
	const uint32_t a = p_shot.player_slot;
	if (a >= p_states.size() || in_melee(a)) {
		return false;
	}
	const sw::MeleeSoldier attacker = melee_soldier(p_states[a], present_view(p_states[a]), team_of(p_teams, a));
	uint32_t rays = 0;
	for (uint32_t v = 0; v < p_states.size() && rays < sw::kMeleeRaysPerUpdate; ++v) {
		// SOURCE: notes R3-A8 B5 (an immortal victim refuses the takedown's start).
		// INFERRED: immortal is the spawn protection that refuses damage (notes R2-A5 A2). Settle: R2-A5 A2's label.
		if (v == a || in_melee(v) || sw::spawn_immortal(p_states[v], p_mechanics)) {
			continue;
		}
		const RewoundSoldier seen = victim_view(p_shot, v, p_states[v]);
		const sw::MeleeSoldier victim = melee_soldier(p_states[v], seen, team_of(p_teams, v));
		if (!sw::takedown_candidate(params_, attacker, victim)) {
			continue;
		}
		++rays;
		const sim::Vec3 from{ attacker.feet.x, attacker.feet.y + sw::kMeleeRayLift, attacker.feet.z };
		const sim::Vec3 to{ victim.feet.x, victim.feet.y + sw::kMeleeRayLift, victim.feet.z };
		if (p_world.ray_any(from, core::vec::sub(to, from), sim::query_mask::kProjectile) ||
				!sw::takedown_resolves(params_, attacker, victim) ||
				!sw::takedown_in_server_range(
						params_, p_shot.origin, sim::soldier_box_centre(p_motor, seen.feet, seen.pose))) {
			continue;
		}
		actions_.push_back(ServerMeleeAction{ a, v, p_shot.def, {} });
		++stats_.takedowns;
		return true;
	}
	return false;
}

void ServerMelee::step(sim::Tick p_tick, std::span<const sim::SoldierState> p_states, std::span<const uint8_t> p_teams,
		const sim::MotorParams &p_motor, const sim::CollisionWorld &p_world, const sw::WeaponTable &p_table,
		std::vector<sw::DamageEvent> &r_damage, std::vector<sw::ShotEvent> &r_fire) {
	const sw::SimTime now = sw::tick_start(p_tick);
	for (size_t i = 0; i < actions_.size();) {
		ServerMeleeAction &m = actions_[i];
		const bool attacker_alive = m.attacker < p_states.size() && soldier_alive(p_states[m.attacker]);
		const bool victim_alive = m.victim < p_states.size() && soldier_alive(p_states[m.victim]);
		const sw::MeleeStep s =
				sw::step_melee_action(m.action, params_, sim::kTickSeconds, attacker_alive, victim_alive);
		if (s.kill && victim_alive) {
			sw::DamageEvent e;
			e.time = now;
			e.attacker_slot = m.attacker;
			e.target = m.victim;
			e.def = m.def;
			e.kind = sw::DamageKind::Direct;
			// SOURCE: notes R3-A8 D (the kill deals the victim's health plus KillDamage).
			e.base = p_states[m.victim].health + params_.kill_damage;
			e.amount = e.base;
			r_damage.push_back(e);
			++stats_.takedown_kills;
		}
		if (s.aborted) {
			++stats_.takedown_aborts;
		}
		if (s.ended || s.aborted) {
			actions_.erase(actions_.begin() + std::ptrdiff_t(i));
		} else {
			++i;
		}
	}
	for (const sw::ShotEvent &shot : queued_) {
		if (shot.def >= p_table.defs.size()) {
			continue;
		}
		const sw::WeaponSimDef &d = p_table.def(shot.def, shot.variant);
		// SOURCE: notes R3-A8 B5-B6 (a soldier in a melee action neither starts another nor slashes).
		if (in_melee(shot.player_slot)) {
			continue;
		}
		if (d.melee_canned_animation && start_takedown(shot, p_states, p_teams, p_motor, p_world, p_table.mechanics)) {
			continue;
		}
		if (!d.melee_sphere_damage) {
			r_fire.push_back(shot);
			continue;
		}
		const float radius =
				sw::slash_radius(float(sw::units_to_seconds(d.projectile.time_to_live)), d.projectile.launch_velocity);
		std::vector<sw::SlashCandidate> candidates;
		for (uint32_t v = 0; v < p_states.size(); ++v) {
			if (v != shot.player_slot && soldier_alive(p_states[v])) {
				const RewoundSoldier seen = victim_view(shot, v, p_states[v]);
				candidates.push_back(sw::SlashCandidate{
						v, team_of(p_teams, v), sim::soldier_box_centre(p_motor, seen.feet, seen.pose) });
			}
		}
		const std::optional<uint32_t> victim =
				sw::slash_victim(shot.origin, shot.aim, radius, team_of(p_teams, shot.player_slot), candidates,
						[&](uint32_t, const sim::Vec3 &p_from, const sim::Vec3 &p_to) {
							return !p_world.ray_any(p_from, core::vec::sub(p_to, p_from), sim::query_mask::kProjectile);
						});
		if (!victim) {
			++stats_.slash_misses;
			r_fire.push_back(shot);
			continue;
		}
		sw::DamageEvent e;
		e.time = shot.time;
		e.attacker_slot = shot.player_slot;
		e.target = *victim;
		e.shot_index = shot.shot_index;
		e.def = shot.def;
		e.kind = sw::DamageKind::Bullet;
		// INFERRED: the slash hits the body zone; R16-WH-melee leaves the knife's per-part relation multipliers open.
		// Settle: R16-WH-melee's MaterialPair relation multipliers.
		e.zone = sw::HitZone::Body;
		const auto hit = std::find_if(
				candidates.begin(), candidates.end(), [&](const sw::SlashCandidate &p_c) { return p_c.id == *victim; });
		e.distance = core::vec::length(core::vec::sub(hit->box_centre, shot.origin));
		e.base = float(sw::zone_damage(d.projectile, e.zone, e.distance, p_table.mechanics));
		e.amount = e.base;
		r_damage.push_back(e);
		++stats_.slashes;
	}
	queued_.clear();
}

}
