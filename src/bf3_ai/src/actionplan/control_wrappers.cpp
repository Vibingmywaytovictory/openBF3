// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/ BAPICChangeVehicle, BAPICTurnLock, the BAPIW* info wrappers,
// BAPWrapperAiming, BAPWrapperLookAt and BAPWrapperWeapon .cpp @c47317b
#include "bf3/ai/actionplan/control_wrappers.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/weapon_conditions.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"

#include "bf3/core/math.h"

#include <cmath>

namespace bf3::ai {

namespace {

namespace vec = core::vec;

Vec3 sensed_world_point(const Information &p_target, const PlanSensed &p_sensed) {
	return p_target.transformation().transform_point(p_sensed.seen_position);
}

const IPIMobile *primary_mobile(const PlanBot &p_bot, const Information &p_information) {
	const Information *const primary = plan_information(p_bot, p_information.primary_object(p_bot.side()));
	return primary != nullptr ? primary->mobile() : nullptr;
}

}

bool BAPICChangeVehicle::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	r_bot.set_change_target(target_);
	r_ok = true;
	r_finished = true;
	return true;
}

bool BAPICTurnLock::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	r_bot.set_plan_lock(lock_);
	r_ok = true;
	r_finished = true;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPIWChange.cpp @c47317b (the wrapper books the vehicle for the
// plan's player).
BAPIWChange::BAPIWChange(const PlanBot &p_bot, uint32_t p_target, std::unique_ptr<BAPStatement> p_statement,
		int p_pattern_id, int p_player_id) :
		BAPInfoWrapper(std::move(p_statement), p_pattern_id), target_(p_target), player_id_(p_player_id) {
	if (Information *const info = plan_information(p_bot, p_target)) {
		info->book_vehicle(p_player_id);
	}
}

BAPIWDefuseMines::BAPIWDefuseMines(PlanBot &r_bot, uint32_t p_mine, std::unique_ptr<BAPStatement> p_statement,
		int p_pattern_id) : BAPInfoWrapper(std::move(p_statement), p_pattern_id), mine_(p_mine) {
	r_bot.set_is_firing(true);
	r_bot.set_mine_target(p_mine);
}

BAPIWFire::BAPIWFire(PlanBot &r_bot, uint32_t p_target, bool p_first_flag, bool p_second_flag, int p_weapon,
		int p_second, std::unique_ptr<BAPStatement> p_statement, int p_pattern_id) :
		BAPInfoWrapper(std::move(p_statement), p_pattern_id), bot_(r_bot), target_(p_target), weapon_(p_weapon),
		second_(p_second), first_flag_(p_first_flag), second_flag_(p_second_flag),
		use_static_attack_(r_bot.fire_state() != nullptr && r_bot.fire_state()->use_static_attack) {
	r_bot.set_is_firing(true);
	r_bot.set_firing_target(p_target);
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPIWFire.cpp @c47317b (the destructor ends isFiring and clears
// the firing target).
// STAND-IN: its bridge-repair, artillery, repair-target and going-for-flag resets and the target's engineer mark are
// left out, as PlanBot holds none of them. Settle: port those BotMain records with their readers.
BAPIWFire::~BAPIWFire() {
	bot_.set_is_firing(false);
	bot_.set_firing_target(kNoHandle);
}

BAPIWIdle::BAPIWIdle(const Vec3 &p_position, std::unique_ptr<BAPStatement> p_statement, int p_pattern_id,
		PlanBot *p_bot) : BAPInfoWrapper(std::move(p_statement), p_pattern_id), position_(p_position) {
	if (p_bot != nullptr) {
		p_bot->set_squad_member_idle(true);
	}
}

BAPIWTakeCover::BAPIWTakeCover(const PlanBot &p_bot, uint32_t p_object, std::unique_ptr<BAPStatement> p_statement,
		int p_pattern_id) : BAPInfoWrapper(std::move(p_statement), p_pattern_id), object_(p_object), use_object_(true) {
	if (const Information *const info = plan_information(p_bot, p_object)) {
		position_ = info->position();
	}
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPWrapperAiming.cpp @c47317b (getGroundLevelAtPos: 2 m down,
// the target's object ignored, cached for the last position within FLT_EPSILON).
bool BAPWrapperAiming::ground_level_at(const PlanBot &p_bot, const Vec3 &p_position, float &r_level) {
	constexpr float kEpsilon = 1.1920929e-07f;
	const Information *const target = plan_information(p_bot, target_);
	if (target == nullptr) {
		return false;
	}
	if (std::fabs(ground_query_.x - p_position.x) > kEpsilon || std::fabs(ground_query_.y - p_position.y) > kEpsilon ||
			std::fabs(ground_query_.z - p_position.z) > kEpsilon) {
		Vec3 hit{};
		const Vec3 below{ p_position.x, p_position.y - 2.0f, p_position.z };
		if (p_bot.world() == nullptr || !p_bot.world()->collide_line(p_position, below, target->ai_object(), hit)) {
			return false;
		}
		r_level = hit.y;
		ground_query_ = p_position;
		ground_level_ = r_level;
		return true;
	}
	r_level = ground_level_;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPWrapperAiming.cpp @c47317b (soldier at soldier aims 0.2 m low
// under 10 m range, else 0.3 m low at a standing target; the static shot leads by 1 + 0.05 per second past 1 s).
bool BAPWrapperAiming::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	if (PlanSensing *const sensing = r_bot.sensing()) {
		sensing->set_override(true);
	}
	const Information *const self = plan_information(r_bot, shooter_);
	const IPIArmament *const armament = self != nullptr ? self->armament() : nullptr;
	const WeaponInfoManager *const weapons = self != nullptr ? self->context().weapons : nullptr;
	const WeaponInfo *const weapon = armament != nullptr && weapons != nullptr && armament->active_weapon() >= 0
			? weapons->information(armament->weapon(armament->active_weapon()))
			: nullptr;
	const Information *const target = plan_information(r_bot, target_);
	if (self == nullptr || self->control_info() == nullptr || weapon == nullptr || target == nullptr) {
		r_ok = false;
		r_finished = true;
		return true;
	}
	const IPIMobile *const target_mobile = primary_mobile(r_bot, *target);
	const IPIMobile *const own_mobile = primary_mobile(r_bot, *self);
	aimer_.drag = weapon->drag();
	aimer_.speed = weapon->exit_velocity();
	aimer_.gravity = float(
			double(r_bot.world() != nullptr ? r_bot.world()->gravity() : 0.0f) * double(weapon->gravity_modifier()));
	aimer_.grenade = weapon->is_thrown();
	const double now = r_bot.game_time();
	float y_offset = 0.0f;
	if (self->is_of_type(InformationType::Soldier) && target->is_of_type(InformationType::Soldier)) {
		if (weapon->max_range() < 10.0f) {
			y_offset = -0.2f;
		} else if (target->soldier_pose() == SoldierPose::Standing) {
			y_offset = -0.3f;
		}
	}
	const PlanSensed *const sensed = r_bot.sensed_object(target_);
	if (sensed == nullptr) {
		return true;
	}
	Vec3 point = sensed_world_point(*target, *sensed);
	const Vec3 &from = self->position();
	const float dy = point.y - from.y;
	Vec3 to_target = vec::sub(point, from);
	const float length = vec::length(to_target);
	if (length != 0.0f) {
		to_target = vec::scale(to_target, 1.0f / length);
	}
	const bool explosive = weapon->explosion_radius() != 0.0f && weapon->weapon_guidance_type() == 0;
	const bool explosive_shot = explosive && !weapon->is_thrown();
	const bool vehicle_at_soldier = !self->is_of_type(InformationType::Soldier) &&
			target->is_of_type(InformationType::Soldier) && explosive_shot;
	const bool high_above = r_bot.spawn_kit() != 1 && !weapon->is_thrown() && 30.0f < dy;
	const bool indirect = (sensed->flags & kSensedVisible) != 0 &&
			((sensed->flags & kSensedIndirect) != 0 || vehicle_at_soldier || high_above) && explosive;
	PlanFireState *const state = r_bot.fire_state();
	const double last_failed = state != nullptr ? state->failed_static_sky_attack : -1000.0;
	const bool static_shot = indirect && last_failed <= sensed->last_position_time && !vehicle_at_soldier &&
			(!explosive_shot || 10.0f < dy || 0.6f < to_target.y);
	aimer_.grenade_exact = indirect && !static_shot;
	if (static_shot) {
		if (target_mobile != nullptr) {
			double since_seen = 999999.0;
			if ((sensed->flags & kSensedVisible) != 0) {
				since_seen = now - sensed->last_seen_time;
			}
			point = 5.0 <= since_seen ? sensed->last_seen_position : sensed->last_position;
			double lead = now - sensed->last_position_time;
			if (1.0 < lead) {
				const double scaled = (lead - 1.0) * 0.05 + 1.0;
				const float limit = 8.0f <= float(now - r_bot.time_of_grenade_thrown()) ? 2.0f : 0.5f;
				lead = scaled < double(limit) ? scaled : double(limit);
			}
			point = vec::add(vec::scale(target_mobile->speed(), float(lead)), point);
		} else {
			point = sensed_world_point(*target, *sensed);
		}
	} else if (indirect) {
		point = sensed->last_seen_position;
		float level = 0.0f;
		if (ground_level_at(r_bot, point, level)) {
			point.y = level;
		}
	} else if ((sensed->flags & kSensedVisible) == 0 || (sensed->flags & kSensedIndirect) != 0) {
		point.y = y_offset + point.y;
	} else {
		point = sensed_world_point(*target, *sensed);
		point.y = point.y + y_offset;
	}
	if (explosive && !weapon->is_thrown() && !indirect && target->is_of_type(InformationType::Soldier) &&
			r_bot.world() != nullptr) {
		point.y = r_bot.world()->terrain_height(point.x, point.z);
	}
	if (aim_point_ != nullptr) {
		aim_point_->value = point;
	}
	const Vec3 relative = vec::sub(point, weapon->projectile_origin().trans);
	const Vec3 own_velocity = own_mobile != nullptr ? own_mobile->speed() : Vec3{};
	const Vec3 target_velocity = target_mobile != nullptr && !indirect ? target_mobile->speed() : Vec3{};
	aimer_.set_target_data(relative, target_velocity, own_velocity, now);
	Vec3 direction{};
	Vec3 aim_target{};
	bool valid = false;
	if (state != nullptr) {
		state->wants_to_simulate_artillery = static_shot;
	}
	if (static_shot) {
		valid = aimer_.static_firing_direction(direction, aim_target);
	} else {
		valid = aimer_.firing_direction(now, kSoldierAimAccuracy, weapon->indirect(), direction, aim_target, nullptr);
	}
	r_finished = !continuous_;
	r_ok = true;
	aim_direction_.value = direction;
	aim_valid_.value = valid;
	return true;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIBotActionPlan/BAPWrapperLookAt.cpp @c47317b (a lead under 2.5 s of flight at
// the projectile's closing speed, 20 m/s along the camera without one, raised 5% of the distance for a soldier).
bool BAPWrapperLookAt::execute(PlanBot &r_bot, bool &r_ok, bool &r_finished) {
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	if (target_ == kNoHandle) {
		r_ok = true;
		r_finished = !continuous_;
		look_point_.value = point_;
		return true;
	}
	const Information *const target = plan_information(r_bot, target_);
	if (target == nullptr || self == nullptr) {
		r_ok = false;
		r_finished = true;
		return true;
	}
	r_ok = true;
	r_finished = !continuous_;
	if (valid_ != nullptr) {
		valid_->value = true;
	}
	const PlanSensed *const sensed = r_bot.sensed_object(target_);
	if (sensed == nullptr) {
		return true;
	}
	const Vec3 point = sensed_world_point(*target, *sensed);
	Vec3 direction{};
	const IPIArmament *const armament = self->armament();
	const WeaponInfo *const weapon = plan_active_weapon(r_bot);
	const IPIControlInfo *const control = self->control_info();
	if (!lead_ || armament == nullptr || weapon == nullptr || control == nullptr || control->controls() == nullptr) {
		look_point_.value = point;
		if (look_direction_ == nullptr) {
			return true;
		}
		direction = vec::sub(point, self->position());
		normalize(direction);
	} else {
		const Transform &camera = control->controls()->camera_transformation();
		Vec3 projectile_speed{};
		const bool have_speed = armament->projectile_speed(projectile_speed);
		Vec3 projectile_position{};
		armament->projectile_position(projectile_position);
		const bool moving = vec::length(projectile_speed) != 0.0f;
		const Vec3 from = !moving || !have_speed ? weapon->projectile_origin().trans : projectile_position;
		Vec3 relative = vec::sub(point, from);
		const Vec3 target_velocity = target->mobile() != nullptr ? target->mobile()->speed() : Vec3{};
		if (!moving) {
			projectile_speed = vec::scale(camera.forward, 20.0f);
		}
		const float closing = vec::length(vec::sub(projectile_speed, target_velocity));
		const float distance = vec::length(relative);
		const float flight = distance / closing;
		if (flight < 2.5f) {
			relative.x = target_velocity.x * flight + relative.x;
			relative.z = target_velocity.z * flight + relative.z;
		}
		if (self->is_of_type(InformationType::Soldier)) {
			relative.y = distance * 0.05f + relative.y;
		}
		look_point_.value = vec::add(relative, camera.trans);
		if (look_direction_ == nullptr) {
			return true;
		}
		direction = vec::sub(look_point_.value, self->position());
		normalize(direction);
	}
	look_direction_->value = direction;
	return true;
}

bool BAPWrapperWeapon::execute(PlanBot &, bool &r_ok, bool &r_finished) {
	if (value_id_ == ValueId::ShotsInMag && integer_ != nullptr && weapon_.value != nullptr) {
		integer_->value = weapon_.value->shots_in_mag(0);
	} else if (value_id_ == ValueId::Heat && float_ != nullptr && weapon_.value != nullptr) {
		float_->value = weapon_.value->heat();
	}
	r_ok = true;
	r_finished = !repeat_;
	return true;
}

}
