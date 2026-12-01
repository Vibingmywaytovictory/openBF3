// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ BAPConWeapon*, BAPConTotalAmmo, BAPConDistanceToProj,
// BAPCConPrecision, BAPCConPrecision3d, BAPCConBombPrecision3d and BAPCConLookDeviation .cpp @c47317b
#include "bf3/ai/actionplan/weapon_conditions.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/aim_actions.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"

#include "bf3/core/math.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace bf3::ai {

namespace {

namespace vec = core::vec;

WeaponInfo *weapon_info(const Information &p_information, uint32_t p_handle) {
	const WeaponInfoManager *const weapons = p_information.context().weapons;
	return weapons != nullptr ? weapons->information(p_handle) : nullptr;
}

double plan_now(const PlanBot &p_bot) {
	return p_bot.game_time();
}

void stamp_precision(PlanBot &r_bot) {
	if (PlanFireState *const state = r_bot.fire_state()) {
		state->had_precision = r_bot.game_time();
	}
}

}

WeaponInfo *plan_active_weapon(const PlanBot &p_bot) {
	const Information *const self = plan_information(p_bot, p_bot.current_equipment());
	const IPIArmament *const armament = self != nullptr ? self->armament() : nullptr;
	if (armament == nullptr || armament->active_weapon() < 0) {
		return nullptr;
	}
	return weapon_info(*self, armament->weapon(armament->active_weapon()));
}

bool BAPConWeaponDetonatorIsActive::evaluate(PlanBot &r_bot) {
	return weapon_.value != nullptr && weapon_.value == plan_active_weapon(r_bot) && weapon_.value->weapon_state() == 1;
}

bool BAPConWeaponHasLockOnTarget::evaluate(PlanBot &r_bot) {
	const AiObject *const target = weapon_.value != nullptr ? weapon_.value->locked_target() : nullptr;
	return target != nullptr && plan_information(r_bot, target->information(r_bot.side())) != nullptr;
}

bool BAPConWeaponHeat::evaluate(PlanBot &) {
	if (!overheated_) {
		if (overheat_ <= weapon_.value->heat()) {
			overheated_ = true;
			return false;
		}
	} else {
		if (cooled_ < weapon_.value->heat()) {
			return false;
		}
		overheated_ = false;
	}
	return true;
}

bool BAPConWeaponIsActive::evaluate(PlanBot &r_bot) {
	return weapon_.value == plan_active_weapon(r_bot);
}

bool BAPConWeaponIsZoomed::evaluate(PlanBot &r_bot) {
	const WeaponInfo *const weapon = plan_active_weapon(r_bot);
	return weapon != nullptr && weapon->is_zoomed();
}

bool BAPConWeaponMagAmmo::evaluate(PlanBot &) {
	const WeaponInfo &weapon = *weapon_.value;
	if (!not_equal_) {
		if (weapon.number_of_mags() < 0) {
			return false;
		}
		if (weapon.number_of_mags() == 0) {
			return true;
		}
		return weapon.shots_in_mag(0) >= 0 && weapon.shots_in_mag(0) <= count_.value;
	}
	if (weapon.number_of_mags() == 0) {
		return count_.value != 0;
	}
	if (weapon.number_of_mags() < 0) {
		return false;
	}
	return weapon.shots_in_mag(0) != count_.value;
}

bool BAPConWeaponReadyToFire::evaluate(PlanBot &r_bot) {
	return weapon_.value != nullptr && weapon_.value == plan_active_weapon(r_bot) && weapon_.value->is_ready_to_fire();
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPConWeaponTargetReachable.cpp @c47317b (a thrown weapon needs
// a high-arc firing solution; the answer written is the shooter's position, the trajectory being dropped as shipped).
bool BAPConWeaponTargetReachable::evaluate(PlanBot &r_bot) {
	WeaponInfo *const weapon = weapon_.value;
	if (weapon == nullptr) {
		return false;
	}
	const Information *const target = plan_information(r_bot, target_.value);
	const Information *const self = target != nullptr ? plan_information(r_bot, r_bot.current_equipment()) : nullptr;
	if (self == nullptr) {
		return false;
	}
	Vec3 target_position = target->position();
	if (const IPIMobile *mobile = target->mobile()) {
		mobile->position_estimate(target_position);
	}
	if (r_bot.sensed_object(target_.value) == nullptr) {
		return false;
	}
	aimer_.speed = weapon->exit_velocity();
	aimer_.drag = weapon->drag();
	aimer_.gravity = weapon->gravity_modifier() * (r_bot.world() != nullptr ? r_bot.world()->gravity() : 0.0f);
	if (weapon->is_thrown()) {
		const double now = plan_now(r_bot);
		aimer_.set_target_data(vec::sub(target_position, self->position()), {}, {}, now);
		Vec3 direction{};
		Vec3 aim_point{};
		if (!aimer_.firing_direction(now, kSoldierAimAccuracy, true, direction, aim_point, nullptr)) {
			return false;
		}
	}
	position_.value = self->position();
	return true;
}

bool BAPConWeaponTotalAmmo::evaluate(PlanBot &) {
	const int ammo = weapon_.value->current_ammo();
	return not_equal_ ? ammo != ammo_.value : ammo <= ammo_.value;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPConTotalAmmo.cpp @c47317b (weapon types 1 and 2, the heal and
// ammo kits, and weapons without counted ammunition are left out of the product).
bool BAPConTotalAmmo::evaluate(PlanBot &r_bot) {
	const Information *const info = plan_information(r_bot, object_);
	if (info == nullptr || info->armament() == nullptr) {
		return false;
	}
	float total = 1.0f;
	const std::vector<uint32_t> weapons = info->armament()->weapons();
	for (const uint32_t handle : weapons) {
		const WeaponInfo *const weapon = weapon_info(*info, handle);
		if (weapon == nullptr || weapon->weapon_type() == 1 || weapon->weapon_type() == 2 || weapon->ammo() == -1 ||
				weapon->max_ammo() == 0) {
			continue;
		}
		total *= float(weapon->current_ammo()) / float(weapon->max_ammo());
	}
	return threshold_ >= total;
}

bool BAPConDistanceToProj::evaluate(PlanBot &r_bot) {
	Vec3 p{};
	if (!armament_.projectile_position(p)) {
		return false;
	}
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	if (self == nullptr) {
		return false;
	}
	const Vec3 d = vec::sub(p, self->position());
	return d.z * d.z + d.x * d.x + d.y * d.y < distance_sq_;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPCConPrecision.cpp @c47317b (precision at least 0.1 m, the
// angle limit atan(precision / 50)).
BAPCConPrecision::BAPCConPrecision(uint32_t p_target, const BAPAAimAt &p_aim, float p_precision, bool p_wait_for_best,
		bool p_limit_positive_y, bool p_no_angle_check) :
		target_(p_target), precision_sq_(std::max(p_precision * p_precision, 0.01f)),
		precision_(std::max(p_precision, 0.1f)), aim_(&p_aim), wait_for_best_(p_wait_for_best),
		limit_positive_y_(p_limit_positive_y), no_angle_check_(p_no_angle_check),
		angle_limit_(p_no_angle_check ? 0.0f : std::atan(precision_ / 50.0f)) {}

BAPCConPrecision::BAPCConPrecision(uint32_t p_target, const BAPVariable<bool> &p_aim_valid,
		const BAPVariable<Vec3> &p_aim_direction, const BAPVariable<Vec3> &p_aim_point, float p_precision,
		bool p_wait_for_best, bool p_limit_positive_y, bool p_no_angle_check) :
		target_(p_target), precision_sq_(std::max(p_precision * p_precision, 0.01f)),
		precision_(std::max(p_precision, 0.1f)), wait_for_best_(p_wait_for_best), aim_valid_(&p_aim_valid),
		aim_direction_(&p_aim_direction), aim_point_(&p_aim_point), limit_positive_y_(p_limit_positive_y),
		no_angle_check_(p_no_angle_check), angle_limit_(p_no_angle_check ? 0.0f : std::atan(precision_ / 50.0f)) {}

bool BAPCConPrecision::stamp(PlanBot &r_bot) const {
	stamp_precision(r_bot);
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPCConPrecision.cpp @c47317b (negativeYLimitFactor 0.1, the
// vertical band 0.2 of the squared precision, and a vehicle within 5 m in height and 15 m of a vehicle target).
bool BAPCConPrecision::evaluate(PlanBot &r_bot) {
	constexpr float kNegativeYLimitFactor = 0.1f;
	const Information *const target = plan_information(r_bot, target_);
	if (target == nullptr) {
		return false;
	}
	const Information *const own = plan_information(r_bot, r_bot.current_equipment());
	if (aim_valid_ == nullptr) {
		if (!aim_->is_aiming_valid()) {
			return false;
		}
		double impact_time = 0.0;
		aim_->impact_time(impact_time);
		Vec3 last_aim{};
		aim_->last_aim_vec(last_aim);
		const WeaponInfo *const weapon = plan_active_weapon(r_bot);
		if (weapon != nullptr && weapon->use_aimer_only() &&
				1.0f <= vec::dot(aim_->aimer_transform().forward, last_aim)) {
			return stamp(r_bot);
		}
		Vec3 predicted{};
		aim_->predicted_position(predicted);
		Vec3 impact{};
		if (!aim_->impact_position(impact, impact_time - r_bot.game_time())) {
			return false;
		}
		const Vec3 miss = vec::sub(predicted, impact);
		const float d = miss.z * miss.z + miss.x * miss.x + miss.y * miss.y;
		if (!wait_for_best_) {
			return precision_sq_ <= d ? false : stamp(r_bot);
		}
		const float best = best_distance_sq_;
		if (best <= 0.01f || best <= d) {
			best_distance_sq_ = FLT_MAX;
			return precision_sq_ < best ? false : stamp(r_bot);
		}
		best_distance_sq_ = d;
		if (d <= precision_sq_) {
			stamp_precision(r_bot);
		}
		return false;
	}
	if (!aim_valid_->value || own == nullptr) {
		return false;
	}
	const WeaponInfo *const weapon = plan_active_weapon(r_bot);
	if (weapon == nullptr) {
		return false;
	}
	const Vec3 &point = aim_point_->value;
	const Vec3 &from = own->position();
	const float distance = vec::length(vec::sub(point, from));
	const bool close_vehicle = std::fabs(point.y - from.y) < 5.0f && !target->is_of_type(InformationType::Soldier) &&
			!own->is_of_type(InformationType::Soldier) && distance < 15.0f;
	const bool static_attack = !own->is_of_type(InformationType::Soldier) && r_bot.fire_state() != nullptr &&
			r_bot.fire_state()->use_static_attack;
	const Vec3 aim = aim_direction_->value;
	const Vec3 &forward = weapon->projectile_origin().forward;
	if (!no_angle_check_ && !close_vehicle && !static_attack &&
			angle_limit_ <= std::acos(std::clamp(vec::dot(forward, aim), -1.0f, 1.0f))) {
		return false;
	}
	const float ox = (forward.x - aim.x) * distance;
	const float oz = (forward.z - aim.z) * distance;
	const float oy = (forward.y - aim.y) * distance;
	const float sign = oy <= 0.0f ? (0.0f <= oy ? 0.0f : -1.0f) : 1.0f;
	const float vertical_sq = oy * oy * sign;
	float upper = precision_sq_ * 0.2f;
	const float lower = -upper;
	if (limit_positive_y_) {
		upper *= kNegativeYLimitFactor;
	}
	if (precision_sq_ < ox * ox + oz * oz) {
		return false;
	}
	return close_vehicle || static_attack || (vertical_sq <= upper && lower * kNegativeYLimitFactor <= vertical_sq);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPCConPrecision3d.cpp @c47317b (the angle limit
// atan(precision / 80)).
BAPCConPrecision3d::BAPCConPrecision3d(
		uint32_t p_object, const BAPAAimAt3d &p_aim, float p_precision, bool p_wait_for_closest) :
		object_(p_object), precision_sq_(p_precision * p_precision), aim_(p_aim), wait_for_closest_(p_wait_for_closest),
		max_angle_(std::atan(p_precision / 80.0f)) {}

bool BAPCConPrecision3d::evaluate(PlanBot &r_bot) {
	if (!aim_.is_aim_vec_valid() || plan_information(r_bot, object_) == nullptr) {
		return false;
	}
	double impact_time = 0.0;
	aim_.impact_time(impact_time);
	Vec3 aim{};
	aim_.last_aim_vec(aim);
	if (std::acos(std::clamp(vec::dot(aim_.aimer_transform().forward, aim), -1.0f, 1.0f)) > max_angle_) {
		return false;
	}
	Vec3 predicted{};
	aim_.predicted_position(predicted);
	Vec3 impact{};
	if (!aim_.impact_position(impact, impact_time - r_bot.game_time())) {
		return false;
	}
	const Vec3 miss = vec::sub(predicted, impact);
	const float distance_sq = vec::dot(miss, miss);
	if (!wait_for_closest_) {
		const bool hit = distance_sq <= precision_sq_;
		if (hit) {
			stamp_precision(r_bot);
		}
		return hit;
	}
	const float best = best_distance_sq_;
	if (best > 0.01f && best >= distance_sq) {
		best_distance_sq_ = distance_sq;
		if (distance_sq <= precision_sq_) {
			stamp_precision(r_bot);
		}
		return false;
	}
	const bool hit = best <= precision_sq_;
	if (hit) {
		stamp_precision(r_bot);
	}
	best_distance_sq_ = FLT_MAX;
	return hit;
}

BAPCConBombPrecision3d::BAPCConBombPrecision3d(const BAPAAimAt3d &p_aim, float p_precision, bool p_wait_for_closest) :
		precision_sq_(std::max(0.01f, p_precision * p_precision)), aim_(p_aim), wait_for_closest_(p_wait_for_closest) {}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPCConBombPrecision3d.cpp @c47317b (inside a quarter of the
// squared precision a bomb drops at once; a failed closest approach keeps its best distance).
bool BAPCConBombPrecision3d::evaluate(PlanBot &r_bot) {
	if (!aim_.is_aim_vec_valid() || plan_information(r_bot, r_bot.current_equipment()) == nullptr) {
		return false;
	}
	double impact_time = 0.0;
	aim_.impact_time(impact_time);
	Vec3 predicted{};
	aim_.predicted_position(predicted);
	Vec3 impact{};
	if (!aim_.impact_position(impact, impact_time - r_bot.game_time())) {
		return false;
	}
	const Vec3 miss = vec::sub(predicted, impact);
	const float distance_sq = vec::dot(miss, miss);
	if (wait_for_closest_) {
		if (!(precision_sq_ * 0.25f > distance_sq)) {
			const float best = best_distance_sq_;
			if (best > 0.01 && best >= distance_sq) {
				best_distance_sq_ = distance_sq;
				if (precision_sq_ >= distance_sq) {
					stamp_precision(r_bot);
				}
				return false;
			}
			if (!(precision_sq_ >= best)) {
				return false;
			}
			stamp_precision(r_bot);
			best_distance_sq_ = FLT_MAX;
			return true;
		}
	} else if (!(precision_sq_ >= distance_sq)) {
		return false;
	}
	stamp_precision(r_bot);
	return true;
}

BAPCConLookDeviation::BAPCConLookDeviation(BAPALook &r_look, float p_angle, bool p_flat) :
		cos_limit_(std::cos(std::clamp(p_angle, 0.0f, 3.1415927f))), look_(r_look), flat_(p_flat) {}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPCConLookDeviation.cpp @c47317b (the look direction against
// the player camera's forward; 0.001 m and, flat, 0.0001 m are too short).
bool BAPCConLookDeviation::evaluate(PlanBot &r_bot) {
	if (plan_information(r_bot, r_bot.current_equipment()) == nullptr) {
		return false;
	}
	bool valid = false;
	Vec3 d = look_.look_direction(valid);
	const Transform *const camera = r_bot.camera();
	if (!valid) {
		return false;
	}
	if (!flat_) {
		const float length = std::sqrt(d.z * d.z + d.y * d.y + d.x * d.x);
		if (!(0.001f <= length) || camera == nullptr) {
			return false;
		}
		d = vec::scale(d, 1.0f / length);
		return cos_limit_ <= vec::dot(d, camera->forward);
	}
	d.y = 0.0f;
	const float length = std::sqrt(d.z * d.z + d.x * d.x);
	if (!(0.0001f <= length) || camera == nullptr) {
		return false;
	}
	d = vec::scale(d, 1.0f / length);
	const float fx = camera->forward.x;
	const float fz = camera->forward.z;
	const float forward_length = std::sqrt(fx * fx + fz * fz);
	if (!(0.0001f <= forward_length)) {
		return false;
	}
	return cos_limit_ <= (fx * d.x + fz * d.z) / forward_length;
}

}
