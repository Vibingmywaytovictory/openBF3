#include "bf3/present/hit_reactions.h"

#include "bf3/core/gameplay/death_body.h"

#include <algorithm>
#include <cmath>

namespace bf3::present {

// SOURCE: notes R3-C1 TV3 (|x| <= |z|: z <= 0 is 0 and z > 0 is 3; otherwise x <= 0 is 2 and x > 0 is 1).
uint8_t hit_reaction_direction(float p_x, float p_z) {
	if (std::fabs(p_x) <= std::fabs(p_z)) {
		return p_z <= 0.0f ? uint8_t(0) : uint8_t(3);
	}
	return p_x <= 0.0f ? uint8_t(2) : uint8_t(1);
}

void HitReactions::begin_frame() {
	filled_.fill(false);
}

// SOURCE: notes R16-SM-hitreact A and its checker: a damage event that leaves health above 0 fills the binding once per
// frame per soldier, and every such event sends the hit event and advances the global counter.
// SOURCE: notes R16-RQ-impacttype 3 (only bullet hits send the hit message; explosions never do).
bool HitReactions::on_hit(uint8_t p_victim, const HitReactionInput &p_input) {
	if (!p_input.record.valid || p_input.record.kind != sim::weapons::DamageKind::Bullet ||
			!(p_input.health_after > 0.0f)) {
		++ignored_;
		return false;
	}
	HitReactionBinding &b = bindings_[p_victim];
	if (!filled_[p_victim]) {
		filled_[p_victim] = true;
		// INFERRED: the hit direction's x and z are its components along the victim's right and forward rows, the
		// frame R5-DT1 uses for the death direction. Settle: retail footage of a hit reaction from a known side.
		const core::gameplay::DeathFrame frame = core::gameplay::death_frame_of_yaw(p_input.victim_yaw);
		const core::Vec3 &d = p_input.record.direction;
		b.hit = true;
		// STAND-IN: a hit with no direction (a vehicle weapon's, whose impact the server does not match) keeps the
		// last Direction. Settle: vehicle weapon impacts in the soldiers' damage events.
		if (has_direction(p_input.record)) {
			b.direction = hit_reaction_direction(core::vec::dot(frame.right, d), core::vec::dot(frame.forward, d));
		}
		b.firing_distance = core::vec::length(core::vec::sub(p_input.event_position, p_input.victim_position));
		b.bone_type = p_input.record.bone < kHitReactionBoneLimit ? p_input.record.bone : uint8_t(0);
		// STAND-IN: a hit whose projectile has no HitReactionWeaponType on our side (a vehicle weapon's) keeps the
		// last ImpactType. Settle: vehicle weapon defs in the soldiers' damage events.
		if (p_input.record.impact != kNoHitRecordImpact) {
			b.impact_type = p_input.record.impact;
		}
		b.random_animation_index = uint8_t(counter_ % kHitReactionAnimationVariants);
	}
	++b.events;
	++counter_;
	return true;
}

void HitReactions::on_events(std::span<const PresentEvent> p_events, std::span<const PresentedSoldier> p_soldiers) {
	const auto find = [&](uint8_t p_slot) -> const PresentedSoldier * {
		for (const PresentedSoldier &s : p_soldiers) {
			if (s.slot == p_slot) {
				return &s;
			}
		}
		return nullptr;
	};
	for (const PresentEvent &e : p_events) {
		if (e.kind != PresentKind::Hit) {
			continue;
		}
		const PresentedSoldier *victim = find(e.aux);
		if (victim == nullptr) {
			++ignored_;
			continue;
		}
		HitReactionInput in;
		in.record = hit_record_of(e);
		in.health_after = float(e.extra) / 100.0f;
		in.victim_yaw = victim->yaw;
		in.victim_position = victim->position;
		// INFERRED: the event position FiringDistance measures to is the shooter's (R16-SM-hitreact's 35 m vector),
		// or the hit point when the shooter is not presented. Settle: a note on the hit message's position.
		const PresentedSoldier *shooter = find(e.slot);
		in.event_position = shooter != nullptr ? shooter->position : core::Vec3{ e.pos[0], e.pos[1], e.pos[2] };
		on_hit(e.aux, in);
	}
}

}
