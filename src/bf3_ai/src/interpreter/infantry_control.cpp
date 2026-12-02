// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/InfanteryControl.cpp @c47317b
#include "bf3/ai/interpreter/infantry_control.h"

#include "bf3/ai/actionplan/action_inline.h"
#include "bf3/ai/actionplan/plan_world.h"
#include "bf3/ai/knowledge/information.h"
#include "bf3/ai/knowledge/plug_ins.h"
#include "bf3/ai/knowledge/weapon_info.h"

#include <cmath>

namespace bf3::ai {

namespace {

bool is_zero(const Vec3 &p_v) {
	return std::fabs(p_v.x) <= kNormaliseEpsilon && std::fabs(p_v.y) <= kNormaliseEpsilon &&
			std::fabs(p_v.z) <= kNormaliseEpsilon;
}

float distance(const Vec3 &p_a, const Vec3 &p_b) {
	const float dx = p_a.x - p_b.x;
	const float dy = p_a.y - p_b.y;
	const float dz = p_a.z - p_b.z;
	return std::sqrt(dx * dx + dy * dy + dz * dz);
}

Vec2 xz(const Vec3 &p_v) {
	return { p_v.x, p_v.z };
}

uint32_t primary_of(const PlanBot &p_bot, uint32_t p_handle) {
	const Information *const info = plan_information(p_bot, p_handle);
	return info != nullptr && !info->is_primary() ? info->primary_object(p_bot.side()) : p_handle;
}

float mapped_input(const PlanInput &p_input, PlayerInputMap p_index) {
	return p_input.is_mapped(p_index) ? p_input.input(p_index) : 0.0f;
}

}

// INFERRED: BF2's getNormal of a heading is (y, -x). Settle: BF2's Math getNormal.
Vec2 heading_normal(const Vec2 &p_heading) {
	return { p_heading.y, -p_heading.x };
}

void remove_zoom(PlanBot &r_bot) {
	const Information *const info = plan_information(r_bot, r_bot.current_equipment());
	PlanInput *const input = r_bot.input();
	const IPIArmament *const armament = info != nullptr ? info->armament() : nullptr;
	if (armament == nullptr || input == nullptr || info->context().weapons == nullptr) {
		return;
	}
	const WeaponInfo *const weapon = info->context().weapons->information(armament->weapon(armament->active_weapon()));
	if (weapon == nullptr || PlayerInputMap(weapon->weapon_zoom()) == PlayerInputMap::None) {
		return;
	}
	const PlayerInputMap zoom = PlayerInputMap(weapon->weapon_zoom());
	if (!weapon->is_zoomed() || mapped_input(*input, zoom) != 0.0f) {
		input->set_input(zoom, 0.0f);
		return;
	}
	input->set_input(zoom, 1.0f);
}

void infantery_control_throttle(PlanBot &r_bot, PlanInput &r_input, float p_max_speed, bool p_sprint) {
	const PlanFireState *const fire = r_bot.fire_state();
	if (fire != nullptr && fire->simulating_artillery) {
		if (PlanNavigation *const navigation = r_bot.navigation()) {
			navigation->clear_progress();
		}
		r_bot.request_soldier_pose(SoldierPose::Crouching, true);
		return;
	}
	if (p_sprint) {
		r_input.set_input(PlayerInputMap::Throttle, p_max_speed > 0.0f ? 1.0f : (p_max_speed < 0.0f ? -1.0f : 0.0f));
		r_input.set_input(PlayerInputMap::Sprint, 1.0f);
		return;
	}
	r_input.set_input(PlayerInputMap::Throttle, r_bot.squad_max_speed() / p_max_speed);
	r_input.set_input(PlayerInputMap::Sprint, 0.0f);
}

bool infantery_pose(PlanInput &r_input, SoldierPose p_current, SoldierPose p_wanted) {
	const auto set = [&](bool p_crouch, bool p_lie) {
		r_input.set_input(PlayerInputMap::Crouch, p_crouch ? 1.0f : 0.0f);
		r_input.set_input(PlayerInputMap::Lie, p_lie ? 1.0f : 0.0f);
		return true;
	};
	const bool known_wanted =
			p_wanted == SoldierPose::Crouching || p_wanted == SoldierPose::Standing || p_wanted == SoldierPose::Lying;
	if (!known_wanted) {
		return false;
	}
	switch (p_current) {
		case SoldierPose::Crouching:
			return p_wanted == SoldierPose::Crouching
					? set(false, false)
					: set(p_wanted == SoldierPose::Standing, p_wanted == SoldierPose::Lying);
		case SoldierPose::Standing:
			return p_wanted == SoldierPose::Standing
					? set(false, false)
					: set(p_wanted == SoldierPose::Crouching, p_wanted == SoldierPose::Lying);
		case SoldierPose::Lying:
			// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/InfanteryControl.cpp @c47317b (a lying soldier
			// stands up through the lie toggle).
			return p_wanted == SoldierPose::Lying
					? set(false, false)
					: set(p_wanted == SoldierPose::Crouching, p_wanted == SoldierPose::Standing);
		default:
			return false;
	}
}

bool needs_update(const PlanBot &p_bot, const Vec2 &p_point, uint32_t p_handle, float p_radius) {
	const Information *const info = plan_information(p_bot, p_handle);
	if (info == nullptr) {
		return false;
	}
	const Vec2 position = xz(info->position());
	const float dist_sqr =
			(p_point.y - position.y) * (p_point.y - position.y) + (p_point.x - position.x) * (p_point.x - position.x);
	return dist_sqr < p_radius * p_radius || (p_radius + 1.5f) * (p_radius + 1.5f) < dist_sqr;
}

// SOURCE: OpenBF2 Code/BF2/AI/AIDLL/AI/AIPlanInterpreter/InfanteryControl.cpp @c47317b (updateInfantryMoveToPos-
// WithObstacles: true only for an immobile obstacle on no valid position, a retail quirk its callers rely on).
bool update_infantry_move_to_pos_with_obstacles(PlanBot &r_bot, const Vec2 &p_target, uint32_t p_target_handle,
		InfantryObstacle &r_obstacle, const Information *p_ignored, bool p_include_ignored) {
	const Information *const self = plan_information(r_bot, r_bot.current_equipment());
	PlanNavigation *const navigation = r_bot.navigation();
	if (self == nullptr || navigation == nullptr) {
		return false;
	}
	const Vec3 self_position = self->position();
	const Vec2 bot_position = xz(self_position);
	Vec2 dir{ p_target.x - bot_position.x, p_target.y - bot_position.y };
	const float length = std::sqrt(dir.y * dir.y + dir.x * dir.x);
	if (length < 0.0001f) {
		return false;
	}
	dir.x *= 1.0f / length;
	dir.y *= 1.0f / length;
	const Vec2 normal = heading_normal(dir);
	(void)p_target_handle;
	r_obstacle.avoid_offset = 0.0f;
	const uint32_t change = primary_of(r_bot, r_bot.change_target());
	const uint32_t repair = primary_of(r_bot, r_bot.repair_target());
	float best_along = kNoObstacleAlong;
	Vec2 closest{};
	Vec3 best_position{};
	const IPIMobile *best_mobile = nullptr;
	for (const uint32_t handle : navigation->obstacles()) {
		const Information *const info = plan_information(r_bot, handle);
		if (info == self || info == nullptr || (info == p_ignored && !p_include_ignored)) {
			continue;
		}
		const IPIPhysical *const physical = info->physical();
		if (physical == nullptr || info->is_of_type(InformationType::Soldier)) {
			continue;
		}
		const IPIMobile *const mobile = info->mobile();
		if (mobile == nullptr && !info->is_of_type(InformationType::Obstacle)) {
			continue;
		}
		const bool target = handle == repair || handle == change;
		const bool damaged =
				info->is_of_type(InformationType::Obstacle) || physical->health() < r_bot.vehicle_bail_value();
		float radius = physical->smallest_radius();
		if (damaged && !target) {
			const float grown = std::max(std::min(physical->smallest_radius() + 4.0f, 10.0f), radius);
			radius = grown * 1.3f;
		}
		if (!(std::fabs(info->position().y - self_position.y) <= kObstacleHeightBand)) {
			continue;
		}
		const Vec2 pos = xz(info->position());
		const float rx = pos.x - bot_position.x;
		const float ry = pos.y - bot_position.y;
		const float dist_sqr = rx * rx + ry * ry;
		const float along = rx * dir.x + ry * dir.y;
		if (!(dist_sqr <= (radius + 1.0f) * (radius + 1.0f)) || !(0.1f <= along / std::sqrt(dist_sqr)) ||
				radius + 1.0f <= std::fabs(rx * normal.x + ry * normal.y) || best_along <= along) {
			continue;
		}
		closest = pos;
		r_obstacle.radius = radius;
		best_position = info->position();
		r_obstacle.handle = handle;
		r_obstacle.position = pos;
		r_obstacle.damaged = damaged;
		best_mobile = mobile;
		best_along = along;
	}
	if (kNoObstacleAlong <= best_along) {
		return false;
	}
	const Vec3 normal3{ normal.x, 0.0f, normal.y };
	Vec3 origin = best_position;
	if (best_mobile == nullptr) {
		const PlanWorld *const world = r_bot.world();
		const int vehicle = self->mobile() != nullptr ? self->mobile()->vehicle_number() : 0;
		const int equipment = self->unit() != nullptr ? self->unit()->equipment_type() : 0;
		if (world == nullptr || !world->is_valid_position(vehicle, equipment, best_position)) {
			return true;
		}
	} else {
		const int vehicle = self->mobile() != nullptr ? self->mobile()->vehicle_number() : 0;
		origin = best_mobile->last_valid_position(vehicle).position;
	}
	const Vec3 hit_front =
			navigation->trace(origin, core::vec::add(origin, core::vec::scale(normal3, kObstacleSideTrace)));
	const float front = is_zero(hit_front) ? 0.0f : distance(hit_front, best_position);
	const Vec3 hit_back =
			navigation->trace(origin, core::vec::sub(origin, core::vec::scale(normal3, kObstacleSideTrace)));
	const float back = is_zero(hit_back) ? 0.0f : distance(hit_back, best_position);
	const float radius = r_obstacle.radius;
	const bool go_back = (closest.y - bot_position.y) * normal.y + (closest.x - bot_position.x) * normal.x <= 0.0f
			? !(radius + 1.0f < front || back < front)
			: !(back <= radius + 1.0f && back <= front);
	const float room = go_back ? back : front;
	const float offset = std::min(radius, room);
	const float signed_offset = go_back ? -offset : offset;
	r_obstacle.avoid_point = { normal.x * signed_offset + closest.x, signed_offset * normal.y + closest.y };
	r_obstacle.avoid_offset = offset;
	return false;
}

}
