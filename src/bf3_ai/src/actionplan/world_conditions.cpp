// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ the BAPCon conditions of the world, the objects, the sensed
// record and the aim (AllowFire to TriggerableActive, but the weapon ones) .cpp @c47317b
#include "bf3/ai/actionplan/world_conditions.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/weapon_conditions.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"
#include "bf3/ai/strategic/strategic_object.h"

#include "bf3/core/math.h"

#include <cmath>
#include <vector>

namespace bf3::ai {

namespace {

namespace vec = core::vec;

float gravity_of(const PlanBot &p_bot) {
	return p_bot.world() != nullptr ? p_bot.world()->gravity() : 0.0f;
}

void load_aimer(Aimer &r_aimer, const WeaponInfo &p_weapon, const PlanBot &p_bot) {
	r_aimer.drag = p_weapon.drag();
	r_aimer.speed = p_weapon.exit_velocity();
	r_aimer.gravity = float(double(gravity_of(p_bot)) * double(p_weapon.gravity_modifier()));
}

std::vector<const Information *> side_soldiers(const PlanBot &p_bot) {
	std::vector<const Information *> out;
	if (p_bot.world() == nullptr) {
		return out;
	}
	std::vector<uint32_t> handles;
	p_bot.world()->side_equipment(p_bot.side(), handles);
	for (const uint32_t handle : handles) {
		const Information *const info = plan_information(p_bot, handle);
		if (info != nullptr && info->is_of_type(InformationType::Soldier)) {
			out.push_back(info);
		}
	}
	return out;
}

bool collide(const PlanBot &p_bot, const Vec3 &p_from, const Vec3 &p_to, const AiObject *p_ignore, Vec3 &r_hit) {
	return p_bot.world() != nullptr && p_bot.world()->collide_line(p_from, p_to, p_ignore, r_hit);
}

}

bool BAPConInsideBattleZone::evaluate(PlanBot &r_bot) {
	return r_bot.world() != nullptr && r_bot.world()->inside_combat_area(r_bot.player_id());
}

bool BAPConIsSprinting::evaluate(PlanBot &r_bot) {
	const PlanInput *const input = r_bot.input();
	return input != nullptr && input->mapped_input(PlayerInputMap::Sprint) != 0.0f;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPConLineOfFire.cpp @c47317b (from the player camera, or from
// the pose camera in the equipment's frame, to the point; any world hit blocks it).
bool BAPConLineOfFire::evaluate(PlanBot &r_bot) {
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	if (self == nullptr) {
		return false;
	}
	Vec3 from{};
	if (use_camera_) {
		if (r_bot.camera() == nullptr) {
			return false;
		}
		from = r_bot.camera()->trans;
	} else {
		from = self->transformation().transform_point(r_bot.pose_camera_position(pose_));
	}
	Vec3 hit{};
	return !collide(r_bot, from, target_, self->ai_object(), hit);
}

bool BAPConObjectEnemyOccupied::evaluate(PlanBot &r_bot) {
	if (r_bot.world() == nullptr || !r_bot.world()->vehicle_occupied(object_, r_bot.side())) {
		return false;
	}
	const Information *const info = plan_information(r_bot, object_);
	return info != nullptr && info->side() != r_bot.side();
}

bool BAPConObjectInLandingZone::evaluate(PlanBot &r_bot) {
	const Information *const object = plan_information(r_bot, object_);
	return object != nullptr && r_bot.in_landing_zone(object->position());
}

// INFERRED: BF2's Frustum::setPerspective takes the full field of view for both axes at aspect 1 and keeps a sphere
// that does not lie wholly outside a plane. Settle: BF2's Frustum (engine math, outside the AI tree).
void PlanFrustum::set_perspective(float p_fov, float p_aspect, float p_near, float p_far, const Transform &p_camera) {
	const float half_v = 0.5f * p_fov;
	const float half_h = std::atan(std::tan(half_v) * p_aspect);
	const Vec3 &f = p_camera.forward;
	const Vec3 &r = p_camera.right;
	const Vec3 &u = p_camera.up;
	const Vec3 &o = p_camera.trans;
	const auto plane = [&](size_t p_i, const Vec3 &p_normal, const Vec3 &p_through) {
		normals[p_i] = vec::normalize(p_normal);
		distances[p_i] = -vec::dot(normals[p_i], p_through);
	};
	plane(0, f, vec::add(o, vec::scale(f, p_near)));
	plane(1, vec::scale(f, -1.0f), vec::add(o, vec::scale(f, p_far)));
	plane(2, vec::add(vec::scale(f, std::sin(half_h)), vec::scale(r, std::cos(half_h))), o);
	plane(3, vec::sub(vec::scale(f, std::sin(half_h)), vec::scale(r, std::cos(half_h))), o);
	plane(4, vec::add(vec::scale(f, std::sin(half_v)), vec::scale(u, std::cos(half_v))), o);
	plane(5, vec::sub(vec::scale(f, std::sin(half_v)), vec::scale(u, std::cos(half_v))), o);
}

bool PlanFrustum::inside(const Vec3 &p_point, float p_radius) const {
	for (size_t i = 0; i < normals.size(); ++i) {
		if (vec::dot(normals[i], p_point) + distances[i] < -p_radius) {
			return false;
		}
	}
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPConObjectInsideFrustum.cpp @c47317b (set once from the player
// camera: 90 degrees for an obstructed-view equipment, else 120, 0.01 m to the view distance; 1 m without a radius).
bool BAPConObjectInsideFrustum::evaluate(PlanBot &r_bot) {
	const Information *const object = plan_information(r_bot, object_);
	const Information *const self = object != nullptr ? plan_information(r_bot, r_bot.current_equipment()) : nullptr;
	if (self == nullptr || transform_type_ != 0) {
		return false;
	}
	if (initialize_) {
		if (r_bot.camera() == nullptr) {
			return false;
		}
		initialize_ = false;
		const float fov = self->is_of_type(InformationType::ObstructedView) ? 1.570796371f : 2.094395161f;
		frustum_.set_perspective(fov, 1.0f, 0.01f, r_bot.view_distance(), *r_bot.camera());
	}
	const IPIPhysical *const physical = object->physical();
	return frustum_.inside(object->position(), physical != nullptr ? physical->radius() : 1.0f);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPConObjectLineOfFire.cpp @c47317b (a direct sensing; a weapon
// that cannot fire through transparent objects with the record's flags as shipped; a soldier needs no friend in it).
bool BAPConObjectLineOfFire::evaluate(PlanBot &r_bot) {
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	const Information *const target = plan_information(r_bot, object_);
	if (self == nullptr || target == nullptr) {
		return false;
	}
	const PlanSensed *const sensed = r_bot.sensed_object(object_);
	bool result = sensed != nullptr && (sensed->flags & kSensedIndirect) == 0;
	const WeaponInfo *const weapon = plan_active_weapon(r_bot);
	if (weapon != nullptr && sensed != nullptr && !weapon->fires_through_transparent()) {
		const bool clear = (sensed->flags & kSensedIndirect) == 0 && (sensed->flags & kSensedThroughTransparent) == 0;
		result = result && !clear;
	}
	if (result && self->is_of_type(InformationType::Soldier)) {
		result = !friends_in_line_of_fire(r_bot, *self, *target);
	}
	return result;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPConObjectLineOfFire.cpp @c47317b (a corridor from 0.5 m at
// the muzzle to 1.5 m at 50 m, 0.5 m for a support kit's zoomless weapon past 100 m; a friend within 5 m ahead stamps).
bool BAPConObjectLineOfFire::friends_in_line_of_fire(
		PlanBot &r_bot, const Information &p_self, const Information &p_target) const {
	constexpr float kAllowedShort = 0.5f;
	constexpr float kAllowedFar = 1.5f;
	constexpr float kMinDistForSideStep = 5.0f;
	const WeaponInfo *const weapon = plan_active_weapon(r_bot);
	if (weapon == nullptr) {
		return false;
	}
	const Vec3 &origin = weapon->projectile_origin().trans;
	Vec3 dir = vec::sub(p_target.position(), origin);
	const float distance = vec::length(dir);
	if (0.0001f < distance) {
		dir = vec::scale(dir, 1.0f / distance);
	}
	PlanFireState *const state = r_bot.fire_state();
	bool found = false;
	for (const Information *info : side_soldiers(r_bot)) {
		if (info == &p_self || info == &p_target) {
			continue;
		}
		const Vec3 rel = vec::sub(info->position(), origin);
		const float along = vec::dot(dir, rel);
		if (distance < along) {
			continue;
		}
		const Vec3 perp = vec::sub(rel, vec::scale(dir, along));
		const float allowed = (along / 50.0f) * (kAllowedFar - kAllowedShort) + kAllowedShort;
		float limit = allowed;
		if (weapon->weapon_zoom() != 0x40 && r_bot.spawn_kit() == 1) {
			limit = weapon->max_range() <= 100.0f ? allowed : kAllowedShort;
		}
		if (!(vec::dot(perp, perp) < limit * limit)) {
			continue;
		}
		found = true;
		if (!(along < kMinDistForSideStep)) {
			continue;
		}
		Vec2 dir2{ dir.x, dir.z };
		normalize(dir2);
		const Vec3 facing = p_self.facing();
		if (0.9f < dir2.x * facing.x + dir2.y * facing.z) {
			if (state != nullptr) {
				state->friends_in_line_of_fire = r_bot.game_time();
			}
			return true;
		}
	}
	if (state != nullptr) {
		state->friends_in_line_of_fire = 0.0;
	}
	return found;
}

bool BAPConObjectOccupied::evaluate(PlanBot &r_bot) {
	const Information *const info = plan_information(r_bot, object_);
	return info != nullptr && info->unit() != nullptr && info->unit()->is_occupied();
}

bool BAPConObjectTouchingLand::evaluate(PlanBot &r_bot) {
	const Information *const object = plan_information(r_bot, object_);
	return object != nullptr && object->physical() != nullptr && !object->physical()->is_in_air();
}

const AiObjectControlInfo *BAPConObjectValidAiming::shooter_controls(const PlanBot &p_bot) const {
	const Information *const info =
			plan_information(p_bot, shooter_ == kNoHandle ? p_bot.current_equipment() : shooter_);
	const IPIControlInfo *const control = info != nullptr ? info->control_info() : nullptr;
	return control != nullptr ? control->controls() : nullptr;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPConObjectValidAiming.cpp @c47317b (the solved direction is
// left at zero for the camera check as shipped; a failed static attack waits 2.5 s after a failed sky attack).
bool BAPConObjectValidAiming::evaluate(PlanBot &r_bot) {
	Vec3 direction{};
	const bool aimed = internal_aiming(r_bot, direction);
	const AiObjectControlInfo *const controls = aimed ? shooter_controls(r_bot) : nullptr;
	const bool valid = controls != nullptr && controls->validate_camera_direction(direction);
	PlanFireState *const state = track_static_attack_ ? r_bot.fire_state() : nullptr;
	if (state != nullptr) {
		const double now = r_bot.game_time();
		if (!state->wants_to_simulate_artillery) {
			if (!valid) {
				if (!aimed && now - state->failed_static_sky_attack <= 2.5) {
					return false;
				}
				state->failed_static_attack = now;
				state->wants_to_simulate_artillery = false;
				state->simulating_artillery = false;
			}
		} else if (!valid) {
			state->failed_static_sky_attack = now;
		}
	}
	return valid;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPConObjectValidAiming.cpp @c47317b (internalAiming: the
// active weapon's solution 0.1 s ahead at accuracy 0.5, its indirect flag choosing the arc).
bool BAPConObjectValidAiming::internal_aiming(PlanBot &r_bot, Vec3 &r_direction) {
	if (aim_valid_ != nullptr && aim_direction_ != nullptr) {
		r_direction = aim_direction_->value;
		return aim_valid_->value;
	}
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	if (self == nullptr || self->control_info() == nullptr || self->armament() == nullptr) {
		return false;
	}
	const WeaponInfo *const weapon = plan_active_weapon(r_bot);
	const Information *const target = weapon != nullptr ? plan_information(r_bot, object_) : nullptr;
	if (target == nullptr) {
		return false;
	}
	load_aimer(aimer_, *weapon, r_bot);
	const PlanSensed *const sensed = r_bot.sensed_object(object_);
	const Vec3 point = sensed == nullptr || (sensed->flags & kSensedIndirect) != 0
			? target->position()
			: target->transformation().transform_point(sensed->seen_position);
	const Information *const own_primary = plan_information(r_bot, self->primary_object(r_bot.side()));
	const Information *const target_primary = plan_information(r_bot, target->primary_object(r_bot.side()));
	const Vec3 own_velocity =
			own_primary != nullptr && own_primary->mobile() != nullptr ? own_primary->mobile()->speed() : Vec3{};
	const Vec3 target_velocity = target_primary != nullptr && target_primary->mobile() != nullptr
			? target_primary->mobile()->speed()
			: Vec3{};
	const double now = r_bot.game_time();
	aimer_.set_target_data(
			vec::sub(point, weapon->absolute_transformation().trans), target_velocity, own_velocity, now);
	Vec3 solution{};
	Vec3 solution_target{};
	return aimer_.firing_direction(
			now + 0.1, kSoldierAimAccuracy, weapon->indirect(), solution, solution_target, nullptr);
}

bool BAPConObjectValidPitchAiming::evaluate(PlanBot &r_bot) {
	Vec3 direction{};
	if (!internal_aiming(r_bot, direction)) {
		return false;
	}
	const AiObjectControlInfo *const controls = shooter_controls(r_bot);
	return controls != nullptr && controls->validate_camera_direction_pitch(direction);
}

bool BAPConObjectValidYawAiming::evaluate(PlanBot &r_bot) {
	Vec3 direction{};
	if (!internal_aiming(r_bot, direction)) {
		return false;
	}
	const AiObjectControlInfo *const controls = shooter_controls(r_bot);
	return controls != nullptr && controls->validate_camera_direction_yaw(direction);
}

// STAND-IN: an object without its mobile or unit part keeps vehicle and equipment 0, where the pin reads them
// unguarded. Settle: none needed while every positioned object carries them.
BAPConObjectValidPosition::BAPConObjectValidPosition(PlanBot &r_bot, uint32_t p_object) : BAPConObject(p_object) {
	const Information *const information = plan_information(r_bot, p_object);
	if (information != nullptr && information->mobile() != nullptr) {
		vehicle_ = information->mobile()->vehicle_number();
	}
	if (information != nullptr && information->unit() != nullptr) {
		equipment_ = information->unit()->equipment_type();
	}
}

bool BAPConObjectValidPosition::evaluate(PlanBot &r_bot) {
	const Information *const object = plan_information(r_bot, object_);
	if (object == nullptr) {
		return true;
	}
	return r_bot.world() != nullptr && r_bot.world()->is_valid_position(vehicle_, equipment_, object->position());
}

bool BAPConObjectVisible::evaluate(PlanBot &r_bot) {
	const PlanSensed *const sensed = r_bot.sensed_object(object_);
	return sensed != nullptr && (sensed->flags & kSensedVisible) != 0 && (sensed->flags & kSensedIndirect) == 0;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPConOkToThrowGrenade.cpp @c47317b (10 s after a failed static
// attack, no friend within 7 m and 2.5 m in height of the point, the apex or 3 m out, a miss of 3.5 m or more fails).
bool BAPConOkToThrowGrenade::evaluate(PlanBot &r_bot) {
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	const WeaponInfo *const weapon = plan_active_weapon(r_bot);
	const Information *const target = plan_information(r_bot, object_);
	PlanFireState *const state = r_bot.fire_state();
	if (self == nullptr || weapon == nullptr || target == nullptr || state == nullptr) {
		return false;
	}
	const double now = r_bot.game_time();
	if (now - state->failed_static_attack < 10.0 && self->is_of_type(InformationType::Soldier)) {
		return false;
	}
	const Vec3 &point = target_point_.value;
	for (const Information *info : side_soldiers(r_bot)) {
		if (std::fabs(info->position().y - point.y) < 2.5f) {
			const Vec3 d = vec::sub(point, info->position());
			if (vec::dot(d, d) < 49.0f) {
				return false;
			}
		}
	}
	load_aimer(aimer_, *weapon, r_bot);
	const Transform &origin = weapon->projectile_origin();
	const Vec3 &direction = throw_direction_.value;
	float apex_time = 0.0f;
	Vec3 apex{};
	if (!state->wants_to_simulate_artillery || !aimer_.turn_point_for_grenade(direction, apex, apex_time)) {
		apex = vec::scale(direction, 3.0f);
	} else {
		apex.y = float((double(weapon->exit_velocity()) * direction.y * apex_time + apex.y) * 0.5);
	}
	apex = vec::add(origin.trans, apex);
	Vec3 hit{};
	const bool blocked = collide(r_bot, origin.trans, apex, self->ai_object(), hit) ||
			collide(r_bot, apex, point, target->ai_object(), hit);
	if (blocked) {
		const Vec3 miss = vec::sub(point, hit);
		if (12.25f <= vec::dot(miss, miss)) {
			if (!state->wants_to_simulate_artillery) {
				state->failed_static_attack = now;
			} else {
				state->failed_static_sky_attack = now;
				state->simulating_artillery = false;
			}
			return false;
		}
	}
	if (state->wants_to_simulate_artillery && !weapon->is_thrown()) {
		state->simulating_artillery = true;
	}
	return true;
}

BAPConPointAt::BAPConPointAt(uint32_t p_object, const Vec3 &p_offset, float p_angle) :
		object_(p_object), cos_angle_(std::cos(p_angle)), offset_(p_offset) {}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPConPointAt.cpp @c47317b (the bot's position is never
// subtracted from the world point, as shipped).
bool BAPConPointAt::evaluate(PlanBot &r_bot) {
	const Information *const object = plan_information(r_bot, object_);
	if (object == nullptr) {
		return true;
	}
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	if (self == nullptr) {
		return false;
	}
	Vec3 direction = vec::add(object->position(), offset_);
	normalize(direction);
	return vec::dot(direction, self->transformation().forward) >= cos_angle_;
}

bool BAPConPosition::evaluate(PlanBot &r_bot) {
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	if (info == nullptr) {
		return true;
	}
	const Vec3 &p = info->position();
	if (!three_d_) {
		const float dx = p.x - point_.x;
		const float dz = p.z - point_.y;
		return dz * dz + dx * dx < radius_sq_;
	}
	const Vec3 d = vec::sub(p, point_);
	return d.x * d.x + d.y * d.y + d.z * d.z <= radius_sq_;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPConSplashDamage.cpp @c47317b (the shot along the muzzle out
// to the last seen point plus 5 m; no friend within the radius of the hit and 2.5 m of its height).
bool BAPConSplashDamage::evaluate(PlanBot &r_bot) {
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	const WeaponInfo *const weapon = plan_active_weapon(r_bot);
	if (self == nullptr || weapon == nullptr || plan_information(r_bot, object_) == nullptr) {
		return false;
	}
	const PlanSensed *const sensed = r_bot.sensed_object(object_);
	if (sensed == nullptr) {
		return false;
	}
	load_aimer(aimer_, *weapon, r_bot);
	const Transform &origin = weapon->projectile_origin();
	const float reach = vec::length(vec::sub(sensed->last_seen_position, origin.trans)) + 5.0f;
	const Vec3 to = vec::add(vec::scale(origin.forward, reach), origin.trans);
	Vec3 hit{};
	if (collide(r_bot, origin.trans, to, self->ai_object(), hit)) {
		bool friendly = false;
		for (const Information *info : side_soldiers(r_bot)) {
			const Vec3 d = vec::sub(hit, info->position());
			if (std::fabs(info->position().y - hit.y) < 2.5f && vec::dot(d, d) < radius_sq_) {
				friendly = true;
				break;
			}
		}
		const Vec3 miss = vec::sub(target_point_.value, hit);
		if (!friendly && vec::dot(miss, miss) < radius_sq_) {
			return true;
		}
	}
	if (PlanFireState *const state = r_bot.fire_state()) {
		state->failed_splash_damage_attack = r_bot.game_time();
	}
	return false;
}

bool BAPConStrategicObjectStatus::evaluate(PlanBot &) {
	const int status = int(object_.status(side_));
	return zero_ ? status == 0 : status != 0;
}

}
