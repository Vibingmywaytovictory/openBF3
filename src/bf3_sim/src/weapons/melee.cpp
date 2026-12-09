#include "bf3/sim/weapons/melee.h"

#include "bf3/core/gameplay/soldier_def.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace bf3::sim::weapons {

namespace {

constexpr float kDegToRad = 0.017453292519943295f;

Vec3 unit_or_zero(const Vec3 &p_v) {
	const float l = core::vec::length(p_v);
	return l > 0.0f ? core::vec::scale(p_v, 1.0f / l) : Vec3{};
}

}

core::Result<MeleeParams> make_melee_params(const core::gameplay::SoldierDef &p_soldier) {
	MeleeParams out;
	if (!p_soldier.melee) {
		return out;
	}
	const core::gameplay::MeleeDef &m = *p_soldier.melee;
	for (const float v : { m.trigger_delay, m.defend_window, m.kill_delay, m.end_delay, m.attack_distance,
				 m.max_height_difference, m.kill_damage }) {
		if (!std::isfinite(v) || v < 0.0f || v > 1000.0f) {
			return core::make_error("MeleeEntityCommonData: a time, distance or damage out of 0..1000");
		}
	}
	if (!std::isfinite(m.invalid_zone_deg) || m.invalid_zone_deg < 0.0f || m.invalid_zone_deg > 360.0f) {
		return core::make_error("MeleeEntityCommonData.InvalidMeleeAttackZone " + std::to_string(m.invalid_zone_deg) +
				" is outside 0..360");
	}
	out.present = true;
	out.trigger_delay = m.trigger_delay;
	out.defend_window = m.defend_window;
	out.kill_delay = m.kill_delay;
	out.end_delay = m.end_delay;
	out.invalid_zone_deg = m.invalid_zone_deg;
	out.attack_distance = m.attack_distance;
	out.max_height_difference = m.max_height_difference;
	out.kill_damage = m.kill_damage;
	out.enable_abort = m.enable_abort;
	return out;
}

// SOURCE: notes R3-A8 A1 b-e (the attacker on ground and not prone, the victim on ground, other team and alive, within
// MeleeAttackDistance of the attacker's feet, and in front of the attacker within the facing cosine).
bool takedown_candidate(const MeleeParams &p_params, const MeleeSoldier &p_attacker, const MeleeSoldier &p_victim) {
	if (!p_params.present || !p_attacker.alive || !p_victim.alive || !p_attacker.on_ground || p_attacker.prone ||
			!p_victim.on_ground || p_attacker.team == p_victim.team) {
		return false;
	}
	const Vec3 d = core::vec::sub(p_victim.feet, p_attacker.feet);
	if (core::vec::length(d) > p_params.attack_distance) {
		return false;
	}
	return core::vec::dot(unit_or_zero(d), unit_or_zero(p_attacker.forward)) >= kMeleeFacingCos;
}

// SOURCE: notes R3-A8 A2 b-c (outside the victim's front sector of InvalidMeleeAttackZone degrees, and within
// MaxAttackHeightDifference), checked once the candidate's clear ray has come back.
bool takedown_resolves(const MeleeParams &p_params, const MeleeSoldier &p_attacker, const MeleeSoldier &p_victim) {
	const Vec3 d = unit_or_zero(core::vec::sub(p_victim.feet, p_attacker.feet));
	const float front = -std::cos(0.5f * p_params.invalid_zone_deg * kDegToRad);
	return core::vec::dot(d, unit_or_zero(p_victim.forward)) >= front &&
			std::fabs(p_victim.feet.y - p_attacker.feet.y) <= p_params.max_height_difference;
}

// SOURCE: notes R3-A8 B3 (the victim's bounding-box centre within MeleeAttackDistance + 0.5 m of the weapon point; no
// angle or height test on the server).
bool takedown_in_server_range(
		const MeleeParams &p_params, const Vec3 &p_weapon_point, const Vec3 &p_victim_box_centre) {
	const float r = p_params.attack_distance + kMeleeServerRangeSlack;
	const Vec3 d = core::vec::sub(p_victim_box_centre, p_weapon_point);
	return core::vec::dot(d, d) <= r * r;
}

// SOURCE: notes R3-A8 D (t grows by the tick, the states step while their time is passed, the kill at T2, the end at
// E, and an abort before the kill when a participant is no longer alive).
MeleeStep step_melee_action(
		MeleeAction &r_action, const MeleeParams &p_params, float p_dt, bool p_attacker_alive, bool p_victim_alive) {
	MeleeStep out;
	const float t0 = p_params.trigger_delay;
	const float t1 = t0 + p_params.defend_window;
	const float t2 = t1 + p_params.kill_delay;
	const float end = t2 + p_params.end_delay;
	r_action.t += p_dt;
	for (;;) {
		if (r_action.state == melee_state::kStarted && r_action.t > t0) {
			r_action.state = melee_state::kTriggered;
			out.triggered = true;
		} else if (r_action.state == melee_state::kTriggered && r_action.t > t1) {
			r_action.state = melee_state::kDefended;
		} else if (r_action.state == melee_state::kDefended && r_action.t > t2) {
			r_action.state = melee_state::kKilled;
			out.kill = true;
		} else if (r_action.state == melee_state::kKilled && r_action.t > end) {
			out.ended = true;
			return out;
		} else {
			break;
		}
	}
	out.sequence_time = std::max(0.0f, r_action.t - t0);
	if (r_action.state != melee_state::kKilled && p_params.enable_abort && (!p_attacker_alive || !p_victim_alive)) {
		out.aborted = true;
		out.kill = false;
		out.sequence_time = -1;
	}
	return out;
}

// SOURCE: notes R3-A8 C1 (the slash reaches TimeToLive x |Shot.InitialSpeed|).
float slash_radius(float p_time_to_live, const Vec3 &p_initial_speed) {
	return p_time_to_live * core::vec::length(p_initial_speed);
}

// SOURCE: notes R3-A8 C2-C4 (other-team candidates in query order, the box centre within the radius and the 60 degree
// cone, the first whose ray reaches it).
std::optional<uint32_t> slash_victim(const Vec3 &p_weapon_point, const Vec3 &p_forward, float p_radius, uint8_t p_team,
		std::span<const SlashCandidate> p_candidates, const SlashRayReaches &p_reaches) {
	const Vec3 f = unit_or_zero(p_forward);
	for (const SlashCandidate &c : p_candidates) {
		if (c.team == p_team) {
			continue;
		}
		const Vec3 d = core::vec::sub(c.box_centre, p_weapon_point);
		const float l2 = core::vec::dot(d, d);
		if (l2 > p_radius * p_radius || l2 <= 0.0f) {
			continue;
		}
		if (core::vec::dot(f, d) / std::sqrt(l2) < kMeleeSlashConeCos) {
			continue;
		}
		if (p_reaches(c.id, p_weapon_point, c.box_centre)) {
			return c.id;
		}
	}
	return std::nullopt;
}

}
