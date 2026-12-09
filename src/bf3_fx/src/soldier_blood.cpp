#include "bf3/fx/soldier_blood.h"

#include "bf3/sim/weapons/weapon_rng.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace bf3::fx {

namespace {

const present::PresentedSoldier *presented(std::span<const present::PresentedSoldier> p_soldiers, uint8_t p_slot) {
	for (const present::PresentedSoldier &s : p_soldiers) {
		if (s.slot == p_slot) {
			return &s;
		}
	}
	return nullptr;
}

// STAND-IN: the decal's random size and rotation draw from a seed of the victim's slot and death count, where the
// decal system's draw was not traced (notes R16-SM-blood). Settle: a note on the decal system's random draw.
uint64_t blood_seed(uint8_t p_slot, uint32_t p_deaths, uint32_t p_kind) {
	return trigger_seed(sim::weapons::splitmix64((uint64_t(p_slot) << 40) | (uint64_t(p_deaths) << 8) | p_kind),
			TriggerPurpose::Decal, p_kind);
}

}

SoldierBlood::SoldierBlood(core::gameplay::SoldierDecalDef p_def) : def_(std::move(p_def)) {}

// SOURCE: notes R16-SM-blood B (on the put-down message: a ray from the hit point p to p + SplashRayLength x d that
// ignores the own body; on a hit, the splash decal 0.01 m back along the ray, oriented by the hit normal).
// INFERRED: d is the unit travel direction of the killing hit (R16-SM-blood: the message's direction, not
// normalised). Settle: a note on the direction the put-down message carries.
void SoldierBlood::splash(uint8_t p_victim, Soldier &r_soldier, const BloodRay &p_ray, std::vector<DecalCue> &r_out) {
	const Vec3 d = r_soldier.hit_direction;
	if (!r_soldier.has_hit || !(core::vec::dot(d, d) > kSplashMinDirectionSq) || !(d.y >= kSplashMinDirectionY) ||
			def_.splash_decal.empty()) {
		++stats_.splash_refused;
		return;
	}
	const Vec3 from = r_soldier.hit_position;
	const Vec3 to = core::vec::add(from, core::vec::scale(d, def_.splash_ray_length));
	const std::optional<BloodRayHit> hit = p_ray ? p_ray(from, to) : std::nullopt;
	if (!hit) {
		++stats_.splash_misses;
		return;
	}
	const float len = core::vec::length(d);
	const Vec3 back = core::vec::scale(d, -kSplashPullBack / len);
	DecalCue c;
	c.decal = def_.splash_decal;
	c.transform = effect_frame(core::vec::add(hit->position, back), hit->normal, { 0, 1, 0 });
	c.seed = blood_seed(p_victim, r_soldier.deaths, 1);
	r_out.push_back(c);
	++stats_.splashes;
}

// INFERRED: our Death event is both the put-down (incapable) and the killed message, a Revive the revive message and a
// Spawn the component's creation. Settle: a note on when the killed message follows a man-down.
void SoldierBlood::on_events(std::span<const present::PresentEvent> p_events,
		std::span<const present::PresentedSoldier> p_soldiers, const BloodRay &p_ray, std::vector<DecalCue> &r_out) {
	for (const present::PresentEvent &e : p_events) {
		switch (e.kind) {
			case present::PresentKind::Spawn:
				soldiers_[e.slot] = Soldier{};
				break;
			case present::PresentKind::Hit: {
				const present::HitRecord r = present::hit_record_of(e);
				Soldier &s = soldiers_[e.aux];
				// INFERRED: p is our hit's point, which for a blast is the detonation's. Settle: a note on the position
				// the put-down message carries for an explosion.
				s.has_hit = r.valid;
				s.hit_shooter = e.slot;
				s.hit_shot = e.id;
				s.hit_position = Vec3{ e.pos[0], e.pos[1], e.pos[2] };
				s.hit_direction = r.direction;
				break;
			}
			case present::PresentKind::Death: {
				Soldier &s = soldiers_[e.aux];
				++s.deaths;
				s.has_hit = s.has_hit && s.hit_shooter == e.slot && s.hit_shot == e.id;
				s.incapable = true;
				s.killed = true;
				if (const present::PresentedSoldier *p = presented(p_soldiers, e.aux)) {
					s.reference = p->position;
					s.has_reference = true;
				}
				splash(e.aux, s, p_ray, r_out);
				s.has_hit = false;
				break;
			}
			case present::PresentKind::Revive: {
				Soldier &s = soldiers_[e.aux];
				s.timer = kPoolDelaySeconds;
				s.incapable = false;
				s.killed = false;
				++stats_.revived;
				break;
			}
			default:
				break;
		}
	}
}

// SOURCE: notes R16-SM-blood C (the timer counts down while either mark is set, floored at 0; at 0 with the killed mark
// a ray straight down from the reference + PoolRayYOffset, PoolRayLength long, places the pool and clears both marks).
// INFERRED: the reference is the presented soldier's position while he is presented, else his position at death.
// Settle: a note on the soldier reference point.
void SoldierBlood::step(float p_dt, std::span<const present::PresentedSoldier> p_soldiers, const BloodRay &p_ray,
		std::vector<DecalCue> &r_out) {
	const float dt = std::isfinite(p_dt) ? std::max(p_dt, 0.0f) : 0.0f;
	for (size_t slot = 0; slot < soldiers_.size(); ++slot) {
		Soldier &s = soldiers_[slot];
		if (!s.incapable && !s.killed) {
			continue;
		}
		s.timer = std::max(s.timer - dt, 0.0f);
		if (s.timer > 0.0f || !s.killed) {
			continue;
		}
		s.incapable = false;
		s.killed = false;
		if (const present::PresentedSoldier *p = presented(p_soldiers, uint8_t(slot))) {
			s.reference = p->position;
			s.has_reference = true;
		}
		if (!s.has_reference || def_.pool_decal.empty()) {
			++stats_.pool_misses;
			continue;
		}
		const Vec3 from = core::vec::add(s.reference, Vec3{ 0.0f, def_.pool_ray_y_offset, 0.0f });
		const Vec3 to = core::vec::add(from, Vec3{ 0.0f, -def_.pool_ray_length, 0.0f });
		const std::optional<BloodRayHit> hit = p_ray ? p_ray(from, to) : std::nullopt;
		if (!hit) {
			++stats_.pool_misses;
			continue;
		}
		DecalCue c;
		c.decal = def_.pool_decal;
		c.transform = effect_frame(hit->position, hit->normal, { 0, 0, 1 });
		c.seed = blood_seed(uint8_t(slot), s.deaths, 2);
		r_out.push_back(c);
		++stats_.pools;
	}
}

}
