#include "bf3/sim/vehicles/run_over_rules.h"

#include "bf3/sim/soldier_motor.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace bf3::sim::vehicles {

namespace {

float curve_at(const Curve *p_curve, float p_x) {
	return p_curve != nullptr ? eval(*p_curve, p_x) : 0.0f;
}

}

// SOURCE: notes R16-RQ-roadkill 1-3 and checker (curves on |V.y|, |V.xz|; 0 in the exit grace or at |V.xz| <= 1e-6,
// IgnoreSoldierCollisionNormal: vertical curve at the hull speed, +1000 when approach and |V.xz| pass the threshold).
// INFERRED: V is the contact normal times the hull's speed relative to the soldier along it, and the character box
// centre is the capsule's centre of mass. Settle: a note on the contact record's direction and speed.
float run_over_contact_damage(const RunOverRule &p_rule, const ObstacleContact &p_contact,
		const SoldierCollisionCurves &p_curves, bool p_exit_grace) {
	const Vec3 &n = p_contact.normal;
	const float closing = (p_contact.velocity[0] - p_contact.soldier_velocity[0]) * n[0] +
			(p_contact.velocity[1] - p_contact.soldier_velocity[1]) * n[1] +
			(p_contact.velocity[2] - p_contact.soldier_velocity[2]) * n[2];
	const Vec3 v{ n[0] * closing, n[1] * closing, n[2] * closing };
	const float vy = std::fabs(v[1]);
	const float vh = std::sqrt(v[0] * v[0] + v[2] * v[2]);
	float damage = curve_at(p_curves.vertical, vy) + curve_at(p_curves.horizontal, vh);
	if (p_exit_grace || vh <= kRunOverEpsilon) {
		return 0.0f;
	}
	const Vec3 &u = p_contact.hull_velocity;
	const float s2 = u[0] * u[0] + u[1] * u[1] + u[2] * u[2];
	if (s2 <= kRunOverEpsilon) {
		return damage;
	}
	const float s = std::sqrt(s2);
	if (p_rule.ignore_normal) {
		damage = curve_at(p_curves.vertical, s);
	}
	const float rx = p_contact.soldier_centre[0] - p_contact.position[0];
	const float rz = p_contact.soldier_centre[2] - p_contact.position[2];
	const float r2 = rx * rx + rz * rz;
	float approach = s;
	if (r2 > kRunOverEpsilon) {
		const float r = std::sqrt(r2);
		approach = s * std::clamp((u[0] * rx + u[2] * rz) / (s * r), 0.0f, 1.0f);
	}
	if (p_rule.kill_speed != 0.0f && approach > p_rule.kill_speed && vh > p_rule.kill_speed) {
		damage += kRunOverKillDamage;
	}
	return damage;
}

// SOURCE: notes R2-A5 C4 (x CollisionDamageMultiplier, applied only strictly above CollisionDamageThreshold).
float run_over_damage(float p_damage, float p_collision_multiplier, float p_collision_threshold) {
	const float damage = p_collision_multiplier * p_damage;
	return damage > p_collision_threshold ? damage : 0.0f;
}

// SOURCE: notes R2-A5 C5 (one step's amounts added up).
// INFERRED: a hull counts once at its strongest contact, and the credit goes to the heaviest hull. Settle: a note on both.
RunOverTotal run_over_total(std::span<const ObstacleContact> p_contacts, const SoldierCollisionCurves &p_curves,
		bool p_exit_grace, const std::function<std::optional<RunOverHull>(uint32_t)> &p_hull_of) {
	struct Hull {
		uint32_t slot = 0;
		float damage = 0;
	};
	std::vector<Hull> hulls;
	for (const ObstacleContact &c : p_contacts) {
		const std::optional<RunOverHull> hull = p_hull_of(c.slot);
		if (!hull) {
			continue;
		}
		const float damage = run_over_damage(run_over_contact_damage(hull->rule, c, p_curves, p_exit_grace),
				hull->collision_multiplier, hull->collision_threshold);
		const auto seen = std::find_if(hulls.begin(), hulls.end(), [&](const Hull &h) { return h.slot == c.slot; });
		if (seen == hulls.end()) {
			hulls.push_back(Hull{ c.slot, damage });
		} else {
			seen->damage = std::max(seen->damage, damage);
		}
	}
	RunOverTotal total;
	float heaviest = 0.0f;
	for (const Hull &h : hulls) {
		total.damage += h.damage;
		if (h.damage > heaviest) {
			heaviest = h.damage;
			total.heaviest = h.slot;
		}
	}
	return total;
}
}
